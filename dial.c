// dial.c — decode a Western Electric rotary dial into digits.
//
// A rotary dial has two contact sets:
//   OFF-NORMAL : closes when you pull the finger-wheel off rest, opens again when
//                the wheel has fully returned. Brackets one digit.
//   PULSE      : normally closed; as the wheel returns it OPENS N times for digit
//                N (ten opens for "0"). 10 pulses-per-second, ~60/40 break/make.
//
// Contacts close to GND with on-board pull-ups, so electrically: closed -> reads 0.
// We define logical "made" = contact closed. Each pulse = one open->close cycle;
// we count the contact-open events while a digit is in progress.

#include "dial.h"
#include "pins.h"
#include "pico/stdlib.h"

#define PULSE_DEBOUNCE_US   4000   // pulses are ~40-60 ms wide; 4 ms rejects bounce
#define OFFNORM_SETTLE_US  20000   // wait after off-normal releases before finalizing

// raw read -> logical "made" (contact closed)
static inline bool made(uint pin) {
#if DIAL_CONTACTS_ACTIVE_LOW
    return gpio_get(pin) == 0;
#else
    return gpio_get(pin) != 0;
#endif
}

static bool            s_dialing       = false;
static int             s_count         = 0;
static bool            s_pulse_made     = true;   // last debounced pulse state
static absolute_time_t s_pulse_changed;
static absolute_time_t s_offnorm_released;
static bool            s_pending_finalize = false;

void dial_init(void) {
    gpio_init(PIN_DIAL_PULSE);
    gpio_init(PIN_DIAL_OFFNORM);
    gpio_set_dir(PIN_DIAL_PULSE,   GPIO_IN);
    gpio_set_dir(PIN_DIAL_OFFNORM, GPIO_IN);
    // On-board RC + pull-ups exist; enable internal pull-ups too for safety.
    gpio_pull_up(PIN_DIAL_PULSE);
    gpio_pull_up(PIN_DIAL_OFFNORM);
    s_pulse_made    = made(PIN_DIAL_PULSE);
    s_pulse_changed = get_absolute_time();
}

bool dial_in_progress(void) { return s_dialing; }

int dial_poll(void) {
    absolute_time_t now = get_absolute_time();
    bool offnorm = made(PIN_DIAL_OFFNORM);

    // --- start of a digit -------------------------------------------------
    if (offnorm && !s_dialing) {
        s_dialing          = true;
        s_count            = 0;
        s_pending_finalize = false;
        s_pulse_made       = made(PIN_DIAL_PULSE);
        s_pulse_changed    = now;
    }

    // --- count pulses while dialing (debounced edge: made -> open) ---------
    if (s_dialing) {
        bool p = made(PIN_DIAL_PULSE);
        if (p != s_pulse_made &&
            absolute_time_diff_us(s_pulse_changed, now) > PULSE_DEBOUNCE_US) {
            s_pulse_made    = p;
            s_pulse_changed = now;
            if (!p) s_count++;            // count each contact-open = one pulse
        }
    }

    // --- end of a digit: off-normal released, then settle, then emit ------
    if (!offnorm && s_dialing && !s_pending_finalize) {
        s_pending_finalize  = true;
        s_offnorm_released  = now;
    }
    if (s_pending_finalize &&
        absolute_time_diff_us(s_offnorm_released, now) > OFFNORM_SETTLE_US) {
        s_dialing          = false;
        s_pending_finalize = false;
        int digit = s_count;
        if (digit == 10) digit = 0;       // ten pulses == "0"
        if (digit >= 0 && digit <= 9 && s_count > 0) return digit;
        // (s_count==0 -> spurious off-normal blip, ignore)
    }
    return -1;
}
