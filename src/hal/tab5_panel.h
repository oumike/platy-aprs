#pragma once
#include <stddef.h>
#include <stdint.h>

// The Tab5's 720x1280 MIPI-DSI panel and its touch, driven directly (from
// monster-cyberspace's hal/tab5): which of the ST7123, ST7121 or ILI9881C is
// fitted is told by the touch controller that answers. LovyanGFX's M5Tab5
// knows only the first and last, and stays dark on an ST7121. DEVICE_TAB5 only.

constexpr int TAB5_PANEL_W = 720, TAB5_PANEL_H = 1280;

// After tab5Begin (expanders set, panel and touch out of reset). False when
// the panel didn't come up.
bool tab5PanelBegin();
// The RGB565 frame buffer, TAB5_PANEL_W x TAB5_PANEL_H, native portrait; null
// without a panel.
uint16_t *tab5PanelFrame();
// Native rows [y0, y1) written since the last flush, out of the cache.
void tab5PanelFlush(int y0, int y1);
// Backlight, 0 off .. 255 full.
void tab5PanelBacklight(uint8_t level);
// True while a finger is down; x, y in the native portrait frame.
bool tab5TouchRead(int16_t &x, int16_t &y);
