#ifndef SOUND_H
#define SOUND_H

#include <cstdint>
#include <cstring>

// Forward declaration to break circular dependency
extern "C" uint8_t Rd6502(uint16_t address);
uint8_t read_rom_byte_for_audio(uint8_t bank, uint16_t address);


#define SV_MASTER_CLOCK 4000000
#define SV_SOUND_OUTPUT_FREQUENCY 44100
#define SV_LENGTH_COUNTER_PERIOD 65536

typedef enum {
    DUTY_12_5, DUTY_25, DUTY_50, DUTY_75
} duty_cycle_t;

typedef struct {
    // Registers
    uint8_t regs[4];

    // Internal state
    bool enabled;
    duty_cycle_t duty;
    uint8_t volume;
    uint16_t length;

    uint32_t period_cycles;
    uint32_t cycle_count;
    uint32_t length_cycle_count;
    bool wave_output;
} sv_channel_t;

typedef struct {
    // Registers
    uint8_t regs[3];

    // Internal state
    bool enabled;
    bool continuous_mode;
    bool lfsr_mode; // 0 for 7-bit, 1 for 15-bit
    bool left_output, right_output;
    uint8_t volume;
    uint16_t length;

    uint32_t period_cycles;
    uint32_t cycle_count;
    uint32_t length_cycle_count;
    uint16_t lfsr;
} sv_noise_channel_t;

typedef struct {
    // Registers
    uint8_t regs[5];

    // Internal state
    bool triggered;
    bool left_output, right_output;
    uint8_t rom_bank;
    uint16_t start_address;
    uint16_t length;

    uint32_t period_cycles;
    uint32_t cycle_count;
    uint16_t current_address;
    uint32_t data_byte_pos;
    uint8_t current_byte;
    bool high_nibble;
} sv_dma_channel_t;


static sv_channel_t channels[2];
static sv_noise_channel_t noise_channel;
static sv_dma_channel_t dma_channel;

static double audio_cycle_accumulator = 0.0;
static const double cycles_per_audio_sample = (double)SV_MASTER_CLOCK / SV_SOUND_OUTPUT_FREQUENCY;


inline void sound_init() {
    memset(channels, 0, sizeof(channels));
    memset(&noise_channel, 0, sizeof(noise_channel));
    memset(&dma_channel, 0, sizeof(dma_channel));
    noise_channel.lfsr = 0x7FFF;
}

inline void sound_wave_write(int ch_idx, int reg_idx, uint8_t val) {
    sv_channel_t *ch = &channels[ch_idx];
    ch->regs[reg_idx] = val;

    switch (reg_idx) {
        case 0: // Flow
        case 1: // Fhigh
        {
            uint16_t freq_val = (ch->regs[1] & 0x7) << 8 | ch->regs[0];
            ch->period_cycles = (freq_val + 1) * 32;
            break;
        }
        case 2: // Vol_Duty
            ch->enabled = (val & 0x40) != 0;
            ch->duty = (duty_cycle_t)((val >> 4) & 3);
            ch->volume = val & 0xF;
            break;
        case 3: // Length
            ch->length = val;
            if (!ch->enabled) {
                ch->wave_output = true; // Start sound
            }
            break;
    }
}

inline void sound_noise_write(int reg_idx, uint8_t val) {
    noise_channel.regs[reg_idx] = val;
    switch (reg_idx) {
        case 0: // Freq_Vol
        {
            uint8_t freq_val = val >> 4;
            noise_channel.volume = val & 0xF;
            const uint32_t divisors[] = {8, 32, 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768, 65536, 131072, 65536, 131072};
            noise_channel.period_cycles = divisors[freq_val];
            break;
        }
        case 1: // Length
            noise_channel.length = val;
            break;
        case 2: // Control
            noise_channel.lfsr_mode = (val & 8) != 0; // Bit 3 in MESS
            noise_channel.left_output = (val & 4) != 0;
            noise_channel.right_output = (val & 2) != 0;
            noise_channel.continuous_mode = (val & 1) != 0;
            noise_channel.lfsr = 0x7FFF;
            break;
    }
}

inline void sound_dma_write(int reg_idx, uint8_t val) {
    dma_channel.regs[reg_idx] = val;
    switch (reg_idx) {
        case 0: // Addrlow
        case 1: // Addrhigh
            dma_channel.start_address = dma_channel.regs[1] << 8 | dma_channel.regs[0];
            break;
        case 2: // Length
            dma_channel.length = val ? val * 16 : 4096;
            break;
        case 3: // Control
            dma_channel.rom_bank = (val >> 4) & 7;
            dma_channel.left_output = (val & 4) != 0;
            dma_channel.right_output = (val & 2) != 0;
            const int divisors[] = {256, 512, 1024, 2048};
            dma_channel.period_cycles = divisors[val & 3];
            break;
        case 4: // Trigger
            if (val & 0x80) {
                dma_channel.triggered = true;
                dma_channel.current_address = dma_channel.start_address;
                dma_channel.data_byte_pos = 0;
                dma_channel.high_nibble = true;
            }
            break;
    }
}

void sound_run(int cycles, int16_t* audio_buffer, int& sample_index);

#endif //SOUND_H
