#include "board_pins.h"
#if !HAS_EINK
#include "display.h"
#include "config/config.h"
#include "screen.h"
#include <Arduino.h>
#include <esp_heap_caps.h>
#define LGFX_USE_V1
#include <LovyanGFX.hpp>
#include <Wire.h>
#if defined(DEVICE_WIO_TRACKER_L2)
#include <lgfx/v1/panel/Panel_NV3031B.hpp>
#elif defined(DEVICE_MESH_DECK)
#include "mesh_deck_io.h"
#elif defined(DEVICE_CROWPANEL_50)
#include <lgfx/v1/platforms/esp32s3/Bus_RGB.hpp>
#include <lgfx/v1/platforms/esp32s3/Panel_RGB.hpp>
#elif defined(DEVICE_TANMATSU)
#include <lgfx/v1/platforms/esp32p4/Bus_DSI.hpp>
#include <lgfx/v1/platforms/esp32p4/Panel_DSI.hpp>
#include "tanmatsu_coproc.h"
#elif defined(DEVICE_TAB5)
#include "tab5_panel.h"
#elif defined(DEVICE_CARDPUTER_ZERO)
#include <lgfx/v1/platforms/framebuffer/Panel_fb.hpp>
#include <dirent.h>
#include <unistd.h>
#endif
#include <lvgl.h>

#ifndef TFT_OFFSET_X
#define TFT_OFFSET_X 0
#endif
#ifndef DISPLAY_SCALE
#define DISPLAY_SCALE 1   // LVGL draws at 1/DISPLAY_SCALE of the panel's pixels
#endif

namespace {

#if defined(DEVICE_WIO_TRACKER_L2)
// LP5814 4-channel I2C LED driver behind the panel (camillia-mt display.h).
class Light_LP5814 : public lgfx::ILight {
public:
    bool init(uint8_t brightness) override {
        bool ok = write(0x00, 0x01);            // chip enable
        ok = write(0x01, 0x01) && ok;           // max current 51 mA
        ok = write(0x02, 0x00) && ok;
        ok = write(0x04, 0x4E) && ok;           // dimming mode
        ok = write(0x05, 0xF0) && ok;           // manual mode
        for (uint8_t ch = 0; ch < 4; ch++) ok = write(0x14 + ch, 200) && ok;
        ok = write(0x02, 0x0F) && ok;           // enable all channels
        ok = write(0x0F, 0x55) && ok;           // latch
        delay(5);
        setBrightness(brightness);
        if (!ok) Serial.println("[display] LP5814 backlight not answering");
        return ok;
    }
    void setBrightness(uint8_t b) override {
        for (uint8_t ch = 0; ch < 4; ch++) write(0x18 + ch, b);
    }

private:
    static bool write(uint8_t reg, uint8_t v) {
        Wire.beginTransmission(LP5814_ADDR);
        Wire.write(reg);
        Wire.write(v);
        return Wire.endTransmission() == 0;
    }
};

class LGFX_Board : public lgfx::LGFX_Device {
    lgfx::Panel_NV3031B _panel;
    lgfx::Bus_SPI _bus;
    Light_LP5814 _light;
    lgfx::Touch_GT911 _touch;

public:
    // The backlight must be up before GT911 probing, and a NACK while probing
    // can wedge the I2C peripheral, so the bus is restarted afterwards.
    bool init_impl(bool use_reset, bool use_clear) override {
        _light.init(0);
        const bool ok = LGFX_Device::init_impl(use_reset, use_clear);
        Wire.end();
        Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL, I2C_FREQ);
        return ok;
    }

    LGFX_Board() {
        {
            auto cfg = _bus.config();
            cfg.spi_host = SPI3_HOST;
            cfg.spi_mode = 3;
            cfg.freq_write = 75000000;
            cfg.freq_read = 16000000;
            cfg.use_lock = true;
            cfg.dma_channel = SPI_DMA_CH_AUTO;
            cfg.pin_sclk = PIN_TFT_SCK;
            cfg.pin_mosi = -1;
            cfg.pin_miso = -1;
            cfg.pin_dc = -1;
            // Setting all four IO pins is what selects quad mode.
            cfg.pin_io0 = PIN_TFT_IO0;
            cfg.pin_io1 = PIN_TFT_IO1;
            cfg.pin_io2 = PIN_TFT_IO2;
            cfg.pin_io3 = PIN_TFT_IO3;
            _bus.config(cfg);
            _panel.setBus(&_bus);
        }
        {
            auto cfg = _panel.config();
            cfg.pin_cs = PIN_TFT_CS;
            cfg.pin_rst = -1;
            cfg.pin_busy = -1;
            cfg.panel_width = TFT_PANEL_W;
            cfg.panel_height = TFT_PANEL_H;
            cfg.memory_width = TFT_PANEL_W;
            cfg.memory_height = TFT_PANEL_H;
            cfg.offset_rotation = 1;
            cfg.dlen_16bit = false;
            cfg.bus_shared = false;
            cfg.invert = true;
            cfg.rgb_order = true;
            cfg.readable = false;
            _panel.config(cfg);
        }
        _panel.setLight(&_light);
        {
            auto cfg = _touch.config();
            cfg.x_min = 0;
            cfg.x_max = TFT_PANEL_W - 1;
            cfg.y_min = 0;
            cfg.y_max = TFT_PANEL_H - 1;
            cfg.pin_int = -1;
            cfg.pin_rst = -1;
            cfg.bus_shared = true;
            cfg.offset_rotation = TOUCH_OFFSET_ROT;
            cfg.i2c_port = 0;
            cfg.i2c_addr = TOUCH_ADDR;
            cfg.pin_sda = PIN_I2C_SDA;
            cfg.pin_scl = PIN_I2C_SCL;
            cfg.freq = I2C_FREQ;
            _touch.config(cfg);
            _panel.setTouch(&_touch);
        }
        setPanel(&_panel);
    }
};

#elif defined(DEVICE_MESH_DECK)

// ST7789 alone on SPI3, write-only. Touch is read over Wire in touchCb rather
// than by LovyanGFX (see mesh_deck_io.cpp).
class LGFX_Board : public lgfx::LGFX_Device {
    lgfx::Panel_ST7789 _panel;
    lgfx::Bus_SPI _bus;
    lgfx::Light_PWM _light;

public:
    LGFX_Board() {
        {
            auto cfg = _bus.config();
            cfg.spi_host = SPI3_HOST;
            cfg.spi_mode = 0;
            cfg.freq_write = 40000000;
            cfg.freq_read = 16000000;
            cfg.spi_3wire = false;
            cfg.use_lock = true;
            cfg.dma_channel = SPI_DMA_CH_AUTO;
            cfg.pin_sclk = PIN_TFT_SCK;
            cfg.pin_mosi = PIN_TFT_MOSI;
            cfg.pin_miso = -1;
            cfg.pin_dc = PIN_TFT_DC;
            _bus.config(cfg);
            _panel.setBus(&_bus);
        }
        {
            auto cfg = _panel.config();
            cfg.pin_cs = PIN_TFT_CS;
            cfg.pin_rst = PIN_TFT_RST;
            cfg.pin_busy = -1;
            cfg.panel_width = TFT_PANEL_W;
            cfg.panel_height = TFT_PANEL_H;
            cfg.invert = true;
            cfg.rgb_order = false;
            cfg.readable = false;
            cfg.bus_shared = false;
            _panel.config(cfg);
        }
        {
            auto cfg = _light.config();
            cfg.pin_bl = PIN_TFT_BL;
            cfg.invert = false;
            cfg.freq = 12000;
            cfg.pwm_channel = TFT_BL_PWM_CH;
            _light.config(cfg);
            _panel.setLight(&_light);
        }
        setPanel(&_panel);
    }
};

#elif defined(DEVICE_CROWPANEL_35)

// ILI9488 alone on SPI3, write-only; GT911 on its own I2C pins, read by
// LovyanGFX, which rotates touch along with the panel (camillia-mt display.h).
class LGFX_Board : public lgfx::LGFX_Device {
    lgfx::Panel_ILI9488 _panel;
    lgfx::Bus_SPI _bus;
    lgfx::Light_PWM _light;
    lgfx::Touch_GT911 _touch;

public:
    LGFX_Board() {
        {
            auto cfg = _bus.config();
            cfg.spi_host = SPI3_HOST;
            cfg.spi_mode = 0;
            cfg.freq_write = 40000000;
            cfg.freq_read = 16000000;
            cfg.spi_3wire = false;
            cfg.use_lock = true;
            cfg.dma_channel = SPI_DMA_CH_AUTO;
            cfg.pin_sclk = PIN_TFT_SCK;
            cfg.pin_mosi = PIN_TFT_MOSI;
            cfg.pin_miso = -1;
            cfg.pin_dc = PIN_TFT_DC;
            _bus.config(cfg);
            _panel.setBus(&_bus);
        }
        {
            auto cfg = _panel.config();
            cfg.pin_cs = PIN_TFT_CS;
            cfg.pin_rst = -1;
            cfg.pin_busy = -1;
            cfg.panel_width = TFT_PANEL_W;
            cfg.panel_height = TFT_PANEL_H;
            cfg.invert = true;
            cfg.rgb_order = false;
            cfg.readable = false;
            cfg.bus_shared = false;
            _panel.config(cfg);
        }
        {
            auto cfg = _light.config();
            cfg.pin_bl = PIN_TFT_BL;
            cfg.invert = false;
            cfg.freq = 44000;
            cfg.pwm_channel = TFT_BL_PWM_CH;
            _light.config(cfg);
            _panel.setLight(&_light);
        }
        {
            auto cfg = _touch.config();
            cfg.x_min = 0;
            cfg.x_max = TFT_PANEL_W - 1;
            cfg.y_min = 0;
            cfg.y_max = TFT_PANEL_H - 1;
            cfg.pin_int = PIN_TOUCH_INT;
            cfg.pin_rst = PIN_TOUCH_RST;
            cfg.bus_shared = false;
            cfg.offset_rotation = 0;
            cfg.i2c_port = 0;
            cfg.i2c_addr = TOUCH_ADDR;
            cfg.pin_sda = PIN_I2C_SDA;
            cfg.pin_scl = PIN_I2C_SCL;
            cfg.freq = I2C_FREQ;
            _touch.config(cfg);
            _panel.setTouch(&_touch);
        }
        setPanel(&_panel);
    }
};

#elif defined(DEVICE_CROWPANEL_50)

// The backlight and the GT911 reset belong to a PCA9557 (V1.0) or a board MCU
// (V1.1+); begin() works out which by who answers (camillia-mt
// crowpanel_50_display.h).
class CrowPanelCtl {
public:
    enum Kind : uint8_t { NONE, PCA9557, MCU };

    void begin() {
        Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL, I2C_FREQ);
        if (probe(CROWPANEL_IOEX_ADDR)) {
            _kind = PCA9557;
            // Levels first, then direction: backlight on, touch out of reset,
            // amplifier held off, as Elecrow starts it.
            _out = pinMask(CROWPANEL_IOEX_BL) | pinMask(CROWPANEL_IOEX_TP_RST) | pinMask(CROWPANEL_IOEX_AMP_SHUT);
            pcaWrite(0x01, _out);
            pcaWrite(0x03, (uint8_t)~(pinMask(CROWPANEL_IOEX_BL) | pinMask(CROWPANEL_IOEX_TP_RST) |
                                      pinMask(CROWPANEL_IOEX_AMP_MUTE) | pinMask(CROWPANEL_IOEX_AMP_SHUT)));
            Serial.println("[display] CrowPanel V1.0 (PCA9557)");
#if !CROWPANEL_50_HW_V10
            Serial.println("[display] V1.0 board: the radio needs a -DCROWPANEL_50_HW_V10=1 build");
#endif
        } else if (probe(CROWPANEL_MCU_ADDR)) {
            _kind = MCU;
            Serial.println("[display] CrowPanel V1.1+ (board MCU)");
        } else {
            Serial.println("[display] CrowPanel: no backlight controller at 0x18 or 0x30");
        }
    }

    // GT911 address strap: INT held low through the reset gives 0x5D. The MCU's
    // wake command is repeated until the GT911 answers, as Elecrow does.
    // Returns the address it answered at, 0 if none.
    uint8_t resetTouch() {
        if (_kind == NONE) return 0;
        for (int attempt = 0; attempt < 5; attempt++) {
            pinMode(PIN_TOUCH_INT, OUTPUT);
            digitalWrite(PIN_TOUCH_INT, LOW);
            if (_kind == PCA9557) {
                pcaSet(CROWPANEL_IOEX_TP_RST, false);
                delay(20);
                pcaSet(CROWPANEL_IOEX_TP_RST, true);
                delay(100);
            } else {
                mcuSend(CROWPANEL_MCU_TOUCH_ON);
                delay(120);
            }
            pinMode(PIN_TOUCH_INT, INPUT);
            delay(100);
            if (probe(0x5D)) return 0x5D;
            if (probe(0x14)) return 0x14;
        }
        Serial.println("[display] GT911 not answering: no touch");
        return 0;
    }

    // 0 is off. V1.0's backlight only switches; the MCU dims.
    void setBacklight(uint8_t level) {
        if (_kind == PCA9557) {
            pcaSet(CROWPANEL_IOEX_BL, level > 0);
        } else if (_kind == MCU) {
            const uint8_t span = CROWPANEL_MCU_BL_MIN - CROWPANEL_MCU_BL_MAX;
            const uint8_t cmd = level == 0 ? CROWPANEL_MCU_BL_OFF
                                           : (uint8_t)(CROWPANEL_MCU_BL_MIN - (uint32_t)(level - 1) * span / 254);
            if (cmd != _lastMcu && mcuSend(cmd)) _lastMcu = cmd;
        }
    }

private:
    static uint8_t pinMask(uint8_t pin) { return (uint8_t)(1u << pin); }
    static bool probe(uint8_t addr) {
        Wire.beginTransmission(addr);
        return Wire.endTransmission() == 0;
    }
    void pcaSet(uint8_t pin, bool high) {
        const uint8_t next = high ? (uint8_t)(_out | pinMask(pin)) : (uint8_t)(_out & ~pinMask(pin));
        if (next == _out) return;
        _out = next;
        pcaWrite(0x01, _out);
    }
    static void pcaWrite(uint8_t reg, uint8_t v) {
        Wire.beginTransmission(CROWPANEL_IOEX_ADDR);
        Wire.write(reg);
        Wire.write(v);
        Wire.endTransmission();
    }
    static bool mcuSend(uint8_t cmd) {
        Wire.beginTransmission(CROWPANEL_MCU_ADDR);
        Wire.write(cmd);
        return Wire.endTransmission() == 0;
    }
    Kind _kind = NONE;
    uint8_t _out = 0;
    int16_t _lastMcu = -1;
};

class Light_CrowPanel : public lgfx::ILight {
public:
    explicit Light_CrowPanel(CrowPanelCtl &ctl) : _ctl(ctl) {}
    bool init(uint8_t b) override {
        setBrightness(b);
        return true;
    }
    void setBrightness(uint8_t b) override { _ctl.setBacklight(b); }

private:
    CrowPanelCtl &_ctl;
};

// 800x480 RGB565 scanned out of a PSRAM framebuffer by the S3's LCD_CAM.
// Bus pins and timings are Elecrow's factory code, as camillia-mt and
// wadamesh run them.
class LGFX_Board : public lgfx::LGFX_Device {
    lgfx::Bus_RGB _bus;
    lgfx::Panel_RGB _panel;
    CrowPanelCtl _ctl;
    Light_CrowPanel _light{_ctl};
    lgfx::Touch_GT911 _touch;

public:
    bool init_impl(bool use_reset, bool use_clear) override {
        _ctl.begin();
        const uint8_t addr = _ctl.resetTouch();
        if (addr) {
            auto cfg = _touch.config();
            cfg.i2c_addr = addr;
            _touch.config(cfg);
        }
        return LGFX_Device::init_impl(use_reset, use_clear);
    }

    LGFX_Board() {
        {
            auto cfg = _panel.config();
            cfg.memory_width = cfg.panel_width = TFT_PANEL_W;
            cfg.memory_height = cfg.panel_height = TFT_PANEL_H;
            cfg.offset_x = cfg.offset_y = 0;
            cfg.offset_rotation = 0;
            cfg.readable = true;
            _panel.config(cfg);
        }
        {
            auto cfg = _panel.config_detail();
            cfg.use_psram = 1;   // 750 KB
            _panel.config_detail(cfg);
        }
        {
            auto cfg = _bus.config();
            cfg.panel = &_panel;
            cfg.pin_d0 = GPIO_NUM_21;    // B0
            cfg.pin_d1 = GPIO_NUM_47;
            cfg.pin_d2 = GPIO_NUM_48;
            cfg.pin_d3 = GPIO_NUM_45;
            cfg.pin_d4 = GPIO_NUM_38;
            cfg.pin_d5 = GPIO_NUM_9;     // G0
            cfg.pin_d6 = GPIO_NUM_10;
            cfg.pin_d7 = GPIO_NUM_11;
            cfg.pin_d8 = GPIO_NUM_12;
            cfg.pin_d9 = GPIO_NUM_13;
            cfg.pin_d10 = GPIO_NUM_14;
            cfg.pin_d11 = GPIO_NUM_7;    // R0
            cfg.pin_d12 = GPIO_NUM_17;
            cfg.pin_d13 = GPIO_NUM_18;
            cfg.pin_d14 = GPIO_NUM_3;
            cfg.pin_d15 = GPIO_NUM_46;
            cfg.pin_henable = GPIO_NUM_42;
            cfg.pin_vsync = GPIO_NUM_41;
            cfg.pin_hsync = GPIO_NUM_40;
            cfg.pin_pclk = GPIO_NUM_39;
            cfg.freq_write = CROWPANEL_PCLK_HZ;
            cfg.hsync_polarity = 0;
            cfg.hsync_front_porch = 8;
            cfg.hsync_pulse_width = 4;
            cfg.hsync_back_porch = 8;
            cfg.vsync_polarity = 0;
            cfg.vsync_front_porch = 8;
            cfg.vsync_pulse_width = 4;
            cfg.vsync_back_porch = 8;
            cfg.pclk_idle_high = 1;   // 0 darkens single-pixel detail
            _bus.config(cfg);
        }
        _panel.setBus(&_bus);
        _panel.setLight(&_light);
        {
            auto cfg = _touch.config();
            cfg.x_min = 0;
            cfg.x_max = TFT_PANEL_W - 1;
            cfg.y_min = 0;
            cfg.y_max = TFT_PANEL_H - 1;
            cfg.pin_int = -1;   // polled; INT is only the address strap
            cfg.pin_rst = -1;   // on the board controller
            cfg.bus_shared = true;
            cfg.offset_rotation = 0;
            cfg.i2c_port = 0;
            cfg.i2c_addr = TOUCH_ADDR;
            cfg.pin_sda = PIN_I2C_SDA;
            cfg.pin_scl = PIN_I2C_SCL;
            cfg.freq = I2C_FREQ;
            _touch.config(cfg);
            _panel.setTouch(&_touch);
        }
        setPanel(&_panel);
    }
};

#elif defined(DEVICE_TANMATSU)
// ST7701 480x800 over 2-lane MIPI-DSI (camillia-mt tanmatsu_display.h). The
// init sequence is Nicolai Electronics' (mipi-dsi-abstraction,
// dsi_panel_nicolaielectronics_st7701.c, MIT). The backlight is a coprocessor
// register, not a P4 PWM pin.
class Panel_TanmatsuST7701 : public lgfx::Panel_DSI {
protected:
    const uint8_t *getInitParams(size_t listno) const override {
        // Bank 0/1 setup through the D0 power register, which wants 100 ms.
        static constexpr uint8_t list0[] = {
            6, 0xFF, 0x77, 0x01, 0x00, 0x00, 0x00,
            1, 0x13,
            2, 0xEF, 0x08,
            6, 0xFF, 0x77, 0x01, 0x00, 0x00, 0x10,
            3, 0xC0, 0x63, 0x00,
            3, 0xC1, 0x10, 0x02,
            3, 0xC2, 0x37, 0x08,
            2, 0xCC, 0x38,
            17, 0xB0, 0x40, 0xC9, 0x90, 0x0D, 0x0F, 0x04, 0x00, 0x07,
                      0x07, 0x1C, 0x04, 0x52, 0x0F, 0xDF, 0x26, 0xCF,
            17, 0xB1, 0x40, 0xC9, 0xCF, 0x0C, 0x90, 0x04, 0x00, 0x07,
                      0x08, 0x1B, 0x06, 0x55, 0x13, 0x62, 0xE7, 0xCF,
            6, 0xFF, 0x77, 0x01, 0x00, 0x00, 0x11,
            2, 0xB0, 0x5D,
            2, 0xB1, 0x2D,
            2, 0xB2, 0x07,
            2, 0xB3, 0x80,
            2, 0xB5, 0x08,
            2, 0xB7, 0x85,
            2, 0xB8, 0x20,
            2, 0xB9, 0x10,
            2, 0xC1, 0x78,
            2, 0xC2, 0x78,
            2, 0xD0, 0x88,
            0,
        };
        // GIP timing, then back to bank 0 and out of sleep.
        static constexpr uint8_t list1[] = {
            4, 0xE0, 0x00, 0x19, 0x02,
            12, 0xE1, 0x05, 0xA0, 0x07, 0xA0, 0x04, 0xA0, 0x06, 0xA0,
                      0x00, 0x44, 0x44,
            14, 0xE2, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                      0x00, 0x00, 0x00, 0x00, 0x00,
            5, 0xE3, 0x00, 0x00, 0x33, 0x33,
            3, 0xE4, 0x44, 0x44,
            17, 0xE5, 0x0D, 0x31, 0xC8, 0xAF, 0x0F, 0x33, 0xC8, 0xAF,
                      0x09, 0x2D, 0xC8, 0xAF, 0x0B, 0x2F, 0xC8, 0xAF,
            5, 0xE6, 0x00, 0x00, 0x33, 0x33,
            3, 0xE7, 0x44, 0x44,
            17, 0xE8, 0x0C, 0x30, 0xC8, 0xAF, 0x0E, 0x32, 0xC8, 0xAF,
                      0x08, 0x2C, 0xC8, 0xAF, 0x0A, 0x2E, 0xC8, 0xAF,
            8, 0xEB, 0x02, 0x00, 0xE4, 0xE4, 0x44, 0x00, 0x40,
            3, 0xEC, 0x3C, 0x00,
            17, 0xED, 0xAB, 0x89, 0x76, 0x54, 0x01, 0xFF, 0xFF, 0xFF,
                      0xFF, 0xFF, 0xFF, 0x10, 0x45, 0x67, 0x98, 0xBA,
            6, 0xFF, 0x77, 0x01, 0x00, 0x00, 0x00,
            1, CMD_SLPOUT,
            0,
        };
        static constexpr uint8_t list2[] = {
            1, CMD_DISPON,
            0,
        };
        switch (listno) {
            case 0: return list0;
            case 1: return list1;
            case 2: return list2;
            default: return nullptr;
        }
    }

    size_t getInitDelay(size_t listno) const override {
        switch (listno) {
            case 0: return 100;
            case 1: return 120;
            default: return 0;
        }
    }
};

class Light_TanmatsuCoproc : public lgfx::ILight {
public:
    bool init(uint8_t brightness) override {
        setBrightness(brightness);
        return true;
    }

    void setBrightness(uint8_t brightness) override {
        tanmatsuCoprocSetDisplayBacklight(toDuty(brightness));
    }

private:
    // The panel looks fully lit from about 28% PWM duty, so a straight 0-255
    // pass-through left most of the brightness range looking identical. The
    // 5%..100% UI range (duty 13..255) is spread over 6%..28% duty instead, the
    // band wadamesh found to be visible step by step on this panel. Levels
    // below 5% (pre-sleep dim) scale down proportionally and never reach 0
    // unless asked for 0.
    static uint8_t toDuty(uint8_t level) {
        constexpr uint32_t kInLow = 13, kInHigh = 255;    // 5% and 100%
        constexpr uint32_t kOutLow = 15, kOutHigh = 71;   // 6% and 28% of 255
        if (level == 0) return 0;
        if (level < kInLow) {
            const uint32_t v = (uint32_t)level * kOutLow / kInLow;
            return (uint8_t)(v ? v : 1);
        }
        return (uint8_t)(kOutLow + ((uint32_t)level - kInLow) * (kOutHigh - kOutLow)
                                       / (kInHigh - kInLow));
    }
};

class LGFX_Board : public lgfx::LGFX_Device {
public:
    LGFX_Board() {
        {
            auto cfg = _bus.config();
            cfg.bus_id = 0;
            cfg.lane_num = TANMATSU_DSI_LANES;
            cfg.lane_mbps = TANMATSU_DSI_LANE_MBPS;
            cfg.ldo_chan_id = TANMATSU_DSI_LDO_CHAN;
            cfg.ldo_voltage_mv = TANMATSU_DSI_LDO_MV;
            _bus.config(cfg);
        }
        {
            auto cfg = _panel.config();
            cfg.memory_width = TFT_PANEL_W;
            cfg.memory_height = TFT_PANEL_H;
            cfg.panel_width = TFT_PANEL_W;
            cfg.panel_height = TFT_PANEL_H;
            cfg.readable = true;
            cfg.rgb_order = true;
            cfg.bus_shared = false;
            cfg.offset_x = 0;
            cfg.offset_y = 0;
            cfg.offset_rotation = 0;
            cfg.pin_cs = -1;
            // Reset is pulsed by init_impl() below, with ST7701 timing.
            cfg.pin_rst = -1;
            _panel.config(cfg);
            _panel.setBus(&_bus);

            auto detail = _panel.config_detail();
            detail.dpi_freq_mhz = TANMATSU_DSI_DPI_MHZ;
            detail.hsync_back_porch = TANMATSU_DSI_HBP;
            detail.hsync_pulse_width = TANMATSU_DSI_HSYNC;
            detail.hsync_front_porch = TANMATSU_DSI_HFP;
            detail.vsync_back_porch = TANMATSU_DSI_VBP;
            detail.vsync_pulse_width = TANMATSU_DSI_VSYNC;
            detail.vsync_front_porch = TANMATSU_DSI_VFP;
            _panel.config_detail(detail);
        }
        _panel.setLight(&_light);
        setPanel(&_panel);
    }

    bool init_impl(bool use_reset, bool use_clear) override {
        tanmatsuCoprocBegin();
        pinMode(PIN_TFT_RST, OUTPUT);
        digitalWrite(PIN_TFT_RST, LOW);
        delay(10);
        digitalWrite(PIN_TFT_RST, HIGH);
        delay(120);
        return lgfx::LGFX_Device::init_impl(use_reset, use_clear);
    }

private:
    lgfx::Bus_DSI _bus;
    Panel_TanmatsuST7701 _panel;
    Light_TanmatsuCoproc _light;
};

#elif defined(DEVICE_TAB5)
// The panel's DPI frame buffer written directly (tab5_panel.cpp), with
// LovyanGFX's calls and its rotations, so the rest of this file and the tilt
// mapping (tab5_io.cpp) are as for the other boards. Frame (x, y) at rotation r
// is native (nx, ny): r0 (x, y), r1 (W-1-y, x), r2 (W-1-x, H-1-y), r3 (y, H-1-x).
class LGFX_Board {
public:
    bool init() { return tab5PanelBegin(); }
    void setRotation(uint8_t r) { _rot = r & 3; }
    int32_t width() const { return (_rot & 1) ? TAB5_PANEL_H : TAB5_PANEL_W; }
    int32_t height() const { return (_rot & 1) ? TAB5_PANEL_W : TAB5_PANEL_H; }
    void setBrightness(uint8_t b) { tab5PanelBacklight(b); }
    void fillScreen(uint16_t) {
        uint16_t *fb = tab5PanelFrame();
        if (!fb) return;
        memset(fb, 0, (size_t)TAB5_PANEL_W * TAB5_PANEL_H * 2);
        tab5PanelFlush(0, TAB5_PANEL_H);
    }
    void pushImage(int32_t x, int32_t y, int32_t w, int32_t h, const lgfx::rgb565_t *data) {
        uint16_t *fb = tab5PanelFrame();
        if (!fb || w <= 0 || h <= 0) return;
        const uint16_t *src = reinterpret_cast<const uint16_t *>(data);
        constexpr int W = TAB5_PANEL_W;
        const ptrdiff_t step = _rot == 0 ? 1 : _rot == 1 ? W : _rot == 2 ? -1 : -W;
        for (int32_t j = 0; j < h; ++j) {
            const int32_t fy = y + j;
            uint16_t *d = fb + native(x, fy);
            const uint16_t *s = src + (size_t)j * w;
            if (step == 1) {
                memcpy(d, s, (size_t)w * 2);
            } else {
                for (int32_t i = 0; i < w; ++i, d += step) *d = s[i];
            }
        }
        // The native rows the rectangle covers.
        const int32_t a = row(x, y), b = row(x + w - 1, y + h - 1);
        tab5PanelFlush(a < b ? a : b, (a < b ? b : a) + 1);
    }
    int getTouch(lgfx::touch_point_t *tp, int) {
        int16_t nx, ny;
        if (!tab5TouchRead(nx, ny)) return 0;
        constexpr int W = TAB5_PANEL_W, H = TAB5_PANEL_H;
        switch (_rot) {
            case 1: tp->x = ny; tp->y = W - 1 - nx; break;
            case 2: tp->x = W - 1 - nx; tp->y = H - 1 - ny; break;
            case 3: tp->x = H - 1 - ny; tp->y = nx; break;
            default: tp->x = nx; tp->y = ny; break;
        }
        return 1;
    }

private:
    uint8_t _rot = 0;
    size_t native(int32_t fx, int32_t fy) const {
        constexpr int W = TAB5_PANEL_W, H = TAB5_PANEL_H;
        switch (_rot) {
            case 1: return (size_t)fx * W + (W - 1 - fy);
            case 2: return (size_t)(H - 1 - fy) * W + (W - 1 - fx);
            case 3: return (size_t)(H - 1 - fx) * W + fy;
            default: return (size_t)fy * W + fx;
        }
    }
    int32_t row(int32_t fx, int32_t fy) const {
        return (int32_t)(native(fx, fy) / TAB5_PANEL_W);
    }
};

#elif defined(DEVICE_CARDPUTER_ZERO)
// The kernel drives the ST7789 (panel-mipi-dbi) as a 320x170 RGB565
// framebuffer; the backlight is its backlight class device. From camillia-mt
// (hal/cardputer_zero_display.h).

class Light_LinuxBacklight : public lgfx::ILight {
public:
    bool init(uint8_t brightness) override {
        DIR *d = opendir("/sys/class/backlight");
        if (!d) return false;
        while (struct dirent *e = readdir(d)) {
            if (e->d_name[0] == '.') continue;
            snprintf(_path, sizeof(_path), "/sys/class/backlight/%s/brightness", e->d_name);
            char maxPath[300];
            snprintf(maxPath, sizeof(maxPath), "/sys/class/backlight/%s/max_brightness", e->d_name);
            if (FILE *f = fopen(maxPath, "r")) {
                if (fscanf(f, "%d", &_max) != 1) _max = 0;
                fclose(f);
            }
            break;
        }
        closedir(d);
        if (_max <= 0) {
            _path[0] = '\0';
            return false;
        }
        setBrightness(brightness);
        return true;
    }
    void setBrightness(uint8_t brightness) override {
        if (!_path[0]) return;
        // Never fully dark from a non-zero level on a backlight with few steps.
        const int v = (brightness * _max + 254) / 255;
        if (FILE *f = fopen(_path, "w")) {
            fprintf(f, "%d\n", v);
            fclose(f);
        }
    }

private:
    char _path[280] = {0};
    int _max = 0;
};

// Panel_fb (LovyanGFX 1.2.x) gets RGB565 wrong both ways; run it as
// rgb565_nonswapped, the framebuffer's own format, and store fills as they are.
class Panel_CzeroFb : public lgfx::Panel_fb {
public:
    lgfx::color_depth_t setColorDepth(lgfx::color_depth_t) override {
        _write_depth = _read_depth = lgfx::color_depth_t::rgb565_nonswapped;
        _write_bits = _read_bits = 16;
        return _write_depth;
    }
    void drawPixelPreclipped(uint_fast16_t x, uint_fast16_t y, uint32_t rawcolor) override {
        writeFillRectPreclipped(x, y, 1, 1, rawcolor);
    }
    void writeFillRectPreclipped(uint_fast16_t x, uint_fast16_t y, uint_fast16_t w, uint_fast16_t h,
                                 uint32_t rawcolor) override {
        if (!_fbp) return;
        const uint_fast8_t r = _internal_rotation;
        if (r) {
            if ((1u << r) & 0b10010110) y = _height - (y + h);
            if (r & 2) x = _width - (x + w);
            if (r & 1) {
                std::swap(x, y);
                std::swap(w, h);
            }
        }
        const uint16_t c = (uint16_t)rawcolor;
        const size_t stride = _fix_info.line_length;
        for (uint_fast16_t row = 0; row < h; ++row) {
            uint16_t *p = (uint16_t *)(_fbp + (y + row) * stride) + x;
            for (uint_fast16_t col = 0; col < w; ++col) p[col] = c;
        }
    }
};

class LGFX_Board : public lgfx::LGFX_Device {
    Panel_CzeroFb _fb;
    Light_LinuxBacklight _light;

public:
    LGFX_Board() {
        auto cfg = _fb.config();
        cfg.panel_width = cfg.memory_width = TFT_PANEL_W;
        cfg.panel_height = cfg.memory_height = TFT_PANEL_H;
        _fb.config(cfg);
        _fb.setDeviceName(access(LINUX_FB_DEVICE, F_OK) == 0 ? LINUX_FB_DEVICE : "/dev/fb0");
        _fb.setLight(&_light);
        setPanel(&_fb);
    }
};

#else  // ST7789 (ST7796 on the Pager) on a shared SPI bus with PWM backlight (M9, T-Deck, Pager)

class LGFX_Board : public lgfx::LGFX_Device {
#if defined(DEVICE_TLORA_PAGER)
    lgfx::Panel_ST7796 _panel;
#else
    lgfx::Panel_ST7789 _panel;
#endif
    lgfx::Bus_SPI _bus;
    lgfx::Light_PWM _light;
#if HAS_TOUCH
    lgfx::Touch_GT911 _touch;
#endif

public:
    LGFX_Board() {
        {
            auto cfg = _bus.config();
            cfg.spi_host = SPI2_HOST;
            cfg.spi_mode = 0;
            cfg.freq_write = 40000000;
            cfg.freq_read = 1000000;
            cfg.spi_3wire = false;
            cfg.use_lock = true;
            cfg.dma_channel = SPI_DMA_CH_AUTO;
            cfg.pin_sclk = PIN_SPI_SCK;
            cfg.pin_mosi = PIN_SPI_MOSI;
            cfg.pin_miso = PIN_SPI_MISO;
            cfg.pin_dc = PIN_TFT_DC;
            _bus.config(cfg);
            _panel.setBus(&_bus);
        }
        {
            auto cfg = _panel.config();
            cfg.pin_cs = PIN_TFT_CS;
            cfg.pin_rst = PIN_TFT_RST;
            cfg.pin_busy = -1;
            cfg.panel_width = TFT_PANEL_W;
            cfg.panel_height = TFT_PANEL_H;
            cfg.offset_x = TFT_OFFSET_X;
            cfg.offset_y = 0;
            cfg.invert = true;
            cfg.rgb_order = false;
            cfg.readable = true;
#if defined(DEVICE_TDECK)
            cfg.dummy_read_pixel = 16;
            cfg.end_read_delay_us = 8;
#endif
            cfg.bus_shared = true;   // SD card + radio share this bus
            _panel.config(cfg);
        }
        {
            auto cfg = _light.config();
            cfg.pin_bl = PIN_TFT_BL;
#if defined(DEVICE_M9)
            cfg.invert = true;   // PNP: LOW = on
#else
            cfg.invert = false;
#endif
            cfg.freq = 12000;
            cfg.pwm_channel = TFT_BL_PWM_CH;
            _light.config(cfg);
            _panel.setLight(&_light);
        }
#if HAS_TOUCH
        {
            auto cfg = _touch.config();
            cfg.x_min = 0;
            cfg.x_max = TFT_PANEL_W - 1;
            cfg.y_min = 0;
            cfg.y_max = TFT_PANEL_H - 1;
            cfg.pin_int = PIN_TOUCH_INT;
            cfg.bus_shared = true;
            cfg.offset_rotation = 0;
            cfg.i2c_port = 0;
            cfg.i2c_addr = TOUCH_ADDR;
            cfg.pin_sda = PIN_I2C_SDA;
            cfg.pin_scl = PIN_I2C_SCL;
            cfg.freq = I2C_FREQ;
            _touch.config(cfg);
            _panel.setTouch(&_touch);
        }
#endif
        setPanel(&_panel);
    }
};

#endif

LGFX_Board lcd;
lv_display_t *s_disp = nullptr;

// Panel rotation for an Orientation; TFT_ROTATION is the board's landscape.
uint8_t panelRotation(uint8_t o) {
    static const uint8_t add[] = {0, 2, 1, 3};
    return (TFT_ROTATION + (HAS_ROTATION ? add[o & 3] : 0)) & 3;
}

constexpr int kBufLines = 30;

#if DISPLAY_SCALE > 1
uint16_t *s_scaled = nullptr;   // one flushed area at DISPLAY_SCALE, in PSRAM
#endif

void flushCb(lv_display_t *disp, const lv_area_t *area, uint8_t *px) {
    const int32_t w = lv_area_get_width(area);
    const int32_t h = lv_area_get_height(area);
#if DISPLAY_SCALE > 1
    // Each LVGL pixel becomes a DISPLAY_SCALE square; pushImage rotates it.
    constexpr int S = DISPLAY_SCALE;
    const uint16_t *src = reinterpret_cast<const uint16_t *>(px);
    const int32_t sw = w * S;
    for (int32_t y = 0; y < h; ++y) {
        uint16_t *row = s_scaled + (size_t)y * S * sw;
        for (int32_t x = 0; x < w; ++x) {
            const uint16_t c = src[y * w + x];
            for (int k = 0; k < S; ++k) row[x * S + k] = c;
        }
        for (int k = 1; k < S; ++k) memcpy(row + (size_t)k * sw, row, sw * sizeof(uint16_t));
    }
    lcd.pushImage(area->x1 * S, area->y1 * S, sw, h * S, reinterpret_cast<const lgfx::rgb565_t *>(s_scaled));
#elif defined(DEVICE_TANMATSU) || defined(DEVICE_CARDPUTER_ZERO)
    // DSI panels and the kernel framebuffer: pushImage applies the rotation there.
    lcd.pushImage(area->x1, area->y1, w, h, reinterpret_cast<const lgfx::rgb565_t *>(px));
#else
    lcd.startWrite();
    lcd.setAddrWindow(area->x1, area->y1, w, h);
    lcd.writePixels(reinterpret_cast<uint16_t *>(px), w * h, true);
    lcd.endWrite();
#endif
    lv_display_flush_ready(disp);
}

uint32_t tickCb() { return millis(); }

#if HAS_TOUCH
lv_indev_t *s_touch = nullptr;
uint32_t s_nextTouchMs = 0;
lv_point_t s_lastPt = {0, 0};
bool s_lastPressed = false;

bool readTouch(lv_point_t &pt) {
#if defined(DEVICE_MESH_DECK)
    // Native portrait -> rotation 3 landscape.
    int16_t x, y;
    if (!meshDeckReadTouch(x, y)) return false;
    pt = {(int32_t)(TFT_PANEL_H - 1 - y), (int32_t)x};
    return true;
#else
    lgfx::touch_point_t tp;
    if (lcd.getTouch(&tp, 1) <= 0) return false;
    pt = {tp.x / DISPLAY_SCALE, tp.y / DISPLAY_SCALE};
    return true;
#endif
}

// Double tap on the screensaver wakes the screen: two short taps close
// together in time and place, so a brush from a pocket or sleeve doesn't.
// It fires on the second release, so neither tap reaches the UI. A board with
// no wake button (HAS_WAKE_BUTTON 0) takes it on a dark screen as well.
constexpr uint32_t kTapMaxMs = 300;      // finger down at most this long
constexpr uint32_t kTapGapMs = 400;      // release to the next press
constexpr int32_t kTapSlopPx = 40;       // the two taps this close
struct {
    bool down;
    uint32_t downMs, upMs;
    lv_point_t downPt, firstPt;
    bool haveFirst;
} s_dt;

void saverDoubleTap(uint32_t now) {
    lv_point_t pt;
    const bool pressed = readTouch(pt);
    if (pressed && !s_dt.down) {
        s_dt.down = true;
        s_dt.downMs = now;
        s_dt.downPt = pt;
        if (s_dt.haveFirst && now - s_dt.upMs > kTapGapMs) s_dt.haveFirst = false;
    } else if (!pressed && s_dt.down) {
        s_dt.down = false;
        if (now - s_dt.downMs > kTapMaxMs) {
            s_dt.haveFirst = false;
            return;
        }
        if (s_dt.haveFirst && LV_ABS(s_dt.downPt.x - s_dt.firstPt.x) <= kTapSlopPx &&
            LV_ABS(s_dt.downPt.y - s_dt.firstPt.y) <= kTapSlopPx) {
            s_dt.haveFirst = false;
            screenTryWake("double tap");
            return;
        }
        s_dt.haveFirst = true;
        s_dt.firstPt = s_dt.downPt;
        s_dt.upMs = now;
    }
}

void touchCb(lv_indev_t *, lv_indev_data_t *data) {
    // GT911 polling over I2C is slow; 25 ms is plenty for UI work.
    // Touch never reaches the UI while locked (camillia-mt's policy: the panel
    // reacts to pockets and sleeves). Only the double-tap wake is watched: on
    // the screensaver, and on a dark panel where there is no wake button.
    const uint32_t now = millis();
    if (screenAsleep()) {
        const bool watch = screenState() == ScreenState::Saver || !HAS_WAKE_BUTTON;
        if (watch && (int32_t)(now - s_nextTouchMs) >= 0) {
            s_nextTouchMs = now + 25;
            saverDoubleTap(now);
        } else if (!watch) {
            s_dt = {};
        }
        s_lastPressed = false;
        data->point = s_lastPt;
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    s_dt = {};
    if ((int32_t)(now - s_nextTouchMs) >= 0) {
        s_nextTouchMs = now + 25;
        s_lastPressed = readTouch(s_lastPt);
    }
    if (s_lastPressed) screenNoteActivity();
    data->point = s_lastPt;
    data->state = s_lastPressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}
#endif

void logCb(lv_log_level_t level, const char *buf) {
    (void)level;
    Serial.print(buf);
}

}  // namespace

void displayBegin() {
    lcd.init();
    lcd.setRotation(panelRotation((uint8_t)g_config.orientation));
    lcd.setBrightness(160);
    lcd.fillScreen(TFT_BLACK);

    lv_init();
    lv_tick_set_cb(tickCb);
    lv_log_register_print_cb(logCb);

    const int w = lcd.width() / DISPLAY_SCALE;
    const int h = lcd.height() / DISPLAY_SCALE;
    // One buffer: flushCb is done with it before it returns, so a second one
    // would never be drawn into. Sized for the longer side, so a later rotation
    // still fits; fewer lines if internal RAM is short.
    const size_t line = (size_t)(w > h ? w : h) * sizeof(uint16_t);
    size_t bytes = 0;
    void *buf = nullptr;
    for (int lines = kBufLines; !buf && lines > 0; lines /= 2) {
        bytes = line * lines;
        buf = heap_caps_malloc(bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    }
    while (!buf) {   // nothing to draw with: say so rather than crash inside LVGL
        Serial.println("[display] no internal RAM for a draw buffer");
        delay(5000);
    }
#if DISPLAY_SCALE > 1
    s_scaled = (uint16_t *)heap_caps_malloc(bytes * DISPLAY_SCALE * DISPLAY_SCALE, MALLOC_CAP_SPIRAM);
    while (!s_scaled) {
        Serial.println("[display] no PSRAM for the scaled buffer");
        delay(5000);
    }
#endif

    lv_display_t *disp = lv_display_create(w, h);
    s_disp = disp;
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(disp, flushCb);
    lv_display_set_buffers(disp, buf, nullptr, bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
#if HAS_TOUCH
    s_touch = lv_indev_create();
    lv_indev_set_type(s_touch, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(s_touch, touchCb);
#endif
    Serial.printf("[display] %dx%d, LVGL %d.%d.%d\n", w, h, LVGL_VERSION_MAJOR,
                  LVGL_VERSION_MINOR, LVGL_VERSION_PATCH);
}

#if defined(DEVICE_TAB5)
// The backlight only: the ST7123 is TDDI, and in SLPIN its touch stops
// scanning, so a double tap could no longer wake it (monster-cyberspace).
static uint8_t s_brightness = 160;
static bool s_asleep = false;
void displaySetBrightness(uint8_t level) {
    s_brightness = level;
    if (!s_asleep) lcd.setBrightness(level);
}
void displaySleep(bool sleep) {
    s_asleep = sleep;
    lcd.setBrightness(sleep ? 0 : s_brightness);
}
#else
void displaySetBrightness(uint8_t level) { lcd.setBrightness(level); }

void displaySleep(bool sleep) {
    if (sleep) lcd.sleep();
    else lcd.wakeup();
}
#endif

void displayLoop() { lv_timer_handler(); }

bool displayCanRotate() { return HAS_ROTATION; }

void displaySetOrientation(uint8_t o) {
    lcd.setRotation(panelRotation(o));
    lcd.fillScreen(TFT_BLACK);
    lv_display_set_resolution(s_disp, lcd.width() / DISPLAY_SCALE, lcd.height() / DISPLAY_SCALE);
    Serial.printf("[display] orientation %u: %dx%d\n", o, lcd.width() / DISPLAY_SCALE,
                  lcd.height() / DISPLAY_SCALE);
}

void displayScreenChanged() {}
#endif
