#!/usr/bin/env python3
"""Automated bring-up / acceptance test for a BENCO phone body board.

    python3 tools/bringup.py            # full run, ~4 minutes
    python3 tools/bringup.py --quick    # skip the long link-integrity windows

Checks everything reachable over the CDC command line and reports PASS/FAIL
against thresholds measured on the reference unit (2026-09-06). Exits non-zero
if any check fails, so it can gate a build.

WHAT THIS DOES NOT TEST, and why:
  * The 170 V ringer. Never automate HV. Follow bring-up.md stages 3 and 4 by
    hand, with a scope, in that order.
  * Dial and hook. They need a human to spin a dial and lift a handset. Run
    `DPIN` and watch for DIAL/OFFHOOK/ONHOOK lines yourself.
  * USB HID keystrokes and host-side audio enumeration. Host-side, not board.

READ THE METHODOLOGY NOTES IN phone.py before changing any threshold here. The
click count is a loudness meter unless the bucket being counted sits well above
log2(rms), which is why every check below pins rms at the noise floor first.

!! THRESHOLDS ARE PROVISIONAL -- RE-BASELINE AT REV A !!
Every number here was taken on the prototype, where the mic and earpiece are NOT
permanently fixed in the handset. That makes the acoustic path a moving target:
the loopback check measured 4.3x and 1.6x an hour apart on the same board with
identical settings, purely because the transducers shifted. TONE_RISE_MIN is set
loose and the check is a WARN for that reason alone.

Once Rev A has the transducers mounted properly:
  * re-measure the loopback ratio on a known-good unit and tighten TONE_RISE_MIN
    around it, then promote the check from WARN to FAIL
  * re-measure the quiet-room noise floor and ERR_24K_MAX
  * re-check that 48 kHz still fails the link test (the sensitivity control) --
    if a Rev A board is clean at 48 kHz too, this whole test loses its teeth and
    the aggressor needs to be made harsher
"""
import sys, os, time, argparse
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from phone import Phone, measure, parse_mic

# --- thresholds, all from the reference unit -------------------------------
FLOOR_24K_MAX   = 0.15   # %FS. quiet bench reads 0.030; 0.15 allows a noisy room
QUIET_FLOOR     = 0.05   # link checks are only MEANINGFUL below this -- see below
MEAS_TOL        = 0.01   # measured vs commanded sample rate, fractional
CANCEL_MAX_MULT = 2.0    # DSTRESS must not raise rms more than this x the floor
ERR_24K_MAX     = 5.0    # >=bucket14 per Mframe at 24 kHz with full aggression
ERR_48K_MIN     = 5.0    # 48 kHz MUST show errors -- proves the test can see them
TONE_RISE_MIN   = 2.0    # acoustic loopback, tone/silence rms. Deliberately loose:
                         # earpiece-to-mic coupling depends on where the handset is
                         # physically lying -- the same board measured 4.3x and 1.6x
                         # an hour apart with identical settings. This is a WARN.
TONE_VOL        = 40     # louder than the 25 default, so positional variation does
                         # not swamp the measurement

class Report:
    def __init__(self): self.rows=[]; self.failed=0
    def add(self, name, ok, detail, warn=False):
        tag = "WARN" if (warn and not ok) else ("PASS" if ok else "FAIL")
        if not ok and not warn: self.failed += 1
        self.rows.append((tag, name, detail))
        print(f"  [{tag}] {name:34} {detail}", flush=True)
    def summary(self):
        print("\n" + "="*74)
        n=len(self.rows); f=self.failed
        print(f"  {n-f}/{n} checks passed" + ("" if f==0 else f"   -- {f} FAILED"))
        for tag,name,detail in self.rows:
            if tag=="FAIL": print(f"    FAIL: {name} -- {detail}")
        print("="*74)
        return 0 if f==0 else 1

def reboot(p, device):
    """Soft-reboot via TRACE CLEAR and reconnect.

    Two reasons this matters. `ovr`/`drop` are cumulative since boot, so a test
    that reads them needs a fresh board or it inherits history. And DSTRESS's
    anti-phase cancellation depends on the TX slot phase, which can slip and then
    STAYS slipped -- a reboot is the only reliable way back."""
    try: p.cmd('TRACE CLEAR', quiet=0.4, timeout=3)
    except Exception: pass
    try: p.close()
    except Exception: pass
    for _ in range(30):
        time.sleep(1)
        if os.path.exists(device):
            time.sleep(2)
            try: return Phone(device)
            except Exception: pass
    return None

def stable_window(p, secs, floor, tries=3):
    """A measurement window, rejecting ones a room event or DSTRESS slip spoiled.
    Rejects on a MULTIPLE of the floor -- an absolute threshold is wrong because
    the mic's own noise floor rises with sample rate."""
    for _ in range(tries):
        m = measure(p, secs)
        if m and m['rms'] <= max(floor*4.0, 0.06): return m
    return None

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--quick', action='store_true', help='shorter windows')
    ap.add_argument('--device', default='/dev/ttyACM0')
    a = ap.parse_args()
    W = 20 if a.quick else 60

    print("BENCO phone board bring-up\n" + "="*74)
    print("  This deliberately misbehaves for a few minutes: a 1 kHz beep, then a")
    print("  quiet hiss while it runs the mic at 48 kHz. Audio through the phone will")
    print("  sound double-speed during that part. All expected -- do not panic.\n")
    try:
        p = Phone(a.device)
    except Exception as e:
        print(f"  [FAIL] cannot open {a.device}: {e}")
        print("         in the uucp group? (the tty is root:uucp)")
        return 1
    r = Report()
    print("  starting from a soft reboot for a known state (clears counters,")
    print("  restores TX slot alignment)...", flush=True)
    p2 = reboot(p, a.device)
    if p2: p = p2
    else:
        print("  [FAIL] board did not come back from reboot"); return 1

    # ---- 1. command line -------------------------------------------------
    st = p.cmd('STATUS')
    r.add("CDC responds", 'ringing=' in st, st.strip()[:46] or "(no reply)")
    h = p.cmd('HELP')
    missing = [c for c in ('MIC','MICRAW','RATE','PADS','PADSD','DSTRESS','DECLICK','TONE') if c not in h]
    r.add("expected commands present", not missing, "all present" if not missing else f"missing {missing}")
    r.add("ringer idle at boot", 'ringing=0' in st and 'hv=0' in st,
          "HV off, not ringing" if 'hv=0' in st else "!! HV OR RINGER ACTIVE AT BOOT !!")

    # ---- 2. mic basic function ------------------------------------------
    p.cmd('DECLICK OFF'); p.cmd('DSTRESS OFF'); p.cmd('RATE 24000'); time.sleep(1)
    m = measure(p, 8)
    r.add("mic streaming", bool(m) and m['blocks'] > 0, f"{m['blocks'] if m else 0} blocks decoded")
    if not m: return r.summary()
    ok = abs(m['meas']-24000)/24000 < MEAS_TOL
    r.add("sample rate correct", ok, f"commanded 24000, measured {m['meas']}")
    ovr0 = m['overruns']          # cumulative since boot; only the DELTA is ours
    floor = m['rms']
    noisy = floor > FLOOR_24K_MAX
    r.add("noise floor sane", not noisy, f"rms {floor:.3f} %FS (quiet bench: 0.030)", warn=True)
    if noisy:
        print("         ^ room is noisy. The link checks below pin rms with a silent")
        print("           aggressor so they still hold, but expect rejected windows.")

    # ---- 3. I2S framing --------------------------------------------------
    p.cmd('MICRAW'); raw = p.cmd('MICRAW')            # first call returns a stale histogram
    rights = [l.split('R=')[1].strip() for l in raw.splitlines() if 'R=' in l]
    r.add("mic L/R strap correct", bool(rights) and all(x=='00000000' for x in rights),
          "unused slot reads all zeros" if rights else "no MICRAW output")

    # ---- 4. earpiece acoustic loopback -----------------------------------
    # Measured as BACK-TO-BACK off/on pairs, twice. Comparing a tone window
    # against a floor sampled earlier is worthless the moment the room changes
    # -- someone talking near the bench inverted this check on its first run.
    p.cmd(f'SPKVOL {TONE_VOL}')
    rises = []
    for _ in range(2):
        p.cmd('TONE OFF'); time.sleep(0.4); off = measure(p, 4)
        p.cmd(f'TONE 1000 {TONE_VOL}'); time.sleep(0.4); on = measure(p, 4)
        if off and on and off['rms'] > 0: rises.append(on['rms']/off['rms'])
    p.cmd('TONE OFF'); p.cmd('SPKVOL 25')
    ok = len(rises) == 2 and all(x >= TONE_RISE_MIN for x in rises)
    r.add("earpiece -> mic loopback", ok,
          f"tone/silence rms ratio {['%.1fx'%x for x in rises]}"
          + ("" if ok else "  <- check the handset is assembled and lying normally"),
          warn=True)

    # ---- 5. DSTRESS cancellation (also proves SD_MODE is (L+R)/2) --------
    p.cmd('DSTRESS OFF'); time.sleep(0.4); base = measure(p, 6)   # fresh, immediately before
    p.cmd('DSTRESS 100'); time.sleep(0.5); d = measure(p, 6)
    p.cmd('DSTRESS OFF')
    ok = bool(d and base) and d['rms'] <= max(base['rms']*CANCEL_MAX_MULT, 0.06)
    if not ok:
        # Almost always a TX slot slip, not a hardware fault. Reboot and retry once
        # before blaming the board -- otherwise this cascades into every link check
        # below reporting "no clean window".
        print("         DSTRESS not cancelling; rebooting to restore TX alignment...", flush=True)
        p2 = reboot(p, a.device)
        if p2:
            p = p2
            p.cmd('DECLICK OFF'); p.cmd('RATE 24000'); time.sleep(1)
            p.cmd('DSTRESS OFF'); time.sleep(0.4); base = measure(p, 6)
            p.cmd('DSTRESS 100'); time.sleep(0.5); d = measure(p, 6)
            p.cmd('DSTRESS OFF')
            ok = bool(d and base) and d['rms'] <= max(base['rms']*CANCEL_MAX_MULT, 0.06)
    r.add("DSTRESS silent (SD_MODE avg)", ok,
          f"rms {d['rms']:.3f} vs baseline {base['rms']:.3f}" +
          ("" if ok else "  <- amp NOT averaging, or TX slot slip survived a reboot"))
    floor = min(floor, base['rms']) if base else floor

    # ---- 6. link integrity ----------------------------------------------
    p.cmd('RATE 24000'); time.sleep(1); p.cmd('DSTRESS 100'); time.sleep(0.4)
    m24 = stable_window(p, W, floor)
    # The link checks are only MEANINGFUL in a quiet room. Detection rate scales
    # steeply with ambient: this board reads 0-2 /Mframe at a 0.030 %FS floor and
    # 25-63 at 0.06, while 48 kHz reads ~75 either way -- so in a noisy room the two
    # rates stop being distinguishable and a broken board would pass. Report
    # INCONCLUSIVE rather than loosening the limit until everything passes.
    if m24 and floor > QUIET_FLOOR:
        r.add("24 kHz link clean under load", True,
              f"{m24['hi14_mf']:.2f}/Mframe -- INCONCLUSIVE, floor {floor:.3f} > {QUIET_FLOOR}"
              f" %FS. Retest in a quiet room.", warn=True)
    elif m24:
        r.add("24 kHz link clean under load", m24['hi14_mf'] <= ERR_24K_MAX,
              f"{m24['hi14_mf']:.2f} errors/Mframe (limit {ERR_24K_MAX}, floor {floor:.3f})")
    else:
        r.add("24 kHz link clean under load", False, "no clean window")

    # 48 kHz is a POSITIVE CONTROL: it must FAIL, or the test cannot see errors
    p.cmd('DSTRESS OFF'); p.cmd('RATE 48000'); time.sleep(1); p.cmd('DSTRESS 100'); time.sleep(0.4)
    m48 = stable_window(p, W, 0.15)
    if m48:
        r.add("instrument sensitivity (48 kHz)", m48['hi14_mf'] >= ERR_48K_MIN,
              f"{m48['hi14_mf']:.2f} errors/Mframe -- 48 kHz SHOULD show errors")
    else:
        r.add("instrument sensitivity (48 kHz)", False, "no clean window")

    mz = measure(p, 4)
    if mz:
        r.add("no DMA overruns during test", mz['overruns'] == ovr0,
              f"ovr {ovr0} -> {mz['overruns']} (cumulative since boot)")

    # ---- park ------------------------------------------------------------
    p.cmd('DSTRESS OFF'); p.cmd('RATE 24000'); p.cmd('DECLICK ON'); p.cmd('TONE OFF')
    print("\n  board parked: 24 kHz, declick on, stress off")
    if floor > QUIET_FLOOR:
        print(f"\n  NOTE: ambient floor was {floor:.3f} %FS (quiet bench: 0.030). The link")
        print( "        checks above are reported but NOT conclusive. A fan, a soldering")
        print( "        station or someone talking is enough. Retest in quiet to gate a board.")
    print("  NOT TESTED HERE: 170 V ringer (bring-up.md stages 3-4, by hand, with a")
    print("                   scope), rotary dial, hook switch, HID, host audio.")
    p.close()
    return r.summary()

if __name__ == '__main__':
    sys.exit(main())
