#include "ui.h"
#include "config/config.h"
#include "hal/audio.h"
#include "hal/board.h"
#include "hal/keyboard.h"
#include "hal/board_pins.h"
#include "hal/display.h"
#include "hal/keys.h"
#include "hal/gps.h"
#include "hal/sd_card.h"
#include "hal/screen.h"
#include "net/aprs_is.h"
#include "net/wifi_manager.h"
#include "services/alerts.h"
#include "services/notify_led.h"
#include "services/backup.h"
#include "services/beacon.h"
#include "services/messages.h"
#include "services/ota.h"
#include "services/favorites.h"
#include "services/data_store.h"
#include "services/router.h"
#include "transport/ble_kiss.h"
#include "transport/lora_aprs.h"
#if HAS_KISS_HOST
#include "transport/kiss_host.h"
#endif
#include "util/geo.h"
#include "util/lora_power.h"
#include "hal/mesh_deck_pager.h"
#include "util/spell.h"
#include "ui/map_view.h"
#include "aprs/gating.h"
#include "version.h"
#include <Arduino.h>
#include <WiFi.h>
#include <lvgl.h>
#include <src/misc/lv_text_private.h>
#include <src/themes/lv_theme_private.h>
#include <time.h>
#include <algorithm>

LV_FONT_DECLARE(font_star_14);

const lv_font_t *uiFont(int px) {
    static const lv_font_t *const kFonts[] = {&lv_font_montserrat_10, &lv_font_montserrat_12,
                                              &lv_font_montserrat_14, &lv_font_montserrat_16,
                                              &lv_font_montserrat_18, &lv_font_montserrat_20,
                                              &lv_font_montserrat_22, &lv_font_montserrat_24
#ifdef PLATY_BIG_PANEL
                                              , &lv_font_montserrat_26, &lv_font_montserrat_28
#endif
    };
#ifdef PLATY_BIG_PANEL
    px += 4;   // 800x480 at 4-5": everything one step bigger
#endif
    constexpr int kLast = sizeof(kFonts) / sizeof(kFonts[0]) - 1;
    int i = (px - 10) / 2 + ((int)g_config.textSize - (int)TextSize::Medium);
    return kFonts[std::max(0, std::min(i, kLast))];
}

namespace {

// Status-bar scale in half steps (2 = 1x): drawn icons, padding, back button.
#ifdef PLATY_BIG_PANEL
constexpr int kSbHalves = 4;
constexpr int kStatusH = 66;
#define SB_FONT lv_font_montserrat_28
#elif defined(DEVICE_CROWPANEL_35)
constexpr int kSbHalves = 3;
constexpr int kStatusH = 33;
#define SB_FONT lv_font_montserrat_18
#else
constexpr int kSbHalves = 2;
constexpr int kStatusH = 22;
#define SB_FONT lv_font_montserrat_12
#endif
constexpr int sb(int v) { return v * kSbHalves / 2; }
// E-paper: every animation frame is a panel refresh, so nothing animates.
constexpr lv_anim_enable_t kAnim = HAS_EINK ? LV_ANIM_OFF : LV_ANIM_ON;
// Palette for the current theme (themeColors() sets it; dark values here).
lv_color_t kGrey = LV_COLOR_MAKE(0x60, 0x66, 0x70);
lv_color_t kGreen = LV_COLOR_MAKE(0x4c, 0xd0, 0x7d);
lv_color_t kAmber = LV_COLOR_MAKE(0xff, 0xb3, 0x47);
lv_color_t kRed = LV_COLOR_MAKE(0xff, 0x5c, 0x5c);
lv_color_t kBarBg = LV_COLOR_MAKE(0x4a, 0x3f, 0x35);        // status bar, toasts, surfaces
lv_color_t kDimText = LV_COLOR_MAKE(0x9a, 0xa4, 0xb2);      // secondary text
lv_color_t kOutText = LV_COLOR_MAKE(0x3f, 0xa7, 0xff);      // our own messages and packets
lv_color_t kSbOff = LV_COLOR_MAKE(0x60, 0x66, 0x70);        // status-bar icon for a link that is off

struct Screen {
    lv_obj_t *scr;
    lv_group_t *grp;
    void (*refresh)();
};

constexpr int kMaxDepth = 6;
Screen s_stack[kMaxDepth];
int s_depth = 0;

enum class Nav : uint8_t { None, Back, Home, Messages, Map, Monitor, Stations };
volatile Nav s_pendingNav = Nav::None;

volatile bool s_pendingCloseInfo = false;
volatile bool s_pendingFav = false;   // Alt+F
lv_obj_t *s_sbBack = nullptr;   // touch boards: Back (hold = Home) in the status bar
lv_obj_t *s_sbCall, *s_sbMsg, *s_sbWifi, *s_sbBt, *s_sbGps, *s_sbBatt, *s_sbTime;
lv_obj_t *s_sbTnc, *s_sbTncTx;         // connected-TNC radio icon + transmit arrow
uint32_t s_sbTncLastTx = 0;
lv_obj_t *s_sbIs, *s_sbIsUp;           // APRS-IS up/down arrows; the up arrow lights on send
uint32_t s_sbIsLastTx = 0, s_isRxSeen = 0, s_isRxBlinkMs = 0;
uint32_t s_rxSeenBle = 0, s_rxSeenLora = 0, s_rxBlinkMs = 0;
constexpr uint32_t kRxBlinkGapMs = 5000;   // at most one radio blink per gap, however busy the channel

// ── Theme: high-contrast keypad focus + glowing buttons ──────────────────────

lv_theme_t s_theme;
lv_style_t s_stFocus, s_stCursor, s_stScreen, s_stSurface;
// Tiles: buttons are orange, list rows brown, lists a padded column of them.
lv_style_t s_stTile, s_stTileFocus, s_stRow, s_stRowFocus, s_stNoGrow, s_stDisabled, s_stTileList, s_stListItem;
#if HAS_EINK
lv_style_t s_stEinkBox, s_stEinkBar;   // black outline for fields; black scrollbars
#endif

constexpr uint32_t kTileFocusBg = 0xFF9A2E;   // the default orange, focused
constexpr uint32_t kMsgTileBg = 0x4A3F35, kMsgTileFocusBg = 0x6E5E50, kMsgTileText = 0xEDE6DF;
constexpr uint32_t kMsgTileUnread = HAS_EINK ? 0x000000 : 0xFFB347;
constexpr int kModalRadius = 12;   // pop-ups and toasts
// E-paper Settings screens swap in short labels to keep their lists short.
#define EL(full, brief) (HAS_EINK ? (brief) : (full))
// LVGL user-flag bits; bit 0 is kUserFlagWantsArrows (keyboard.h).
constexpr uint32_t kUserFlagFav = 1;     // the favorite button Alt+F looks for
constexpr uint32_t kUserFlagTx = 2;      // monitor row: our own packet
constexpr uint32_t kUserFlagViaIs = 3;   // monitor row: heard via APRS-IS
UiTheme s_appliedTheme = UiTheme::Dark;
uint32_t s_appliedAccent = kAccentDefault;
bool s_appliedAccentLight = false;
lv_color_t s_accentText = LV_COLOR_MAKE(0, 0, 0);   // text on accent tiles
bool s_dark = true;   // the theme in use (e-paper is always light)
TextSize s_appliedTextSize = TextSize::Medium;

void themeApply(lv_theme_t *, lv_obj_t *obj) {
    const bool isBtn = lv_obj_check_type(obj, &lv_button_class);
    if (lv_obj_check_type(obj, &lv_textarea_class)) {
        lv_obj_add_style(obj, &s_stCursor, LV_PART_CURSOR | LV_STATE_FOCUSED);
    }
    if (lv_obj_is_clickable(obj)) lv_obj_add_style(obj, &s_stFocus, LV_STATE_FOCUS_KEY);
    // After s_stFocus so the tile outline wins.
    if (isBtn) {   // list rows swap these for s_stRow in listButton()
        lv_obj_add_style(obj, &s_stTile, 0);
        lv_obj_add_style(obj, &s_stTileFocus, LV_STATE_FOCUS_KEY);
        lv_obj_add_style(obj, &s_stNoGrow, LV_STATE_PRESSED);
        lv_obj_add_style(obj, &s_stDisabled, LV_STATE_DISABLED);
    }
#if HAS_EINK
    // LVGL's light greys fall to white at 1 bit: outline what must be seen.
    if (lv_obj_check_type(obj, &lv_textarea_class) || lv_obj_check_type(obj, &lv_dropdown_class) ||
        lv_obj_check_type(obj, &lv_dropdownlist_class) || lv_obj_check_type(obj, &lv_roller_class) ||
        lv_obj_check_type(obj, &lv_slider_class) || lv_obj_check_type(obj, &lv_switch_class) ||
        lv_obj_check_type(obj, &lv_bar_class))
        lv_obj_add_style(obj, &s_stEinkBox, 0);
    if (lv_obj_check_type(obj, &lv_checkbox_class)) lv_obj_add_style(obj, &s_stEinkBox, LV_PART_INDICATOR);
    if (lv_obj_check_type(obj, &lv_textarea_class))
        lv_obj_set_style_text_color(obj, lv_color_black(), LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_add_style(obj, &s_stEinkBar, LV_PART_SCROLLBAR);
#endif
    // Our screen colour rather than LVGL's (grey in light, dark brown in dark).
    if (!lv_obj_get_parent(obj)) {
        lv_obj_add_style(obj, &s_stScreen, 0);
    } else if (s_dark &&
               (lv_obj_check_type(obj, &lv_obj_class) || lv_obj_check_type(obj, &lv_textarea_class) ||
                lv_obj_check_type(obj, &lv_dropdown_class) || lv_obj_check_type(obj, &lv_dropdownlist_class) ||
                lv_obj_check_type(obj, &lv_roller_class))) {
        // LVGL's dark card grey becomes the brown accent.
        lv_obj_add_style(obj, &s_stSurface, 0);
    }
}

bool s_stylesInited = false;

// Focused tiles are a lighter shade of the accent; the default orange keeps the
// shade it always had.
lv_color_t accentFocusBg(uint32_t rgb) {
    return rgb == kAccentDefault ? lv_color_hex(kTileFocusBg) : lv_color_lighten(lv_color_hex(rgb), LV_OPA_30);
}

void themeColors(bool light) {
#if HAS_EINK
    // 1 bit: anything that must show is black. Links that are off drop out of
    // the status bar (white on white) rather than turning grey.
    (void)light;
    kGrey = kGreen = kAmber = kRed = kDimText = kOutText = lv_color_black();
    kBarBg = kSbOff = lv_color_white();
    return;
#endif
    if (light) {
        kGrey = lv_color_hex(0x9aa0a8);
        kGreen = lv_color_hex(0x1f9d55);
        kAmber = lv_color_hex(0xc77700);
        kRed = lv_color_hex(0xd32f2f);
        kBarBg = lv_color_hex(0xc6ccd3);
        kDimText = lv_color_hex(0x5f6b7a);
        kOutText = lv_color_hex(0x1565c0);
        kSbOff = kGrey;
    } else {
        kGrey = lv_color_hex(0x606670);
        kGreen = lv_color_hex(0x4cd07d);
        kAmber = lv_color_hex(0xffb347);
        kRed = lv_color_hex(0xff5c5c);
        kBarBg = lv_color_hex(0x4a3f35);
        kDimText = lv_color_hex(0x9aa4b2);
        kOutText = lv_color_hex(0x3fa7ff);
        kSbOff = kGrey;
    }
}

// Applies g_config.theme to LVGL's default theme and our styles. Objects that
// already exist keep their local colours; rebuildForTheme() remakes them.
void themeInit() {
    const bool light = HAS_EINK || g_config.theme == UiTheme::Light;
    s_appliedTheme = g_config.theme;
    s_dark = !light;
    s_appliedTextSize = g_config.textSize;
    s_appliedAccent = g_config.accentColor;
    s_appliedAccentLight = g_config.accentLightText;
    s_accentText = g_config.accentLightText ? lv_color_white() : lv_color_black();
    themeColors(light);
    lv_style_t *styles[] = {&s_stFocus, &s_stCursor, &s_stScreen, &s_stSurface, &s_stTile,
                            &s_stTileFocus, &s_stRow, &s_stRowFocus, &s_stNoGrow, &s_stDisabled, &s_stTileList,
                            &s_stListItem,
#if HAS_EINK
                            &s_stEinkBox, &s_stEinkBar
#endif
    };
    for (lv_style_t *st : styles) {
        if (s_stylesInited) lv_style_reset(st);
        lv_style_init(st);
    }
    s_stylesInited = true;

    lv_style_set_outline_color(&s_stFocus, kAmber);
    lv_style_set_outline_opa(&s_stFocus, LV_OPA_COVER);
    lv_style_set_outline_width(&s_stFocus, 2);
    lv_style_set_outline_pad(&s_stFocus, 0);

    const lv_color_t outline = light ? lv_color_black() : lv_color_white();
    struct { lv_style_t *base, *focus; lv_color_t bg, focusBg, text; } tiles[] = {
        {&s_stTile, &s_stTileFocus, lv_color_hex(g_config.accentColor), accentFocusBg(g_config.accentColor), s_accentText},
        {&s_stRow, &s_stRowFocus, lv_color_hex(kMsgTileBg), lv_color_hex(kMsgTileFocusBg), lv_color_hex(kMsgTileText)},
    };
    for (auto &t : tiles) {
        lv_style_set_radius(t.base, 10);
        lv_style_set_bg_color(t.base, t.bg);
        lv_style_set_bg_opa(t.base, LV_OPA_COVER);
        lv_style_set_text_color(t.base, t.text);
        lv_style_set_border_width(t.base, 0);
        lv_style_set_shadow_width(t.base, 0);
        lv_style_set_bg_color(t.focus, t.focusBg);
        lv_style_set_text_color(t.focus, t.text);
        lv_style_set_shadow_width(t.focus, 0);
        lv_style_set_outline_color(t.focus, outline);
        lv_style_set_outline_width(t.focus, 2);
        lv_style_set_outline_pad(t.focus, 1);
        // LVGL widens focused/pressed list rows, which clips the rounded ends.
        lv_style_set_transform_width(t.focus, 0);
    }
    lv_style_set_transform_width(&s_stNoGrow, 0);
    lv_style_set_bg_opa(&s_stDisabled, LV_OPA_50);
    lv_style_set_bg_opa(&s_stTileList, LV_OPA_TRANSP);
    lv_style_set_border_width(&s_stTileList, 0);
    lv_style_set_pad_all(&s_stTileList, 3);
    lv_style_set_pad_row(&s_stTileList, 6);
    lv_style_set_clip_corner(&s_stTileList, true);
    // List buttons keep the padding LVGL's retired lv_list gave them (its PAD_SMALL).
    {
        const int32_t res = LV_MAX(lv_display_get_horizontal_resolution(lv_display_get_default()),
                                   lv_display_get_vertical_resolution(lv_display_get_default()));
        const int32_t pad = LV_DPX_CALC(lv_display_get_dpi(lv_display_get_default()), res <= 320 ? 10 : res < 720 ? 12 : 14);
        lv_style_set_pad_all(&s_stListItem, pad);
        lv_style_set_pad_column(&s_stListItem, pad);
    }

    lv_style_set_bg_color(&s_stScreen, lv_color_hex(light ? 0xdde0e4 : 0x2f2519));
    lv_style_set_bg_color(&s_stSurface, kBarBg);

    lv_style_set_border_color(&s_stCursor, kAmber);
    lv_style_set_border_width(&s_stCursor, 3);
    lv_style_set_border_side(&s_stCursor, LV_BORDER_SIDE_LEFT);
    lv_style_set_border_opa(&s_stCursor, LV_OPA_COVER);

#if HAS_EINK
    // White tiles and rows outlined in black; focus is a heavier outline (not
    // inverted, as rows carry their own black text colours).
    lv_style_set_outline_color(&s_stFocus, lv_color_black());
    for (lv_style_t *st : {&s_stTile, &s_stRow}) {
        lv_style_set_radius(st, 6);
        lv_style_set_bg_color(st, lv_color_white());
        lv_style_set_text_color(st, lv_color_black());
        lv_style_set_border_color(st, lv_color_black());
        lv_style_set_border_width(st, 1);
        lv_style_set_border_opa(st, LV_OPA_COVER);
    }
    for (lv_style_t *st : {&s_stTileFocus, &s_stRowFocus}) {
        lv_style_set_bg_color(st, lv_color_white());
        lv_style_set_text_color(st, lv_color_black());
        lv_style_set_border_color(st, lv_color_black());
        lv_style_set_border_width(st, 3);
        lv_style_set_outline_width(st, 0);
    }
    lv_style_set_bg_opa(&s_stDisabled, LV_OPA_COVER);
    lv_style_set_border_width(&s_stDisabled, 0);   // a disabled tile loses its outline
    lv_style_set_bg_color(&s_stScreen, lv_color_white());
    lv_style_set_border_color(&s_stCursor, lv_color_black());
    lv_style_set_anim_duration(&s_stCursor, 0);   // no blinking cursor
    lv_style_set_border_color(&s_stEinkBox, lv_color_black());
    lv_style_set_border_width(&s_stEinkBox, 1);
    lv_style_set_border_opa(&s_stEinkBox, LV_OPA_COVER);
    lv_style_set_bg_color(&s_stEinkBar, lv_color_black());
#endif

    // Re-init LVGL's default theme in the chosen mode, then layer ours on it.
    lv_theme_t *base = lv_theme_default_get();
#if HAS_EINK
    const lv_color_t primary = lv_color_black(), secondary = lv_color_black();
#else
    const lv_color_t primary = base ? base->color_primary : lv_palette_main(LV_PALETTE_BLUE);
    const lv_color_t secondary = base ? base->color_secondary : lv_palette_main(LV_PALETTE_RED);
#endif
    base = lv_theme_default_init(lv_display_get_default(), primary, secondary, !light, uiFont(14));
    s_theme = *base;
    lv_theme_set_parent(&s_theme, base);
    lv_theme_set_apply_cb(&s_theme, themeApply);
    lv_display_set_theme(lv_display_get_default(), &s_theme);
}

// ── Screen stack ─────────────────────────────────────────────────────────────

lv_obj_t *newScreen(const char *title, lv_group_t **grpOut) {
    lv_obj_t *scr = lv_obj_create(nullptr);
    lv_obj_set_style_pad_top(scr, kStatusH + 2, 0);
    lv_obj_set_style_pad_hor(scr, 4, 0);
    lv_obj_set_style_pad_bottom(scr, 4, 0);
    lv_obj_set_flex_flow(scr, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(scr, 4, 0);
    if (title) {
        lv_obj_t *t = lv_label_create(scr);
        lv_label_set_text(t, title);
        lv_obj_set_style_text_font(t, uiFont(16), 0);
    }
    *grpOut = lv_group_create();
    // Text above the first focusable item (a title, a status label) is never
    // focused, so scroll-on-focus alone can't bring it back into view: when
    // the focused item still fits with the screen scrolled to the top, go there.
    lv_group_set_focus_cb(*grpOut, [](lv_group_t *g) {
        lv_obj_t *f = lv_group_get_focused(g);
        if (!f) return;
        lv_obj_t *scr = lv_obj_get_screen(f);
        if (lv_obj_get_scroll_y(scr) <= 0) return;
        lv_obj_update_layout(scr);
        lv_area_t a;
        lv_obj_get_coords(f, &a);
        const int32_t bottom = a.y2 + lv_obj_get_scroll_y(scr);   // as if scrolled to the top
        if (bottom <= lv_obj_get_height(scr) - lv_obj_get_style_pad_bottom(scr, LV_PART_MAIN))
            lv_obj_scroll_to_y(scr, 0, LV_ANIM_OFF);
    });
    return scr;
}

// ── On-screen keyboard (touch boards without a physical keyboard) ────────────

#if HAS_TOUCH && !HAS_KEYBOARD
lv_obj_t *s_osk = nullptr;

void oskHide() {
    if (!s_osk || lv_obj_is_hidden(s_osk)) return;
    lv_keyboard_set_textarea(s_osk, nullptr);
    lv_obj_set_hidden(s_osk, true);
    lv_obj_set_style_pad_bottom(lv_screen_active(), 4, 0);
}

void oskShow(lv_obj_t *ta) {
    if (keyboardAttached()) return;
    // Half the height, but in portrait no taller than half the width, or the
    // keys turn into tall slabs. Sized on each show: the screen may have turned.
    lv_display_t *disp = lv_display_get_default();
    const int vres = lv_display_get_vertical_resolution(disp);
    const int hres = lv_display_get_horizontal_resolution(disp);
    const int h = LV_MIN(vres, hres) / 2;
    if (!s_osk) {
        s_osk = lv_keyboard_create(lv_layer_top());
        lv_obj_add_event_cb(s_osk, [](lv_event_t *) { oskHide(); }, LV_EVENT_READY, nullptr);
        lv_obj_add_event_cb(s_osk, [](lv_event_t *) { oskHide(); }, LV_EVENT_CANCEL, nullptr);
    }
    lv_obj_set_size(s_osk, lv_pct(100), h);
    lv_obj_align(s_osk, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(s_osk, ta);
    lv_obj_set_hidden(s_osk, false);
    // Shrink the screen's content area so the field stays above the keyboard.
    lv_obj_t *scr = lv_obj_get_screen(ta);
    lv_obj_set_style_pad_bottom(scr, h + 4, 0);
    lv_obj_update_layout(scr);
    lv_obj_scroll_to_view_recursive(ta, LV_ANIM_OFF);
}

void oskAttach(lv_obj_t *ta) {
    lv_obj_add_event_cb(ta, [](lv_event_t *e) { oskShow((lv_obj_t *)lv_event_get_target(e)); },
                        LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(ta, [](lv_event_t *e) {
        if (s_osk && lv_keyboard_get_textarea(s_osk) == lv_event_get_target(e)) oskHide();
    }, LV_EVENT_DELETE, nullptr);
}
#else
void oskHide() {}
void oskAttach(lv_obj_t *) {}
#endif

// The callsign takes whatever room the icons leave; when it wouldn't fit
// whole (Back button and a busy bar on a narrow screen), it's left out.
void fitCallsign() {
    if (!s_sbCall) return;
    // E-paper's narrow bar shows the bare callsign, without the SSID.
    const String call = HAS_EINK ? g_config.callsign : g_config.fullCallsign();
    lv_obj_update_layout(lv_obj_get_parent(s_sbCall));
    lv_text_attributes_t attr = {};
    const int32_t need = lv_text_get_width(call.c_str(), call.length(), lv_obj_get_style_text_font(s_sbCall, LV_PART_MAIN), &attr);
    const char *want = need <= lv_obj_get_content_width(s_sbCall) ? call.c_str() : "";
    if (strcmp(lv_label_get_text(s_sbCall), want)) lv_label_set_text(s_sbCall, want);
}

void updateBackButton() {
    if (!s_sbBack) return;
    if (s_depth > 1) lv_obj_set_hidden(s_sbBack, false);
    else lv_obj_set_hidden(s_sbBack, true);
    fitCallsign();
}

void pushScreen(lv_obj_t *scr, lv_group_t *grp, void (*refresh)() = nullptr) {
    if (s_depth == kMaxDepth) return;
    oskHide();
    s_stack[s_depth++] = {scr, grp, refresh};
    lv_group_set_default(grp);
    lv_indev_set_group(keyboardIndev(), grp);
    lv_screen_load(scr);
    displayScreenChanged();
    updateBackButton();
    if (refresh) refresh();
}

void popScreen() {
    if (s_depth <= 1) return;
    oskHide();
    Screen top = s_stack[--s_depth];
    Screen &prev = s_stack[s_depth - 1];
    lv_group_set_default(prev.grp);
    lv_indev_set_group(keyboardIndev(), prev.grp);
    lv_screen_load(prev.scr);
    displayScreenChanged();
    lv_group_delete(top.grp);
    lv_obj_delete(top.scr);
    updateBackButton();
    if (prev.refresh) prev.refresh();
}

void popToHome() {
    while (s_depth > 1) popScreen();
}

// A scrolling column of list buttons (what LVGL's deprecated lv_list was).
lv_obj_t *makeListBox(lv_obj_t *parent) {
    lv_obj_t *list = lv_obj_create(parent);
    lv_obj_add_style(list, &s_stTileList, 0);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    return list;
}

lv_obj_t *makeList(lv_obj_t *parent) {
    lv_obj_t *list = makeListBox(parent);
    lv_obj_set_width(list, lv_pct(100));
    lv_obj_set_flex_grow(list, 1);
    return list;
}

// Full-width button in a list: [icon] text, as a row (brown) or a tile (orange).
lv_obj_t *listButton(lv_obj_t *list, const char *icon, const char *text, bool tile) {
    lv_obj_t *b = lv_button_create(list);
    lv_obj_set_width(b, lv_pct(100));
    lv_obj_add_style(b, &s_stListItem, 0);
    if (!tile) {
        lv_obj_remove_style(b, &s_stTile, 0);
        lv_obj_remove_style(b, &s_stTileFocus, LV_STATE_FOCUS_KEY);
        lv_obj_add_style(b, &s_stRow, 0);
        lv_obj_add_style(b, &s_stRowFocus, LV_STATE_FOCUS_KEY);
    }
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_ROW);
    if (icon) lv_label_set_text(lv_label_create(b), icon);
    if (text) {
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, text);
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
        lv_obj_set_flex_grow(l, 1);
    }
    return b;
}

lv_obj_t *addItem(lv_obj_t *list, lv_group_t *grp, const char *icon, const char *text,
                  lv_event_cb_t cb) {
    lv_obj_t *b = listButton(list, icon, text, true);   // menu/action items are orange; content rows stay brown
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, nullptr);
    lv_group_add_obj(grp, b);
    return b;
}

// ── Status bar ───────────────────────────────────────────────────────────────

lv_obj_t *sbRect(lv_obj_t *parent, int x, int y, int w, int h, int r, lv_color_t c) {
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, sb(x), sb(y));
    lv_obj_set_size(o, sb(w), sb(h));
    lv_obj_set_style_radius(o, sb(r), 0);
    lv_obj_set_style_bg_color(o, c, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_clickable(o, false);
    return o;
}

// Handheld radio drawn from rectangles: antenna, body, display, speaker grille.
void buildTncIcon(lv_obj_t *bar) {
    const lv_color_t bg = kBarBg;
    s_sbTnc = lv_obj_create(bar);
    lv_obj_remove_style_all(s_sbTnc);
    lv_obj_set_size(s_sbTnc, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(s_sbTnc, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_sbTnc, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_sbTnc, sb(2), 0);
    lv_obj_set_clickable(s_sbTnc, false);
    lv_obj_set_scrollable(s_sbTnc, false);
    lv_obj_t *radio = lv_obj_create(s_sbTnc);
    lv_obj_remove_style_all(radio);
    lv_obj_set_size(radio, sb(10), sb(16));
    lv_obj_set_clickable(radio, false);
    lv_obj_set_scrollable(radio, false);
    sbRect(radio, 1, 0, 2, 5, 1, kGreen);
    sbRect(radio, 0, 4, 10, 12, 2, kGreen);
    sbRect(radio, 2, 6, 6, 3, 0, bg);
    sbRect(radio, 2, 11, 6, 1, 0, bg);
    sbRect(radio, 2, 13, 6, 1, 0, bg);
    s_sbTncTx = lv_label_create(s_sbTnc);
    lv_label_set_text(s_sbTncTx, LV_SYMBOL_UPLOAD);
    lv_obj_set_style_text_color(s_sbTncTx, kAmber, 0);
    lv_obj_set_hidden(s_sbTncTx, true);
    lv_obj_set_hidden(s_sbTnc, true);
}

// A 6x14 arrow from rectangles: three-step head plus a 2 px shaft.
lv_obj_t *sbArrow(lv_obj_t *parent, int x, bool up) {
    lv_obj_t *a = lv_obj_create(parent);
    lv_obj_remove_style_all(a);
    lv_obj_set_pos(a, sb(x), 0);
    lv_obj_set_size(a, sb(6), sb(14));
    lv_obj_set_clickable(a, false);
    lv_obj_set_scrollable(a, false);
    const int y0 = up ? 0 : 13, dy = up ? 1 : -1;
    sbRect(a, 2, y0, 2, 1, 0, kGreen);
    sbRect(a, 1, y0 + dy, 4, 1, 0, kGreen);
    sbRect(a, 0, y0 + 2 * dy, 6, 1, 0, kGreen);
    sbRect(a, 2, up ? 3 : 0, 2, 11, 0, kGreen);
    return a;
}

void sbArrowColor(lv_obj_t *arrow, lv_color_t c) {
    for (uint32_t i = 0; i < lv_obj_get_child_count(arrow); i++)
        lv_obj_set_style_bg_color(lv_obj_get_child(arrow, i), c, 0);
}

// APRS-IS link: an up arrow beside a down arrow, shown while connected.
void buildIsIcon(lv_obj_t *bar) {
    s_sbIs = lv_obj_create(bar);
    lv_obj_remove_style_all(s_sbIs);
    lv_obj_set_size(s_sbIs, sb(13), sb(14));
    lv_obj_set_clickable(s_sbIs, false);
    lv_obj_set_scrollable(s_sbIs, false);
    s_sbIsUp = sbArrow(s_sbIs, 0, true);
    sbArrow(s_sbIs, 7, false);
    lv_obj_set_hidden(s_sbIs, true);
}

lv_obj_t *sbLabel(lv_obj_t *bar, const char *txt) {
    lv_obj_t *l = lv_label_create(bar);
    lv_label_set_text(l, txt);
    return l;
}

void rxBlinkTimer(lv_timer_t *);

void buildStatusBar() {
    lv_obj_t *bar = lv_obj_create(lv_layer_top());
    lv_obj_set_size(bar, lv_pct(100), kStatusH);
    lv_obj_align(bar, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_radius(bar, 0, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_bg_color(bar, kBarBg, 0);
#if HAS_EINK
    lv_obj_set_style_border_side(bar, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_color(bar, lv_color_black(), 0);
    lv_obj_set_style_border_width(bar, 1, 0);
#endif
    lv_obj_set_style_pad_hor(bar, sb(6), 0);
    lv_obj_set_style_pad_ver(bar, 0, 0);
    lv_obj_set_style_text_font(bar, &SB_FONT, 0);   // fixed: the bar height is fixed
    lv_obj_set_scrollable(bar, false);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(bar, sb(8), 0);

#if HAS_TOUCH
    s_sbBack = lv_button_create(bar);
    lv_obj_set_size(s_sbBack, sb(40), kStatusH - sb(2));
    lv_obj_set_style_pad_all(s_sbBack, 0, 0);
    lv_obj_set_ext_click_area(s_sbBack, 8);
    lv_obj_t *bl = lv_label_create(s_sbBack);
    lv_label_set_text(bl, LV_SYMBOL_LEFT);
    lv_obj_center(bl);
    lv_obj_add_event_cb(s_sbBack, [](lv_event_t *) { s_pendingNav = Nav::Back; }, LV_EVENT_SHORT_CLICKED, nullptr);
    lv_obj_add_event_cb(s_sbBack, [](lv_event_t *) { s_pendingNav = Nav::Home; }, LV_EVENT_LONG_PRESSED, nullptr);
    lv_obj_set_hidden(s_sbBack, true);
#endif
    s_sbCall = sbLabel(bar, "");
    lv_obj_set_flex_grow(s_sbCall, 1);
    lv_label_set_long_mode(s_sbCall, LV_LABEL_LONG_MODE_CLIP);
    s_sbMsg = sbLabel(bar, "");
    lv_obj_set_style_text_color(s_sbMsg, kAmber, 0);
    buildTncIcon(bar);
    buildIsIcon(bar);
    s_sbBt = sbLabel(bar, LV_SYMBOL_BLUETOOTH);
    s_sbGps = sbLabel(bar, LV_SYMBOL_GPS);
    s_sbWifi = sbLabel(bar, LV_SYMBOL_WIFI);
    s_sbBatt = sbLabel(bar, "");
#if !HAS_BATTERY
    lv_obj_set_hidden(s_sbBatt, true);   // mains/USB powered
#endif
    s_sbTime = sbLabel(bar, "--:--");
    lv_obj_set_style_text_color(s_sbBt, kSbOff, 0);
    lv_obj_set_style_text_color(s_sbGps, kSbOff, 0);
    s_rxSeenBle = g_ble.status().rxFrames;
    s_rxSeenLora = g_lora.status().rxFrames;
    s_isRxSeen = aprsIsStatus().rxLines;
    s_sbIsLastTx = aprsIsStatus().txLines;
    static lv_timer_t *blink = nullptr;
    if (!blink) blink = lv_timer_create(rxBlinkTimer, 250, nullptr);
}

void setOpa(void *obj, int32_t v) { lv_obj_set_style_opa((lv_obj_t *)obj, (lv_opa_t)v, 0); }

// Fade out and back in; repeat = LV_ANIM_REPEAT_INFINITE keeps pulsing until stopped.
void blink(lv_obj_t *obj, uint32_t halfMs, uint32_t repeat) {
    if (HAS_EINK) return;   // each frame would be a panel refresh
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, obj);
    lv_anim_set_exec_cb(&a, setOpa);
    lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_10);
    lv_anim_set_duration(&a, halfMs);
    lv_anim_set_playback_duration(&a, halfMs);
    lv_anim_set_repeat_count(&a, repeat);
    lv_anim_start(&a);
}

void stopBlink(lv_obj_t *obj) {
    lv_anim_delete(obj, setOpa);
    lv_obj_set_style_opa(obj, LV_OPA_COVER, 0);
}

// Unread messages: the envelope pulses until they are read.
void updateMsgIcon() {
    const uint32_t unread = messagesUnread();
    const bool pulsing = lv_anim_get(s_sbMsg, setOpa) != nullptr;
    if (unread) {
        lv_label_set_text_fmt(s_sbMsg, LV_SYMBOL_ENVELOPE " %lu", (unsigned long)unread);
        if (!pulsing) blink(s_sbMsg, 450, LV_ANIM_REPEAT_INFINITE);
    } else {
        lv_label_set_text(s_sbMsg, "");
        if (pulsing) stopBlink(s_sbMsg);
    }
}

// Received packets: blink the radio indicator once, rate-limited.
void isRxBlink() {
    const uint32_t rx = aprsIsStatus().rxLines;
    if (rx == s_isRxSeen) return;
    s_isRxSeen = rx;
    const uint32_t now = lv_tick_get();
    if (s_isRxBlinkMs && now - s_isRxBlinkMs < kRxBlinkGapMs) return;
    if (lv_obj_is_hidden(s_sbIs) || lv_anim_get(s_sbIs, setOpa)) return;
    s_isRxBlinkMs = now;
    blink(s_sbIs, 150, 0);
}

void rxBlinkTimer(lv_timer_t *) {
    isRxBlink();
    // The LoRa radio and a host KISS TNC both show in the Bluetooth slot.
    const bool lora = g_config.rfLink == RfLink::Lora || rfLinkIsKissHost(g_config.rfLink);
#if HAS_KISS_HOST
    const uint32_t rx = rfLinkIsKissHost(g_config.rfLink) ? g_kissHost.status().rxFrames
                        : lora                            ? g_lora.status().rxFrames
                                                          : g_ble.status().rxFrames;
#else
    const uint32_t rx = lora ? g_lora.status().rxFrames : g_ble.status().rxFrames;
#endif
    uint32_t &seen = lora ? s_rxSeenLora : s_rxSeenBle;
    if (rx == seen) return;
    seen = rx;
    const uint32_t now = lv_tick_get();
    if (s_rxBlinkMs && now - s_rxBlinkMs < kRxBlinkGapMs) return;
    lv_obj_t *icon = lora ? s_sbBt : s_sbTnc;
    if (lv_obj_is_hidden(icon) || lv_anim_get(icon, setOpa)) return;
    s_rxBlinkMs = now;
    blink(icon, 150, 0);
}

#if HAS_KISS_HOST
uint32_t s_sbKissLastTx = 0;
#endif

void updateStatusBar() {

    const WifiStatus w = wifiStatus();
    lv_color_t wc = kSbOff;
    if (w.staConnected) wc = kGreen;
    else if (w.apActive) wc = kAmber;
    lv_obj_set_style_text_color(s_sbWifi, wc, 0);
    lv_label_set_text(s_sbWifi, w.apActive ? LV_SYMBOL_WIFI " AP" : LV_SYMBOL_WIFI);

    const BleStatus tnc = g_ble.status();
    const bool tncUp = g_config.rfLink == RfLink::Ble && tnc.state == BleState::Connected;
    if (tncUp) {
        lv_obj_set_hidden(s_sbTnc, false);
        lv_obj_set_hidden(s_sbBt, true);
        // Flash the arrow for one status tick after each frame sent to the radio.
        if (tnc.txFrames != s_sbTncLastTx) lv_obj_set_hidden(s_sbTncTx, false);
        else lv_obj_set_hidden(s_sbTncTx, true);
    } else {
        lv_obj_set_hidden(s_sbTnc, true);
        lv_obj_set_hidden(s_sbBt, false);
    }
    s_sbTncLastTx = tnc.txFrames;

    const AprsIsStatus is = aprsIsStatus();
    if (is.connected) {
        lv_obj_set_hidden(s_sbIs, false);
        // Up arrow goes amber for one status tick after each line sent.
        sbArrowColor(s_sbIsUp, is.txLines != s_sbIsLastTx ? kAmber : kGreen);
    } else {
        lv_obj_set_hidden(s_sbIs, true);
    }
    s_sbIsLastTx = is.txLines;

#if HAS_KISS_HOST
    if (rfLinkIsKissHost(g_config.rfLink)) {
        const KissHostStatus k = g_kissHost.status();
        const bool tx = k.txFrames != s_sbKissLastTx;
        s_sbKissLastTx = k.txFrames;
        lv_label_set_text(s_sbBt, tx ? "KISS " LV_SYMBOL_UPLOAD : "KISS");
        lv_obj_set_style_text_color(s_sbBt,
                                    k.state == KissHostState::Connected ? kGreen
                                    : k.state == KissHostState::Off     ? kSbOff
                                                                        : kAmber,
                                    0);
    } else
#endif
    if (g_config.rfLink == RfLink::Lora || !HAS_BLE) {
        // No Bluetooth: the radio's indicator, grey while the link is off.
        const LoraState ls = g_config.rfLink == RfLink::Lora ? g_lora.status().state : LoraState::Off;
        lv_label_set_text(s_sbBt, ls == LoraState::Tx ? "LoRa " LV_SYMBOL_UPLOAD : "LoRa");
        lv_obj_set_style_text_color(s_sbBt, ls == LoraState::Failed ? kRed : ls == LoraState::Off ? kSbOff : kGreen, 0);
    } else {
        const BleStatus b = g_ble.status();
        lv_label_set_text(s_sbBt, LV_SYMBOL_BLUETOOTH);
        lv_obj_set_style_text_color(s_sbBt,
                                    b.state == BleState::Connected                                     ? kGreen
                                    : b.state == BleState::Connecting || b.state == BleState::Waiting ? kAmber
                                                                                                       : kSbOff,
                                    0);
    }

    const GpsFix g = gpsFix();
    lv_obj_set_style_text_color(s_sbGps, g.valid ? kGreen : g.alive ? kAmber : kSbOff, 0);

    updateMsgIcon();

    const int pct = boardBatteryPercent();
    const char *sym = pct < 0    ? LV_SYMBOL_BATTERY_EMPTY
                      : pct > 80 ? LV_SYMBOL_BATTERY_FULL
                      : pct > 55 ? LV_SYMBOL_BATTERY_3
                      : pct > 30 ? LV_SYMBOL_BATTERY_2
                      : pct > 10 ? LV_SYMBOL_BATTERY_1
                                 : LV_SYMBOL_BATTERY_EMPTY;
    if (pct < 0) lv_label_set_text(s_sbBatt, sym);
    else lv_label_set_text_fmt(s_sbBatt, "%s %d%%", sym, pct);

    const time_t now = time(nullptr);
    if (now > 1700000000) {
        struct tm tm;
        localtime_r(&now, &tm);
        lv_label_set_text_fmt(s_sbTime, "%02d:%02d", tm.tm_hour, tm.tm_min);
    }
    fitCallsign();
}

// Modal boxes float over a dimmed backdrop; e-paper has no dimming, so they
// get a heavy outline instead.
void modalBoxStyle(lv_obj_t *box) {
    lv_obj_set_style_radius(box, kModalRadius, 0);
#if HAS_EINK
    lv_obj_set_style_border_color(box, lv_color_black(), 0);
    lv_obj_set_style_border_width(box, 2, 0);
    lv_obj_set_style_border_opa(box, LV_OPA_COVER, 0);
#endif
}

// ── Toast ────────────────────────────────────────────────────────────────────

lv_obj_t *s_toast;
uint32_t s_toastUntilMs;

void toast(const String &text, uint32_t ms = 3000) {
    if (!s_toast) {
        s_toast = lv_label_create(lv_layer_top());
        lv_obj_set_width(s_toast, lv_pct(94));
        lv_label_set_long_mode(s_toast, LV_LABEL_LONG_DOT);
        lv_obj_set_style_max_height(s_toast, 60, 0);
        lv_obj_set_style_bg_color(s_toast, g_config.theme == UiTheme::Light ? lv_color_hex(0x2a313b) : kBarBg, 0);
        lv_obj_set_style_text_color(s_toast, lv_color_white(), 0);
#if HAS_EINK
        lv_obj_set_style_bg_color(s_toast, lv_color_white(), 0);
        lv_obj_set_style_text_color(s_toast, lv_color_black(), 0);
#endif
        lv_obj_set_style_bg_opa(s_toast, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(s_toast, kAmber, 0);
        lv_obj_set_style_border_width(s_toast, 1, 0);
        lv_obj_set_style_radius(s_toast, kModalRadius, 0);
        lv_obj_set_style_pad_all(s_toast, 6, 0);
        lv_obj_align(s_toast, LV_ALIGN_BOTTOM_MID, 0, -6);
    }
    lv_label_set_text(s_toast, text.c_str());
    lv_obj_move_foreground(s_toast);
    lv_obj_set_hidden(s_toast, false);
    s_toastUntilMs = millis() + ms;
}

void toastLoop() {
    if (s_toast && s_toastUntilMs && (int32_t)(millis() - s_toastUntilMs) >= 0) {
        lv_obj_set_hidden(s_toast, true);
        s_toastUntilMs = 0;
    }
}

void beaconNowUi() {
    String err;
    if (beaconNow(err)) toast(LV_SYMBOL_UPLOAD " Beacon sent");
    else toast("Beacon not sent: " + err);
}

// ── Placeholder screens ──────────────────────────────────────────────────────

void openPlaceholder(const char *title, const char *note) {
    lv_group_t *grp;
    lv_obj_t *scr = newScreen(title, &grp);
    lv_obj_t *l = lv_label_create(scr);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(l, lv_pct(100));
    lv_label_set_text(l, note);
    lv_obj_set_style_text_color(l, kGrey, 0);
    pushScreen(scr, grp);
}

// ── List helpers ─────────────────────────────────────────────────────────────

int focusedIndex(lv_obj_t *list) {
    lv_obj_t *f = lv_group_get_focused(lv_group_get_default());
    if (!f || lv_obj_get_parent(f) != list) return -1;
    return lv_obj_get_index(f);
}

// FNV-1a over what a list shows, to skip rebuilding it when nothing changed.
struct Sig {
    uint32_t h = 2166136261u;
    void add(const void *p, size_t n) {
        for (size_t i = 0; i < n; i++) h = (h ^ ((const uint8_t *)p)[i]) * 16777619u;
    }
    void add(const char *s) { add(s, strlen(s) + 1); }
    void add(uint32_t v) { add(&v, sizeof(v)); }
    uint32_t get() const { return h ? h : 1; }   // 0 means "not built"
};

lv_obj_t *addWrapItem(lv_obj_t *list, lv_group_t *grp, const char *text, lv_event_cb_t cb, void *ud,
                      const lv_font_t *font = uiFont(12)) {
    lv_obj_t *b = listButton(list, nullptr, text, false);
    lv_obj_t *l = lv_obj_get_child(b, 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_flex_grow(l, 1);
    lv_obj_set_style_text_font(b, font, 0);
    lv_obj_set_style_pad_ver(b, 4, 0);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    lv_group_add_obj(grp, b);
    return b;
}

lv_obj_t *makeNote(lv_obj_t *parent, const char *text) {
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(l, lv_pct(100));
    lv_obj_set_style_text_color(l, kGrey, 0);
    lv_obj_set_style_text_font(l, uiFont(12), 0);
    lv_label_set_text(l, text);
    return l;
}

constexpr const char *kStar = "\xE2\x98\x85";       // U+2605, in font_star_14
constexpr const char *kStarOpen = "\xE2\x98\x86";   // U+2606

lv_obj_t *makeStar(lv_obj_t *parent, bool on) {
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, &font_star_14, 0);
    lv_obj_set_style_text_color(l, on ? kAmber : kGrey, 0);
    lv_label_set_text(l, on ? kStar : kStarOpen);
    return l;
}

// Puts a favorite star in front of a list item's label.
void markFavorite(lv_obj_t *item) { lv_obj_move_to_index(makeStar(item, true), 0); }

// One-line list item: [star] text ........ right (grey).
lv_obj_t *addRow(lv_obj_t *list, lv_group_t *grp, bool fav, const char *text, const char *right,
                 lv_event_cb_t cb, void *ud) {
    lv_obj_t *b = listButton(list, nullptr, nullptr, false);
    lv_obj_set_style_pad_ver(b, 6, 0);
    lv_obj_set_style_pad_column(b, 6, 0);
    if (fav) makeStar(b, true);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_label_set_text(l, text);
    lv_obj_set_flex_grow(l, 1);
    lv_obj_t *r = lv_label_create(b);
    lv_obj_set_style_text_font(r, uiFont(12), 0);
    lv_obj_set_style_text_color(r, kDimText, 0);
    lv_label_set_text(r, right);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    lv_group_add_obj(grp, b);
    return b;
}

// The screen title (the callsign in call, which must outlive the button) with
// a star button right of it that toggles the favorite.
lv_obj_t *makeFavTitle(lv_obj_t *scr, lv_group_t *grp, const char *title, char *call) {
    lv_obj_t *row = lv_obj_create(scr);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_pad_column(row, 8, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_scrollable(row, false);
    lv_obj_t *t = lv_label_create(row);
    lv_label_set_text(t, title);
    lv_obj_set_style_text_font(t, uiFont(16), 0);
    lv_obj_t *b = lv_button_create(row);
    lv_obj_set_style_pad_hor(b, 6, 0);
    lv_obj_set_style_pad_ver(b, 0, 0);
    lv_obj_set_size(b, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_add_style(b, &s_stRow, 0);   // brown, so the amber star shows
    lv_obj_add_style(b, &s_stRowFocus, LV_STATE_FOCUS_KEY);
    makeStar(b, favIs(call));
    lv_obj_add_event_cb(b, [](lv_event_t *e) {
        lv_obj_t *btn = (lv_obj_t *)lv_event_get_current_target(e);
        const bool now = favToggle((const char *)lv_event_get_user_data(e));
        lv_obj_t *star = lv_obj_get_child(btn, 0);
        lv_label_set_text(star, now ? kStar : kStarOpen);
        lv_obj_set_style_text_color(star, now ? kAmber : kGrey, 0);
        toast(now ? "Added to favorites" : "Removed from favorites");
    }, LV_EVENT_CLICKED, call);
    lv_obj_set_user_flag(b, kUserFlagFav, true);   // found by Alt+F
    lv_group_add_obj(grp, b);
    return b;
}

String ageStr(uint32_t heardS) { return geo::formatAge(uptimeS() - heardS).c_str(); }

// ── Monitor ──────────────────────────────────────────────────────────────────

constexpr uint32_t kMonAccentMs = HAS_EINK ? 0 : 3000;   // packets that arrive while watching stay orange this long
constexpr int kMonAccentMax = 16;

struct {
    lv_obj_t *list, *note, *empty;
    lv_group_t *grp;
    uint32_t shownSeq, shownClears;
    uint32_t agesAtS;   // when the shown ages were last brought up to date
    uint32_t accSeq[kMonAccentMax], accMs[kMonAccentMax];
    uint8_t accNext;
    bool anyAccent;
} s_mon;

bool monAccented(uint32_t seq) {
    for (int i = 0; i < kMonAccentMax; i++)
        if (s_mon.accSeq[i] == seq && millis() - s_mon.accMs[i] < kMonAccentMs) return true;
    return false;
}

// Normal row colours: our own packets blue, APRS-IS dim.
void monRowColor(lv_obj_t *b) {
    if (lv_obj_get_user_flag(b, kUserFlagTx)) lv_obj_set_style_text_color(b, kOutText, 0);
    else if (lv_obj_get_user_flag(b, kUserFlagViaIs)) lv_obj_set_style_text_color(b, kDimText, 0);
}

void monExpireAccents() {
    bool still = false;
    for (uint32_t i = 0; i < lv_obj_get_child_count(s_mon.list); i++) {
        lv_obj_t *b = lv_obj_get_child(s_mon.list, i);
        if (monAccented((uint32_t)(uintptr_t)lv_obj_get_user_data(b))) {
            still = true;
            continue;
        }
        lv_obj_remove_style(b, &s_stTile, 0);
        lv_obj_remove_style(b, &s_stTileFocus, LV_STATE_FOCUS_KEY);
        monRowColor(b);
    }
    s_mon.anyAccent = still;
}

constexpr size_t kMonRows = 40;

void monRowText(const LogEntry &e, char *buf, size_t cap) {
    const String age = ageStr(e.uptimeS);
    const char *tx = e.tx ? "TX " : "", *is = e.viaIs ? "IS " : "";
    // Third-party traffic (e.g. APRS-IS messages an iGate passes to RF) leads
    // with the real sender; the station that relayed it goes last.
    if (const size_t at = gating::thirdPartyAt(e.raw))
        snprintf(buf, cap, "%s%s%s  %s  (relayed by %.*s)", tx, is, age.c_str(), e.raw + at, (int)strcspn(e.raw, ">"), e.raw);
    else
        snprintf(buf, cap, "%s%s%s  %s", tx, is, age.c_str(), e.raw);
}

// prev: the newest packet shown before; newer ones are accented.
lv_obj_t *monAddRow(const LogEntry &e, uint32_t prev) {
    char buf[300];
    monRowText(e, buf, sizeof(buf));
    lv_obj_t *b = addWrapItem(s_mon.list, s_mon.grp, buf, nullptr, nullptr);
    lv_obj_set_user_data(b, (void *)(uintptr_t)e.seq);
    if (e.tx) lv_obj_set_user_flag(b, kUserFlagTx, true);
    else if (e.viaIs) lv_obj_set_user_flag(b, kUserFlagViaIs, true);
    // Not on first open: only packets that arrive while watching.
    if (prev && e.seq > prev) {
        s_mon.accSeq[s_mon.accNext] = e.seq;
        s_mon.accMs[s_mon.accNext] = millis();
        s_mon.accNext = (s_mon.accNext + 1) % kMonAccentMax;
    }
    if (monAccented(e.seq)) {
        lv_obj_add_style(b, &s_stTile, 0);
        lv_obj_add_style(b, &s_stTileFocus, LV_STATE_FOCUS_KEY);
        s_mon.anyAccent = true;
    } else {
        monRowColor(b);
    }
    return b;
}

// Brings every row's age up to date; rows find their packet by seq, which
// counts up by one per logged packet.
void monUpdateAges() {
    s_mon.agesAtS = uptimeS();
    const uint32_t last = packetLogLastSeq();
    char buf[300];
    for (uint32_t i = 0; i < lv_obj_get_child_count(s_mon.list); i++) {
        lv_obj_t *b = lv_obj_get_child(s_mon.list, (int32_t)i);
        const uint32_t seq = (uint32_t)(uintptr_t)lv_obj_get_user_data(b);
        const LogEntry *e = packetLogAt(last - seq);
        if (!e || e->seq != seq) continue;
        lv_obj_t *l = lv_obj_get_child(b, 0);
        monRowText(*e, buf, sizeof(buf));
        if (strcmp(lv_label_get_text(l), buf)) lv_label_set_text(l, buf);
    }
}

void refreshMonitor() {
    if (!s_mon.list) return;
    if (s_mon.anyAccent) monExpireAccents();
    const uint32_t last = packetLogLastSeq();
    if (packetLogClears() != s_mon.shownClears) {   // cleared here or from the web
        s_mon.shownClears = packetLogClears();
        lv_obj_clean(s_mon.list);
        lv_obj_set_hidden(s_mon.note, true);
        lv_obj_set_hidden(s_mon.empty, false);
        s_mon.shownSeq = last;
        return;
    }
    // Between packets too (Settings > Monitor age refresh).
    if (uptimeS() - s_mon.agesAtS >= std::max<uint32_t>(g_config.monitorAgeSecs, kMonitorAgeMinSecs)) monUpdateAges();
    if (last == s_mon.shownSeq) return;
    // While the user is reading further down, don't move the list under them.
    const int at = focusedIndex(s_mon.list);
    if (at > 0) {
        lv_label_set_text_fmt(s_mon.note, "%lu new - scroll to top to update", (unsigned long)(last - s_mon.shownSeq));
        lv_obj_set_hidden(s_mon.note, false);
        return;
    }
    lv_obj_set_hidden(s_mon.note, true);
    const uint32_t prev = s_mon.shownSeq;
    s_mon.shownSeq = last;
    const size_t want = std::min(packetLogCount(), kMonRows);
    lv_obj_set_hidden(s_mon.empty, want > 0);
    // New packets go on top and the rows already shown stay, so a busy channel
    // doesn't rebuild the whole list for every packet.
    size_t add = 0;
    while (add < want && packetLogAt(add)->seq > prev) add++;
    size_t keep = want - add;
    bool reuse = lv_obj_get_child_count(s_mon.list) >= keep;
    for (size_t i = 0; reuse && i < keep; i++)
        reuse = (uintptr_t)lv_obj_get_user_data(lv_obj_get_child(s_mon.list, (int32_t)i)) == packetLogAt(add + i)->seq;
    if (!reuse) {
        lv_obj_clean(s_mon.list);
        keep = 0;
        add = want;
    }
    while (lv_obj_get_child_count(s_mon.list) > keep) lv_obj_delete(lv_obj_get_child(s_mon.list, -1));
    monUpdateAges();   // the kept rows' ages moved on
    for (size_t i = 0; i < add; i++) lv_obj_move_to_index(monAddRow(*packetLogAt(i), prev), (int32_t)i);
    // Follow the newest packet when the user was on it (or just opened the
    // list); leave the focus alone anywhere else, e.g. on Clear.
    if ((at == 0 || !prev) && want) lv_group_focus_obj(lv_obj_get_child(s_mon.list, 0));
    // The new rows joined the focus order last; put the kept ones after them.
    for (size_t i = add; i < add + keep; i++) {
        lv_obj_t *c = lv_obj_get_child(s_mon.list, (int32_t)i);
        lv_group_remove_obj(c);
        lv_group_add_obj(s_mon.grp, c);
    }
}

void openMonitor() {
    lv_group_t *grp;
    lv_obj_t *scr = newScreen(nullptr, &grp);
    s_mon = {};
    s_mon.grp = grp;
    s_mon.shownClears = packetLogClears();
    // Title with a Clear button at its right, so the button costs no extra row.
    lv_obj_t *head = lv_obj_create(scr);
    lv_obj_remove_style_all(head);
    lv_obj_set_size(head, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_all(head, 2, 0);   // room for the focus outline
    lv_obj_set_flex_flow(head, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(head, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *t = lv_label_create(head);
    lv_label_set_text(t, LV_SYMBOL_EYE_OPEN " Monitor");
    lv_obj_set_style_text_font(t, uiFont(16), 0);
    lv_obj_t *clr = lv_button_create(head);
    lv_obj_set_style_pad_hor(clr, 8, 0);
    lv_obj_set_style_pad_ver(clr, 4, 0);
    lv_obj_t *cl = lv_label_create(clr);
    lv_label_set_text(cl, LV_SYMBOL_TRASH " Clear");
    lv_obj_set_style_text_font(cl, uiFont(12), 0);
    lv_obj_add_event_cb(clr, [](lv_event_t *) {
        packetLogClear();
        refreshMonitor();   // the button is outside the list, so cleaning it here is safe
    }, LV_EVENT_CLICKED, nullptr);
    lv_group_add_obj(grp, clr);
    s_mon.note = makeNote(scr, "");
    lv_obj_set_hidden(s_mon.note, true);
    s_mon.list = makeList(scr);
    s_mon.empty = makeNote(scr, "No packets yet. Set up a connection under Settings > Connections.");
    lv_obj_set_hidden(s_mon.empty, packetLogCount() > 0);
    lv_obj_add_event_cb(scr, [](lv_event_t *) { s_mon.list = nullptr; }, LV_EVENT_DELETE, nullptr);
    pushScreen(scr, grp, refreshMonitor);
}

// ── Stations ─────────────────────────────────────────────────────────────────

lv_obj_t *s_stDetail;
char s_stDetailCall[10];

void refreshStationDetail() {
    if (!s_stDetail) return;
    const Station *s = stationDbFind(s_stDetailCall);
    if (!s) {
        lv_label_set_text(s_stDetail, "Station no longer in the list.");
        return;
    }
    const bool metric = g_config.units == Units::Metric;
    String t;
    if (s->isObject) t += String("Object from ") + s->owner + "\n";
    t += "Heard " + ageStr(s->lastHeardS) + " ago, " + String(s->packets) + " packets\n";
    t += String("Last: ") + aprs::typeName(s->lastType) + "\n";
    if (s->hasPos) {
        char buf[64];
        snprintf(buf, sizeof(buf), "Pos: %.5f, %.5f  sym %c%c\n", s->lat, s->lon, s->symTable, s->symCode);
        t += buf;
        double myLat, myLon;
        if (myPosition(myLat, myLon)) {
            const double brg = geo::bearingDeg(myLat, myLon, s->lat, s->lon);
            t += "Dist: " + String(geo::formatDistance(geo::distanceKm(myLat, myLon, s->lat, s->lon), metric).c_str()) +
                 " " + geo::compassPoint(brg) + " (" + String((int)brg) + "\xC2\xB0)\n";
        }
    }
    if (s->hasCourseSpeed)
        t += "Moving: " + String(geo::formatSpeed(s->speedKnots, metric).c_str()) + " @ " + String(s->course) + "\xC2\xB0\n";
    if (s->hasAlt) t += "Alt: " + String(geo::formatAltitude(s->altFeet, metric).c_str()) + "\n";
    if (s->hasWeather) {
        t += "WX:";
        if (s->hasTempF) t += metric ? " " + String((s->tempF - 32) * 5 / 9) + "C" : " " + String(s->tempF) + "F";
        if (s->hasWind) t += " wind " + String(s->windDir) + "\xC2\xB0/" + String(s->windMph) + "mph";
        if (s->hasHumidity) t += " " + String(s->humidity) + "%";
        if (s->hasPressure) t += " " + String(s->pressureMbar, 1) + "mb";
        t += "\n";
    }
    if (s->status[0]) t += String("Status: ") + s->status + "\n";
    if (s->comment[0]) t += String("Comment: ") + s->comment + "\n";
    if (s->relay[0]) t += String("Relayed by ") + s->relay + "\n";
    if (s->path[0]) t += String("Path: ") + s->path + "\n";
    t += String("\n") + s->lastRaw;
    lv_label_set_text(s_stDetail, t.c_str());
}

void openStationDetail(const char *call) {
    strlcpy(s_stDetailCall, call, sizeof(s_stDetailCall));
    lv_group_t *grp;
    lv_obj_t *scr = newScreen(nullptr, &grp);
    makeFavTitle(scr, grp, call, s_stDetailCall);
    // Focusable container so the d-pad can scroll long details.
    lv_obj_t *box = lv_obj_create(scr);
    lv_obj_set_width(box, lv_pct(100));
    lv_obj_set_flex_grow(box, 1);
    lv_obj_set_style_pad_all(box, 4, 0);
    lv_group_add_obj(grp, box);
    lv_obj_add_event_cb(box, [](lv_event_t *e) {
        lv_obj_t *b = (lv_obj_t *)lv_event_get_target(e);
        const uint32_t k = lv_event_get_key(e);
        if (k == LV_KEY_DOWN || k == LV_KEY_NEXT) lv_obj_scroll_by_bounded(b, 0, -40, kAnim);
        if (k == LV_KEY_UP || k == LV_KEY_PREV) lv_obj_scroll_by_bounded(b, 0, 40, kAnim);
    }, LV_EVENT_KEY, nullptr);
    s_stDetail = lv_label_create(box);
    lv_obj_set_width(s_stDetail, lv_pct(100));
    lv_label_set_long_mode(s_stDetail, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_stDetail, uiFont(12), 0);
    lv_obj_add_event_cb(scr, [](lv_event_t *) { s_stDetail = nullptr; }, LV_EVENT_DELETE, nullptr);
    pushScreen(scr, grp, refreshStationDetail);
}

void openMap() {
    lv_group_t *grp;
    lv_obj_t *scr = newScreen(nullptr, &grp);
    lv_obj_set_style_pad_hor(scr, 0, 0);
    lv_obj_set_style_pad_bottom(scr, 0, 0);
    lv_obj_set_style_pad_top(scr, kStatusH, 0);
    lv_obj_set_scrollable(scr, false);
    mapViewCreate(scr, grp, openStationDetail);
    pushScreen(scr, grp);
}

struct {
    lv_obj_t *list, *empty;
    lv_group_t *grp;
    uint32_t gen;
    uint32_t favGen;
    uint32_t lastBuildS;
    char calls[60][10];
    bool favs[60];
    uint16_t packets[60];   // per row, to spot stations heard again
    size_t shown;
    bool built;
    char accCall[kMonAccentMax][10];
    uint32_t accMs[kMonAccentMax];
    uint8_t accNext;
    bool anyAccent;
} s_sta;

bool staAccented(const char *call) {
    for (int i = 0; i < kMonAccentMax; i++)
        if (!strcmp(s_sta.accCall[i], call) && millis() - s_sta.accMs[i] < kMonAccentMs) return true;
    return false;
}

// Accent tile while accented; otherwise the brown row with an amber star and dim age.
void staRowAccent(lv_obj_t *b, bool on) {
    if (on) {
        lv_obj_add_style(b, &s_stTile, 0);
        lv_obj_add_style(b, &s_stTileFocus, LV_STATE_FOCUS_KEY);
    } else {
        lv_obj_remove_style(b, &s_stTile, 0);
        lv_obj_remove_style(b, &s_stTileFocus, LV_STATE_FOCUS_KEY);
    }
    const uint32_t n = lv_obj_get_child_count(b);
    if (n == 3) lv_obj_set_style_text_color(lv_obj_get_child(b, 0), on ? s_accentText : kAmber, 0);
    lv_obj_set_style_text_color(lv_obj_get_child(b, n - 1), on ? s_accentText : kDimText, 0);
}

void staExpireAccents() {
    bool still = false;
    for (uint32_t i = 0; i < lv_obj_get_child_count(s_sta.list); i++) {
        lv_obj_t *b = lv_obj_get_child(s_sta.list, i);
        const size_t idx = (uintptr_t)lv_obj_get_user_data(b);
        if (!idx) continue;
        if (staAccented(s_sta.calls[idx - 1])) still = true;
        else staRowAccent(b, false);
    }
    s_sta.anyAccent = still;
}

constexpr size_t kStaRows = 60;

// The rows as they'd be now: favorites first, then everyone else; each most recently heard first.
size_t stationRows(const Station **rows, bool *favs) {
    const size_t total = stationDbCount();
    size_t n = 0;
    for (int pass = 0; pass < 2; pass++) {
        for (size_t i = 0; i < total && n < kStaRows; i++) {
            const Station *s = stationDbAt(i);
            const bool fav = favIs(s->call);
            if (fav != (pass == 0)) continue;
            rows[n] = s;
            favs[n++] = fav;
        }
    }
    return n;
}

void staAccentNow(const char *call) {
    strlcpy(s_sta.accCall[s_sta.accNext], call, sizeof(s_sta.accCall[0]));
    s_sta.accMs[s_sta.accNext] = millis();
    s_sta.accNext = (s_sta.accNext + 1) % kMonAccentMax;
}

void refreshStations() {
    if (!s_sta.list) return;
    if (s_sta.anyAccent) staExpireAccents();
    // Update on new data, and every 30 s so the ages stay current.
    if (s_sta.gen == g_dataGen && s_sta.favGen == g_favGen && uptimeS() - s_sta.lastBuildS < 30) return;
    s_sta.gen = g_dataGen;
    s_sta.favGen = g_favGen;
    s_sta.lastBuildS = uptimeS();

    const Station *rows[kStaRows];
    bool favs[kStaRows];
    const size_t n = stationRows(rows, favs);
    bool same = s_sta.built && n == s_sta.shown && lv_obj_get_child_count(s_sta.list) == n;
    for (size_t i = 0; same && i < n; i++) same = favs[i] == s_sta.favs[i] && !strcmp(rows[i]->call, s_sta.calls[i]);
    if (same) {
        // Same stations in the same order: update ages and accents in place.
        for (size_t i = 0; i < n; i++) {
            lv_obj_t *b = lv_obj_get_child(s_sta.list, (int32_t)i);
            lv_obj_t *age = lv_obj_get_child(b, -1);
            const String a = ageStr(rows[i]->lastHeardS);
            if (strcmp(lv_label_get_text(age), a.c_str())) lv_label_set_text(age, a.c_str());
            if (rows[i]->packets == s_sta.packets[i]) continue;
            s_sta.packets[i] = rows[i]->packets;
            staAccentNow(rows[i]->call);
            staRowAccent(b, true);
            s_sta.anyAccent = true;
        }
        return;
    }

    char keep[10] = "";
    const int fi = focusedIndex(s_sta.list);
    if (fi >= 0) strlcpy(keep, s_sta.calls[fi], sizeof(keep));

    // Previous rows, to accent stations that are new or heard again since.
    char prevCalls[kStaRows][10];
    uint16_t prevPackets[kStaRows];
    const size_t prevN = s_sta.shown;
    memcpy(prevCalls, s_sta.calls, sizeof(prevCalls));
    memcpy(prevPackets, s_sta.packets, sizeof(prevPackets));

    lv_obj_clean(s_sta.list);
    lv_obj_t *refocus = nullptr;
    for (size_t i = 0; i < n; i++) {
        const Station *s = rows[i];
        strlcpy(s_sta.calls[i], s->call, sizeof(s_sta.calls[i]));
        s_sta.favs[i] = favs[i];
        lv_obj_t *b = addRow(s_sta.list, s_sta.grp, favs[i], s->call, ageStr(s->lastHeardS).c_str(), [](lv_event_t *e) {
            const size_t idx = (size_t)(uintptr_t)lv_event_get_user_data(e);
            openStationDetail(s_sta.calls[idx]);
        }, (void *)(uintptr_t)i);
        if (keep[0] && !strcmp(keep, s->call)) refocus = b;
        s_sta.packets[i] = s->packets;
        lv_obj_set_user_data(b, (void *)(uintptr_t)(i + 1));
        if (s_sta.built) {
            size_t j = 0;
            while (j < prevN && strcmp(prevCalls[j], s->call)) j++;
            if (j == prevN || prevPackets[j] != s->packets) staAccentNow(s->call);
        }
        if (staAccented(s->call)) {
            staRowAccent(b, true);
            s_sta.anyAccent = true;
        }
    }
    s_sta.shown = n;
    s_sta.built = true;
    if (refocus) lv_group_focus_obj(refocus);
    if (n) lv_obj_set_hidden(s_sta.empty, true);
    else lv_obj_set_hidden(s_sta.empty, false);
}

void openStations() {
    lv_group_t *grp;
    lv_obj_t *scr = newScreen(LV_SYMBOL_LIST " Stations", &grp);
    s_sta = {};
    s_sta.grp = grp;
    s_sta.empty = makeNote(scr, "No stations heard yet.");
    s_sta.list = makeList(scr);
    lv_obj_add_event_cb(scr, [](lv_event_t *) { s_sta.list = nullptr; }, LV_EVENT_DELETE, nullptr);
    pushScreen(scr, grp, refreshStations);
}

// ── Messages ─────────────────────────────────────────────────────────────────

String s_pendingThread;   // opened from uiLoop (after leaving the compose screen)

lv_obj_t *makeInput(lv_obj_t *parent, lv_group_t *grp, const char *placeholder, uint32_t maxLen) {
    lv_obj_t *ta = lv_textarea_create(parent);
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_placeholder_text(ta, placeholder);
    lv_textarea_set_max_length(ta, maxLen);
    lv_obj_set_width(ta, lv_pct(100));
    lv_group_add_obj(grp, ta);
    oskAttach(ta);
    return ta;
}

// Settings forms: a small label above a one-line text field.
lv_obj_t *formField(lv_obj_t *scr, lv_group_t *grp, const char *label, const char *placeholder, uint32_t maxLen,
                    const String &value) {
    lv_obj_t *l = lv_label_create(scr);
    lv_obj_set_style_text_font(l, uiFont(12), 0);
    lv_label_set_text(l, label);
    lv_obj_t *ta = makeInput(scr, grp, placeholder, maxLen);
    lv_textarea_set_text(ta, value.c_str());
    return ta;
}

lv_obj_t *formButton(lv_obj_t *parent, lv_group_t *grp, const char *text, lv_event_cb_t cb) {
    lv_obj_t *b = lv_button_create(parent);
    lv_label_set_text(lv_label_create(b), text);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, nullptr);
    lv_group_add_obj(grp, b);
    return b;
}

lv_obj_t *formCheckbox(lv_obj_t *parent, lv_group_t *grp, const char *text, bool checked) {
    lv_obj_t *cb = lv_checkbox_create(parent);
    lv_checkbox_set_text(cb, text);
    lv_obj_set_style_pad_ver(cb, 4, 0);
    lv_obj_set_state(cb, LV_STATE_CHECKED, checked);
    lv_group_add_obj(grp, cb);
    return cb;
}

bool isChecked(lv_obj_t *o) { return lv_obj_has_state(o, LV_STATE_CHECKED); }

// The whole field as a number in lo..hi; else false with a reason in err.
bool fieldLong(lv_obj_t *ta, const char *name, long lo, long hi, long &out, String &err) {
    const char *s = lv_textarea_get_text(ta);
    char *end;
    const long v = strtol(s, &end, 10);
    if (!*s || *end || v < lo || v > hi) {
        err = String(name) + " must be " + String(lo) + " to " + String(hi);
        return false;
    }
    out = v;
    return true;
}

bool fieldDouble(lv_obj_t *ta, const char *name, double &out, String &err) {
    const char *s = lv_textarea_get_text(ta);
    char *end;
    const double v = strtod(s, &end);
    if (!*s || *end) {
        err = String(name) + " must be a number";
        return false;
    }
    out = v;
    return true;
}

// Sets a list item's text only when it changed (refresh functions run every second).
void setItemText(lv_obj_t *item, const String &text) {
    lv_obj_t *l = lv_obj_get_child(item, 1);
    if (l && strcmp(lv_label_get_text(l), text.c_str())) lv_label_set_text(l, text.c_str());
}

// ── Quick messages ───────────────────────────────────────────────────────────

struct {
    lv_obj_t *bg, *target;
    lv_group_t *grp;
} s_qm;
volatile int s_pendingQuick = -2;   // -2 none, -1 cancel, else the picked index

void openQuickPicker(lv_obj_t *target) {
    if (s_qm.bg) return;
    oskHide();
    s_qm.target = target;
    s_qm.bg = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_qm.bg, lv_pct(100), lv_display_get_vertical_resolution(lv_display_get_default()) - kStatusH);
    lv_obj_align(s_qm.bg, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_radius(s_qm.bg, 0, 0);
    lv_obj_set_style_border_width(s_qm.bg, 0, 0);
    lv_obj_set_style_bg_color(s_qm.bg, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_qm.bg, HAS_EINK ? LV_OPA_TRANSP : LV_OPA_70, 0);
    lv_obj_set_scrollable(s_qm.bg, false);
    // Tapping the backdrop cancels.
    lv_obj_add_event_cb(s_qm.bg, [](lv_event_t *e) {
        if (lv_event_get_target(e) == lv_event_get_current_target(e)) s_pendingQuick = -1;
    }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *box = lv_obj_create(s_qm.bg);
    modalBoxStyle(box);
    lv_obj_set_size(box, lv_pct(94), LV_SIZE_CONTENT);
    lv_obj_set_style_max_height(box, lv_pct(96), 0);
    lv_obj_center(box);
    lv_obj_set_style_pad_all(box, 6, 0);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(box, 4, 0);
    lv_obj_t *title = lv_label_create(box);
    lv_label_set_text(title, LV_SYMBOL_LIST " Quick messages");

    s_qm.grp = lv_group_create();
    lv_obj_t *list = makeListBox(box);
    lv_obj_set_size(list, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_max_height(list, 170, 0);
    lv_obj_set_style_pad_all(list, 0, 0);
    for (size_t i = 0; i < AppConfig::kQuickMsgCount; i++) {
        if (!g_config.quickMsgs[i].length()) continue;
        addWrapItem(list, s_qm.grp, g_config.quickMsgs[i].c_str(),
                    [](lv_event_t *e) { s_pendingQuick = (int)(uintptr_t)lv_event_get_user_data(e); },
                    (void *)(uintptr_t)i, uiFont(14));
    }
    if (!lv_obj_get_child_count(list))
        makeNote(box, "No quick messages set. Add them under Settings > Quick messages or in the web config.");
    lv_obj_t *cancel = lv_button_create(box);
    lv_label_set_text(lv_label_create(cancel), "Cancel");
    lv_obj_add_event_cb(cancel, [](lv_event_t *) { s_pendingQuick = -1; }, LV_EVENT_CLICKED, nullptr);
    lv_group_add_obj(s_qm.grp, cancel);

    lv_group_set_default(s_qm.grp);
    lv_indev_set_group(keyboardIndev(), s_qm.grp);
}

// Called from uiLoop, never from an event callback (it deletes objects).
void closeQuickPicker(int pick) {
    if (!s_qm.bg) return;
    lv_obj_delete(s_qm.bg);
    lv_group_delete(s_qm.grp);
    lv_group_t *g = s_stack[s_depth - 1].grp;
    lv_group_set_default(g);
    lv_indev_set_group(keyboardIndev(), g);
    if (pick >= 0 && pick < (int)AppConfig::kQuickMsgCount) lv_textarea_set_text(s_qm.target, g_config.quickMsgs[pick].c_str());
    lv_group_focus_obj(s_qm.target);
    s_qm = {};
}

// ── Spell suggestions ────────────────────────────────────────────────────────
// camillia-mt's spell row. Finish a word in a message field (a space or
// punctuation after it) and, if the word is not in the list, a row of what it
// might have been opens above the field. The word as typed is the first cell,
// so leaving the row alone changes nothing. Tab, Up/Down (the wheel on the
// Pager) step through it, swapping the word in place; Enter keeps the choice
// (untouched, Enter still sends); Back closes it; any other key closes it and
// does its own job, so typing straight on is never slowed down. Tap a cell to
// take it. Callsigns (capitals, digits) are never checked.

struct {
    lv_obj_t *box, *ta;                              // the row, the field it edits
    lv_obj_t *cells[spell::kMaxSuggest + 1];
    char opts[spell::kMaxSuggest + 1][spell::kMaxWord + 1];
    int count, idx;                                  // options (the typed word included), the chosen one
    uint32_t wordByte, wordChar;                     // where the word starts, in bytes and in characters
    uint32_t prevLen;                                // ta's byte length last seen
    bool editing;                                    // our own edit: ignore its VALUE_CHANGED
} s_spell;

void spellBoxHide() {
    // Async: a tap on a cell closes the row from the cell's own event.
    if (s_spell.box) lv_obj_delete_async(s_spell.box);
    s_spell.box = nullptr;
    s_spell.count = 0;
    for (auto &c : s_spell.cells) c = nullptr;
}

bool spellBoxVisible() { return s_spell.count > 0 && s_spell.box && s_spell.ta; }

void spellBoxHighlight() {
    for (int i = 0; i < s_spell.count; i++) {
        lv_obj_t *c = s_spell.cells[i];
        if (!c) continue;
        const bool sel = i == s_spell.idx;
        lv_obj_set_style_bg_opa(c, sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
#if HAS_EINK
        lv_obj_set_style_bg_color(c, lv_color_black(), 0);
        lv_obj_set_style_text_color(lv_obj_get_child(c, 0), sel ? lv_color_white() : lv_color_black(), 0);
#else
        // The typed word dimmer: it is the "no thanks", not a suggestion.
        lv_obj_set_style_text_color(lv_obj_get_child(c, 0),
                                    sel ? s_accentText : i == 0 ? lv_color_hex(0xa7b0bc) : lv_color_white(), 0);
#endif
    }
}

uint32_t spellCursorByte(lv_obj_t *ta, const char *t) {
    uint32_t chars = lv_textarea_get_cursor_pos(ta), i = 0;
    while (t[i] && chars > 0) {
        i++;
        while (t[i] && ((uint8_t)t[i] & 0xC0) == 0x80) i++;
        chars--;
    }
    return i;
}

// Swaps the word for option idx. The word sits just behind the space or
// punctuation that opened the row; if it is no longer there, the row has
// nothing left to edit.
void spellReplaceWith(int idx) {
    if (!spellBoxVisible() || idx == s_spell.idx) return;
    const char *t = lv_textarea_get_text(s_spell.ta);
    const char *cur = s_spell.opts[s_spell.idx];
    const size_t curLen = strlen(cur);
    if (strlen(t) < s_spell.wordByte + curLen || memcmp(t + s_spell.wordByte, cur, curLen) != 0) {
        spellBoxHide();
        return;
    }
    const char *next = s_spell.opts[idx];
    s_spell.editing = true;
    lv_textarea_set_cursor_pos(s_spell.ta, (int32_t)(s_spell.wordChar + curLen));
    for (size_t i = 0; i < curLen; i++) lv_textarea_delete_char(s_spell.ta);
    lv_textarea_add_text(s_spell.ta, next);
    // Back past the space or punctuation, where the caret was.
    lv_textarea_set_cursor_pos(s_spell.ta, (int32_t)(s_spell.wordChar + strlen(next) + 1));
    s_spell.editing = false;
    s_spell.prevLen = strlen(lv_textarea_get_text(s_spell.ta));
    s_spell.idx = idx;
    spellBoxHighlight();
}

void spellBoxShow(lv_obj_t *ta) {
    const int pad = 3;
    s_spell.box = lv_obj_create(lv_layer_top());
    lv_obj_t *box = s_spell.box;
    lv_obj_remove_style_all(box);
    lv_obj_set_scrollable(box, false);
    lv_obj_set_style_bg_color(box, g_config.theme == UiTheme::Light ? lv_color_hex(0x2a313b) : kBarBg, 0);
    lv_obj_set_style_border_color(box, kAmber, 0);
#if HAS_EINK
    lv_obj_set_style_bg_color(box, lv_color_white(), 0);
    lv_obj_set_style_border_color(box, lv_color_black(), 0);
#endif
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(box, 1, 0);
    lv_obj_set_style_radius(box, 8, 0);
    lv_obj_set_style_pad_all(box, pad, 0);
    lv_obj_set_style_pad_column(box, pad, 0);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_ROW);
    lv_obj_set_size(box, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    for (int i = 0; i < s_spell.count; i++) {
        lv_obj_t *c = lv_button_create(box);
        // For tapping and the keys above, never for focus.
        lv_group_remove_obj(c);
        lv_obj_set_style_pad_hor(c, 8, 0);
        lv_obj_set_style_pad_ver(c, 4, 0);
        lv_obj_set_style_shadow_width(c, 0, 0);
        lv_obj_set_style_border_width(c, 0, 0);
        lv_obj_add_event_cb(c, [](lv_event_t *e) {
            spellReplaceWith((int)(intptr_t)lv_event_get_user_data(e));
            spellBoxHide();
        }, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_t *l = lv_label_create(c);
        lv_obj_set_style_text_font(l, uiFont(14), 0);
        lv_label_set_text(l, s_spell.opts[i]);
        lv_obj_center(l);
        s_spell.cells[i] = c;
    }
    // Long words on a narrow panel: drop suggestions from the end until the
    // row fits, keeping the typed word and at least one suggestion.
    const int32_t dw = lv_display_get_horizontal_resolution(lv_display_get_default());
    lv_obj_update_layout(box);
    while (s_spell.count > 2 && lv_obj_get_width(box) > dw - 8) {
        s_spell.count--;
        lv_obj_delete(s_spell.cells[s_spell.count]);
        s_spell.cells[s_spell.count] = nullptr;
        lv_obj_update_layout(box);
    }
    spellBoxHighlight();
    // Above the field, below it when there is no room under the status bar.
    lv_area_t fa;
    lv_obj_get_coords(ta, &fa);
    const int32_t bh = lv_obj_get_height(box);
    int32_t y = fa.y1 - bh - 4;
    if (y < kStatusH) y = fa.y2 + 4;
    lv_obj_set_pos(box, (dw - lv_obj_get_width(box)) / 2, y);
    lv_obj_move_foreground(box);
}

bool spellIsWordChar(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '\''; }

// What ends a word and so gets it checked.
bool spellIsBoundary(char c) {
    return c == ' ' || c == ',' || c == '.' || c == '!' || c == '?' || c == ';' || c == ':' || c == ')' || c == '"';
}

void onSpellFieldChanged(lv_event_t *e) {
    if (s_spell.editing) return;
    lv_obj_t *ta = (lv_obj_t *)lv_event_get_target(e);
    const char *t = lv_textarea_get_text(ta);
    const uint32_t len = strlen(t);
    const uint32_t prevLen = ta == s_spell.ta ? s_spell.prevLen : len;
    s_spell.ta = ta;
    s_spell.prevLen = len;
    spellBoxHide();
    // One byte more than last time: a key typed. A paste, a quick message or a
    // delete never opens the row.
    if (len != prevLen + 1 || !g_config.spellCheck) return;
    const uint32_t cur = spellCursorByte(ta, t);
    if (cur < 3 || !spellIsBoundary(t[cur - 1])) return;
    const uint32_t end = cur - 1;
    uint32_t start = end;
    while (start > 0 && spellIsWordChar(t[start - 1])) start--;
    // Only a word that stands on its own: not the tail of a callsign, a number or a URL.
    if (start > 0 && t[start - 1] != ' ' && t[start - 1] != '(' && t[start - 1] != '"') return;
    const size_t n = end - start;
    if (!spell::shouldCheck(t + start, n)) return;
    const spell::Dict &d = spell::english();
    if (spell::known(d, t + start, n)) return;
    const uint32_t t0 = micros();
    char found[spell::kMaxSuggest][spell::kMaxWord + 1];
    const int nf = spell::suggest(d, t + start, n, found, spell::kMaxSuggest);
    Serial.printf("[spell] \"%.*s\": %d suggestion(s) in %lu us\n", (int)n, t + start, nf,
                  (unsigned long)(micros() - t0));
    memcpy(s_spell.opts[0], t + start, n);
    s_spell.opts[0][n] = '\0';
    s_spell.count = 1;
    // Only what still fits the field.
    const uint32_t maxLen = lv_textarea_get_max_length(ta);
    for (int i = 0; i < nf; i++) {
        if (maxLen && len - n + strlen(found[i]) > maxLen) continue;
        memcpy(s_spell.opts[s_spell.count++], found[i], sizeof(found[i]));
    }
    if (s_spell.count < 2) {
        s_spell.count = 0;
        return;
    }
    s_spell.idx = 0;
    s_spell.wordByte = start;
    // The word and the character after it are ASCII.
    s_spell.wordChar = lv_textarea_get_cursor_pos(ta) - (uint32_t)(n + 1);
    spellBoxShow(ta);
}

void spellAttach(lv_obj_t *ta) {
    lv_obj_add_event_cb(ta, onSpellFieldChanged, LV_EVENT_VALUE_CHANGED, nullptr);
    lv_obj_add_event_cb(ta, [](lv_event_t *e) {
        lv_obj_t *t = (lv_obj_t *)lv_event_get_target(e);
        s_spell.ta = t;
        s_spell.prevLen = strlen(lv_textarea_get_text(t));
    }, LV_EVENT_FOCUSED, nullptr);
    lv_obj_add_event_cb(ta, [](lv_event_t *e) {
        if (lv_event_get_target(e) == s_spell.ta) spellBoxHide();
    }, LV_EVENT_DEFOCUSED, nullptr);
    lv_obj_add_event_cb(ta, [](lv_event_t *e) {
        if (lv_event_get_target(e) != s_spell.ta) return;
        spellBoxHide();
        s_spell.ta = nullptr;
    }, LV_EVENT_DELETE, nullptr);
}

// Keyboard keys (keys.h codes) while the row is up; true when the key was the row's.
bool spellHandleKey(uint8_t k) {
    if (!spellBoxVisible()) return false;
    const int n = s_spell.count;
    switch (k) {
        // The row runs left to right, so Left/Right step through it. The
        // Pager's only arrows are its wheel's Up/Down, so there they do too;
        // elsewhere Up/Down close the row and act as usual.
        case RK_TAB:
        case RK_RIGHT:
#if defined(DEVICE_TLORA_PAGER)
        case RK_DOWN:
#endif
            spellReplaceWith((s_spell.idx + 1) % n);
            return true;
        case RK_LEFT:
#if defined(DEVICE_TLORA_PAGER)
        case RK_UP:
#endif
            spellReplaceWith((s_spell.idx + n - 1) % n);
            return true;
        case RK_ENTER: {
            // Only when the row has been used. Untouched, Enter still sends.
            const bool used = s_spell.idx != 0;
            spellBoxHide();
            return used;
        }
        case RK_BACK:
            spellBoxHide();
            return true;
        default:
            spellBoxHide();
            return false;
    }
}

// Text input with a quick-message button: on its left on touch boards, on its
// right on keypad-only ones, where Right at the end of the text moves to it.
// Touch boards also get a send button on the right; it fires the input's
// LV_EVENT_READY, as Enter does, so callers send from that one event.
lv_obj_t *makeMessageInput(lv_obj_t *parent, lv_group_t *grp, const char *placeholder) {
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_pad_column(row, 4, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_scrollable(row, false);
    auto makeBtn = [&]() {
        lv_obj_t *b = lv_button_create(row);
        lv_obj_set_style_pad_hor(b, 8, 0);
        lv_label_set_text(lv_label_create(b), LV_SYMBOL_LIST);
        lv_group_add_obj(grp, b);
        return b;
    };
#if HAS_TOUCH
    lv_obj_t *btn = makeBtn();
#endif
    lv_obj_t *ta = makeInput(row, grp, placeholder, 67);
    lv_obj_set_width(ta, LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(ta, 1);
    spellAttach(ta);
#if HAS_TOUCH
    // For tapping only: kept out of the focus group so keyboard navigation is unchanged.
    lv_obj_t *send = lv_button_create(row);
    lv_obj_set_style_pad_hor(send, 8, 0);
    lv_label_set_text(lv_label_create(send), LV_SYMBOL_RIGHT);
    lv_obj_add_event_cb(send, [](lv_event_t *e) {
        lv_obj_send_event((lv_obj_t *)lv_event_get_user_data(e), LV_EVENT_READY, nullptr);
    }, LV_EVENT_CLICKED, ta);
#else
    lv_obj_t *btn = makeBtn();
    // Preprocess: decide before the textarea moves its cursor.
    lv_obj_add_event_cb(ta, [](lv_event_t *e) {
        if (lv_event_get_key(e) != LV_KEY_RIGHT) return;
        lv_obj_t *t = (lv_obj_t *)lv_event_get_current_target(e);
        if (lv_textarea_get_cursor_pos(t) < lv_text_get_encoded_length(lv_textarea_get_text(t))) return;
        lv_event_stop_processing(e);
        lv_group_focus_obj((lv_obj_t *)lv_event_get_user_data(e));
    }, (lv_event_code_t)(LV_EVENT_KEY | LV_EVENT_PREPROCESS), btn);
#endif
    lv_obj_add_event_cb(btn, [](lv_event_t *e) { openQuickPicker((lv_obj_t *)lv_event_get_user_data(e)); },
                        LV_EVENT_CLICKED, ta);
    return ta;
}

const char *kCallChars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-";

struct {
    lv_obj_t *list, *input;
    lv_group_t *grp;
    char peer[10];
    uint32_t gen;
    uint32_t sig;
    uint32_t seqs[150];
} s_thr;

void sendFromThread() {
    const char *txt = lv_textarea_get_text(s_thr.input);
    if (!txt[0]) return;
    String err;
    if (messagesSend(s_thr.peer, txt, err)) lv_textarea_set_text(s_thr.input, "");
    else toast("Not sent: " + err);
}

// ── Message details ──────────────────────────────────────────────────────────

// What an APRS-IS path's q construct says about who put the packet on the net.
String isOrigin(const char *path) {
    const char *q = strstr(path, "qA");
    if (!q || !q[2] || q[3] != ',') return "";
    const String by = q + 4;
    switch (q[2]) {
        case 'R': case 'O': case 'r': return "Heard on RF by igate " + by;
        case 'C': case 'X': case 'U': return "Sent straight to server " + by;
        case 'S': return "Relayed by server " + by;
        default: return "Entered APRS-IS at " + by;
    }
}

void openMessageDetail(const ChatMsg &m) {
    String t = String(m.outgoing ? "To: " : "From: ") + m.peer + "\n";
    if (m.epoch) {
        struct tm tm;
        localtime_r(&m.epoch, &tm);
        char buf[32];
        strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm);
        t += String(m.outgoing ? "Sent: " : "Received: ") + buf + "\n";
    } else if (m.uptimeS) {
        t += String(m.outgoing ? "Sent " : "Received ") + ageStr(m.uptimeS) + " ago\n";
    }
    if (m.outgoing) {
        t += String("State: ") + msgStateName(m.state) + ", " + String(m.tries) + (m.tries == 1 ? " try\n" : " tries\n");
    } else {
        t += String("Arrived via: ") + msgViaName(m.via) + "\n";
        if (m.via == MsgVia::AprsIs) {
            const String o = isOrigin(m.path);
            if (o.length()) t += o + "\n";
        } else if (m.via != MsgVia::Unknown) {
            if (m.relay[0]) t += String("Gated from APRS-IS to RF by ") + m.relay + "\n";
            t += strchr(m.path, '*') ? "Digipeated\n" : "Heard direct\n";
        }
        if (m.path[0]) t += String("Path: ") + m.path + "\n";
    }
    t += m.msgId[0] ? String("Message ID: ") + m.msgId + (m.outgoing ? "\n" : " (acked by us)\n")
                    : String("No message ID (no ack requested)\n");
    t += String("\n") + m.text;

    lv_group_t *grp;
    lv_obj_t *scr = newScreen(LV_SYMBOL_ENVELOPE " Message details", &grp);
    lv_obj_t *box = lv_obj_create(scr);
    lv_obj_set_width(box, lv_pct(100));
    lv_obj_set_flex_grow(box, 1);
    lv_obj_set_style_pad_all(box, 4, 0);
    lv_group_add_obj(grp, box);
    lv_obj_add_event_cb(box, [](lv_event_t *e) {
        lv_obj_t *b = (lv_obj_t *)lv_event_get_target(e);
        const uint32_t k = lv_event_get_key(e);
        if (k == LV_KEY_DOWN || k == LV_KEY_NEXT) lv_obj_scroll_by_bounded(b, 0, -40, kAnim);
        if (k == LV_KEY_UP || k == LV_KEY_PREV) lv_obj_scroll_by_bounded(b, 0, 40, kAnim);
    }, LV_EVENT_KEY, nullptr);
    lv_obj_t *l = lv_label_create(box);
    lv_obj_set_width(l, lv_pct(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(l, uiFont(12), 0);
    lv_label_set_text(l, t.c_str());
    pushScreen(scr, grp);
}

void refreshThread() {
    if (!s_thr.list) return;
    if (s_thr.gen == g_msgGen) return;
    messagesMarkRead(s_thr.peer);
    s_thr.gen = g_msgGen;
    // Rebuild only if something shown changed (a resend, for one, changes nothing here).
    Sig sig;
    for (size_t i = 0, n = 0; i < messagesCount() && n < 150; i++) {
        const ChatMsg *m = messagesAt(i);
        if (strcasecmp(m->peer, s_thr.peer)) continue;
        sig.add(m->seq);
        sig.add((uint32_t)m->outgoing);
        sig.add((uint32_t)m->state);
        sig.add(m->text);
        n++;
    }
    if (sig.get() == s_thr.sig) return;
    s_thr.sig = sig.get();
    const bool inputFocused = lv_group_get_focused(s_thr.grp) == s_thr.input;
    lv_obj_clean(s_thr.list);
    size_t n = 0;
    for (size_t i = 0; i < messagesCount(); i++) {
        const ChatMsg *m = messagesAt(i);
        if (strcasecmp(m->peer, s_thr.peer)) continue;
        String line = m->text;
        if (m->outgoing) {
            const char *st = m->state == MsgState::Acked      ? LV_SYMBOL_OK
                             : m->state == MsgState::Pending  ? "..."
                             : m->state == MsgState::Rejected ? LV_SYMBOL_CLOSE " rejected"
                                                              : LV_SYMBOL_CLOSE " not delivered, press to retry";
            line = String("You: ") + line + "  " + st;
        }
        s_thr.seqs[n] = m->seq;
        lv_obj_t *b = addWrapItem(s_thr.list, s_thr.grp, line.c_str(), [](lv_event_t *e) {
            const uint32_t seq = s_thr.seqs[(size_t)(uintptr_t)lv_event_get_user_data(e)];
            String err;
            for (size_t i = 0; i < messagesCount(); i++) {
                const ChatMsg *m = messagesAt(i);
                if (m->seq != seq) continue;
                // A failed send retries; anything else shows its details.
                if (m->state == MsgState::Failed) messagesRetry(seq, err);
                else openMessageDetail(*m);
                break;
            }
        }, (void *)(uintptr_t)n);
        if (m->outgoing) lv_obj_set_style_text_color(b, kOutText, 0);
        if (++n == 150) break;
    }
    // Keep the input row (input and quick-message button) last in the focus order.
    lv_obj_t *row = lv_obj_get_parent(s_thr.input);
    lv_obj_t *prevFocus = lv_group_get_focused(s_thr.grp);
    const bool rowFocused = prevFocus && lv_obj_get_parent(prevFocus) == row;
    for (uint32_t i = 0; i < lv_obj_get_child_count(row); i++) {
        lv_obj_t *c = lv_obj_get_child(row, i);
        lv_group_remove_obj(c);
        lv_group_add_obj(s_thr.grp, c);
    }
    if (rowFocused) lv_group_focus_obj(prevFocus);
    else if (inputFocused || !lv_group_get_focused(s_thr.grp)) lv_group_focus_obj(s_thr.input);
    if (n) lv_obj_scroll_to_view(lv_obj_get_child(s_thr.list, n - 1), LV_ANIM_OFF);
}

void openThread(const char *peer) {
    strlcpy(s_thr.peer, peer, sizeof(s_thr.peer));
    lv_group_t *grp;
    lv_obj_t *scr = newScreen(nullptr, &grp);
    s_thr.grp = grp;
    s_thr.gen = 0;
    s_thr.sig = 0;
    lv_obj_t *fav = makeFavTitle(scr, grp, (String(LV_SYMBOL_ENVELOPE " ") + peer).c_str(), s_thr.peer);
    s_thr.list = makeList(scr);
    s_thr.input = makeMessageInput(scr, grp, "Type, Enter to send");
    // Left from an empty input goes up to the star.
    lv_obj_add_event_cb(s_thr.input, [](lv_event_t *e) {
        if (lv_event_get_key(e) != LV_KEY_LEFT) return;
        if (lv_textarea_get_text((lv_obj_t *)lv_event_get_current_target(e))[0]) return;
        lv_event_stop_processing(e);
        lv_group_focus_obj((lv_obj_t *)lv_event_get_user_data(e));
    }, (lv_event_code_t)(LV_EVENT_KEY | LV_EVENT_PREPROCESS), fav);
    lv_obj_add_event_cb(s_thr.input, [](lv_event_t *) { sendFromThread(); }, LV_EVENT_READY, nullptr);
    lv_obj_add_event_cb(scr, [](lv_event_t *) { s_thr.list = nullptr; }, LV_EVENT_DELETE, nullptr);
    pushScreen(scr, grp, refreshThread);
    lv_group_focus_obj(s_thr.input);
}

struct {
    lv_obj_t *to, *text;
} s_new;

void sendNew() {
    String to = lv_textarea_get_text(s_new.to);
    to.trim();
    to.toUpperCase();
    String err;
    if (!messagesSend(to, lv_textarea_get_text(s_new.text), err)) {
        toast("Not sent: " + err);
        return;
    }
    s_pendingThread = to;   // swap this screen for the conversation
}

void openNewMessage(const char *to = "") {
    lv_group_t *grp;
    lv_obj_t *scr = newScreen(LV_SYMBOL_EDIT " New message", &grp);
    s_new.to = makeInput(scr, grp, "To (callsign)", 9);
    lv_textarea_set_accepted_chars(s_new.to, kCallChars);
    lv_textarea_set_text(s_new.to, to);
    s_new.text = makeMessageInput(scr, grp, "Message");
    lv_obj_add_event_cb(s_new.to, [](lv_event_t *) { lv_group_focus_obj(s_new.text); }, LV_EVENT_READY, nullptr);
    lv_obj_add_event_cb(s_new.text, [](lv_event_t *) { sendNew(); }, LV_EVENT_READY, nullptr);
    lv_obj_t *b = lv_button_create(scr);
    lv_obj_set_width(b, lv_pct(100));
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, LV_SYMBOL_UPLOAD " Send");
    lv_obj_center(l);
    lv_obj_add_event_cb(b, [](lv_event_t *) { sendNew(); }, LV_EVENT_CLICKED, nullptr);
    lv_group_add_obj(grp, b);
    makeNote(scr, "Up/down moves between fields. Max 67 characters.");
    pushScreen(scr, grp);
    lv_group_focus_obj(to[0] ? s_new.text : s_new.to);
}

// ── Choice modal ─────────────────────────────────────────────────────────────
// A title, one button per option and Cancel, and optionally a radio-style
// option (s_choiceToggle, off to start). The pick is acted on from uiLoop, after the
// modal is gone; Back or Cancel picks nothing.

typedef void (*ChoiceFn)(int pick);
struct ChoiceOpt {
    const char *label;
    bool danger;
};
struct {
    lv_obj_t *bg;
    lv_group_t *grp;
    ChoiceFn fn;
} s_choice;
volatile int s_pendingChoice = -2;   // -2 none, -1 cancel, else the option index
bool s_choiceToggle;

// focus: the option focused first; -1 focuses Cancel (for confirmations).
// grid: options two to a row (Cancel still spans the box).
void openChoice(const char *title, const char *note, const ChoiceOpt *opts, int n, ChoiceFn fn, int focus = 0,
                const char *toggle = nullptr, bool grid = false) {
    if (s_choice.bg) return;
    oskHide();
    s_choice.fn = fn;
    s_choiceToggle = false;
    s_choice.bg = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_choice.bg, lv_pct(100), lv_display_get_vertical_resolution(lv_display_get_default()) - kStatusH);
    lv_obj_align(s_choice.bg, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_radius(s_choice.bg, 0, 0);
    lv_obj_set_style_border_width(s_choice.bg, 0, 0);
    lv_obj_set_style_bg_color(s_choice.bg, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_choice.bg, HAS_EINK ? LV_OPA_TRANSP : LV_OPA_70, 0);
    lv_obj_set_scrollable(s_choice.bg, false);
    // Tapping the backdrop cancels.
    lv_obj_add_event_cb(s_choice.bg, [](lv_event_t *e) {
        if (lv_event_get_target(e) == lv_event_get_current_target(e)) s_pendingChoice = -1;
    }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *box = lv_obj_create(s_choice.bg);
    modalBoxStyle(box);
    lv_obj_set_size(box, lv_pct(80), LV_SIZE_CONTENT);
    lv_obj_set_style_max_height(box, lv_pct(96), 0);
    lv_obj_center(box);
    lv_obj_set_style_pad_all(box, 8, 0);
    lv_obj_set_flex_flow(box, grid ? LV_FLEX_FLOW_ROW_WRAP : LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(box, 6, 0);
    lv_obj_set_style_pad_column(box, 6, 0);
    lv_obj_t *t = lv_label_create(box);
    lv_obj_set_width(t, lv_pct(100));
    lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
    lv_label_set_text(t, title);
    if (note) makeNote(box, note);

    s_choice.grp = lv_group_create();
    if (toggle) {
        lv_obj_t *cb = lv_checkbox_create(box);
        lv_checkbox_set_text(cb, toggle);
        lv_obj_set_width(cb, lv_pct(100));
        lv_obj_set_style_pad_ver(cb, 6, 0);
        // Round and filled when chosen: a radio button (LVGL's own example).
        lv_obj_set_style_radius(cb, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
        lv_obj_set_style_bg_image_src(cb, nullptr, LV_PART_INDICATOR | LV_STATE_CHECKED);
        lv_obj_add_event_cb(cb, [](lv_event_t *e) {
            s_choiceToggle = lv_obj_has_state((lv_obj_t *)lv_event_get_target(e), LV_STATE_CHECKED);
        }, LV_EVENT_VALUE_CHANGED, nullptr);
        lv_group_add_obj(s_choice.grp, cb);
    }
    if (grid) lv_obj_update_layout(box);
    lv_obj_t *focusBtn = nullptr;
    for (int i = 0; i <= n; i++) {
        lv_obj_t *b = lv_button_create(box);
        if (grid && i < n) {
            // Two per row: half the content width less half the column gap.
            lv_obj_set_width(b, (lv_obj_get_content_width(box) - 6) / 2);
            lv_obj_set_height(b, 56);
        } else {
            lv_obj_set_width(b, lv_pct(100));
        }
        lv_obj_t *bl = lv_label_create(b);
        lv_label_set_text(bl, i < n ? opts[i].label : "Cancel");
        if (grid) lv_obj_center(bl);
        if (i < n && opts[i].danger && !HAS_EINK) lv_obj_set_style_bg_color(b, lv_palette_main(LV_PALETTE_RED), 0);
        lv_obj_add_event_cb(b, [](lv_event_t *e) {
            s_pendingChoice = (int)(intptr_t)lv_event_get_user_data(e);
        }, LV_EVENT_CLICKED, (void *)(intptr_t)(i < n ? i : -1));
        lv_group_add_obj(s_choice.grp, b);
        if (i == (focus < 0 ? n : focus)) focusBtn = b;
    }
    lv_group_set_default(s_choice.grp);
    lv_indev_set_group(keyboardIndev(), s_choice.grp);
    if (focusBtn) lv_group_focus_obj(focusBtn);
}

// Called from uiLoop, never from an event callback (it deletes objects).
void closeChoice(int pick) {
    if (!s_choice.bg) return;
    const ChoiceFn fn = s_choice.fn;
    lv_obj_delete(s_choice.bg);
    lv_group_delete(s_choice.grp);
    s_choice = {};
    lv_group_t *g = s_stack[s_depth - 1].grp;
    lv_group_set_default(g);
    lv_indev_set_group(keyboardIndev(), g);
    if (pick >= 0 && fn) fn(pick);
}

// ── Messages ─────────────────────────────────────────────────────────────────

struct {
    lv_obj_t *list;
    lv_group_t *grp;
    uint32_t gen;
    uint32_t favGen;
    uint32_t lastBuildS;
    uint32_t sig;
    char peers[40][10];
    char picked[10];   // the conversation a long press opened the menu for
    char refocus[10];  // after a star toggle moved it, focus this conversation
} s_msgs;

void openThreadMenu(size_t idx) {
    strlcpy(s_msgs.picked, s_msgs.peers[idx], sizeof(s_msgs.picked));
    static const ChoiceOpt kOpts[] = {{LV_SYMBOL_OK " Mark as read", false}, {LV_SYMBOL_TRASH " Delete", true}};
    openChoice(s_msgs.picked, nullptr, kOpts, 2, [](int pick) {
        if (pick == 0) {
            messagesMarkRead(s_msgs.picked);
        } else {
            messagesDeleteThread(s_msgs.picked);
            toast(String("Deleted conversation with ") + s_msgs.picked);
        }
        updateMsgIcon();
    });
}

void confirmDeleteAll() {
    static const ChoiceOpt kOpts[] = {{LV_SYMBOL_TRASH " Delete all", true}};
    openChoice("Delete all messages?", "Conversations are removed from the SD card too. This can't be undone.",
               kOpts, 1, [](int) {
                   if (s_choiceToggle) {
                       messagesDeleteAll();
                       toast("All messages deleted");
                   } else {
                       for (const ChatThread &t : messagesThreads())
                           if (!favIs(t.peer.c_str())) messagesDeleteThread(t.peer);
                       toast("Messages deleted; starred kept");
                   }
                   updateMsgIcon();
               }, -1, "Include starred conversations");
}

void refreshMessages() {
    if (!s_msgs.list) return;
    if (s_msgs.gen == g_msgGen && s_msgs.favGen == g_favGen && uptimeS() - s_msgs.lastBuildS < 30) return;
    s_msgs.gen = g_msgGen;
    s_msgs.favGen = g_favGen;
    s_msgs.lastBuildS = uptimeS();
    auto threads = messagesThreads();
    std::stable_partition(threads.begin(), threads.end(),
                          [](const ChatThread &t) { return favIs(t.peer.c_str()); });
    // Rebuild only if something shown changed (the ages, say, mostly don't in 30 s).
    Sig sig;
    sig.add((uint32_t)messagesUnread());
    for (size_t i = 0; i < threads.size() && i < 40; i++) {
        const ChatThread &t = threads[i];
        sig.add(t.peer.c_str());
        sig.add((uint32_t)t.unread);
        sig.add(t.lastUptimeS ? ageStr(t.lastUptimeS).c_str() : "");
        sig.add((uint32_t)t.lastOutgoing);
        sig.add(t.lastText.c_str());
        sig.add((uint32_t)favIs(t.peer.c_str()));
    }
    if (sig.get() == s_msgs.sig && !s_msgs.refocus[0]) return;
    s_msgs.sig = sig.get();
    const int fi = focusedIndex(s_msgs.list);
    lv_obj_t *refocusObj = nullptr;
    lv_obj_clean(s_msgs.list);
    if (!threads.empty()) {
        lv_obj_t *b = addItem(s_msgs.list, s_msgs.grp, LV_SYMBOL_OK, "Mark all as read", [](lv_event_t *) {
            messagesMarkAllRead();
            updateMsgIcon();
        });
        if (!messagesUnread()) lv_obj_add_state(b, LV_STATE_DISABLED);
        addItem(s_msgs.list, s_msgs.grp, LV_SYMBOL_TRASH, "Delete all messages", [](lv_event_t *) { confirmDeleteAll(); });
    }
    addItem(s_msgs.list, s_msgs.grp, LV_SYMBOL_EDIT, "New message", [](lv_event_t *) { openNewMessage(); });
    size_t n = 0;
    for (const ChatThread &t : threads) {
        strlcpy(s_msgs.peers[n], t.peer.c_str(), sizeof(s_msgs.peers[n]));
        String line = t.peer;
        if (t.unread) line += "  (" + String(t.unread) + " new)";
        if (t.lastUptimeS) line += "  " + ageStr(t.lastUptimeS);
        line += "\n" + String(t.lastOutgoing ? "You: " : "") + t.lastText;
        // Short click opens it, so a long press (the menu) doesn't also open it.
        lv_obj_t *b = addWrapItem(s_msgs.list, s_msgs.grp, line.c_str(), nullptr, nullptr);
        lv_obj_add_event_cb(b, [](lv_event_t *e) {
            openThread(s_msgs.peers[(size_t)(uintptr_t)lv_event_get_user_data(e)]);
        }, LV_EVENT_SHORT_CLICKED, (void *)(uintptr_t)n);
        lv_obj_add_event_cb(b, [](lv_event_t *e) {
            openThreadMenu((size_t)(uintptr_t)lv_event_get_user_data(e));
        }, LV_EVENT_LONG_PRESSED, (void *)(uintptr_t)n);
        // Keys can't be held, so Right (or Space, for the Pager's wheel) opens it there.
        lv_obj_add_event_cb(b, [](lv_event_t *e) {
            const uint32_t k = lv_event_get_key(e);
            if (k == LV_KEY_RIGHT || k == ' ') openThreadMenu((size_t)(uintptr_t)lv_event_get_user_data(e));
        }, LV_EVENT_KEY, (void *)(uintptr_t)n);
        lv_obj_set_user_data(b, (void *)(uintptr_t)(n + 1));
        if (t.unread) {
            lv_obj_set_style_text_color(b, lv_color_hex(kMsgTileUnread), 0);
            lv_obj_set_style_text_color(b, lv_color_hex(kMsgTileUnread), LV_STATE_FOCUS_KEY);
        }
        if (favIs(t.peer.c_str())) {
            markFavorite(b);
            lv_obj_set_style_text_color(lv_obj_get_child(b, 0), lv_color_hex(kMsgTileUnread), 0);
        }
        if (s_msgs.refocus[0] && t.peer.equalsIgnoreCase(s_msgs.refocus)) refocusObj = b;
        if (++n == 40) break;
    }
    s_msgs.refocus[0] = 0;
    if (!n) makeNote(s_msgs.list, "No conversations yet.");
    const uint32_t cnt = lv_obj_get_child_count(s_msgs.list);
    if (refocusObj) lv_group_focus_obj(refocusObj);
    else if (fi >= 0 && (uint32_t)fi < cnt) lv_group_focus_obj(lv_obj_get_child(s_msgs.list, fi));
}

lv_obj_t *findFavButton(lv_obj_t *o, int depth) {
    if (lv_obj_get_user_flag(o, kUserFlagFav)) return o;
    if (depth == 0) return nullptr;
    for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++)
        if (lv_obj_t *f = findFavButton(lv_obj_get_child(o, i), depth - 1)) return f;
    return nullptr;
}

// Alt+F: stars or unstars the conversation focused in Messages, or whatever a
// screen with a favorite button (a conversation, a station) is showing.
void toggleFavoriteKey() {
    const Screen &top = s_stack[s_depth - 1];
    if (s_msgs.list && top.grp == s_msgs.grp) {
        lv_obj_t *f = lv_group_get_focused(s_msgs.grp);
        const uintptr_t idx = f && lv_obj_get_parent(f) == s_msgs.list ? (uintptr_t)lv_obj_get_user_data(f) : 0;
        if (!idx) return;
        const char *peer = s_msgs.peers[idx - 1];
        const bool now = favToggle(peer);
        strlcpy(s_msgs.refocus, peer, sizeof(s_msgs.refocus));
        refreshMessages();
        toast(String(now ? "Starred " : "Unstarred ") + peer);
        return;
    }
    if (lv_obj_t *b = findFavButton(top.scr, 3)) lv_obj_send_event(b, LV_EVENT_CLICKED, nullptr);
}

void openMessages() {
    lv_group_t *grp;
    lv_obj_t *scr = newScreen(LV_SYMBOL_ENVELOPE " Messages", &grp);
    s_msgs.grp = grp;
    s_msgs.gen = 0;
    s_msgs.sig = 0;
    s_msgs.list = makeList(scr);
    lv_obj_add_event_cb(scr, [](lv_event_t *) { s_msgs.list = nullptr; }, LV_EVENT_DELETE, nullptr);
    pushScreen(scr, grp, refreshMessages);
}

void onIncomingMessage(const ChatMsg &m) {
    updateMsgIcon();
    // No banner when that conversation is already on screen.
    if (s_thr.list && !strcasecmp(s_thr.peer, m.peer)) return;
    toast(String(LV_SYMBOL_ENVELOPE " ") + m.peer + ": " + m.text, 6000);
}

// ── GPS ──────────────────────────────────────────────────────────────────────

lv_obj_t *s_gpsInfo;
lv_obj_t *s_gpsBeaconItem;

String beaconItemText() {
    const BeaconMode m = g_config.beaconMode;
    return String("Beacon: ") + (m == BeaconMode::Off ? "Off" : m == BeaconMode::Fixed ? "Fixed position" : "GPS");
}

void refreshGps() {
    if (!s_gpsInfo) return;
    const GpsFix f = gpsFix();
    const bool metric = g_config.units == Units::Metric;
    String t;
    if (!f.enabled) t = "GPS is off (Settings or the web Beacon tab).";
    else if (!f.alive) t = "No data from the GPS receiver yet.";
    else if (!f.valid) t = "Searching...  satellites: " + String(f.sats);
    else {
        char buf[64];
        snprintf(buf, sizeof(buf), "%.5f, %.5f\n", f.lat, f.lon);
        t = String("Fix, ") + f.sats + " satellites, HDOP " + String(f.hdop, 1) + "\n" + buf;
        if (f.hasAlt) t += "Alt: " + String(geo::formatAltitude(f.altM * 3.28084, metric).c_str()) + "\n";
        t += "Speed: " + String(geo::formatSpeed(f.speedKmh / 1.852, metric).c_str()) + "  course " + String(f.course) + "\xC2\xB0";
    }
    const BeaconStatus b = beaconStatus();
    t += String("\n\nBeacon: ") + b.mode;
    if (b.sentAny) t += ", last " + String(geo::formatAge(b.lastAgoS).c_str()) + " ago";
    if (b.nextInS >= 0) t += ", next in " + String(geo::formatAge(b.nextInS).c_str());
    if (b.waitingFor.length()) t += "\nWaiting for " + b.waitingFor;
    if (b.lastError.length()) t += "\nLast error: " + b.lastError;
    lv_label_set_text(s_gpsInfo, t.c_str());
    if (s_gpsBeaconItem) setItemText(s_gpsBeaconItem, beaconItemText());
}

void openBeaconModeChoice() {
    static const ChoiceOpt kOpts[] = {{"Off", false}, {"GPS position", false}, {"Fixed position", false}};
    openChoice("Beacon position", nullptr, kOpts, 3, [](int pick) {
        g_config.beaconMode = (BeaconMode)pick;
        configSave();   // the beacon service reads it live
        refreshGps();
        if (g_config.beaconMode == BeaconMode::Gps && !g_config.gpsEnabled) toast("Turn the GPS on to beacon its position");
        else if (g_config.beaconMode == BeaconMode::Fixed && g_config.fixedLat == 0 && g_config.fixedLon == 0)
            toast("Set the position in Fixed position");
    }, (int)g_config.beaconMode);
}

// Fixed position: latitude, longitude, altitude.
struct {
    lv_obj_t *lat, *lon, *alt;
} s_fixed;

void fixedSave() {
    AppConfig next = g_config;
    String err;
    long alt = 0;
    if (!fieldDouble(s_fixed.lat, "Latitude", next.fixedLat, err) ||
        !fieldDouble(s_fixed.lon, "Longitude", next.fixedLon, err) ||
        !fieldLong(s_fixed.alt, "Altitude", -1000, 100000, alt, err)) {
        toast(err);
        return;
    }
    next.fixedAltM = alt;
    err = configValidate(next);
    if (err.length()) {
        toast(err);
        return;
    }
    g_config = next;
    configSave();
    toast("Fixed position saved");
}

void openBeaconFixed() {
    lv_group_t *grp;
    lv_obj_t *scr = newScreen(LV_SYMBOL_GPS " Fixed position", &grp);
    s_fixed.lat = formField(scr, grp, "Latitude (decimal degrees)", "42.12345", 12, String(g_config.fixedLat, 6));
    s_fixed.lon = formField(scr, grp, "Longitude (decimal degrees)", "-83.12345", 12, String(g_config.fixedLon, 6));
    s_fixed.alt = formField(scr, grp, "Altitude (m)", "0", 6, String(g_config.fixedAltM));
    lv_textarea_set_accepted_chars(s_fixed.lat, "-.0123456789");
    lv_textarea_set_accepted_chars(s_fixed.lon, "-.0123456789");
    lv_textarea_set_accepted_chars(s_fixed.alt, "-0123456789");
    formButton(scr, grp, LV_SYMBOL_GPS " Use GPS position", [](lv_event_t *) {
        const GpsFix f = gpsFix();
        if (!f.valid) {
            toast("No GPS fix");
            return;
        }
        lv_textarea_set_text(s_fixed.lat, String(f.lat, 6).c_str());
        lv_textarea_set_text(s_fixed.lon, String(f.lon, 6).c_str());
        if (f.hasAlt) lv_textarea_set_text(s_fixed.alt, String(lround(f.altM)).c_str());
        toast("Filled in from the GPS; Save to keep it");
    });
    formButton(scr, grp, LV_SYMBOL_SAVE " Save", [](lv_event_t *) { fixedSave(); });
    makeNote(scr, "Beaconed when the beacon is set to Fixed position. South and west are negative.");
    lv_obj_add_event_cb(scr, [](lv_event_t *) { s_fixed = {}; }, LV_EVENT_DELETE, nullptr);
    pushScreen(scr, grp);
}

// Beacon timing: the interval and SmartBeaconing.
struct SmartField {
    const char *label;
    uint16_t SmartBeaconConfig::*value;
};
const SmartField kSmartFields[] = {
    {"Slow rate (s)", &SmartBeaconConfig::slowRateS},
    {"Fast rate (s)", &SmartBeaconConfig::fastRateS},
    {"Slow speed (km/h)", &SmartBeaconConfig::slowSpeedKmh},
    {"Fast speed (km/h)", &SmartBeaconConfig::fastSpeedKmh},
    {"Min turn (\xC2\xB0)", &SmartBeaconConfig::minTurnDeg},
    {"Turn slope", &SmartBeaconConfig::turnSlope},
    {"Min turn time (s)", &SmartBeaconConfig::minTurnTimeS},
};
constexpr size_t kSmartFieldCount = sizeof kSmartFields / sizeof kSmartFields[0];

struct {
    lv_obj_t *interval, *smart, *fields[kSmartFieldCount];
} s_timing;

void timingSave() {
    AppConfig next = g_config;
    String err;
    long v;
    if (!fieldLong(s_timing.interval, "Interval", 0, 65535, v, err)) {
        toast(err);
        return;
    }
    next.beaconIntervalS = (uint16_t)v;
    next.smart.enabled = isChecked(s_timing.smart);
    for (size_t i = 0; i < kSmartFieldCount; i++) {
        if (!fieldLong(s_timing.fields[i], kSmartFields[i].label, 0, 65535, v, err)) {
            toast(err);
            return;
        }
        next.smart.*kSmartFields[i].value = (uint16_t)v;
    }
    err = configValidate(next);
    if (err.length()) {
        toast(err);
        return;
    }
    g_config = next;
    configSave();   // the beacon service reads it live
    toast("Beacon timing saved");
}

void openBeaconTiming() {
    lv_group_t *grp;
    lv_obj_t *scr = newScreen(LV_SYMBOL_LOOP " Beacon timing", &grp);
    s_timing.interval = formField(scr, grp, "Interval (s), without SmartBeaconing", "600", 5,
                                  String(g_config.beaconIntervalS));
    lv_textarea_set_accepted_chars(s_timing.interval, "0123456789");
    s_timing.smart = formCheckbox(scr, grp, "SmartBeaconing (GPS)", g_config.smart.enabled);
    for (size_t i = 0; i < kSmartFieldCount; i++) {
        s_timing.fields[i] = formField(scr, grp, kSmartFields[i].label, "", 5, String(g_config.smart.*kSmartFields[i].value));
        lv_textarea_set_accepted_chars(s_timing.fields[i], "0123456789");
    }
    formButton(scr, grp, LV_SYMBOL_SAVE " Save", [](lv_event_t *) { timingSave(); });
    makeNote(scr, "SmartBeaconing beacons more often when moving fast or turning. A fixed position, or GPS without "
                  "SmartBeaconing, beacons every interval.");
    lv_obj_add_event_cb(scr, [](lv_event_t *) { s_timing = {}; }, LV_EVENT_DELETE, nullptr);
    pushScreen(scr, grp);
}

void openGps() {
    lv_group_t *grp;
    lv_obj_t *scr = newScreen(LV_SYMBOL_GPS " GPS & beacon", &grp);
    s_gpsInfo = lv_label_create(scr);
    lv_obj_set_width(s_gpsInfo, lv_pct(100));
    lv_label_set_long_mode(s_gpsInfo, LV_LABEL_LONG_WRAP);
    lv_obj_t *list = makeList(scr);
    addItem(list, grp, LV_SYMBOL_UPLOAD, "Send beacon now", [](lv_event_t *) { beaconNowUi(); });
    lv_obj_t *gb = addItem(list, grp, LV_SYMBOL_POWER, "", [](lv_event_t *e) {
        g_config.gpsEnabled = !g_config.gpsEnabled;
        configSave();
        lv_label_set_text(lv_obj_get_child((lv_obj_t *)lv_event_get_target(e), -1),
                          g_config.gpsEnabled ? "Turn GPS off" : "Turn GPS on");
    });
    lv_label_set_text(lv_obj_get_child(gb, -1), g_config.gpsEnabled ? "Turn GPS off" : "Turn GPS on");
    s_gpsBeaconItem = addItem(list, grp, LV_SYMBOL_GPS, "", [](lv_event_t *) { openBeaconModeChoice(); });
    setItemText(s_gpsBeaconItem, beaconItemText());
    addItem(list, grp, LV_SYMBOL_HOME, "Fixed position", [](lv_event_t *) { openBeaconFixed(); });
    addItem(list, grp, LV_SYMBOL_LOOP, "Beacon timing", [](lv_event_t *) { openBeaconTiming(); });
    lv_obj_add_event_cb(scr, [](lv_event_t *) {
        s_gpsInfo = nullptr;
        s_gpsBeaconItem = nullptr;
    }, LV_EVENT_DELETE, nullptr);
    pushScreen(scr, grp, refreshGps);
}

#if HAS_WIFI_SETTINGS
// ── Wi-Fi ────────────────────────────────────────────────────────────────────

struct {
    lv_obj_t *info, *list, *ap, *scan, *host;
    lv_group_t *grp;
    std::vector<WifiNetwork> shown;
    bool wasScanning;
} s_wifi;

struct {
    lv_obj_t *ssid, *pass;
    String fixedSsid;   // empty: the user types the name (hidden network)
} s_wifiJoin;

void wifiJoinConnect() {
    const String ssid = s_wifiJoin.ssid ? String(lv_textarea_get_text(s_wifiJoin.ssid)) : s_wifiJoin.fixedSsid;
    const String pass = s_wifiJoin.pass ? String(lv_textarea_get_text(s_wifiJoin.pass)) : String();
    String err;
    if (!wifiConnectTo(ssid, pass, err)) {
        toast(err);
        return;
    }
    toast(LV_SYMBOL_WIFI " Connecting to " + ssid + "...");
    s_pendingNav = Nav::Back;
}

// Password (and, for hidden networks, name) entry. ssid empty = hidden network.
void openWifiJoin(const String &ssid) {
    s_wifiJoin = {};
    s_wifiJoin.fixedSsid = ssid;
    lv_group_t *grp;
    lv_obj_t *scr = newScreen(ssid.length() ? (String(LV_SYMBOL_WIFI " ") + ssid).c_str() : LV_SYMBOL_WIFI " Other network", &grp);
    if (!ssid.length()) s_wifiJoin.ssid = makeInput(scr, grp, "Network name (SSID)", 32);
    s_wifiJoin.pass = makeInput(scr, grp, "Password", 64);
    lv_textarea_set_password_mode(s_wifiJoin.pass, true);
    if (s_wifiJoin.ssid)
        lv_obj_add_event_cb(s_wifiJoin.ssid, [](lv_event_t *) { lv_group_focus_obj(s_wifiJoin.pass); }, LV_EVENT_READY, nullptr);
    lv_obj_add_event_cb(s_wifiJoin.pass, [](lv_event_t *) { wifiJoinConnect(); }, LV_EVENT_READY, nullptr);

    lv_obj_t *show = lv_button_create(scr);
    lv_label_set_text(lv_label_create(show), LV_SYMBOL_EYE_OPEN " Show password");
    lv_obj_add_event_cb(show, [](lv_event_t *e) {
        const bool hidden = !lv_textarea_get_password_mode(s_wifiJoin.pass);
        lv_textarea_set_password_mode(s_wifiJoin.pass, hidden);
        lv_label_set_text(lv_obj_get_child((lv_obj_t *)lv_event_get_target(e), 0),
                          hidden ? LV_SYMBOL_EYE_OPEN " Show password" : LV_SYMBOL_EYE_CLOSE " Hide password");
    }, LV_EVENT_CLICKED, nullptr);
    lv_group_add_obj(grp, show);

    lv_obj_t *b = lv_button_create(scr);
    lv_label_set_text(lv_label_create(b), LV_SYMBOL_OK " Connect");
    lv_obj_add_event_cb(b, [](lv_event_t *) { wifiJoinConnect(); }, LV_EVENT_CLICKED, nullptr);
    lv_group_add_obj(grp, b);

    const bool saved = ssid.length() && ssid == g_config.wifiSsid && g_config.wifiPassword.length();
    makeNote(scr, saved ? "Leave the password blank to keep the saved one."
                        : "Leave the password blank for an open network.");
    pushScreen(scr, grp);
    lv_group_focus_obj(s_wifiJoin.ssid ? s_wifiJoin.ssid : s_wifiJoin.pass);
}

void wifiPick(size_t idx) {
    if (idx >= s_wifi.shown.size()) return;
    const WifiNetwork w = s_wifi.shown[idx];
    if (w.secure) {
        openWifiJoin(w.ssid);
        return;
    }
    String err;
    if (wifiConnectTo(w.ssid, "", err)) toast(LV_SYMBOL_WIFI " Connecting to " + w.ssid + "...");
    else toast(err);
}

void rebuildWifiList(bool scanning) {
    lv_obj_clean(s_wifi.list);
    if (scanning) {
        makeNote(s_wifi.list, "Scanning...");
    } else {
        for (size_t i = 0; i < s_wifi.shown.size(); i++) {
            const WifiNetwork &w = s_wifi.shown[i];
            const bool current = w.ssid == g_config.wifiSsid;
            const String name = (current ? String(LV_SYMBOL_OK " ") : String()) + w.ssid;
            const String right = String(w.rssi) + " dBm" + (w.secure ? "" : " open");
            addRow(s_wifi.list, s_wifi.grp, false, name.c_str(), right.c_str(), [](lv_event_t *e) {
                wifiPick((size_t)(uintptr_t)lv_event_get_user_data(e));
            }, (void *)(uintptr_t)i);
        }
        if (s_wifi.shown.empty()) makeNote(s_wifi.list, "No networks found.");
    }
    addItem(s_wifi.list, s_wifi.grp, LV_SYMBOL_EDIT, "Other network...", [](lv_event_t *) { openWifiJoin(""); });
}

void refreshWifi() {
    if (!s_wifi.info) return;
    setItemText(s_wifi.host, "Hostname: " + g_config.hostname);
    const WifiStatus w = wifiStatus();
    if (!w.enabled) {
        lv_label_set_text(s_wifi.info, "Wi-Fi is off: no network, no setup AP and no web config.");
        return;
    }
    String t;
    t += "Network: " + (w.staConfigured ? w.staSsid : String("(not set)")) + "\n";
    t += w.staConnected   ? "Connected  IP " + w.staIp + "  " + String(w.rssi) + " dBm\n"
         : w.staConfigured ? String("Connecting...\n")
                           : String("Not connected\n");
#if PLATY_LINUX
    t += "Web: http://" + (w.staConnected ? w.staIp : String("localhost")) + ":" + String(WEB_PORT) + "\n";
#else
    t += "Web: http://" + w.hostname + ".local\n";
#endif
    if (w.apActive) {
        t += "Setup AP: " + w.apSsid + " (" + apReasonStr(w.apReason) + ")\n";
        t += "Open http://" + w.apIp + "  clients: " + String(w.apClients);
    } else {
        t += "Setup AP: off";
    }
    lv_label_set_text(s_wifi.info, t.c_str());

    // Show results once the scan finishes. If the user is moving through the
    // list, wait until they leave it, unless there is nothing in it to lose.
    if (wifiScanRunning()) {
        s_wifi.wasScanning = true;
    } else if (s_wifi.wasScanning) {
        const int at = focusedIndex(s_wifi.list);
        if (at < 0 || s_wifi.shown.empty()) {
            s_wifi.wasScanning = false;
            wifiScanResults(s_wifi.shown);
            rebuildWifiList(false);
            if (at >= 0) lv_group_focus_obj(lv_obj_get_child(s_wifi.list, -1));   // back on "Other network..."
        }
    }
}

void wifiScanUi() {
    s_wifi.shown.clear();
    if (!wifiScanStart()) {
        toast("Wi-Fi scan failed, try again");
        return;
    }
    s_wifi.wasScanning = true;
    rebuildWifiList(true);
}

lv_obj_t *s_hostTa;

void hostnameSave() {
    AppConfig next = g_config;
    next.hostname = lv_textarea_get_text(s_hostTa);
    next.hostname.trim();
    for (char ch : next.hostname) {
        if (!isalnum((unsigned char)ch) && ch != '-') {
            toast("Hostname: letters, digits and hyphens only");
            return;
        }
    }
    if (next.hostname.startsWith("-") || next.hostname.endsWith("-")) {
        toast("Hostname can't start or end with a hyphen");
        return;
    }
    const String err = configValidate(next);
    if (err.length()) {
        toast(err);
        return;
    }
    if (next.hostname != g_config.hostname) {
        g_config = next;
        configSave();
        // Reconnecting applies the new name (DHCP and mDNS).
        if (g_config.wifiEnabled && wifiStatus().staConfigured) {
            wifiApplyConfig();
            toast("Hostname saved, reconnecting to Wi-Fi");
        } else {
            toast("Hostname saved");
        }
    }
    s_pendingNav = Nav::Back;
}

void openHostname() {
    lv_group_t *grp;
    lv_obj_t *scr = newScreen(LV_SYMBOL_WIFI " Hostname", &grp);
    s_hostTa = formField(scr, grp, "Hostname", "platy-aprs", 32, g_config.hostname);
    lv_textarea_set_accepted_chars(s_hostTa, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-");
    lv_obj_add_event_cb(s_hostTa, [](lv_event_t *) { hostnameSave(); }, LV_EVENT_READY, nullptr);
    formButton(scr, grp, LV_SYMBOL_SAVE " Save", [](lv_event_t *) { hostnameSave(); });
    makeNote(scr, "The web config is at http://<hostname>.local on your network. Letters, digits and hyphens.");
    pushScreen(scr, grp);
}

// Shows the on/off state on the toggle and hides what needs the radio on.
void wifiShowEnabled(lv_obj_t *onOff) {
    const bool on = g_config.wifiEnabled;
    lv_label_set_text(lv_obj_get_child(onOff, 1), on ? "Wi-Fi: On" : "Wi-Fi: Off");
    lv_obj_set_hidden(s_wifi.ap, !on);
    lv_obj_set_hidden(s_wifi.scan, !on);
    lv_obj_set_hidden(s_wifi.list, !on);
    if (!on) {
        s_wifi.shown.clear();
        lv_obj_clean(s_wifi.list);
    }
    refreshWifi();
}

// scan: start a network scan right away (scanning briefly disturbs clients on the setup AP).
void openWifi(bool scan) {
    lv_group_t *grp;
    lv_obj_t *scr = newScreen(LV_SYMBOL_WIFI " Wi-Fi", &grp);
    s_wifi.grp = grp;
    s_wifi.shown.clear();
    s_wifi.wasScanning = false;
    s_wifi.info = lv_label_create(scr);
    lv_label_set_long_mode(s_wifi.info, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(s_wifi.info, lv_pct(100));
    lv_obj_set_style_text_font(s_wifi.info, uiFont(12), 0);
    lv_obj_t *ctl = makeListBox(scr);
    lv_obj_set_size(ctl, lv_pct(100), LV_SIZE_CONTENT);
    // Toggles the radio; the label shows the current state.
    lv_obj_t *onOff = addItem(ctl, grp, LV_SYMBOL_POWER, "", [](lv_event_t *e) {
        wifiSetEnabled(!g_config.wifiEnabled);
        wifiShowEnabled((lv_obj_t *)lv_event_get_target(e));
        // A scan would cancel the connection to the saved network, so only scan when there is none.
        if (!g_config.wifiEnabled) return;
        if (g_config.wifiSsid.length()) rebuildWifiList(false);
        else wifiScanUi();
    });
    s_wifi.ap = addItem(ctl, grp, LV_SYMBOL_WIFI, EL("Open setup access point", "Setup AP"), [](lv_event_t *) {
        if (!wifiOpenSetupAp()) toast("Connected to Wi-Fi; setup AP stays off");
        refreshWifi();
    });
    s_wifi.scan = addItem(ctl, grp, LV_SYMBOL_REFRESH, EL("Scan for networks", "Scan"), [](lv_event_t *) { wifiScanUi(); });
    s_wifi.host = addItem(ctl, grp, LV_SYMBOL_EDIT, "", [](lv_event_t *) { openHostname(); });
    // Natural height, so the screen scrolls past the controls to the networks.
    s_wifi.list = makeList(scr);
    lv_obj_set_height(s_wifi.list, LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(s_wifi.list, 0);
    lv_obj_add_event_cb(scr, [](lv_event_t *) { s_wifi.info = nullptr; }, LV_EVENT_DELETE, nullptr);
    wifiShowEnabled(onOff);
    if (g_config.wifiEnabled && scan) wifiScanUi();
    else if (g_config.wifiEnabled) rebuildWifiList(false);
    pushScreen(scr, grp, refreshWifi);
}
#endif  // HAS_WIFI_SETTINGS

// ── TNC ──────────────────────────────────────────────────────────────────────

struct {
    lv_obj_t *info, *list;
    lv_group_t *grp;
    std::vector<BleScanResult> shown;
    bool wasScanning;
} s_tnc;

bool s_reopenTnc;  // rebuild the TNC screen after a deleted pairing

// Paired radios (BLE bonds), shown on the radio screen.
struct {
    std::vector<BleBond> shown;
    uint8_t reopenIn;   // ticks until the screen re-reads the bond store
} s_bonds;

// One paired radio: its details in a brown cell, a Remove button beside it.
void addBondRow(lv_obj_t *parent, lv_group_t *grp, const String &info, const char *btnText, lv_event_cb_t cb,
                void *ud) {
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_all(row, 3, 0);   // room for the focus outline
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 6, 0);
    lv_obj_set_scrollable(row, false);
    lv_obj_t *l = lv_label_create(row);
    lv_obj_add_style(l, &s_stRow, 0);
    lv_obj_set_style_pad_all(l, 6, 0);
    lv_obj_set_style_text_font(l, uiFont(12), 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_flex_grow(l, 1);
    lv_label_set_text(l, info.c_str());
    lv_obj_t *b = lv_button_create(row);
    lv_obj_set_style_pad_hor(b, 8, 0);
    lv_obj_t *bl = lv_label_create(b);
    lv_label_set_text(bl, btnText);
    lv_obj_center(bl);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    lv_group_add_obj(grp, b);
}

void buildBonds(lv_obj_t *scr, lv_group_t *grp) {
    lv_obj_t *t = lv_label_create(scr);
    lv_label_set_text(t, "Paired radios");
    s_bonds.shown = g_ble.bonds();
    s_bonds.reopenIn = 0;
    for (size_t i = 0; i < s_bonds.shown.size(); i++) {
        const auto &b = s_bonds.shown[i];
        const bool saved = g_config.tncName.length() && b.address.equalsIgnoreCase(g_config.tncAddress);
        addBondRow(scr, grp, saved ? g_config.tncName + "\n" + b.address : b.address, "Remove", [](lv_event_t *e) {
            const size_t idx = (uintptr_t)lv_event_get_user_data(e);
            if (idx >= s_bonds.shown.size()) return;
            g_ble.forgetBond(s_bonds.shown[idx].address, s_bonds.shown[idx].addressType);
            toast("Pairing deleted");
            s_bonds.reopenIn = 1;   // deletion runs on the BLE task
        }, (void *)(uintptr_t)i);
    }
    if (s_bonds.shown.empty()) makeNote(scr, "No paired radios.");
    if (s_bonds.shown.size() > 1) {
        addBondRow(scr, grp, "All pairings", "Remove all", [](lv_event_t *) {
            g_ble.forgetBond();
            toast("All pairings deleted");
            s_bonds.reopenIn = 1;
        }, nullptr);
    }
    if (g_config.tncAddress.length()) {
        const String info = String("Saved radio\n") + (g_config.tncName.length() ? g_config.tncName : g_config.tncAddress);
        addBondRow(scr, grp, info, "Remove", [](lv_event_t *) {
            g_ble.forgetBond(g_config.tncAddress, g_config.tncAddressType);
            g_config.tncAddress = "";
            g_config.tncName = "";
            configSave();
            g_ble.reconfigure();
            toast("Saved radio removed");
            s_bonds.reopenIn = 1;
        }, nullptr);
    }
    makeNote(scr, "After removing a pairing, also remove this device from the radio's Bluetooth list, then Connect "
                  "to pair again.");
}

String loraSummary() {
    const LoraStatus l = g_lora.status();
    String t = String("LoRa: ") + loraStateName(l.state) + "  " + String(l.freqMhz, 3) + " MHz";
    if (l.state == LoraState::Failed && l.lastError.length()) t += "\n" + l.lastError;
    return t;
}

void refreshTnc() {
    if (!s_tnc.info) return;
    if (s_bonds.reopenIn && --s_bonds.reopenIn == 0) s_reopenTnc = true;
    const BleStatus b = g_ble.status();
    String t = g_config.rfLink == RfLink::Ble ? String("State: ") + bleStateName(b.state)
                                              : String("Off. Turn it on in Settings > Connections.");
    if (b.peerAddress.length()) t += "\n" + (b.peerName.length() ? b.peerName + "  " : String()) + b.peerAddress;
    if (b.state == BleState::Connected) {
        t += "\nMTU " + String(b.mtu) + "  RX " + String(b.rxFrames) + "  TX " + String(b.txFrames);
        t += "\nFrom radio: " + String(b.rxBytes) + " bytes" +
             (b.rxDropped ? ", " + String(b.rxDropped) + " frames dropped" : String());
    } else if (b.lastError.length())
        t += "\n" + b.lastError + (b.nextAttemptInS ? ", retry in " + String(b.nextAttemptInS) + "s" : String());
    if (b.scanning) t += "\nScanning...";
    lv_label_set_text(s_tnc.info, t.c_str());

    // Refresh results while scanning and once when it finishes, unless the
    // user is already moving through them (then once they leave the list).
    if (b.scanning) s_tnc.wasScanning = true;
    if (s_tnc.wasScanning && focusedIndex(s_tnc.list) < 0) {
        s_tnc.wasScanning = b.scanning;
        s_tnc.shown = g_ble.scanResults();
        lv_obj_clean(s_tnc.list);
        for (size_t i = 0; i < s_tnc.shown.size(); i++) {
            const auto &r = s_tnc.shown[i];
            const String line = (r.kissService ? "[KISS] " : "") + r.name + "  " + String(r.rssi) + " dBm\n" + r.address;
            addWrapItem(s_tnc.list, s_tnc.grp, line.c_str(), [](lv_event_t *e) {
                const size_t idx = (size_t)(uintptr_t)lv_event_get_user_data(e);
                if (idx >= s_tnc.shown.size()) return;
                const auto &r = s_tnc.shown[idx];
                g_config.tncAddress = r.address;
                g_config.tncAddressType = r.addressType;
                g_config.tncName = r.name;
                configSave();
                g_ble.connectNow();
            }, (void *)(uintptr_t)i);
        }
        if (!b.scanning && s_tnc.shown.empty()) addWrapItem(s_tnc.list, s_tnc.grp, "No devices found", nullptr, nullptr);
    }
}

// KISS service and characteristic UUIDs, for TNCs that don't use the defaults.
struct {
    lv_obj_t *service, *write, *notify;
} s_tncAdv;

// 16-, 32- or 128-bit (8-4-4-4-12) UUID.
bool uuidValid(const String &u) {
    const size_t n = u.length();
    if (n != 4 && n != 8 && n != 36) return false;
    for (size_t i = 0; i < n; i++) {
        const bool dash = n == 36 && (i == 8 || i == 13 || i == 18 || i == 23);
        if (dash ? u[i] != '-' : !isxdigit((unsigned char)u[i])) return false;
    }
    return true;
}

void tncAdvSave() {
    AppConfig next = g_config;
    lv_obj_t *const tas[] = {s_tncAdv.service, s_tncAdv.write, s_tncAdv.notify};
    String *const vals[] = {&next.tncServiceUuid, &next.tncWriteUuid, &next.tncNotifyUuid};
    for (int i = 0; i < 3; i++) {
        *vals[i] = lv_textarea_get_text(tas[i]);
        vals[i]->trim();
        if (!uuidValid(*vals[i])) {
            toast("Invalid UUID: use 0000 or 00000000-0000-0000-0000-000000000000 form");
            return;
        }
    }
    const String err = configValidate(next);
    if (err.length()) {
        toast(err);
        return;
    }
    g_config = next;
    configSave();
    g_ble.reconfigure();
    toast("TNC UUIDs saved");
}

void openTncAdvanced() {
    lv_group_t *grp;
    lv_obj_t *scr = newScreen("TNC " LV_SYMBOL_BLUETOOTH " UUIDs", &grp);
    constexpr const char *kHex = "0123456789abcdefABCDEF-";
    s_tncAdv.service = formField(scr, grp, "KISS service UUID", "", 36, g_config.tncServiceUuid);
    s_tncAdv.write = formField(scr, grp, "Write characteristic UUID", "", 36, g_config.tncWriteUuid);
    s_tncAdv.notify = formField(scr, grp, "Notify characteristic UUID", "", 36, g_config.tncNotifyUuid);
    for (lv_obj_t *ta : {s_tncAdv.service, s_tncAdv.write, s_tncAdv.notify}) lv_textarea_set_accepted_chars(ta, kHex);
    formButton(scr, grp, LV_SYMBOL_SAVE " Save", [](lv_event_t *) { tncAdvSave(); });
    formButton(scr, grp, LV_SYMBOL_REFRESH " Defaults", [](lv_event_t *) {
        const AppConfig d{};
        lv_textarea_set_text(s_tncAdv.service, d.tncServiceUuid.c_str());
        lv_textarea_set_text(s_tncAdv.write, d.tncWriteUuid.c_str());
        lv_textarea_set_text(s_tncAdv.notify, d.tncNotifyUuid.c_str());
        toast("Defaults filled in; Save to keep them");
    });
    makeNote(scr, "The defaults work for Mobilinkd TNC3/TNC4 and Vero VR-N76 / VR-N7600.");
    lv_obj_add_event_cb(scr, [](lv_event_t *) { s_tncAdv = {}; }, LV_EVENT_DELETE, nullptr);
    pushScreen(scr, grp);
}

void openTnc() {
    lv_group_t *grp;
    lv_obj_t *scr = newScreen("TNC " LV_SYMBOL_BLUETOOTH, &grp);
    s_tnc.grp = grp;
    s_tnc.shown.clear();
    s_tnc.wasScanning = false;
    s_tnc.info = lv_label_create(scr);
    lv_obj_set_width(s_tnc.info, lv_pct(100));
    lv_label_set_long_mode(s_tnc.info, LV_LABEL_LONG_WRAP);

    lv_obj_t *row = lv_obj_create(scr);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    // Padding leaves room for the focus outline and glow, which the row would otherwise clip.
    lv_obj_set_style_pad_all(row, 5, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_scrollable(row, false);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, 6, 0);
    auto btn = [&](const char *txt, lv_event_cb_t cb) {
        lv_obj_t *b = lv_button_create(row);
        lv_obj_set_flex_grow(b, 1);
        lv_obj_set_height(b, LV_SIZE_CONTENT);
        lv_obj_set_style_pad_hor(b, 4, 0);
        lv_obj_set_style_pad_ver(b, 4, 0);
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, txt);
        lv_obj_set_style_text_font(l, uiFont(12), 0);
        lv_label_set_long_mode(l, LV_LABEL_LONG_CLIP);
        lv_obj_set_width(l, lv_pct(100));
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, nullptr);
        lv_group_add_obj(grp, b);
    };
    btn(LV_SYMBOL_REFRESH " Scan", [](lv_event_t *) {
        lv_obj_clean(s_tnc.list);
        g_ble.startScan(8);
    });
    btn("Connect", [](lv_event_t *) { g_ble.connectNow(); });
    btn("Disconnect", [](lv_event_t *) { g_ble.disconnect(); });

    lv_obj_t *rc = lv_checkbox_create(scr);
    lv_checkbox_set_text(rc, "Reconnect automatically");
    lv_obj_set_style_pad_ver(rc, 4, 0);
    lv_obj_set_state(rc, LV_STATE_CHECKED, g_config.tncAutoConnect);
    lv_obj_add_event_cb(rc, [](lv_event_t *e) {
        g_config.tncAutoConnect = lv_obj_has_state((lv_obj_t *)lv_event_get_target(e), LV_STATE_CHECKED);
        configSave();
        g_ble.reconfigure();
    }, LV_EVENT_VALUE_CHANGED, nullptr);
    lv_group_add_obj(grp, rc);
    formButton(scr, grp, LV_SYMBOL_SETTINGS " Advanced (UUIDs)", [](lv_event_t *) { openTncAdvanced(); });

    buildBonds(scr, grp);
    // Scan results go last, matching their place in the focus order.
    s_tnc.list = makeList(scr);
    lv_obj_set_height(s_tnc.list, LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(s_tnc.list, 0);
    lv_obj_add_event_cb(scr, [](lv_event_t *) { s_tnc.info = nullptr; }, LV_EVENT_DELETE, nullptr);
    pushScreen(scr, grp, refreshTnc);
}

// ── LoRa ─────────────────────────────────────────────────────────────────────

// The LoRa APRS standard (OE5BPA): 433.775 MHz, SF12, BW125, CR4/5.
constexpr float kLoraStdFreqMhz = 433.775f, kLoraStdBwKhz = 125.0f;
constexpr uint8_t kLoraStdSf = 12, kLoraStdCr = 5;
constexpr float kLoraBws[] = {62.5f, 125.0f, 250.0f, 500.0f};
constexpr size_t kLoraBwCount = sizeof kLoraBws / sizeof kLoraBws[0];

bool loraIsStandard() {
    return fabsf(g_config.loraFreqMhz - kLoraStdFreqMhz) < 0.0005f && g_config.loraSf == kLoraStdSf &&
           fabsf(g_config.loraBwKhz - kLoraStdBwKhz) < 0.05f && g_config.loraCr == kLoraStdCr;
}

String loraBwText(float bw) { return String(bw, bw == 62.5f ? 1 : 0); }

struct {
    lv_obj_t *info, *std, *power, *module, *highPower;
} s_lora;

// A Pager 1W (Mesh Deck) has an on/off High power switch instead of the slider.
bool loraIsPager1w() { return meshDeckPagerPresent() && g_config.pager1w; }

int8_t loraOutDbm() {
    const bool w = loraIsPager1w();
    return loraOutputDbm(loraChipDbm(g_config.loraPowerDbm, w, g_config.pagerHighPower), w);
}

void refreshLora() {
    if (!s_lora.info) return;
    String t;
    if (g_config.rfLink == RfLink::Lora) {
        const LoraStatus l = g_lora.status();
        t = loraSummary() + "\nRX " + String(l.rxFrames) + "  TX " + String(l.txFrames) + "  bad " + String(l.rxBad);
        if (l.lastRxS)
            t += "\nLast heard " + String(uptimeS() - l.lastRxS) + "s ago, " + String(l.lastRssi, 0) + " dBm, SNR " +
                 String(l.lastSnr, 1);
    } else {
        t = "Off. Turn it on in Settings > Connections.";
    }
    t += "\n" + String(g_config.loraFreqMhz, 3) + " MHz  SF" + String(g_config.loraSf) + "  BW" +
         loraBwText(g_config.loraBwKhz) + "  CR4/" + String(g_config.loraCr) + "  TX " + String(loraOutDbm()) +
         " dBm";
    if (strcmp(lv_label_get_text(s_lora.info), t.c_str())) lv_label_set_text(s_lora.info, t.c_str());
    // Offered once the settings differ from the standard (e.g. after Frequency & modulation).
    const bool std = loraIsStandard();
    if (!std && lv_obj_is_hidden(s_lora.std)) lv_obj_set_hidden(s_lora.std, false);
    if (std != lv_obj_has_state(s_lora.std, LV_STATE_DISABLED)) lv_obj_set_disabled(s_lora.std, std);
}

const char *loraPowerLabel() {
    static char buf[24];
    snprintf(buf, sizeof buf, "TX power: %d dBm", g_config.loraPowerDbm);
    return buf;
}

void openLoraPowerSlider(lv_obj_t *item);   // after the slider code

const char *loraModuleLabel() { return g_config.pager1w ? "LoRa module: Pager 1W" : "LoRa module: Pager"; }

const char *loraHighPowerLabel() {
    return g_config.pagerHighPower ? "High power: On (30 dBm)" : "High power: Off (22 dBm)";
}

// Slider or High power switch, whichever the fitted module uses.
void loraPowerRows() {
    const bool w = loraIsPager1w();
    lv_obj_set_hidden(s_lora.power, w);
    if (s_lora.highPower) lv_obj_set_hidden(s_lora.highPower, !w);
}

// Frequency and modulation. The choices are kept here until Save.
struct {
    lv_obj_t *freq, *sf, *bw, *cr;
    uint8_t sfV, crV;
    float bwV;
} s_loraForm;

void loraFormLabels() {
    setItemText(s_loraForm.sf, "Spreading factor: SF" + String(s_loraForm.sfV));
    setItemText(s_loraForm.bw, "Bandwidth: " + loraBwText(s_loraForm.bwV) + " kHz");
    setItemText(s_loraForm.cr, "Coding rate: 4/" + String(s_loraForm.crV));
}

void loraFormSave() {
    AppConfig next = g_config;
    String err;
    double f;
    if (!fieldDouble(s_loraForm.freq, "Frequency", f, err)) {
        toast(err);
        return;
    }
    next.loraFreqMhz = (float)f;
    next.loraSf = s_loraForm.sfV;
    next.loraBwKhz = s_loraForm.bwV;
    next.loraCr = s_loraForm.crV;
    err = configValidate(next);
    if (err.length()) {
        toast(err);
        return;
    }
    g_config = next;
    configSave();
    g_lora.reconfigure();
    toast("LoRa settings saved");
}

void openLoraRadio() {
    lv_group_t *grp;
    lv_obj_t *scr = newScreen(LV_SYMBOL_AUDIO " LoRa radio", &grp);
    s_loraForm.sfV = g_config.loraSf;
    s_loraForm.bwV = g_config.loraBwKhz;
    s_loraForm.crV = g_config.loraCr;
    s_loraForm.freq = formField(scr, grp, "Frequency (MHz)", "433.775", 8, String(g_config.loraFreqMhz, 3));
    lv_textarea_set_accepted_chars(s_loraForm.freq, ".0123456789");
    lv_obj_t *list = makeListBox(scr);
    lv_obj_set_size(list, lv_pct(100), LV_SIZE_CONTENT);
    // Each press steps to the next value.
    s_loraForm.sf = addItem(list, grp, LV_SYMBOL_SHUFFLE, "", [](lv_event_t *) {
        s_loraForm.sfV = s_loraForm.sfV >= 12 || s_loraForm.sfV < 7 ? 7 : s_loraForm.sfV + 1;
        loraFormLabels();
    });
    s_loraForm.bw = addItem(list, grp, LV_SYMBOL_SHUFFLE, "", [](lv_event_t *) {
        size_t i = 0;
        while (i < kLoraBwCount && kLoraBws[i] <= s_loraForm.bwV) i++;
        s_loraForm.bwV = kLoraBws[i < kLoraBwCount ? i : 0];
        loraFormLabels();
    });
    s_loraForm.cr = addItem(list, grp, LV_SYMBOL_SHUFFLE, "", [](lv_event_t *) {
        s_loraForm.crV = s_loraForm.crV >= 8 || s_loraForm.crV < 5 ? 5 : s_loraForm.crV + 1;
        loraFormLabels();
    });
    loraFormLabels();
    formButton(scr, grp, LV_SYMBOL_SAVE " Save", [](lv_event_t *) { loraFormSave(); });
    makeNote(scr, "Every station must use the same settings to hear each other. LoRa APRS standard: 433.775 MHz, "
                  "SF12, BW125, CR4/5.");
    lv_obj_add_event_cb(scr, [](lv_event_t *) { s_loraForm = {}; }, LV_EVENT_DELETE, nullptr);
    pushScreen(scr, grp);
}

void openLora() {
    lv_group_t *grp;
    lv_obj_t *scr = newScreen(LV_SYMBOL_AUDIO " LoRa", &grp);
    s_lora.info = lv_label_create(scr);
    lv_obj_set_width(s_lora.info, lv_pct(100));
    lv_label_set_long_mode(s_lora.info, LV_LABEL_LONG_WRAP);
    lv_obj_t *list = makeList(scr);
    lv_obj_set_height(list, LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(list, 0);
    if (meshDeckPagerPresent()) {
        s_lora.module = addItem(list, grp, LV_SYMBOL_SETTINGS, loraModuleLabel(), [](lv_event_t *) {
            g_config.pager1w = !g_config.pager1w;
            configSave();
            g_lora.reconfigure();
            lv_label_set_text(lv_obj_get_child(s_lora.module, 1), loraModuleLabel());
            loraPowerRows();
            refreshLora();
        });
    }
    s_lora.power = addItem(list, grp, LV_SYMBOL_UPLOAD, "", [](lv_event_t *e) {
        openLoraPowerSlider((lv_obj_t *)lv_event_get_target(e));
    });
    lv_label_set_text(lv_obj_get_child(s_lora.power, 1), loraPowerLabel());
    if (meshDeckPagerPresent()) {
        s_lora.highPower = addItem(list, grp, LV_SYMBOL_UPLOAD, loraHighPowerLabel(), [](lv_event_t *) {
            g_config.pagerHighPower = !g_config.pagerHighPower;
            configSave();
            g_lora.reconfigure();
            lv_label_set_text(lv_obj_get_child(s_lora.highPower, 1), loraHighPowerLabel());
            refreshLora();
        });
    }
    loraPowerRows();
    addItem(list, grp, LV_SYMBOL_SETTINGS, EL("Frequency & modulation", "Frequency"), [](lv_event_t *) {
        openLoraRadio();
    });
    s_lora.std = addItem(list, grp, LV_SYMBOL_REFRESH, "Use the LoRa APRS standard", [](lv_event_t *) {
        g_config.loraFreqMhz = kLoraStdFreqMhz;
        g_config.loraSf = kLoraStdSf;
        g_config.loraBwKhz = kLoraStdBwKhz;
        g_config.loraCr = kLoraStdCr;
        configSave();
        g_lora.reconfigure();
        refreshLora();
        toast("LoRa set to 433.775 MHz");
    });
    lv_obj_set_hidden(s_lora.std, loraIsStandard());
    makeNote(scr, "The LoRa APRS standard is 433.775 MHz, SF12, BW125, CR4/5. Change it in Frequency & modulation "
                  "only to match your local network.");
    lv_obj_add_event_cb(scr, [](lv_event_t *) { s_lora = {}; }, LV_EVENT_DELETE, nullptr);
    refreshLora();
    pushScreen(scr, grp, refreshLora);
}

// ── APRS-IS ──────────────────────────────────────────────────────────────────

struct {
    lv_obj_t *info, *server, *port, *filter, *passcode, *rfToIs, *isToRf, *digi;
} s_aprsIs;

void refreshAprsIs() {
    if (!s_aprsIs.info) return;
    const AprsIsStatus st = aprsIsStatus();
    String t = String("State: ") + st.state;
    if (st.connected) {
        t += st.verified ? "  (verified)" : "  (login not verified)";
        if (st.server.length()) t += "\n" + st.server;
        t += "\nRX " + String(st.rxLines) + "  TX " + String(st.txLines);
    } else if (st.lastError.length()) {
        t += "\n" + st.lastError;
    }
    if (!g_config.aprsIsEnabled) t += "\nOff. Turn it on in Settings > Connections.";
    lv_label_set_text(s_aprsIs.info, t.c_str());
}

void aprsIsSave() {
    AppConfig next = g_config;
    next.aprsIsServer = lv_textarea_get_text(s_aprsIs.server);
    next.aprsIsServer.trim();
    const long port = atol(lv_textarea_get_text(s_aprsIs.port));
    next.aprsIsPort = port > 0 && port <= 65535 ? (uint16_t)port : 0;   // 0 fails validation
    next.aprsIsFilter = lv_textarea_get_text(s_aprsIs.filter);
    next.aprsIsFilter.trim();
    const char *pc = lv_textarea_get_text(s_aprsIs.passcode);
    next.aprsIsPasscode = *pc ? atoi(pc) : -1;
    next.igateRfToIs = isChecked(s_aprsIs.rfToIs);
    next.igateIsToRfMsgs = isChecked(s_aprsIs.isToRf);
    next.digiEnabled = isChecked(s_aprsIs.digi);
    const String err = configValidate(next);
    if (err.length()) {
        toast(err);
        return;
    }
    g_config = next;
    configSave();   // the APRS-IS client picks up the change within a second
    toast("APRS-IS settings saved");
}

void openAprsIs() {
    lv_group_t *grp;
    lv_obj_t *scr = newScreen(LV_SYMBOL_UPLOAD " APRS-IS", &grp);
    s_aprsIs.info = lv_label_create(scr);
    lv_obj_set_width(s_aprsIs.info, lv_pct(100));
    lv_label_set_long_mode(s_aprsIs.info, LV_LABEL_LONG_WRAP);
    s_aprsIs.server = formField(scr, grp, "Server", "rotate.aprs2.net", 64, g_config.aprsIsServer);
    s_aprsIs.port = formField(scr, grp, "Port", "14580", 5, String(g_config.aprsIsPort));
    lv_textarea_set_accepted_chars(s_aprsIs.port, "0123456789");
    s_aprsIs.filter = formField(scr, grp, "Filter", "m/50", 96, g_config.aprsIsFilter);
    s_aprsIs.passcode = formField(scr, grp, "Passcode (blank: from callsign)", "from callsign", 5,
                                    g_config.aprsIsPasscode >= 0 ? String(g_config.aprsIsPasscode) : String());
    lv_textarea_set_accepted_chars(s_aprsIs.passcode, "0123456789");
    s_aprsIs.rfToIs = formCheckbox(scr, grp, "Gate RF to APRS-IS", g_config.igateRfToIs);
    s_aprsIs.isToRf = formCheckbox(scr, grp, "Gate messages to RF", g_config.igateIsToRfMsgs);
    s_aprsIs.digi = formCheckbox(scr, grp, "Digipeater (WIDE1-1)", g_config.digiEnabled);
    lv_obj_t *b = lv_button_create(scr);
    lv_label_set_text(lv_label_create(b), LV_SYMBOL_SAVE " Save");
    lv_obj_add_event_cb(b, [](lv_event_t *) { aprsIsSave(); }, LV_EVENT_CLICKED, nullptr);
    lv_group_add_obj(grp, b);
    lv_obj_add_event_cb(scr, [](lv_event_t *) { s_aprsIs = {}; }, LV_EVENT_DELETE, nullptr);
    refreshAprsIs();
    pushScreen(scr, grp, refreshAprsIs);
}

// ── Station: callsign, SSID, symbol, comment, path ─────────────────────────

struct {
    lv_obj_t *call, *ssid, *symTable, *symCode, *comment, *path;
} s_station;

void stationSave() {
    AppConfig next = g_config;
    next.callsign = lv_textarea_get_text(s_station.call);
    next.callsign.trim();
    next.callsign.toUpperCase();
    const char *ssid = lv_textarea_get_text(s_station.ssid);
    const long n = *ssid ? atol(ssid) : 0;
    next.ssid = n >= 0 && n <= 15 ? (uint8_t)n : 16;   // 16 fails validation
    const char *t = lv_textarea_get_text(s_station.symTable);
    const char *c = lv_textarea_get_text(s_station.symCode);
    next.symbolTable = *t ? *t : '/';
    next.symbolCode = *c ? *c : '\0';   // empty fails validation
    next.comment = lv_textarea_get_text(s_station.comment);
    next.comment.trim();
    next.path = lv_textarea_get_text(s_station.path);
    next.path.trim();
    next.path.toUpperCase();
    const String err = configValidate(next);
    if (err.length()) {
        toast(err);
        return;
    }
    g_config = next;
    configSave();   // beacons and the APRS-IS login pick up the change
    toast("Station saved");
}

void openStation() {
    lv_group_t *grp;
    lv_obj_t *scr = newScreen(LV_SYMBOL_HOME " Station", &grp);
    s_station.call = formField(scr, grp, "Callsign", "N0CALL", 6, g_config.callsign);
    lv_textarea_set_accepted_chars(s_station.call, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789");
    s_station.ssid = formField(scr, grp, "SSID (0-15, 0 = none)", "0", 2, String(g_config.ssid));
    lv_textarea_set_accepted_chars(s_station.ssid, "0123456789");
    s_station.symTable = formField(scr, grp, "Symbol table (/ or \\, or an overlay)", "/", 1,
                                     String(g_config.symbolTable));
    s_station.symCode = formField(scr, grp, "Symbol code", ">", 1, String(g_config.symbolCode));
    s_station.comment = formField(scr, grp, "Comment", "Platy APRS", 43, g_config.comment);
    s_station.path = formField(scr, grp, "Path", "WIDE1-1,WIDE2-1", 64, g_config.path);
    lv_obj_t *b = lv_button_create(scr);
    lv_label_set_text(lv_label_create(b), LV_SYMBOL_SAVE " Save");
    lv_obj_add_event_cb(b, [](lv_event_t *) { stationSave(); }, LV_EVENT_CLICKED, nullptr);
    lv_group_add_obj(grp, b);
    makeNote(scr, "Symbols: / > car, / [ jogger, / - house, / k truck, \\ n overlay triangle.");
    lv_obj_add_event_cb(scr, [](lv_event_t *) { s_station = {}; }, LV_EVENT_DELETE, nullptr);
    pushScreen(scr, grp);
}

// Which KISS host link the Connections switch turns on: the last one used.
RfLink s_kissKind = RfLink::KissTcp;

#if HAS_KISS_HOST
// ── KISS TNC on the host (Direwolf over TCP, or a serial TNC) ───────────────

struct {
    lv_obj_t *info, *kind, *host, *port, *device, *baud;
    bool serial;
} s_kiss;

void refreshKiss() {
    if (!s_kiss.info) return;
    const KissHostStatus st = g_kissHost.status();
    String t = rfLinkIsKissHost(g_config.rfLink) ? String("State: ") + kissHostStateName(st.state)
                                                 : String("Off. Turn it on in Settings > Connections.");
    if (st.endpoint.length()) t += "\n" + st.endpoint;
    if (st.state == KissHostState::Connected) t += "\nRX " + String(st.rxFrames) + "  TX " + String(st.txFrames);
    else if (st.lastError.length()) t += "\n" + st.lastError;
    lv_label_set_text(s_kiss.info, t.c_str());
}

void kissShowKind() {
    lv_label_set_text(lv_obj_get_child(s_kiss.kind, 0), s_kiss.serial ? "Link: serial port" : "Link: TCP (Direwolf)");
    for (lv_obj_t *o : {s_kiss.host, s_kiss.port}) {
        lv_obj_set_hidden(o, s_kiss.serial);
        lv_obj_set_hidden(lv_obj_get_sibling(o, -1), s_kiss.serial);
    }
    for (lv_obj_t *o : {s_kiss.device, s_kiss.baud}) {
        lv_obj_set_hidden(o, !s_kiss.serial);
        lv_obj_set_hidden(lv_obj_get_sibling(o, -1), !s_kiss.serial);
    }
}

void kissSave() {
    AppConfig next = g_config;
    next.kissHost = lv_textarea_get_text(s_kiss.host);
    next.kissHost.trim();
    const long port = atol(lv_textarea_get_text(s_kiss.port));
    next.kissPort = port > 0 && port <= 65535 ? (uint16_t)port : 0;
    next.kissDevice = lv_textarea_get_text(s_kiss.device);
    next.kissDevice.trim();
    const long baud = atol(lv_textarea_get_text(s_kiss.baud));
    next.kissBaud = baud > 0 ? (uint32_t)baud : 9600;
    s_kissKind = s_kiss.serial ? RfLink::KissSerial : RfLink::KissTcp;
    if (rfLinkIsKissHost(next.rfLink)) next.rfLink = s_kissKind;
    if (next.kissPort == 0) {
        toast("Port must be 1-65535");
        return;
    }
    const String err = configValidate(next);
    if (err.length()) {
        toast(err);
        return;
    }
    g_config = next;
    configSave();
    g_kissHost.reconfigure();
    g_ble.reconfigure();
    g_lora.reconfigure();
    toast("KISS TNC settings saved");
}

void openKiss() {
    lv_group_t *grp;
    lv_obj_t *scr = newScreen(LV_SYMBOL_SHUFFLE " KISS TNC", &grp);
    s_kiss.serial = HAS_KISS_SERIAL &&
                    (rfLinkIsKissHost(g_config.rfLink) ? g_config.rfLink : s_kissKind) == RfLink::KissSerial;
    s_kiss.info = lv_label_create(scr);
    lv_obj_set_width(s_kiss.info, lv_pct(100));
    lv_label_set_long_mode(s_kiss.info, LV_LABEL_LONG_WRAP);
    s_kiss.kind = lv_button_create(scr);
    lv_label_create(s_kiss.kind);
    lv_obj_add_event_cb(s_kiss.kind, [](lv_event_t *) {
        s_kiss.serial = !s_kiss.serial;
        kissShowKind();
    }, LV_EVENT_CLICKED, nullptr);
    if (HAS_KISS_SERIAL) lv_group_add_obj(grp, s_kiss.kind);
    else lv_obj_add_flag(s_kiss.kind, LV_OBJ_FLAG_HIDDEN);   // TCP only
    s_kiss.host = formField(scr, grp, "Host", "localhost", 64, g_config.kissHost);
    s_kiss.port = formField(scr, grp, "Port", "8001", 5, String(g_config.kissPort));
    lv_textarea_set_accepted_chars(s_kiss.port, "0123456789");
    s_kiss.device = formField(scr, grp, "Serial device", "/dev/ttyUSB0", 64, g_config.kissDevice);
    s_kiss.baud = formField(scr, grp, "Baud", "9600", 6, String(g_config.kissBaud));
    lv_textarea_set_accepted_chars(s_kiss.baud, "0123456789");
    lv_obj_t *b = lv_button_create(scr);
    lv_label_set_text(lv_label_create(b), LV_SYMBOL_SAVE " Save");
    lv_obj_add_event_cb(b, [](lv_event_t *) { kissSave(); }, LV_EVENT_CLICKED, nullptr);
    lv_group_add_obj(grp, b);
    makeNote(scr, "Direwolf listens for KISS on TCP port 8001. A USB TNC is usually /dev/ttyUSB0 or /dev/ttyACM0.");
    lv_obj_add_event_cb(scr, [](lv_event_t *) { s_kiss = {}; }, LV_EVENT_DELETE, nullptr);
    kissShowKind();
    refreshKiss();
    pushScreen(scr, grp, refreshKiss);
}
#endif

// ── Connections (APRS-IS, TNC, LoRa) ───────────────────────────────

enum ConnKind { kConnAprsIs, kConnTnc, kConnLora, kConnKiss, kConnCount };

struct {
    lv_obj_t *bg;
    lv_group_t *grp;
    lv_obj_t *sw[kConnCount], *state[kConnCount];
} s_conn;
volatile int s_pendingConn = -2;   // -2 none, -1 close, else the ConnKind whose screen to open

bool connOn(int k) {
    switch (k) {
        case kConnAprsIs: return g_config.aprsIsEnabled;
        case kConnTnc: return g_config.rfLink == RfLink::Ble;
        case kConnKiss: return rfLinkIsKissHost(g_config.rfLink);
        default: return g_config.rfLink == RfLink::Lora;
    }
}

String connState(int k) {
    if (!connOn(k)) return "Off";
    switch (k) {
        case kConnAprsIs: return aprsIsStatus().state;
        case kConnTnc: return bleStateName(g_ble.status().state);
#if HAS_KISS_HOST
        case kConnKiss: return kissHostStateName(g_kissHost.status().state);
#endif
        default: return loraStateName(g_lora.status().state);
    }
}

void refreshConnections() {
    if (!s_conn.bg) return;
    for (int k = 0; k < kConnCount; k++) {
        if (!s_conn.sw[k]) continue;   // not on this board
        lv_obj_set_state(s_conn.sw[k], LV_STATE_CHECKED, connOn(k));
        lv_label_set_text(s_conn.state[k], connState(k).c_str());
    }
}

// The TNC and LoRa are one RF link at a time: turning one on turns the other off.
void connSet(int k, bool on) {
    if (k == kConnAprsIs) {
        g_config.aprsIsEnabled = on;
        configSave();
    } else {
        const RfLink mine = k == kConnTnc ? RfLink::Ble : k == kConnKiss ? s_kissKind : RfLink::Lora;
        if (on) g_config.rfLink = mine;
        else if (g_config.rfLink == mine || (k == kConnKiss && rfLinkIsKissHost(g_config.rfLink)))
            g_config.rfLink = RfLink::Off;
        configSave();
        g_lora.reconfigure();
#if HAS_KISS_HOST
        g_kissHost.reconfigure();
#endif
        if (on && k == kConnTnc && g_config.tncAddress.length()) g_ble.connectNow();
        else g_ble.reconfigure();
    }
    refreshConnections();
}

void openConnections() {
    if (s_conn.bg) return;
    oskHide();
    s_conn.bg = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_conn.bg, lv_pct(100), lv_display_get_vertical_resolution(lv_display_get_default()) - kStatusH);
    lv_obj_align(s_conn.bg, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_radius(s_conn.bg, 0, 0);
    lv_obj_set_style_border_width(s_conn.bg, 0, 0);
    lv_obj_set_style_bg_color(s_conn.bg, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_conn.bg, HAS_EINK ? LV_OPA_TRANSP : LV_OPA_70, 0);
    lv_obj_set_scrollable(s_conn.bg, false);
    // Tapping the backdrop closes.
    lv_obj_add_event_cb(s_conn.bg, [](lv_event_t *e) {
        if (lv_event_get_target(e) == lv_event_get_current_target(e)) s_pendingConn = -1;
    }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *box = lv_obj_create(s_conn.bg);
    modalBoxStyle(box);
    lv_obj_set_size(box, lv_pct(94), LV_SIZE_CONTENT);
    lv_obj_set_style_max_height(box, lv_pct(96), 0);
    lv_obj_center(box);
    lv_obj_set_style_pad_all(box, 6, 0);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(box, 6, 0);
    lv_label_set_text(lv_label_create(box), "Connections");

    s_conn.grp = lv_group_create();
    static const char *const kNames[kConnCount] = {"APRS-IS", "TNC " LV_SYMBOL_BLUETOOTH, "LoRa", "KISS TNC"};
    if (rfLinkIsKissHost(g_config.rfLink)) s_kissKind = g_config.rfLink;
    for (int k = 0; k < kConnCount; k++) {
        if (!HAS_BLE && k == kConnTnc) continue;
        if (!HAS_KISS_HOST && k == kConnKiss) continue;
        if (!HAS_LORA && k == kConnLora) continue;
        // [switch] [Name ........ state >]: the switch turns it on/off, the button opens its settings.
        lv_obj_t *row = lv_obj_create(box);
        lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_style_pad_all(row, 3, 0);   // room for the focus outline
        lv_obj_set_style_pad_column(row, 6, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
        lv_obj_set_scrollable(row, false);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

        lv_obj_t *sw = lv_switch_create(row);
        lv_obj_add_event_cb(sw, [](lv_event_t *e) {
            connSet((int)(intptr_t)lv_event_get_user_data(e),
                    lv_obj_has_state((lv_obj_t *)lv_event_get_target(e), LV_STATE_CHECKED));
        }, LV_EVENT_VALUE_CHANGED, (void *)(intptr_t)k);
        lv_group_add_obj(s_conn.grp, sw);
        s_conn.sw[k] = sw;

        lv_obj_t *b = lv_button_create(row);
        lv_obj_set_flex_grow(b, 1);
        lv_obj_set_flex_flow(b, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_hor(b, 8, 0);
        lv_obj_set_style_pad_ver(b, 6, 0);
        lv_obj_t *name = lv_label_create(b);
        lv_label_set_text(name, kNames[k]);
        lv_obj_set_flex_grow(name, 1);
        s_conn.state[k] = lv_label_create(b);
        lv_obj_set_style_text_font(s_conn.state[k], uiFont(12), 0);
        lv_label_set_text(lv_label_create(b), LV_SYMBOL_RIGHT);
        lv_obj_add_event_cb(b, [](lv_event_t *e) {
            s_pendingConn = (int)(intptr_t)lv_event_get_user_data(e);
        }, LV_EVENT_CLICKED, (void *)(intptr_t)k);
        lv_group_add_obj(s_conn.grp, b);
    }
#if HAS_BLE || HAS_KISS_HOST
    makeNote(box, "The radio links are one at a time: turning one on turns the others off.");
#endif
    lv_obj_t *close = lv_button_create(box);
    lv_obj_set_width(close, lv_pct(100));
    lv_label_set_text(lv_label_create(close), "Close");
    lv_obj_add_event_cb(close, [](lv_event_t *) { s_pendingConn = -1; }, LV_EVENT_CLICKED, nullptr);
    lv_group_add_obj(s_conn.grp, close);
    refreshConnections();

    lv_group_set_default(s_conn.grp);
    lv_indev_set_group(keyboardIndev(), s_conn.grp);
}

// Called from uiLoop, never from an event callback (it deletes objects).
void closeConnections(int open) {
    if (!s_conn.bg) return;
    lv_obj_delete(s_conn.bg);
    lv_group_delete(s_conn.grp);
    s_conn = {};
    lv_group_t *g = s_stack[s_depth - 1].grp;
    lv_group_set_default(g);
    lv_indev_set_group(keyboardIndev(), g);
    if (open == kConnAprsIs) openAprsIs();
    else if (open == kConnTnc) openTnc();
    else if (open == kConnLora) openLora();
#if HAS_KISS_HOST
    else if (open == kConnKiss) openKiss();
#endif
}

// ── Backup ───────────────────────────────────────────────────────────────────

void backupToSdNow() {
    String name, err;
    if (backupSaveToSd(false, name, err))
        openPlaceholder("Backup", ("Saved to SD card:\n/platy/backups/" + name +
                                   "\n\nPasswords are not included. Restore it from Settings > System or the web config.")
                                      .c_str());
    else openPlaceholder("Backup", ("Backup failed: " + err).c_str());
}

// ── Restore prompt (new flash, backups on the SD card) ──────────────────────

struct {
    std::vector<String> names;
    uint32_t rebootAtMs;
} s_restore;

void restoreFromSd(size_t idx) {
    if (idx >= s_restore.names.size() || s_restore.rebootAtMs) return;
    const String &name = s_restore.names[idx];
    JsonDocument doc;
    String err;
    if (!backupReadSd(name, doc, err) || !backupRestore(doc.as<JsonObjectConst>(), err)) {
        toast("Restore failed: " + err, 6000);
        return;
    }
    Serial.printf("[backup] restored %s; rebooting\n", name.c_str());
    toast("Restored " + name + ". Rebooting...", 5000);
    s_restore.rebootAtMs = millis() + 1500;
}

void openRestorePrompt(const std::vector<SdBackupInfo> &files) {
    lv_group_t *grp;
    lv_obj_t *scr = newScreen(LV_SYMBOL_SD_CARD " Restore settings?", &grp);
    makeNote(scr, "This device has no settings yet, but the SD card has backups. Pick one to restore "
                  "(the device reboots), or start fresh. Passwords are only restored if the backup includes them.");
    lv_obj_t *list = makeList(scr);
    s_restore.names.clear();
    lv_obj_t *first = nullptr;
    for (const auto &f : files) {
        String line = f.name;
        JsonDocument doc;
        String err;
        if (backupReadSd(f.name, doc, err)) {
            const char *call = doc["callsign"] | "";
            if (*call) line += String("\n") + call;
        }
        lv_obj_t *b = addWrapItem(list, grp, line.c_str(), [](lv_event_t *e) {
            restoreFromSd((size_t)(uintptr_t)lv_event_get_user_data(e));
        }, (void *)(uintptr_t)s_restore.names.size(), uiFont(14));
        if (!first) first = b;
        s_restore.names.push_back(f.name);
    }
    addItem(list, grp, LV_SYMBOL_CLOSE, "Start fresh (don't ask again)", [](lv_event_t *) {
        if (s_restore.rebootAtMs) return;
        configSave();   // a saved config means this prompt won't come back
        s_pendingNav = Nav::Back;
    });
    if (first) lv_group_focus_obj(first);
    pushScreen(scr, grp);
}

// ── Settings ─────────────────────────────────────────────────────────────────

// ── Splash ───────────────────────────────────────────────────────────────────

extern "C" const lv_image_dsc_t splash_img, splash_img_mono, splash_img_mono_small;   // tools/gen_splash.py
// E-paper gets line art drawn for 1 bit rather than the colour image cut down.
#ifdef PLATY_BIG_PANEL
extern "C" const lv_image_dsc_t splash_img_large;
const lv_image_dsc_t *const kSplashImg = &splash_img_large;   // 480x264
constexpr int kSp = 2;   // splash layout scale
#else
const lv_image_dsc_t *const kSplashImg = HAS_EINK ? &splash_img_mono : &splash_img;
constexpr int kSp = 1;
#endif

// The mascot over a deep-teal gradient, the name, a tagline and, unless null, a
// footer line.
// Laid out for 320x240 and centred across wider screens. Not part of any group:
// nothing on it takes focus.
lv_obj_t *buildSplash(const char *footer) {
    lv_obj_t *scr = lv_obj_create(nullptr);
    lv_obj_set_scrollable(scr, false);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x15506A), 0);
    lv_obj_set_style_bg_grad_color(scr, lv_color_hex(0x0A2230), 0);
    lv_obj_set_style_bg_grad_dir(scr, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    // E-paper: plain white with black text (set before the labels, which inherit it).
    const bool mono = HAS_EINK;
    if (mono) {
        lv_obj_set_style_bg_color(scr, lv_color_white(), 0);
        lv_obj_set_style_bg_grad_dir(scr, LV_GRAD_DIR_NONE, 0);
    }

    // The About screen's footer (version, heap, battery) sits at the bottom,
    // and the status bar covers the top while it is open.
    const int vres = lv_display_get_vertical_resolution(lv_display_get_default());
    int areaTop = 0, areaBottom = vres;
    if (footer) {
        lv_obj_t *foot = lv_label_create(scr);
        lv_label_set_text(foot, footer);
        lv_obj_set_style_text_font(foot, uiFont(12), 0);
        lv_obj_set_style_text_color(foot, mono ? lv_color_black() : lv_color_hex(0x9FC7D6), 0);
        lv_obj_set_style_text_align(foot, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(foot, LV_ALIGN_BOTTOM_MID, 0, -8);
        lv_obj_update_layout(foot);
        areaTop = kStatusH;
        areaBottom = lv_obj_get_y(foot) - 4;
    }

    // Image (132 tall) and title, plus the tagline when there's room (not on
    // About), make one block centred in the free area. The image is 240x132;
    // its speech bubble spans (0..88, 2..34) within it, top left, coming out
    // of the bill.
    // CrowPanel 5.0: everything at kSp times. Short panels (CardputerZero,
    // 170 px) shrink the image until the block fits; the text keeps its size.
    int imgH = 132 * kSp;
    const int textH = (footer ? 30 : 48) * kSp;   // title (and tagline) below the image
    const int avail = areaBottom - areaTop - 8;
    if (imgH + textH > avail) imgH = LV_MAX(avail - textH, 66);
    const int imgW = 240 * imgH / 132;
    const int blockH = imgH + textH;
    const int top = areaTop + (areaBottom - areaTop - blockH) / 2;
    const int left = (lv_display_get_horizontal_resolution(lv_display_get_default()) - imgW) / 2;
    lv_obj_t *img = lv_image_create(scr);
    lv_image_set_src(img, kSplashImg);
    lv_obj_set_pos(img, left, top);
    if (imgH != 132 * kSp) {
        lv_obj_set_size(img, imgW, imgH);
        lv_image_set_inner_align(img, LV_IMAGE_ALIGN_STRETCH);
    }

    // "CQ CQ" centred on the bubble, scaled with the image.
    const lv_font_t *cqFont = uiFont(kSp > 1 ? 24 : imgH < 120 ? 12 : 16);
    lv_obj_t *cq = lv_label_create(scr);
    lv_label_set_text(cq, "CQ CQ");
    lv_obj_set_style_text_font(cq, cqFont, 0);
    lv_obj_set_style_text_color(cq, mono ? lv_color_black() : lv_color_hex(0x15506A), 0);
    lv_obj_set_style_text_align(cq, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(cq, 88 * imgW / 240);
    lv_obj_set_pos(cq, left, top + 18 * imgH / 132 - lv_font_get_line_height(cqFont) / 2);

    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text(title, APP_NAME);
    lv_obj_set_style_text_font(title, uiFont(20), 0);
    lv_obj_set_style_text_color(title, mono ? lv_color_black() : lv_color_white(), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, top + imgH + 6 * kSp);

    if (footer) return scr;
    lv_obj_t *tag = lv_label_create(scr);
    lv_label_set_text(tag, "APRS in your pocket");
    lv_obj_set_style_text_font(tag, uiFont(14), 0);
    lv_obj_set_style_text_color(tag, mono ? lv_color_black() : lv_color_hex(0xFFC440), 0);
    lv_obj_align(tag, LV_ALIGN_TOP_MID, 0, top + imgH + 32 * kSp);
    return scr;
}

lv_obj_t *s_splash = nullptr;
uint32_t s_splashAtMs = 0;

// ── Screensaver: the platy drifting over black, bouncing off the edges ───────

#ifdef PLATY_BIG_PANEL
constexpr int kSaverW = 360, kSaverH = 198;  // the large splash image at 3/4
#else
constexpr int kSaverW = 120, kSaverH = 66;   // splash image at half size
#endif
struct {
    lv_obj_t *bg, *img;
    lv_timer_t *timer;
    int x, y, dx, dy;
} s_saver;

void saverStep(lv_timer_t *) {
    const int maxX = lv_obj_get_width(s_saver.bg) - kSaverW;
    const int maxY = lv_obj_get_height(s_saver.bg) - kSaverH;
    s_saver.x += s_saver.dx;
    s_saver.y += s_saver.dy;
    if (s_saver.x <= 0 || s_saver.x >= maxX) s_saver.dx = -s_saver.dx;
    if (s_saver.y <= 0 || s_saver.y >= maxY) s_saver.dy = -s_saver.dy;
    s_saver.x = LV_CLAMP(0, s_saver.x, maxX);
    s_saver.y = LV_CLAMP(0, s_saver.y, maxY);
    lv_obj_set_pos(s_saver.img, s_saver.x, s_saver.y);
}

void saverShow() {
    if (s_saver.bg) return;
#if HAS_EINK
    // A still card: moving it would refresh the panel every frame.
    s_saver.bg = lv_obj_create(lv_layer_sys());
    lv_obj_remove_style_all(s_saver.bg);
    lv_obj_set_size(s_saver.bg, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_color(s_saver.bg, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(s_saver.bg, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_saver.bg, false);
    // The smaller platy and the name, centred together.
    lv_obj_set_flex_flow(s_saver.bg, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_saver.bg, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_saver.bg, 8, 0);
    s_saver.img = lv_image_create(s_saver.bg);
    lv_image_set_src(s_saver.img, &splash_img_mono_small);
    lv_obj_t *name = lv_label_create(s_saver.bg);
    lv_label_set_text(name, APP_NAME);
    lv_obj_set_style_text_color(name, lv_color_black(), 0);
    lv_obj_set_style_text_font(name, uiFont(16), 0);
    return;
#endif
    s_saver.bg = lv_obj_create(lv_layer_sys());
    lv_obj_remove_style_all(s_saver.bg);
    lv_obj_set_size(s_saver.bg, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_color(s_saver.bg, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_saver.bg, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_saver.bg, false);
    s_saver.img = lv_image_create(s_saver.bg);
    lv_image_set_src(s_saver.img, kSplashImg);
    lv_obj_set_size(s_saver.img, kSaverW, kSaverH);
    lv_image_set_inner_align(s_saver.img, LV_IMAGE_ALIGN_STRETCH);
    lv_obj_update_layout(s_saver.bg);
    s_saver.x = (int)(esp_random() % (uint32_t)(lv_obj_get_width(s_saver.bg) - kSaverW));
    s_saver.y = (int)(esp_random() % (uint32_t)(lv_obj_get_height(s_saver.bg) - kSaverH));
    s_saver.dx = (esp_random() & 1) ? 1 : -1;
    s_saver.dy = (esp_random() & 1) ? 1 : -1;
    lv_obj_set_pos(s_saver.img, s_saver.x, s_saver.y);
    s_saver.timer = lv_timer_create(saverStep, 50, nullptr);
}

void saverHide() {
    if (!s_saver.bg) return;
    if (s_saver.timer) lv_timer_delete(s_saver.timer);
    lv_obj_delete(s_saver.bg);
    s_saver = {};
}

void openAbout() {
    char buf[160];
    snprintf(buf, sizeof(buf), APP_VERSION " - %s\nHeap %u - PSRAM %u - %u mV", boardName(),
             (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram(), (unsigned)boardBatteryMilliVolts());
    lv_group_t *grp = lv_group_create();
    pushScreen(buildSplash(buf), grp);
}

// ── Firmware update ──────────────────────────────────────────────────────────

struct {
    lv_obj_t *info, *install;
} s_ota;

void refreshOta() {
    const OtaStatus o = otaStatus();
    String t = String("Running ") + APP_VERSION + "\n";
    switch (o.state) {
        case OtaState::Idle: t += "Not checked yet."; break;
        case OtaState::Checking: t += "Checking..."; break;
        case OtaState::UpToDate: t += "Up to date (latest " + o.latest + ")."; break;
        case OtaState::Available: t += "Update available: " + o.latest; break;
        case OtaState::Installing:
            t += "Installing " + o.latest + "...\n" +
                 (o.total ? String(o.written * 100 / o.total) + "%" : String(o.written / 1024) + " KB");
            break;
        case OtaState::Done: t += "Installed " + o.latest + ". Rebooting..."; break;
        case OtaState::Failed: t += "Failed: " + o.error; break;
    }
    if (o.launcher) t = String("Running ") + APP_VERSION + "\nInstalled by Launcher: update through Launcher.";
    else if (!o.layoutOk) t = String("Running ") + APP_VERSION + "\nUpdates need the factory image: reflash over USB.";
    else if (WiFi.status() != WL_CONNECTED && o.state != OtaState::Installing) t += "\n\nNot on Wi-Fi.";
    lv_label_set_text(s_ota.info, t.c_str());
    if (o.state == OtaState::Available) lv_obj_set_hidden(s_ota.install, false);
    else lv_obj_set_hidden(s_ota.install, true);
}

void openOta() {
    lv_group_t *grp;
    lv_obj_t *scr = newScreen(LV_SYMBOL_DOWNLOAD " Firmware update", &grp);
    s_ota.info = lv_label_create(scr);
    lv_obj_set_width(s_ota.info, lv_pct(100));
    lv_label_set_long_mode(s_ota.info, LV_LABEL_LONG_WRAP);
    lv_obj_t *list = makeList(scr);
    addItem(list, grp, LV_SYMBOL_REFRESH, "Check for updates", [](lv_event_t *) {
        if (!otaStartCheck()) toast("Can't check now (busy, or not on Wi-Fi)");
        refreshOta();
    });
    s_ota.install = addItem(list, grp, LV_SYMBOL_DOWNLOAD, "Install update", [](lv_event_t *) {
        if (!otaStartInstall()) toast("Can't install now");
        refreshOta();
    });
    lv_obj_t *autoBtn = addItem(list, grp, LV_SYMBOL_OK, "", [](lv_event_t *e) {
        g_config.otaAutoInstall = !g_config.otaAutoInstall;
        configSave();
        lv_label_set_text(lv_obj_get_child((lv_obj_t *)lv_event_get_target(e), 1),
                          g_config.otaAutoInstall ? "Install automatically: on" : "Install automatically: off");
    });
    lv_label_set_text(lv_obj_get_child(autoBtn, 1),
                      g_config.otaAutoInstall ? "Install automatically: on" : "Install automatically: off");
    pushScreen(scr, grp, refreshOta);   // refreshed every second while on top
}

lv_obj_t *s_quickTa[AppConfig::kQuickMsgCount];

void saveQuickMsgs() {
    for (size_t i = 0; i < AppConfig::kQuickMsgCount; i++) {
        String t = lv_textarea_get_text(s_quickTa[i]);
        t.trim();
        g_config.quickMsgs[i] = t;
    }
    toast(configSave() ? "Quick messages saved" : "Save failed");
}

void openQuickMsgs() {
    lv_group_t *grp;
    lv_obj_t *scr = newScreen(LV_SYMBOL_EDIT " Quick messages", &grp);
    for (size_t i = 0; i < AppConfig::kQuickMsgCount; i++) {
        s_quickTa[i] = makeInput(scr, grp, (String("Quick message ") + (i + 1)).c_str(), 67);
        lv_textarea_set_text(s_quickTa[i], g_config.quickMsgs[i].c_str());
        lv_obj_add_event_cb(s_quickTa[i], [](lv_event_t *e) {
            const size_t i = (size_t)(uintptr_t)lv_event_get_user_data(e);
            if (i + 1 < AppConfig::kQuickMsgCount) lv_group_focus_obj(s_quickTa[i + 1]);
            else saveQuickMsgs();
        }, LV_EVENT_READY, (void *)(uintptr_t)i);
    }
    lv_obj_t *b = lv_button_create(scr);
    lv_label_set_text(lv_label_create(b), LV_SYMBOL_SAVE " Save");
    lv_obj_add_event_cb(b, [](lv_event_t *) { saveQuickMsgs(); }, LV_EVENT_CLICKED, nullptr);
    lv_group_add_obj(grp, b);
    makeNote(scr, "Shown as shortcuts when writing a message. Leave blank to hide one.");
    pushScreen(scr, grp);
}

void setSoundLabel(lv_obj_t *item) {
    lv_label_set_text(lv_obj_get_child(item, 1), (String("Sound: ") + alertSoundLabel(g_config.alertSound)).c_str());
}

void setVolumeLabel(lv_obj_t *item) {
    lv_label_set_text(lv_obj_get_child(item, 1), (String("Volume: ") + g_config.volumePct + "%").c_str());
}

// Settings items that open a modal with a slider (brightness, Monitor age
// refresh). Left/Right step it, the slider drags on touch screens, and
// Done/Back closes it and saves.
struct SliderSpec {
    const char *title;
    int32_t min, max, keyStep;           // slider positions; Left/Right move keyStep
    int32_t (*get)();                    // the setting as a position
    void (*set)(int32_t pos);            // apply a position (within min..max)
    String (*valueText)();               // shown above the slider
    void (*itemLabel)(lv_obj_t *item);   // the Settings item's text
    void (*done)() = nullptr;            // after closing and saving
};

struct {
    lv_obj_t *bg, *slider, *value, *item;
    lv_group_t *grp;
    const SliderSpec *spec;
} s_slider;
volatile bool s_pendingCloseSlider = false;

void sliderSet(int32_t pos) {
    const SliderSpec &sp = *s_slider.spec;
    sp.set(pos < sp.min ? sp.min : pos > sp.max ? sp.max : pos);
    pos = sp.get();
    if (lv_slider_get_value(s_slider.slider) != pos) lv_slider_set_value(s_slider.slider, pos, LV_ANIM_OFF);
    lv_label_set_text(s_slider.value, sp.valueText().c_str());
}

void openSlider(lv_obj_t *item, const SliderSpec &spec) {
    if (s_slider.bg) return;
    oskHide();
    s_slider.item = item;
    s_slider.spec = &spec;
    s_slider.bg = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_slider.bg, lv_pct(100), lv_display_get_vertical_resolution(lv_display_get_default()) - kStatusH);
    lv_obj_align(s_slider.bg, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_radius(s_slider.bg, 0, 0);
    lv_obj_set_style_border_width(s_slider.bg, 0, 0);
    lv_obj_set_style_bg_color(s_slider.bg, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_slider.bg, HAS_EINK ? LV_OPA_TRANSP : LV_OPA_70, 0);
    lv_obj_set_scrollable(s_slider.bg, false);
    lv_obj_add_event_cb(s_slider.bg, [](lv_event_t *e) {
        if (lv_event_get_target(e) == lv_event_get_current_target(e)) s_pendingCloseSlider = true;
    }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *box = lv_obj_create(s_slider.bg);
    modalBoxStyle(box);
    lv_obj_set_size(box, lv_pct(80), LV_SIZE_CONTENT);
    lv_obj_center(box);
    lv_obj_set_style_pad_all(box, 10, 0);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(box, 12, 0);
    lv_obj_set_scrollable(box, false);
    lv_obj_t *t = lv_label_create(box);
    lv_label_set_text(t, spec.title);
    s_slider.value = lv_label_create(box);
    lv_obj_set_style_text_font(s_slider.value, uiFont(18), 0);

    s_slider.grp = lv_group_create();
    s_slider.slider = lv_slider_create(box);
    lv_slider_set_range(s_slider.slider, spec.min, spec.max);
    lv_obj_set_width(s_slider.slider, lv_pct(90));
    lv_obj_set_height(s_slider.slider, 10);
    lv_obj_set_ext_click_area(s_slider.slider, 14);
    // Keys step by keyStep rather than the slider's own single steps.
    lv_obj_add_event_cb(s_slider.slider, [](lv_event_t *e) {
        const uint32_t k = lv_event_get_key(e);
        if (k == LV_KEY_ENTER) s_pendingCloseSlider = true;
        if (k != LV_KEY_LEFT && k != LV_KEY_RIGHT) return;
        const SliderSpec &sp = *s_slider.spec;
        sliderSet(sp.get() + (k == LV_KEY_RIGHT ? sp.keyStep : -sp.keyStep));
        lv_event_stop_processing(e);
    }, (lv_event_code_t)(LV_EVENT_KEY | LV_EVENT_PREPROCESS), nullptr);
    lv_obj_add_event_cb(s_slider.slider, [](lv_event_t *e) {
        sliderSet(lv_slider_get_value((lv_obj_t *)lv_event_get_target(e)));
    }, LV_EVENT_VALUE_CHANGED, nullptr);
    lv_group_add_obj(s_slider.grp, s_slider.slider);

    lv_obj_t *done = lv_button_create(box);
    lv_obj_set_width(done, lv_pct(100));
    lv_obj_t *dl = lv_label_create(done);
    lv_label_set_text(dl, "Done");
    lv_obj_center(dl);
    lv_obj_add_event_cb(done, [](lv_event_t *) { s_pendingCloseSlider = true; }, LV_EVENT_CLICKED, nullptr);
    lv_group_add_obj(s_slider.grp, done);

    sliderSet(spec.get());
    lv_group_set_default(s_slider.grp);
    lv_indev_set_group(keyboardIndev(), s_slider.grp);
    lv_group_focus_obj(s_slider.slider);
}

// Called from uiLoop, never from an event callback (it deletes objects).
void closeSlider() {
    if (!s_slider.bg) return;
    configSave();
    lv_obj_t *item = s_slider.item;
    const SliderSpec *spec = s_slider.spec;
    lv_obj_delete(s_slider.bg);
    lv_group_delete(s_slider.grp);
    s_slider = {};
    lv_group_t *g = s_stack[s_depth - 1].grp;
    lv_group_set_default(g);
    lv_indev_set_group(keyboardIndev(), g);
    if (item) spec->itemLabel(item);
    if (spec->done) spec->done();
}

// LoRa TX power, -9 to 22 dBm; the radio takes it when the slider closes.
const SliderSpec kLoraPowerSlider = {
    LV_SYMBOL_UPLOAD " TX power", -9, 22, 1,
    []() -> int32_t { return g_config.loraPowerDbm; },
    [](int32_t dbm) { g_config.loraPowerDbm = (int8_t)dbm; },
    []() -> String { return String(g_config.loraPowerDbm) + " dBm"; },
    [](lv_obj_t *item) { lv_label_set_text(lv_obj_get_child(item, 1), loraPowerLabel()); },
    []() { g_lora.reconfigure(); },
};

void openLoraPowerSlider(lv_obj_t *item) { openSlider(item, kLoraPowerSlider); }

// Brightness: not on e-paper, whose frontlight stays off.
constexpr int kBrightnessMin = 10, kBrightnessStep = 25;

String brightnessText(const char *prefix) {
    return String(prefix) + (g_config.brightness * 100 + 127) / 255 + "%";
}

void setBrightnessItemLabel(lv_obj_t *item) {
    lv_label_set_text(lv_obj_get_child(item, 1), brightnessText("Brightness: ").c_str());
}

const SliderSpec kBrightnessSlider = {
    LV_SYMBOL_EYE_OPEN " Brightness", kBrightnessMin, 255, kBrightnessStep,
    []() -> int32_t { return g_config.brightness; },
    [](int32_t level) {
        g_config.brightness = (uint8_t)level;
        screenApplyBrightness();
    },
    []() -> String { return brightnessText(""); },
    setBrightnessItemLabel,
};

// Monitor age refresh: the slider moves through the kMonitorAgeSecs stops.
String monAgeText(uint32_t s) {
    String t = s < 60 ? String(s) + " s" : String(s / 60) + " min";
    if (s >= 60 && s % 60) t += " " + String(s % 60) + " s";
    return t;
}

int32_t monAgePos() {   // the nearest stop
    const int v = g_config.monitorAgeSecs;
    int32_t best = 0;
    for (int i = 1; i < kMonitorAgeCount; i++)
        if (abs(kMonitorAgeSecs[i] - v) < abs(kMonitorAgeSecs[best] - v)) best = i;
    return best;
}

void setMonAgeItemLabel(lv_obj_t *item) {
    lv_label_set_text(lv_obj_get_child(item, 1),
                      (String(EL("Monitor age refresh: ", "Mon ages: ")) + monAgeText(g_config.monitorAgeSecs)).c_str());
}

const SliderSpec kMonAgeSlider = {
    LV_SYMBOL_LOOP " Monitor age refresh", 0, kMonitorAgeCount - 1, 1,
    monAgePos,
    // A value between stops (set over the API) stays until the slider moves.
    [](int32_t pos) {
        if (pos != monAgePos()) g_config.monitorAgeSecs = kMonitorAgeSecs[pos];
    },
    []() -> String { return "Every " + monAgeText(g_config.monitorAgeSecs); },
    setMonAgeItemLabel,
};

bool s_themeFromSettings = false;
lv_obj_t *s_themeItem = nullptr;  // in the newest Settings screen
lv_obj_t *s_orientItem = nullptr;
lv_obj_t *s_textSizeItem = nullptr;
lv_obj_t *s_accentItem = nullptr;
lv_obj_t **s_refocusItem = &s_themeItem;   // which item Settings reopens on after a rebuild
Orientation s_appliedOrient = Orientation::Landscape;
bool s_orientLabelDirty = false;   // Auto turned on/off from Settings


#if !HAS_EINK
// Any colour as #RRGGBB, with the button text colour.
struct {
    lv_obj_t *hex, *light;
} s_accentForm;

void accentCustomSave() {
    String hex = lv_textarea_get_text(s_accentForm.hex);
    hex.trim();
    if (hex.startsWith("#")) hex.remove(0, 1);
    bool ok = hex.length() == 6;
    for (size_t i = 0; ok && i < hex.length(); i++) ok = isxdigit((unsigned char)hex[i]);
    if (!ok) {
        toast("Enter a colour as #RRGGBB, e.g. #1E88E5");
        return;
    }
    const uint32_t rgb = strtoul(hex.c_str(), nullptr, 16);
    const bool light = isChecked(s_accentForm.light);
    if (rgb == g_config.accentColor && light == g_config.accentLightText) {
        s_pendingNav = Nav::Back;
        return;
    }
    // uiLoop() sees the change and rebuilds the UI in the new colour.
    g_config.accentColor = rgb;
    g_config.accentLightText = light;
    configSave();
    s_themeFromSettings = true;
    s_refocusItem = &s_accentItem;
}

void openAccentCustom() {
    lv_group_t *grp;
    lv_obj_t *scr = newScreen(LV_SYMBOL_TINT " Custom color", &grp);
    char cur[8];
    snprintf(cur, sizeof cur, "#%06lX", (unsigned long)(g_config.accentColor & 0xFFFFFF));
    s_accentForm.hex = formField(scr, grp, "Hex colour (#RRGGBB)", "#1E88E5", 7, cur);
    lv_textarea_set_accepted_chars(s_accentForm.hex, "#0123456789abcdefABCDEF");
    lv_obj_add_event_cb(s_accentForm.hex, [](lv_event_t *) { accentCustomSave(); }, LV_EVENT_READY, nullptr);
    s_accentForm.light = formCheckbox(scr, grp, "White button text", g_config.accentLightText);
    formButton(scr, grp, LV_SYMBOL_SAVE " Save", [](lv_event_t *) { accentCustomSave(); });
    makeNote(scr, "Unchecked: black text on the buttons.");
    lv_obj_add_event_cb(scr, [](lv_event_t *) { s_accentForm = {}; }, LV_EVENT_DELETE, nullptr);
    pushScreen(scr, grp);
}

// The accent presets as swatches: each option button in its own colour, then
// Custom... for any colour.
void openAccentChoice() {
    static ChoiceOpt opts[16];
    int focus = kAccentPresetCount;   // Custom...
    for (int i = 0; i < kAccentPresetCount; i++) {
        opts[i] = {kAccentPresets[i].name, false};
        if (kAccentPresets[i].rgb == g_config.accentColor) focus = i;
    }
    opts[kAccentPresetCount] = {"Custom...", false};
    openChoice("Accent color", nullptr, opts, kAccentPresetCount + 1, [](int pick) {
        if (pick == kAccentPresetCount) {
            openAccentCustom();
            return;
        }
        const uint32_t rgb = kAccentPresets[pick].rgb;
        if (rgb == g_config.accentColor) return;
        // uiLoop() sees the change and rebuilds the UI in the new colour.
        g_config.accentColor = rgb;
        g_config.accentLightText = !accentPrefersDarkText(rgb);
        configSave();
        s_themeFromSettings = true;
        s_refocusItem = &s_accentItem;
    }, focus, nullptr, true);
    if (!s_choice.bg) return;
    lv_obj_t *box = lv_obj_get_child(s_choice.bg, 0);
    int i = 0;
    for (uint32_t c = 0; c < lv_obj_get_child_count(box) && i < kAccentPresetCount; c++) {
        lv_obj_t *b = lv_obj_get_child(box, c);
        if (!lv_obj_check_type(b, &lv_button_class)) continue;
        const uint32_t rgb = kAccentPresets[i++].rgb;
        const lv_color_t text = accentPrefersDarkText(rgb) ? lv_color_black() : lv_color_white();
        lv_obj_set_style_bg_color(b, lv_color_hex(rgb), 0);
        lv_obj_set_style_bg_color(b, accentFocusBg(rgb), LV_STATE_FOCUS_KEY);
        lv_obj_set_style_text_color(b, text, 0);
        lv_obj_set_style_text_color(b, text, LV_STATE_FOCUS_KEY);
    }
}
#endif

// ── System: units, time zone, web password, SD card ─────────────────────────

struct {
    lv_obj_t *units, *tz, *pass, *log, *logIs;
} s_sys;

void refreshSystem() {
    if (!s_sys.units) return;
    setItemText(s_sys.units, g_config.units == Units::Metric ? "Units: Metric" : "Units: Imperial");
    setItemText(s_sys.tz, String(EL("Time zone: ", "TZ: ")) + tzLabel(g_config.timezone));
    setItemText(s_sys.pass, g_config.adminPassword.length() ? "Web password: Set" : "Web password: None");
    if (s_sys.log) {
        setItemText(s_sys.log, g_config.sdLog ? EL("SD packet log: On", "SD log: On") : EL("SD packet log: Off", "SD log: Off"));
        setItemText(s_sys.logIs, g_config.sdLogIs ? EL("Log APRS-IS packets: On", "Log IS: On")
                                                  : EL("Log APRS-IS packets: Off", "Log IS: Off"));
    }
}

void applyTimezone() {
    setenv("TZ", g_config.timezone.c_str(), 1);
    tzset();
    updateStatusBar();
}

lv_obj_t *s_tzTa;

void tzCustomSave() {
    String tz = lv_textarea_get_text(s_tzTa);
    tz.trim();
    if (tz.length() < 3 || tz.indexOf(' ') >= 0) {
        toast("Enter a POSIX TZ string, e.g. EST5EDT,M3.2.0,M11.1.0");
        return;
    }
    g_config.timezone = tz;
    configSave();
    applyTimezone();
    toast("Time zone saved");
    s_pendingNav = Nav::Back;
}

void openTzCustom() {
    lv_group_t *grp;
    lv_obj_t *scr = newScreen(LV_SYMBOL_LOOP " Time zone", &grp);
    s_tzTa = formField(scr, grp, "POSIX TZ string", "EST5EDT,M3.2.0,M11.1.0", 64, g_config.timezone);
    lv_obj_add_event_cb(s_tzTa, [](lv_event_t *) { tzCustomSave(); }, LV_EVENT_READY, nullptr);
    formButton(scr, grp, LV_SYMBOL_SAVE " Save", [](lv_event_t *) { tzCustomSave(); });
    makeNote(scr, "Name, hours west of UTC, then the daylight-saving rule. US Eastern: EST5EDT,M3.2.0,M11.1.0. "
                  "Central Europe: CET-1CEST,M3.5.0,M10.5.0/3.");
    pushScreen(scr, grp);
}

void openTzChoice() {
    static ChoiceOpt opts[32];
    const int n = std::min(kTzPresetCount, 31);
    int focus = n;   // Custom...
    for (int i = 0; i < n; i++) {
        opts[i] = {kTzPresets[i].name, false};
        if (g_config.timezone == kTzPresets[i].tz) focus = i;
    }
    opts[n] = {"Custom...", false};
    openChoice("Time zone", nullptr, opts, n + 1, [](int pick) {
        if (pick >= std::min(kTzPresetCount, 31)) {
            openTzCustom();
            return;
        }
        g_config.timezone = kTzPresets[pick].tz;
        configSave();
        applyTimezone();
        refreshSystem();
    }, focus);
}

struct {
    lv_obj_t *ta, *show;
} s_adminPw;

void adminPwSave() {
    const String pw = lv_textarea_get_text(s_adminPw.ta);
    if (pw != g_config.adminPassword) {
        g_config.adminPassword = pw;
        configSave();
        toast(pw.length() ? "Web password set" : "Web password removed");
    }
    s_pendingNav = Nav::Back;
}

void openAdminPassword() {
    lv_group_t *grp;
    lv_obj_t *scr = newScreen(LV_SYMBOL_EYE_CLOSE " Web password", &grp);
    s_adminPw.ta = formField(scr, grp, "Password (username: admin)", "none", 64, "");
    lv_textarea_set_password_mode(s_adminPw.ta, true);
    lv_obj_add_event_cb(s_adminPw.ta, [](lv_event_t *) { adminPwSave(); }, LV_EVENT_READY, nullptr);
    s_adminPw.show = formButton(scr, grp, LV_SYMBOL_EYE_OPEN " Show password", [](lv_event_t *e) {
        const bool hidden = !lv_textarea_get_password_mode(s_adminPw.ta);
        lv_textarea_set_password_mode(s_adminPw.ta, hidden);
        lv_label_set_text(lv_obj_get_child((lv_obj_t *)lv_event_get_target(e), 0),
                          hidden ? LV_SYMBOL_EYE_OPEN " Show password" : LV_SYMBOL_EYE_CLOSE " Hide password");
    });
    formButton(scr, grp, LV_SYMBOL_SAVE " Save", [](lv_event_t *) { adminPwSave(); });
    makeNote(scr, g_config.adminPassword.length()
                      ? "Protects the web config. A password is set; Save with the field blank to remove it."
                      : "Protects the web config. No password is set; anyone on your network can open it.");
    lv_obj_add_event_cb(scr, [](lv_event_t *) { s_adminPw = {}; }, LV_EVENT_DELETE, nullptr);
    pushScreen(scr, grp);
}

// Restore from SD: pick a backup (newest first), confirm, restore and reboot.
constexpr size_t kRestoreMax = 12;
std::vector<String> s_restoreLabels;
size_t s_restorePick;

void openRestoreChoice() {
    const auto files = backupListSd();
    if (files.empty()) {
        toast("No backups on the SD card");
        return;
    }
    s_restore.names.clear();
    s_restoreLabels.clear();
    for (size_t i = 0; i < files.size() && i < kRestoreMax; i++) {
        s_restore.names.push_back(files[i].name);
        // platy-aprs-20261214-153000.json -> 2026-12-14 15:30:00
        String n = files[i].name;
        if (n.startsWith("platy-aprs-")) n.remove(0, 11);
        if (n.endsWith(".json")) n.remove(n.length() - 5);
        if (n.length() == 15 && n[8] == '-')
            n = n.substring(0, 4) + "-" + n.substring(4, 6) + "-" + n.substring(6, 8) + " " + n.substring(9, 11) +
                ":" + n.substring(11, 13) + ":" + n.substring(13, 15);
        s_restoreLabels.push_back(n);
    }
    static ChoiceOpt opts[kRestoreMax];
    for (size_t i = 0; i < s_restoreLabels.size(); i++) opts[i] = {s_restoreLabels[i].c_str(), false};
    openChoice("Restore which backup?", "Newest first.", opts, (int)s_restoreLabels.size(), [](int pick) {
        s_restorePick = (size_t)pick;
        static const ChoiceOpt kConfirm[] = {{"Restore and reboot", true}};
        const String title = "Restore " + s_restoreLabels[s_restorePick] + "?";
        openChoice(title.c_str(), "Replaces all settings; the device reboots.", kConfirm, 1,
                   [](int) { restoreFromSd(s_restorePick); }, -1);
    });
}

void openSystem() {
    lv_group_t *grp;
    lv_obj_t *scr = newScreen(LV_SYMBOL_SETTINGS " System", &grp);
    lv_obj_t *list = makeList(scr);
    s_sys = {};
    s_sys.units = addItem(list, grp, LV_SYMBOL_SHUFFLE, "", [](lv_event_t *) {
        g_config.units = g_config.units == Units::Metric ? Units::Imperial : Units::Metric;
        configSave();
        refreshSystem();
    });
    s_sys.tz = addItem(list, grp, LV_SYMBOL_LOOP, "", [](lv_event_t *) { openTzChoice(); });
    s_sys.pass = addItem(list, grp, LV_SYMBOL_EYE_CLOSE, "", [](lv_event_t *) { openAdminPassword(); });
    if (sdHasSlot()) {
        s_sys.log = addItem(list, grp, LV_SYMBOL_FILE, "", [](lv_event_t *) {
            g_config.sdLog = !g_config.sdLog;
            configSave();   // the packet log reads it live
            refreshSystem();
        });
        s_sys.logIs = addItem(list, grp, LV_SYMBOL_FILE, "", [](lv_event_t *) {
            g_config.sdLogIs = !g_config.sdLogIs;
            configSave();
            refreshSystem();
        });
        addItem(list, grp, LV_SYMBOL_SD_CARD, EL("Backup settings to SD card", "SD backup"),
                [](lv_event_t *) { backupToSdNow(); });
        addItem(list, grp, LV_SYMBOL_DOWNLOAD, EL("Restore from SD card", "SD restore"),
                [](lv_event_t *) { openRestoreChoice(); });
    }
    lv_obj_add_event_cb(scr, [](lv_event_t *) { s_sys = {}; }, LV_EVENT_DELETE, nullptr);
    refreshSystem();
    pushScreen(scr, grp, refreshSystem);
}

void openSettings() {
    lv_group_t *grp;
    lv_obj_t *scr = newScreen(LV_SYMBOL_SETTINGS " Settings", &grp);
    lv_obj_t *list = makeList(scr);
    addItem(list, grp, LV_SYMBOL_HOME, "Station", [](lv_event_t *) { openStation(); });
#if HAS_WIFI_SETTINGS
    addItem(list, grp, LV_SYMBOL_WIFI, "Wi-Fi", [](lv_event_t *) { openWifi(true); });
#endif
    addItem(list, grp, LV_SYMBOL_EDIT, EL("Quick messages", "Quick msgs"), [](lv_event_t *) { openQuickMsgs(); });
    lv_obj_t *sp = addItem(list, grp, LV_SYMBOL_OK, "", [](lv_event_t *e) {
        g_config.spellCheck = !g_config.spellCheck;
        configSave();
        lv_label_set_text(lv_obj_get_child((lv_obj_t *)lv_event_get_target(e), 1),
                          g_config.spellCheck ? EL("Spell check: On", "Spelling: On") : EL("Spell check: Off", "Spelling: Off"));
    });
    lv_label_set_text(lv_obj_get_child(sp, 1),
                      g_config.spellCheck ? EL("Spell check: On", "Spelling: On") : EL("Spell check: Off", "Spelling: Off"));
    addItem(list, grp, LV_SYMBOL_GPS, EL("GPS & beacon", "GPS/beacon"), [](lv_event_t *) { openGps(); });
    addItem(list, grp, LV_SYMBOL_SHUFFLE, "Connections", [](lv_event_t *) { openConnections(); });
    addItem(list, grp, LV_SYMBOL_SETTINGS, "System", [](lv_event_t *) { openSystem(); });
#if HAS_SCREEN_TIMEOUT
    // Cycles through the timeout choices; the label shows the current one.
    lv_obj_t *to = addItem(list, grp, LV_SYMBOL_EYE_CLOSE, "", [](lv_event_t *e) {
        int i = 0;
        while (i < kScreenTimeoutCount && kScreenTimeoutSecs[i] != g_config.screenOnSecs) i++;
        g_config.screenOnSecs = kScreenTimeoutSecs[(i + 1) % kScreenTimeoutCount];
        configSave();
        lv_obj_t *b = (lv_obj_t *)lv_event_get_target(e);
        lv_label_set_text(lv_obj_get_child(b, 1),
                          (String(EL("Screen timeout: ", "Sleep: ")) + screenTimeoutLabel(g_config.screenOnSecs)).c_str());
    });
    lv_label_set_text(lv_obj_get_child(to, 1),
                      (String(EL("Screen timeout: ", "Sleep: ")) + screenTimeoutLabel(g_config.screenOnSecs)).c_str());
#if HAS_SCREENSAVER
    lv_obj_t *ss = addItem(list, grp, LV_SYMBOL_IMAGE, "", [](lv_event_t *e) {
        g_config.screenSaver = !g_config.screenSaver;
        configSave();
        lv_obj_t *b = (lv_obj_t *)lv_event_get_target(e);
        lv_label_set_text(lv_obj_get_child(b, 1), g_config.screenSaver ? EL("At timeout: Screensaver", "Saver: On") : EL("At timeout: Screen off", "Saver: Off"));
    });
    lv_label_set_text(lv_obj_get_child(ss, 1), g_config.screenSaver ? EL("At timeout: Screensaver", "Saver: On") : EL("At timeout: Screen off", "Saver: Off"));
#endif
#endif  // HAS_SCREEN_TIMEOUT
#if !HAS_EINK
    lv_obj_t *br = addItem(list, grp, LV_SYMBOL_EYE_OPEN, "", [](lv_event_t *e) {
        openSlider((lv_obj_t *)lv_event_get_target(e), kBrightnessSlider);
    });
    setBrightnessItemLabel(br);
#endif
    if (audioPresent()) {
        // Each press moves to the next style or volume and plays the new-message tone with it.
        lv_obj_t *snd = addItem(list, grp, LV_SYMBOL_BELL, "", [](lv_event_t *e) {
            g_config.alertSound = (AlertSound)(((uint8_t)g_config.alertSound + 1) % kAlertSoundCount);
            configSave();
            alertPreview(g_config.alertSound);
            setSoundLabel((lv_obj_t *)lv_event_get_target(e));
        });
        setSoundLabel(snd);
        if (audioHasVolume()) {
            lv_obj_t *vol = addItem(list, grp, LV_SYMBOL_VOLUME_MAX, "", [](lv_event_t *e) {
                g_config.volumePct = g_config.volumePct >= 100 ? 0 : g_config.volumePct + 10;
                configSave();
                alertPreview(g_config.alertSound == AlertSound::Off ? AlertSound::Default : g_config.alertSound);
                setVolumeLabel((lv_obj_t *)lv_event_get_target(e));
            });
            setVolumeLabel(vol);
        }
    }
    if (alertVibratePresent()) {
        // Turning it on buzzes once to show it works.
        lv_obj_t *vib = addItem(list, grp, LV_SYMBOL_BELL, "", [](lv_event_t *e) {
            g_config.vibrate = !g_config.vibrate;
            configSave();
            if (g_config.vibrate) alertVibratePreview();
            lv_label_set_text(lv_obj_get_child((lv_obj_t *)lv_event_get_target(e), 1),
                              g_config.vibrate ? "Vibrate: On" : "Vibrate: Off");
        });
        lv_label_set_text(lv_obj_get_child(vib, 1), g_config.vibrate ? "Vibrate: On" : "Vibrate: Off");
    }
    if (notifyLedPresent()) {
        // Each press moves to the next colour and blinks it once.
        lv_obj_t *led = addItem(list, grp, LV_SYMBOL_CHARGE, "", [](lv_event_t *e) {
            g_config.ledColor = (LedColor)(((uint8_t)g_config.ledColor + 1) % kLedColorCount);
            configSave();
            notifyLedPreview(g_config.ledColor);
            lv_label_set_text(lv_obj_get_child((lv_obj_t *)lv_event_get_target(e), 1),
                              (String("Message light: ") + ledColorLabel(g_config.ledColor)).c_str());
        });
        lv_label_set_text(lv_obj_get_child(led, 1),
                          (String("Message light: ") + ledColorLabel(g_config.ledColor)).c_str());
    }
    if (notifyKbBlinkPresent()) {
        // Turning it on blinks the keyboard once to show it works.
        lv_obj_t *kb = addItem(list, grp, LV_SYMBOL_KEYBOARD, "", [](lv_event_t *e) {
            g_config.kbBlink = !g_config.kbBlink;
            configSave();
            notifyLedApplySetting();
            if (g_config.kbBlink) notifyLedPreview(LedColor::White);
            lv_label_set_text(lv_obj_get_child((lv_obj_t *)lv_event_get_target(e), 1),
                              g_config.kbBlink ? EL("Keyboard blink: On", "Kbd blink: On") : EL("Keyboard blink: Off", "Kbd blink: Off"));
        });
        lv_label_set_text(lv_obj_get_child(kb, 1), g_config.kbBlink ? EL("Keyboard blink: On", "Kbd blink: On") : EL("Keyboard blink: Off", "Kbd blink: Off"));
    }
    if (notifyLightPresent()) {
        lv_obj_t *lto = addItem(list, grp, LV_SYMBOL_CHARGE, "", [](lv_event_t *e) {
            int i = 0;
            while (i < kLedTimeoutCount && kLedTimeoutSecs[i] != g_config.ledTimeoutSecs) i++;
            g_config.ledTimeoutSecs = kLedTimeoutSecs[(i + 1) % kLedTimeoutCount];
            configSave();
            lv_label_set_text(lv_obj_get_child((lv_obj_t *)lv_event_get_target(e), 1),
                              (String(EL("Light timeout: ", "Blink: ")) + ledTimeoutLabel(g_config.ledTimeoutSecs)).c_str());
        });
        lv_label_set_text(lv_obj_get_child(lto, 1),
                          (String(EL("Light timeout: ", "Blink: ")) + ledTimeoutLabel(g_config.ledTimeoutSecs)).c_str());
    }
    s_themeItem = nullptr;
#if !HAS_EINK
    lv_obj_t *th = addItem(list, grp, LV_SYMBOL_EYE_OPEN, "", [](lv_event_t *) {
        // uiLoop() sees the change and rebuilds the UI in the new theme.
        g_config.theme = g_config.theme == UiTheme::Light ? UiTheme::Dark : UiTheme::Light;
        configSave();
        s_themeFromSettings = true;
        s_refocusItem = &s_themeItem;
    });
    s_themeItem = th;
    lv_label_set_text(lv_obj_get_child(th, 1), g_config.theme == UiTheme::Light ? "Theme: Light" : "Theme: Dark");
    lv_obj_t *ac = addItem(list, grp, LV_SYMBOL_TINT, "", [](lv_event_t *) { openAccentChoice(); });
    s_accentItem = ac;
    lv_label_set_text(lv_obj_get_child(ac, 1), (String("Accent color: ") + accentLabel(g_config.accentColor)).c_str());
#endif
    lv_obj_t *ts = addItem(list, grp, LV_SYMBOL_EDIT, "", [](lv_event_t *) {
        static const ChoiceOpt kOpts[] = {{"Small", false}, {"Medium", false}, {"Large", false}, {"X-Large", false}};
        openChoice("Text size", nullptr, kOpts, 4, [](int pick) {
            if ((TextSize)pick == g_config.textSize) return;
            // uiLoop() sees the change and rebuilds the UI with the new fonts.
            g_config.textSize = (TextSize)pick;
            configSave();
            s_themeFromSettings = true;
            s_refocusItem = &s_textSizeItem;
        }, (int)g_config.textSize, nullptr, true);
    });
    s_textSizeItem = ts;
    lv_label_set_text(lv_obj_get_child(ts, 1), (String(EL("Text size: ", "Text: ")) + textSizeLabel(g_config.textSize)).c_str());
    s_orientItem = nullptr;
    if (displayCanRotate() && !keyboardAttached()) {   // a keyboard locks it
        lv_obj_t *ori = addItem(list, grp, LV_SYMBOL_REFRESH, "", [](lv_event_t *) {
            // Last, on boards with a tilt sensor: "Auto" follows how the device
            // is held; the fixed choice is kept for when it lies flat.
            static const ChoiceOpt kOpts[] = {{"Landscape", false}, {"Landscape 180", false},
                                              {"Portrait", false}, {"Portrait 180", false},
                                              {"Auto (tilt)", false}};
            constexpr int kAuto = 4;
            openChoice("Orientation", nullptr, kOpts, HAS_AUTO_ROTATE ? 5 : 4, [](int pick) {
                const bool autoRot = pick == kAuto;
                if (autoRot == g_config.autoRotate && (autoRot || (Orientation)pick == g_config.orientation)) return;
                // uiLoop() rotates the display and rebuilds the UI.
                g_config.autoRotate = autoRot;
                if (!autoRot) g_config.orientation = (Orientation)pick;
                configSave();
                s_themeFromSettings = true;
                s_refocusItem = &s_orientItem;
                s_orientLabelDirty = true;
            }, HAS_AUTO_ROTATE && g_config.autoRotate ? kAuto : (int)g_config.orientation, nullptr, true);
        });
        s_orientItem = ori;
        lv_label_set_text(lv_obj_get_child(ori, 1),
                          (String("Orientation: ") +
                           (HAS_AUTO_ROTATE && g_config.autoRotate ? "Auto" : orientationLabel(g_config.orientation)))
                              .c_str());
    }
    lv_obj_t *ma = addItem(list, grp, LV_SYMBOL_LOOP, "", [](lv_event_t *e) {
        openSlider((lv_obj_t *)lv_event_get_target(e), kMonAgeSlider);
    });
    setMonAgeItemLabel(ma);
#if !PLATY_LINUX
    addItem(list, grp, LV_SYMBOL_DOWNLOAD, EL("Firmware update", "Update"), [](lv_event_t *) { openOta(); });
#endif
    addItem(list, grp, LV_SYMBOL_LIST, "About", [](lv_event_t *) { openAbout(); });
    addItem(list, grp, LV_SYMBOL_REFRESH, "Reboot", [](lv_event_t *) { ESP.restart(); });
#if HAS_TOUCH
    // Wide touch screens (CrowPanel landscape): two columns of tiles with the
    // full labels.
    const int32_t hres = lv_display_get_horizontal_resolution(lv_display_get_default());
    if (hres >= 400) {
        lv_obj_set_flex_flow(list, LV_FLEX_FLOW_ROW_WRAP);
        lv_obj_set_style_pad_column(list, 6, 0);
        const int32_t colW = (hres - 8 - 6 - 6) / 2;   // screen pad, list pad, column gap
        for (uint32_t i = 0; i < lv_obj_get_child_count(list); i++)
            lv_obj_set_width(lv_obj_get_child(list, i), colW);
    }
#endif
    pushScreen(scr, grp);
}

// ── Info modal ───────────────────────────────────────────────────────────────

struct {
    lv_obj_t *bg, *qr, *text;
    lv_group_t *grp;
    String key;
} s_info;

// The status summary: shown in the info modal, or on CrowPanel 5.0's home.
String infoText() {
    const WifiStatus w = wifiStatus();
    const BleStatus b = g_ble.status();
    String t = g_config.fullCallsign() + "\n";
    if (w.staConnected) t += "Wi-Fi: " + w.staSsid + "\nhttp://" + w.staIp + (WEB_PORT != 80 ? ":" + String(WEB_PORT) : String()) + "\n";
    else if (!w.enabled) t += "Wi-Fi: off\n";
    else if (w.staConfigured) t += "Wi-Fi: connecting to " + w.staSsid + "...\n";
    else t += "Wi-Fi: not set up\n";
    if (w.apActive) t += "Setup AP: " + w.apSsid + "\nhttp://" + w.apIp + "\n";
    if (g_config.rfLink == RfLink::Lora) {
        t += loraSummary();
    } else if (g_config.rfLink == RfLink::Off) {
        t += "Radio link: off";
#if HAS_KISS_HOST
    } else if (rfLinkIsKissHost(g_config.rfLink)) {
        const KissHostStatus k = g_kissHost.status();
        t += String("KISS TNC: ") + kissHostStateName(k.state);
        if (k.endpoint.length()) t += " (" + k.endpoint + ")";
#endif
    } else {
        t += String("TNC: ") + bleStateName(b.state);
        if (b.peerName.length()) t += " (" + b.peerName + ")";
    }
    if (g_config.aprsIsEnabled) {
        const AprsIsStatus is = aprsIsStatus();
        t += String("\nAPRS-IS: ") + is.state + (is.connected && !is.verified ? " (unverified)" : "");
    }
    t += "\nStations heard: " + String(stationDbCount());
    if (sdHasSlot()) t += "\nSD: " + sdStatusText();
    const GpsFix g = gpsFix();
    t += String("\nGPS: ") + (!g.enabled ? "off" : g.valid ? "fix, " + String(g.sats) + " sats" : g.alive ? "searching" : "no data");
    const BeaconStatus bs = beaconStatus();
    t += String("\nBeacon: ") + bs.mode + (bs.waitingFor.length() ? " (waiting for " + bs.waitingFor + ")" : String());
    return t;
}

// The setup AP's QR code (join with no password), hidden while the AP is off.
void updateApQr(lv_obj_t *qr, const WifiStatus &w) {
    if (w.apActive) {
        const String q = "WIFI:T:nopass;S:" + w.apSsid + ";;";
        lv_qrcode_update(qr, q.c_str(), q.length());
        lv_obj_set_hidden(qr, false);
    } else {
        lv_obj_set_hidden(qr, true);
    }
}

lv_obj_t *makeApQr(lv_obj_t *parent, int size) {
    lv_obj_t *qr = lv_qrcode_create(parent);
    lv_qrcode_set_size(qr, size);
    lv_qrcode_set_dark_color(qr, lv_color_black());
    lv_qrcode_set_light_color(qr, lv_color_white());
    lv_obj_set_style_border_color(qr, lv_color_white(), 0);
    lv_obj_set_style_border_width(qr, 3, 0);
    lv_obj_set_hidden(qr, true);
    return qr;
}

void refreshInfo() {
    if (!s_info.bg) return;
    const WifiStatus w = wifiStatus();
    const String t = infoText();
    const String key = t + String(w.apActive);
    if (key == s_info.key) return;
    s_info.key = key;
    lv_label_set_text(s_info.text, t.c_str());
    updateApQr(s_info.qr, w);
}

void closeInfo() {
    if (!s_info.bg) return;
    lv_obj_delete(s_info.bg);
    lv_group_delete(s_info.grp);
    s_info = {};
    lv_group_t *g = s_stack[s_depth - 1].grp;
    lv_group_set_default(g);
    lv_indev_set_group(keyboardIndev(), g);
}

void openInfo() {
    if (s_info.bg) return;
    // Dimmed backdrop below the status bar; the box takes all key input.
    s_info.bg = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_info.bg, lv_pct(100), lv_display_get_vertical_resolution(lv_display_get_default()) - kStatusH);
    lv_obj_align(s_info.bg, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_radius(s_info.bg, 0, 0);
    lv_obj_set_style_border_width(s_info.bg, 0, 0);
    lv_obj_set_style_bg_color(s_info.bg, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_info.bg, HAS_EINK ? LV_OPA_TRANSP : LV_OPA_70, 0);
    lv_obj_set_scrollable(s_info.bg, false);

    lv_obj_t *box = lv_obj_create(s_info.bg);
    modalBoxStyle(box);
    lv_obj_set_size(box, lv_pct(94), LV_SIZE_CONTENT);
    lv_obj_set_style_max_height(box, lv_pct(100), 0);
    lv_obj_center(box);
    lv_obj_set_style_pad_all(box, 8, 0);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(box, 6, 0);

    s_info.qr = makeApQr(box, 96);

    s_info.text = lv_label_create(box);
    lv_obj_set_width(s_info.text, lv_pct(100));
    lv_label_set_long_mode(s_info.text, LV_LABEL_LONG_WRAP);

    lv_obj_t *close = lv_button_create(box);
    lv_obj_t *cl = lv_label_create(close);
    lv_label_set_text(cl, "Close");
    lv_obj_add_event_cb(close, [](lv_event_t *) { s_pendingCloseInfo = true; }, LV_EVENT_CLICKED, nullptr);

    s_info.grp = lv_group_create();
    lv_group_add_obj(s_info.grp, close);
    lv_group_set_default(s_info.grp);
    lv_indev_set_group(keyboardIndev(), s_info.grp);
    refreshInfo();
}

// ── Home ─────────────────────────────────────────────────────────────────────

// CrowPanels: the home screen shows the status beside the tiles, in place of
// the Status tile and its modal.
#if defined(DEVICE_CROWPANEL_50) || defined(DEVICE_CROWPANEL_35)
#define HOME_STATUS_PANEL 1
#else
#define HOME_STATUS_PANEL 0
#endif

struct {
    bool apWasActive;
    lv_obj_t *info, *qr;   // HOME_STATUS_PANEL: the status panel beside the tiles
    String key;
} s_home;

void refreshHome() {
#if HOME_STATUS_PANEL
    // The status is always on screen here, QR code included, so nothing pops up.
    if (!s_home.info) return;
    const WifiStatus w = wifiStatus();
    const String t = infoText();
    const String key = t + String(w.apActive);
    if (key == s_home.key) return;
    s_home.key = key;
    lv_label_set_text(s_home.info, t.c_str());
    updateApQr(s_home.qr, w);
    return;
#endif
    // Pop the info up by itself whenever the setup AP comes on, so the QR code
    // is there for first-time setup.
    const bool ap = wifiStatus().apActive;
    if (ap && !s_home.apWasActive && s_depth == 1) openInfo();
    s_home.apWasActive = ap;
}

void buildHome() {
    lv_group_t *grp;
    lv_obj_t *scr = newScreen(nullptr, &grp);

    struct Tile {
        const char *icon, *label, *shortLabel;
        lv_event_cb_t cb;
    };
    static const Tile kTiles[] = {
        {LV_SYMBOL_LIST, "Stations", nullptr, [](lv_event_t *) { openStations(); }},
        {LV_SYMBOL_ENVELOPE, "Messages", nullptr, [](lv_event_t *) { openMessages(); }},
        {LV_SYMBOL_EYE_OPEN, "Monitor", nullptr, [](lv_event_t *) { openMonitor(); }},
        {LV_SYMBOL_UPLOAD, "Send beacon now", "Beacon", [](lv_event_t *) { beaconNowUi(); }},
        {LV_SYMBOL_GPS, "Map", nullptr, [](lv_event_t *) { openMap(); }},
#if !HOME_STATUS_PANEL   // otherwise home shows the status itself
        {LV_SYMBOL_WIFI, "Status & connection info", "Status", [](lv_event_t *) { openInfo(); }},
#endif
        {LV_SYMBOL_SETTINGS, "Settings", nullptr, [](lv_event_t *) { openSettings(); }},
    };
    constexpr int kN = sizeof(kTiles) / sizeof(kTiles[0]);
    constexpr int kRows = (kN + 1) / 2;

    // Two columns, the rows sharing the height; an odd last tile spans both.
    static const int32_t kCols[] = {LV_GRID_FR(1), LV_GRID_FR(1), LV_GRID_TEMPLATE_LAST};
    static int32_t kRowDsc[kRows + 1];
    for (int r = 0; r < kRows; r++) kRowDsc[r] = LV_GRID_FR(1);
    kRowDsc[kRows] = LV_GRID_TEMPLATE_LAST;

    lv_obj_t *parent = scr;
#if HOME_STATUS_PANEL
    // Status on the left, tiles on the right; stacked in portrait.
    const bool portrait = lv_display_get_vertical_resolution(lv_display_get_default()) > lv_display_get_horizontal_resolution(lv_display_get_default());
    parent = lv_obj_create(scr);
    lv_obj_remove_style_all(parent);
    lv_obj_set_width(parent, lv_pct(100));
    lv_obj_set_flex_grow(parent, 1);
    lv_obj_set_flex_flow(parent, portrait ? LV_FLEX_FLOW_COLUMN : LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_all(parent, 2, 0);
    lv_obj_set_style_pad_gap(parent, 6, 0);
    lv_obj_set_scrollable(parent, false);

    lv_obj_t *panel = lv_obj_create(parent);
    lv_obj_set_size(panel, portrait ? lv_pct(100) : lv_pct(40), portrait ? LV_SIZE_CONTENT : lv_pct(100));
    lv_obj_set_style_pad_all(panel, 8, 0);
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(panel, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(panel, 6, 0);
    s_home.qr = makeApQr(panel, lv_display_get_vertical_resolution(lv_display_get_default()) >= 400 ? 120 : 96);
    s_home.info = lv_label_create(panel);
    lv_obj_set_width(s_home.info, lv_pct(100));
    lv_label_set_long_mode(s_home.info, LV_LABEL_LONG_WRAP);
    if (lv_display_get_vertical_resolution(lv_display_get_default()) < 400) lv_obj_set_style_text_font(s_home.info, uiFont(12), 0);
    s_home.key = "";
#endif

    lv_obj_t *grid = lv_obj_create(parent);
    lv_obj_remove_style_all(grid);
    lv_obj_set_width(grid, lv_pct(100));
    lv_obj_set_flex_grow(grid, 1);
#if HOME_STATUS_PANEL
    if (!portrait) lv_obj_set_height(grid, lv_pct(100));
#endif
    lv_obj_set_style_pad_all(grid, 2, 0);
    lv_obj_set_style_pad_gap(grid, 6, 0);
    lv_obj_set_scrollable(grid, false);
    lv_obj_set_grid_dsc_array(grid, kCols, kRowDsc);

    lv_obj_t *first = nullptr;
    for (int i = 0; i < kN; i++) {
        const Tile &t = kTiles[i];
        lv_obj_t *b = lv_button_create(grid);
        const bool span = i == kN - 1 && kN % 2;
        lv_obj_set_grid_cell(b, LV_GRID_ALIGN_STRETCH, i % 2, span ? 2 : 1, LV_GRID_ALIGN_STRETCH, i / 2, 1);
        lv_obj_set_style_pad_all(b, 4, 0);

        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text_fmt(l, "%s  %s", t.icon, t.label);
        lv_obj_set_width(l, lv_pct(100));
        lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(l, uiFont(16), 0);
        lv_obj_center(l);

        lv_obj_add_event_cb(b, t.cb, LV_EVENT_CLICKED, nullptr);
        lv_group_add_obj(grp, b);
        if (!first) first = b;
    }
    lv_group_focus_obj(first);
    // LVGL only shows the focus ring after a key press; with a keyboard, show it from the start.
    if (keyboardAttached()) lv_obj_add_state(lv_group_get_focused(grp), LV_STATE_FOCUS_KEY);

    // A label that would wrap (narrow screen, big text) takes its short form.
    lv_obj_update_layout(grid);
    for (int i = 0; i < kN; i++) {
        if (!kTiles[i].shortLabel) continue;
        lv_obj_t *l = lv_obj_get_child(lv_obj_get_child(grid, i), 0);
        const lv_font_t *f = lv_obj_get_style_text_font(l, LV_PART_MAIN);
        const char *txt = lv_label_get_text(l);
        lv_text_attributes_t attr = {};
        attr.letter_space = lv_obj_get_style_text_letter_space(l, LV_PART_MAIN);
        if (lv_text_get_width(txt, strlen(txt), f, &attr) > lv_obj_get_content_width(l))
            lv_label_set_text_fmt(l, "%s  %s", kTiles[i].icon, kTiles[i].shortLabel);
    }

    pushScreen(scr, grp, refreshHome);
#if HOME_STATUS_PANEL
    refreshHome();
#endif
}

// Runs inside LVGL's indev read; navigation is deferred to uiLoop() so no
// screen is deleted while LVGL is still processing input for it.
bool hotkey(uint8_t key) {
    if (spellHandleKey(key)) return true;
    switch (key) {
        case RK_BACK: s_pendingNav = Nav::Back; return true;
        case RK_HOME: s_pendingNav = Nav::Home; return true;
        case RK_MESSAGE: s_pendingNav = Nav::Messages; return true;
        case RK_MAP: s_pendingNav = Nav::Map; return true;
        case RK_SUB_BACK: s_pendingNav = Nav::Stations; return true;
        case RK_MONITOR: s_pendingNav = Nav::Monitor; return true;
        case RK_FAVORITE: s_pendingFav = true; return true;
        default: return false;
    }
}

// While someone is configuring the device from a phone through the setup AP,
// the screen must not time out under them; once the AP closes (setup done),
// bring it back so they see the device come up.
void holdScreenForSetupAp() {
    static bool held = false;
    const WifiStatus w = wifiStatus();
    const bool hold = w.apActive && (w.apReason == ApReason::Setup || w.apReason == ApReason::Manual);
    if (hold) screenNoteActivity();
    else if (held && screenAsleep() && !screenTryWake("setup done")) return;  // retry after guard
    held = hold;
}

// Switches to g_config.theme or a new orientation (changed in Settings or the
// web config). Objects carry colours and sizes from when they were built, so
// rebuild the status bar and home; if this came from Settings, reopen it on
// the item that changed.
void rebuildForTheme() {
    const bool inSettings = s_themeFromSettings;
    s_themeFromSettings = false;
    closeQuickPicker(-1);
    closeInfo();
    closeChoice(-1);
    popToHome();
#if HAS_TOUCH && !HAS_KEYBOARD
    if (s_osk) {
        lv_obj_delete(s_osk);
        s_osk = nullptr;
    }
#endif
    if (s_toast) {
        lv_obj_delete(s_toast);
        s_toast = nullptr;
    }
    themeInit();
    lv_obj_delete(lv_obj_get_parent(s_sbCall));
    s_sbBack = nullptr;
    buildStatusBar();
    const Screen old = s_stack[0];
    s_depth = 0;
    buildHome();
    lv_group_delete(old.grp);
    lv_obj_delete(old.scr);
    updateStatusBar();
    if (inSettings) {
        openSettings();
        lv_group_t *g = s_stack[s_depth - 1].grp;
        if (lv_obj_t *item = *s_refocusItem) {
            lv_group_focus_obj(item);
            lv_obj_scroll_to_view(item, LV_ANIM_OFF);
        }
    }
}

void tick(lv_timer_t *) {
    holdScreenForSetupAp();
    updateStatusBar();
    if (s_depth > 0 && s_stack[s_depth - 1].refresh) s_stack[s_depth - 1].refresh();
    refreshInfo();
    refreshConnections();
}

#if HAS_EINK
// ── Scroll buttons (e-paper): Up/Down down the right edge of any screen that
// scrolls, since dragging an e-paper list is slow and hard to follow. ───────

constexpr int kScrollBtnW = 24, kScrollBtnH = 44;
struct {
    lv_obj_t *up, *down;
    uint32_t lastMs;
} s_scrollBtns;

bool scrolls(lv_obj_t *o) {
    return lv_obj_is_scrollable(o) && !lv_obj_is_hidden(o) &&
           !lv_obj_check_type(o, &lv_textarea_class) &&
           (lv_obj_get_scroll_top(o) > 0 || lv_obj_get_scroll_bottom(o) > 0);
}

// The outermost thing on the current screen that has more to show.
lv_obj_t *scrollTarget() {
    lv_obj_t *queue[48];
    int head = 0, tail = 0;
    queue[tail++] = s_stack[s_depth - 1].scr;
    while (head < tail) {
        lv_obj_t *o = queue[head++];
        if (scrolls(o)) return o;
        const uint32_t n = lv_obj_get_child_count(o);
        for (uint32_t i = 0; i < n && tail < 48; i++) queue[tail++] = lv_obj_get_child(o, i);
    }
    return nullptr;
}

void scrollPage(lv_event_t *e) {
    lv_obj_t *t = scrollTarget();
    if (!t) return;
    const int32_t page = std::max<int32_t>(lv_obj_get_height(t) - 40, 40);
    const int dir = (int)(intptr_t)lv_event_get_user_data(e);   // +1 up, -1 down
    lv_obj_scroll_by_bounded(t, 0, dir * page, LV_ANIM_OFF);
}

lv_obj_t *makeScrollBtn(const char *sym, int dir) {
    lv_obj_t *b = lv_button_create(lv_layer_top());
    lv_obj_set_size(b, kScrollBtnW, kScrollBtnH);
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, sym);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, scrollPage, LV_EVENT_CLICKED, (void *)(intptr_t)dir);
    lv_obj_set_hidden(b, true);
    return b;
}

// Shows the buttons, drawn over the content, while the screen scrolls.
void scrollButtonsLoop() {
    if (millis() - s_scrollBtns.lastMs < 250) return;
    s_scrollBtns.lastMs = millis();
    if (!s_scrollBtns.up) {
        s_scrollBtns.up = makeScrollBtn(LV_SYMBOL_UP, 1);
        lv_obj_align(s_scrollBtns.up, LV_ALIGN_TOP_RIGHT, -2, kStatusH + 4);
        s_scrollBtns.down = makeScrollBtn(LV_SYMBOL_DOWN, -1);
        lv_obj_align(s_scrollBtns.down, LV_ALIGN_BOTTOM_RIGHT, -2, -4);
    }
    if (!s_depth) return;
    const bool modal = s_qm.bg || s_choice.bg || s_conn.bg || s_info.bg || s_slider.bg || s_saver.bg;
    const bool show = !modal && lv_screen_active() == s_stack[s_depth - 1].scr && scrollTarget();
    for (lv_obj_t *b : {s_scrollBtns.up, s_scrollBtns.down}) {
        if (show == lv_obj_is_hidden(b)) {
            if (show) lv_obj_set_hidden(b, false);
            else lv_obj_set_hidden(b, true);
        }
    }
}
#endif

}  // namespace

lv_obj_t *uiBuildSplash(const char *footer) { return buildSplash(footer); }

void uiShowSplash() {
    s_splash = buildSplash(nullptr);
    lv_screen_load(s_splash);
    lv_refr_now(nullptr);
    s_splashAtMs = millis();
}

void uiBegin() {
    // Keep the splash up for at least 3.5 s, however quick the rest of setup was.
    while (s_splash && millis() - s_splashAtMs < 3500) delay(10);
    keyboardSetHotkeyHandler(hotkey);
    screenSetSaverHooks(saverShow, saverHide);
    s_appliedOrient = g_config.orientation;   // displayBegin() already applied it
    themeInit();
    buildStatusBar();
    buildHome();
    if (configIsFresh()) {
        const auto files = backupListSd();
        if (!files.empty()) openRestorePrompt(files);
    }
    updateStatusBar();
    messagesSetIncomingHook(onIncomingMessage);
    lv_timer_create(tick, 1000, nullptr);
    if (s_splash && lv_screen_active() != s_splash) {
        lv_obj_delete(s_splash);
        s_splash = nullptr;
    }
}

void uiLoop() {
    const Nav nav = s_pendingNav;
    s_pendingNav = Nav::None;
    if (s_qm.bg && (s_pendingQuick != -2 || nav != Nav::None)) {
        const int pick = s_pendingQuick;
        s_pendingQuick = -2;
        closeQuickPicker(pick);
        if (nav == Nav::Back || nav == Nav::None) return;
    }
    if (s_choice.bg && (s_pendingChoice != -2 || nav != Nav::None)) {
        const int pick = s_pendingChoice;
        s_pendingChoice = -2;
        closeChoice(pick);
        if (nav == Nav::Back || nav == Nav::None) return;
    }
    if (s_conn.bg && (s_pendingConn != -2 || nav != Nav::None)) {
        const int open = s_pendingConn;
        s_pendingConn = -2;
        closeConnections(open);
        if (nav == Nav::Back || nav == Nav::None) return;
    }
    if (s_pendingCloseSlider || (nav != Nav::None && s_slider.bg)) {
        s_pendingCloseSlider = false;
        closeSlider();
        if (nav == Nav::Back || nav == Nav::None) return;
    }
    if (s_pendingCloseInfo || (nav != Nav::None && s_info.bg)) {
        s_pendingCloseInfo = false;
        closeInfo();
        if (nav == Nav::Home) popToHome();
        return;
    }
    if (s_pendingFav) {
        s_pendingFav = false;
        if (!s_qm.bg && !s_info.bg && !s_choice.bg && !s_conn.bg && !s_slider.bg) toggleFavoriteKey();
    }
    if (nav == Nav::Back) popScreen();
    else if (nav == Nav::Home) popToHome();
    else if (nav == Nav::Messages) {
        popToHome();
        openMessages();
    } else if (nav == Nav::Map) {
        popToHome();
        openMap();
    } else if (nav == Nav::Monitor) {
        popToHome();
        openMonitor();
    } else if (nav == Nav::Stations) {
        popToHome();
        openStations();
    }
    if (s_pendingThread.length()) {
        const String peer = s_pendingThread;
        s_pendingThread = "";
        popScreen();
        openThread(peer.c_str());
    }
    if (s_reopenTnc) {
        s_reopenTnc = false;
        popScreen();
        openTnc();
    }
    if (s_restore.rebootAtMs && (int32_t)(millis() - s_restore.rebootAtMs) >= 0) ESP.restart();
    Orientation wantOrient = g_config.orientation;
#if HAS_AUTO_ROTATE
    if (g_config.autoRotate) {
        const int tilt = boardTiltOrientation();
        if (tilt >= 0) wantOrient = (Orientation)tilt;
    }
#endif
#if defined(DEVICE_TAB5)
    // The Tab5 Keyboard holds it in the landscape upright above it.
    if (keyboardAttached()) wantOrient = Orientation::Landscape180;
#endif
    if (s_orientLabelDirty && wantOrient == s_appliedOrient) {
        // Auto toggled without a rotation: no rebuild, so refresh the label.
        s_orientLabelDirty = false;
        s_themeFromSettings = false;
        if (s_orientItem)
            lv_label_set_text(lv_obj_get_child(s_orientItem, 1),
                              (String("Orientation: ") + (HAS_AUTO_ROTATE && g_config.autoRotate
                                                              ? "Auto"
                                                              : orientationLabel(g_config.orientation)))
                                  .c_str());
    }
    if (wantOrient != s_appliedOrient) {
        s_orientLabelDirty = false;
        s_appliedOrient = wantOrient;
        if (displayCanRotate()) {
            displaySetOrientation((uint8_t)s_appliedOrient);
            rebuildForTheme();
        }
    } else if (g_config.theme != s_appliedTheme || g_config.textSize != s_appliedTextSize ||
               g_config.accentColor != s_appliedAccent || g_config.accentLightText != s_appliedAccentLight) {
        rebuildForTheme();
    }
    toastLoop();
#if HAS_EINK
    scrollButtonsLoop();
#endif
}
