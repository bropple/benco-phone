// mic.h — ICS-43434 I2S microphone capture (PIO + DMA).
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

// Sample rate drives EVERYTHING downstream: BCLK is fs*64, the USB endpoint size,
// the DMA block length, and the band-pass coefficients in usb_audio.c.
//
// Dropped from 48 kHz to 16 kHz to fix signal integrity on the long handset cable.
// Bench analysis of a capture found ~230-290 single-bit errors/sec on DIN, 1-3
// samples wide, 84% of them during speech, amplitudes clustered on powers of two.
// fs*64 puts BCLK at 1.024 MHz instead of 3.072 MHz — a 3x slower edge rate.
//
// !! OUT OF SPEC !!  The ICS-43434 datasheet specifies 23 kHz to 51.6 kHz, and
// below roughly 20 kHz WS these parts can drop into sleep and emit nothing. If
// `MIC` reports peak=0 while blocks climbs, set this to 24000u: still in spec,
// still halves BCLK to 1.536 MHz. Changing it is a COMPILE ERROR until the
// band-pass coefficients in usb_audio.c are regenerated for the new rate.
#define MIC_SAMPLE_RATE_HZ  16000u

// Frames per DMA block. 32 frames = 2 ms at 16 kHz; ping-pong buffering gives
// mic_task() a full block period to consume one before it's refilled.
#define MIC_BLOCK_FRAMES    32u

// Blocks discarded after startup while the mic's output settles (~50 ms).
#define MIC_SETTLE_BLOCKS   25u

// Full-scale magnitude of a 24-bit sample.
#define MIC_FULL_SCALE      8388607

typedef struct {
    uint32_t clicks;      // impulsive single-bit errors repaired by the declicker
    uint32_t blocks;      // blocks decoded since the last read
    int32_t  peak;        // peak |sample| over those blocks (0..MIC_FULL_SCALE)
    int32_t  rms;         // RMS over those blocks
    uint32_t overruns;    // DMA blocks lost because mic_task() was too slow
    uint32_t dropped;     // mono samples dropped because the FIFO was full
} mic_stats_t;

void     mic_init(void);                 // start PIO + DMA capture (run before spk_init)

// The I2S state machine is full duplex and lives here; spk.c attaches its TX DMA
// to the same SM. Only valid after mic_init().
#include "hardware/pio.h"
PIO      mic_pio(void);
uint     mic_sm(void);
void     mic_task(void);                 // decode completed blocks; call from main loop
bool     mic_running(void);
uint32_t mic_sample_rate_hz(void);

// Read accumulated level stats and reset the accumulators.
void     mic_stats_read(mic_stats_t *out);

// Mono sample FIFO. Off by default — nothing consumes audio yet, and an
// unconsumed FIFO would just report endless drops. The UAC1 stage turns it on.
void     mic_capture_enable(bool en);
bool     mic_capture_enabled(void);

// Median declicker: repairs the impulsive single-bit errors that the long handset
// cable induces on DIN. On by default; turn it off to measure the raw error rate.
void     mic_set_declick(bool en);
bool     mic_declick(void);
size_t   mic_read(int32_t *dst, size_t max);   // returns samples actually read
size_t   mic_available(void);

// ---- bring-up diagnostics --------------------------------------------------
// Undecoded 32-bit slot words from the most recent block, L/R interleaved, so
// the bit alignment can be checked against the note in i2s_mic.pio.
#define MIC_RAW_SNAP 16u
size_t   mic_raw_snapshot(uint32_t *dst, size_t max);

// Per-bit-position 1-counts over the most recent block, for the mic's slot only.
// bitcount[31] is the MSB of the captured word. Total samples in that block is
// MIC_BLOCK_FRAMES, so a bit that is always 0 (or always 1) reads 0 (or 96).
void     mic_bit_histogram(uint16_t out[32]);
