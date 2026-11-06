#pragma once
// Tanmatsu CH32V203 coprocessor over I2C (Wire, 0x5F): keyboard matrix,
// backlights, LEDs, speaker amp, PMIC ADC and the ESP32-C6's power. Ported
// from camillia-mt; register map: nicolaielectronics/tanmatsu-coprocessor.
#include <stddef.h>
#include <stdint.h>

#define TANMATSU_KEYBOARD_BYTES 9

bool tanmatsuCoprocBegin();
bool tanmatsuCoprocRead(uint8_t reg, uint8_t *buf, size_t len);
bool tanmatsuCoprocWrite(uint8_t reg, const uint8_t *buf, size_t len);

bool tanmatsuCoprocReadKeys(uint8_t out[TANMATSU_KEYBOARD_BYTES]);
bool tanmatsuCoprocSetDisplayBacklight(uint8_t duty);

// Turns the ESP32-C6 off and back on into its application firmware. Needed at
// every P4 boot: a P4 reset leaves the C6's ESP-Hosted state out of step.
bool tanmatsuCoprocRadioPowerCycle();

// Battery voltage in mV from the PMIC ADC, 0 when unreadable.
uint16_t tanmatsuCoprocBatteryMv();

// Front RGB LEDs. The first call switches the coprocessor to manual LED mode,
// which turns off its own power/radio indicators.
bool tanmatsuCoprocSetLed(uint8_t index, uint8_t r, uint8_t g, uint8_t b);

bool tanmatsuCoprocSetAmplifier(bool on);

// ES8156 DAC at 0x08 on the same bus: 16-bit I2S slave with MCLK.
bool tanmatsuCodecBegin();
