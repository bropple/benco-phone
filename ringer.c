// ringer.c — 20 Hz square-wave bell ringer.
//
// Topology recap (body board HV section):
//   GPIO4 (LEG_A) -> [isolator] -> IR2104(U20).IN -> half-bridge leg A (Q1/Q2)
//   GPIO5 (LEG_B) -> [isolator] -> IR2104(U21).IN -> half-bridge leg B (Q3/Q4)
//   Bell coils hang differentially between leg A and leg B outputs.
//   GPIO6 (HV_EN) -> [isolator] -> enables the 12V->170V boost module.
//
// Each IR2104 takes ONE input and generates its own complementary HO/LO with
// internal deadtime, so a leg's GPIO is simply "which way is this half-bridge
// pointing": high = that terminal to +170V, low = that terminal to HGND.
//
// Drive scheme: direct diagonal alternation.
//   leg A high / leg B low   -> bell sees +Vbus     (assert window)
//   both legs low            -> bell shorted to HGND (dead time / silent remainder)
//   leg A low  / leg B high  -> bell sees -Vbus     (assert window)
//   both legs low            -> dead time again
// Repeat at RING_DRIVE_HZ. A telephone bell is a mechanical resonator with a
// biased armature — it only needs alternating polarity near 20 Hz, not a
// reconstructed sine.
//
// WHY THIS REPLACED THE 100 kHz SPWM (see ringer.c.spwm for the old version):
// each H-bridge output node carries a 47 nF film cap directly to ground, ahead
// of the series filter inductors. A 100 kHz carrier hard-switches those caps
// every cycle: CV^2*f = 47nF * 170^2 * 100k ~= 136 W, which collapsed the rail
// from 170 V to ~62 V. Square-wave drive cuts transitions from ~200k/sec to
// ~80/sec, making that loss negligible (well under 0.1 W).
//
// Idle/safe state: both legs low -> both IR2104 INs low -> both low-side FETs on
// -> both bell terminals pulled to HGND (bell shorted to ground, no switching).
//
// ---- IR2104 BOOTSTRAP DROOP — READ BEFORE RAISING DRIVE_MAX_PCT ------------
// Holding a leg high keeps that IR2104's high side on continuously, and its
// bootstrap cap gets no refresh for the whole assert window. Droop = I*t/C with
// C_boot = 1uF (measured on this board) and IQBS <= 150 uA:
//
//   VOL 100 -> 22.5 ms assert -> 3.4 V droop -> ~11.3 V starts, ~7.9 V ends
//   VOL  80 -> 18.0 ms assert -> 2.7 V droop -> ends ~8.6 V
//   VOL  60 -> 13.5 ms assert -> 2.0 V droop -> ends ~9.3 V
//   VOL  40 ->  9.0 ms assert -> 1.4 V droop -> ends ~10.0 V
//
// The IR2104 Vbs falling UVLO is ~8.2 V typical. So even with the 90% cap,
// VOL 100 lands BELOW it and the high side may drop out near the end of each
// half-cycle. VOL <= ~80 stays above UVLO; the VOL 40 bring-up point has
// comfortable margin. Scope Vbs at the top of the volume range before trusting
// it. If you need full-scale drive, the fix is either a larger C_boot or a
// brief mid-window refresh pulse (pull the asserted leg low ~75 us partway
// through) — at ~160 transitions/sec that is still nowhere near the old loss.

#include "ringer.h"
#include "pins.h"
#include "pico/stdlib.h"

// Half-cycle length: one diagonal's slot, assert window + silent remainder.
#define HALF_PERIOD_US  (1000000u / (RING_DRIVE_HZ * 2u))   // 25000 us at 20 Hz

// Assert window and the silent remainder that follows it, recomputed by
// ringer_set_volume_pct(). Read from the alarm callback, so keep them volatile.
static volatile uint32_t s_assert_us = 0;
static volatile uint32_t s_gap_us    = HALF_PERIOD_US;

static volatile bool     s_drive_on  = false;   // gate for the alarm callback
static volatile uint8_t  s_phase     = 0;       // 0:A on 1:gap 2:B on 3:gap
static alarm_id_t        s_alarm     = 0;

// Cadence FSM
typedef enum { RS_IDLE, RS_ARMING, RS_BURST_ON, RS_BURST_OFF } ring_state_t;
static ring_state_t s_state = RS_IDLE;
static absolute_time_t s_phase_deadline;     // next cadence transition
static absolute_time_t s_session_deadline;   // hard safety stop

// ---- leg primitives --------------------------------------------------------
// Every assert drops the opposite leg FIRST, so the two diagonals can never be
// asserted together even if a phase is ever entered out of order.
static inline void legs_off(void) {
    gpio_put(PIN_PWM_A, 0);
    gpio_put(PIN_PWM_B, 0);
}
static inline void assert_a(void) {
    gpio_put(PIN_PWM_B, 0);
    gpio_put(PIN_PWM_A, 1);
}
static inline void assert_b(void) {
    gpio_put(PIN_PWM_A, 0);
    gpio_put(PIN_PWM_B, 1);
}

// ---- 20 Hz alternation ------------------------------------------------------
// Returning a NEGATIVE value reschedules relative to when this alarm was due to
// fire (not when it returns), so the ring frequency doesn't drift with ISR latency.
static int64_t drive_cb(alarm_id_t id, void *ud) {
    (void)id; (void)ud;

    if (!s_drive_on) {          // cancelled underneath us — park and stop
        legs_off();
        return 0;
    }
    if (s_assert_us == 0) {     // VOL 0: stay silent, don't spin the alarm
        legs_off();
        s_phase = 0;
        return -(int64_t)HALF_PERIOD_US;
    }

    uint32_t next;
    switch (s_phase) {
        case 0:  assert_a();  next = s_assert_us; s_phase = 1; break;
        case 1:  legs_off();  next = s_gap_us;    s_phase = 2; break;
        case 2:  assert_b();  next = s_assert_us; s_phase = 3; break;
        default: legs_off();  next = s_gap_us;    s_phase = 0; break;
    }
    return -(int64_t)next;
}

static void drive_run(bool on) {
    if (on && !s_drive_on) {
        legs_off();
        s_phase    = 0;
        s_drive_on = true;
        // First tick after one dead time, so the rail sees both legs low briefly
        // before the first diagonal lands.
        s_alarm = add_alarm_in_us(RING_DEADTIME_US, drive_cb, NULL, true);
    } else if (!on && s_drive_on) {
        s_drive_on = false;      // clear BEFORE cancelling: an already-latched
        cancel_alarm(s_alarm);   // callback then parks and declines to reschedule
        s_alarm = 0;
        legs_off();              // back to safe grounded idle
    }
}

// ---- public API ------------------------------------------------------------
void ringer_init(void) {
    // HV enable: drive low (boost OFF) before anything else.
    gpio_init(PIN_HV_EN);
    gpio_set_dir(PIN_HV_EN, GPIO_OUT);
    gpio_put(PIN_HV_EN, 0);

    // Both legs as plain outputs, parked low (bell grounded, no switching).
    gpio_init(PIN_PWM_A);
    gpio_init(PIN_PWM_B);
    gpio_set_dir(PIN_PWM_A, GPIO_OUT);
    gpio_set_dir(PIN_PWM_B, GPIO_OUT);
    legs_off();

    s_state = RS_IDLE;
}

void ringer_set_volume_pct(int pct) {
    if (pct < 0)   pct = 0;
    if (pct > 100) pct = 100;

    // pct maps onto 0..DRIVE_MAX_PCT of the half-cycle.
    uint32_t assert_us =
        (uint32_t)(((uint64_t)HALF_PERIOD_US * (uint32_t)DRIVE_MAX_PCT * (uint32_t)pct) / 10000u);

    // Hard floor on the silent remainder, so dead time survives even if
    // DRIVE_MAX_PCT is ever tuned up to 100.
    const uint32_t max_assert = HALF_PERIOD_US - RING_DEADTIME_US;
    if (assert_us > max_assert) assert_us = max_assert;

    s_assert_us = assert_us;
    s_gap_us    = HALF_PERIOD_US - assert_us;
}

static bool s_hv_on = false;             // mirrors the HV_EN line for STATUS/readback
void ringer_hv_enable(bool en) { gpio_put(PIN_HV_EN, en ? 1 : 0); s_hv_on = en; }
bool ringer_hv_enabled(void)   { return s_hv_on; }

void ringer_start(void) {
    if (s_state != RS_IDLE) return;
    s_session_deadline = make_timeout_time_ms(RING_MAX_MS);
    ringer_hv_enable(true);                        // bring up +170V
    s_phase_deadline = make_timeout_time_ms(HV_SETTLE_MS);
    s_state = RS_ARMING;
}

void ringer_stop(void) {
    drive_run(false);
    ringer_hv_enable(false);                        // drop the rail
    s_state = RS_IDLE;
}

bool ringer_is_active(void) { return s_state != RS_IDLE; }

void ringer_task(void) {
    if (s_state == RS_IDLE) return;

    // Hard safety timeout regardless of cadence phase.
    if (absolute_time_diff_us(get_absolute_time(), s_session_deadline) < 0) {
        ringer_stop();
        return;
    }
    if (absolute_time_diff_us(get_absolute_time(), s_phase_deadline) > 0)
        return;                                     // still inside current phase

    switch (s_state) {
        case RS_ARMING:                             // rail settled -> first burst
        case RS_BURST_OFF:                          // silent gap done -> ring again
            drive_run(true);
            s_phase_deadline = make_timeout_time_ms(RING_ON_MS);
            s_state = RS_BURST_ON;
            break;
        case RS_BURST_ON:                           // 2 s ring done -> silent gap
            drive_run(false);
            s_phase_deadline = make_timeout_time_ms(RING_OFF_MS);
            s_state = RS_BURST_OFF;
            break;
        default: break;
    }
}
