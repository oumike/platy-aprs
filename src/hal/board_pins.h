#pragma once
// Selects the pin map for the build target. Each map also defines the
// capability flags: BOARD_NAME, HAS_TOUCH, HAS_KEYBOARD, HAS_BUZZER (piezo),
// LORA_CHIP_LR1110 / LORA_CHIP_SX1262 / LORA_CHIP_TANMATSU, SD_USE_MMC, and optionally
// HAS_SD_CARD, HAS_BATTERY and HAS_WAKE_BUTTON (default 1), SD_USE_SOFT_SPI,
// HAS_I2S_AUDIO, HAS_ES8311, HAS_ES8156, HAS_LORA (default 1), HAS_BLE (default 1), HAS_KISS_HOST, HAS_KISS_SERIAL (default PLATY_LINUX), PLATY_LINUX (Linux builds), HAS_AUTO_ROTATE (IMU), HAS_SCREEN_TIMEOUT, HAS_SCREENSAVER and HAS_WIFI_SETTINGS (default 1), HAS_NOTIFY_LED, HAS_KB_BLINK, HAS_ROTATION and HAS_EINK (default 0).
#if defined(DEVICE_M9)
#include "pins_m9.h"
#elif defined(DEVICE_WIO_TRACKER_L2)
#include "pins_wio_l2.h"
#elif defined(DEVICE_TDECK)
#include "pins_tdeck.h"
#elif defined(DEVICE_MESH_DECK)
#include "pins_mesh_deck.h"
#elif defined(DEVICE_CROWPANEL_35)
#include "pins_crowpanel_35.h"
#elif defined(DEVICE_CROWPANEL_50)
#include "pins_crowpanel_50.h"
#elif defined(DEVICE_TLORA_PAGER)
#include "pins_tlora_pager.h"
#elif defined(DEVICE_TDECK_PRO)
#include "pins_tdeck_pro.h"
#elif defined(DEVICE_TANMATSU)
#include "pins_tanmatsu.h"
#elif defined(DEVICE_CARDPUTER_ZERO)
#include "pins_cardputer_zero.h"
#elif defined(DEVICE_TAB5)
#include "pins_tab5.h"
#else
#error "No board selected: define DEVICE_M9, DEVICE_WIO_TRACKER_L2, DEVICE_TDECK, DEVICE_MESH_DECK, DEVICE_CROWPANEL_35, DEVICE_CROWPANEL_50, DEVICE_TLORA_PAGER, DEVICE_TDECK_PRO, DEVICE_TANMATSU, DEVICE_CARDPUTER_ZERO or DEVICE_TAB5"
#endif
#ifndef HAS_SD_CARD
#define HAS_SD_CARD 1
#endif
#ifndef HAS_BATTERY
#define HAS_BATTERY 1
#endif
#ifndef HAS_WAKE_BUTTON
#define HAS_WAKE_BUTTON 1
#endif
#ifndef SD_USE_SOFT_SPI
#define SD_USE_SOFT_SPI 0
#endif
#ifndef HAS_KB_BLINK
#define HAS_KB_BLINK 0
#endif
#ifndef HAS_NOTIFY_LED
#define HAS_NOTIFY_LED 0
#endif
#ifndef HAS_I2S_AUDIO
#define HAS_I2S_AUDIO 0
#endif
#ifndef HAS_ES8311
#define HAS_ES8311 0
#endif
#ifndef HAS_ROTATION
#define HAS_ROTATION 0   // user-selectable screen orientation
#endif
#ifndef HAS_EINK
#define HAS_EINK 0       // 1-bit e-paper panel: monochrome UI, no animations
#endif
#ifndef HAS_ES8156
#define HAS_ES8156 0
#endif
#ifndef HAS_BLE
#define HAS_BLE 1        // Bluetooth KISS TNC link
#endif
#ifndef HAS_LORA
#define HAS_LORA 1       // a LoRa APRS radio
#endif
#ifndef HAS_KISS_HOST
#define HAS_KISS_HOST 0  // KISS TNC over TCP (and a serial port where HAS_KISS_SERIAL)
#endif
#ifndef HAS_AUTO_ROTATE
#define HAS_AUTO_ROTATE 0   // an accelerometer turns the screen (Orientation::Auto)
#endif
#ifndef HAS_SCREEN_TIMEOUT
#define HAS_SCREEN_TIMEOUT 1   // the screen turns off after g_config.screenOnSecs idle
#endif
#ifndef HAS_WIFI_SETTINGS
#define HAS_WIFI_SETTINGS 1   // Platy's own Wi-Fi setup (networks, setup AP) in Settings and the web config
#endif
#ifndef HAS_SCREENSAVER
#define HAS_SCREENSAVER 1   // at the timeout the screen can show the screensaver
#endif
#ifndef PLATY_LINUX
#define PLATY_LINUX 0
#endif
#ifndef HAS_KISS_SERIAL
#define HAS_KISS_SERIAL (HAS_KISS_HOST && PLATY_LINUX)   // a serial / USB KISS TNC
#endif
#ifndef WEB_PORT
#define WEB_PORT 80   // web config
#endif
#ifndef LORA_CHIP_TANMATSU
#define LORA_CHIP_TANMATSU 0
#endif
#ifndef LORA_CHIP_LR1110
#define LORA_CHIP_LR1110 0
#endif
