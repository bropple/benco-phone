// spk.h — MAX98357A earpiece output over the shared full-duplex I2S bus.
#pragma once
#include <stdbool.h>
#include <stdint.h>

// Frames per TX DMA block. Matches the mic side so both directions run on the
// same 2 ms cadence.
#define SPK_BLOCK_FRAMES  32u

#include <stddef.h>
typedef enum { SPK_SILENT = 0, SPK_TONE, SPK_USB, SPK_STRESS } spk_src_t;

// Playback voicing. The receiver is small and tinny, so WARM is the default:
// a gentle treble roll-off, not a brick wall, so music is still listenable.
//   FLAT  no filtering
//   WARM  single-pole low-pass at 3 kHz
//   PHONE 300 Hz - 3400 Hz, matching the capture band-pass
typedef enum { SPK_VOICE_FLAT = 0, SPK_VOICE_WARM, SPK_VOICE_PHONE } spk_voice_t;
void        spk_set_voice(spk_voice_t v);
spk_voice_t spk_voice(void);
const char *spk_voice_name(void);

// ---- DOUT stress generator (signal-integrity bench only) -------------------
// Fills the two slots with ANTI-PHASE full-scale pseudo-random noise: +v in the
// left slot, -v in the right. The amp's SD_MODE selects (L+R)/2, so it averages
// those to exactly zero and stays SILENT, while DOUT toggles across the whole
// word every single frame -- the maximum electrical aggression the link can see.
//
// This exists because every previous attempt to stress DOUT also blasted the
// earpiece, and the mic heard it: a 1 kHz tone and later white noise both wrecked
// their own measurements acoustically (the median declicker false-alarms hard on
// broadband sound, and the detections then track the signal level instead of
// sitting at the fixed amplitude a real bit error has). Anti-phase removes the
// acoustic path entirely and leaves the electrical one intact.
//
// KNOWN DEFECT: cancellation needs +v(left) paired with -v(right). If the TX slot
// phase slips one word, -v[n] meets +v[n+1] and the amp emits full-scale noise until
// it resyncs -- audible, and seen in 3 of 4 windows in one bench run (likely when
// cdc_print blocks the main loop and starves spk_task). It is self-diagnosing: mic
// rms jumps 100x when it breaks, so any measurement harness must reject those
// windows rather than trust them.
//
// SAFETY: silence depends on SD_MODE really being the (L+R)/2 pull-up. On this
// board it is (see the note at the top of spk.c). Start at a low percentage and
// keep the handset away from your ear the first time -- if a future revision
// straps SD_MODE to left- or right-only, this comes out at full scale.
void      spk_stress(int level_pct);      // 0 = off, 1..100 = anti-phase noise
int       spk_stress_pct(void);

void      spk_init(void);                 // attach TX DMA; call AFTER mic_init()
void      spk_task(void);                 // refill drained blocks; call from main loop

// Test tone. Frequency in Hz, level 0..100 %FS. Setting level 0 (or spk_silence)
// returns the output to digital silence.
void      spk_tone(uint32_t hz, int level_pct);
void      spk_silence(void);

// Master output level, 0..100 %% amplitude, applied to every source. Defaults
// well below full scale: the amp's minimum hardware gain is still too loud for
// an earpiece, so this is the only place the level can be brought down.
void      spk_set_volume_pct(int pct);
int       spk_volume_pct(void);

spk_src_t spk_source(void);
uint32_t  spk_tone_hz(void);
int       spk_level(void);
uint32_t  spk_underruns(void);            // blocks the main loop failed to refill in time

// USB playback source. spk_usb_push() is fed from the audio OUT endpoint; the
// elastic buffer between them absorbs host-vs-PIO clock drift.
void      spk_usb_enable(bool on);
void      spk_usb_push(const int16_t *pcm, size_t n);
void      spk_usb_reset(void);
size_t    spk_usb_level(void);
uint32_t  spk_usb_overruns(void);
uint32_t  spk_usb_underruns(void);
