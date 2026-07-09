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
#define CFG_TUD_AUDIO         0   // UAC1 audio comes in a later revision
#define CFG_TUD_VENDOR        0

// CDC FIFO sizes
#define CFG_TUD_CDC_RX_BUFSIZE 256
#define CFG_TUD_CDC_TX_BUFSIZE 256

// HID buffer
#define CFG_TUD_HID_EP_BUFSIZE 16
