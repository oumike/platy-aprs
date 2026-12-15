// Bring-up in the order M5GFX's Panel_DSI does it (LDO, DSI bus, DBI IO, DPI
// panel, the panel's init lists, MADCTL and COLMOD, then the video stream),
// with its timings, for the ST7123 and ILI9881C. The ST7121 is brought up as
// M5's M5Tab5-Keyboard-UserDemo does: its timings, SWRESET first, 5 ms after
// each command, and no MADCTL or COLMOD. From monster-cyberspace
// (hal/tab5/panel_tab5.cpp, touch_tab5.cpp).
#include "board_pins.h"
#if defined(DEVICE_TAB5)
#include "tab5_panel.h"

#include <Arduino.h>
#include <string.h>
#define LGFX_USE_V1
#include <LovyanGFX.hpp>

#include "esp_cache.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_commands.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "tab5_panel_init.h"

namespace {

using tab5::panel::init::InitList;

enum class Kind : uint8_t { St7123, St7121, Ili9881c };

const char *kindName(Kind k) {
    switch (k) {
        case Kind::St7121: return "ST7121";
        case Kind::Ili9881c: return "ILI9881C";
        default: return "ST7123";
    }
}

constexpr int kDsiLanes = 2, kDsiLdoChan = 3, kDsiLdoMv = 2500;
constexpr int kBacklightPin = 22;
constexpr uint32_t kBacklightHz = 5000;
constexpr uint8_t kBacklightBits = 12;
constexpr uint32_t kBacklightMax = (1u << kBacklightBits) - 1;
constexpr uint8_t kStTouchAddr = 0x55, kGt911Addr = 0x14, kGt911AddrAlt = 0x5D;
constexpr int kTouchInt = 23;

// ---- Touch --------------------------------------------------------------------
// The ST7123/ST7121's own controller at 0x55 (M5GFX's Touch_ST7123): the info
// read first, MAX_TOUCHES before each report, and every slot read (a short
// read leaves the report latched). Or a GT911 beside the ILI9881C.

constexpr uint16_t kRegFwVersion = 0x0000, kRegMaxTouches = 0x0009, kRegAdvInfo = 0x0010,
                   kRegReport = 0x0014;
constexpr uint8_t kAdvWithCoord = 0x08;
constexpr int kMaxPoints = 10, kReportBytes = 7;

bool s_st = false;
uint8_t s_gtAddr = 0;

bool reg16Read(uint8_t addr, uint16_t reg, uint8_t *buf, size_t n) {
    const uint8_t r[2] = {(uint8_t)(reg >> 8), (uint8_t)reg};
    return lgfx::i2c::transactionWriteRead(TAB5_I2C_PORT, addr, r, 2, buf, n, I2C_FREQ).has_value();
}

bool reg16Write(uint8_t addr, uint16_t reg, uint8_t v) {
    const uint8_t b[3] = {(uint8_t)(reg >> 8), (uint8_t)reg, v};
    return lgfx::i2c::transactionWrite(TAB5_I2C_PORT, addr, b, 3, I2C_FREQ).has_value();
}

bool acks(uint8_t addr) {
    uint8_t b;
    return lgfx::i2c::transactionRead(TAB5_I2C_PORT, addr, &b, 1, I2C_FREQ).has_value();
}

Kind touchDetect() {
    pinMode(kTouchInt, INPUT);
    for (int i = 0; i < 60; ++i) {
        uint8_t fw = 0;
        if (reg16Read(kStTouchAddr, kRegFwVersion, &fw, 1)) {
            if (fw == 1 || fw == 3) {
                s_st = true;
                Serial.printf("[tab5] ST touch FW %u\n", fw);
                return fw == 1 ? Kind::St7121 : Kind::St7123;
            }
        } else if (acks(kGt911Addr) || acks(kGt911AddrAlt)) {
            s_gtAddr = acks(kGt911Addr) ? kGt911Addr : kGt911AddrAlt;
            return Kind::Ili9881c;
        }
        delay(10);
    }
    Serial.println("[tab5] touch not identified, assuming ST7123");
    s_st = acks(kStTouchAddr);
    return Kind::St7123;
}

bool stRead(int16_t &x, int16_t &y) {
    uint8_t adv = 0;
    if (!reg16Read(kStTouchAddr, kRegAdvInfo, &adv, 1) || !(adv & kAdvWithCoord)) return false;
    uint8_t m = 0;
    if (!reg16Read(kStTouchAddr, kRegMaxTouches, &m, 1) || !m) return false;
    if (m > kMaxPoints) m = kMaxPoints;
    uint8_t r[kMaxPoints * kReportBytes] = {};
    if (!reg16Read(kStTouchAddr, kRegReport, r, (size_t)m * kReportBytes)) return false;
    for (int i = 0; i < m; ++i) {
        const uint8_t *p = r + i * kReportBytes;
        if (!(p[0] & 0x80)) continue;
        x = (int16_t)((p[0] & 0x3F) << 8 | p[1]);
        y = (int16_t)(p[2] << 8 | p[3]);
        return true;
    }
    return false;
}

bool gtRead(int16_t &x, int16_t &y) {
    uint8_t st = 0;
    if (!s_gtAddr || !reg16Read(s_gtAddr, 0x814E, &st, 1) || !(st & 0x80)) return false;
    uint8_t p[4] = {};
    const bool down = (st & 0x0F) && reg16Read(s_gtAddr, 0x8150, p, 4);
    reg16Write(s_gtAddr, 0x814E, 0);
    if (!down) return false;
    x = (int16_t)(p[1] << 8 | p[0]);
    y = (int16_t)(p[3] << 8 | p[2]);
    return true;
}

// ---- Panel --------------------------------------------------------------------

struct Timing {
    uint32_t laneMbps, dpiMhz;
    uint16_t hsync, hbp, hfp, vsync, vbp, vfp;
    const InitList *lists;
    size_t listCount;
    bool m5Demo;   // the ST7121's bring-up from M5's Tab5 UserDemo
};

template <size_t N>
constexpr size_t count(const InitList (&)[N]) { return N; }

namespace init = tab5::panel::init;
constexpr Timing kSt7123 = {1040, 80, 2, 40, 40, 2, 8, 220, init::kSt7123, count(init::kSt7123), false};
constexpr Timing kSt7121 = {965, 70, 2, 40, 40, 20, 24, 200, init::kSt7121, count(init::kSt7121), true};
constexpr Timing kIli9881c = {1040, 80, 40, 140, 40, 4, 20, 20, init::kIli9881c, count(init::kIli9881c), false};

constexpr size_t kRowBytes = (size_t)TAB5_PANEL_W * 2;

esp_ldo_channel_handle_t s_ldo = nullptr;
esp_lcd_panel_handle_t s_handle = nullptr;
esp_lcd_panel_io_handle_t s_dbi = nullptr;
uint16_t *s_fb = nullptr;

bool fail(const char *stage) {
    Serial.printf("[tab5] panel %s failed\n", stage);
    return false;
}

bool send(uint8_t cmd, const uint8_t *data, size_t n) {
    return esp_lcd_panel_io_tx_param(s_dbi, cmd, n ? data : nullptr, n) == ESP_OK;
}

bool sendList(const uint8_t *p, uint32_t gapMs) {
    while (*p) {
        const uint8_t len = *p++;
        if (!send(p[0], p + 1, len - 1)) return false;
        if (gapMs) delay(gapMs);
        p += len;
    }
    return true;
}

bool panelBegin(Kind kind) {
    const Timing &t = kind == Kind::St7121 ? kSt7121 : kind == Kind::Ili9881c ? kIli9881c : kSt7123;
    ledcAttach(kBacklightPin, kBacklightHz, kBacklightBits);
    ledcWrite(kBacklightPin, 0);   // dark until the picture is up

    esp_ldo_channel_config_t ldoCfg = {};
    ldoCfg.chan_id = kDsiLdoChan;
    ldoCfg.voltage_mv = kDsiLdoMv;
    if (esp_ldo_acquire_channel(&ldoCfg, &s_ldo) != ESP_OK) return fail("LDO");

    esp_lcd_dsi_bus_handle_t bus = nullptr;
    esp_lcd_dsi_bus_config_t busCfg = {};
    busCfg.bus_id = 0;
    busCfg.num_data_lanes = kDsiLanes;
    busCfg.phy_clk_src = MIPI_DSI_PHY_CLK_SRC_DEFAULT;
    busCfg.lane_bit_rate_mbps = t.laneMbps;
    if (esp_lcd_new_dsi_bus(&busCfg, &bus) != ESP_OK) return fail("DSI bus");

    esp_lcd_dbi_io_config_t dbiCfg = {};
    dbiCfg.virtual_channel = 0;
    dbiCfg.lcd_cmd_bits = 8;
    dbiCfg.lcd_param_bits = 8;
    if (esp_lcd_new_panel_io_dbi(bus, &dbiCfg, &s_dbi) != ESP_OK) return fail("DBI IO");

    esp_lcd_dpi_panel_config_t dpiCfg = {};
    dpiCfg.virtual_channel = 0;
    dpiCfg.dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT;
    dpiCfg.dpi_clock_freq_mhz = t.dpiMhz;
    dpiCfg.pixel_format = LCD_COLOR_PIXEL_FORMAT_RGB565;
    dpiCfg.num_fbs = 1;
    dpiCfg.video_timing.h_size = TAB5_PANEL_W;
    dpiCfg.video_timing.v_size = TAB5_PANEL_H;
    dpiCfg.video_timing.hsync_pulse_width = t.hsync;
    dpiCfg.video_timing.hsync_back_porch = t.hbp;
    dpiCfg.video_timing.hsync_front_porch = t.hfp;
    dpiCfg.video_timing.vsync_pulse_width = t.vsync;
    dpiCfg.video_timing.vsync_back_porch = t.vbp;
    dpiCfg.video_timing.vsync_front_porch = t.vfp;
    dpiCfg.flags.use_dma2d = true;
    if (esp_lcd_new_panel_dpi(bus, &dpiCfg, &s_handle) != ESP_OK) return fail("DPI panel");

    if (t.m5Demo) {
        if (!send(LCD_CMD_SWRESET, nullptr, 0)) return fail("SWRESET");
        delay(120);
    }
    for (size_t i = 0; i < t.listCount; ++i) {
        if (!sendList(t.lists[i].cmds, t.m5Demo ? 5 : 0)) return fail("init list");
        if (t.lists[i].delayMs) delay(t.lists[i].delayMs);
    }
    const uint8_t madctl = 0x00, colmod = 0x55;
    if (!t.m5Demo && (!send(LCD_CMD_MADCTL, &madctl, 1) || !send(LCD_CMD_COLMOD, &colmod, 1)))
        return fail("MADCTL/COLMOD");
    if (esp_lcd_panel_init(s_handle) != ESP_OK) return fail("DPI init");

    void *buf = nullptr;
    if (esp_lcd_dpi_panel_get_frame_buffer(s_handle, 1, &buf) != ESP_OK || !buf) return fail("frame buffer");
    s_fb = static_cast<uint16_t *>(buf);
    memset(s_fb, 0, kRowBytes * TAB5_PANEL_H);
    tab5PanelFlush(0, TAB5_PANEL_H);
    Serial.printf("[tab5] %s up %dx%d\n", kindName(kind), TAB5_PANEL_W, TAB5_PANEL_H);
    return true;
}

}  // namespace

bool tab5PanelBegin() {
    const Kind kind = touchDetect();
    Serial.printf("[tab5] panel %s\n", kindName(kind));
    return panelBegin(kind);
}

uint16_t *tab5PanelFrame() { return s_fb; }

void tab5PanelFlush(int y0, int y1) {
    if (!s_fb) return;
    if (y0 < 0) y0 = 0;
    if (y1 > TAB5_PANEL_H) y1 = TAB5_PANEL_H;
    if (y1 <= y0) return;
    esp_cache_msync(reinterpret_cast<uint8_t *>(s_fb) + (size_t)y0 * kRowBytes, (size_t)(y1 - y0) * kRowBytes,
                    ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
}

void tab5PanelBacklight(uint8_t level) { ledcWrite(kBacklightPin, level * kBacklightMax / 255); }

bool tab5TouchRead(int16_t &x, int16_t &y) { return s_st ? stRead(x, y) : gtRead(x, y); }

#endif
