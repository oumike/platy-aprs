// SPDX-License-Identifier: GPL-3.0-or-later
#include "czero_keys.h"

#include <Arduino.h>
#include <lvgl.h>

#include <deque>

#include "czero_app.h"
#include "hal/keys.h"
#include "ui/keyboard.h"

static Keyboard s_kbd;
static bool s_open = false;
static uint32_t s_lastOpenTryMs = 0;
static std::deque<uint8_t> s_pending;

// Esc acts on release; held this long instead it quits back to the launcher.
static constexpr uint32_t kQuitHoldMs = 3000;
static bool s_escPending = false;
static uint32_t s_escSinceMs = 0;

// The countdown ring appears only once a hold is clearly not a tap.
static constexpr uint32_t kQuitRingDelayMs = 500;
static lv_obj_t *s_quitPanel = nullptr;
static lv_obj_t *s_quitArc = nullptr;
static lv_obj_t *s_quitLabel = nullptr;
static int s_quitShownSec = -1;
static constexpr int32_t kQ = 1;

static void quitRingHide() {
    if (s_quitPanel) lv_obj_delete(s_quitPanel);
    s_quitPanel = s_quitArc = s_quitLabel = nullptr;
    s_quitShownSec = -1;
}

static void quitRingShow(uint32_t heldMs) {
    if (!s_quitPanel) {
        s_quitPanel = lv_obj_create(lv_layer_top());
        lv_obj_remove_style_all(s_quitPanel);
        lv_obj_remove_flag(s_quitPanel, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(s_quitPanel, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(s_quitPanel, 96 * kQ, 96 * kQ);
        lv_obj_center(s_quitPanel);
        lv_obj_set_style_radius(s_quitPanel, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(s_quitPanel, lv_color_hex(0x000000), 0);
        lv_obj_set_style_bg_opa(s_quitPanel, LV_OPA_80, 0);

        s_quitArc = lv_arc_create(s_quitPanel);
        lv_obj_remove_flag(s_quitArc, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(s_quitArc, 84 * kQ, 84 * kQ);
        lv_obj_center(s_quitArc);
        lv_arc_set_rotation(s_quitArc, 270);
        lv_arc_set_bg_angles(s_quitArc, 0, 360);
        lv_arc_set_range(s_quitArc, 0, (int32_t)kQuitHoldMs);
        lv_obj_set_style_arc_width(s_quitArc, 6 * kQ, LV_PART_MAIN);
        lv_obj_set_style_arc_width(s_quitArc, 6 * kQ, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(s_quitArc, lv_color_hex(0x404040), LV_PART_MAIN);
        lv_obj_set_style_arc_color(s_quitArc, lv_color_hex(0xFFB060), LV_PART_INDICATOR);
        lv_obj_set_style_bg_opa(s_quitArc, LV_OPA_TRANSP, LV_PART_KNOB);
        lv_obj_set_style_pad_all(s_quitArc, 0, LV_PART_KNOB);

        s_quitLabel = lv_label_create(s_quitPanel);
        lv_obj_set_style_text_font(s_quitLabel, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(s_quitLabel, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_text_align(s_quitLabel, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(s_quitLabel);
    }
    const uint32_t left = heldMs >= kQuitHoldMs ? 0 : kQuitHoldMs - heldMs;
    // Counts down: the ring empties as the quit approaches.
    lv_arc_set_value(s_quitArc, (int32_t)left);
    const int sec = (int)((left + 999) / 1000);
    if (sec != s_quitShownSec) {
        s_quitShownSec = sec;
        lv_label_set_text_fmt(s_quitLabel, "Quit\n%d", sec);
    }
}

bool czeroKeysBegin() {
    s_lastOpenTryMs = millis();
    s_open = s_kbd.open();
    if (!s_open) Serial.println("[kb] CardputerZero keypad not found (tca8418 evdev)");
    return s_open;
}

static uint8_t mapKey(const KeyEvent &e) {
    switch (e.key) {
        case Key::Enter: return RK_ENTER;
        case Key::Backspace:
        case Key::Delete: return RK_BKSP;
        case Key::Tab: return RK_TAB;
        case Key::Up:
        case Key::PageUp: return RK_UP;
        case Key::Down:
        case Key::PageDown: return RK_DOWN;
        case Key::Left: return RK_LEFT;
        case Key::Right: return RK_RIGHT;
        case Key::Home: return RK_HOME;
        default: return 0;
    }
}

uint8_t czeroReadKey() {
    if (!s_open) {
        // The keypad can come up after us at boot; look again now and then.
        if ((uint32_t)(millis() - s_lastOpenTryMs) < 3000) return 0;
        if (!czeroKeysBegin()) return 0;
    }
    for (;;) {
        const KeyEvent e = s_kbd.read();
        if (e.key == Key::None) break;
        if (e.key == Key::Char) {
            for (unsigned char ch : e.text)
                if (ch >= 0x20 && ch < 0x7f) s_pending.push_back(ch);
        } else if (e.key == Key::Esc) {
            if (!s_escPending) {
                s_escPending = true;
                s_escSinceMs = millis();
            }
        } else if (const uint8_t k = mapKey(e)) {
            s_pending.push_back(k);
        }
    }
    if (s_escPending) {
        const uint32_t held = millis() - s_escSinceMs;
        if (!s_kbd.escDown()) {
            s_escPending = false;
            quitRingHide();
            // A hold that showed the ring was a cancelled quit, not an Esc.
            if (held < kQuitRingDelayMs) s_pending.push_back(RK_BACK);
        } else if (held >= kQuitHoldMs) {
            Serial.println("[kb] Esc held 3 s: quitting");
            czeroExit(0);
        } else if (held >= kQuitRingDelayMs) {
            quitRingShow(held);
        }
    }
    if (s_pending.empty()) return 0;
    const uint8_t k = s_pending.front();
    s_pending.pop_front();
    return k;
}
