#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>

#include <windows.h>

#include "MiniFB.h"
#include "m6502/m6502.h"
#include "sound.h"

static M6502 cpu;

static uint8_t VRAM[8192];
static uint8_t RAM[8192];
uint8_t ROM[128 << 10];

#define WATARA_SCREEN_WIDTH 160
#define WATARA_SCREEN_HEIGHT 160
static uint16_t SCREEN[WATARA_SCREEN_HEIGHT][WATARA_SCREEN_WIDTH];

#define RGB565(r, g, b) ((((r) >> 3) << 11) | (((g) >> 2) << 5) | ((b) >> 3))
static const uint16_t watara_palette[] = {
        RGB565(0x7b, 0xc7, 0x7b),
        RGB565(0x52, 0xa6, 0x8c),
        RGB565(0x2e, 0x62, 0x60),
        RGB565(0x0d, 0x32, 0x2e),
};

static uint8_t *key_status = (uint8_t *) mfb_keystatus();

size_t rom_size;

static uint8_t irq_timer_counter = 0;
static bool irq_timer_flag = false;
static int irq_timer_cycle_count = 0;

static uint8_t irq_enabled = false;
static uint8_t nmi_enabled = true;
static uint16_t timer_prescaler = 256;
uint16_t bank = 0;

uint8_t lcd_registers[4] = {
        160, // LCD_X_Size
        160, // LCD_Y_Size
        0,   // X_Scroll
        0,   // Y_Scroll
};

static uint8_t dma_regs[5] = {0};
static bool dma_pending = false;

static inline void readfile(const char *pathname, uint8_t *dst) {


    FILE *file = fopen(pathname, "rb");
    fseek(file, 0, SEEK_END);
    rom_size = ftell(file);
    fseek(file, 0, SEEK_SET);

    fread(dst, sizeof(uint8_t), rom_size, file);
    fclose(file);
}

#define SOUND_FREQUENCY 44100

#define AUDIO_BUFFER_LENGTH ((SOUND_FREQUENCY / 10))
static int16_t audio_buffer[AUDIO_BUFFER_LENGTH * 2] = { 0 };
static int sample_index = 0;
HANDLE updateEvent;

DWORD WINAPI SoundThread(LPVOID lpParam) {

    WAVEHDR waveHeaders[4];

    WAVEFORMATEX format = {0};
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = 2;
    format.nSamplesPerSec = SOUND_FREQUENCY;
    format.wBitsPerSample = 16;
    format.nBlockAlign = format.nChannels * format.wBitsPerSample / 8;
    format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;

    HANDLE waveEvent = CreateEvent(NULL, 1, 0, NULL);

    HWAVEOUT hWaveOut;
    waveOutOpen(&hWaveOut, WAVE_MAPPER, &format, (DWORD_PTR) waveEvent, 0, CALLBACK_EVENT);

    for (size_t i = 0; i < 4; i++) {
        int16_t audio_buffers[4][AUDIO_BUFFER_LENGTH * 2];
        waveHeaders[i] = {
            .lpData = (char *) audio_buffers[i],
            .dwBufferLength = AUDIO_BUFFER_LENGTH * 4,
        };
        waveOutPrepareHeader(hWaveOut, &waveHeaders[i], sizeof(WAVEHDR));
        waveHeaders[i].dwFlags |= WHDR_DONE;
    }
    WAVEHDR *currentHeader = waveHeaders;

    while (1) {
        if (currentHeader->dwFlags & WHDR_DONE) {
             WaitForSingleObject(updateEvent, INFINITE);
             ResetEvent(updateEvent);
             memcpy(currentHeader->lpData, audio_buffer, AUDIO_BUFFER_LENGTH * 4);
             waveOutWrite(hWaveOut, currentHeader, sizeof(WAVEHDR));
             currentHeader++;
             if (currentHeader == waveHeaders + 4) { currentHeader = waveHeaders; }
        }
        WaitForSingleObject(waveEvent, 1);
        ResetEvent(waveEvent);
    }
    return 0;
}

extern "C" uint8_t Rd6502(uint16_t address) {
    if (address <= 0x1FFF) {
        return RAM[address];
    }

    if (address == 0x2023) {
        return irq_timer_counter;
    }

    if (address == 0x2024) {
        irq_timer_flag = false;
        return 0;
    }

    if (address == 0x2025) {
        return 0;
    }

    if (address == 0x2027) {
        uint8_t status = 0;
        if (irq_timer_flag) status |= 1;
        return status;
    }

    if (address >= 0x2000 && address <= 0x2007) {
        return lcd_registers[address & 3];
    }

    if (address == 0x2020) {
        uint8_t buttons = 0xFF;

        if (key_status[0x27]) buttons ^= 1 << 0; // R
        if (key_status[0x25]) buttons ^= 1 << 1; // L
        if (key_status[0x26]) buttons ^= 1 << 2; // D
        if (key_status[0x28]) buttons ^= 1 << 3; // U

        if (key_status['X']) buttons ^= 1 << 4; // B
        if (key_status['Z']) buttons ^= 1 << 5; // A

        if (key_status[0x20]) buttons ^= 1 << 6; // Select
        if (key_status[0x0d]) buttons ^= 1 << 7; // Start

        return buttons;
    }

    if (address >= 0xC000) {
        return ROM[rom_size - 16384 + (address - 0xC000)];
    }

    if (address >= 0x8000 && address <= 0xBFFF) {
        return ROM[bank + (address - 0x8000)];
    }

    if (address >= 0x4000) {
        return VRAM[address - 0x4000];
    }

    return 0xFF;
}

extern "C" void Wr6502(uint16_t address, uint8_t value) {
    if (address <= 0x1FFF) {
        RAM[address] = value;
        return;
    }

    if (address >= 0x2000 && address <= 0x2007) {
        lcd_registers[address & 3] = value;
        return;
    }

    if (address >= 0x2008 && address <= 0x200C) {
        dma_regs[address - 0x2008] = value;
        return;
    }
    if (address == 0x200D) {
        if (value & 0x80) {
            dma_pending = true;
        }
        return;
    }

    if (address >= 0x2021 && address <= 0x2022) {
        return;
    }

    if ((address >= 0x2010 && address <= 0x2017)) {

        return sound_wave_write((address & 0x4) >> 2, address & 3, value);
    }

    if (address >= 0x2018 && address <= 0x201C) {

        return sound_dma_write(address - 0x2018, value);
    }

    if ((address >= 0x2028 && address <= 0x202A)) {
        return sound_noise_write(address - 0x2028, value);
    }

    if ((address >= 0x202C && address <= 0x202E)) {
        return sound_noise_write(address - 0x202C, value);
    }

    if (address == 0x2023) {
        irq_timer_counter = value;
        irq_timer_flag = false;
        irq_timer_cycle_count = 0;
        if (value == 0) {
            irq_timer_flag = true;
            if (irq_enabled) {
                Int6502(&cpu, INT_IRQ);
            }
        }
        return;
    }

    if (address == 0x2026) {
        bank = (value >> 5) * 16384;
        nmi_enabled = (value & 1) != 0;
        irq_enabled = (value & 2) != 0;
        timer_prescaler = (value & 0x10) ? 16384 : 256;
        return;
    }

    if (address >= 0x4000) {
        VRAM[address - 0x4000] = value;
        return;
    }
}

static uint16_t Vstart_frame = 0;

void render_scanline(int y) {
    if (y == 0) {
        Vstart_frame = (lcd_registers[3] * 0x30) & 0x1FFF;
        if (Vstart_frame >= 0x1FE0) Vstart_frame = 0;
    }

    uint16_t Vtemp = Vstart_frame + (lcd_registers[2] >> 2);
    Vtemp &= 0x1FFF;

    uint8_t x_scroll_fine = (lcd_registers[2] & 0x03);

    uint8_t oldpix = VRAM[Vtemp++];
    Vtemp &= 0x1FFF;

    auto* screen_line = &SCREEN[y][0];
    uint8_t lcd_x_size = lcd_registers[0] ? lcd_registers[0] : 160;

    for (int x_byte = 0; x_byte < (lcd_x_size >> 2); x_byte++) {
        uint8_t newpix = VRAM[Vtemp++];
        Vtemp &= 0x1FFF;

        uint16_t pixels = (newpix << 8) | oldpix;

        uint8_t outpixels = (uint8_t)(pixels >> (x_scroll_fine * 2));

        int screen_x = x_byte * 4;
        if (screen_x < 160) screen_line[screen_x + 0] = watara_palette[outpixels & 3];
        if (screen_x + 1 < 160) screen_line[screen_x + 1] = watara_palette[(outpixels >> 2) & 3];
        if (screen_x + 2 < 160) screen_line[screen_x + 2] = watara_palette[(outpixels >> 4) & 3];
        if (screen_x + 3 < 160) screen_line[screen_x + 3] = watara_palette[(outpixels >> 6) & 3];

        oldpix = newpix;
    }

    uint8_t x_size_reg = lcd_registers[0] ? lcd_registers[0] : 160;
    Vstart_frame += ((x_size_reg > 0xC3) ? 0x60 : 0x30);
    Vstart_frame &= 0x1FFF;
    if (Vstart_frame >= 0x1FE0) Vstart_frame = 0;
}

extern "C" byte Loop6502(M6502 *R) {
    return INT_QUIT;
}

int main(int argc, char **argv) {
    int scale = 4;
    int ghosting_level = 0;

    if (!argv[1]) {
        printf("Usage: watara.exe <rom.bin> [scale_factor] [ghosting_level]\n");
        return -1;
    }

    if (argc > 2) {
        scale = atoi(argv[2]);
    }


    if (argc > 3) {
        ghosting_level = atoi(argv[3]);
    }

    if (!mfb_open("Watara Supervision", WATARA_SCREEN_WIDTH, WATARA_SCREEN_HEIGHT, scale))
        return 0;

    updateEvent = CreateEvent(NULL, 1, 1, NULL);
    CreateThread(NULL, 0, SoundThread, NULL, 0, NULL);

    readfile(argv[1], ROM);
    memset(VRAM, 0x00, sizeof(VRAM));
    memset(RAM, 0x00, sizeof(RAM));
    Reset6502(&cpu);

    sound_init();

    int scanline_y = 0;
    int cycle_counter = 0;
    const int cycles_per_scanline = 246;
    int nmi_cycle_counter = 0;
    const int nmi_period = 65536;

    cpu.IPeriod = 100;

    for (;;) {
        Run6502(&cpu);
        int cycles_ran = cpu.IPeriod - cpu.ICount;

        if (dma_pending) {
            dma_pending = false;

            uint16_t source = dma_regs[0] | (dma_regs[1] << 8);
            uint16_t dest = dma_regs[2] | (dma_regs[3] << 8);
            uint16_t len = dma_regs[4];
            int bytes_to_copy = len ? len * 16 : 4096;

            for (int i = 0; i < bytes_to_copy; i++) {
                uint8_t byte = Rd6502(source + i);
                if ((dest + i) >= 0x4000 && (dest + i) < 0x6000) {
                    VRAM[(dest + i) - 0x4000] = byte;
                }
            }

            source += bytes_to_copy;
            dest += bytes_to_copy;
            dma_regs[0] = source & 0xFF;
            dma_regs[1] = source >> 8;
            dma_regs[2] = dest & 0xFF;
            dma_regs[3] = dest >> 8;
            dma_regs[4] = 0;

            int cycles_taken = (bytes_to_copy / 5) * 6;
            cycles_ran += cycles_taken;
        }

        cycle_counter += cycles_ran;
        nmi_cycle_counter += cycles_ran;

        sound_run(cycles_ran, audio_buffer, sample_index);
        if (sample_index >= AUDIO_BUFFER_LENGTH * 2) {
             SetEvent(updateEvent);
             sample_index = 0;
        }

        if (irq_timer_counter > 0) {
            irq_timer_cycle_count += cycles_ran;
            while (irq_timer_cycle_count >= timer_prescaler) {
                irq_timer_cycle_count -= timer_prescaler;
                irq_timer_counter--;
                if (irq_timer_counter == 0) {
                    irq_timer_flag = true;
                    if (irq_enabled) {
                        Int6502(&cpu, INT_IRQ);
                    }
                    break;
                }
            }
        }

        if (cycle_counter >= cycles_per_scanline) {
            cycle_counter -= cycles_per_scanline;

            render_scanline(scanline_y);
            scanline_y++;

            if (scanline_y >= 160) {
                scanline_y = 0;
                if (mfb_update(SCREEN, 60) == -1)
                    return 1;
            }
        }

        if (nmi_cycle_counter >= nmi_period) {
            nmi_cycle_counter -= nmi_period;
            if (nmi_enabled)
                Int6502(&cpu, INT_NMI);
        }
    }
}
