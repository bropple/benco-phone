// dial.c — decode a Western Electric rotary dial into digits.
//
// A rotary dial has two contact sets. Bench-confirmed polarity on THIS hardware
// (they idle at opposite levels — the flags live in pins.h):
//   OFF-NORMAL : engaged while the finger-wheel is off rest; brackets one digit.
//                Idles LOW, driven HIGH while dialing  -> active-high.
//   PULSE      : idles HIGH; as the wheel returns it dips LOW N times for digit N
//                (ten dips for "0"). ~10 pulses/sec    -> active-low.
//
// We count each pulse on its trailing edge (return to idle) while off-normal is
// engaged. A stability debounce rejects contact chatter shorter than the window.

#include "dial.h"
#include "pins.h"
#include "pico/stdlib.h"

#include "tusb.h"     // CDC: used by the DPIN self-test and the optional trace
#include <stdio.h>

// Per-digit CDC trace from dial_poll() (start/pulse/release/finalize + raw edge
// dump). Off for normal use so it doesn't spam the CDC line the HID digits
// share; flip to 1 to re-diagnose dialing. The DPIN self-test stays available
// regardless. (Counting verified on hardware 2026-07-09: digits 1-0 all decode.)
#define DIAL_DEBUG 0

#define PULSE_DEBOUNCE_US   4000   // pulses are ~40-60 ms wide; 4 ms rejects bounce
#define OFFNORM_SETTLE_US  20000   // wait after off-normal releases before finalizing

// The two dial contacts idle at OPPOSITE levels (see pins.h), so each has its
// own sense. "pulse active" = an impulse is pulling GPIO0 low; "off-normal
// engaged" = the dial is being operated (GPIO1 driven high).
static inline bool pulse_active(void) {
#if DIAL_PULSE_ACTIVE_LOW
    return gpio_get(PIN_DIAL_PULSE) == 0;
#else
    return gpio_get(PIN_DIAL_PULSE) != 0;
#endif
}
static inline bool offnorm_engaged(void) {
#if DIAL_OFFNORM_ACTIVE_HIGH
    return gpio_get(PIN_DIAL_OFFNORM) != 0;
#else
    return gpio_get(PIN_DIAL_OFFNORM) == 0;
#endif
}

static bool            s_dialing       = false;
static int             s_count         = 0;
static bool            s_pulse_made     = true;   // last debounced pulse state
static absolute_time_t s_pulse_changed;
static absolute_time_t s_offnorm_released;
static bool            s_pending_finalize = false;

#if DIAL_DEBUG
// Event-driven (not per-poll) so it can't flood CDC / stall tud_task().
// Unconditional write (like main.c cdc_print) so it shows even on terminals
// that don't assert DTR; tud_cdc_write is non-blocking and drops when unmounted.
static void dial_dbg(const char *tag) {
    char b[72];
    int n = snprintf(b, sizeof b, "DBG %-8s g0=%d g1=%d cnt=%d dialing=%d\r\n",
                     tag, gpio_get(PIN_DIAL_PULSE), gpio_get(PIN_DIAL_OFFNORM),
                     s_count, (int)s_dialing);
    tud_cdc_write(b, n);
    tud_cdc_write_flush();
}

// Raw GPIO0 edge capture for one digit: record every transition + timing, dump
// once at finalize. Tells us the true pulse polarity / width / edge count.
#define DIAL_TRACE_MAX 96
static absolute_time_t s_tr_t[DIAL_TRACE_MAX];
static uint8_t         s_tr_l[DIAL_TRACE_MAX];
static int             s_tr_n;
static int             s_tr_last;                 // last raw g0 sampled (-1 = none)

static void dial_trace_reset(void) { s_tr_n = 0; s_tr_last = -1; }

static void dial_trace_sample(absolute_time_t now) {
    int lvl = gpio_get(PIN_DIAL_PULSE);
    if (lvl != s_tr_last) {
        s_tr_last = lvl;
        if (s_tr_n < DIAL_TRACE_MAX) {
            s_tr_t[s_tr_n] = now; s_tr_l[s_tr_n] = (uint8_t)lvl; s_tr_n++;
        }
    }
}

static void dial_trace_dump(void) {
    char b[480];
    int n = snprintf(b, sizeof b, "TRACE g0 edges=%d:", s_tr_n);
    for (int i = 0; i < s_tr_n && n < (int)sizeof b - 16; i++) {
        uint32_t dms = i ? (uint32_t)(absolute_time_diff_us(s_tr_t[i - 1], s_tr_t[i]) / 1000) : 0;
        n += snprintf(b + n, sizeof b - n, " %d@%lu", s_tr_l[i], (unsigned long)dms);
    }
    n += snprintf(b + n, sizeof b - n, "\r\n");
    tud_cdc_write(b, n); tud_cdc_write_flush();
    dial_trace_reset();
}
#else
#define dial_dbg(tag)         ((void)0)
#define dial_trace_reset()    ((void)0)
#define dial_trace_sample(x)  ((void)0)
#define dial_trace_dump()     ((void)0)
#endif

void dial_init(void) {
    gpio_init(PIN_DIAL_PULSE);
    gpio_init(PIN_DIAL_OFFNORM);
    gpio_set_dir(PIN_DIAL_PULSE,   GPIO_IN);
    gpio_set_dir(PIN_DIAL_OFFNORM, GPIO_IN);
    // On-board RC + pull-ups exist; enable internal pull-ups too for safety.
    gpio_pull_up(PIN_DIAL_PULSE);
    gpio_pull_up(PIN_DIAL_OFFNORM);
    s_pulse_made    = pulse_active();
    s_pulse_changed = get_absolute_time();
}

bool dial_in_progress(void) { return s_dialing; }

void dial_selftest(void) {
    const uint  pins[2] = { PIN_DIAL_PULSE, PIN_DIAL_OFFNORM };
    const char *nm[2]   = { "g0 PULSE  ", "g1 OFFNORM" };
    for (int i = 0; i < 2; i++) {
        uint pin = pins[i];
        gpio_pull_down(pin); busy_wait_us(3000); int lo = gpio_get(pin);
        gpio_pull_up(pin);   busy_wait_us(3000); int hi = gpio_get(pin);
        gpio_pull_up(pin);   // restore the runtime default
        const char *verdict =
            (lo == 0 && hi == 1) ? "follows pull -> input OK, pin idle/floating"
          : (lo == 1 && hi == 1) ? "STUCK HIGH -> externally driven/clamped high"
          : (lo == 0 && hi == 0) ? "STUCK LOW  -> externally driven/clamped low"
          :                        "inconsistent -> noisy/marginal";
        char b[96];
        int n = snprintf(b, sizeof b, "SELFTEST %s pd=%d pu=%d : %s\r\n",
                         nm[i], lo, hi, verdict);
        tud_cdc_write(b, n); tud_cdc_write_flush();
    }
}

int dial_poll(void) {
    absolute_time_t now = get_absolute_time();
    bool offnorm = offnorm_engaged();

    // --- start of a digit -------------------------------------------------
    if (offnorm && !s_dialing) {
        s_dialing          = true;
        s_count            = 0;
        s_pending_finalize = false;
        s_pulse_made       = pulse_active();
        s_pulse_changed    = now;
        dial_trace_reset();
        dial_dbg("start");
    }

    // --- count pulses while dialing ---------------------------------------
    // Debounce is a STABILITY filter, not a lockout: only commit an edge once
    // the new level has held uninterrupted for PULSE_DEBOUNCE_US. Every poll
    // the level still matches the committed state, restart the window (same
    // pattern as the hook debounce in main.c). Without that restart, contact
    // chatter lasting longer than the window is counted as extra pulses, count
    // overshoots 10, and the finalize guard silently drops the whole digit.
    if (s_dialing) {
        dial_trace_sample(now);
        bool p = pulse_active();
        if (p != s_pulse_made &&
            absolute_time_diff_us(s_pulse_changed, now) > PULSE_DEBOUNCE_US) {
            s_pulse_made    = p;
            s_pulse_changed = now;
            if (!p) { s_count++; dial_dbg("pulse"); }   // pulse returned to idle = one pulse
        }
        if (p == s_pulse_made) s_pulse_changed = now;   // stable: restart window
    }

    // --- end of a digit: off-normal released, then settle, then emit ------
    if (!offnorm && s_dialing && !s_pending_finalize) {
        s_pending_finalize  = true;
        s_offnorm_released  = now;
        dial_dbg("release");
    }
    if (s_pending_finalize &&
        absolute_time_diff_us(s_offnorm_released, now) > OFFNORM_SETTLE_US) {
        s_dialing          = false;
        s_pending_finalize = false;
        int digit = s_count;
        if (digit == 10) digit = 0;       // ten pulses == "0"
        bool emit = (digit >= 0 && digit <= 9 && s_count > 0);
#if DIAL_DEBUG
        {
            char b[72];
            int n = snprintf(b, sizeof b, "DBG finalize cnt=%d digit=%d emit=%d\r\n",
                             s_count, digit, (int)emit);
            tud_cdc_write(b, n); tud_cdc_write_flush();
        }
        dial_trace_dump();
#endif
        if (emit) return digit;
        // (s_count==0 -> spurious off-normal blip, ignore)
    }
    return -1;
}
