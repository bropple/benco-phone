# CLAUDE.md — BENCO USB Rotary Phone (body-board firmware)

Context for Claude Code working in this repo. Read this before editing.

## What this is
Firmware for the **RP2040** (Waveshare RP2040-Plus, pin-compatible with a Pico) that
turns a Western Electric 500 rotary phone into a USB device. Target: **Pico SDK
(C) + TinyUSB**. Build output is `benco_phone.uf2`, flashed via BOOTSEL.

This drop implements three subsystems:
1. **Square-wave bell ringer** — 20 Hz diagonal alternation, drives a 170 V H-bridge
   through a digital isolator to ring the real electromechanical bell. CONFIRMED
   RINGING on hardware. (An earlier 100 kHz SPWM design was abandoned: it dissipated
   ~136 W hard-switching the 47 nF H-bridge output caps and collapsed the rail to
   ~62 V. Archived with a full write-up in `old/` — read the warning before running it.)
2. **USB HID + CDC** — rotary dial decodes to keypad keystrokes; hook switch sends
   an HID telephony report; CDC command line triggers/tests the ringer.
3. **Microphone capture** — ICS-43434 I2S mic via PIO + DMA, 16 kHz / 24-bit mono,
   with a level meter on the `MIC` command for bring-up.
4. **USB headset** — UAC2 mono in AND out, 16 kHz / 16-bit isochronous. The host
   sees a standard capture + playback device; no driver needed on
   Windows 10+/macOS/Linux.
5. **Earpiece** — MAX98357A driven from the same full-duplex I2S state machine as
   the mic. Test tone, master level, and a playback voicing (`spk.c`).

**Note: UAC2, not UAC1.** TinyUSB's audio driver only emits Audio Class 2.0
descriptors (`bcdADC 0x0200`); earlier notes in this file said UAC1. UAC2 is
driverless on current hosts and fine at full speed, so this is not a limitation.

**There is still no sidetone.** Audio flows host<->phone in both directions, but
the mic is not mixed into the earpiece locally, so you don't hear yourself. That
is the next DSP job, and it needs the acoustic-feedback question answered first
(see the full-duplex notes at the top of `spk.c`).

## ⚠️ Hardware safety — READ
The body board has a **170 V rail** feeding an H-bridge bell ringer. When editing
ringer code, preserve these invariants:
- Idle/boot state MUST leave the bell grounded and HV disabled. `ringer_init()`
  drives `HV_EN` low and parks both legs low (both bell terminals to HGND).
- Never assert a leg before HV has settled; never leave HV enabled after a stop.
- The two diagonals must NEVER be asserted together. Every half-cycle ends with a
  both-legs-low window of at least `RING_DEADTIME_US`, floored in
  `ringer_set_volume_pct()`. Don't remove that floor.
- Assertion duty is capped at `DRIVE_MAX_PCT` (90%) because the IR2104 bootstrap
  gets no refresh while a leg is held high. With `C_boot = 1 uF` even 90% droops
  Vbs ~3.4 V, landing near the ~8.2 V UVLO at `VOL 100`. See the droop table in
  `ringer.c`. Do not raise the cap without scoping Vbs.
- `LGND` (logic) and `HGND` (HV) are galvanically isolated. Never bridge them.
Firmware is a convenience layer; the hardware safe-state (gate pulldown on the HV
side) is the real guarantee. Don't rely on code alone.

## Files
- `pins.h`          — GPIO map (from schematic) + runtime polarity flags
- `ringer.c/.h`     — square-wave ringer: 20 Hz diagonal alternation + cadence FSM
- `dial.c/.h`       — rotary dial pulse-decode FSM
- `mic.c/.h`        — ICS-43434 capture: PIO+DMA ping-pong, 24-bit decode, level stats
                      (also owns the full-duplex I2S state machine)
- `spk.c/.h`        — MAX98357A earpiece: TX DMA, tone generator, level, voicing
- `usb_audio.c/.h`  — UAC2 in+out endpoints, DSP, and the iso-endpoint workarounds
- `trace.c/.h`      — breadcrumbs in uninitialized RAM + panic hook; `TRACE` command
- `i2s_duplex.pio`  — full-duplex I2S state machine (mic in + earpiece out; see its
                      bit-alignment note). ONE state machine on purpose: two would need
                      hand-maintained cycle alignment.
- `schematics/`     — Base + Upper/Lower Handset PDFs (mic U31, earpiece MAX98357A U32)
- `old/`            — abandoned implementations, kept for the reasoning. Not built.
- `usb_descriptors.c` — composite CDC + HID descriptors (keyboard + telephony hook)
- `tusb_config.h`   — TinyUSB config (CDC + HID + UAC2 audio IN)
- `main.c`          — init + main loop: USB task, dial→HID, hook events, CDC parser
- `CMakeLists.txt`  — Pico SDK build

## Build
```bash
export PICO_SDK_PATH=/path/to/pico-sdk      # must have submodules (incl. tinyusb) inited
cp "$PICO_SDK_PATH/external/pico_sdk_import.cmake" .
mkdir -p build && cd build
cmake .. && make -j
# flash: type BOOTSEL at the CDC prompt (or hold the button), then copy
#        build/benco_phone.uf2 to the RPI-RP2 drive
```

**Host toolchain note (this bench):** GCC 16's libstdc++ no longer pulls `<cstdint>`
in transitively, and SDK 2.1.1's bundled `pioasm` relies on that. `tools/pioasm/`
`output_format.h` and `pio_types.h` in the SDK checkout have a one-line
`#include <cstdint>` added. Unlike picotool, `Findpioasm.cmake` has no system-lookup
path, so it always builds from SDK source — a fresh SDK clone will need the same fix.

## Pin map (RP2040 GPIO — see pins.h for the authoritative copy)
- Dial: GPIO0 pulse, GPIO1 off-normal (active-low, on-board pullups)
- Hook: GPIO2 (buffered 3V3; off-hook = HIGH, i.e. HOOK_OFFHOOK_ACTIVE_HIGH=1)
- Ringer: GPIO4 PWM_A, GPIO5 PWM_B (plain SIO outputs, one per leg), GPIO6 HV_EN
- I2S: GPIO10 BCLK, GPIO11 LRCLK (must stay BCLK+1), GPIO12 DOUT (unused), GPIO13 DIN

## Bench-confirm TODOs (unresolved until first bring-up)
These are runtime-only; they compile fine as-is. Confirm on hardware, then edit:
1. **Status LED GPIO** — `PIN_STATUS_LED` (pins.h) is a guess (GPIO3). Set to LED1's
   real net or `STATUS_LED_PRESENT 0` if it's a hardwired power LED.
2. **Dial pulse edge** — verify a dialed "1" prints `DIAL 1`; if off by one, flip the
   `if (!p)` sense in dial.c.
   (Hook polarity is CONFIRMED: handset down = beam blocked = VO low = on-hook.)
   (Mic L/R slot is CONFIRMED: U31's SEL is strapped to LGND on the lower-handset
   board and the right slot reads all zeros, so `MIC_ON_LEFT_CHANNEL 1` is correct.
   Bit alignment is CONFIRMED too — see MIC_DATA_SHIFT in mic.c.)

## Open TODOs
1. **Quantify what the hardware fixes actually bought.** `phone4` measured 0 impulses/sec
   (down from 291). Re-run a capture with `DECLICK OFF` and read `MIC`'s `clicks=`: if it
   is still ~0, the lower BCLK + slow-slew pads fixed the cable errors AT SOURCE and the
   declicker is only insurance. That decides whether Rev A's termination resistors /
   extra caps / twisted pairs are a requirement or just margin — worth knowing before
   spending board area. Five-second test, do it before bodging anything.
2. **Revisit 16 kHz for Rev A.** `MIC_SAMPLE_RATE_HZ` = 16 kHz is below the ICS-43434's
   specified 23 kHz minimum. It works on this unit; that is not a guarantee across parts,
   batches or temperature. If the hardware signal-integrity fixes hold up, move to 24000u
   — in spec, and still half the original BCLK. One constant plus regenerated band-pass
   coefficients; the static assert in usb_audio.c blocks a mismatched build.
3. **Series resistor at the earpiece (Rev A).** The MAX98357A's *minimum* hardware
   gain is 3 dB (R43 = 100K; the others are 6/9/12/15 dB), and that is still far too
   loud against an ear — comfortable listening lands near `SPKVOL 10` with the host
   slider low as well. All that attenuation is currently digital, and every halving
   throws away a bit of a 16-bit source. Provision an inline series resistor at the
   speaker (0R stuffed by default) so the pad can be padded in hardware and the
   digital path can run nearer unity.
4. **Sidetone.** Mic into earpiece so the user hears themselves. Needs the acoustic
   feedback margin measured first — see the full-duplex notes at the top of `spk.c`.
5. **Revisit playback defaults if the receiver changes.** `SPKEQ WARM` (single-pole LP
   at 3 kHz) and `SPKVOL 25` are tuned for the small, bright stock earpiece. Swapping in
   a full-range driver would likely want `SPKEQ FLAT` as the default and a different
   level — and would also change the answer on the series resistor in item 3, since a
   different driver has a different sensitivity.

## Bring-up order (do NOT skip)
1. USB-only, **12 V disconnected**. Flash, confirm enumeration, exercise dial/hook via
   the CDC terminal and confirm HID keystrokes. No HV.
2. Scope PWM_A/PWM_B at the isolator inputs: `VOL 40` then `RING`. Confirm alternating
   9 ms diagonal pulses at 20 Hz, never overlapping, with both lines low between them.
   Still no 12 V.
3. Only then connect 12 V and let it ring, bell across the room, starting at `VOL 40`.

## CDC command line
`RING | STOP | VOL <0-100> | HV ON|OFF | STATUS | MIC | MICRAW | MICGAIN <1-64> |
 BAND ON|OFF | TRACE [CLEAR] | DPIN | BOOTSEL | HELP`
(9600/any baud; USB CDC).
- `MIC` prints peak/RMS level (%FS) since the last call — the bring-up check for audio.
- `MICRAW` dumps undecoded slot words + a per-bit 1-density histogram. This is how the
  I2S bit alignment was pinned down; reach for it first if levels look wrong.
- `MICGAIN <1-64>` sets the digital gain applied to the USB stream (default 4 = ~12 dB).
  Bench reference: loud speech peaks near 14 %FS raw, so 4x puts peaks around half scale.
- `BAND OFF|WIDE|PHONE` picks the capture voicing (default PHONE, 300-3400 Hz). At
  48 kHz the band-pass lifted in-band SNR by 7.8 dB; at 16 kHz the mic's own decimator
  already removes most of the hiss. `WIDE` is 80 Hz-7 kHz, `OFF` is DC blocking only.
- `DECLICK ON|OFF` toggles the median declicker (default ON). `MIC` reports `clicks=`
  per interval — turn declick OFF to measure the raw cable error rate, ON to repair it.
- `TONE <hz> [level%]` / `TONE OFF` — earpiece test tone, independent of USB.
- `SPKVOL <0-100>` — master earpiece level, applies to every source. Default 25.
- `SPKEQ FLAT|WARM|PHONE` — playback voicing. Default WARM (single-pole LP at 3 kHz):
  the receiver is small and tinny, and a gentle roll-off fixes that without gutting
  music the way a brick wall would.

## Signal integrity on the handset cable
The long handset cable induces impulsive single-bit errors on I2S DIN. Measured on a
bench capture: ~230-290 events/sec, 1-3 samples wide, 84% during speech, amplitudes
clustered on powers of two. Three mitigations, all in place:
1. `MIC_SAMPLE_RATE_HZ` = 16 kHz, so BCLK is 1.024 MHz instead of 3.072 MHz.
   **This is below the ICS-43434's specified 23 kHz minimum** — if `MIC` ever reports
   `peak=0` while `blocks` climbs, the mic has gone to sleep: set it to 24000u
   (in spec, BCLK 1.536 MHz) and regenerate the band-pass coefficients.
2. BCLK/LRCLK pads at 2 mA with slow slew, to stop fast edges ringing on an
   unterminated cable. There is enormous timing margin at 1 MHz to spend on this.
3. A 9-tap median declicker in `mic.c` repairs whatever still gets through. Its
   thresholds are swept against measured data — see the table above the constants;
   do not "simplify" them to a bare 4-sigma test, which over-triggers 3x.
- `BOOTSEL` (alias `DFU`) stops the ringer, drops HV, then reboots into the ROM UF2
  bootloader. No button, no unplugging. It never returns.

## Conventions
- C11, Pico SDK style. Keep modules self-contained (ringer/dial own their state).
- Main loop is cooperative/non-blocking — no busy-waits that stall `tud_task()`.
- When adding the audio subsystem, prefer PIO + DMA for I2S; keep it off core0's
  USB/cadence path where possible. `mic.c` claims `DMA_IRQ_0` exclusively, so an I2S
  output path must share that handler rather than claim it again.
- `cdc_print()` drains the TX FIFO itself. Don't replace it with a bare
  `tud_cdc_write()` — that silently truncates anything over 256 B.
- The mic has a standing DC offset (~-3900 counts, no DC blocking in hardware).
  `usb_audio.c` removes it with a leaky-integrator high-pass (~1.9 Hz); any other
  consumer of `mic_read()` needs its own.
- The mic clock and the USB frame clock are independent (the PIO divider lands near
  48001.9 Hz). The iso endpoint is ASYNCHRONOUS and sheds the drift by sending 49
  samples instead of 48 when the FIFO backlog grows. Don't "fix" this into a fixed
  48-samples-per-frame write — the FIFO would slowly overflow.
- Mic capture free-runs; it is deliberately NOT gated on the host opening the
  stream, because TinyUSB builds the first iso packet inside SET_INTERFACE
  (audio_device.c:1899) before `tud_audio_set_itf_cb` (:1951) ever fires.
- **Do not remove `ep_clear_stale()` / `usb_audio_task()` in usb_audio.c.** Without
  them the board hard-hangs (SDK `panic()` = infinite breakpoint) the first time a
  host opens the mic or the earpiece. This defect bit twice — once per direction —
  and the two need different hooks, because TinyUSB arms the IN endpoint from the TX
  callback but arms the OUT endpoint at audio_device.c:1930, BEFORE
  `tud_audio_set_itf_cb` at :1951. Hence the main-loop sweep. Full analysis above the
  function.
- **Do not enable `CFG_TUD_AUDIO_ENABLE_DECODING`.** It routes the OUT endpoint
  through `usbd_edpt_xfer_fifo()`, which calls `dcd_edpt_xfer_fifo()` — declared
  `TU_ATTR_WEAK` and *never implemented for RP2040*. It is not in our binary at all,
  so the call would jump to a null pointer.
- **Keep the advertised volume range narrow** (`AUDIO_VOL_MIN_DB`, -30 dB). Hosts map
  their slider linearly across whatever span we declare; at -90 dB the useful region
  collapsed into the bottom 3% of travel and the control was unusable.

## Debugging a hang
`trace.c` keeps breadcrumbs in `__uninitialized_ram` (survives reset, cleared by a
power cycle) and replaces the SDK's `panic()` via `PICO_PANIC_FUNCTION`, which
records the panic string and reboots instead of spinning forever. After a hang the
board comes back with the audio function hidden (`g_usb_safe_mode`) so it stays
reachable; type `TRACE` to see where it died. This is how the iso-endpoint panic
above was found — keep it, it costs ~1 KB.
Watchdog scratch registers do NOT work for this: the bootrom clobbers the low ones.
Safe mode keys on a recorded `panic()` ONLY. Do not re-add `watchdog_caused_reboot()`
to that decision: it is sticky (`watchdog_enable()` leaves its magic in `scratch[4]`,
which survives the bootrom's reboot after a UF2 flash), so it made every reflash come
up with audio hidden until the board was physically replugged. `TRACE CLEAR` forces a
reboot back into normal mode if safe mode ever engages when you don't want it.
