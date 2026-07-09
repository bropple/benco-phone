// dial.h — rotary (pulse) dial decoder.
#pragma once
#include <stdbool.h>

void dial_init(void);

// Poll often from the main loop. Returns a completed digit 0..9 once per dialed
// digit, or -1 when nothing new. ("0" arrives as 10 pulses -> returned as 0.)
int  dial_poll(void);

// True while the dial is being operated (off-normal contact engaged).
bool dial_in_progress(void);
