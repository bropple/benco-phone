# BENCO USB Rotary Phone — body-board firmware (Rev dash)

RP2040-Plus / Pico firmware for the WE500 conversion body board.
This drop implements the **SPWM bell ringer** and the **USB HID** dial/hook path,
with a CDC command line to drive and test the ringer. UAC1 audio is next session.

## Build
```bash
# needs: arm-none-eabi-gcc, cmake, the Pico SDK (export PICO_SDK_PATH=...)
cp $PICO_SDK_PATH/external/pico_sdk_import.cmake .
mkdir build && cd build
cmake .. && make -j
# flash benco_phone.uf2 via BOOTSEL drag-drop
```

## What it does
- **Ringer (ringer.c):** PWM slice 2 (GPIO4/5) at **100 kHz** carrier, a **256-step**
  sine table stepped at ~5.12 kHz to synthesize a **20 Hz** ring. Legs driven
  anti-phase so the bell sees `m·sin(ωt)·Vbus`. `VOL 0..100` maps to modulation
  index `0..0.90`. HV sequencing: `RING` raises HV_EN, waits 8 ms, then bursts
  **2 s on / 4 s off** (Bell cadence) with a 30 s safety auto-stop. Idle state
  parks both legs at 0% → bell grounded, no switching.
- **Dial (dial.c):** off-normal contact brackets each digit; counts debounced pulse
  opens; ten pulses → `0`. Completed digit → HID keypad keystroke + `DIAL n` on CDC.
- **Hook:** debounced; lifting the handset sends an HID telephony off-hook report,
  prints `OFFHOOK`, and cancels any ring in progress (answers the call).
- **CDC:** `RING | STOP | VOL <0-100> | HV ON|OFF | STATUS | HELP`.

## Confirm on the bench (don't affect compile, only runtime)
1. **Hook polarity** — `HOOK_OFFHOOK_ACTIVE_HIGH` in `pins.h`. Watch `STATUS` while
   lifting/replacing the handset; flip if inverted.
2. **Status LED GPIO** — `PIN_STATUS_LED` is a guess (GPIO3). Set it to LED1's real
   net, or set `STATUS_LED_PRESENT 0` if LED1 is a hard-wired power indicator.
3. **Dial pulse edge / count** — verify a dialed "1" yields `DIAL 1` and "0" yields
   `DIAL 0`. If counts are off-by-one, the pulse contact may count make instead of
   break; flip the `if (!p)` sense in `dial.c`.
4. **IR2104 SD wiring** — firmware is safe either way (idle grounds the bell, HV off),
   but confirm whether SD ties to VCC_HV (always-enabled) or to the HV_EN island.

## First power-on order (do this, in this order)
1. **No HV.** Flash, open the CDC port, confirm enumeration + `DIAL`/`OFFHOOK` events
   by hand-operating the dial and hook. No 170 V yet.
2. **Scope the SPWM** at the isolator inputs (or PWM_A/PWM_B pads): `VOL 40`, `RING`,
   confirm two anti-phase 100 kHz trains whose duty sweeps sinusoidally at 20 Hz.
3. **HV, bell across the room.** Only then bring the 170 V rail up via `RING`. Start
   `VOL 40` and creep up. A real WE500 at full tilt is *loud*.
