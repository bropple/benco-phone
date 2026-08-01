# BENCO USB Rotary Phone — body-board firmware

RP2040 firmware that turns a Western Electric 500 rotary phone into a USB device.
Built on the Pico SDK + TinyUSB for a Waveshare RP2040-Plus (pin-compatible with a Pico).

Plugged into a computer, the phone enumerates as three things at once:

| Interface | What it does |
|---|---|
| **USB headset** (UAC2) | Handset microphone in, earpiece out — mono, 16 kHz. Driverless on Windows 10+, macOS and Linux. |
| **USB keyboard** (HID) | The rotary dial types digits. A telephony collection reports the hook switch. |
| **Serial port** (CDC) | Command line for driving the ringer and for bring-up/diagnostics. |

And it rings the real bell — a 170 V H-bridge drives the original electromechanical
ringer, cadenced like the phone network.

## ⚠️ There is 170 V on this board

The ringer runs from a 12 V → 170 V boost converter feeding an H-bridge. Logic ground
(`LGND`) and high-voltage ground (`HGND`) are galvanically isolated — **never bridge
them**. Follow the bring-up order below rather than connecting 12 V and hoping.

Firmware keeps the bell grounded and HV disabled at idle, but that is a convenience
layer; the hardware safe state (gate pulldowns on the HV side) is the real guarantee.

## Build

```bash
export PICO_SDK_PATH=/path/to/pico-sdk    # 2.1.1, submodules inited (incl. tinyusb)
cp "$PICO_SDK_PATH/external/pico_sdk_import.cmake" .
mkdir -p build && cd build
cmake .. && make -j
```

Two images are produced:

- `benco_phone.uf2` — the firmware
- `benco_phone_noaudio.uf2` — identical with USB audio compiled out, for isolating
  USB problems

Flash by typing `BOOTSEL` at the serial prompt (no button, no unplugging), then copying
the `.uf2` to the `RPI-RP2` drive.

**Toolchain note:** GCC 16's libstdc++ no longer pulls in `<cstdint>` transitively, and
SDK 2.1.1's bundled `pioasm` relies on that. A fresh SDK clone needs a one-line
`#include <cstdint>` added to `tools/pioasm/output_format.h` and `pio_types.h`. Unlike
picotool, `Findpioasm.cmake` has no system-lookup path, so it always builds from SDK
source.

## What it does

**Ringer** — 20 Hz square-wave drive: one H-bridge diagonal is asserted, then the other,
with a dead-time window between them where both bell terminals sit at ground. `RING`
raises HV, waits for the rail to settle, then bursts 2 s on / 4 s off (Bell cadence)
with a 30 s safety auto-stop. Lifting the handset answers the call and stops the ring.

`VOL 0-100` sets how much of each half-cycle the diagonal is asserted for, capped at 90%
because the IR2104 gate drivers' bootstrap capacitors get no refresh while a leg is held
high.

An earlier design used a 100 kHz sine-reconstructed carrier. It dissipated roughly 136 W
hard-switching the H-bridge's 47 nF output capacitors and collapsed the rail to 62 V.
Square-wave drive cuts the transitions from ~200 k/sec to ~80/sec.

**Dial** — the off-normal contact brackets each digit while the pulse contact is counted;
ten pulses means `0`. Each completed digit becomes a keystroke.

**Microphone** — ICS-43434 I2S MEMS mic captured via PIO + DMA, decoded to 24-bit, then
DC-blocked, band-passed and scaled to the 16-bit USB stream. Three voicings are available
(`BAND`): full band, 80 Hz – 7 kHz, or the 300–3400 Hz telephone band.

**Earpiece** — MAX98357A class-D amp driven from the *same* PIO state machine as the mic,
which keeps both directions bit-locked to one set of clocks. `SPKVOL` sets the master
level and `SPKEQ` picks a playback voicing; the receiver is small and bright, so the
default rolls the treble off gently.

## Serial command line

Any baud rate; it's USB CDC.

```
RING | STOP | VOL <0-100> | HV ON|OFF | STATUS
MIC | MICRAW | MICGAIN <1-64> | BAND OFF|WIDE|PHONE | DECLICK ON|OFF
TONE <hz> [level%] | TONE OFF | SPKVOL <0-100> | SPKEQ FLAT|WARM|PHONE
TRACE [CLEAR] | DPIN | BOOTSEL | HELP
```

Most are self-explanatory; the diagnostic ones are worth knowing:

- **`MIC`** — capture level (peak/RMS as %FS), plus stream health for both USB directions.
  The first thing to check if audio misbehaves.
- **`MICRAW`** — undecoded I2S words and a per-bit histogram. This is how the mic's bit
  alignment was pinned down, and it is the right tool if levels ever look wrong.
- **`DECLICK OFF`** — disables the median declicker so `MIC`'s `clicks=` shows the *raw*
  cable error rate. That measurement is how the signal-integrity work was validated.
- **`TRACE`** — after a firmware hang, reports where it died. Breadcrumbs live in
  uninitialized RAM and survive the reset, and the SDK's `panic()` is replaced so a fault
  records its message and reboots instead of spinning forever. If the audio path ever
  wedges the board, it comes back with audio hidden so it stays reachable; `TRACE CLEAR`
  returns it to normal.
- **`BOOTSEL`** — drops HV, stops the ringer, and reboots into the UF2 bootloader.

## Bring-up order

Do not skip steps. There is 170 V involved.

1. **USB only, 12 V disconnected.** Flash, confirm enumeration, exercise the dial and hook
   from the serial terminal, confirm keystrokes reach the host.
2. **Scope PWM_A / PWM_B at the isolator inputs.** `VOL 40` then `RING`. You want
   alternating 9 ms pulses at 20 Hz that never overlap, with both lines low between them.
   Still no 12 V.
3. **Then connect 12 V** and let it ring — bell across the room, starting at `VOL 40`.
   A real WE500 at full tilt is *loud*.

## Status

Ringer, dial, hook switch, microphone, earpiece and bidirectional USB audio all work on
hardware.

Known open items are tracked in `CLAUDE.md`. The notable ones: there is no sidetone yet
(you don't hear yourself in the earpiece), the mic is clocked slightly below the
ICS-43434's specified minimum rate as a signal-integrity measure, and the earpiece is
attenuated digitally because the amplifier's lowest hardware gain setting is still too
loud for something held against an ear.

## Layout

```
main.c              init + cooperative main loop; CDC command parser
pins.h              GPIO map and runtime polarity flags
ringer.c/.h         20 Hz square-wave bell drive + cadence state machine
dial.c/.h           rotary dial pulse decoding
mic.c/.h            ICS-43434 capture; owns the full-duplex I2S state machine
spk.c/.h            MAX98357A earpiece output
i2s_duplex.pio      one PIO program clocking both audio directions
usb_audio.c/.h      UAC2 endpoints and audio DSP
usb_descriptors.c   composite CDC + HID + UAC2 descriptors
trace.c/.h          crash breadcrumbs surviving reset; panic hook
schematics/         base board and handset PDFs
```
