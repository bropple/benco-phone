// mic.h — ICS-43434 I2S microphone capture (PIO + DMA).
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

// Sample rate drives EVERYTHING downstream: BCLK is fs*64, the USB endpoint size,
// the DMA block length, and the band-pass coefficients in usb_audio.c.
//
// 48 kHz -> 16 kHz was the original signal-integrity fix. 16 kHz -> 24 kHz on
// 2026-09-06, once the cable was measured rather than assumed. 24 kHz is IN SPEC
// (the ICS-43434 wants 23 kHz to 51.6 kHz; 16 kHz sat below that floor and relied
// on this particular part not dropping into sleep), and BCLK is 1.536 MHz, still
// half the original 3.072 MHz.
//
// Why 24 and not 32 or 48: the aggressor is DOUT, and it is SYNCHRONOUS with the
// DIN latch — one PIO cycle apart, see i2s_duplex.pio. Measured with the earpiece
// clocking, detections above the noise floor went 779/Mframe at 48 kHz, 14.8 at
// 32 kHz, and ZERO at 24 kHz. That one-cycle gap is 81 ns at 48 kHz and 163 ns at
// 24 kHz, so the cable's ringing needs somewhere between 122 and 163 ns to settle.
// Full write-up in CLAUDE.md.
//
// Changing this is a COMPILE ERROR until the band-pass coefficients in usb_audio.c
// (and the earpiece voicing in spk.c) are regenerated for the new rate.
#define MIC_SAMPLE_RATE_HZ  24000u

// Bounds for the runtime override below. The low end is well under anything
// usable and exists only so a fat-fingered RATE cannot stall the state machine;
// the high end is the ICS-43434's specified 51.6 kHz ceiling rounded down.
#define MIC_RATE_MIN_HZ     8000u
#define MIC_RATE_MAX_HZ     48000u

// Boot pad settings for BCLK / LRCLK / DOUT. 4 mA + FAST slew. Note SLOW is the
// RP2040 reset default, so the old "2 mA + slow slew" setting only ever changed
// the drive strength -- fast slew was never actually tried until 2026-09-06.
// This is the configuration every clean measurement in CLAUDE.md was taken under,
// with the 33R series resistors fitted; ship what was measured.
// BCLK/LRCLK want the WEAKEST drive, and DOUT (below) wants a strong one. That is
// not a contradiction -- it falls out of when each aggressor fires relative to the
// DIN latch.
//
// Measured 2026-09-06 at 48 kHz (where errors are visible at all), full-scale
// DSTRESS, 90 s windows, 3 reps, >=bucket14 per Mframe:
//     2 mA fast : 10.1   <- best
//     4 mA fast : 15.6
//     8 mA fast : 17.4
//    12 mA fast : 19.7   <- worst
// Monotonic, and it SURVIVED an order-reversal control: sweeping the settings in
// alternating directions left the ranking intact while position-within-run
// explained nothing (position means 12.8-17.2, no trend). That control matters --
// the first version of this measurement ran the settings in a fixed order and the
// apparent trend was almost entirely a time drift.
//
// Why weak wins here: the DIN latch IS the BCLK rising edge, so clock crosstalk
// couples in at exactly the sampling instant. Less drive, less coupling. There is
// no settling-time argument to trade against, because the edge in question is the
// one we sample on.
//
// Verified safe at the shipping rate: 2 mA at 24 kHz gives meas=24001, rms at the
// noise floor and ZERO detections with the aggressor at full scale. A weak clock
// being marginal for the mic would show up as MORE corruption, not less -- and
// 2 mA is also the best setting at 48 kHz, i.e. at twice the shipping BCLK.
#define MIC_PAD_DEFAULT_MA   2u
#define MIC_PAD_DEFAULT_SLOW false

// DOUT wants a STRONG drive -- the opposite of the clocks above, for a reason.
//
// Measured 2026-09-06 at 48 kHz, full-scale DSTRESS, 90 s windows, 3 reps,
// >=bucket14 per Mframe:
//     2 mA fast : 22.0   <- clearly worst; its BEST window (20) is worse than
//                           every other setting's WORST window (19)
//     4 mA fast : 16.0
//     8 mA fast : 15.4
//    12 mA fast : 15.1
//    12 mA slow : 15.5
// So the finding is a single negative: do not use 2 mA. Everything from 4 to
// 12 mA, fast or slow, is indistinguishable (means 15.1-16.0, overlapping
// ranges) -- this is NOT a measured optimum, and 12 mA is not special.
//
// Why strong wins here: DOUT's edge fires three PIO cycles BEFORE the latch
// (see i2s_duplex.pio), so a weak, high-impedance pad is over-damped and still
// settling when DIN is sampled. Strong drive settles inside the window.
//
// Note this is measured at 48 kHz because 24 kHz shows ZERO errors at any pad
// setting -- there is nothing there to optimise. Treat these as margin, not as a
// fix for anything currently broken at the shipping rate.
#define MIC_DOUT_DEFAULT_MA   12u
#define MIC_DOUT_DEFAULT_SLOW false

// Frames per DMA block. 32 frames = 1.33 ms at 24 kHz; ping-pong buffering gives
// mic_task() a full block period to consume one before it's refilled.
#define MIC_BLOCK_FRAMES    32u

// Blocks discarded after startup while the mic's output settles (~50 ms).
#define MIC_SETTLE_BLOCKS   25u

// Full-scale magnitude of a 24-bit sample.
#define MIC_FULL_SCALE      8388607

// Log2 buckets for the click-amplitude histogram: bucket N holds detections whose
// deviation from the window median landed in [2^N, 2^(N+1)). 25 covers the whole
// 24-bit range. A single flipped bit N produces a deviation of very nearly 2^N, so
// real cable errors pile into a few high buckets while the declicker's own
// false-alarm floor sits down among the low ones -- which is the whole point:
// the raw count cannot tell those two populations apart, and this can.
#define MIC_CLICK_BINS 25u

typedef struct {
    uint32_t clicks;      // impulsive single-bit errors repaired by the declicker
    uint32_t blocks;      // blocks decoded since the last read
    int32_t  peak;        // peak |sample| over those blocks (0..MIC_FULL_SCALE)
    int32_t  rms;         // RMS over those blocks
    uint32_t overruns;    // DMA blocks lost because mic_task() was too slow
    uint32_t dropped;     // mono samples dropped because the FIFO was full
    uint32_t elapsed_us;  // wall time covered by this interval, for clicks/sec
    uint32_t click_hist[MIC_CLICK_BINS];  // log2(deviation) distribution of the clicks
    int32_t  click_max;   // largest single deviation seen, 24-bit units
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
// cable induces on DIN. On by default. Turning it OFF stops the repair but NOT
// the detection, so `MIC clicks=` still reports the raw cable error rate -- that
// is the whole point of the switch.
void     mic_set_declick(bool en);
bool     mic_declick(void);

// ---- signal-integrity bench knobs ------------------------------------------
// Live BCLK/edge-rate controls for SISWEEP. See the long note in mic.c: these
// move the mic clock only, while every downstream stage stays built for
// MIC_SAMPLE_RATE_HZ, so an override pitch-shifts audio and is a measurement
// mode rather than an operating one.
void     mic_set_sample_rate_hz(uint32_t fs);   // clamped to MIC_RATE_MIN/MAX_HZ
void     mic_set_pad_drive(uint32_t ma, bool slow);   // BCLK + LRCLK only
void     mic_set_dout_drive(uint32_t ma, bool slow);  // DOUT alone (the aggressor)
uint32_t mic_pad_ma(void);
bool     mic_pad_slow(void);
uint32_t mic_dout_ma(void);
bool     mic_dout_slow(void);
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
