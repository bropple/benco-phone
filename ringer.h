// ringer.h — 20 Hz square-wave bell ringer for the WE500 ringer via IR2104 H-bridge.
#pragma once
#include <stdbool.h>

// Bell System cadence: 2 s ring, 4 s silent, repeat. Safety auto-stop after N s.
#define RING_ON_MS        2000
#define RING_OFF_MS       4000
#define RING_MAX_MS       30000   // give up ringing after this if nobody answers
#define HV_SETTLE_MS         8    // let +170V boost stabilize before drive starts

// ---- Drive waveform knobs (bench-tunable) ----------------------------------
// Ring frequency. One full period = two diagonals, so each half-cycle is
// 1/(2*RING_DRIVE_HZ) = 25 ms at 20 Hz.
#define RING_DRIVE_HZ       20u

// Dead time inserted between diagonals, with BOTH legs low. Also enforced as a
// hard floor on the silent remainder of every half-cycle, so the two diagonals
// can never overlap regardless of the volume setting.
#define RING_DEADTIME_US    75u

// Ceiling on how much of a half-cycle the asserted diagonal may occupy.
// This is the IR2104 bootstrap guard — see the droop analysis in ringer.c.
// Do not raise this without re-checking Vbs against the UVLO on the bench.
#define DRIVE_MAX_PCT       90

void  ringer_init(void);                 // configure pins, outputs left safe/idle
void  ringer_set_volume_pct(int pct);    // 0..100 -> diagonal assertion duty 0..DRIVE_MAX_PCT

// High-level non-blocking ring session. Call ringer_task() often from main loop.
void  ringer_start(void);                // begin a cadenced ring session
void  ringer_stop(void);                 // stop immediately, drop HV, bell grounded
bool  ringer_is_active(void);
void  ringer_task(void);                 // drives cadence + safety timeout

// Low-level (exposed for test/CLI): not normally called directly.
void  ringer_hv_enable(bool en);
bool  ringer_hv_enabled(void);           // last commanded HV_EN state (for STATUS)
