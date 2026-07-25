// ringer.h — 100 kHz SPWM bell ringer for the WE500 ringer via IR2104 H-bridge.
#pragma once
#include <stdbool.h>

// Bell System cadence: 2 s ring, 4 s silent, repeat. Safety auto-stop after N s.
#define RING_ON_MS        2000
#define RING_OFF_MS       4000
#define RING_MAX_MS       30000   // give up ringing after this if nobody answers
#define HV_SETTLE_MS         8    // let +170V boost stabilize before SPWM starts

void  ringer_init(void);                 // configure pins/PWM, outputs left safe/idle
void  ringer_set_volume_pct(int pct);    // 0..100  -> modulation index 0..~0.9

// High-level non-blocking ring session. Call ringer_task() often from main loop.
void  ringer_start(void);                // begin a cadenced ring session
void  ringer_stop(void);                 // stop immediately, drop HV, bell grounded
bool  ringer_is_active(void);
void  ringer_task(void);                 // drives cadence + safety timeout

// Low-level (exposed for test/CLI): not normally called directly.
void  ringer_hv_enable(bool en);
bool  ringer_hv_enabled(void);           // last commanded HV_EN state (for STATUS)
