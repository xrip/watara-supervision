#include "sound.h"
#include <cstring>

extern uint8_t ROM[];
extern size_t rom_size;

// DMA audio has its own banking scheme
uint8_t read_rom_byte_for_audio(uint8_t audio_bank, uint16_t address) {
    if (address < 0x8000) {
        // Should not happen for DMA audio
        return 0;
    }
    if (address >= 0xC000) {
        // C000-FFFF is fixed to the last bank of the ROM, audio DMA can't override this.
        return Rd6502(address);
    }
    // 8000-BFFF is bankable
    uint32_t rom_addr = (audio_bank * 16384) + (address - 0x8000);
    if (rom_addr < rom_size) {
        return ROM[rom_addr];
    }
    return 0;
}

static void update_square_wave(sv_channel_t* ch, int cycles) {
    if (!ch->enabled && ch->length == 0) {
        ch->wave_output = false;
        return;
    }
    if (ch->period_cycles == 0) return;

    ch->length_cycle_count += cycles;
    while (ch->length_cycle_count >= SV_LENGTH_COUNTER_PERIOD) {
        ch->length_cycle_count -= SV_LENGTH_COUNTER_PERIOD;
        if (ch->length > 0) {
            ch->length--;
        }
    }

    // This is a simplification. The duty cycle is not just on/off.
    // For now, we'll just toggle the output.
    ch->cycle_count += cycles;
    uint32_t half_period = ch->period_cycles / 2; // Simplification for 50% duty
    if (half_period == 0) half_period = 1;
    while (ch->cycle_count >= half_period) {
        ch->cycle_count -= half_period;
        ch->wave_output = !ch->wave_output;
    }
}

static void update_noise_channel(int cycles) {
    if (noise_channel.period_cycles == 0) return;
    if (!noise_channel.continuous_mode && noise_channel.length == 0) return;

    noise_channel.length_cycle_count += cycles;
    while (noise_channel.length_cycle_count >= SV_LENGTH_COUNTER_PERIOD) {
        noise_channel.length_cycle_count -= SV_LENGTH_COUNTER_PERIOD;
        if (noise_channel.length > 0) {
            noise_channel.length--;
        }
    }

    noise_channel.cycle_count += cycles;
    while (noise_channel.cycle_count >= noise_channel.period_cycles) {
        noise_channel.cycle_count -= noise_channel.period_cycles;

        uint16_t feedback;
        if (noise_channel.lfsr_mode) { // 15-bit
            feedback = ((noise_channel.lfsr >> 14) ^ (noise_channel.lfsr >> 13)) & 1;
            noise_channel.lfsr = (noise_channel.lfsr >> 1) | (feedback << 14);
        } else { // 7-bit
            feedback = ((noise_channel.lfsr >> 6) ^ (noise_channel.lfsr >> 5)) & 1;
            noise_channel.lfsr = (noise_channel.lfsr >> 1) | (feedback << 6);
        }
    }
}

static void update_dma_channel(int cycles) {
    if (!dma_channel.triggered || dma_channel.period_cycles == 0) return;
    if (dma_channel.data_byte_pos >= dma_channel.length) {
        dma_channel.triggered = false;
        return;
    }

    dma_channel.cycle_count += cycles;
    while (dma_channel.cycle_count >= dma_channel.period_cycles) {
        dma_channel.cycle_count -= dma_channel.period_cycles;

        if (dma_channel.data_byte_pos >= dma_channel.length) {
            dma_channel.triggered = false;
            break;
        }

        if (dma_channel.high_nibble) {
            dma_channel.current_byte = read_rom_byte_for_audio(dma_channel.rom_bank, dma_channel.current_address);
            dma_channel.current_address++;
        }
        dma_channel.high_nibble = !dma_channel.high_nibble;
        if (dma_channel.high_nibble) {
             dma_channel.data_byte_pos++;
        }
    }
}

void sound_run(int cycles, int16_t* audio_buffer, int& sample_index) {
    update_square_wave(&channels[0], cycles);
    update_square_wave(&channels[1], cycles);
    update_noise_channel(cycles);
    update_dma_channel(cycles);

    audio_cycle_accumulator += cycles;
    while(audio_cycle_accumulator >= cycles_per_audio_sample) {
        audio_cycle_accumulator -= cycles_per_audio_sample;

        int16_t left_sample = 0;
        int16_t right_sample = 0;

        // CH1 (Right)
        if (channels[0].wave_output) {
            right_sample += channels[0].volume;
        }
        // CH2 (Left)
        if (channels[1].wave_output) {
            left_sample += channels[1].volume;
        }

        // Noise
        if ((noise_channel.lfsr & 1) && (noise_channel.continuous_mode || noise_channel.length > 0)) {
            if (noise_channel.left_output) left_sample += noise_channel.volume;
            if (noise_channel.right_output) right_sample += noise_channel.volume;
        }

        // DMA
        if (dma_channel.triggered) {
            uint8_t nibble = dma_channel.high_nibble ? (dma_channel.current_byte >> 4) : (dma_channel.current_byte & 0xF);
            if (dma_channel.left_output) left_sample += nibble;
            if (dma_channel.right_output) right_sample += nibble;
        }

        // Clipping and scaling
        if (left_sample > 15) left_sample = 15;
        if (right_sample > 15) right_sample = 15;

        if (sample_index < AUDIO_BUFFER_LENGTH * 2) {
            audio_buffer[sample_index++] = left_sample * 1024; // Scale to 16-bit
            audio_buffer[sample_index++] = right_sample * 1024;
        }
    }
}
