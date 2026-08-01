// spk.h — MAX98357A earpiece output over the shared full-duplex I2S bus.
#pragma once
#include <stdbool.h>
#include <stdint.h>

// Frames per TX DMA block. Matches the mic side so both directions run on the
// same 2 ms cadence.
#define SPK_BLOCK_FRAMES  32u

#include <stddef.h>
typedef enum { SPK_SILENT = 0, SPK_TONE, SPK_USB } spk_src_t;

// Playback voicing. The receiver is small and tinny, so WARM is the default:
// a gentle treble roll-off, not a brick wall, so music is still listenable.
//   FLAT  no filtering
//   WARM  single-pole low-pass at 3 kHz
//   PHONE 300 Hz - 3400 Hz, matching the capture band-pass
typedef enum { SPK_VOICE_FLAT = 0, SPK_VOICE_WARM, SPK_VOICE_PHONE } spk_voice_t;
void        spk_set_voice(spk_voice_t v);
spk_voice_t spk_voice(void);
const char *spk_voice_name(void);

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
