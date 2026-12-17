#pragma once
// M5Stack CardputerZero + Cap LoRa-1262 — a Raspberry Pi CM0 (aarch64) running
// Debian, built by linux/CMakeLists.txt rather than PlatformIO. The ST7789 is
// the kernel's 320x170 framebuffer, the keyboard its tca8418 evdev device, the
// battery its bq27220 power-supply node. Pin numbers are BCM line offsets on
// /dev/gpiochip0 (camillia-mt hal/hw_cardputer_zero.h, verified on hardware).

#define BOARD_NAME         "CardputerZero"
#define PLATY_LINUX        1
#define HAS_TOUCH          0
#define HAS_KEYBOARD       1
#define HAS_BUZZER         0
#define HAS_WAKE_BUTTON    0    // any key wakes the screen
#define LORA_CHIP_SX1262   1
#define SD_USE_MMC         0
// "SD card" files live in a directory on the system disk (linux/platy/sd_linux.cpp).
#define HAS_SD_CARD        1
#define HAS_BLE            1    // BlueZ (linux/platy/ble_kiss_linux.cpp)
#define HAS_KISS_HOST      1    // KISS over TCP (Direwolf, ...) or a serial TNC
#define HAS_SCREENSAVER    0
// The system blanks the screen (the launcher's Settings), so Platy has no timeout.
#define HAS_SCREEN_TIMEOUT 0
// The system sets up Wi-Fi (the launcher's Settings or the desktop), so Platy has no Wi-Fi screen.
#define HAS_WIFI_SETTINGS  0

// The host runs other services; the web config takes an unprivileged port.
#define WEB_PORT           8073

#define TFT_PANEL_W        320
#define TFT_PANEL_H        170
#define TFT_ROTATION       0

#define LINUX_FB_DEVICE    "/dev/fb_lcd"   // udev link; falls back to /dev/fb0
#define LINUX_LORA_SPI_DEV "/dev/spidev0.1"
#define LINUX_GPIO_CHIP    "/dev/gpiochip0"
#define LINUX_CAP_I2C_DEV  "/dev/i2c-1"
#define LINUX_CAP_IOE_ADDR 0x43
#define LINUX_CAP_POWER_LED "/sys/class/leds/ext_5v_out/brightness"
#define LINUX_GPS_TTY      "/dev/serial0"
#define LINUX_BATTERY      "/sys/class/power_supply/bq27220-0"

// SX1262 on the Cap: SPI and CS belong to spidev, so only control lines here.
#define PIN_LORA_SCK       -1
#define PIN_LORA_MISO      -1
#define PIN_LORA_MOSI      -1
#define PIN_LORA_CS        -1
#define PIN_LORA_DIO1      23
#define PIN_LORA_RST       26
#define PIN_LORA_BUSY      22
#define LORA_TCXO_V        3.0f

// L76K GPS on the Cap: UART 1 is LINUX_GPS_TTY (linux/app/serial_tty.cpp).
// Non-negative so gps.cpp opens it; the values are the Pi's RXD0/TXD0.
#define PIN_GPS_RX         15
#define PIN_GPS_TX         14
#define GPS_BAUD           115200
