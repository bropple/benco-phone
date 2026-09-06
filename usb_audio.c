// usb_audio.c — UAC2 mono microphone endpoint.
//
// Pulls 24-bit samples out of mic.c's FIFO, conditions them, and hands 16-bit
// PCM to TinyUSB's isochronous IN endpoint once per USB frame.
//
// Signal conditioning, in order:
//   1. DC block. The ICS-43434 has no DC blocking in hardware and sits about
//      -3900 counts off zero (measured). A leaky-integrator estimate of the DC
//      level is subtracted; tau = 2048 samples (~85 ms at 24 kHz, corner ~1.9 Hz) so it
//      removes the offset without touching speech.
//   2. Gain, then 24 -> 16 bit with saturation. See USB_AUDIO_GAIN_DEFAULT.
//
// Clock domains: the mic is clocked by the RP2040's own PIO divider and the USB
// frame rate comes from the host, so the two drift apart. At 24 kHz the 16.8
// fixed-point divider lands on 20+88/256, giving ~24001.5 Hz -- about
// +1.5 samples/sec (bench `MIC` reports `meas 24001`). Every packet is
// nevertheless a FIXED 24 samples; the drift is shed by discarding surplus
// backlog from the mic FIFO rather than by varying the packet length.
//
// Fixed-size packets are deliberate. TinyUSB arms the first iso packet from
// inside SET_INTERFACE (audio_device.c:1899) -- before tud_audio_set_itf_cb at
// :1951 -- so a variable-length scheme emits its very first, possibly ZERO
// length, packet from within a control transfer. Keep every packet the same
// size and keep mic capture free-running so that first packet is always real.

#include "tusb.h"
#include "usb_audio.h"
#include "mic.h"
#include "spk.h"
#include "trace.h"
#include "hardware/structs/usb.h"
#include "hardware/structs/usb_dpram.h"

#if !BENCO_USB_AUDIO
// Audio compiled out (-DBENCO_USB_AUDIO=0): keep the accessors so main.c and the
// CDC command table don't need conditionals.
void     usb_audio_init(void)        {}
bool     usb_audio_streaming(void)   { return false; }
bool     usb_audio_muted(void)       { return false; }
void     usb_audio_set_gain(int g)   { (void)g; }
int      usb_audio_gain(void)        { return 0; }
uint32_t usb_audio_frames(void)      { return 0; }
uint32_t usb_audio_underruns(void)   { return 0; }
uint32_t usb_audio_drift_drops(void) { return 0; }
uint32_t usb_audio_ep_recoveries(void) { return 0; }
void     usb_audio_task(void)        {}
bool     usb_audio_out_streaming(void){ return false; }
bool     usb_audio_out_muted(void)   { return false; }
uint32_t usb_audio_out_frames(void)  { return 0; }
void     usb_audio_set_band(band_mode_t m) { (void)m; }
band_mode_t usb_audio_band(void)      { return BAND_OFF; }
const char *usb_audio_band_name(void) { return "off"; }
int      usb_audio_volume_db(void)    { return 0; }
#else

// 24 samples/frame nominal at 24 kHz; the endpoint has room for one spare.
#define SAMPLES_NOMINAL  (CFG_TUD_AUDIO_FUNC_1_SAMPLE_RATE / 1000u)
#define SAMPLES_MAX      (CFG_TUD_AUDIO_EP_SZ_IN / CFG_TUD_AUDIO_FUNC_1_N_BYTES_PER_SAMPLE_TX)
// Backlog we allow before shedding drift. This must clear the NATURAL oscillation
// of the FIFO, not just the drift: mic.c delivers 32 mono samples at a time (one
// 1.33 ms DMA block) while USB drains 24 per frame, so the level normally
// sawtooths. A high-water mark close to that range sheds good samples on every
// peak -- measured 607 discards in 10 s at 3 ms, ~30x the true drift rate, back
// when this ran at 48 kHz. 6 ms leaves the sawtooth room, so only genuine drift
// is shed.
#define FIFO_HIGH_WATER  (SAMPLES_NOMINAL * 6u)     // ~6 ms of backlog

#define DC_SHIFT         11                          // tau = 2048 samples (~85 ms at 24 kHz)

// ---- telephone band-pass ----------------------------------------------------
// 300 Hz - 3400 Hz, built from four one-pole sections (two high-pass, two
// low-pass). No coefficient table, cannot ring, cannot go unstable.
//
// Why it exists: a bench recording put 35% of the idle-noise energy below
// 100 Hz and 23% above 16 kHz -- ~78% of the noise sits OUTSIDE the speech
// band, while speech itself measured 76.6% inside it. That out-of-band energy
// is what made captures sound crunchy; it is not clipping (peaks measured
// -12 dBFS, i.e. 12 dB of unused headroom).
//
// Measured response: -3 dB at 300 and 3400 Hz, -0.6 dB at 1 kHz,
//                    -13.5 dB at 100 Hz, -20 dB at 16 kHz.
// Two voicings. The mic's sigma-delta noise shaping puts a rising noise floor up
// against Nyquist (measured: 16%% of total energy above 3.4 kHz, 7%% above 16 kHz),
// which is why the raw capture sounds harsh. PHONE removes it wholesale; WIDE
// keeps natural presence and only sheds the worst of it.
//   PHONE  300-3400 Hz : -3 dB at both corners, -13.5 dB at 100 Hz
//   WIDE    80-7000 Hz : -2 dB at 100 Hz, -3.4 dB at 7.5 kHz
// At 24 kHz the mic's own decimator band-limits to 12 kHz, so most of the hiss
// that made the 48 kHz capture harsh is gone before we see it -- WIDE is close to
// a high-pass, and that is fine.
//
// Recomputed for 24 kHz (2026-09-06). These were fitted to REPRODUCE THE 16 kHz
// RESPONSE, not to re-derive the nominal corners, because a rate port should not
// change how the thing sounds. Note the old comments here claimed -3 dB at 300
// and 3400 Hz; evaluating the actual 4-section cascade puts the shipped 16 kHz
// filter at -3 dB at 274 and 5379 Hz. The numbers below match that measured
// response at the new rate. If you ever want the nominal 300/3400 band for real,
// it is HP 3707 / LP 43790 -- but that is a deliberate voicing change, not a port.
#define BP_A_HP_PHONE   3197      // -3 dB at  274 Hz (matches the 16 kHz build)
#define BP_A_LP_PHONE  53047      // -3 dB at 5379 Hz (matches the 16 kHz build)
#define BP_A_HP_WIDE     878      // pole 51.5 Hz -> -3 dB at 80 Hz
#define BP_A_LP_WIDE   61736      // pole 10877 Hz, above the passband; WIDE is a high-pass
TU_VERIFY_STATIC(CFG_TUD_AUDIO_FUNC_1_SAMPLE_RATE == 24000,
                 "band-pass coefficients were computed for 24 kHz; regenerate them");
// The mic clock IS the audio clock -- there is no resampler anywhere in the path.
// Nothing used to cross-check these two, so moving one and missing the other built
// cleanly and would have shipped a PIO running at one rate while USB advertised
// another. It cost a silent wrong build once; it does not get to happen twice.
TU_VERIFY_STATIC(CFG_TUD_AUDIO_FUNC_1_SAMPLE_RATE == MIC_SAMPLE_RATE_HZ,
                 "USB audio rate and MIC_SAMPLE_RATE_HZ disagree -- there is no resampler");

static int64_t bp_hp1, bp_hp2, bp_lp1, bp_lp2;
static band_mode_t s_band  = BAND_PHONE;
static int32_t     bp_a_hp = BP_A_HP_PHONE;
static int32_t     bp_a_lp = BP_A_LP_PHONE;

// s += alpha*(x - s). State is Q16 so quiet signals don't truncate to nothing;
// 64-bit because (x<<16)*alpha overflows 32 bits at full scale.
static inline int32_t onepole(int64_t *s, int32_t x, int32_t a) {
    *s += ((((int64_t)x << 16) - *s) * a) >> 16;
    return (int32_t)(*s >> 16);
}

static inline int32_t bandpass(int32_t x) {
    x -= onepole(&bp_hp1, x, bp_a_hp);      // high-pass stage 1
    x -= onepole(&bp_hp2, x, bp_a_hp);      // high-pass stage 2
    x  = onepole(&bp_lp1, x, bp_a_lp);      // low-pass stage 1
    x  = onepole(&bp_lp2, x, bp_a_lp);      // low-pass stage 2
    return x;
}

// Advertised volume range. NOT the full -90..0 dB the table can express: hosts
// map their slider linearly across whatever span we advertise, so a 90 dB range
// crams everything useful into the top few percent of travel and the control is
// unusable at the bottom. 30 dB puts the top 20 dB across two thirds of the
// slider, which is what a handset actually needs.
#define AUDIO_VOL_MIN_DB   (-30)

// Host volume, Q15 linear, indexed by whole dB from -90 (index 0) to 0 (index 90).
// UAC2 carries volume in 1/256 dB and we advertise 1 dB steps, so a table beats
// dragging powf() into the image.
static const uint16_t vol_q15[91] = {
        1,     1,     1,     1,     2,     2,     2,     2,     3,     3,
        3,     4,     4,     5,     5,     6,     7,     7,     8,     9,
       10,    12,    13,    15,    16,    18,    21,    23,    26,    29,
       33,    37,    41,    46,    52,    58,    65,    73,    82,    92,
      104,   116,   130,   146,   164,   184,   207,   232,   260,   292,
      328,   368,   413,   463,   519,   583,   654,   734,   823,   924,
     1036,  1163,  1305,  1464,  1642,  1843,  2068,  2320,  2603,  2920,
     3277,  3677,  4125,  4629,  5193,  5827,  6538,  7336,  8231,  9235,
    10362, 11627, 13045, 14637, 16423, 18427, 20675, 23198, 26029, 29205,
    32768,
};
static int32_t s_vol_q15 = 32768;            // 0 dB


#define AUDIO_EP_IN_NUM    (EPNUM_AUDIO_IN  & 0x0fu)
#define AUDIO_EP_OUT_NUM   (EPNUM_AUDIO_OUT & 0x0fu)
#define EP_IN_ABORT_BIT    (1u << USB_EP_ABORT_EP4_IN_LSB)
#define EP_OUT_ABORT_BIT   (1u << USB_EP_ABORT_EP5_OUT_LSB)
TU_VERIFY_STATIC(AUDIO_EP_IN_NUM  == 4, "EP_ABORT bit constant assumes IN endpoint 4");
TU_VERIFY_STATIC(AUDIO_EP_OUT_NUM == 5, "EP_ABORT bit constant assumes OUT endpoint 5");

static uint32_t s_ep_recoveries = 0;

// WORKAROUND for a TinyUSB/RP2040 defect, hit twice on this board and confirmed
// both times by the SDK panic "ep %02X was already available" (rp2040_usb.c:108).
//
// On SET_INTERFACE, audio_device.c re-arms an iso endpoint having first
// force-cleared usbd's *software* busy flag (line 1872, whose own comment reads
// "THIS IS A WORKAROUND!"). Because TUP_DCD_EDPT_ISO_ALLOC is defined for RP2040
// the endpoint-close paths are compiled out -- for BOTH directions, see the
// #ifndef guards at :1786 and :1815 -- so nothing clears the *hardware* buffer.
// If the host reconfigures without consuming what was queued, AVAIL is still set
// and the next arm panics. On a Pico panic() is an infinite breakpoint loop: a
// dead board.
//
// Timing matters and differs per direction. The IN endpoint is armed from
// tud_audio_tx_done_pre_load_cb, so we can clean up at the top of that callback.
// The OUT endpoint is armed at :1930, BEFORE tud_audio_set_itf_cb at :1951, so
// there is no app hook early enough -- hence usb_audio_task(), which sweeps from
// the main loop and is therefore always ahead of the next SET_INTERFACE.
//
// usbd_edpt_close() is not an option: dcd_rp2040 never implements dcd_edpt_close.
static void ep_clear_stale(uint32_t epnum, bool is_in, uint32_t abort_bit) {
    io_rw_32 *bc = is_in ? &usb_dpram->ep_buf_ctrl[epnum].in
                         : &usb_dpram->ep_buf_ctrl[epnum].out;
    if (!(*bc & USB_BUF_CTRL_AVAIL)) return;

    hw_set_bits(&usb_hw->abort, abort_bit);
    // Bounded spin: a fix that can itself hang is no fix at all.
    for (int i = 0; i < 1000 && !(usb_hw->abort_done & abort_bit); i++) {
        tight_loop_contents();
    }
    *bc = 0;                                       // drop the stale AVAIL
    hw_clear_bits(&usb_hw->abort, abort_bit);
    s_ep_recoveries++;
}

// ---- host-visible control state --------------------------------------------
static bool     s_mute[CFG_TUD_AUDIO_FUNC_1_N_CHANNELS_TX + 1];
static int16_t  s_volume[CFG_TUD_AUDIO_FUNC_1_N_CHANNELS_TX + 1];   // 1/256 dB
static uint32_t s_samp_freq = CFG_TUD_AUDIO_FUNC_1_SAMPLE_RATE;
static uint8_t  s_clk_valid = 1;
static audio_control_range_4_n_t(1) s_freq_rng;

// ---- stream state -----------------------------------------------------------
static bool     s_out_streaming = false;
static uint32_t s_out_frames    = 0;
static bool     s_out_mute[CFG_TUD_AUDIO_FUNC_1_N_CHANNELS_RX + 1];
static int16_t  s_out_volume[CFG_TUD_AUDIO_FUNC_1_N_CHANNELS_RX + 1];
static int32_t  s_out_vol_q15 = 32768;      // host playback volume, linear Q15

static bool     s_streaming  = false;
static uint32_t s_frames     = 0;
static uint32_t s_underruns  = 0;
static int      s_gain       = USB_AUDIO_GAIN_DEFAULT;
static int64_t  s_dc_acc     = 0;
static uint32_t s_drift_drops = 0;

void usb_audio_init(void) {
    mic_capture_enable(true);        // keep the FIFO primed; see mic_capture_enable()
    s_freq_rng.wNumSubRanges  = 1;
    s_freq_rng.subrange[0].bMin = CFG_TUD_AUDIO_FUNC_1_SAMPLE_RATE;
    s_freq_rng.subrange[0].bMax = CFG_TUD_AUDIO_FUNC_1_SAMPLE_RATE;
    s_freq_rng.subrange[0].bRes = 0;                 // single fixed rate
}

bool     usb_audio_streaming(void) { return s_streaming; }
bool     usb_audio_muted(void)     { return s_mute[0]; }
int      usb_audio_gain(void)      { return s_gain; }
uint32_t usb_audio_frames(void)    { return s_frames; }
uint32_t usb_audio_underruns(void) { return s_underruns; }
uint32_t usb_audio_drift_drops(void) { return s_drift_drops; }
uint32_t usb_audio_ep_recoveries(void) { return s_ep_recoveries; }
// Swept from the main loop: an endpoint armed while its stream is closed is
// stale by definition, and must be cleared before TinyUSB re-arms it.
void usb_audio_task(void) {
    if (!s_streaming)     ep_clear_stale(AUDIO_EP_IN_NUM,  true,  EP_IN_ABORT_BIT);
    if (!s_out_streaming) ep_clear_stale(AUDIO_EP_OUT_NUM, false, EP_OUT_ABORT_BIT);
}

bool     usb_audio_out_streaming(void) { return s_out_streaming; }
bool     usb_audio_out_muted(void)     { return s_out_mute[0]; }
uint32_t usb_audio_out_frames(void)    { return s_out_frames; }

void usb_audio_set_gain(int g) {
    if (g < USB_AUDIO_GAIN_MIN) g = USB_AUDIO_GAIN_MIN;
    if (g > USB_AUDIO_GAIN_MAX) g = USB_AUDIO_GAIN_MAX;
    s_gain = g;
}

// 24-bit mic sample -> conditioned 16-bit PCM.
static inline int16_t condition(int32_t s24) {
    int32_t v;
    if (s_band != BAND_OFF) {
        v = bandpass(s24);                           // also removes DC
    } else {
        s_dc_acc += (int64_t)s24 - (s_dc_acc >> DC_SHIFT);
        v = s24 - (int32_t)(s_dc_acc >> DC_SHIFT);   // DC block only
    }

    // Host feature-unit volume. Skipped entirely at 0 dB, which is the norm.
    if (s_vol_q15 != 32768) v = (int32_t)(((int64_t)v * s_vol_q15) >> 15);

    int32_t g = (v * s_gain) >> 8;                   // gain, then 24 -> 16 bit
    if (g >  32767) g =  32767;                      // saturate, never wrap
    if (g < -32768) g = -32768;
    return (int16_t)g;
}

void usb_audio_set_band(band_mode_t m) {
    if (m != s_band) bp_hp1 = bp_hp2 = bp_lp1 = bp_lp2 = 0;     // clear stale state
    s_band = m;
    if (m == BAND_WIDE) { bp_a_hp = BP_A_HP_WIDE;  bp_a_lp = BP_A_LP_WIDE;  }
    else                { bp_a_hp = BP_A_HP_PHONE; bp_a_lp = BP_A_LP_PHONE; }
}
band_mode_t usb_audio_band(void) { return s_band; }
const char *usb_audio_band_name(void) {
    return (s_band == BAND_OFF) ? "off" : (s_band == BAND_WIDE) ? "wide" : "phone";
}
int  usb_audio_volume_db(void){ return s_volume[0] / 256; }

//--------------------------------------------------------------------+
// Streaming
//--------------------------------------------------------------------+
bool tud_audio_tx_done_pre_load_cb(uint8_t rhport, uint8_t itf,
                                   uint8_t ep_in, uint8_t cur_alt_setting) {
    (void)rhport; (void)itf; (void)ep_in; (void)cur_alt_setting;
    TRACE(TR_TX_ENTER);

    // Must happen before TinyUSB arms the endpoint on our return. See above.
    ep_clear_stale(AUDIO_EP_IN_NUM, true, EP_IN_ABORT_BIT);

    // static, not stack: this runs deep inside tud_task() during a control
    // transfer. Single-threaded, so sharing one buffer across calls is safe.
    static int32_t raw[SAMPLES_NOMINAL];
    static int16_t pcm[SAMPLES_NOMINAL];

    // Shed the mic-vs-USB clock drift by DISCARDING surplus backlog, not by
    // varying the packet size. Every packet we emit is exactly nominal size --
    // TinyUSB's own example does the same, and a variable (or zero) length first
    // packet is emitted from inside SET_INTERFACE where it is hardest to debug.
    size_t avail = mic_available();
    TRACE(TR_TX_AVAIL);
    if (avail > FIFO_HIGH_WATER) {
        size_t excess = avail - FIFO_HIGH_WATER;
        if (excess > SAMPLES_NOMINAL) excess = SAMPLES_NOMINAL;
        mic_read(raw, excess);                        // read and throw away
        s_drift_drops += excess;
    }

    TRACE(TR_TX_DRIFT);
    size_t n = mic_read(raw, SAMPLES_NOMINAL);
    TRACE(TR_TX_READ);
    if (n < SAMPLES_NOMINAL) s_underruns++;

    size_t i = 0;
    if (usb_audio_muted()) {
        for (; i < n; i++) { (void)condition(raw[i]); pcm[i] = 0; }
    } else {
        for (; i < n; i++) pcm[i] = condition(raw[i]);
    }
    for (; i < SAMPLES_NOMINAL; i++) pcm[i] = 0;      // zero-fill an underrun

    TRACE(TR_TX_COND);
    tud_audio_write((const void *)pcm, (uint16_t)(SAMPLES_NOMINAL * sizeof(int16_t)));
    TRACE(TR_TX_WROTE);
    s_frames++;
    TRACE(TR_TX_EXIT);
    return true;
}

// Host -> earpiece. Drain the endpoint FIFO into spk.c's elastic buffer; the
// mute is applied here rather than in spk.c so the buffer keeps advancing and
// unmuting doesn't replay stale audio.
bool tud_audio_rx_done_pre_read_cb(uint8_t rhport, uint16_t n_bytes_received,
                                   uint8_t func_id, uint8_t ep_out, uint8_t cur_alt_setting) {
    (void)rhport; (void)func_id; (void)ep_out; (void)cur_alt_setting;

    static int16_t pcm[CFG_TUD_AUDIO_EP_SZ_OUT / 2];
    uint16_t n = n_bytes_received;
    if (n > sizeof(pcm)) n = sizeof(pcm);
    uint16_t got = tud_audio_read(pcm, n);
    uint16_t samples = got / (uint16_t)sizeof(int16_t);

    if (s_out_mute[0]) {
        for (uint16_t i = 0; i < samples; i++) pcm[i] = 0;
    } else if (s_out_vol_q15 != 32768) {          // host feature-unit volume
        for (uint16_t i = 0; i < samples; i++)
            pcm[i] = (int16_t)(((int32_t)pcm[i] * s_out_vol_q15) >> 15);
    }
    spk_usb_push(pcm, samples);
    s_out_frames++;
    return true;
}

bool tud_audio_rx_done_post_read_cb(uint8_t rhport, uint16_t n_bytes_received,
                                    uint8_t func_id, uint8_t ep_out, uint8_t cur_alt_setting) {
    (void)rhport; (void)n_bytes_received; (void)func_id; (void)ep_out; (void)cur_alt_setting;
    return true;
}

bool tud_audio_tx_done_post_load_cb(uint8_t rhport, uint16_t n_bytes_copied,
                                    uint8_t itf, uint8_t ep_in, uint8_t cur_alt_setting) {
    (void)rhport; (void)n_bytes_copied; (void)itf; (void)ep_in; (void)cur_alt_setting;
    TRACE(TR_TXPOST_ENTER);
    TRACE(TR_TXPOST_EXIT);
    return true;
}

//--------------------------------------------------------------------+
// Interface / endpoint open + close
//--------------------------------------------------------------------+
bool tud_audio_set_itf_cb(uint8_t rhport, tusb_control_request_t const *p_request) {
    (void)rhport;
    TRACE(TR_SETITF_ENTER);
    uint8_t alt = (uint8_t)TU_U16_LOW(p_request->wValue);
    uint8_t itf = (uint8_t)TU_U16_LOW(p_request->wIndex);

    // Two AS interfaces now, so the interface number decides which direction.
    if (itf == ITF_AUDIO_OUT) {
        s_out_streaming = (alt != 0);
        if (s_out_streaming) s_out_frames = 0;
        spk_usb_enable(s_out_streaming);      // also clears the elastic buffer
    } else {
        s_streaming = (alt != 0);
        if (s_streaming) {             // fresh stream: clear filter + counters
            s_dc_acc    = 0;
            bp_hp1 = bp_hp2 = bp_lp1 = bp_lp2 = 0;
            s_frames    = 0;
            s_underruns = 0;
        }
    }
    TRACE(TR_SETITF_EXIT);
    return true;
}

bool tud_audio_set_itf_close_EP_cb(uint8_t rhport, tusb_control_request_t const *p_request) {
    (void)rhport;
    TRACE(TR_CLOSEEP_ENTER);
    uint8_t itf = (uint8_t)TU_U16_LOW(p_request->wIndex);
    if (itf == ITF_AUDIO_OUT) {
        s_out_streaming = false;
        spk_usb_enable(false);
        ep_clear_stale(AUDIO_EP_OUT_NUM, false, EP_OUT_ABORT_BIT);
    } else {
        s_streaming = false;
        ep_clear_stale(AUDIO_EP_IN_NUM, true, EP_IN_ABORT_BIT);
    }
    TRACE(TR_CLOSEEP_EXIT);
    return true;
}

//--------------------------------------------------------------------+
// Class requests. All ten are mandatory (TinyUSB declares no weak defaults);
// the ep/itf-scoped ones have no controls on this device, so they refuse.
//--------------------------------------------------------------------+
bool tud_audio_set_req_ep_cb(uint8_t rhport, tusb_control_request_t const *p_request, uint8_t *pBuff) {
    (void)rhport; (void)p_request; (void)pBuff;
    TRACE(TR_REQ_EP);
    return false;
}
bool tud_audio_set_req_itf_cb(uint8_t rhport, tusb_control_request_t const *p_request, uint8_t *pBuff) {
    (void)rhport; (void)p_request; (void)pBuff;
    TRACE(TR_REQ_ITF);
    return false;
}
bool tud_audio_get_req_ep_cb(uint8_t rhport, tusb_control_request_t const *p_request) {
    (void)rhport; (void)p_request;
    TRACE(TR_REQ_EP);
    return false;
}
bool tud_audio_get_req_itf_cb(uint8_t rhport, tusb_control_request_t const *p_request) {
    (void)rhport; (void)p_request;
    TRACE(TR_REQ_ITF);
    return false;
}

bool tud_audio_set_req_entity_cb(uint8_t rhport, tusb_control_request_t const *p_request, uint8_t *pBuff) {
    (void)rhport;
    TRACE(TR_SETENT_ENTER);
    uint8_t channelNum = TU_U16_LOW(p_request->wValue);
    uint8_t ctrlSel    = TU_U16_HIGH(p_request->wValue);
    uint8_t entityID   = TU_U16_HIGH(p_request->wIndex);

    TU_VERIFY(p_request->bRequest == AUDIO_CS_REQ_CUR);   // no SET RANGE support

    if (entityID == 6) {                                   // playback feature unit
        switch (ctrlSel) {
            case AUDIO_FU_CTRL_MUTE:
                TU_VERIFY(p_request->wLength == sizeof(audio_control_cur_1_t));
                TU_VERIFY(channelNum < TU_ARRAY_SIZE(s_out_mute));
                s_out_mute[channelNum] = ((audio_control_cur_1_t *)pBuff)->bCur;
                return true;
            case AUDIO_FU_CTRL_VOLUME: {
                TU_VERIFY(p_request->wLength == sizeof(audio_control_cur_2_t));
                TU_VERIFY(channelNum < TU_ARRAY_SIZE(s_out_volume));
                int16_t cur = (int16_t)((audio_control_cur_2_t *)pBuff)->bCur;
                if (cur > 0)         cur = 0;
                if (cur < AUDIO_VOL_MIN_DB * 256) cur = AUDIO_VOL_MIN_DB * 256;
                s_out_volume[channelNum] = cur;
                if (channelNum == 0) {            // master drives the gain
                    int idx = 90 + (cur / 256);
                    if (idx < 0)  idx = 0;
                    if (idx > 90) idx = 90;
                    s_out_vol_q15 = vol_q15[idx];
                }
                return true;
            }
            default: return false;
        }
    }

    if (entityID == 2) {                                   // capture feature unit
        switch (ctrlSel) {
            case AUDIO_FU_CTRL_MUTE:
                TU_VERIFY(p_request->wLength == sizeof(audio_control_cur_1_t));
                TU_VERIFY(channelNum < TU_ARRAY_SIZE(s_mute));
                s_mute[channelNum] = ((audio_control_cur_1_t *)pBuff)->bCur;
                return true;

            case AUDIO_FU_CTRL_VOLUME: {
                TU_VERIFY(p_request->wLength == sizeof(audio_control_cur_2_t));
                TU_VERIFY(channelNum < TU_ARRAY_SIZE(s_volume));
                int16_t cur = (int16_t)((audio_control_cur_2_t *)pBuff)->bCur;
                if (cur > 0)          cur = 0;         // clamp to the advertised
                if (cur < AUDIO_VOL_MIN_DB * 256) cur = AUDIO_VOL_MIN_DB * 256;
                s_volume[channelNum] = cur;
                if (channelNum == 0) {                 // master drives the gain
                    int idx = 90 + (cur / 256);
                    if (idx < 0)  idx = 0;
                    if (idx > 90) idx = 90;
                    s_vol_q15 = vol_q15[idx];
                }
                return true;
            }

            default: return false;
        }
    }
    return false;
}

bool tud_audio_get_req_entity_cb(uint8_t rhport, tusb_control_request_t const *p_request) {
    TRACE(TR_GETENT_ENTER);
    uint8_t channelNum = TU_U16_LOW(p_request->wValue);
    uint8_t ctrlSel    = TU_U16_HIGH(p_request->wValue);
    uint8_t entityID   = TU_U16_HIGH(p_request->wIndex);

    if (entityID == 1 || entityID == 5) {                  // input terminals
        TRACE(TR_GETENT_TERM);
        if (ctrlSel == AUDIO_TE_CTRL_CONNECTOR) {
            audio_desc_channel_cluster_t ret = {
                .bNrChannels     = 1,
                .bmChannelConfig = (audio_channel_config_t)0,
                .iChannelNames   = 0,
            };
            return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &ret, sizeof(ret));
        }
        return false;
    }

    if (entityID == 6) {                                   // playback feature unit
        TRACE(TR_GETENT_FU);
        switch (ctrlSel) {
            case AUDIO_FU_CTRL_MUTE:
                TU_VERIFY(channelNum < TU_ARRAY_SIZE(s_out_mute));
                return tud_control_xfer(rhport, p_request, &s_out_mute[channelNum], 1);
            case AUDIO_FU_CTRL_VOLUME:
                TU_VERIFY(channelNum < TU_ARRAY_SIZE(s_out_volume));
                switch (p_request->bRequest) {
                    case AUDIO_CS_REQ_CUR:
                        return tud_control_xfer(rhport, p_request, &s_out_volume[channelNum],
                                                sizeof(s_out_volume[channelNum]));
                    case AUDIO_CS_REQ_RANGE: {
                        audio_control_range_2_n_t(1) ret;
                        ret.wNumSubRanges = 1;
                        ret.subrange[0].bMin = AUDIO_VOL_MIN_DB * 256;
                        ret.subrange[0].bMax =                   0;
                        ret.subrange[0].bRes =                 256;
                        return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request,
                                                                         &ret, sizeof(ret));
                    }
                    default: return false;
                }
            default: return false;
        }
    }

    if (entityID == 2) {                                   // capture feature unit
        TRACE(TR_GETENT_FU);
        switch (ctrlSel) {
            case AUDIO_FU_CTRL_MUTE:
                TU_VERIFY(channelNum < TU_ARRAY_SIZE(s_mute));
                return tud_control_xfer(rhport, p_request, &s_mute[channelNum], 1);

            case AUDIO_FU_CTRL_VOLUME:
                TU_VERIFY(channelNum < TU_ARRAY_SIZE(s_volume));
                switch (p_request->bRequest) {
                    case AUDIO_CS_REQ_CUR:
                        return tud_control_xfer(rhport, p_request, &s_volume[channelNum],
                                                sizeof(s_volume[channelNum]));
                    case AUDIO_CS_REQ_RANGE: {
                        // Volume is advertised but not applied in firmware — gain
                        // lives in condition()/MICGAIN. Report a plausible range so
                        // hosts that insist on querying it are satisfied.
                        //
                        // UAC2 volume is fixed-point 1/256 dB, NOT whole dB. The
                        // TinyUSB example uses -90..90 raw, which actually means
                        // +/-0.35 dB and makes Linux log
                        //   "Unlikely small volume range (=180)".
                        audio_control_range_2_n_t(1) ret;
                        ret.wNumSubRanges = 1;
                        ret.subrange[0].bMin = AUDIO_VOL_MIN_DB * 256;
                        ret.subrange[0].bMax =                   0;
                        ret.subrange[0].bRes =                 256;   // 1 dB steps
                        return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request,
                                                                         &ret, sizeof(ret));
                    }
                    default: return false;
                }

            default: return false;
        }
    }

    if (entityID == 4) {                                   // clock source
        TRACE(TR_GETENT_CLK);
        switch (ctrlSel) {
            case AUDIO_CS_CTRL_SAM_FREQ:
                switch (p_request->bRequest) {
                    case AUDIO_CS_REQ_CUR:
                        return tud_control_xfer(rhport, p_request, &s_samp_freq, sizeof(s_samp_freq));
                    case AUDIO_CS_REQ_RANGE:
                        return tud_control_xfer(rhport, p_request, &s_freq_rng, sizeof(s_freq_rng));
                    default: return false;
                }
            case AUDIO_CS_CTRL_CLK_VALID:
                return tud_control_xfer(rhport, p_request, &s_clk_valid, sizeof(s_clk_valid));
            default: return false;
        }
    }

    return false;
}

#endif // BENCO_USB_AUDIO
