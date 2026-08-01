// usb_audio.h — UAC2 microphone: mic FIFO -> isochronous IN endpoint.
#pragma once
#include <stdbool.h>
#include <stdint.h>

// Digital gain applied between the mic's 24-bit samples and the 16-bit USB
// stream. Bench measurement: loud speech peaks near 14 %FS raw, so unity gain
// would deliver a usably-but-quietly scaled stream; 4x (~12 dB) puts speech
// peaks around half scale with headroom left before clipping.
// Audio isochronous IN endpoint. Shared with usb_descriptors.c so the EP_ABORT
// recovery in usb_audio.c can't drift out of sync with the descriptor.
#define EPNUM_AUDIO_IN          0x84
#define EPNUM_AUDIO_OUT         0x05

// Interface numbers of the audio function. usb_audio.c needs these to tell the
// capture and playback AS interfaces apart in the set-interface callback;
// usb_descriptors.c static-asserts that its enum agrees with them.
#define ITF_AUDIO_CTL           3
#define ITF_AUDIO_IN            4
#define ITF_AUDIO_OUT           5

#define USB_AUDIO_GAIN_MIN      1
#define USB_AUDIO_GAIN_MAX      64
#define USB_AUDIO_GAIN_DEFAULT  4

void     usb_audio_init(void);           // also starts mic capture
void     usb_audio_task(void);           // clears stale iso endpoints; call from main loop

bool     usb_audio_streaming(void);      // host has selected alt setting 1
bool     usb_audio_muted(void);          // host set the feature-unit mute
void     usb_audio_set_gain(int g);      // clamped to [MIN, MAX]
int      usb_audio_gain(void);

uint32_t usb_audio_frames(void);         // iso frames served since stream start
uint32_t usb_audio_underruns(void);      // frames zero-filled because the FIFO ran dry
uint32_t usb_audio_drift_drops(void);    // samples discarded to shed mic-vs-USB clock drift
uint32_t usb_audio_ep_recoveries(void);  // stale armed iso buffers cleared (see usb_audio.c)

// Playback (host -> earpiece)
bool     usb_audio_out_streaming(void);
bool     usb_audio_out_muted(void);
uint32_t usb_audio_out_frames(void);

// Capture voicing. The raw mic has a steeply rising noise floor toward Nyquist
// (sigma-delta shaping), so BAND_OFF is honest but harsh -- it is there for A/B,
// not for normal use.
//   BAND_OFF   raw full band, DC blocking only
//   BAND_WIDE  80 Hz - 8 kHz, natural voice with the worst hiss removed
//   BAND_PHONE 300 Hz - 3400 Hz, classic telephone band (default)
typedef enum { BAND_OFF = 0, BAND_WIDE, BAND_PHONE } band_mode_t;

void        usb_audio_set_band(band_mode_t m);
band_mode_t usb_audio_band(void);
const char *usb_audio_band_name(void);
int      usb_audio_volume_db(void);      // host feature-unit volume, whole dB
