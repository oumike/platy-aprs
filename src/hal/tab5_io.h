#pragma once
#include <stdint.h>

// M5Stack Tab5 bring-up beside the panel: the system I2C (through lgfx::i2c,
// which LovyanGFX's M5Tab5 panel and touch use too), the ESP32-C6 (ESP-Hosted),
// the INA226 battery monitor, the BMI270 accelerometer and the full-reset
// restart. DEVICE_TAB5 only.

// Early boot: the bus, the C6 power-cycled with its SDIO pins handed to
// ESP-Hosted, and the IMU.
void tab5Begin();
// ESP-Hosted up (Wi-Fi held, so nothing tears it down), then its Bluetooth
// HCI. False when the C6 doesn't answer.
bool tab5HostedBleBegin();
// The 2S pack in mV, 0 without one (the plain Tab5 runs from USB).
uint16_t tab5BatteryMv();
// Which way up the screen is, from gravity: an Orientation value, or -1 when
// the tablet lies flat or there's no reading.
int tab5ImuOrientation();
