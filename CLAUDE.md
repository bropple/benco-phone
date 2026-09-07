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
3. **Microphone capture** — ICS-43434 I2S mic via PIO + DMA, 24 kHz / 24-bit mono,
   with a level meter on the `MIC` command for bring-up.
4. **USB headset** — UAC2 mono in AND out, 24 kHz / 16-bit isochronous. The host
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

## What "good" means here
The bar is **better than the original**, not perfect. That is not a lowered
standard — it is the correct one, and the project clears it handily.

The 1950s original was a carbon microphone: roughly 300-3400 Hz on a good day,
several percent THD as normal operation, output level that drifted until someone
tapped the handset, and analog audio running the full length of the cord picking up
whatever hum was going. What ships now is 24 kHz 24-bit digital down that same
coiled cord, measuring **zero** single-bit errors under an aggressor deliberately
built to be harsher than real use, with a repair filter behind it that is not
currently doing any work.

**The constraints are chosen, not accidents.** Judge open items against them:

- **The handset cord is fixed.** A spiral-coiled CAT5e cord stays because the
  coiled-handset look is the entire point of the project. Running 1.5 MHz
  full-duplex I2S down it is the interesting problem, not a defect to engineer away.
- **The transducers live in a 70-year-old handset shell.** Acoustic coupling and
  placement are whatever the shell allows.
- **ONE PIO state machine does both directions.** Two would need hand-maintained
  cycle alignment and would drift; the constraint buys structural correctness.
- **The earpiece is the small, bright original receiver.** `SPKEQ WARM` and the
  Rev A series-resistor item both exist because of it.

So: the declicker is **insurance, not a workaround**. It repairs essentially nothing
at 24 kHz. It stays on because a coiled cord in a phone that lives on a desk will see
temperature swings, cable flexing and part-to-part variation that a bench cannot
reproduce, and 0.17 ms of latency is a trivial price for that cover. Do not read its
presence as evidence of an unsolved problem.

Likewise the open items at the end of this file are known trades with the reasoning
recorded, not unfinished business. Anything genuinely unresolved says so explicitly.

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
1. ~~**Quantify what the hardware fixes actually bought.**~~ **DONE 2026-09-06.**
   Answered, and the answer changed the design. The 33R series resistors plus
   `PADS 4 FAST` are a real improvement, and the dominant mechanism turned out not to
   be edge rate at all but DOUT/DIN timing — see "DOUT is the aggressor" under Signal
   integrity. Put the 33R resistors on Rev A; they are cheap and part of the
   measured-good configuration. **But the job is not finished:** under broadband DOUT
   traffic 24 kHz still shows ~230 single-bit errors/Mframe, so the declicker remains
   load-bearing. The PIO edge move is the outstanding fix.
2. ~~**Revisit 16 kHz for Rev A.**~~ **DONE 2026-09-06 — now 24 kHz, in spec.**
   `MIC_SAMPLE_RATE_HZ`, `CFG_TUD_AUDIO_FUNC_1_SAMPLE_RATE`, the four `BP_A_*`
   coefficients, `spk.c`'s three voicing coefficients and the static asserts all
   moved together. usb_audio.c now also static-asserts that the USB rate and
   `MIC_SAMPLE_RATE_HZ` agree — nothing cross-checked them before, so moving one and
   missing the other compiled cleanly and would have shipped a PIO running at one
   rate while USB advertised another.
   The band-pass was refitted to REPRODUCE the 16 kHz response, not the nominal
   corners: the old comments claimed -3 dB at 300/3400 Hz, but evaluating the actual
   4-section cascade puts the shipped 16 kHz filter at 274/5379 Hz. A rate port
   should not change the voicing. If the nominal 300-3400 band is ever wanted for
   real, it is HP 3707 / LP 43790 at 24 kHz — a deliberate change, not a port.
3. **Strain relief at the board-side RJ45 (Rev A).** The connector is microphonic --
   moving the cord crackles, because cord movement reaches the signal pins. Add relief
   that pulls the cord DOWN board-side. Likely the cause of the cross-session
   measurement variance; see the signal-integrity section.
4. **Series resistor at the earpiece (Rev A).** The MAX98357A's *minimum* hardware
   gain is 3 dB (R43 = 100K; the others are 6/9/12/15 dB), and that is still far too
   loud against an ear — comfortable listening lands near `SPKVOL 10` with the host
   slider low as well. All that attenuation is currently digital, and every halving
   throws away a bit of a 16-bit source. Provision an inline series resistor at the
   speaker (0R stuffed by default) so the pad can be padded in hardware and the
   digital path can run nearer unity.
5. **Sidetone.** Mic into earpiece so the user hears themselves. Needs the acoustic
   feedback margin measured first — see the full-duplex notes at the top of `spk.c`.
6. **Revisit playback defaults if the receiver changes.** `SPKEQ WARM` (single-pole LP
   at 3 kHz) and `SPKVOL 25` are tuned for the small, bright stock earpiece. Swapping in
   a full-range driver would likely want `SPKEQ FLAT` as the default and a different
   level — and would also change the answer on the series resistor in item 3, since a
   different driver has a different sensitivity.

## Automated bring-up test
`tools/bringup.py` drives the CDC command line and reports PASS/FAIL for everything
reachable in software: command line, mic streaming, sample-rate accuracy, DMA
overruns, I2S L/R strap, earpiece->mic acoustic loopback, `DSTRESS` cancellation
(which also proves SD_MODE is the (L+R)/2 pull-up), and link integrity at 24 kHz.
It starts from a soft reboot for a known state and parks the board afterwards.

    python3 tools/bringup.py            # ~5 min
    python3 tools/bringup.py --quick

Two design points worth keeping:
- **The 48 kHz check asserts errors ARE present.** It is a positive control: if a
  board reads clean at every rate, the instrument cannot see anything and a silent
  pass would be meaningless. A test that can only pass is decoration.
- **Link checks are gated on the ambient noise floor.** Detection rate scales
  steeply with room noise (0-2 /Mframe at a 0.030 %FS floor, 25-63 at 0.06), so
  above `QUIET_FLOOR` they report INCONCLUSIVE rather than loosening the limit until
  everything passes.

**Thresholds are PROVISIONAL and must be re-baselined at Rev A.** They were taken on
the prototype, where the mic and earpiece are not permanently fixed in the handset --
the loopback measured 4.3x and 1.6x an hour apart on the same board because the
transducers moved. See the header of the script for the re-baselining checklist.

It does NOT test the 170 V ringer (never automate HV -- do stages 3-4 below by hand
with a scope), the dial, the hook switch, HID, or host-side audio.

## Bring-up order (do NOT skip)
1. USB-only, **12 V disconnected**. Flash, confirm enumeration, exercise dial/hook via
   the CDC terminal and confirm HID keystrokes. No HV.
2. Scope PWM_A/PWM_B at the isolator inputs: `VOL 40` then `RING`. Confirm alternating
   9 ms diagonal pulses at 20 Hz, never overlapping, with both lines low between them.
   Still no 12 V.
3. Only then connect 12 V and let it ring, bell across the room, starting at `VOL 40`.

## CDC command line
`RING | STOP | VOL <0-100> | HV ON|OFF | STATUS | MIC | MICRAW | MICGAIN <1-64> |
 BAND ON|OFF | RATE <hz> | PADS <2|4|8|12> [FAST|SLOW] | SISWEEP [secs] |
 TRACE [CLEAR] | DPIN | BOOTSEL | HELP`
(9600/any baud; USB CDC).
- `MIC` prints three lines. Line 1: commanded fs, **measured** fs, block count, peak/RMS
  (%FS), overruns, drops. `meas` is derived from blocks and the wall clock, so it owes
  nothing to the rate that was requested — it is the proof a `RATE` override actually
  reached the PIO divider. Line 2: clicks with per-second and per-Mframe rates, plus the
  largest single deviation. Line 3: `amp log2:` — the click amplitude histogram, bucket
  N counting deviations in [2^N, 2^(N+1)).
  **Read the histogram, not the count** — see the signal-integrity section for why.
  With `repair=0` the error spikes are still in the signal, so `peak=` may be an error
  rather than speech; use `rms=` as the level check when matching runs.
- `MICRAW` dumps undecoded slot words + a per-bit 1-density histogram. This is how the
  I2S bit alignment was pinned down; reach for it first if levels look wrong.
- `MICGAIN <1-64>` sets the digital gain applied to the USB stream (default 4 = ~12 dB).
  Bench reference: loud speech peaks near 14 %FS raw, so 4x puts peaks around half scale.
- `BAND OFF|WIDE|PHONE` picks the capture voicing (default PHONE, 300-3400 Hz). At
  48 kHz the band-pass lifted in-band SNR by 7.8 dB; at 16 kHz the mic's own decimator
  already removes most of the hiss. `WIDE` is 80 Hz-7 kHz, `OFF` is DC blocking only.
- `DECLICK ON|OFF` toggles the median declicker (default ON). Detection always runs;
  the switch gates only the *repair*, so `DECLICK OFF` measures the raw cable error
  rate while `MIC clicks=` keeps counting. (It used to return before the detector,
  which silently made that documented measurement report zero forever.) `MIC` reports
  clicks per interval and normalised as clicks/sec.
- `RATE <hz>` overrides the I2S clock at runtime (8k-48k; BCLK = fs*64). Bench only:
  the USB endpoint, band-pass coefficients and elastic buffer are all still compiled
  for `MIC_SAMPLE_RATE_HZ`, so audio is pitch-shifted while an override is active.
  Click counting happens upstream of all of it, so the measurement stays valid.
- `PADS <2|4|8|12> [FAST|SLOW]` sets drive strength and slew on BCLK/LRCLK/DOUT live.
- `SISWEEP [secs]` walks 16/24/32/48 kHz, `secs` each (default 5), and prints a table
  (its per-rate counts inherit the false-alarm floor; it does not yet report amplitude)
  of clicks/sec and clicks per million frames at each rate, then restores the previous
  rate and declick setting. **Talk into the handset for the whole run** — 84% of the
  measured cable errors happened during speech, so a silent sweep reads clean at every
  rate and proves nothing; the `peak=` column flags an interval that was too quiet.
  **Do not run a tone during a sweep** — the earpiece is acoustically coupled to the
  mic and the tone swamps the measurement (see the signal-integrity section: it
  accounted for ~96% of one table). Speech only. `SISWEEP OFF` aborts.
  Note the per-rate counts are still subject to the false-alarm floor described there,
  so read the `MIC amp log2:` histogram at each rate rather than trusting the tally.
- `TONE <hz> [level%]` / `TONE OFF` — earpiece test tone, independent of USB.
- `SPKVOL <0-100>` — master earpiece level, applies to every source. Default 25.
- `SPKEQ FLAT|WARM|PHONE` — playback voicing. Default WARM (single-pole LP at 3 kHz):
  the receiver is small and tinny, and a gentle roll-off fixes that without gutting
  music the way a brick wall would.
- `BOOTSEL` (alias `DFU`) stops the ringer, drops HV, then reboots into the ROM UF2
  bootloader. No button, no unplugging. It never returns.

## Signal integrity on the handset cable
The long handset cable induces impulsive single-bit errors on I2S DIN. Measured on a
bench capture: ~230-290 events/sec, 1-3 samples wide, 84% during speech, amplitudes
clustered on powers of two. Three mitigations, all in place:
1. `MIC_SAMPLE_RATE_HZ` = **24 kHz** (was 16 kHz until 2026-09-06), BCLK 1.536 MHz.
   In spec — the ICS-43434 wants 23 kHz to 51.6 kHz, and the old 16 kHz sat below
   that floor. See the DOUT-crosstalk section below for why 24 and not 32 or 48.
2. BCLK/LRCLK/DOUT pads at **4 mA, FAST slew** (`MIC_PAD_DEFAULT_*` in mic.h).
   The previous "2 mA, slow slew" was partly a no-op: `SLEWFAST_RESET` is 0 and
   `DRIVE_RESET` is 0x1, so the RP2040 comes out of reset at 4 mA/SLOW already, and
   only the drive strength was ever changed. Fast slew was never tried until
   2026-09-06. 4 mA FAST is the configuration every clean measurement below was
   taken under; the pad setting turned out not to be the dominant variable anyway
   (see the crosstalk section), but ship what was measured.
3. A 9-tap median declicker in `mic.c` repairs whatever still gets through. Its
   thresholds are swept against measured data — see the table above the constants;
   do not "simplify" them to a bare 4-sigma test, which over-triggers 3x. It is also
   the error *instrument*: detection runs regardless of `DECLICK ON|OFF`, so keep the
   `s_clicks++` outside that gate.
4. 33R series resistors on BCLK/WS/DOUT at the Pico (bodged on the bench, 2026-09).
   Source-series termination for the unterminated handset cable.

### The aggressor's BIT PATTERN matters as much as the rate (2026-09-06)
**Read this before trusting any DOUT measurement.** An earlier round of tests used
`TONE 150 40` as the DOUT aggressor and concluded 24 kHz was completely clean. That
conclusion was WRONG, and the reason is instructive: a 150 Hz sine changes its sample
value very slowly, so the high-order bits of DOUT almost never toggle. Crosstalk
scales with edge count, so a low-frequency tone is a nearly static load and barely
stresses the link at all.

Same board, same rate, same everything except the DOUT content:

| 24 kHz, `DECLICK OFF`, earpiece playing | total/Mframe | >=bucket14 /Mframe | peak bucket |
|-----------------------------------------|--------------|--------------------|-------------|
| `TONE 150 40` (slow sine)                |      39      |        **0**       |     12      |
| broadband music over USB playback        |     364      |      **230**       |   **14**    |

That is not a small correction — it is the difference between "no error population
exists" and "the error population is the dominant feature of the histogram". Under
broadband DOUT the distribution PEAKS at bucket 14 (43% of all detections) instead of
decaying from the floor bucket, which is the unambiguous signature of a separate,
fixed-amplitude single-bit population rather than a noise tail.

For scale: 24 kHz under broadband DOUT (230/Mframe) is **worse than 32 kHz was under
the tone** (14.8/Mframe). Every rate-vs-errors number taken with a tone understates
the problem, probably by a lot.

**Always drive DOUT with broadband content** — music or noise over USB playback — when
measuring link quality. Never a tone.

**Consequences:** 24 kHz is NOT clean under real playback load. Moving the rate down
reduced the error population but did not remove it, and the declicker is therefore
still load-bearing, not the insurance an earlier version of this file claimed. Audio
sounds fine because the declicker is repairing them. The real fix is the PIO edge
move described below.

### !!! THE DECLICKER'S DETECTION RATE TRACKS SIGNAL LEVEL — READ FIRST !!!
This invalidated most of a day's measurements and it will do it again if forgotten.

The `amp log2:` peak bucket is **log2(signal rms), +/-1, in essentially every
measurement ever taken on this board**:

| window                 | rms %FS | log2(rms) bucket | actual peak bucket |
|------------------------|---------|------------------|--------------------|
| silence                |  0.07   |        12        |         12         |
| DSTRESS 100 (silent)   |  0.06   |        12        |         12         |
| music                  |  0.19   |        13        |         13         |
| music, louder          |  0.24   |        14        |         14         |
| white noise            |  0.85   |        16        |         16         |

A 9-tap median false-alarms on ANY signal, and the deviations it flags scale with
that signal. So `clicks` and the bucket histogram are **a loudness meter unless the
threshold bucket sits well ABOVE log2(rms)**. Comparing two runs at different
acoustic levels measures the room.

**Rule: only compare windows whose rms is equal AND where the bucket you are
counting is at least 2 above log2(rms).** In practice that means holding rms at the
quiet-room floor (~0.06 %FS, bucket 12) and counting >=bucket14.

### DOUT crosstalk is REAL, and 24 kHz is where it stops mattering
Measured 2026-09-06 with `DSTRESS` (anti-phase full-scale noise: +v left, -v right;
SD_MODE averages them so the amp is silent while DOUT toggles the whole word every
frame). Machine-driven over the CDC port, 90 s windows, `DECLICK OFF`, ambient at
0.030-0.040 %FS, windows with rms >> floor auto-rejected.

| rate   | aggressor    | total/Mframe | >=bucket14/Mframe | histogram shape        |
|--------|--------------|--------------|-------------------|------------------------|
| 48 kHz | DSTRESS OFF  |     8-13     |     0.46, 0.92    | monotonic decay        |
| 48 kHz | DSTRESS 100  |     440      |     **231.3**     | **HUMP peaking at 14** |
| 24 kHz | DSTRESS OFF  |     5-7      |     0.00, 0.00    | monotonic decay        |
| 24 kHz | DSTRESS 100  |     0-88     |     0.00 - 2.31   | monotonic decay        |

**At 48 kHz, switching the aggressor on multiplies the error population by ~335x**
and produces a distinct hump peaking at bucket 14 (1001 of 1913 detections) rather
than the monotonic decay a pure noise floor gives. That hump is the fixed-amplitude
single-bit signature. **At 24 kHz the identical aggressor produces nothing.**

So the mechanism documented in `i2s_duplex.pio` is correct: DOUT's edge crosstalks
onto DIN at a fixed offset from the latch, and the margin (one PIO cycle: 81 ns at
48 kHz, 163 ns at 24 kHz) is what decides whether it lands. 24 kHz has enough. This
is the real justification for the rate choice — not "the cable is marginal" and not
the withdrawn pad tables.

Note this corrects an earlier, narrower conclusion in this file that "DOUT's data
line is not an aggressor". That was measured only at 24 kHz, where it is true, and
wrongly generalised.

### `DSTRESS` cancellation: FIXED, and why the first design was wrong
The original pattern was xorshift random, `+v[n]` in the left slot against `-v[n]` in
the right. That only cancels while the two slots stay paired. The TX slot phase can
slip a word -- and once it does it STAYS slipped -- after which `-v[n]` meets
`+v[n+1]`, two unrelated numbers, and the amp emits near-full-scale noise. It was
audible, it survived every `RATE` change, and it silently destroyed a 48 kHz pad
sweep: all 22 windows read ~3 %FS instead of the 0.03 %FS floor. `spk under=`/`dry=`
did not move, so it was never an underrun.

Fixed by using a CONSTANT magnitude with alternating sign (`+A, -A, +A, ...`,
A = 0x555555). Every adjacent pair is `(+A,-A)` or `(-A,+A)` and both average to
exactly zero, so cancellation cannot depend on alignment. It also toggles MORE bits
than random data did: -0x555555 is 0xAAAAAB, so consecutive words differ in nearly
every bit. Verified silent at both 24 and 48 kHz (rms identical to stress-off).

`spk_usb_enable()` no longer steals `s_src` when stress is active either -- a host
opening the playback stream used to take the earpiece over silently, so a run could
believe it was driving DOUT with the anti-phase pattern while the host's audio played
instead. The `DSTRESS` ACK now prints the source it actually ended up in.

**Still check mic rms against the floor before trusting any `DSTRESS` run.** Silence
is a claim about hardware behaviour (SD_MODE averaging), not a guarantee, and rms is
the cheap way to verify it every time.

### Pad drive: MEASURED (2026-09-06, and this time with a control)
Earlier pad tables in this file were withdrawn because they were taken with music
playing, which put rms at the very bucket being counted -- they measured loudness.
These were taken with `DSTRESS` (silent, full-scale, rms pinned at the noise floor),
at 48 kHz because **24 kHz shows zero errors at every pad setting**, machine-timed
90 s windows, 3 reps, interleaved.

**BCLK/LRCLK want the WEAKEST drive** (>=bucket14 per Mframe):

| clocks     | mean | note                        |
|------------|------|-----------------------------|
| **2 mA fast** | **10.1** | best                     |
| 4 mA fast  | 15.6 |                             |
| 8 mA fast  | 17.4 |                             |
| 12 mA fast | 19.7 | worst                       |

**DOUT wants a STRONG drive** -- the opposite:

| DOUT       | mean | note                                              |
|------------|------|---------------------------------------------------|
| 2 mA fast  | 22.0 | clearly worst: best window 20 > every other worst 19 |
| 4 mA fast  | 16.0 | \                                                 |
| 8 mA fast  | 15.4 |  > indistinguishable from each other               |
| 12 mA fast | 15.1 | /                                                  |
| 12 mA slow | 15.5 | /                                                  |

**Why opposite:** the DIN latch IS the BCLK rising edge, so clock crosstalk couples
in at exactly the sampling instant and less drive simply means less coupling. DOUT's
edge fires three PIO cycles BEFORE the latch, so a weak high-impedance pad is
over-damped and still settling when DIN is sampled. Same physics, different timing,
opposite optima. (The earlier "U-shaped impedance match, 8 mA best" story was wrong
in both shape and direction.)

**The control is what makes these trustworthy.** The first clock sweep ran settings
in a fixed order and produced a clean monotonic trend -- which turned out to be a
time drift: total detections climbed through every rep regardless of setting. Re-run
with the direction alternating per rep, the ranking held by SETTING (10.1 -> 19.7
monotonic) while POSITION-within-run explained nothing (means 12.8-17.2, no trend).
**Any future pad or rate comparison must alternate sweep direction**; interleaving
across reps alone does not cancel a within-rep drift.

Defaults are therefore `MIC_PAD_DEFAULT_MA` 2 mA FAST (clocks) and
`MIC_DOUT_DEFAULT_MA` 12 mA FAST (DOUT). The DOUT figure is NOT an optimum -- 4, 8
and 12 are equivalent and 12 is simply the incumbent; the only real finding there is
"not 2 mA". 2 mA clocks are verified safe at the shipping rate (24 kHz: meas=24001,
rms at the floor, zero detections under full-scale aggression) and are also the best
setting at 48 kHz, i.e. at twice the shipping BCLK.

These buy MARGIN, not correctness: at 24 kHz the error count is zero either way.

### The PIO reorder HALVES DOUT-induced noise (measured 2026-09-06)
The earlier "-42%" figure was taken with music playing and was void. Replaced with a
firmware A/B that isolates the variable: the current tree with ONLY `i2s_duplex.pio`
and the paired `SPK_DATA_SHIFT` reverted, so pad defaults, rate, declicker and
`DSTRESS` are identical between arms. 48 kHz, alternating order, reflashing between
every measurement.

The metric is the mic's NOISE FLOOR, not a bucket count -- threshold-free, so it
cannot become a loudness meter, and measured as a difference of differences
(stress-off then stress-on, back to back) so ambient noise largely cancels:

| build | stress OFF   | stress ON    | rise caused by DOUT |
|-------|--------------|--------------|---------------------|
| NEW   | 0.140, 0.140 | 0.170, 0.170 | **+0.030 %FS**      |
| OLD   | 0.140, 0.140 | 0.200, 0.200 | **+0.060 %FS**      |

**Identical baselines, divergence only under the aggressor, every value reproduced
exactly across two separate flashes.** The reorder halves the noise DOUT couples
into DIN. Keep it.

Note the raw >=bucket14 counts from the same A/B were NOT usable: OLD's floor of
0.200 %FS is bucket 14, so the metric sat exactly on its own noise level. The floor
delta is the honest measurement here.

### The board-side RJ45 is microphonic (found 2026-09-06)
Moving the cord at the board-side RJ45 audibly crackles. The contact is
intermittent under mechanical load, and cord movement is reaching the signal pins.

**This probably explains the unresolved 10x variance between sessions.** Two 48 kHz
measurements at nominally identical settings, hours apart, gave 231/Mframe and
~13-25. Within a single run repeats agreed tightly (nothing was touched); across
runs they did not (the handset had been moved). An intermittent connector whose
contact state changes when the cable is disturbed produces exactly that signature.

**Fix for Rev A: strain relief that pulls the cord DOWN board-side**, so movement
never reaches the plug and cord weight works with the latch instead of levering it
out. Cheaper and more effective than a connector change. If a connector swap is ever
wanted anyway, the things that matter are: through-hole (never SMD), board locks,
a shielded shell with THT shield tabs soldered (they take the load instead of the
contacts, even with UTP cord), 30 uin gold rather than gold flash, and NO integrated
magnetics -- most RJ45 jacks sold are MagJacks with LAN transformers, which would
block DC and destroy these signals outright.

**Methodology consequence:** do not disturb the cord between runs being compared,
and treat cross-session comparisons as suspect until this is fixed. Same-session,
back-to-back measurements remain trustworthy -- which is what the rest of this file
already recommends for other reasons.

**The prototype has ADHESIVE at the board-side jack** (2026-09-06), bonding the
connector body down alongside the strain relief. Two consequences:
- **The jack is not desolderable without removing it first.** If you are reworking
  that area, expect to cut or heat the adhesive away rather than wondering why the
  part will not lift.
- **It is a prototype fix, not the Rev A answer.** Rev A should have designed-in
  relief -- a cord slot or P-clip that pulls down before the plug -- so the joint
  never needs glue. Use a FLEXIBLE adhesive if you repeat this (RTV, hot glue,
  urethane): rigid adhesive such as CA does not absorb shock, it transmits it into
  the solder joints as a bending moment, and can turn an intermittent contact into
  a cracked joint, which fails silently instead of crackling. Keep it clear of the
  jack opening and the latch detent -- CA wicks along seams into the contact springs.

### Bench-harness lesson: reject on a MULTIPLE of the floor, not an absolute
The A/B rejected contaminated windows at rms > 0.60 %FS. With a floor of 0.14 that is
4x too loose, and a partially-misaligned `DSTRESS` window slipped through at 0.170
carrying a tail out to bucket 19 -- it produced a 76.7 /Mframe outlier that dragged
the summary into claiming "reorder helps" for entirely the wrong reason. Reject at
~3x the measured floor, and re-measure the floor per session: it is 0.030 %FS at
24 kHz and 0.140 %FS at 48 kHz, because the mic's own noise rises with rate.

Also: true silence is not available on this bench (AC cycling, traffic). Prefer
metrics that difference two back-to-back windows over metrics that compare absolute
levels across time.

### What IS established about rate
Runs with rms held at bucket 12, so >=bucket14 is a real threshold:

| condition                | >=bucket14 /Mframe |
|--------------------------|--------------------|
| 48 kHz                   |        779         |
| 32 kHz                   |         14.8       |
| 24 kHz                   |          0         |
| 24 kHz + DSTRESS 100     |          2.3       |

Three orders of magnitude at constant signal level — a genuine rate effect. 24 kHz
is clean, including under maximum electrical aggression. The rate choice stands.

Still untested: the MAX98357A is class-D, and `DSTRESS` silences its output stage,
so its switching current into the speaker has never been isolated as an aggressor.
Testing that needs the handset acoustically muffled while real audio plays.

### The original mechanism: DOUT is synchronous with the DIN latch (2026-09-06)
This is the mechanism behind the whole signal-integrity story, and it is a firmware
timing property, not a cable property. In `i2s_duplex.pio`:

    out pins, 1    side 0b00   ; BCLK low  : drive TX bit   <- DOUT edge
    in  pins, 1    side 0b01   ; BCLK high : sample RX bit  <- DIN latched, 1 cycle later

**The DOUT transition fires exactly one PIO cycle — a quarter of a BCLK period —
before DIN is sampled**, on the same state machine, every bit, forever. So DOUT's
ringing couples into DIN at a fixed point in the frame and corrupts the SAME BIT
every time. That is why detections cluster in one log2 bucket (bucket 14) instead of
smearing. The file's header comment reasons only about giving the earpiece amp its
setup time and never considers that the same edge is an aggressor on DIN.

The gap scales with the clock, which is the entire rate dependence:

| fs   | DOUT edge -> DIN latch | >=bucket14 detections | max deviation |
|------|------------------------|-----------------------|---------------|
| 48k  |  81 ns                 | 779 /Mframe           | 1.25 %FS      |
| 32k  | 122 ns                 |  14.8 /Mframe         | 0.52 %FS      |
| 24k  | 163 ns                 | **0** /Mframe         | 0.09 %FS      |

Measured with the earpiece actively clocking (`TONE 150 40`), 33R fitted,
`PADS 4 FAST`, `DECLICK OFF`. Ambient was identical across all three runs
(0.06-0.08 %FS rms, with a 3D printer going) — room noise only ever reaches bucket
12, so the measurement is robust to a noisy bench. **At 24 kHz not one detection
landed above the detector's own noise floor.** The cable needs somewhere between
122 and 163 ns for its ringing to settle, and 24 kHz gives it 163.

This is why the earlier DOUT-idle measurements were misleading: a real call has the
earpiece running continuously, so DOUT-idle numbers describe a condition that never
occurs in use.

**Future headroom, if a higher rate is ever wanted:** move the DOUT transition onto
the BCLK falling edge (textbook I2S placement) instead of one cycle before the latch.
That doubles the aggressor-to-latch gap to a half BCLK period and would make 48 kHz
behave roughly like 24 kHz does now. It reorders the bit loop, so it will almost
certainly shift `MIC_DATA_SHIFT` — do it with `MICRAW` open, not blind.

### End-to-end validation at the host (2026-09-06)
A capture taken through the normal USB path (declicker ON, `BAND PHONE`,
`MICGAIN 4`, exported with no post-gain) confirms the rate change reached the host
and that the DSP is doing what the constants say:

- **24 kHz confirmed.** The spectrum sits at -38 dB through 11.5 kHz and drops to
  -94.7 dB above 12 kHz — a ~56 dB wall exactly at the 24 kHz Nyquist, seen through
  the host's 44.1 kHz resampler.
- **Band-pass confirmed.** The near-silent noise floor rolls off at -10.6 dB/oct
  between 2.7 and 10.8 kHz, against -12 dB/oct predicted for the two LP poles.
  Measure this on SILENCE, not speech: speech's own spectral tilt reads as a much
  shallower slope (-6.7 dB/oct) and will make a working filter look broken.
- **Levels are healthy at the default gain.** Peak 42.7 %FS, 7.4 dB of headroom,
  zero clipped samples, 13.9 dB crest — normal speech. `MICGAIN 4` is correct; do
  not "fix" it. (An earlier capture that appeared to clip 10.6% of samples had
  gain applied in Audacity before export. Check the export chain before believing
  a clipping measurement.)
- Impulses in the delivered audio: ~6/sec at a median amplitude of 0.95 %FS, i.e.
  ~33 dB below speech peaks, with the declicker ON. No dropouts (longest constant
  run 4 samples).

### Do NOT use `TONE` as the sweep aggressor
The earpiece and the mic share the handset body, so a test tone is picked up
acoustically and dominates the mic signal — a 1 kHz tone at 25% put peaks at 26-49 %FS
against a 14 %FS loud-speech reference. A `SISWEEP` run with `TONE 1000 25` read 8000
/Mframe at 32 kHz; the same setup with the tone off read 333. **~96% of that table was
the tone, not the cable.** Sweep with speech only.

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
