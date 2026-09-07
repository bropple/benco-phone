// main.c — BENCO USB Rotary Phone, body-board firmware (Rev dash).
//
// Subsystems in this build:
//   * Square-wave bell ringer (20 Hz diagonal alternation, safe HV sequencing)
//   * USB HID                 (rotary dial -> keypad digits, hook -> telephony + ring cancel)
//   * CDC command line        (RING / STOP / VOL / HV / STATUS / MIC / BOOTSEL)
//   * UAC2 microphone         (ICS-43434 -> isochronous IN; see usb_audio.c)
//
// Still to come: earpiece output on GPIO12 (MAX98357A) + sidetone/bandlimit DSP.

#include "pico/stdlib.h"
#include "pico/bootrom.h"
#include "tusb.h"
#include "pins.h"
#include "ringer.h"
#include "dial.h"
#include "mic.h"
#include "spk.h"
#include "usb_audio.h"
#include "trace.h"
#include "banner.h"
#include "hardware/watchdog.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---------------------------------------------------------------------------
// HID helpers
// ---------------------------------------------------------------------------
enum { REPORT_ID_KEYBOARD = 1, REPORT_ID_TELEPHONY = 2 };

// digit 0..9 -> USB HID keycode (uses the number-row keys; universally mapped)
static uint8_t digit_to_keycode(int d) {
    static const uint8_t k[10] = {
        HID_KEY_0, HID_KEY_1, HID_KEY_2, HID_KEY_3, HID_KEY_4,
        HID_KEY_5, HID_KEY_6, HID_KEY_7, HID_KEY_8, HID_KEY_9,
    };
    return (d >= 0 && d <= 9) ? k[d] : 0;
}

// Tiny keystroke queue so we never block waiting on the HID endpoint.
#define KQ_LEN 16
static volatile uint8_t kq[KQ_LEN];
static volatile uint8_t kq_head = 0, kq_tail = 0;
static void kq_push(uint8_t kc) {
    uint8_t n = (kq_head + 1) % KQ_LEN;
    if (n != kq_tail) { kq[kq_head] = kc; kq_head = n; }
}
static bool kq_empty(void) { return kq_head == kq_tail; }

// Keyboard state machine: alternate key-down / key-up as the EP frees up.
static void hid_keyboard_task(void) {
    static bool key_down = false;
    static uint8_t pending = 0;
    if (!tud_hid_ready()) return;

    if (key_down) {                              // release the current key
        tud_hid_keyboard_report(REPORT_ID_KEYBOARD, 0, NULL);
        key_down = false;
    } else if (pending) {                        // (kept for clarity; unused path)
        pending = 0;
    } else if (!kq_empty()) {                    // press the next queued key
        uint8_t kc = kq[kq_tail];
        kq_tail = (kq_tail + 1) % KQ_LEN;
        uint8_t keys[6] = { kc, 0, 0, 0, 0, 0 };
        tud_hid_keyboard_report(REPORT_ID_KEYBOARD, 0, keys);
        key_down = true;
    }
}

static void hid_send_hook(bool offhook) {
    if (!tud_hid_ready()) return;
    uint8_t r = offhook ? 0x01 : 0x00;
    tud_hid_report(REPORT_ID_TELEPHONY, &r, 1);
}

// ---------------------------------------------------------------------------
// Hook switch (debounced) -> events
// ---------------------------------------------------------------------------
static inline bool hook_offhook_raw(void) {
#if HOOK_OFFHOOK_ACTIVE_HIGH
    return gpio_get(PIN_HOOK_SW) != 0;
#else
    return gpio_get(PIN_HOOK_SW) == 0;
#endif
}

static bool hook_state = false;                  // debounced: true = off-hook
static absolute_time_t hook_changed;
static bool poll_hook_edge(bool *now_offhook) {  // returns true on a debounced change
    bool raw = hook_offhook_raw();
    if (raw != hook_state &&
        absolute_time_diff_us(hook_changed, get_absolute_time()) > 8000) {
        hook_state   = raw;
        hook_changed = get_absolute_time();
        *now_offhook = raw;
        return true;
    }
    if (raw == hook_state) hook_changed = get_absolute_time();
    return false;
}

// ---------------------------------------------------------------------------
// CDC command line
// ---------------------------------------------------------------------------
// Write the whole string, draining the TX FIFO as needed. tud_cdc_write() only
// accepts what fits in CFG_TUD_CDC_TX_BUFSIZE (256 B) and silently discards the
// rest, so multi-line output (MICRAW) has to pump tud_task() between chunks.
// Bounded by a deadline: a host that isn't reading must not wedge the main loop.
static void cdc_print(const char *s) {
    size_t len = strlen(s), sent = 0;
    absolute_time_t deadline = make_timeout_time_ms(200);
    while (sent < len) {
        sent += tud_cdc_write(s + sent, (uint32_t)(len - sent));
        tud_cdc_write_flush();
        if (sent < len) {
            if (!tud_cdc_connected()) break;
            if (absolute_time_diff_us(get_absolute_time(), deadline) <= 0) break;
            tud_task();                      // let the stack ship a packet, then continue
        }
    }
}

// ---------------------------------------------------------------------------
// Signal-integrity sweep
// ---------------------------------------------------------------------------
// The question it answers: now that 33R series resistors are fitted at the Pico,
// how fast can the handset cable be clocked before the impulsive bit errors come
// back? BCLK is fs*64, so stepping the sample rate steps the edge rate, and the
// declicker in mic.c doubles as the error counter (detection runs even with the
// repair switched off). One flash, one table, instead of a rebuild per rate.
//
// READ THIS OR THE TABLE IS WORTHLESS: 84%% of the errors measured on this cable
// occurred DURING SPEECH. A sweep run in a silent room reads near zero at every
// rate and proves nothing at all. Talk into the handset continuously for the
// whole run -- the peak column exists so that a too-quiet interval is visible as
// such rather than passing for a clean one. For the worst case, start a `TONE
// 1000 25` first: DOUT then runs down the same cable as an aggressor on DIN.
//
// Non-blocking by construction: a state machine ticked from the main loop, since
// a busy-wait here would stall tud_task() and drop USB mid-measurement.
static const uint32_t SI_RATES[] = { 16000u, 24000u, 32000u, 48000u };
#define SI_NRATES     (sizeof SI_RATES / sizeof SI_RATES[0])
#define SI_SETTLE_MS  400        // mic re-locks to the new BCLK; discard this window

static int      s_sw_step = -1;  // -1 = idle, else index into SI_RATES
static bool     s_sw_settling;
static absolute_time_t s_sw_until;
static uint32_t s_sw_secs = 5;
static uint32_t s_sw_fs_save;
static bool     s_sw_declick_save;

static void si_sweep_enter_step(void) {
    mic_set_sample_rate_hz(SI_RATES[s_sw_step]);
    // A tone left running from before the sweep is the DOUT aggressor, and its
    // phase step was computed against the old rate. Re-issue it so every step
    // sees the same acoustic stimulus instead of one that climbs with fs.
    if (spk_source() == SPK_TONE) spk_tone(spk_tone_hz(), spk_level());
    s_sw_settling = true;
    s_sw_until    = make_timeout_time_ms(SI_SETTLE_MS);
}

static void si_sweep_finish(const char *why) {
    mic_set_sample_rate_hz(s_sw_fs_save);
    mic_set_declick(s_sw_declick_save);
    s_sw_step = -1;
    char b[96];
    snprintf(b, sizeof b, "SISWEEP %s - restored fs=%u declick=%d\r\n",
             why, (unsigned)mic_sample_rate_hz(), mic_declick());
    cdc_print(b);
}

static void si_sweep_task(void) {
    if (s_sw_step < 0) return;
    if (absolute_time_diff_us(get_absolute_time(), s_sw_until) > 0) return;

    if (s_sw_settling) {                 // settle window over: start the measurement
        mic_stats_t discard;
        mic_stats_read(&discard);        // throw away the re-lock transient
        s_sw_settling = false;
        s_sw_until    = make_timeout_time_ms(s_sw_secs * 1000u);
        return;
    }

    mic_stats_t st;
    mic_stats_read(&st);

    uint32_t fs   = SI_RATES[s_sw_step];
    uint32_t bclk = fs * 64u / 1000u;                       // kHz
    // Integer math throughout -- this build has no float printf.
    uint32_t per_s10 = st.elapsed_us
                     ? (uint32_t)(((uint64_t)st.clicks * 10000000ull) / st.elapsed_us) : 0;
    uint32_t frames  = st.blocks * MIC_BLOCK_FRAMES;
    // Errors per million frames: the rate-normalised figure. A cable that is
    // merely running faster produces more errors/sec at the same per-bit quality,
    // so this is the column that says whether the LINK actually got worse.
    uint32_t per_mf  = frames ? (uint32_t)(((uint64_t)st.clicks * 1000000ull) / frames) : 0;
    uint32_t pk      = (uint32_t)(((uint64_t)st.peak * 10000u) / MIC_FULL_SCALE);

    char b[160];
    snprintf(b, sizeof b,
             "  fs=%-5u BCLK=%-4ukHz  clicks=%-5u (%u.%u/s, %u/Mframe)  peak=%u.%02u%%FS ovr=%u%s\r\n",
             (unsigned)fs, (unsigned)bclk, (unsigned)st.clicks,
             (unsigned)(per_s10 / 10), (unsigned)(per_s10 % 10), (unsigned)per_mf,
             (unsigned)(pk / 100), (unsigned)(pk % 100), (unsigned)st.overruns,
             (pk < 100u) ? "   <-- too quiet to mean anything" : "");
    cdc_print(b);

    if (++s_sw_step >= (int)SI_NRATES) si_sweep_finish("done");
    else                               si_sweep_enter_step();
}

static void si_sweep_cmd(const char *arg) {
    while (*arg == ' ') arg++;
    if (strncmp(arg, "OFF", 3) == 0 || strncmp(arg, "STOP", 4) == 0) {
        if (s_sw_step < 0) cdc_print("SISWEEP not running\r\n");
        else               si_sweep_finish("aborted");
        return;
    }
    if (s_sw_step >= 0) { cdc_print("ERR SISWEEP already running (SISWEEP OFF to abort)\r\n"); return;
    }
    int secs = atoi(arg);
    s_sw_secs = (secs >= 1 && secs <= 60) ? (uint32_t)secs : 5u;

    s_sw_fs_save      = mic_sample_rate_hz();
    s_sw_declick_save = mic_declick();
    mic_set_declick(false);              // measure the raw link, do not repair it

    char b[160];
    snprintf(b, sizeof b,
             "SISWEEP %u rates x %u s, clk=%umA %s, DOUT=%umA %s, repair off.\r\n",
             (unsigned)SI_NRATES, (unsigned)s_sw_secs,
             (unsigned)mic_pad_ma(),  mic_pad_slow()  ? "slow" : "fast",
             (unsigned)mic_dout_ma(), mic_dout_slow() ? "slow" : "fast");
    cdc_print(b);
    cdc_print("  TALK INTO THE HANDSET THE WHOLE TIME - 84% of cable errors happen during speech.\r\n");
    cdc_print("  Do not type MIC during the sweep; it drains the same counters.\r\n");
    s_sw_step = 0;
    si_sweep_enter_step();
}

// A terminal opening the port asserts DTR. Print the banner then -- but from the
// MAIN LOOP, not from the callback: cdc_print() pumps tud_task() while it drains
// the TX FIFO, and doing that inside a TinyUSB callback re-enters the stack.
static volatile bool s_banner_due = false;

void tud_cdc_line_state_cb(uint8_t itf, bool dtr, bool rts) {
    (void)itf; (void)rts;
    static bool was_open = false;
    if (dtr && !was_open) s_banner_due = true;    // rising edge only, not every poll
    was_open = dtr;
}

static void banner_task(void) {
    if (!s_banner_due) return;
    s_banner_due = false;
    cdc_print("\r\n");
    for (size_t i = 0; i < sizeof BENCO_BANNER / sizeof BENCO_BANNER[0]; i++)
        cdc_print(BENCO_BANNER[i]);
    char b[128];
    // Build stamp: until now there was no way to ask the board what it was running,
    // which made "is the latest firmware on it?" a question you could only answer by
    // comparing files on the host and inferring.
    snprintf(b, sizeof b, "\r\n  USB Rotary Phone   %u kHz   built %s %s\r\n",
             (unsigned)(MIC_SAMPLE_RATE_HZ / 1000u), __DATE__, __TIME__);
    cdc_print(b);
    cdc_print("  type HELP for commands\r\n\r\n");
}

static void handle_command(char *line) {
    // upper-case the WHOLE line, not just the verb: multi-word commands (HV ON/OFF)
    // carry their keyword after the space, so a verb-only pass left "hv on" as
    // "HV on" and it never matched. No command has a case-sensitive argument.
    for (char *p = line; *p; ++p)
        if (*p >= 'a' && *p <= 'z') *p -= 32;

    if      (strncmp(line, "RING", 4) == 0)  { ringer_start(); cdc_print("ACK RING\r\n"); }
    else if (strncmp(line, "STOP", 4) == 0)  { ringer_stop();  cdc_print("ACK STOP\r\n"); }
    else if (strncmp(line, "VOL", 3) == 0)   {
        int v = atoi(line + 3);
        ringer_set_volume_pct(v);
        char b[40]; snprintf(b, sizeof b, "ACK VOL=%d\r\n", v); cdc_print(b);
    }
    else if (strncmp(line, "HV ON", 5) == 0) { ringer_hv_enable(true);  cdc_print("ACK HV=ON  (CAUTION 170V)\r\n"); }
    else if (strncmp(line, "HV OFF",6) == 0) { ringer_hv_enable(false); cdc_print("ACK HV=OFF\r\n"); }
    else if (strncmp(line, "STATUS",6) == 0) {
        char b[80];
        snprintf(b, sizeof b,
                 "ringing=%d hv=%d offhook=%d dialing=%d audio=%d mute=%d gain=%d\r\n",
                 ringer_is_active(), ringer_hv_enabled(), hook_state, dial_in_progress(),
                 usb_audio_streaming(), usb_audio_muted(), usb_audio_gain());
        cdc_print(b);
    }
    else if (strncmp(line, "SPKEQ FLAT", 10) == 0)  { spk_set_voice(SPK_VOICE_FLAT);  cdc_print("ACK SPKEQ=flat\r\n"); }
    else if (strncmp(line, "SPKEQ WARM", 10) == 0)  { spk_set_voice(SPK_VOICE_WARM);  cdc_print("ACK SPKEQ=warm (LP 3 kHz)\r\n"); }
    else if (strncmp(line, "SPKEQ PHONE", 11) == 0) { spk_set_voice(SPK_VOICE_PHONE); cdc_print("ACK SPKEQ=phone (300-3400 Hz)\r\n"); }
    else if (strncmp(line, "SPKVOL", 6) == 0) {
        int v = atoi(line + 6);
        spk_set_volume_pct(v);
        char b[72];
        snprintf(b, sizeof b, "ACK SPKVOL=%d%% amplitude (master, applies to all sources)\r\n",
                 spk_volume_pct());
        cdc_print(b);
    }
    else if (strncmp(line, "TONE OFF", 8) == 0) { spk_silence(); cdc_print("ACK TONE=off\r\n"); }
    else if (strncmp(line, "TONE", 4) == 0) {
        // TONE <hz> [level%]   -- level defaults to 25 %FS
        char *p2 = line + 4;
        uint32_t hz = (uint32_t)atoi(p2);
        while (*p2 == ' ') p2++;
        while (*p2 && *p2 != ' ') p2++;
        int lvl = atoi(p2);
        if (lvl <= 0) lvl = 25;
        spk_tone(hz, lvl);
        char b[80];
        snprintf(b, sizeof b, "ACK TONE=%uHz level=%d%%FS (src=%d)\r\n",
                 (unsigned)spk_tone_hz(), spk_level(), (int)spk_source());
        cdc_print(b);
    }
    else if (strncmp(line, "DECLICK ON", 10) == 0)  { mic_set_declick(true);  cdc_print("ACK DECLICK=ON\r\n"); }
    else if (strncmp(line, "DECLICK OFF",11) == 0)  { mic_set_declick(false); cdc_print("ACK DECLICK=OFF (raw error rate visible in MIC clicks=)\r\n"); }
    else if (strncmp(line, "BAND OFF", 8) == 0)  { usb_audio_set_band(BAND_OFF);   cdc_print("ACK BAND=off (raw full band, DC block only)\r\n"); }
    else if (strncmp(line, "BAND WIDE", 9) == 0) { usb_audio_set_band(BAND_WIDE);  cdc_print("ACK BAND=wide (80 Hz - 8 kHz)\r\n"); }
    else if (strncmp(line, "BAND PHONE",10)== 0 ||
             strncmp(line, "BAND ON", 7) == 0)   { usb_audio_set_band(BAND_PHONE); cdc_print("ACK BAND=phone (300 - 3400 Hz)\r\n"); }
    else if (strncmp(line, "TRACE", 5) == 0 && strstr(line, "CLEAR")) {
        // Escape hatch: forget the recorded hang and come back in normal mode.
        trace_mark_clean();
        cdc_print("ACK TRACE cleared - rebooting into normal mode\r\n");
        ringer_stop();
        absolute_time_t t = make_timeout_time_ms(50);
        while (absolute_time_diff_us(get_absolute_time(), t) > 0) tud_task();
        watchdog_reboot(0, 0, 0);
        // never returns
    }
    else if (strncmp(line, "TRACE", 5) == 0) {
        char b[128];
        if (g_last_trace < 0) {
            snprintf(b, sizeof b, "TRACE clean boot (no watchdog reset since power-on)\r\n");
        } else {
            snprintf(b, sizeof b, "TRACE last breadcrumb before hang: 0x%02x = %s\r\n",
                     (unsigned)g_last_trace, trace_name(g_last_trace));
        }
        cdc_print(b);
        snprintf(b, sizeof b,
                 "      safe mode (audio hidden) = %d, hangs = %u, sdk wd-reboot flag = %d\r\n",
                 g_usb_safe_mode, (unsigned)g_trace.hangs, g_last_wd_reboot);
        cdc_print(b);
        const char *pm = trace_panic_msg();
        if (pm) {
            snprintf(b, sizeof b, "      SDK panic() fired: \"%.90s\"\r\n", pm);
            cdc_print(b);
        } else if (g_last_trace >= 0) {
            cdc_print("      no panic() -- it looped/deadlocked rather than asserting\r\n");
        }
    }
    else if (strncmp(line, "SISWEEP", 7) == 0) { si_sweep_cmd(line + 7); }
    else if (strncmp(line, "RATE", 4) == 0) {
        // Bench override of the I2S clock. Downstream stages are still compiled
        // for MIC_SAMPLE_RATE_HZ, so this is for counting cable errors, not for
        // listening -- say so rather than letting someone chase phantom pitch bugs.
        int hz = atoi(line + 4);
        if (hz) mic_set_sample_rate_hz((uint32_t)hz);
        uint32_t fs = mic_sample_rate_hz();
        char b[144];
        snprintf(b, sizeof b, "ACK RATE=%u (BCLK=%ukHz)%s\r\n", (unsigned)fs,
                 (unsigned)(fs * 64u / 1000u),
                 (fs == MIC_SAMPLE_RATE_HZ) ? "" :
                 " - OVERRIDE: USB audio is pitch-shifted and the band-pass is mistuned");
        cdc_print(b);
    }
    else if (strncmp(line, "DSTRESS", 7) == 0) {
        // Anti-phase full-scale noise on DOUT: maximum electrical aggression with
        // the amp averaging it to silence. This is the ONLY honest way to stress
        // the link -- a tone or acoustic noise contaminates the mic and the
        // detector then measures the room instead of the cable.
        char *p2 = line + 7;
        while (*p2 == ' ') p2++;
        int pct = (strncmp(p2, "OFF", 3) == 0) ? 0 : atoi(p2);
        if (pct == 0 && strncmp(p2, "OFF", 3) != 0 && *p2 != '0') pct = 100;
        spk_stress(pct);
        char b[160];
        // Report the source we actually ended up in, not the one we asked for --
        // and say plainly that silence is a claim to be checked, not a promise.
        snprintf(b, sizeof b, "ACK DSTRESS=%d%% src=%d%s%s\r\n",
                 spk_stress_pct(), (int)spk_source(),
                 (spk_stress_pct() && spk_source() != SPK_STRESS)
                     ? " !! NOT IN STRESS MODE - something else owns the earpiece" : "",
                 spk_stress_pct()
                     ? " | amp should be silent: CHECK mic rms is at the floor before trusting a run"
                     : "");
        cdc_print(b);
    }
    else if (strncmp(line, "PADSD", 5) == 0) {   // must precede the "PADS" test
        // DOUT alone. It is the aggressor -- 99.1% of DIN's single-bit errors stop
        // when playback stops -- and it has 488 ns of setup before the amp latches
        // it, so the weakest/slowest pad is free. Sweep this against the >=bin14
        // count in MIC's `amp log2:` line with music playing.
        int ma = atoi(line + 5);
        // Omitting the slew keeps whatever is set. Defaulting to SLOW on omission
        // silently mis-ran a whole sweep once -- `PADSD 12` looked like it set
        // 12 mA fast and actually set 12 mA slow.
        bool slow = (strstr(line, "SLOW") != NULL) ? true
                  : (strstr(line, "FAST") != NULL) ? false
                  : mic_dout_slow();
        if (ma) mic_set_dout_drive((uint32_t)ma, slow);
        char b[96];
        snprintf(b, sizeof b, "ACK PADSD(DOUT)=%umA %s slew\r\n",
                 (unsigned)mic_dout_ma(), mic_dout_slow() ? "slow" : "fast");
        cdc_print(b);
    }
    else if (strncmp(line, "PADS", 4) == 0) {
        // Drive strength + slew on BCLK/LRCLK only (DOUT is PADSD). With termination
        // the slow-slew workaround may now be costing more than it buys; this is
        // how that gets tested against a click count instead of an opinion.
        int ma = atoi(line + 4);
        bool slow = (strstr(line, "SLOW") != NULL) ? true
                  : (strstr(line, "FAST") != NULL) ? false
                  : mic_pad_slow();          // omitting the slew keeps the current one
        if (ma) mic_set_pad_drive((uint32_t)ma, slow);
        char b[96];
        snprintf(b, sizeof b, "ACK PADS(BCLK/LRCLK)=%umA %s slew | DOUT=%umA %s slew\r\n",
                 (unsigned)mic_pad_ma(),  mic_pad_slow()  ? "slow" : "fast",
                 (unsigned)mic_dout_ma(), mic_dout_slow() ? "slow" : "fast");
        cdc_print(b);
    }
    else if (strncmp(line, "MICGAIN", 7) == 0) { // must precede the "MIC" test
        int g = atoi(line + 7);
        if (g) usb_audio_set_gain(g);
        char b[64];
        snprintf(b, sizeof b, "ACK MICGAIN=%d (x%d, range %d-%d)\r\n",
                 usb_audio_gain(), usb_audio_gain(),
                 USB_AUDIO_GAIN_MIN, USB_AUDIO_GAIN_MAX);
        cdc_print(b);
    }
    else if (strncmp(line, "MICRAW", 6) == 0) {   // must precede the "MIC" test
        uint32_t raw[MIC_RAW_SNAP];
        size_t n = mic_raw_snapshot(raw, MIC_RAW_SNAP);
        char b[96];
        cdc_print("MICRAW undecoded slot words (L R per frame):\r\n");
        for (size_t i = 0; i + 1 < n; i += 2) {
            snprintf(b, sizeof b, "  %02u  L=%08lx  R=%08lx\r\n",
                     (unsigned)(i / 2), (unsigned long)raw[i], (unsigned long)raw[i + 1]);
            cdc_print(b);
        }
        // Per-bit 1-density over the mic's slot, one hex digit per bit, MSB first.
        // '0' = bit never set, 'f' = always set, mid values = toggling.
        uint16_t h[32];
        mic_bit_histogram(h);
        char line2[40];
        for (int bit = 31, k = 0; bit >= 0; bit--, k++)
            line2[k] = "0123456789abcdef"[(h[bit] * 15u) / MIC_BLOCK_FRAMES];
        line2[32] = 0;
        snprintf(b, sizeof b, "  bits(MSB..LSB): %s\r\n", line2);
        cdc_print(b);
    }
    else if (strncmp(line, "MIC", 3) == 0) {
        mic_stats_t st;
        mic_stats_read(&st);
        // %FS in hundredths via integer math — this build has no float printf.
        uint32_t pk = (uint32_t)(((uint64_t)st.peak * 10000u) / MIC_FULL_SCALE);
        uint32_t rm = (uint32_t)(((uint64_t)st.rms  * 10000u) / MIC_FULL_SCALE);
        // Clicks are only comparable between runs once normalised by the interval
        // the caller happened to leave between two MIC commands.
        uint32_t cps10 = st.elapsed_us
                       ? (uint32_t)(((uint64_t)st.clicks * 10000000ull) / st.elapsed_us) : 0;
        char b[160];
        // Frames actually decoded per second. Derived from the block count and the
        // wall clock, so it owes nothing to the rate we *asked* for -- it is the
        // check that a RATE override really reached the PIO divider.
        uint32_t frames = st.blocks * MIC_BLOCK_FRAMES;
        uint32_t fsmeas = st.elapsed_us
                        ? (uint32_t)(((uint64_t)frames * 1000000ull) / st.elapsed_us) : 0;
        uint32_t per_mf = frames
                        ? (uint32_t)(((uint64_t)st.clicks * 1000000ull) / frames) : 0;
        uint32_t cmax   = (uint32_t)(((uint64_t)st.click_max * 10000u) / MIC_FULL_SCALE);

        snprintf(b, sizeof b,
                 "MIC fs=%u (meas %u) blocks=%u peak=%d (%u.%02u%%FS) rms=%d (%u.%02u%%FS) ovr=%u drop=%u\r\n",
                 (unsigned)mic_sample_rate_hz(), (unsigned)fsmeas, (unsigned)st.blocks,
                 (int)st.peak, (unsigned)(pk / 100), (unsigned)(pk % 100),
                 (int)st.rms,  (unsigned)(rm / 100), (unsigned)(rm % 100),
                 (unsigned)st.overruns, (unsigned)st.dropped);
        cdc_print(b);
        snprintf(b, sizeof b,
                 "    clicks=%u (%u.%u/s, %u/Mframe) max=%d (%u.%02u%%FS) repair=%d\r\n",
                 (unsigned)st.clicks, (unsigned)(cps10 / 10), (unsigned)(cps10 % 10),
                 (unsigned)per_mf, (int)st.click_max,
                 (unsigned)(cmax / 100), (unsigned)(cmax % 100), mic_declick());
        cdc_print(b);

        // Amplitude distribution, non-empty buckets only. Bucket N counts
        // deviations in [2^N, 2^(N+1)); read it as "which bit got flipped".
        // A tight cluster up in the high bins is the single-bit cable error
        // signature; a smear across the low bins is this detector tripping on
        // its own noise estimate, and those two want very different responses.
        char   h[288];
        size_t n = (size_t)snprintf(h, sizeof h, "    amp log2:");
        if (n >= sizeof h) n = sizeof h - 1u;          // snprintf returns would-be length
        bool any = false;
        for (uint32_t i = 0; i < MIC_CLICK_BINS; i++) {
            if (!st.click_hist[i]) continue;
            if (n + 32u >= sizeof h) break;            // always room for one entry + tail
            any = true;
            n += (size_t)snprintf(h + n, sizeof h - n, " %u:%u",
                                  (unsigned)i, (unsigned)st.click_hist[i]);
            if (n >= sizeof h) { n = sizeof h - 1u; break; }
        }
        snprintf(h + n, sizeof h - n, "%s\r\n", any ? "" : " (none)");
        cdc_print(h);
        snprintf(b, sizeof b,
                 "    spk: src=%d tone=%uHz level=%d%%FS vol=%d%% eq=%s under=%u | usbout=%d mute=%d "
                 "frames=%u buf=%u over=%u dry=%u\r\n",
                 (int)spk_source(), (unsigned)spk_tone_hz(), spk_level(),
                 spk_volume_pct(), spk_voice_name(), (unsigned)spk_underruns(),
                 usb_audio_out_streaming(), usb_audio_out_muted(),
                 (unsigned)usb_audio_out_frames(), (unsigned)spk_usb_level(),
                 (unsigned)spk_usb_overruns(), (unsigned)spk_usb_underruns());
        cdc_print(b);
        snprintf(b, sizeof b, "    usb: streaming=%d mute=%d gain=x%d vol=%ddB band=%s frames=%u under=%u drift=%u eprec=%u\r\n",
                 usb_audio_streaming(), usb_audio_muted(), usb_audio_gain(),
                 usb_audio_volume_db(), usb_audio_band_name(),
                 (unsigned)usb_audio_frames(), (unsigned)usb_audio_underruns(),
                 (unsigned)usb_audio_drift_drops(), (unsigned)usb_audio_ep_recoveries());
        cdc_print(b);
    }
    else if (strncmp(line, "BOOTSEL", 7) == 0 || strncmp(line, "DFU", 3) == 0) {
        // Reboot into the ROM UF2 bootloader — no BOOTSEL button, no unplugging.
        cdc_print("ACK BOOTSEL - rebooting to UF2 mode\r\n");
        ringer_stop();          // HV down and bell grounded BEFORE we lose control of the GPIOs
        trace_mark_clean();     // a deliberate reboot is not a hang
        // Let the ACK actually reach the host before the USB device vanishes.
        // Blocking is fine here: we still pump tud_task(), and we're about to reset.
        absolute_time_t t = make_timeout_time_ms(50);
        while (absolute_time_diff_us(get_absolute_time(), t) > 0) tud_task();
#if STATUS_LED_PRESENT
        reset_usb_boot(1u << PIN_STATUS_LED, 0);   // LED blinks as bootloader activity
#else
        reset_usb_boot(0, 0);
#endif
        // never returns
    }
    else if (strncmp(line, "DPIN", 4) == 0) { dial_selftest(); }   // bring-up: probe dial pins
    else if (strncmp(line, "HELP", 4) == 0 || line[0] == '?') {
        cdc_print("cmds: RING | STOP | VOL <0-100> | HV ON|OFF | STATUS\r\n"
                  "      MIC | MICRAW | MICGAIN <1-64> | BAND OFF|WIDE|PHONE | DECLICK ON|OFF\r\n"
                  "      TONE <hz> [level%] | TONE OFF | SPKVOL <0-100> | SPKEQ FLAT|WARM|PHONE\r\n"
                  "      RATE <hz> | PADS <2|4|8|12> [FAST|SLOW]  (BCLK/LRCLK)\r\n"
                  "      PADSD <2|4|8|12> [FAST|SLOW]  (DOUT alone) | SISWEEP [secs] | SISWEEP OFF\r\n"
                  "      DSTRESS <0-100> | DSTRESS OFF   (silent DOUT aggressor)\r\n"
                  "      TRACE [CLEAR] | DPIN | BOOTSEL\r\n");
    }
    else if (line[0]) cdc_print("ERR unknown (try HELP)\r\n");
}

static void cdc_task(void) {
    static char buf[64];
    static uint8_t len = 0;
    while (tud_cdc_available()) {
        char ch = (char)tud_cdc_read_char();
        if (ch == '\r' || ch == '\n') {
            buf[len] = 0;
            if (len) handle_command(buf);
            len = 0;
        } else if (len < sizeof(buf) - 1) {
            buf[len++] = ch;
        }
    }
}

// ---------------------------------------------------------------------------
// main
// ---------------------------------------------------------------------------
int main(void) {
    // FIRST: recover the breadcrumb from a previous life and decide whether to
    // come back up with audio hidden. Must precede any watchdog use.
    trace_boot_check();

    // HOOK input
    gpio_init(PIN_HOOK_SW);
    gpio_set_dir(PIN_HOOK_SW, GPIO_IN);

#if STATUS_LED_PRESENT
    gpio_init(PIN_STATUS_LED);
    gpio_set_dir(PIN_STATUS_LED, GPIO_OUT);
#endif

    ringer_init();        // HV_EN low, both legs low, bell grounded
    dial_init();
    mic_init();           // full-duplex I2S SM + RX DMA (must precede spk_init)
    spk_init();           // earpiece TX DMA on the same state machine
    usb_audio_init();     // UAC2 mic endpoint (streams only when the host opens it)
    ringer_set_volume_pct(60);

    TRACE(TR_PRE_TUD_INIT);
    tud_init(0);          // device rhport 0

    // 2 s is far longer than any legitimate main-loop pass; if we blow it, we
    // hung, and the reboot both recovers the board and preserves the breadcrumb.
    watchdog_enable(2000, 1);

    hook_state   = hook_offhook_raw();
    hook_changed = get_absolute_time();

    absolute_time_t led_t = get_absolute_time();

    while (true) {
        watchdog_update();
        TRACE(TR_MAIN_LOOP);
        tud_task();          // USB device stack
        cdc_task();          // parse RING/STOP/VOL/...
        banner_task();       // greet a terminal that just opened the port
        ringer_task();       // cadence + safety timeout
        mic_task();          // decode captured I2S blocks
        spk_task();          // refill earpiece TX blocks
        usb_audio_task();    // sweep stale iso endpoints (see usb_audio.c)
        si_sweep_task();     // signal-integrity rate sweep, when one is running

        // dial -> keypad
        int d = dial_poll();
        if (d >= 0) {
            kq_push(digit_to_keycode(d));
            char b[24]; snprintf(b, sizeof b, "DIAL %d\r\n", d); cdc_print(b);
        }
        hid_keyboard_task();

        // hook -> telephony + cancel any ring in progress
        bool off;
        if (poll_hook_edge(&off)) {
            hid_send_hook(off);
            cdc_print(off ? "OFFHOOK\r\n" : "ONHOOK\r\n");
            if (off && ringer_is_active()) ringer_stop();  // lifting answers the call
        }

#if STATUS_LED_PRESENT
        // heartbeat; solid-ish while ringing
        if (absolute_time_diff_us(led_t, get_absolute_time()) >
            (ringer_is_active() ? 120000 : 700000)) {
            gpio_xor_mask(1u << PIN_STATUS_LED);
            led_t = get_absolute_time();
        }
#endif
    }
}

// ---- HID class callbacks (required by TinyUSB) -----------------------------
uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id,
                               hid_report_type_t report_type,
                               uint8_t *buffer, uint16_t reqlen) {
    (void)instance; (void)report_id; (void)report_type; (void)buffer; (void)reqlen;
    return 0;
}
void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id,
                           hid_report_type_t report_type,
                           uint8_t const *buffer, uint16_t bufsize) {
    (void)instance; (void)report_id; (void)report_type; (void)buffer; (void)bufsize;
}
