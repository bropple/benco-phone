// dial.h — rotary (pulse) dial decoder.
#pragma once
#include <stdbool.h>

void dial_init(void);

// Poll often from the main loop. Returns a completed digit 0..9 once per dialed
// digit, or -1 when nothing new. ("0" arrives as 10 pulses -> returned as 0.)
int  dial_poll(void);

// True while the dial is being operated (off-normal contact engaged).
bool dial_in_progress(void);

// Bring-up self-test: forces internal pull-down then pull-up on each dial pin
// and reports over CDC whether the pad follows (input OK / floating) or is
// clamped by something external. Safe to call any time the dial is at rest.
void dial_selftest(void);
