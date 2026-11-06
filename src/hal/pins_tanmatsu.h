#pragma once
// Nicolai Electronics Tanmatsu — ESP32-P4 (16 MB flash, 32 MB PSRAM), ESP32-C6
// radio module, CH32V203 coprocessor. 480x800 ST7701 on two-lane MIPI-DSI,
// mounted sideways above a full keyboard. Source: camillia-mt
// src/hal/hw_tanmatsu.h (from badgeteam's badge-bsp, the coprocessor register
// map and Nicolai Electronics' mipi-dsi-abstraction).
//
// The SX1262 hangs off the C6, which runs the stock tanmatsu-radio firmware:
// Wi-Fi over ESP-Hosted SDIO and LoRa as RPC over ESP-Hosted custom data
// (tanmatsu_lora.cpp). Bluetooth would also come through the C6; this build
// has none, so there is no BLE TNC link. No GPS, no touch.
//
// The keyboard, both backlights, the LEDs, the speaker amp, the battery ADC and
// the C6's power all sit behind the coprocessor at 0x5F (tanmatsu_coproc.cpp).

#define BOARD_NAME         "Tanmatsu"
#define HAS_TOUCH          0
#define HAS_KEYBOARD       1
#define HAS_BUZZER         0    // ES8156 DAC + speaker instead (below)
#define HAS_BLE            0
#define HAS_NOTIFY_LED     1    // the front "message" LED
#define LORA_CHIP_TANMATSU 1
#define SD_USE_MMC         1

// Coprocessor I2C bus (also the ES8156 codec).
#define PIN_I2C_SDA        9
#define PIN_I2C_SCL        10
#define I2C_FREQ           400000

#define TANMATSU_COPROC_ADDR              0x5F
#define TANMATSU_REG_FW_VERSION              0
#define TANMATSU_REG_KEYBOARD                2   // 9 bytes of key bits
#define TANMATSU_REG_DISPLAY_BACKLIGHT      11
#define TANMATSU_REG_KEYBOARD_BACKLIGHT     12
#define TANMATSU_REG_LED_BRIGHTNESS         14   // global scale for all six LEDs
#define TANMATSU_REG_INPUT                  15
#define TANMATSU_REG_OUTPUT                 16
#define TANMATSU_REG_RADIO_CONTROL          17
#define TANMATSU_REG_PMIC_ADC_CONTROL      108
#define TANMATSU_REG_PMIC_ADC_VBAT         109   // 2 bytes, mV, little-endian
#define TANMATSU_REG_LED_DATA              127   // 6 LEDs x 3 bytes, G R B
#define TANMATSU_REG_LED_MODE              145   // bit 0: coprocessor drives LEDs 0-3

#define TANMATSU_LED_COUNT                   6
#define TANMATSU_LED_MESSAGE                 2
#define TANMATSU_OUTPUT_AMPLIFIER_BIT        0
#define TANMATSU_INPUT_POWER_BUTTON_BIT      2
#define TANMATSU_RADIO_DISABLED              0
#define TANMATSU_RADIO_APPLICATION           2

// ST7701 over MIPI-DSI; reset is a P4 GPIO, the backlight a coprocessor register.
#define TFT_PANEL_W        480
#define TFT_PANEL_H        800
#define TFT_ROTATION       1    // landscape, keyboard below (camillia-mt, on hardware)
#define PIN_TFT_RST        14
#define TANMATSU_DSI_LANES       2
#define TANMATSU_DSI_LANE_MBPS 500
#define TANMATSU_DSI_DPI_MHZ    30
#define TANMATSU_DSI_HSYNC      40
#define TANMATSU_DSI_HBP        40
#define TANMATSU_DSI_HFP        30
#define TANMATSU_DSI_VSYNC      16
#define TANMATSU_DSI_VBP        16
#define TANMATSU_DSI_VFP        16
#define TANMATSU_DSI_LDO_CHAN    3
#define TANMATSU_DSI_LDO_MV   2500

// ESP32-C6 on SDMMC slot 1 (ESP-Hosted). Its reset goes through the
// coprocessor, but hostedSetPins() wants a pin: GPIO50 is unconnected. The
// default (GPIO54) is not, it carries the C6's UART TX.
#define PIN_C6_SDIO_CLK    17
#define PIN_C6_SDIO_CMD    16
#define PIN_C6_SDIO_D0     18
#define PIN_C6_SDIO_D1     19
#define PIN_C6_SDIO_D2     20
#define PIN_C6_SDIO_D3     21
#define PIN_C6_SDIO_RST_DUMMY 50
// TX power ceiling: wadamesh found 22 dBm left the C6's radio not receiving.
#define LORA_MAX_POWER_DBM 20
#define LORA_TCXO_V        1.8f   // unused: the C6 firmware configures the TCXO

// microSD on SDMMC slot 0, 4-bit.
#define PIN_SDMMC_CLK      43
#define PIN_SDMMC_CMD      44
#define PIN_SDMMC_D0       39
#define PIN_SDMMC_D1       40
#define PIN_SDMMC_D2       41
#define PIN_SDMMC_D3       42

// ES8156 DAC on the coprocessor's bus; the amp is the coprocessor's OUTPUT bit 0.
#define HAS_I2S_AUDIO      1
#define HAS_ES8156         1
#define AUDIO_CODEC_ADDR   0x08
#define PIN_I2S_MCLK       30
#define PIN_I2S_BCK        29
#define PIN_I2S_WS         31
#define PIN_I2S_DOUT       28
#define AUDIO_AMP_SETTLE_MS 20
#define AUDIO_TONE_AMPLITUDE 7800.0f

// Volume down, the lower of the two side buttons (active low, also a boot
// strap): the screen button. The power button above it is left to the
// hardware, which cuts power when it is held.
#define PIN_BOOT_BTN       35

// No GPS.
#define PIN_GPS_RX         -1
#define PIN_GPS_TX         -1
#define GPS_BAUD           9600
