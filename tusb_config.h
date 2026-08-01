// tusb_config.h — TinyUSB config for the BENCO phone (CDC + HID composite).
#pragma once

#ifndef CFG_TUSB_MCU
#define CFG_TUSB_MCU          OPT_MCU_RP2040
#endif
#define CFG_TUSB_OS           OPT_OS_PICO
#define CFG_TUSB_RHPORT0_MODE (OPT_MODE_DEVICE | OPT_MODE_FULL_SPEED)

#define CFG_TUD_ENABLED       1
#ifndef CFG_TUD_MAX_SPEED
#define CFG_TUD_MAX_SPEED     OPT_MODE_FULL_SPEED
#endif

// Endpoint 0 size
#define CFG_TUD_ENDPOINT0_SIZE 64

// Enabled device classes
#define CFG_TUD_CDC           1
#define CFG_TUD_HID           1
#define CFG_TUD_MSC           0
#define CFG_TUD_MIDI          0
// Audio can be compiled out to bisect USB problems: -DBENCO_USB_AUDIO=0 builds
// the CDC+HID device exactly as it was before the mic endpoint existed.
#ifndef BENCO_USB_AUDIO
#define BENCO_USB_AUDIO       1
#endif
#define CFG_TUD_AUDIO         BENCO_USB_AUDIO
#define CFG_TUD_VENDOR        0

// CDC FIFO sizes
#define CFG_TUD_CDC_RX_BUFSIZE 256
#define CFG_TUD_CDC_TX_BUFSIZE 256

// HID buffer
#define CFG_TUD_HID_EP_BUFSIZE 16

//--------------------------------------------------------------------
// Audio: UAC2 mono microphone, 48 kHz / 16-bit.
//--------------------------------------------------------------------
#if BENCO_USB_AUDIO
// NOTE: TinyUSB's audio driver implements Audio Class *2.0* (the descriptor
// macro emits bcdADC 0x0200), not UAC1 as earlier notes assumed. UAC2 is
// driverless on Windows 10+, macOS and Linux, and works fine at full speed.
//
// The mic's own rate (see mic.h) is the audio rate, so nothing resamples. 16-bit
// is a straight >>8 from the ICS-43434's 24-bit words.
// Must track MIC_SAMPLE_RATE_HZ in mic.h -- the mic clock IS the audio clock.
#define CFG_TUD_AUDIO_FUNC_1_SAMPLE_RATE              16000
// Hand-rolled mono-in + mono-out block; usb_descriptors.c static-asserts that
// this matches the array it actually emits.
#define CFG_TUD_AUDIO_FUNC_1_DESC_LEN                 230
#define CFG_TUD_AUDIO_FUNC_1_N_AS_INT                 2      // capture + playback
#define CFG_TUD_AUDIO_FUNC_1_CTRL_BUF_SZ              64

#define CFG_TUD_AUDIO_ENABLE_EP_IN                    1
#define CFG_TUD_AUDIO_FUNC_1_N_BYTES_PER_SAMPLE_TX    2
#define CFG_TUD_AUDIO_FUNC_1_N_CHANNELS_TX            1

// One nominal frame of samples plus one spare slot -- the spare is what lets an
// ASYNCHRONOUS iso endpoint absorb the mic-vs-USB clock drift.
#define CFG_TUD_AUDIO_EP_SZ_IN         TUD_AUDIO_EP_SIZE(CFG_TUD_AUDIO_FUNC_1_SAMPLE_RATE, \
                                           CFG_TUD_AUDIO_FUNC_1_N_BYTES_PER_SAMPLE_TX,     \
                                           CFG_TUD_AUDIO_FUNC_1_N_CHANNELS_TX)
#define CFG_TUD_AUDIO_FUNC_1_EP_IN_SZ_MAX             CFG_TUD_AUDIO_EP_SZ_IN
#define CFG_TUD_AUDIO_FUNC_1_EP_IN_SW_BUF_SZ          CFG_TUD_AUDIO_EP_SZ_IN

// Playback: host -> earpiece. Same rate/format as capture; the endpoint is
// declared ADAPTIVE because we have no feedback endpoint, and spk.c's elastic
// buffer absorbs the host-vs-PIO clock mismatch.
#define CFG_TUD_AUDIO_ENABLE_EP_OUT                   1
#define CFG_TUD_AUDIO_FUNC_1_N_BYTES_PER_SAMPLE_RX    2
#define CFG_TUD_AUDIO_FUNC_1_N_CHANNELS_RX            1
#define CFG_TUD_AUDIO_EP_SZ_OUT        TUD_AUDIO_EP_SIZE(CFG_TUD_AUDIO_FUNC_1_SAMPLE_RATE, \
                                           CFG_TUD_AUDIO_FUNC_1_N_BYTES_PER_SAMPLE_RX,     \
                                           CFG_TUD_AUDIO_FUNC_1_N_CHANNELS_RX)
#define CFG_TUD_AUDIO_FUNC_1_EP_OUT_SZ_MAX            CFG_TUD_AUDIO_EP_SZ_OUT
#define CFG_TUD_AUDIO_FUNC_1_EP_OUT_SW_BUF_SZ         (CFG_TUD_AUDIO_EP_SZ_OUT * 2)
#endif // BENCO_USB_AUDIO
