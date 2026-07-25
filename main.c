// main.c — BENCO USB Rotary Phone, body-board firmware (Rev dash).
//
// This build covers the two pieces we set out to nail down:
//   * SPWM bell ringer  (100 kHz carrier, 20 Hz, software volume, safe HV sequencing)
//   * USB HID            (rotary dial -> keypad digits, hook -> telephony + ring cancel)
//   * CDC command line   (RING / STOP / VOL / HV / STATUS) to drive + test the ringer
//
// Deferred to next session: UAC1 audio (I2S in/out) + sidetone/bandlimit DSP.

#include "pico/stdlib.h"
#include "tusb.h"
#include "pins.h"
#include "ringer.h"
#include "dial.h"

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
static void cdc_print(const char *s) {
    tud_cdc_write(s, strlen(s));
    tud_cdc_write_flush();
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
        snprintf(b, sizeof b, "ringing=%d hv=%d offhook=%d dialing=%d\r\n",
                 ringer_is_active(), ringer_hv_enabled(), hook_state, dial_in_progress());
        cdc_print(b);
    }
    else if (strncmp(line, "DPIN", 4) == 0) { dial_selftest(); }   // bring-up: probe dial pins
    else if (strncmp(line, "HELP", 4) == 0 || line[0] == '?') {
        cdc_print("cmds: RING | STOP | VOL <0-100> | HV ON|OFF | STATUS | DPIN\r\n");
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
    // HOOK input
    gpio_init(PIN_HOOK_SW);
    gpio_set_dir(PIN_HOOK_SW, GPIO_IN);

#if STATUS_LED_PRESENT
    gpio_init(PIN_STATUS_LED);
    gpio_set_dir(PIN_STATUS_LED, GPIO_OUT);
#endif

    ringer_init();        // HV_EN low, bell grounded, carrier idling at 0% duty
    dial_init();
    ringer_set_volume_pct(60);

    tud_init(0);          // device rhport 0

    hook_state   = hook_offhook_raw();
    hook_changed = get_absolute_time();

    absolute_time_t led_t = get_absolute_time();

    while (true) {
        tud_task();          // USB device stack
        cdc_task();          // parse RING/STOP/VOL/...
        ringer_task();       // cadence + safety timeout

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
