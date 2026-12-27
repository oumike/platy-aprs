#pragma once
// Attaky Mesh Deck 1.0 — ESP32-S3-WROOM-1U-N16R8, 2.0" ST7789 240x320 on its
// own SPI bus, FT6636 touch, AW9523 expander (d-pad, touch reset, RGB LED),
// Ra-01SH SX1262 (LoRa Junior; or the LoRa Pager / Pager 1W E22, see below),
// ATGM336H GPS, MAX17048 fuel gauge, 48-key keyboard module (two AW9523
// matrices). No SD slot or buzzer unless a LoRa Pager is fitted.
// Source: camillia-mt src/hal/hw_mesh_deck.h (pins hardware-verified there).

#define BOARD_NAME         "Mesh Deck"
#define HAS_TOUCH          1
#define HAS_KEYBOARD       1    // keyboard module: no on-screen keyboard
#define HAS_BUZZER         1    // Pager only: audio.cpp asks meshDeckPagerPresent()
#define HAS_SD_CARD        1    // Pager only: sd_card.cpp asks meshDeckPagerPresent()
#define HAS_NOTIFY_LED     1    // RGB LEDs: front (0x59 P10-12) and each keyboard half
#define LORA_CHIP_SX1262   1
#define SD_USE_MMC         0

// ST7789 on SPI3 (the radio owns the Arduino SPI object on SPI2). Write-only.
#define PIN_TFT_SCK        11
#define PIN_TFT_MOSI       13
#define PIN_TFT_CS         45
#define PIN_TFT_DC         12
#define PIN_TFT_RST        10
#define PIN_TFT_BL         14   // active HIGH
#define TFT_PANEL_W        240
#define TFT_PANEL_H        320
#define TFT_ROTATION       3    // panel is mounted 180 degrees from the usual landscape
#define TFT_BL_PWM_CH      7

// LoRa radio (Ra-01SH on the Junior, E22 on a Pager) on its own SPI pins.
#define PIN_LORA_SCK       5
#define PIN_LORA_MISO      7
#define PIN_LORA_MOSI      6
#define PIN_LORA_CS        8
#define PIN_LORA_RST       9
#define PIN_LORA_DIO1      21
#define PIN_LORA_BUSY      16
#define LORA_TCXO_V        0.0f   // plain crystal: DIO3 must not power a TCXO

// LoRa Pager / Pager 1W expansion: swaps the Ra-01SH for an EByte E22
// (E22-900M22S, or E22-900M30S with an external PA on the 1W), both TCXO
// SX1262s on the same SPI pins. One build covers all three: setup() calls
// meshDeckPagerProbe() (hal/mesh_deck_pager.cpp) before sdBegin() to look for
// the TCXO, as camillia-mt's meshDeckProbePager(). The 1W's PA gain is in
// util/lora_power.h.
#define MD_PAGER_TCXO_V    1.8f
#define MD_PAGER_RXEN      15     // E22 RXEN, high = receive; TXEN is DIO2
#define MD_PAGER_SD_CS     39     // Pager microSD on the radio's SPI bus

// sd_card.cpp's names for the Pager's slot. Only touched when a Pager was found.
// The card and the radio share the SPI object with no lock, so both must only be
// used from the main loop (as now: the map's tile task only fetches and decodes).
#define PIN_SD_CS          MD_PAGER_SD_CS
#define PIN_SPI_SCK        PIN_LORA_SCK
#define PIN_SPI_MISO       PIN_LORA_MISO
#define PIN_SPI_MOSI       PIN_LORA_MOSI
#define PIN_BUZZER         40     // Pager piezo
#define MD_PAGER_MOTOR_BIT (1u << 4)   // Pager vibration motor: expander 0x59 P14, high = on

// Main I2C: touch, AW9523 expanders, fuel gauge.
#define PIN_I2C_SDA        2
#define PIN_I2C_SCL        1
#define I2C_FREQ           100000
#define TOUCH_ADDR         0x38   // FT6636, polled (its INT is on an expander)
#define MD_EXPANDER_ADDR   0x59   // AW9523: buttons on port 0, touch reset P13, LED P10-P12
#define FUEL_GAUGE_ADDR    0x36   // MAX17048
#define MD_KB_LEFT_ADDR    0x5A   // keyboard module, left half
#define MD_KB_RIGHT_ADDR   0x5B   // keyboard module, right half

// D-pad bits on expander port 0, active LOW.
#define MD_BTN_DOWN        0
#define MD_BTN_LEFT        1
#define MD_BTN_SELECT      2
#define MD_BTN_RIGHT       3
#define MD_BTN_UP          4
#define MD_BTN_R2          6    // top-right shoulder: screen button (tap off, hold wake)
// P07 (power) is not bound: a ~2 s hold there cuts power in hardware.

// BOOT button, a real GPIO (not the expander): also a screen button.
#define PIN_BOOT_BTN       38

// ATGM336H GPS (host-side RX/TX), always powered by the frame.
#define PIN_GPS_RX         17
#define PIN_GPS_TX         18
#define GPS_BAUD           9600
