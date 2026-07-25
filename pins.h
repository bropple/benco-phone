// pins.h — BENCO USB Rotary Phone, body board (RP2040-Plus / Pico)
// GPIO assignments taken directly from USB_Rotary_Phone / LV_PhoneBody sheet.
//
// CONFIRM-ON-BENCH items are marked (?). They don't affect the build, only
// runtime polarity / which pad a wire lands on.
#pragma once

// ---- Rotary dial (J5, on-board pull-ups R8/R9) ------------------------------
// Bench-confirmed polarity (differs per contact — see the flags at the bottom):
//   PULSE   idles HIGH, each impulse pulls it LOW  -> active-low  (N dips/digit)
//   OFFNORM idles LOW,  operating the dial drives it HIGH -> active-high
#define PIN_DIAL_PULSE     0   // GPIO0  : impulse contact  (active-low)
#define PIN_DIAL_OFFNORM   1   // GPIO1  : off-normal contact (active-high while dialing)

// ---- Hook switch (optical interrupter -> U7 buffer -> 3V3 logic) ------------
#define PIN_HOOK_SW        2   // GPIO2  : 3V3 logic from SN74LVC1G34 buffer
// Polarity (which level == off-hook) is set by HOOK_OFFHOOK_ACTIVE_HIGH below (?)

// ---- Status LED (LED1 + R1 270R) -------------------------------------------
#define PIN_STATUS_LED     3   // GPIO3  : (?) best guess — confirm which GPIO LED1 ties to.
                               //          If LED1 is a hard-wired power indicator, ignore this.

// ---- Bell ringer SPWM (through Si8640 isolator to the HV H-bridge) ----------
// GPIO4 = PWM slice 2 chan A, GPIO5 = PWM slice 2 chan B  -> same slice = phase-locked.
#define PIN_PWM_A          4   // GPIO4  : PWM2A -> IR2104(U20) IN, leg A
#define PIN_PWM_B          5   // GPIO5  : PWM2B -> IR2104(U21) IN, leg B
#define PIN_HV_EN          6   // GPIO6  : -> isolator -> HV boost enable (Q10/Q11)

// ---- I2S audio (PIO + DMA, wired next session) -----------------------------
#define PIN_I2S_BCLK      10   // GPIO10
#define PIN_I2S_LRCLK     11   // GPIO11 (must be BCLK+1 for the standard I2S PIO program)
#define PIN_I2S_DOUT      12   // GPIO12 : -> earpiece amp (MAX98357 DIN)
#define PIN_I2S_DIN       13   // GPIO13 : <- mic (ICS-43434 SD)

// ---- Runtime polarity knobs (set after first bench session) -----------------
#define HOOK_OFFHOOK_ACTIVE_HIGH   1   // (?) 1: GPIO2 high == handset lifted (off-hook)
// Dial contacts have OPPOSITE rest states on this hardware (bench-confirmed):
#define DIAL_PULSE_ACTIVE_LOW      1   // pulse idles HIGH; a pulse pulls GPIO0 LOW
#define DIAL_OFFNORM_ACTIVE_HIGH   1   // off-normal idles LOW; dialing drives GPIO1 HIGH
#define STATUS_LED_PRESENT         1   // set 0 if LED1 isn't on a GPIO
