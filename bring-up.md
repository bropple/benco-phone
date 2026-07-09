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

## Stage 3 — SPWM waveform (STILL no 12 V — scope only)
- [ ] Scope PWM_A and PWM_B at the isolator inputs (or the TPs).
- [ ] `VOL 40`, then `RING`.
- [ ] Expect: two **anti-phase 100 kHz** trains, duty sweeping **sinusoidally at 20 Hz**,
      bursting **2 s on / 4 s off**. `HV_EN` goes high (harmless, nothing connected).
- [ ] `STOP` → both pins return to flat LOW.
- [ ] (Optional) scope PWM_A_HV / PWM_B_HV past the isolator to confirm it passes through.

## Stage 4 — HV ring (12 V connected) ⚠️ 170 V LIVE
- [ ] Bell connected at J20. **Bell across the room / away from you.**
- [ ] Bench supply on 12 V input, current-limited, watching draw.
- [ ] `VOL 40`, `RING`. Listen. Confirm cadence (2 s on / 4 s off).
- [ ] Creep volume up toward `VOL 75` for full Bell-System loudness.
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
