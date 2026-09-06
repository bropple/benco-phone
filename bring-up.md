# Bring-up checklist — BENCO USB Rotary Phone (body board)

Work top to bottom. **Do not connect 12 V until Stage 3 passes.**
Power the board through a USB isolator during all digital work.

---

## Stage 0 — Cold checks (no power at all)
- [ ] Visual: no solder bridges, especially across the U6 isolator barrier (LV↔HV gap).
- [ ] DMM continuity, looking for **dead shorts** (should NOT beep):
  - [ ] +5V → LGND
  - [ ] +12V_HV → HGND
  - [ ] +170V_HV → HGND
- [ ] FET check (Q1–Q4), each one:
  - [ ] Drain–Source diode drop present one way, open the other (not a dead short).
  - [ ] Gate isolated from drain and source (very high resistance).
- [ ] Confirm LGND and HGND are NOT continuous to each other (isolation intact).

## Stage 1 — Digital boot (USB only, **12 V DISCONNECTED**)
- [ ] Power via USB isolator. Flash `benco_phone.uf2`.
- [ ] Host enumerates a composite device: CDC serial port + HID.
- [ ] Open the CDC port (any baud). `HELP` → command list. `STATUS` → `ringing=0 ...`.
- [ ] Expected idle state: **HV_EN low, PWM_A/PWM_B flat LOW (no switching), no sound.**
- [ ] Status LED heartbeat (~0.7 s) if `PIN_STATUS_LED` is correct.

## Stage 2 — Dial + hook (still USB only, no 12 V)
- [ ] Wave an opaque object in the sensor slot:
  - blocked (on-hook) → `ONHOOK`; clear (off-hook) → `OFFHOOK`.
  - If inverted, flip `HOOK_OFFHOOK_ACTIVE_HIGH` in pins.h. (Expected: not needed.)
- [ ] Spin the dial. Each digit → `DIAL n`. "0" must give `DIAL 0` (ten pulses).
  - If off by one, flip the `if (!p)` sense in dial.c.
- [ ] Focus a text field; confirm dialed digits type via HID keystroke.

## Stage 3 — Ringer waveform (STILL no 12 V — scope only)
The 100 kHz SPWM design this stage used to describe was **abandoned** — it dissipated
~136 W hard-switching the H-bridge output caps and collapsed the rail to ~62 V. It is
archived under `old/`. What ships is a 20 Hz square wave that alternates the two
H-bridge diagonals, so expect single pulses, not carrier bursts.

- [ ] Scope PWM_A and PWM_B at the isolator inputs (or the TPs).
- [ ] `VOL 40`, then `RING`.
- [ ] Expect, at `VOL 40`: **one 9 ms pulse on PWM_A, then one 9 ms pulse on PWM_B**,
      each half-cycle 25 ms long, so a 50 ms full period = **20 Hz**. Between pulses
      both lines sit **LOW** for the remaining ~16 ms.
- [ ] **The safety check: PWM_A and PWM_B must NEVER be high together.** Every
      half-cycle ends with a both-low window, floored at `RING_DEADTIME_US` (75 µs)
      no matter what the volume is. If you ever see overlap, stop — that is a
      shoot-through path in the H-bridge, and it must be fixed before any HV.
- [ ] Cadence: bursting **2 s on / 4 s off** (`RING_ON_MS` / `RING_OFF_MS`).
- [ ] `HV_EN` goes high `HV_SETTLE_MS` (8 ms) before drive starts, and stays high for
      the session. Harmless here — nothing is connected.
- [ ] Pulse width tracks volume: duty is `pct` of `DRIVE_MAX_PCT` (90%) of the 25 ms
      half-cycle. `VOL 100` → 22.5 ms, `VOL 60` → 13.5 ms, `VOL 40` → 9 ms.
- [ ] Leave it running: confirm the **30 s safety auto-stop** (`RING_MAX_MS`) fires.
- [ ] `STOP` → both pins return to flat LOW and `HV_EN` drops.
- [ ] (Optional) scope PWM_A_HV / PWM_B_HV past the isolator to confirm it passes through.

## Stage 4 — HV ring (12 V connected) ⚠️ 170 V LIVE
- [ ] Bell connected at J20. **Bell across the room / away from you.**
- [ ] Bench supply on 12 V input, current-limited, watching draw.
- [ ] `VOL 40`, `RING`. Listen. Confirm cadence (2 s on / 4 s off).
- [ ] Creep volume up toward `VOL 75` for full Bell-System loudness. **Do not go much
      past 80.** The IR2104 bootstrap gets no refresh while a leg is held high, so Vbs
      droops across the pulse: `VOL 80` ends near 8.6 V, `VOL 100` near 7.9 V — below
      the ~8.2 V falling UVLO, where the high side can drop out mid-pulse. Scope Vbs
      before trusting the top of the range. Full table in `ringer.c`.
- [ ] Confirm lifting the handset (off-hook) cancels the ring.
- [ ] Confirm the 30 s safety auto-stop if left unanswered.

---

### Notes
- `RING` during Stage 3 is intentional and safe: no 12 V means no 170 V, so you get the
  logic-level waveform to verify without any high voltage present.
- Keep LGND and HGND probing separate — they're isolated; don't bridge grounds with probe
  ground clips across the barrier.
- If anything smells hot or a FET reads shorted after a ring, stop and re-check before
  re-applying HV.
