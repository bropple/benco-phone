// usb_descriptors.c — composite CDC + HID descriptors for the BENCO phone.
#include "tusb.h"
#include "trace.h"
#include "usb_audio.h"

// HID report IDs (both top-level collections share one HID interface)
enum { REPORT_ID_KEYBOARD = 1, REPORT_ID_TELEPHONY = 2 };

//--------------------------------------------------------------------+
// Device descriptor
//--------------------------------------------------------------------+
// 0xCafe VID is the TinyUSB test ID; swap for a real allocation before release.
#define USB_VID  0xCafe
#define USB_PID  0xBE11   // "BEll" :)
#define USB_BCD  0x0200

tusb_desc_device_t const desc_device = {
    .bLength            = sizeof(tusb_desc_device_t),
    .bDescriptorType    = TUSB_DESC_DEVICE,
    .bcdUSB             = USB_BCD,
    .bDeviceClass       = TUSB_CLASS_MISC,        // IAD: composite
    .bDeviceSubClass    = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol    = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0    = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor           = USB_VID,
    .idProduct          = USB_PID,
    .bcdDevice          = 0x0100,
    .iManufacturer      = 0x01,
    .iProduct           = 0x02,
    .iSerialNumber      = 0x03,
    .bNumConfigurations = 0x01,
};

uint8_t const *tud_descriptor_device_cb(void) { return (uint8_t const *)&desc_device; }

//--------------------------------------------------------------------+
// HID report descriptor: keyboard (dial digits) + telephony hook switch
//--------------------------------------------------------------------+
uint8_t const desc_hid_report[] = {
    TUD_HID_REPORT_DESC_KEYBOARD( HID_REPORT_ID(REPORT_ID_KEYBOARD) ),

    // ---- Telephony hook switch (experimental; some softphones want tuning) --
    0x05, 0x0B,                    // Usage Page (Telephony)
    0x09, 0x05,                    // Usage (Headset)
    0xA1, 0x01,                    //  Collection (Application)
    0x85, REPORT_ID_TELEPHONY,     //   Report ID
    0x05, 0x0B,                    //   Usage Page (Telephony)
    0x09, 0x20,                    //   Usage (Hook Switch)
    0x15, 0x00,                    //   Logical Min (0)
    0x25, 0x01,                    //   Logical Max (1)
    0x75, 0x01,                    //   Report Size (1)
    0x95, 0x01,                    //   Report Count (1)
    0x81, 0x02,                    //   Input (Data,Var,Abs)  bit0 = off-hook
    0x75, 0x07,                    //   Report Size (7)
    0x95, 0x01,                    //   Report Count (1)
    0x81, 0x03,                    //   Input (Const)         padding
    0xC0                           //  End Collection
};

uint8_t const *tud_hid_descriptor_report_cb(uint8_t instance) {
    (void)instance;
    return desc_hid_report;
}

//--------------------------------------------------------------------+
// Configuration descriptor (CDC = 2 itf, HID = 1 itf)
//--------------------------------------------------------------------+
// The audio function spans TWO interfaces (AudioControl + AudioStreaming) and
// covers them with its own IAD, so both numbers must be reserved here.
enum {
    ITF_NUM_CDC = 0, ITF_NUM_CDC_DATA,
    ITF_NUM_HID,
#if BENCO_USB_AUDIO
    ITF_NUM_AUDIO_CTL, ITF_NUM_AUDIO_IN, ITF_NUM_AUDIO_OUT,
#endif
    ITF_NUM_TOTAL
};

#define EPNUM_CDC_NOTIF  0x81
#define EPNUM_CDC_OUT    0x02
#define EPNUM_CDC_IN     0x82
#define EPNUM_HID_IN     0x83
// EPNUM_AUDIO_IN / EPNUM_AUDIO_OUT come from usb_audio.h

#define ITF_TOTAL_NOAUDIO   3
#define CONFIG_LEN_NOAUDIO  (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN + TUD_HID_DESC_LEN)

#define CDC_HID_DESCRIPTORS \
    /* CDC: command/debug serial. notif EP, then bulk data pair. */              \
    TUD_CDC_DESCRIPTOR(ITF_NUM_CDC, 4, EPNUM_CDC_NOTIF, 8,                       \
                       EPNUM_CDC_OUT, EPNUM_CDC_IN, 64),                         \
    /* HID: dial keypad + telephony hook. 10 ms poll. */                         \
    TUD_HID_DESCRIPTOR(ITF_NUM_HID, 5, HID_ITF_PROTOCOL_NONE,                    \
                       sizeof(desc_hid_report), EPNUM_HID_IN,                    \
                       CFG_TUD_HID_EP_BUFSIZE, 10)

// Fallback set with the audio function hidden. Served when g_usb_safe_mode is
// set, i.e. after a watchdog reboot, so a hang in the audio path still leaves a
// device we can enumerate and interrogate over CDC.
static uint8_t const desc_cfg_noaudio[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_TOTAL_NOAUDIO, 0, CONFIG_LEN_NOAUDIO, 0x00, 100),
    CDC_HID_DESCRIPTORS,
};
TU_VERIFY_STATIC(sizeof(desc_cfg_noaudio) == CONFIG_LEN_NOAUDIO,
                 "no-audio config descriptor length mismatch");

#if BENCO_USB_AUDIO

// ---- UAC2 audio function: mono in + mono out -------------------------------
// Hand-rolled rather than using TUD_AUDIO_MIC_ONE_CH_DESCRIPTOR, which is input
// only. TinyUSB's headset macro lives in its example (not the library) and drags
// in multi-format support and an interrupt endpoint we don't want.
//
// Topology, one clock source shared by both directions because a single PIO
// state machine clocks the mic and the earpiece together:
//
//        Clock Source (4)
//   IN : Input Term 1 (mic)  -> Feature Unit 2 -> Output Term 3 (USB streaming)
//   OUT: Input Term 5 (USB)  -> Feature Unit 6 -> Output Term 7 (headphones)
//
// IN is ASYNCHRONOUS (we free-run and shed drift). OUT is ADAPTIVE: we cannot
// send explicit feedback without a feedback endpoint, so we tell the host we
// adapt and absorb the mismatch in spk.c's elastic buffer.
#define AUDIO_CTL_TOTAL_LEN  (TUD_AUDIO_DESC_CLK_SRC_LEN                         \
                            + 2 * (TUD_AUDIO_DESC_INPUT_TERM_LEN                 \
                                 + TUD_AUDIO_DESC_OUTPUT_TERM_LEN                \
                                 + TUD_AUDIO_DESC_FEATURE_UNIT_ONE_CHANNEL_LEN))

#define AUDIO_STREAM_LEN     (2 * TUD_AUDIO_DESC_STD_AS_INT_LEN                  \
                            + TUD_AUDIO_DESC_CS_AS_INT_LEN                       \
                            + TUD_AUDIO_DESC_TYPE_I_FORMAT_LEN                   \
                            + TUD_AUDIO_DESC_STD_AS_ISO_EP_LEN                   \
                            + TUD_AUDIO_DESC_CS_AS_ISO_EP_LEN)

#define BENCO_AUDIO_DESC_LEN (TUD_AUDIO_DESC_IAD_LEN + TUD_AUDIO_DESC_STD_AC_LEN \
                            + TUD_AUDIO_DESC_CS_AC_LEN + AUDIO_CTL_TOTAL_LEN     \
                            + 2 * AUDIO_STREAM_LEN)

#define CONFIG_LEN_FULL (CONFIG_LEN_NOAUDIO + BENCO_AUDIO_DESC_LEN)

// usb_audio.c hard-codes these to route set-interface requests; keep them honest.
TU_VERIFY_STATIC(ITF_NUM_AUDIO_CTL == ITF_AUDIO_CTL, "audio control itf number drifted");
TU_VERIFY_STATIC(ITF_NUM_AUDIO_IN  == ITF_AUDIO_IN,  "audio capture itf number drifted");
TU_VERIFY_STATIC(ITF_NUM_AUDIO_OUT == ITF_AUDIO_OUT, "audio playback itf number drifted");

static uint8_t const desc_cfg_full[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0, CONFIG_LEN_FULL, 0x00, 100),
    CDC_HID_DESCRIPTORS,

    /* IAD covering the three audio interfaces (control + 2 streaming) */
    TUD_AUDIO_DESC_IAD(ITF_NUM_AUDIO_CTL, 3, 0x00),
    /* Standard AC interface */
    TUD_AUDIO_DESC_STD_AC(ITF_NUM_AUDIO_CTL, 0x00, 6),
    /* Class-specific AC header. HEADSET: this function both records and plays. */
    TUD_AUDIO_DESC_CS_AC(0x0200, AUDIO_FUNC_HEADSET, AUDIO_CTL_TOTAL_LEN,
                         AUDIO_CS_AS_INTERFACE_CTRL_LATENCY_POS),
    /* Clock source, shared by both directions */
    TUD_AUDIO_DESC_CLK_SRC(0x04, AUDIO_CLOCK_SOURCE_ATT_INT_FIX_CLK,
                           (AUDIO_CTRL_R << AUDIO_CLOCK_SOURCE_CTRL_CLK_FRQ_POS), 0x01, 0x00),

    /* ---- capture path: mic -> host ---- */
    TUD_AUDIO_DESC_INPUT_TERM(0x01, AUDIO_TERM_TYPE_IN_GENERIC_MIC, 0x03, 0x04, 1,
                              AUDIO_CHANNEL_CONFIG_NON_PREDEFINED, 0x00,
                              AUDIO_CTRL_R << AUDIO_IN_TERM_CTRL_CONNECTOR_POS, 0x00),
    TUD_AUDIO_DESC_FEATURE_UNIT_ONE_CHANNEL(0x02, 0x01,
        AUDIO_CTRL_RW << AUDIO_FEATURE_UNIT_CTRL_MUTE_POS | AUDIO_CTRL_RW << AUDIO_FEATURE_UNIT_CTRL_VOLUME_POS,
        AUDIO_CTRL_RW << AUDIO_FEATURE_UNIT_CTRL_MUTE_POS | AUDIO_CTRL_RW << AUDIO_FEATURE_UNIT_CTRL_VOLUME_POS,
        0x00),
    TUD_AUDIO_DESC_OUTPUT_TERM(0x03, AUDIO_TERM_TYPE_USB_STREAMING, 0x01, 0x02, 0x04, 0x0000, 0x00),

    /* ---- playback path: host -> earpiece ---- */
    TUD_AUDIO_DESC_INPUT_TERM(0x05, AUDIO_TERM_TYPE_USB_STREAMING, 0x07, 0x04, 1,
                              AUDIO_CHANNEL_CONFIG_NON_PREDEFINED, 0x00, 0x0000, 0x00),
    TUD_AUDIO_DESC_FEATURE_UNIT_ONE_CHANNEL(0x06, 0x05,
        AUDIO_CTRL_RW << AUDIO_FEATURE_UNIT_CTRL_MUTE_POS | AUDIO_CTRL_RW << AUDIO_FEATURE_UNIT_CTRL_VOLUME_POS,
        AUDIO_CTRL_RW << AUDIO_FEATURE_UNIT_CTRL_MUTE_POS | AUDIO_CTRL_RW << AUDIO_FEATURE_UNIT_CTRL_VOLUME_POS,
        0x00),
    TUD_AUDIO_DESC_OUTPUT_TERM(0x07, AUDIO_TERM_TYPE_OUT_HEADPHONES, 0x05, 0x06, 0x04, 0x0000, 0x00),

    /* ---- AS interface: capture (alt 0 = idle, alt 1 = streaming) ---- */
    TUD_AUDIO_DESC_STD_AS_INT(ITF_NUM_AUDIO_IN, 0x00, 0x00, 0x00),
    TUD_AUDIO_DESC_STD_AS_INT(ITF_NUM_AUDIO_IN, 0x01, 0x01, 0x00),
    TUD_AUDIO_DESC_CS_AS_INT(0x03, AUDIO_CTRL_NONE, AUDIO_FORMAT_TYPE_I,
                             AUDIO_DATA_FORMAT_TYPE_I_PCM, 1,
                             AUDIO_CHANNEL_CONFIG_NON_PREDEFINED, 0x00),
    TUD_AUDIO_DESC_TYPE_I_FORMAT(CFG_TUD_AUDIO_FUNC_1_N_BYTES_PER_SAMPLE_TX, 16),
    TUD_AUDIO_DESC_STD_AS_ISO_EP(EPNUM_AUDIO_IN,
        (uint8_t)((uint8_t)TUSB_XFER_ISOCHRONOUS | (uint8_t)TUSB_ISO_EP_ATT_ASYNCHRONOUS | (uint8_t)TUSB_ISO_EP_ATT_DATA),
        CFG_TUD_AUDIO_EP_SZ_IN, 0x01),
    TUD_AUDIO_DESC_CS_AS_ISO_EP(AUDIO_CS_AS_ISO_DATA_EP_ATT_NON_MAX_PACKETS_OK, AUDIO_CTRL_NONE,
                                AUDIO_CS_AS_ISO_DATA_EP_LOCK_DELAY_UNIT_UNDEFINED, 0x0000),

    /* ---- AS interface: playback (alt 0 = idle, alt 1 = streaming) ---- */
    TUD_AUDIO_DESC_STD_AS_INT(ITF_NUM_AUDIO_OUT, 0x00, 0x00, 0x00),
    TUD_AUDIO_DESC_STD_AS_INT(ITF_NUM_AUDIO_OUT, 0x01, 0x01, 0x00),
    TUD_AUDIO_DESC_CS_AS_INT(0x05, AUDIO_CTRL_NONE, AUDIO_FORMAT_TYPE_I,
                             AUDIO_DATA_FORMAT_TYPE_I_PCM, 1,
                             AUDIO_CHANNEL_CONFIG_NON_PREDEFINED, 0x00),
    TUD_AUDIO_DESC_TYPE_I_FORMAT(CFG_TUD_AUDIO_FUNC_1_N_BYTES_PER_SAMPLE_RX, 16),
    TUD_AUDIO_DESC_STD_AS_ISO_EP(EPNUM_AUDIO_OUT,
        (uint8_t)((uint8_t)TUSB_XFER_ISOCHRONOUS | (uint8_t)TUSB_ISO_EP_ATT_ADAPTIVE | (uint8_t)TUSB_ISO_EP_ATT_DATA),
        CFG_TUD_AUDIO_EP_SZ_OUT, 0x01),
    TUD_AUDIO_DESC_CS_AS_ISO_EP(AUDIO_CS_AS_ISO_DATA_EP_ATT_NON_MAX_PACKETS_OK, AUDIO_CTRL_NONE,
                                AUDIO_CS_AS_ISO_DATA_EP_LOCK_DELAY_UNIT_UNDEFINED, 0x0000),
};
// A CONFIG_TOTAL_LEN that disagrees with the actual array is the classic cause of
// a device that enumerates as "unknown" with no other clue. Catch it at compile time.
TU_VERIFY_STATIC(sizeof(desc_cfg_full) == CONFIG_LEN_FULL,
                 "config descriptor length mismatch");
TU_VERIFY_STATIC(BENCO_AUDIO_DESC_LEN == CFG_TUD_AUDIO_FUNC_1_DESC_LEN,
                 "CFG_TUD_AUDIO_FUNC_1_DESC_LEN must match the audio descriptor block");
#endif

uint8_t const *tud_descriptor_configuration_cb(uint8_t index) {
    (void)index;
#if BENCO_USB_AUDIO
    if (!g_usb_safe_mode) return desc_cfg_full;
#endif
    return desc_cfg_noaudio;
}

//--------------------------------------------------------------------+
// String descriptors
//--------------------------------------------------------------------+
enum { STRID_LANGID = 0, STRID_MANUFACTURER, STRID_PRODUCT, STRID_SERIAL };

char const *string_desc_arr[] = {
    (const char[]){ 0x09, 0x04 },          // 0: English (0x0409)
    "BENCO",                                // 1: Manufacturer
    "BENCO USB Rotary Phone",               // 2: Product
    "BENCO-0001",                           // 3: Serial (override w/ chip id if desired)
    "BENCO Phone Control",                  // 4: CDC interface
    "BENCO Phone HID",                      // 5: HID interface
    "BENCO Handset Mic",                    // 6: Audio function
};

static uint16_t _desc_str[32];

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid) {
    (void)langid;
    size_t count;
    if (index == STRID_LANGID) {
        memcpy(&_desc_str[1], string_desc_arr[0], 2);
        count = 1;
    } else {
        if (index >= sizeof(string_desc_arr) / sizeof(string_desc_arr[0])) return NULL;
        const char *str = string_desc_arr[index];
        count = strlen(str);
        if (count > 31) count = 31;
        for (size_t i = 0; i < count; i++) _desc_str[1 + i] = str[i];
    }
    _desc_str[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * count + 2));
    return _desc_str;
}
