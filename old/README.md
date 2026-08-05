# old/ — abandoned implementations

Nothing here is built. These files are kept because the reasoning behind
abandoning them is worth more than the code, and because "why didn't they just
do X?" is a question that comes back around.

---

## `ringer.c.spwm` / `ringer.h.spwm` — 100 kHz SPWM bell ringer

### ⚠️ Use at your own risk. This design damages the hardware it runs on.

This was the original bell ringer: a 100 kHz PWM carrier whose duty was swept
through a 256-entry sine table to synthesise a 20 Hz waveform, with the two
H-bridge legs driven anti-phase so the bell saw `m·sin(ωt)·Vbus`. On paper it is
the nicer design — a real sine into the ringer coil instead of a square wave.

On this board it does not work, and it is not a subtle failure.

**Each H-bridge output node carries a 47 nF film capacitor directly to ground,**
ahead of the series filter inductors. A 100 kHz carrier hard-switches those caps
every single cycle. The dissipation is `C·V²·f`:

```
47 nF × (170 V)² × 100 kHz  ≈  136 W
```

That power has nowhere to go but the FETs and the caps. Measured consequence: the
170 V rail collapsed to about **62 V** under load, and it was audibly and
thermally obvious that the bridge was being cooked. The bell did not ring
properly, because the rail could not hold up.

The square-wave replacement in `../ringer.c` alternates the diagonals at 20 Hz
directly. That cuts the switching transitions from roughly 200,000 per second to
about 80 per second, which drops the same loss to well under a tenth of a watt.
It is a less elegant waveform and a completely fine one — a telephone bell is a
mechanical resonator with a biased armature, and it only needs alternating
polarity at roughly 20 Hz, not a reconstructed sine.

### If you want to run it anyway

Understand what you are choosing before you do. The failure mode is thermal
stress on the H-bridge FETs and the output capacitors, at 170 V, on a board whose
HV section is galvanically isolated from logic ground. Do not leave it running
and walk away, and do not do it without watching the rail on a scope.

The files drop in as replacements for `../ringer.c` and `../ringer.h` — the public
API is unchanged — but the build no longer links what they need:

1. Copy them over `ringer.c` / `ringer.h` (dropping the `.spwm` suffix).
2. Add `hardware_pwm` back to `target_link_libraries` in `CMakeLists.txt`. The
   square-wave ringer drives the legs as plain SIO outputs and does not use the
   PWM peripheral at all, so that library was removed.

The safety invariants in `CLAUDE.md` still apply, and the SPWM version enforces
them differently: it caps the modulation index at 0.90 rather than capping an
assertion duty, for the same IR2104 bootstrap reason.

### Recovering it from git instead

These files are byte-identical to the version committed before the rewrite:

```bash
git show f9294f0:ringer.c
git show f9294f0:ringer.h
```
