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
        char b[128];
        snprintf(b, sizeof b,
                 "MIC fs=%u blocks=%u peak=%d (%u.%02u%%FS) rms=%d (%u.%02u%%FS) ovr=%u drop=%u clicks=%u (declick=%d)\r\n",
                 (unsigned)mic_sample_rate_hz(), (unsigned)st.blocks,
                 (int)st.peak, (unsigned)(pk / 100), (unsigned)(pk % 100),
                 (int)st.rms,  (unsigned)(rm / 100), (unsigned)(rm % 100),
                 (unsigned)st.overruns, (unsigned)st.dropped,
                 (unsigned)st.clicks, mic_declick());
        cdc_print(b);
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
        ringer_task();       // cadence + safety timeout
        mic_task();          // decode captured I2S blocks
        spk_task();          // refill earpiece TX blocks
        usb_audio_task();    // sweep stale iso endpoints (see usb_audio.c)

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
