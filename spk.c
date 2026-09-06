// spk.c — MAX98357A earpiece output.
//
// Signal path:
//   GPIO12 (DOUT) -> MAX98357A DIN (U32, upper handset board)
//   BCLK/LRCLK are the SAME lines the mic runs on; the PIO state machine in
//   mic.c is full duplex and clocks both directions. mic_init() must run first.
//
// The amp's SD_MODE sits on a bare 1 M pull-up (see schematics/), which selects
// (L+R)/2 mode -- it averages the two slots rather than picking one. So we write
// the SAME sample into both slots: full amplitude, and correct regardless of how
// SD_MODE is strapped on a future revision.
//
// A TX DMA pair ping-pongs blocks into the PIO TX FIFO, mirroring the mic's RX
// side. It uses DMA_IRQ_1 because mic.c claims DMA_IRQ_0 exclusively.
//
// ---- FULL-DUPLEX NOISE — READ BEFORE TRUSTING A MEASUREMENT ----------------
// Driving DOUT puts a second switching signal on the same handset cable that
// carries DIN, which is precisely the coupling path that produced ~290 bit
// errors/sec before the BCLK and slew-rate fixes. Expect the mic's error rate to
// be WORSE while the earpiece is active than while it is idle.
//
// The instrument for this already exists: run `DECLICK OFF`, then `MIC` with the
// tone off and again with it on, and compare `clicks=`. That isolates electrical
// crosstalk from the acoustic path. Two further mechanisms to keep apart:
//   - class-D switching (~300 kHz) from the amp coupling back into the mic
//   - plain acoustics: earpiece into microphone, i.e. the handset howling
// Only the first is a firmware/layout problem; the second is a sidetone gain
// question and belongs with the DSP, not here.

#include "spk.h"
#include "mic.h"
#include "pins.h"
#include "pico/stdlib.h"
#include "hardware/pio.h"
#include "hardware/dma.h"

#define WORDS_PER_BLOCK  (SPK_BLOCK_FRAMES * 2u)     // both slots per frame

// Where the 24-bit sample sits in a 32-bit slot: D23..D0 in bits 31..8, then 8
// bits of zero padding. If the earpiece is grossly distorted or the level is
// wildly wrong, this constant is the first suspect.
//
// This was 7 (one explicit dummy bit of I2S delay, then D23..D0 in bits 30..7)
// until 2026-09-06. It moved to 8 together with the instruction reorder in
// i2s_duplex.pio: `out` now fires one cycle AFTER `in` rather than one cycle
// before, so the amp latches the bit driven one iteration earlier and TX is
// delayed by exactly one bit. Placing the sample one bit earlier in the word
// cancels that, and the I2S delay bit becomes implicit in the transport instead
// of explicit in the word -- the on-air framing is unchanged either way.
//
// THESE TWO MUST MOVE TOGETHER. Change the PIO ordering without this and the
// earpiece plays every sample halved and sign-mangled; change this without the
// PIO and it doubles into clipping. Read the long note at the top of the .pio
// file for why the reorder exists at all (DOUT crosstalk onto DIN).
#define SPK_DATA_SHIFT   8

static uint32_t s_blk[2][WORDS_PER_BLOCK];
static volatile int      s_refill  = -1;    // block index needing data, -1 = none
static volatile uint32_t s_under   = 0;
static int  s_dma_a = -1, s_dma_b = -1;
static bool s_running = false;

// ---- source ----------------------------------------------------------------
static volatile spk_src_t s_src   = SPK_SILENT;

// Elastic buffer for USB playback. The host's frame clock and our PIO clock are
// independent, so the fill level drifts; we absorb it by dropping when full and
// repeating the last sample when dry, both counted. ~2 samples/sec, inaudible.
#define URB_LEN 512u                                  // power of two, 21 ms at 24 kHz
static int16_t  s_urb[URB_LEN];
static volatile uint32_t s_uhead = 0, s_utail = 0;
static volatile uint32_t s_uover = 0, s_uunder = 0;
static int16_t  s_ulast = 0;
// Master output level, applied to EVERY source so the tone obeys it too.
// The MAX98357A's minimum hardware gain is 3 dB (R43 = 100K; the other options
// are 6/9/12/15 dB), which is still far too loud for something held against an
// ear. There is nothing left to trim on the board, so the attenuation has to
// live here. 25% amplitude is about -12 dB and is a starting point, not gospel.
#define SPK_VOL_DEFAULT_PCT 25
static volatile int32_t s_master_q15 = (32768 * SPK_VOL_DEFAULT_PCT) / 100;
static volatile int     s_master_pct = SPK_VOL_DEFAULT_PCT;

// ---- playback voicing -------------------------------------------------------
// The earpiece is a small, hard-mounted receiver with no low end and a peaky top
// -- "tinny". Rolling the treble off costs nothing and is what a real telephone
// receiver does anyway. Coefficients are for 24 kHz; see the note on the capture
// side about regenerating them if the sample rate moves.
//   WARM  single-pole LP, pole at 3 kHz: -0.4 dB at 1k, -4.1 at 4k, -7.5 at 8k
//         (the pole is preserved across the rate change; the measured points move
//          slightly because 8 kHz sits differently against Nyquist at 24 kHz)
//   PHONE the same voicing the capture path uses -- keep these two in step with
//         BP_A_HP_PHONE / BP_A_LP_PHONE in usb_audio.c
#define SPK_A_LP_WARM    35656
#define SPK_A_HP_PHONE    3197
#define SPK_A_LP_PHONE   53047

static volatile spk_voice_t s_voice = SPK_VOICE_WARM;
static int64_t v_lp1, v_lp2, v_hp1, v_hp2;

// s += alpha*(x - s). Q16 state in 64-bit; see the identical helper in usb_audio.c.
static inline int32_t onepole(int64_t *st, int32_t x, int32_t a) {
    *st += ((((int64_t)x << 16) - *st) * a) >> 16;
    return (int32_t)(*st >> 16);
}

static inline int32_t voice(int32_t x) {
    switch (s_voice) {
        case SPK_VOICE_WARM:
            return onepole(&v_lp1, x, SPK_A_LP_WARM);
        case SPK_VOICE_PHONE:
            x -= onepole(&v_hp1, x, SPK_A_HP_PHONE);
            x -= onepole(&v_hp2, x, SPK_A_HP_PHONE);
            x  = onepole(&v_lp1, x, SPK_A_LP_PHONE);
            x  = onepole(&v_lp2, x, SPK_A_LP_PHONE);
            return x;
        default:
            return x;
    }
}

void spk_set_voice(spk_voice_t v) {
    if (v != s_voice) v_lp1 = v_lp2 = v_hp1 = v_hp2 = 0;   // no stale history
    s_voice = v;
}
spk_voice_t spk_voice(void) { return s_voice; }
const char *spk_voice_name(void) {
    return (s_voice == SPK_VOICE_FLAT) ? "flat"
         : (s_voice == SPK_VOICE_WARM) ? "warm" : "phone";
}

static volatile uint32_t  s_hz    = 0;
static volatile int       s_level = 0;      // 0..100 %FS
static uint32_t s_phase = 0, s_phase_inc = 0;

// Quarter-wave sine, 64 entries, Q15. Small table + symmetry beats dragging in
// sinf() for what is only a bring-up tone.
static const uint16_t sine_q15[65] = {
        0,   804,  1608,  2410,  3212,  4011,  4808,  5602,  6393,  7179,
     7962,  8739,  9512, 10278, 11039, 11793, 12539, 13279, 14010, 14732,
    15446, 16151, 16846, 17530, 18204, 18868, 19519, 20159, 20787, 21403,
    22005, 22594, 23170, 23731, 24279, 24811, 25329, 25832, 26319, 26790,
    27245, 27683, 28105, 28510, 28898, 29268, 29621, 29956, 30273, 30571,
    30852, 31113, 31356, 31580, 31785, 31971, 32137, 32285, 32412, 32521,
    32609, 32678, 32728, 32757, 32767
};

// phase: 0..0xFFFFFFFF over one cycle -> signed Q15 sine
static int32_t sine_lookup(uint32_t phase) {
    uint32_t q = (phase >> 30) & 3u;              // quadrant
    uint32_t i = (phase >> 24) & 0x3Fu;           // 0..63 within the quadrant
    int32_t v;
    switch (q) {
        case 0:  v =  (int32_t)sine_q15[i];        break;
        case 1:  v =  (int32_t)sine_q15[64u - i];  break;
        case 2:  v = -(int32_t)sine_q15[i];        break;
        default: v = -(int32_t)sine_q15[64u - i];  break;
    }
    return v;
}

// Push decoded 16-bit mono PCM from the USB OUT endpoint.
void spk_usb_push(const int16_t *pcm, size_t n) {
    for (size_t i = 0; i < n; i++) {
        uint32_t nh = (s_uhead + 1u) & (URB_LEN - 1u);
        if (nh == s_utail) { s_uover++; return; }      // full: drop the rest
        s_urb[s_uhead] = pcm[i];
        s_uhead = nh;
    }
}

void spk_usb_reset(void) { s_uhead = s_utail = 0; s_ulast = 0; }

size_t spk_usb_level(void) { return (size_t)((s_uhead - s_utail) & (URB_LEN - 1u)); }
uint32_t spk_usb_overruns(void)  { return s_uover; }
uint32_t spk_usb_underruns(void) { return s_uunder; }

static inline int16_t urb_pop(void) {
    if (s_utail == s_uhead) { s_uunder++; return s_ulast; }   // hold, don't click
    s_ulast = s_urb[s_utail];
    s_utail = (s_utail + 1u) & (URB_LEN - 1u);
    return s_ulast;
}

// DOUT stress pattern: RANDOM, but confined to the low bits, and anti-phase.
//
// Two failed designs got us here, both worth keeping written down.
//
// 1. Full-scale random, +v left / -v right. Cancels only while the slots stay
//    paired; the TX slot phase can slip a word and STAY slipped, after which
//    -v[n] meets +v[n+1] and the amp screams. Wrecked a 48 kHz sweep.
// 2. Constant magnitude, alternating sign, meant to cancel under any alignment.
//    It would have -- except the per-frame sign flip made the sequence
//    +a,-a,-a,+a,..., so a one-word slip pairs (-a,-a) and (+a,+a): the worst
//    case rather than the intended best. And even working, it measured a ~100x
//    WEAKER aggressor than random (2.3 vs 231 /Mframe of bucket-14 errors),
//    because a line that toggles every bit settles into a bounded oscillation,
//    while random data has quiet runs followed by full-amplitude edges. Run
//    length matters, not just transition count.
//
// So: random values (the aggressor that actually works), still anti-phase so it
// cancels when aligned -- but confined to the low STRESS_BITS bits so that when
// alignment slips the residual is ~1.6 %FS instead of full scale. The point is
// that correctness no longer DEPENDS on cancellation; misalignment degrades the
// silence gracefully instead of catastrophically.
//
// FULL SCALE, and the amplitude is not the lever it looked like.
//
// Narrowing the range was an attempt to make a slip survivable, and it works for
// that -- but it also guts the aggressor (18 bits measured 9.7 /Mframe against
// full scale's 231) and it never touched the actual leak. Measurement settles
// it: with the slots ALIGNED, full-scale stress leaves mic rms bit-identical to
// stress-off (0.150 both ways at 48 kHz). Cancellation is exact at any
// amplitude. Reducing amplitude only shrinks the damage while MISALIGNED, and
// pays for that with a useless aggressor.
//
// So run full scale, and treat misalignment as something to detect and recover
// from rather than to cushion. It is loudly self-announcing (mic rms jumps 100x)
// and a soft reboot restores alignment; the bench harness rejects such windows
// and reboots the board via `TRACE CLEAR` after repeated rejections.
#define STRESS_BITS  24
static uint32_t s_stress_rng = 0x12345678u;
static int      s_stress_pct = 0;
static inline uint32_t xs32(void) {
    uint32_t x = s_stress_rng;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return s_stress_rng = x;
}

void spk_stress(int level_pct) {
    if (level_pct < 0)   level_pct = 0;
    if (level_pct > 100) level_pct = 100;
    s_stress_pct = level_pct;
    s_src = level_pct ? SPK_STRESS : SPK_SILENT;
}
int spk_stress_pct(void) { return s_stress_pct; }

static void fill_block(uint32_t *w) {
    if (s_src == SPK_STRESS) {
        // Anti-phase: the amp averages the slots to zero and stays silent, while
        // DOUT sees a full-width random transition every frame. Deliberately
        // bypasses voice() and the master volume -- the electrical amplitude IS
        // the experiment, and filtering it would correlate successive samples and
        // reduce the bit toggling we are trying to maximise.
        for (uint32_t f = 0; f < SPK_BLOCK_FRAMES; f++) {
            int32_t v = (int32_t)(xs32() & ((1u << STRESS_BITS) - 1u))
                      - (int32_t)(1u << (STRESS_BITS - 1));
            v = (int32_t)(((int64_t)v * s_stress_pct) / 100);
            w[f * 2u]      = ((uint32_t)(( v) & 0x00FFFFFF)) << SPK_DATA_SHIFT;
            w[f * 2u + 1u] = ((uint32_t)((-v) & 0x00FFFFFF)) << SPK_DATA_SHIFT;
        }
        return;
    }
    if (s_src == SPK_USB) {
        for (uint32_t f = 0; f < SPK_BLOCK_FRAMES; f++) {
            int32_t s24 = (int32_t)urb_pop() << 8;     // 16-bit -> 24-bit
            s24 = voice(s24);
            s24 = (int32_t)(((int64_t)s24 * s_master_q15) >> 15);
            uint32_t word = ((uint32_t)(s24 & 0x00FFFFFF)) << SPK_DATA_SHIFT;
            w[f * 2u] = word; w[f * 2u + 1u] = word;
        }
        return;
    }
    if (s_src == SPK_SILENT || s_level <= 0) {
        for (uint32_t i = 0; i < WORDS_PER_BLOCK; i++) w[i] = 0;
        return;
    }
    for (uint32_t f = 0; f < SPK_BLOCK_FRAMES; f++) {
        int32_t s = sine_lookup(s_phase);                    // Q15
        s_phase += s_phase_inc;
        // Q15 -> 24-bit, scaled by level%. 32767 * 8388607 needs 64-bit.
        int32_t s24 = (int32_t)(((int64_t)s * MIC_FULL_SCALE / 32767) * s_level / 100);
        s24 = voice(s24);
        s24 = (int32_t)(((int64_t)s24 * s_master_q15) >> 15);
        uint32_t word = ((uint32_t)(s24 & 0x00FFFFFF)) << SPK_DATA_SHIFT;
        w[f * 2u]      = word;                               // left slot
        w[f * 2u + 1u] = word;                               // right slot (SD_MODE averages)
    }
}

// ---- DMA -------------------------------------------------------------------
static void spk_dma_isr(void) {
    if (dma_hw->ints1 & (1u << s_dma_a)) {
        dma_hw->ints1 = 1u << s_dma_a;
        if (s_refill >= 0) s_under++;            // previous block never refilled
        s_refill = 0;
        dma_channel_set_read_addr(s_dma_a, s_blk[0], false);
    }
    if (dma_hw->ints1 & (1u << s_dma_b)) {
        dma_hw->ints1 = 1u << s_dma_b;
        if (s_refill >= 0) s_under++;
        s_refill = 1;
        dma_channel_set_read_addr(s_dma_b, s_blk[1], false);
    }
}

void spk_init(void) {
    PIO  pio = mic_pio();
    uint sm  = mic_sm();

    for (uint32_t i = 0; i < WORDS_PER_BLOCK; i++) { s_blk[0][i] = 0; s_blk[1][i] = 0; }

    s_dma_a = dma_claim_unused_channel(true);
    s_dma_b = dma_claim_unused_channel(true);

    dma_channel_config ca = dma_channel_get_default_config(s_dma_a);
    channel_config_set_transfer_data_size(&ca, DMA_SIZE_32);
    channel_config_set_read_increment(&ca, true);
    channel_config_set_write_increment(&ca, false);
    channel_config_set_dreq(&ca, pio_get_dreq(pio, sm, true));   // true = TX
    channel_config_set_chain_to(&ca, s_dma_b);
    dma_channel_configure(s_dma_a, &ca, &pio->txf[sm], s_blk[0], WORDS_PER_BLOCK, false);

    dma_channel_config cb = dma_channel_get_default_config(s_dma_b);
    channel_config_set_transfer_data_size(&cb, DMA_SIZE_32);
    channel_config_set_read_increment(&cb, true);
    channel_config_set_write_increment(&cb, false);
    channel_config_set_dreq(&cb, pio_get_dreq(pio, sm, true));
    channel_config_set_chain_to(&cb, s_dma_a);
    dma_channel_configure(s_dma_b, &cb, &pio->txf[sm], s_blk[1], WORDS_PER_BLOCK, false);

    // DMA_IRQ_1: mic.c owns DMA_IRQ_0 exclusively.
    dma_channel_set_irq1_enabled(s_dma_a, true);
    dma_channel_set_irq1_enabled(s_dma_b, true);
    irq_set_exclusive_handler(DMA_IRQ_1, spk_dma_isr);
    irq_set_enabled(DMA_IRQ_1, true);

    dma_channel_start(s_dma_a);
    s_running = true;
}

void spk_task(void) {
    int idx = s_refill;
    if (idx < 0) return;
    s_refill = -1;                    // release the slot before the slow part
    fill_block(s_blk[idx]);
}

void spk_tone(uint32_t hz, int level_pct) {
    if (level_pct < 0)   level_pct = 0;
    if (level_pct > 100) level_pct = 100;
    // Live rate, not the macro: SISWEEP moves the I2S clock at runtime, so the
    // phase step has to be computed against the rate in force NOW or the tone
    // lands an octave out. It is a snapshot -- a later rate change detunes an
    // already-running tone until spk_tone() is called again, which is why
    // si_sweep_enter_step() re-issues it at every step.
    uint32_t fs = mic_sample_rate_hz();
    if (hz > fs / 2u) hz = fs / 2u;                                   // no aliasing

    // phase step for one cycle per (fs/hz) samples, in 32-bit phase units
    s_phase_inc = (uint32_t)(((uint64_t)hz << 32) / fs);
    s_hz    = hz;
    s_level = level_pct;
    s_src   = (hz && level_pct) ? SPK_TONE : SPK_SILENT;
}

void spk_silence(void) { s_src = SPK_SILENT; s_level = 0; }

void spk_set_volume_pct(int pct) {
    if (pct < 0)   pct = 0;
    if (pct > 100) pct = 100;
    s_master_pct = pct;
    s_master_q15 = (32768 * pct) / 100;
}
int spk_volume_pct(void) { return s_master_pct; }

void spk_usb_enable(bool on) {
    // SPK_STRESS wins. A host opening the playback stream used to steal s_src
    // silently, so a bench run could believe it was driving DOUT with the
    // anti-phase pattern while the earpiece was actually playing whatever the
    // host sent -- audible, acoustically coupled into the mic, and invisible in
    // the telemetry because the DSTRESS ACK had already been printed. That cost
    // a whole 48 kHz pad sweep. The stress generator is a deliberate bench mode;
    // nothing gets to override it except turning it off.
    if (on) {
        spk_usb_reset();
        if (s_src != SPK_STRESS) s_src = SPK_USB;
    } else if (s_src == SPK_USB) {
        s_src = SPK_SILENT;
    }
}

spk_src_t spk_source(void)    { return s_src; }
uint32_t  spk_tone_hz(void)   { return s_hz; }
int       spk_level(void)     { return s_level; }
uint32_t  spk_underruns(void) { return s_under; }
