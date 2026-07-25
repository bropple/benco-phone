// ringer.c — sinusoidal-PWM bell ringer.
//
// Topology recap (body board HV section):
//   GPIO4 (PWM2A) -> [isolator] -> IR2104(U20).IN -> half-bridge leg A (Q1/Q2)
//   GPIO5 (PWM2B) -> [isolator] -> IR2104(U21).IN -> half-bridge leg B (Q3/Q4)
//   Bell coils hang differentially between leg A and leg B outputs.
//   GPIO6 (HV_EN) -> [isolator] -> enables the 12V->170V boost module.
//
// The IR2104 generates its own complementary HO/LO with internal deadtime, so we
// feed ONE duty per leg. Driving the legs anti-phase makes the differential bell
// voltage  V = (dutyA - dutyB) * Vbus = m*sin(wt)*Vbus  — a clean 20 Hz sine that
// the coil inductance filters out of the 100 kHz carrier.
//
//   dutyA = 0.5 + 0.5*m*sin(phase)
//   dutyB = 0.5 - 0.5*m*sin(phase)   == 1.0 - dutyA   -> levelB = TOP - levelA
//
// Idle/safe state: both legs at 0% -> both IR2104 INs low -> both low-side FETs on
// -> both bell terminals pulled to HGND (bell shorted to ground, no switching).

#include "ringer.h"
#include "pins.h"
#include "pico/stdlib.h"
#include "hardware/pwm.h"
#include "hardware/clocks.h"
#include <math.h>

// ---- Carrier / sine parameters ---------------------------------------------
// PWM period in sysclk ticks. At the default 125 MHz sysclk: 125e6/1250 = 100 kHz.
#define PWM_TOP        1250u                 // 1250 duty levels (~10.3 bits)
#define CARRIER_HZ     (clock_get_hz(clk_sys) / PWM_TOP)  // = 100 kHz at default clk
#define TABLE_LEN      256u                  // sine samples per ring cycle (pow2)
#define RING_FREQ_HZ   20u
// Timer step so that TABLE_LEN steps == one 20 Hz cycle. 1e6/(20*256) ≈ 195 us
// -> effective ring freq ≈ 20.03 Hz (0.16% high; inaudible on a mechanical bell).
#define STEP_PERIOD_US (1000000 / (RING_FREQ_HZ * TABLE_LEN))

// Modulation-index ceiling. Capped below 1.0 so duty never reaches 0%/100%, which
// would starve the IR2104 high-side bootstrap (it refreshes while the low-side is on).
#define M_MAX          0.90f

static uint16_t s_tableA[TABLE_LEN];         // precomputed leg-A compare values
static volatile uint16_t s_idx = 0;
static uint        s_slice;
static repeating_timer_t s_timer;
static bool        s_timer_running = false;
static float       s_m = 0.60f;              // default modulation index

// Cadence FSM
typedef enum { RS_IDLE, RS_ARMING, RS_BURST_ON, RS_BURST_OFF } ring_state_t;
static ring_state_t s_state = RS_IDLE;
static absolute_time_t s_phase_deadline;     // next cadence transition
static absolute_time_t s_session_deadline;   // hard safety stop

// ---- sine table ------------------------------------------------------------
static void rebuild_table(void) {
    for (uint i = 0; i < TABLE_LEN; i++) {
        float ph    = (2.0f * (float)M_PI * (float)i) / (float)TABLE_LEN;
        float dutyA = 0.5f + 0.5f * s_m * sinf(ph);
        int   lvl   = (int)lroundf(dutyA * (float)PWM_TOP);
        if (lvl < 1)            lvl = 1;             // never quite 0%
        if (lvl > (int)PWM_TOP - 1) lvl = PWM_TOP-1; // never quite 100%
        s_tableA[i] = (uint16_t)lvl;
    }
}

// ---- 5.12 kHz step ISR: walk the table, write both legs anti-phase ----------
static bool step_cb(repeating_timer_t *rt) {
    (void)rt;
    uint16_t a = s_tableA[s_idx];
    pwm_set_both_levels(s_slice, a, PWM_TOP - a);   // chA = a, chB = TOP-a
    s_idx = (s_idx + 1u) & (TABLE_LEN - 1u);
    return true;
}

static void spwm_run(bool on) {
    if (on && !s_timer_running) {
        s_idx = 0;
        add_repeating_timer_us(-(int)STEP_PERIOD_US, step_cb, NULL, &s_timer);
        s_timer_running = true;
    } else if (!on && s_timer_running) {
        cancel_repeating_timer(&s_timer);
        s_timer_running = false;
        pwm_set_both_levels(s_slice, 0, 0);          // back to safe grounded idle
    }
}

// ---- public API ------------------------------------------------------------
void ringer_init(void) {
    // HV enable: drive low (boost OFF) before anything else.
    gpio_init(PIN_HV_EN);
    gpio_set_dir(PIN_HV_EN, GPIO_OUT);
    gpio_put(PIN_HV_EN, 0);

    // PWM pins on slice 2 (both channels share one counter -> phase-locked).
    gpio_set_function(PIN_PWM_A, GPIO_FUNC_PWM);
    gpio_set_function(PIN_PWM_B, GPIO_FUNC_PWM);
    s_slice = pwm_gpio_to_slice_num(PIN_PWM_A);   // == 2

    pwm_config c = pwm_get_default_config();
    pwm_config_set_clkdiv_int(&c, 1);             // full sysclk -> 100 kHz carrier
    pwm_config_set_wrap(&c, PWM_TOP - 1);         // counts 0..1249 -> 1250-tick period
    pwm_init(s_slice, &c, false);                 // start stopped
    pwm_set_both_levels(s_slice, 0, 0);           // safe idle (both legs grounded)
    pwm_set_enabled(s_slice, true);               // carrier runs; 0% duty = no ring

    rebuild_table();
    s_state = RS_IDLE;
}

void ringer_set_volume_pct(int pct) {
    if (pct < 0)   pct = 0;
    if (pct > 100) pct = 100;
    s_m = (M_MAX * (float)pct) / 100.0f;
    rebuild_table();                              // safe: not in the audio hot path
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
    spwm_run(false);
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
            spwm_run(true);
            s_phase_deadline = make_timeout_time_ms(RING_ON_MS);
            s_state = RS_BURST_ON;
            break;
        case RS_BURST_ON:                           // 2 s ring done -> silent gap
            spwm_run(false);
            s_phase_deadline = make_timeout_time_ms(RING_OFF_MS);
            s_state = RS_BURST_OFF;
            break;
        default: break;
    }
}
