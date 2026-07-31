// trace.h — breadcrumbs that survive a hang.
//
// A print issued from inside a wedged USB callback never reaches the host: the
// CDC FIFO is only drained by tud_task(), which we never return to. So instead
// of printing, each interesting point stamps a code into memory that survives a
// reset. The watchdog then reboots us and `TRACE` reports where we died.
//
// Storage: an `.uninitialized_data` (NOLOAD) block, which crt0 does NOT zero on
// boot, so it survives a reset while still being cleared by a power cycle.
// NOTE: watchdog scratch registers were tried first and do NOT work here — the
// RP2040 bootrom uses the low scratch registers during boot and clobbers them.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "pico.h"

#define TRACE_MAGIC 0xB1D0FEEDu

typedef struct {
    uint32_t magic;      // TRACE_MAGIC once initialised
    uint32_t code;       // last breadcrumb reached
    uint32_t hangs;      // times we've recovered from a hang since power-on
    uint32_t panic_fmt;  // panic() format-string pointer, or 0 if we didn't panic
} trace_blk_t;

extern trace_blk_t __uninitialized_ram(g_trace);

// Parameter is deliberately NOT named `code`: the macro body writes g_trace.code,
// and a same-named parameter would expand into g_trace.<the enum name>.
#define TRACE(bc_) (g_trace.code = (uint32_t)(bc_))

enum {
    TR_NONE            = 0x00,
    TR_MAIN_LOOP       = 0x01,   // top of the main loop: we got back out cleanly
    TR_PRE_TUD_INIT    = 0x02,

    // tud_audio_set_itf_cb  (host selecting alt setting)
    TR_SETITF_ENTER    = 0x10,
    TR_SETITF_EXIT     = 0x11,
    TR_CLOSEEP_ENTER   = 0x12,
    TR_CLOSEEP_EXIT    = 0x13,

    // tud_audio_tx_done_pre_load_cb  (building an iso packet)
    TR_TX_ENTER        = 0x20,
    TR_TX_AVAIL        = 0x21,
    TR_TX_DRIFT        = 0x22,
    TR_TX_READ         = 0x23,
    TR_TX_COND         = 0x24,
    TR_TX_WROTE        = 0x25,
    TR_TX_EXIT         = 0x26,
    TR_TXPOST_ENTER    = 0x30,
    TR_TXPOST_EXIT     = 0x31,

    // class requests
    TR_GETENT_ENTER    = 0x40,
    TR_GETENT_TERM     = 0x41,
    TR_GETENT_FU       = 0x42,
    TR_GETENT_CLK      = 0x43,
    TR_GETENT_EXIT     = 0x44,
    TR_SETENT_ENTER    = 0x50,
    TR_SETENT_EXIT     = 0x51,
    TR_REQ_EP          = 0x60,
    TR_REQ_ITF         = 0x61,
};

// Last breadcrumb from before a reboot, or -1 if this was a cold boot.
extern int  g_last_trace;
const char *trace_name(int code);
void        trace_boot_check(void);   // call FIRST in main()
void        trace_mark_clean(void);   // deliberate reboot (BOOTSEL): not a hang

// Panic message from the previous life, or NULL. The pointer is into XIP flash
// and stays valid across a reset as long as the binary is unchanged.
const char *trace_panic_msg(void);

// Advertise CDC+HID only, hiding the audio function. Set before tud_init().
extern bool g_usb_safe_mode;

// Whether the SDK thought a watchdog reset happened. Reporting only -- see the
// comment in trace_boot_check() for why this must not gate anything.
extern bool g_last_wd_reboot;
