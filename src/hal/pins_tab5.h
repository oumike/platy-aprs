#pragma once
// M5Stack Tab5 — ESP32-P4 (16 MB flash, 32 MB PSRAM), 5" 720x1280 MIPI-DSI
// panel with touch, ESP32-C6 over SDIO (Wi-Fi and Bluetooth through
// ESP-Hosted), BMI270 IMU, INA226 battery monitor, microSD. No LoRa radio and
// no GPS: Platy runs APRS-IS, a BLE KISS TNC or a KISS TNC over TCP.
// Sources: monster-cyberspace src/hal/tab5 (checked on hardware), M5GFX,
// M5Unified and LovyanGFX's lgfx_user/M5Tab5.hpp.
//
// The panel (ST7123, ST7121 or ILI9881C, told by the touch controller at
// boot), its touch and the backlight are driven directly (tab5_panel.cpp, from
// monster-cyberspace): LovyanGFX's M5Tab5 doesn't know the ST7121. Every part
// on the system I2C (expanders, touch, IMU, INA226) goes through lgfx::i2c on
// one port (tab5_io.cpp).

#define BOARD_NAME         "Tab5"
#define HAS_TOUCH          1
#define HAS_KEYBOARD       0
#define HAS_BUZZER         0
#define HAS_LORA           0
#define HAS_KISS_HOST      1    // KISS TNC over TCP (Direwolf, a network TNC) via Wi-Fi
#define HAS_ROTATION       1
#define HAS_AUTO_ROTATE    1    // BMI270
#define HAS_WAKE_BUTTON    0    // neither button is readable: double tap wakes
#define SD_USE_MMC         1

// The UI is drawn at 2x: LVGL sees 640x360 (or 360x640 in portrait).
#define TFT_PANEL_W        720
#define TFT_PANEL_H        1280
#define TFT_ROTATION       1    // landscape
#define DISPLAY_SCALE      2

// System I2C (LovyanGFX's port 1, as its M5Tab5).
#define TAB5_I2C_PORT      1
#define PIN_I2C_SDA        31
#define PIN_I2C_SCL        32
#define I2C_FREQ           400000
#define TAB5_EXP1_ADDR     0x43
#define TAB5_EXP2_ADDR     0x44
#define TAB5_EXP2_C6_POWER 0
#define TAB5_INA226_ADDR   0x41
#define TAB5_IMU_ADDR      0x68
#define TAB5_IMU_ADDR_ALT  0x69

// ESP32-C6 on SDIO (ESP-Hosted), powered by expander 0x44 bit 0.
#define PIN_C6_SDIO_CLK    12
#define PIN_C6_SDIO_CMD    13
#define PIN_C6_SDIO_D0     11
#define PIN_C6_SDIO_D1     10
#define PIN_C6_SDIO_D2     9
#define PIN_C6_SDIO_D3     8
#define PIN_C6_SDIO_RST    15

// microSD on SDMMC slot 0, 4-bit (pads powered by on-chip LDO 4).
#define PIN_SDMMC_CLK      43
#define PIN_SDMMC_CMD      44
#define PIN_SDMMC_D0       39
#define PIN_SDMMC_D1       40
#define PIN_SDMMC_D2       41
#define PIN_SDMMC_D3       42

// No GPS.
#define PIN_GPS_RX         -1
#define PIN_GPS_TX         -1
#define GPS_BAUD           9600
