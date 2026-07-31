// trace.c — breadcrumb decoding. See trace.h.
#include "trace.h"
#include "hardware/watchdog.h"
#include <stdarg.h>

trace_blk_t __uninitialized_ram(g_trace);

int  g_last_trace    = -1;
bool g_usb_safe_mode = false;
bool g_last_wd_reboot = false;

static uint32_t s_prev_panic_fmt = 0;

// Installed via -DPICO_PANIC_FUNCTION=benco_panic. The stock panic() spins in a
// breakpoint forever, which is exactly the dead-USB/frozen-LED symptom and tells
// us nothing. Instead: stash the format-string pointer (it lives in XIP flash and
// survives the reset) and reboot immediately so the board can report it.
void __attribute__((noreturn)) benco_panic(const char *fmt, ...) {
    g_trace.panic_fmt = (uint32_t)fmt;
    g_trace.magic     = TRACE_MAGIC;      // make sure the block reads back as valid
    watchdog_reboot(0, 0, 0);             // immediate reset into the application
    while (1) tight_loop_contents();
}

// Only trust a pointer that lands in XIP flash, and never run off the end.
const char *trace_panic_msg(void) {
    if (s_prev_panic_fmt < 0x10000000u || s_prev_panic_fmt >= 0x10200000u) return 0;
    return (const char *)s_prev_panic_fmt;
}

// Must run before anything else in main(): decides whether the previous life
// ended in a hang, and if so comes back up with the audio function hidden.
void trace_boot_check(void) {
    bool prev_valid = (g_trace.magic == TRACE_MAGIC);

    // Recorded for reporting ONLY -- never to gate safe mode. It is sticky:
    // watchdog_enable() leaves WATCHDOG_NON_REBOOT_MAGIC in scratch[4], and that
    // register survives the bootrom's own watchdog reboot after a UF2 flash. Using
    // it made every reflash look like a hang, so the board came back with audio
    // hidden until it was physically unplugged.
    g_last_wd_reboot = watchdog_caused_reboot();

    g_last_trace     = prev_valid ? (int)g_trace.code : -1;
    s_prev_panic_fmt = prev_valid ? g_trace.panic_fmt : 0;

    bool died_in_callback = prev_valid && g_last_trace >= TR_SETITF_ENTER;
    bool panicked         = (s_prev_panic_fmt != 0);

    // Safe mode keys on a recorded panic() alone, because that is the one signal
    // we set ourselves and cannot be faked by a reboot. A stale callback
    // breadcrumb is NOT enough: entering the bootloader mid-stream leaves one
    // behind, and hiding audio on the next boot would be wrong.
    if (panicked) g_usb_safe_mode = true;

    if (panicked || died_in_callback) {
        g_trace.hangs = prev_valid ? g_trace.hangs + 1 : 1;
    } else if (!prev_valid) {
        g_trace.hangs = 0;
    }

    g_trace.magic     = TRACE_MAGIC;
    g_trace.code      = TR_NONE;
    g_trace.panic_fmt = 0;
}

// Called before a deliberate reboot so the next boot doesn't read it as a hang.
void trace_mark_clean(void) {
    g_trace.magic     = 0;
    g_trace.code      = TR_NONE;
    g_trace.panic_fmt = 0;
}

const char *trace_name(int code) {
    switch (code) {
        case TR_NONE:         return "none";
        case TR_MAIN_LOOP:    return "main loop (not in a USB callback)";
        case TR_PRE_TUD_INIT: return "before tud_init";

        case TR_SETITF_ENTER: return "set_itf_cb ENTER";
        case TR_SETITF_EXIT:  return "set_itf_cb exit";
        case TR_CLOSEEP_ENTER:return "set_itf_close_EP_cb ENTER";
        case TR_CLOSEEP_EXIT: return "set_itf_close_EP_cb exit";

        case TR_TX_ENTER:     return "tx_pre_load ENTER";
        case TR_TX_AVAIL:     return "tx_pre_load after mic_available";
        case TR_TX_DRIFT:     return "tx_pre_load after drift discard";
        case TR_TX_READ:      return "tx_pre_load after mic_read";
        case TR_TX_COND:      return "tx_pre_load after conditioning";
        case TR_TX_WROTE:     return "tx_pre_load after tud_audio_write";
        case TR_TX_EXIT:      return "tx_pre_load exit";
        case TR_TXPOST_ENTER: return "tx_post_load ENTER";
        case TR_TXPOST_EXIT:  return "tx_post_load exit";

        case TR_GETENT_ENTER: return "get_req_entity ENTER";
        case TR_GETENT_TERM:  return "get_req_entity input terminal";
        case TR_GETENT_FU:    return "get_req_entity feature unit";
        case TR_GETENT_CLK:   return "get_req_entity clock source";
        case TR_GETENT_EXIT:  return "get_req_entity exit";
        case TR_SETENT_ENTER: return "set_req_entity ENTER";
        case TR_SETENT_EXIT:  return "set_req_entity exit";
        case TR_REQ_EP:       return "req_ep callback";
        case TR_REQ_ITF:      return "req_itf callback";
        default:              return "unknown";
    }
}
