# CLAUDE.md — BENCO USB Rotary Phone (body-board firmware)

Context for Claude Code working in this repo. Read this before editing.

## What this is
Firmware for the **RP2040** (Waveshare RP2040-Plus, pin-compatible with a Pico) that
turns a Western Electric 500 rotary phone into a USB device. Target: **Pico SDK
(C) + TinyUSB**. Build output is `benco_phone.uf2`, flashed via BOOTSEL.

This drop implements two subsystems:
1. **SPWM bell ringer** — 100 kHz carrier, 20 Hz ring, drives a 170 V H-bridge
   through a digital isolator to ring the real electromechanical bell.
2. **USB HID + CDC** — rotary dial decodes to keypad keystrokes; hook switch sends
   an HID telephony report; CDC command line triggers/tests the ringer.

UAC1 USB audio (I2S in/out + sidetone DSP) is **not yet implemented** — it's the
next planned subsystem. Do not assume audio exists.

## ⚠️ Hardware safety — READ
The body board has a **170 V rail** feeding an H-bridge bell ringer. When editing
ringer code, preserve these invariants:
- Idle/boot state MUST leave the bell grounded and HV disabled. `ringer_init()`
  drives `HV_EN` low and parks both PWM legs at 0% (both bell terminals to HGND).
- Never assert PWM before HV has settled; never leave HV enabled after a stop.
- The modulation index is clamped `<= 0.90` so duty never rails (the IR2104
  bootstrap needs the low-side on periodically). Do not remove that clamp.
- `LGND` (logic) and `HGND` (HV) are galvanically isolated. Never bridge them.
Firmware is a convenience layer; the hardware safe-state (gate pulldown on the HV
side) is the real guarantee. Don't rely on code alone.

## Files
- `pins.h`          — GPIO map (from schematic) + runtime polarity flags
- `ringer.c/.h`     — SPWM ringer: PWM slice 2, 256-step sine table, cadence FSM
- `dial.c/.h`       — rotary dial pulse-decode FSM
- `usb_descriptors.c` — composite CDC + HID descriptors (keyboard + telephony hook)
- `tusb_config.h`   — TinyUSB config (CDC + HID enabled, audio off)
- `main.c`          — init + main loop: USB task, dial→HID, hook events, CDC parser
- `CMakeLists.txt`  — Pico SDK build

## Build
```bash
export PICO_SDK_PATH=/path/to/pico-sdk      # must have submodules (incl. tinyusb) inited
cp "$PICO_SDK_PATH/external/pico_sdk_import.cmake" .
mkdir -p build && cd build
cmake .. && make -j
# flash: hold BOOTSEL, plug in, copy build/benco_phone.uf2 to the RPI-RP2 drive
```

## Pin map (RP2040 GPIO — see pins.h for the authoritative copy)
- Dial: GPIO0 pulse, GPIO1 off-normal (active-low, on-board pullups)
- Hook: GPIO2 (buffered 3V3; off-hook = HIGH, i.e. HOOK_OFFHOOK_ACTIVE_HIGH=1)
- Ringer: GPIO4 PWM_A, GPIO5 PWM_B (PWM slice 2 A/B), GPIO6 HV_EN
- I2S (future audio): GPIO10 BCLK, GPIO11 LRCLK, GPIO12 DOUT, GPIO13 DIN

## Bench-confirm TODOs (unresolved until first bring-up)
These are runtime-only; they compile fine as-is. Confirm on hardware, then edit:
1. **Status LED GPIO** — `PIN_STATUS_LED` (pins.h) is a guess (GPIO3). Set to LED1's
   real net or `STATUS_LED_PRESENT 0` if it's a hardwired power LED.
2. **Dial pulse edge** — verify a dialed "1" prints `DIAL 1`; if off by one, flip the
   `if (!p)` sense in dial.c.
   (Hook polarity is CONFIRMED: handset down = beam blocked = VO low = on-hook.)

## Bring-up order (do NOT skip)
1. USB-only, **12 V disconnected**. Flash, confirm enumeration, exercise dial/hook via
   the CDC terminal and confirm HID keystrokes. No HV.
2. Scope PWM_A/PWM_B at the isolator inputs: `VOL 40` then `RING`. Confirm anti-phase
   100 kHz trains sweeping sinusoidally at 20 Hz. Still no 12 V.
3. Only then connect 12 V and let it ring, bell across the room, starting at `VOL 40`.

## CDC command line
`RING | STOP | VOL <0-100> | HV ON|OFF | STATUS | HELP` (9600/any baud; USB CDC).

## Conventions
- C11, Pico SDK style. Keep modules self-contained (ringer/dial own their state).
- Main loop is cooperative/non-blocking — no busy-waits that stall `tud_task()`.
- When adding the audio subsystem, prefer PIO + DMA for I2S; keep it off core0's
  USB/cadence path where possible.
