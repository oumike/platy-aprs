#include "keyboard.h"
#include "board_pins.h"
#include "keys.h"
#include "screen.h"
#include <Arduino.h>
#include <Wire.h>
#include <lvgl.h>
#if defined(DEVICE_M9)
#include <soc/usb_serial_jtag_reg.h>
#include "util/m9_key_guard.h"
#elif defined(DEVICE_WIO_TRACKER_L2)
#include "wio_l2_io.h"
#elif defined(DEVICE_MESH_DECK)
#include "mesh_deck_io.h"
#elif defined(DEVICE_TLORA_PAGER)
#include "tlora_pager_io.h"
#elif defined(DEVICE_TDECK_PRO)
#include "tdeck_pro_io.h"
#elif defined(DEVICE_TANMATSU)
#include "tanmatsu_coproc.h"
#elif defined(DEVICE_CARDPUTER_ZERO)
#include "czero_keys.h"
#endif

namespace {

#if HAS_KEYBOARD
bool s_present = false;
#endif
uint32_t s_nextProbeMs = 0;
uint32_t s_nextPollMs = 0;

uint8_t s_ring[32];
uint8_t s_head = 0, s_tail = 0;
uint32_t s_lastInputMs = 0;

KeyboardHotkeyHandler s_hotkey = nullptr;
lv_indev_t *s_indev = nullptr;

// One pending key to report as PRESSED then RELEASED across two read_cb calls.
uint32_t s_pendingKey = 0;
bool s_pressedReported = false;

#if defined(DEVICE_M9)
uint8_t s_kbAddr = KB_I2C_ADDR;
uint8_t s_keyReg = KB_REG_KEY;

bool readReg(uint8_t reg, uint8_t &value) {
    Wire1.beginTransmission(s_kbAddr);
    Wire1.write(reg);
    if (Wire1.endTransmission() != 0) return false;
    if (Wire1.requestFrom(s_kbAddr, (uint8_t)1) != 1) return false;
    value = Wire1.read();
    return true;
}

void probe() {
    for (const uint8_t addr : {(uint8_t)KB_I2C_ADDR, (uint8_t)KB_I2C_ADDR_V11}) {
        s_kbAddr = addr;
        uint8_t hw = 0xFF, fw = 0xFF;
        const bool hwOk = readReg(KB_REG_HW_VER, hw);
        const bool fwOk = readReg(KB_REG_FW_VER, fw);
        if (!hwOk) continue;
        s_present = true;
        s_keyReg = (fwOk && hw == 0x03 && fw == 0x10) ? KB_REG_KEY_EARLY : KB_REG_KEY;
        Serial.printf("[kb] controller addr=0x%02X hw=0x%02X fw=0x%02X keyreg=0x%02X\n", addr, hw, fw,
                      s_keyReg);
        return;
    }
    s_kbAddr = KB_I2C_ADDR;
}

// The controller holds one pending key, and the guard tells a repeat from a
// letter typed twice by the gap between reads, so the reads have to be on
// time: loop() stalls for 100 ms+ in Wi-Fi, BLE and LVGL. A task owns Wire1
// (the keyboard's own bus) and queues accepted keys for hwPoll().
constexpr uint32_t kM9PollMs = 15;
QueueHandle_t s_m9Queue = nullptr;

void m9PollTask(void *) {
    M9KeyGuard guard;
    uint32_t nextProbeMs = 0;
    TickType_t wake = xTaskGetTickCount();
    for (;;) {
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(kM9PollMs));
        const uint32_t now = millis();
        if (!s_present) {
            if ((int32_t)(now - nextProbeMs) < 0) continue;
            nextProbeMs = now + 1000;
            probe();
            if (!s_present) continue;
        }
        // One read per poll: reading again straight away can return the same
        // key before the controller has cleared its slot.
        uint8_t k = 0;
        if (!readReg(s_keyReg, k)) continue;
        if (k == 0x00 || k == 0xFF) continue;
        if (!m9KeyGuardAccept(guard, k, now)) {
#ifdef PLATY_SERIAL_KEYS
            Serial.printf("[kb] key 0x%02X (repeat dropped)\n", k);
#endif
            continue;
        }
        xQueueSend(s_m9Queue, &k, 0);
    }
}
#elif defined(DEVICE_TDECK)
// The controller swallows Alt and sends the plain letter, so Alt chords need a
// look at its raw matrix (camillia-mt): five column bytes, Alt is C0/R4.
constexpr uint8_t kTdeckModeRaw = 0x03, kTdeckModeKey = 0x04;
bool s_rawMatrix = false;

bool readRawMatrix(uint8_t m[5]) {
    Wire.beginTransmission((uint8_t)KB_I2C_ADDR);
    Wire.write(kTdeckModeRaw);
    if (Wire.endTransmission() != 0) return false;
    const uint8_t n = Wire.requestFrom((uint8_t)KB_I2C_ADDR, (uint8_t)5);
    for (uint8_t i = 0; i < 5 && Wire.available(); i++) m[i] = Wire.read();
    while (Wire.available()) (void)Wire.read();
    // Left in raw mode it stops reporting characters.
    Wire.beginTransmission((uint8_t)KB_I2C_ADDR);
    Wire.write(kTdeckModeKey);
    Wire.endTransmission();
    return n == 5;
}

bool altHeld() {
    uint8_t m[5] = {};
    return s_rawMatrix && readRawMatrix(m) && (m[0] & (1u << 4));
}

void probe() {
    Wire.beginTransmission((uint8_t)KB_I2C_ADDR);
    s_present = Wire.endTransmission() == 0;
    if (!s_present) return;
    uint8_t m[5];
    s_rawMatrix = readRawMatrix(m);
    Serial.printf("[kb] T-Deck keyboard found (raw matrix %s)\n", s_rawMatrix ? "available" : "unavailable");
}
#endif

void push(uint8_t k) {
    const uint8_t nh = (uint8_t)((s_head + 1) & 31);
    if (nh == s_tail) return;
    s_ring[s_head] = k;
    s_head = nh;
}

// Board input on its way to the UI. Nothing gets through while the screen is
// dark: each board's wake gesture is handled before this, and every other
// press is dropped rather than acted on unseen.
void input(uint8_t k) {
    if (screenAsleep()) return;
    screenNoteActivity();
    s_lastInputMs = millis();
    push(k);
}

bool pop(uint8_t &k) {
    if (s_tail == s_head) return false;
    k = s_ring[s_tail];
    s_tail = (uint8_t)((s_tail + 1) & 31);
    return true;
}

bool focusedWantsArrows() {
    lv_group_t *g = lv_group_get_default();
    if (!g) return false;
    if (lv_group_get_editing(g)) return true;
    lv_obj_t *f = lv_group_get_focused(g);
    if (!f) return false;
    if (lv_obj_get_user_flag(f, kUserFlagWantsArrows)) return true;   // e.g. the map
    // One-line text fields keep up/down for moving between fields.
    if (lv_obj_check_type(f, &lv_textarea_class)) return !lv_textarea_get_one_line(f);
    return lv_obj_check_type(f, &lv_dropdown_class) ||
           lv_obj_check_type(f, &lv_roller_class) ||
           lv_obj_check_type(f, &lv_slider_class);
}

bool focusedIsTextarea() {
    lv_group_t *g = lv_group_get_default();
    lv_obj_t *f = g ? lv_group_get_focused(g) : nullptr;
    return f && lv_obj_check_type(f, &lv_textarea_class);
}

bool hiddenInTree(lv_obj_t *o) {
    for (; o; o = lv_obj_get_parent(o)) {
        if (lv_obj_is_hidden(o)) return true;
    }
    return false;
}

// Moves focus to the nearest control on screen in the arrow's direction.
// Returns false when there is none (caller falls back to group order).
bool spatialMove(uint8_t dir) {
    lv_group_t *g = lv_group_get_default();
    lv_obj_t *f = g ? lv_group_get_focused(g) : nullptr;
    if (!f) return false;
    lv_obj_update_layout(f);
    lv_area_t fa;
    lv_obj_get_coords(f, &fa);
    const int32_t fcx = (fa.x1 + fa.x2) / 2, fcy = (fa.y1 + fa.y2) / 2;
    const bool vert = dir == RK_UP || dir == RK_DOWN;
    lv_obj_t *best = nullptr;
    int64_t bestScore = INT64_MAX;
    const uint32_t n = lv_group_get_obj_count(g);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *o = lv_group_get_obj_by_index(g, i);
        if (o == f || hiddenInTree(o) || lv_obj_has_state(o, LV_STATE_DISABLED)) continue;
        lv_area_t a;
        lv_obj_get_coords(o, &a);
        const int32_t cx = (a.x1 + a.x2) / 2, cy = (a.y1 + a.y2) / 2;
        int32_t gap, off;
        if (vert) {
            gap = dir == RK_DOWN ? a.y1 - fa.y2 : fa.y1 - a.y2;
            if (gap < -2) continue;   // not below/above
            off = abs(cx - fcx);
        } else {
            if (a.y1 >= fa.y2 || a.y2 <= fa.y1) continue;   // left/right stay in the same row
            gap = dir == RK_RIGHT ? a.x1 - fa.x2 : fa.x1 - a.x2;
            if (gap < -2) continue;
            off = abs(cy - fcy);
        }
        // Nearest row/column first, then the closest one across.
        const int64_t score = (int64_t)max<int32_t>(gap, 0) * 8 + off;
        if (score < bestScore) {
            bestScore = score;
            best = o;
        }
    }
    if (!best) return false;
    lv_group_focus_obj(best);
    return true;
}

#if defined(DEVICE_TLORA_PAGER)
constexpr int32_t kWheelScrollPx = 40;

bool canScroll(lv_obj_t *o, bool down) {
    return lv_obj_is_scrollable(o) &&
           (down ? lv_obj_get_scroll_bottom(o) : lv_obj_get_scroll_top(o)) > 0;
}

// True when moving focus that way would wrap round to the other end.
bool focusAtEnd(lv_group_t *g, lv_obj_t *f, bool down) {
    const uint32_t n = lv_group_get_obj_count(g);
    uint32_t at = n;
    for (uint32_t i = 0; i < n; i++)
        if (lv_group_get_obj_by_index(g, i) == f) at = i;
    if (at == n) return false;
    for (uint32_t i = down ? at + 1 : 0; i < (down ? n : at); i++) {
        lv_obj_t *o = lv_group_get_obj_by_index(g, i);
        if (!hiddenInTree(o) && !lv_obj_has_state(o, LV_STATE_DISABLED)) return false;
    }
    return true;
}

// The wheel scrolls before it moves on: a focused box of text scrolls through
// its text, and at the first or last control the screen scrolls to whatever
// lies beyond it (a closing note, the top of a dialog) before focus wraps.
bool wheelScroll(bool down) {
    lv_group_t *g = lv_group_get_default();
    lv_obj_t *f = g ? lv_group_get_focused(g) : nullptr;
    if (!f) return false;
    lv_obj_t *target = nullptr;
    if (canScroll(f, down)) {
        target = f;
    } else if (focusAtEnd(g, f, down)) {
        for (lv_obj_t *o = lv_obj_get_parent(f); o && !target; o = lv_obj_get_parent(o))
            if (canScroll(o, down)) target = o;
    }
    if (!target) return false;
    lv_obj_scroll_by_bounded(target, 0, down ? -kWheelScrollPx : kWheelScrollPx, LV_ANIM_ON);
    return true;
}
#endif

uint32_t mapKey(uint8_t k) {
    switch (k) {
        case RK_UP:
        case RK_DOWN:
#if defined(DEVICE_TLORA_PAGER)
            // The wheel is the only way to move: it steps through the controls
            // in order (text fields included), scrolling text on the way, and
            // only a control being edited takes it as arrows.
            if (focusedWantsArrows() && !focusedIsTextarea()) {
                // The turn that moves down a list raises a slider.
                if (lv_obj_check_type(lv_group_get_focused(lv_group_get_default()), &lv_slider_class))
                    return k == RK_UP ? LV_KEY_DOWN : LV_KEY_UP;
                return k == RK_UP ? LV_KEY_UP : LV_KEY_DOWN;
            }
            if (wheelScroll(k == RK_DOWN)) return 0;
            return k == RK_UP ? LV_KEY_PREV : LV_KEY_NEXT;
#endif
            if (focusedWantsArrows()) return k == RK_UP ? LV_KEY_UP : LV_KEY_DOWN;
            if (spatialMove(k)) return 0;
            return k == RK_UP ? LV_KEY_PREV : LV_KEY_NEXT;   // wrap around at the ends
        case RK_LEFT:
        case RK_RIGHT:
            // Text fields move their cursor; everything else moves between controls in a row.
            if (!focusedWantsArrows() && !focusedIsTextarea() && spatialMove(k)) return 0;
            return k == RK_LEFT ? LV_KEY_LEFT : LV_KEY_RIGHT;
        case RK_ENTER: return LV_KEY_ENTER;
        case RK_BKSP:  return LV_KEY_BACKSPACE;
        case RK_TAB:   return LV_KEY_NEXT;
        case RK_BACK:  return LV_KEY_ESC;
        default:
            if (k >= 0x20 && k < 0x7F) return k;
            return 0;
    }
}

void readCb(lv_indev_t *indev, lv_indev_data_t *data) {
    (void)indev;
    if (s_pendingKey && !s_pressedReported) {
        data->key = s_pendingKey;
        data->state = LV_INDEV_STATE_PRESSED;
        s_pressedReported = true;
        data->continue_reading = true;
        return;
    }
    if (s_pendingKey) {
        data->key = s_pendingKey;
        data->state = LV_INDEV_STATE_RELEASED;
        s_pendingKey = 0;
        s_pressedReported = false;
        data->continue_reading = s_tail != s_head;
        return;
    }
    uint8_t raw;
    while (pop(raw)) {
#if defined(DEVICE_TDECK) || defined(DEVICE_TLORA_PAGER) || defined(DEVICE_TDECK_PRO)
        // No Back key: Backspace outside a text field navigates back.
        if (raw == RK_BKSP && !focusedIsTextarea()) raw = RK_BACK;
#endif
#if defined(DEVICE_TLORA_PAGER)
        // No Alt: Sym+F ('-') outside a text field is the Alt+F favorite toggle.
        if (raw == '-' && !focusedIsTextarea()) raw = RK_FAVORITE;
#endif
        if (s_hotkey && s_hotkey(raw)) continue;
        const uint32_t key = mapKey(raw);
        if (!key) continue;
        s_pendingKey = key;
        data->key = key;
        data->state = LV_INDEV_STATE_PRESSED;
        s_pressedReported = true;
        data->continue_reading = true;
        return;
    }
    data->state = LV_INDEV_STATE_RELEASED;
}


#if defined(DEVICE_TDECK)
// Trackball: each roll step pulses a pin low. Counted in ISRs, turned into
// arrow keys at a limited rate so one flick doesn't skip several items.
volatile int16_t s_tbX = 0, s_tbY = 0;
void IRAM_ATTR tbUp() { s_tbY--; }
void IRAM_ATTR tbDown() { s_tbY++; }
void IRAM_ATTR tbLeft() { s_tbX--; }
void IRAM_ATTR tbRight() { s_tbX++; }
uint32_t s_tbNextMs = 0;
bool s_tbClickDown = false, s_tbClickClaimed = false;
uint32_t s_tbLastMoveMs = 0, s_tbClickSinceMs = 0;
constexpr uint32_t kTbSleepHoldMs = 2000;
#endif

#if defined(DEVICE_TLORA_PAGER)
// Wheel: every A/B edge goes through the quadrature table in an ISR; four
// valid transitions are one detent (camillia-mt). Clockwise counts up.
constexpr int8_t kQuad[16] = {0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0};
volatile uint8_t s_rotPrev = 0;
volatile int8_t s_rotAccum = 0;
volatile int16_t s_rotSteps = 0;
uint8_t rotAB() {
    return (uint8_t)(((digitalRead(PIN_ROT_B) == LOW) << 1) | (digitalRead(PIN_ROT_A) == LOW));
}
void rotIsr() {   // digitalRead lives in flash, so not IRAM_ATTR
    const uint8_t cur = rotAB();
    const uint8_t prev = s_rotPrev;
    if (cur == prev) return;
    s_rotPrev = cur;
    const int8_t d = kQuad[(prev << 2) | cur];
    if (!d) {   // skipped a state: noise, start the detent over
        s_rotAccum = 0;
        return;
    }
    const int8_t acc = (int8_t)(s_rotAccum + d);
    if (acc >= 4 || acc <= -4) {
        s_rotAccum = 0;
        if (acc > 0 && s_rotSteps < 24) s_rotSteps++;
        else if (acc < 0 && s_rotSteps > -24) s_rotSteps--;
    } else {
        s_rotAccum = acc;
    }
}
bool s_clickDown = false, s_clickClaimed = false;
uint32_t s_lastRotMs = 0, s_clickSinceMs = 0, s_nextKbPollMs = 0;
constexpr uint32_t kClickSleepHoldMs = 2000;
#endif

#if defined(DEVICE_TDECK_PRO)
uint32_t s_nextKbPollMs = 0;
#endif

#if defined(DEVICE_TANMATSU)
// The coprocessor reports the whole matrix as a 72-bit snapshot (bit = byte*8
// + bit, LSB first; layout from badge-bsp / monster-cyberspace). Presses are
// edges against the previous snapshot; arrows and Backspace auto-repeat.
constexpr uint32_t kTmRepeatDelayMs = 450, kTmRepeatMs = 70;
enum : uint8_t {
    kTmEsc = 0, kTmF1 = 1, kTmF2 = 2, kTmF3 = 3, kTmTab = 8, kTmFn = 12, kTmShiftL = 16, kTmCtrl = 20,
    kTmMeta = 21, kTmAltL = 22, kTmF4 = 40, kTmF5 = 41, kTmF6 = 42, kTmBksp = 43, kTmReturn = 55,
    kTmUp = 58, kTmShiftR = 59, kTmAltR = 60, kTmLeft = 61, kTmDown = 62, kTmRight = 63,
    kTmSpaceL = 68, kTmSpaceM = 69, kTmSpaceR = 70, kTmVolUp = 71,
};
// Plain and shifted character per bit; 0 for keys handled by number.
constexpr char kTmChars[TANMATSU_KEYBOARD_BYTES * 8][2] = {
    {0, 0},     {0, 0},     {0, 0},     {0, 0},       // esc f1 f2 f3
    {'`', '~'}, {'1', '!'}, {'2', '@'}, {'3', '#'},
    {0, 0},     {'q', 'Q'}, {'w', 'W'}, {'e', 'E'},   // tab
    {0, 0},     {'a', 'A'}, {'s', 'S'}, {'d', 'D'},   // fn
    {0, 0},     {'z', 'Z'}, {'x', 'X'}, {'c', 'C'},   // shift
    {0, 0},     {0, 0},     {0, 0},     {'\\', '|'}, // ctrl meta alt
    {'4', '$'}, {'5', '%'}, {'6', '^'}, {'7', '&'},
    {'r', 'R'}, {'t', 'T'}, {'y', 'Y'}, {'u', 'U'},
    {'f', 'F'}, {'g', 'G'}, {'h', 'H'}, {'j', 'J'},
    {'v', 'V'}, {'b', 'B'}, {'n', 'N'}, {'m', 'M'},
    {0, 0},     {0, 0},     {0, 0},     {0, 0},       // f4 f5 f6 backspace
    {'9', '('}, {'0', ')'}, {'-', '_'}, {'=', '+'},
    {'o', 'O'}, {'p', 'P'}, {'[', '{'}, {']', '}'},
    {'l', 'L'}, {';', ':'}, {'\'', '"'}, {0, 0},      // return
    {'.', '>'}, {'/', '?'}, {0, 0},     {0, 0},       // up shift
    {0, 0},     {0, 0},     {0, 0},     {0, 0},       // altgr left down right
    {'8', '*'}, {'i', 'I'}, {'k', 'K'}, {',', '<'},
    {' ', ' '}, {' ', ' '}, {' ', ' '}, {0, 0},       // spaces, volume up
};
uint8_t s_tmPrev[TANMATSU_KEYBOARD_BYTES];
uint8_t s_tmRepeatKey = 0xFF;
uint32_t s_tmRepeatAtMs = 0;

bool tmBit(const uint8_t *m, int b) { return (m[b >> 3] >> (b & 7)) & 1; }

// The UI key for a fresh press, 0 for none.
uint8_t tmKey(int b, const uint8_t *m) {
    switch (b) {
        case kTmEsc: return RK_BACK;
        case kTmF1: return RK_HOME;
        case kTmF2: return RK_MESSAGE;
        case kTmF3: return RK_MAP;
        case kTmF4: return RK_MONITOR;
        case kTmF5: return RK_SUB_BACK;   // Stations
        case kTmTab: return RK_TAB;
        case kTmBksp: return RK_BKSP;
        case kTmReturn: return RK_ENTER;
        case kTmUp: case kTmVolUp: return RK_UP;
        case kTmDown: return RK_DOWN;
        case kTmLeft: return RK_LEFT;
        case kTmRight: return RK_RIGHT;
        default: break;
    }
    const bool alt = tmBit(m, kTmAltL) || tmBit(m, kTmAltR);
    if (b == 32 && alt) return RK_FAVORITE;   // Alt+F
    if (alt || tmBit(m, kTmCtrl) || tmBit(m, kTmMeta) || tmBit(m, kTmFn)) return 0;
    return (uint8_t)kTmChars[b][tmBit(m, kTmShiftL) || tmBit(m, kTmShiftR) ? 1 : 0];
}
#endif

#if defined(DEVICE_TAB5)
// The M5Stack Tab5 Keyboard: an STM32 at 0x6D on Ext.Port1 (GPIO 0/1, INT 50),
// run in its Normal mode, where each press and release is one event byte (bit
// 7 pressed, bits 6-4 row, bits 3-0 column). Registers from
// M5Tab5-Keyboard-Internal-FW; layers as monster-cyberspace (keymap_tab5):
// Aa tapped is a one-shot Shift, twice Caps Lock, held Shift; Sym held is the
// second layer, tapped the next key's. Alt+1..5 are Home, Messages, Map,
// Monitor and Stations, as the Tanmatsu's F1..F5. It is fitted with the power
// off, so it is looked for once, on Arduino's Wire (port 0; the system bus is
// lgfx::i2c port 1).
constexpr uint8_t kT5Addr = 0x6D;
constexpr int kT5Sda = 0, kT5Scl = 1, kT5Int = 50;
constexpr uint8_t kT5RegIntStatus = 0x01, kT5RegBrightness = 0x03, kT5RegMode = 0x10, kT5RegRgbMode = 0x11,
                  kT5RegEvent = 0x20, kT5RegLed0 = 0x60, kT5RegLed1 = 0x64, kT5RegVersion = 0xFE;
constexpr uint8_t kT5NoEvent = 0xFF;
constexpr uint32_t kT5IdlePollMs = 50, kT5RepeatDelayMs = 450, kT5RepeatMs = 70, kT5AaDoubleMs = 500,
                   kT5AaHoldMs = 1000;
constexpr int kT5Rows = 5, kT5Cols = 14;
constexpr char kT5Base[kT5Rows][kT5Cols + 1] = {
    "\0001234567890-+\0",
    "`!@#$%^&*()[]\\",
    "\0qwertyuiop;'\0",
    "\0\0asdfghjkl\0_\0",
    "\0\0zxcvbnm.\0\0\0 ",
};
constexpr char kT5SymLayer[kT5Rows][kT5Cols + 1] = {
    "\0\0\0\0\0\0\0\0\0\0\0\0\0\0",
    "~?\0\0\0\0\0\0/<>{}|",
    "\0\0\0\0\0\0\0\0\0\0\0:\"\0",
    "\0\0\0\0\0\0\0\0\0\0\0\0=\0",
    "\0\0\0\0\0\0\0\0\0,\0\0\0\0",
};
enum : uint8_t { kT5Esc = 0x00, kT5Del = 0x0D, kT5Tab = 0x20, kT5Bksp = 0x2D, kT5Sym = 0x30, kT5Aa = 0x31,
                 kT5Up = 0x3B, kT5Enter = 0x3D, kT5Ctrl = 0x40, kT5Alt = 0x41, kT5Left = 0x4A, kT5Down = 0x4B,
                 kT5Right = 0x4C };

bool s_t5Present = false;
uint32_t s_t5LastPollMs = 0;
bool s_t5AaDown = false, s_t5AaUsed = false, s_t5Shift = false, s_t5Caps = false;
uint32_t s_t5AaDownMs = 0, s_t5AaTapMs = 0;
bool s_t5SymDown = false, s_t5SymUsed = false, s_t5SymNext = false, s_t5CtrlDown = false, s_t5AltDown = false;
uint8_t s_t5HeldPos = 0xFF, s_t5HeldKey = 0;
uint32_t s_t5RepeatAtMs = 0;
uint8_t s_t5LedShown = 0xFF;

bool t5Write(uint8_t reg, const uint8_t *data, size_t n) {
    Wire.beginTransmission(kT5Addr);
    Wire.write(reg);
    Wire.write(data, n);
    return Wire.endTransmission() == 0;
}

bool t5Write8(uint8_t reg, uint8_t v) { return t5Write(reg, &v, 1); }

bool t5Read8(uint8_t reg, uint8_t &v) {
    Wire.beginTransmission(kT5Addr);
    Wire.write(reg);
    if (Wire.endTransmission(false) != 0) return false;
    if (Wire.requestFrom((int)kT5Addr, 1) != 1) return false;
    v = Wire.read();
    return true;
}

// LED 0 shows Caps Lock (white) or a pending Shift (dim).
void t5ShiftLed() {
    const uint8_t level = s_t5Caps ? 0x40 : s_t5Shift ? 0x10 : 0;
    if (level == s_t5LedShown) return;
    const uint8_t bgr[3] = {level, level, level};
    if (t5Write(kT5RegLed0, bgr, 3)) s_t5LedShown = level;
}

bool t5Detect() {
    Wire.begin(kT5Sda, kT5Scl, 400000);
    Wire.setTimeOut(20);
    // An address-only probe first: a register read from an empty bus logs an I2C error.
    Wire.beginTransmission(kT5Addr);
    uint8_t version = 0;
    if (Wire.endTransmission() != 0 || !t5Read8(kT5RegVersion, version)) {
        Serial.println("[kb] no Tab5 Keyboard");
        return false;
    }
    if (!t5Write8(kT5RegMode, 0) || !t5Write8(kT5RegRgbMode, 1) || !t5Write8(kT5RegBrightness, 100)) {
        Serial.println("[kb] Tab5 Keyboard setup failed");
        return false;
    }
    uint8_t e;
    for (int i = 0; i < 64 && t5Read8(kT5RegEvent, e) && e != kT5NoEvent; ++i) {
    }
    t5Write8(kT5RegIntStatus, 0);
    pinMode(kT5Int, INPUT_PULLUP);
    const uint8_t off[3] = {0, 0, 0};
    t5Write(kT5RegLed0, off, 3);
    t5Write(kT5RegLed1, off, 3);
    s_t5LedShown = 0;
    Serial.printf("[kb] Tab5 Keyboard fw 0x%02X\n", version);
    return true;
}

// The key a press makes, or 0.
uint8_t t5Press(int row, int col, uint32_t now) {
    const uint8_t pos = (uint8_t)(row << 4 | col);
    switch (pos) {
        case kT5Aa: s_t5AaDown = true; s_t5AaUsed = false; s_t5AaDownMs = now; return 0;
        case kT5Sym: s_t5SymDown = true; s_t5SymUsed = false; return 0;
        case kT5Ctrl: s_t5CtrlDown = true; return 0;
        case kT5Alt: s_t5AltDown = true; return 0;
        default: break;
    }
    s_t5AaUsed = s_t5AaUsed || s_t5AaDown;
    s_t5SymUsed = s_t5SymUsed || s_t5SymDown;
    uint8_t k = 0;
    switch (pos) {
        case kT5Esc: k = RK_BACK; break;
        case kT5Enter: k = RK_ENTER; break;
        case kT5Tab: k = RK_TAB; break;
        case kT5Del: case kT5Bksp: k = RK_BKSP; break;
        case kT5Up: k = RK_UP; break;
        case kT5Down: k = RK_DOWN; break;
        case kT5Left: k = RK_LEFT; break;
        case kT5Right: k = RK_RIGHT; break;
        default: break;
    }
    if (k) {
        if (k != RK_BACK && k != RK_ENTER && k != RK_TAB) {
            s_t5HeldPos = pos;
            s_t5HeldKey = k;
            s_t5RepeatAtMs = now + kT5RepeatDelayMs;
        }
        return k;
    }
    const char base = kT5Base[row][col];
    if (!base) return 0;
    if (s_t5AltDown) {
        static const uint8_t kAltDigit[] = {0, RK_HOME, RK_MESSAGE, RK_MAP, RK_MONITOR, RK_SUB_BACK};
        if (base >= '1' && base <= '5') return kAltDigit[base - '0'];
        return base == 'f' ? RK_FAVORITE : 0;
    }
    if (s_t5CtrlDown) return 0;
    const bool shift = s_t5AaDown || s_t5Shift;
    char c = base;
    if (base >= 'a' && base <= 'z') {
        if (shift || s_t5Caps) c = (char)(base - 'a' + 'A');
    } else if ((shift || s_t5SymDown || s_t5SymNext) && kT5SymLayer[row][col]) {
        c = kT5SymLayer[row][col];
    }
    s_t5Shift = false;
    s_t5SymNext = false;
    return (uint8_t)c;
}

void t5Release(int row, int col, uint32_t now) {
    const uint8_t pos = (uint8_t)(row << 4 | col);
    if (pos == s_t5HeldPos) s_t5HeldPos = 0xFF;
    switch (pos) {
        case kT5Aa:
            s_t5AaDown = false;
            if (s_t5AaUsed || now - s_t5AaDownMs > kT5AaHoldMs) return;
            if (s_t5Caps) {
                s_t5Caps = false;
                s_t5Shift = false;
            } else if (s_t5Shift && now - s_t5AaTapMs <= kT5AaDoubleMs) {
                s_t5Caps = true;
                s_t5Shift = false;
            } else {
                s_t5Shift = true;
            }
            s_t5AaTapMs = now;
            return;
        case kT5Sym:
            s_t5SymDown = false;
            if (!s_t5SymUsed) s_t5SymNext = !s_t5SymNext;
            return;
        case kT5Ctrl: s_t5CtrlDown = false; return;
        case kT5Alt: s_t5AltDown = false; return;
        default: return;
    }
}
#endif

#if defined(DEVICE_M9) || defined(DEVICE_MESH_DECK) || defined(DEVICE_TLORA_PAGER) || \
    defined(DEVICE_TDECK_PRO) || defined(DEVICE_TANMATSU)
WakeButton s_bootBtn;   // BOOT: tap = screen off, hold = wake
#endif

#if defined(DEVICE_WIO_TRACKER_L2)
bool s_btnDown = false, s_btnLong = false;
uint32_t s_btnSinceMs = 0;
WakeButton s_wakeBtn;   // top Wake button: tap = screen off, hold = wake
#endif

#if defined(DEVICE_MESH_DECK)
// D-pad on expander port 0 (active low). Arrows auto-repeat while held; Select
// is Enter on release, or Back when held (there are no navigation keys).
constexpr uint32_t kMdPollMs = 40, kMdRepeatDelayMs = 450, kMdRepeatMs = 130, kMdHoldBackMs = 700;
uint8_t s_mdPrev = 0xFF;
uint32_t s_mdNextPollMs = 0, s_mdRepeatAtMs = 0, s_mdSelSinceMs = 0;
bool s_mdSelLong = false;
WakeButton s_mdScreenBtn;   // R shoulder button: tap = screen off, hold = wake
#endif

void hwBegin() {
#if defined(DEVICE_M9)
    // GPIO20 is the S3's USB D+ pad; the USB-Serial-JTAG PHY holds it until released.
    REG_CLR_BIT(USB_SERIAL_JTAG_CONF0_REG, USB_SERIAL_JTAG_USB_PAD_ENABLE);
    delay(5);
    Wire1.begin(PIN_KB_SDA, PIN_KB_SCL, 100000UL);
    delay(50);
    probe();
    if (!s_present) Serial.println("[kb] controller not answering yet; will retry");
    pinMode(PIN_BOOT_BTN, INPUT_PULLUP);
    s_m9Queue = xQueueCreate(16, sizeof(uint8_t));
    xTaskCreatePinnedToCore(m9PollTask, "m9kb", 3072, nullptr, 2, nullptr, ARDUINO_RUNNING_CORE);
#elif defined(DEVICE_TDECK)
    Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL, I2C_FREQ);
    probe();
    pinMode(PIN_TB_UP, INPUT_PULLUP);
    pinMode(PIN_TB_DOWN, INPUT_PULLUP);
    pinMode(PIN_TB_LEFT, INPUT_PULLUP);
    pinMode(PIN_TB_RIGHT, INPUT_PULLUP);
    pinMode(PIN_TB_CLICK, INPUT_PULLUP);
    // Pin-to-direction mapping as verified in camillia-mt.
    attachInterrupt(digitalPinToInterrupt(PIN_TB_DOWN), tbRight, FALLING);
    attachInterrupt(digitalPinToInterrupt(PIN_TB_LEFT), tbLeft, FALLING);
    attachInterrupt(digitalPinToInterrupt(PIN_TB_RIGHT), tbDown, FALLING);
    attachInterrupt(digitalPinToInterrupt(PIN_TB_UP), tbUp, FALLING);
#elif defined(DEVICE_WIO_TRACKER_L2)
    pinMode(PIN_USER_BUTTON, INPUT_PULLUP);
#elif defined(DEVICE_MESH_DECK)
    // The d-pad expander was brought up in boardBegin(); the keyboard module
    // shares its bus. One matrix walk is ten transfers, so run it at 400 kHz.
    Wire.setClock(400000UL);
    s_present = meshDeckKeyboardBegin();
    Serial.printf("[kb] Mesh Deck keyboard %s\n", s_present ? "found" : "not found; will retry");
    pinMode(PIN_BOOT_BTN, INPUT_PULLUP);
#elif defined(DEVICE_TLORA_PAGER)
    // Wire and the keyboard rail came up in boardBegin().
    s_present = pagerKeyboardBegin();
    Serial.printf("[kb] Pager keyboard %s\n", s_present ? "found" : "not found; will retry");
    pinMode(PIN_KB_INT, INPUT_PULLUP);
    pinMode(PIN_KB_BL, OUTPUT);
    digitalWrite(PIN_KB_BL, LOW);
    pinMode(PIN_BOOT_BTN, INPUT_PULLUP);
    pinMode(PIN_ROT_A, INPUT_PULLUP);
    pinMode(PIN_ROT_B, INPUT_PULLUP);
    pinMode(PIN_ROT_CLICK, INPUT_PULLUP);
    s_rotPrev = rotAB();
    attachInterrupt(digitalPinToInterrupt(PIN_ROT_A), rotIsr, CHANGE);
    attachInterrupt(digitalPinToInterrupt(PIN_ROT_B), rotIsr, CHANGE);
#elif defined(DEVICE_TDECK_PRO)
    // Wire came up in boardBegin().
    s_present = tdeckProKeyboardBegin();
    Serial.printf("[kb] T-Deck Pro keyboard %s\n", s_present ? "found" : "not found; will retry");
    pinMode(PIN_KB_INT, INPUT_PULLUP);
    ledcSetup(KB_BL_PWM_CH, 12000, 8);
    ledcAttachPin(PIN_KB_BL, KB_BL_PWM_CH);
    ledcWrite(KB_BL_PWM_CH, 0);
    pinMode(PIN_BOOT_BTN, INPUT_PULLUP);
#elif defined(DEVICE_TANMATSU)
    // The coprocessor came up in boardBegin(). Keys already held are not presses.
    s_present = tanmatsuCoprocReadKeys(s_tmPrev);
    Serial.printf("[kb] Tanmatsu keyboard %s\n", s_present ? "found" : "not answering; will retry");
    pinMode(PIN_BOOT_BTN, INPUT_PULLUP);
#elif defined(DEVICE_CARDPUTER_ZERO)
    s_present = czeroKeysBegin();
#elif defined(DEVICE_TAB5)
    s_t5Present = t5Detect();
#endif
}

#if defined(DEVICE_TDECK_PRO)
// Empties the controller's FIFO (ten events, five keystrokes) into the ring.
void tdeckProDrain() {
    uint8_t keys[10];
    const int n = tdeckProKeyboardScan(keys, (int)sizeof(keys));
    for (int i = 0; i < n; i++) {
#ifdef PLATY_SERIAL_KEYS
        Serial.printf("[kb] key 0x%02X\n", keys[i]);
#endif
        input(keys[i]);
    }
}
#endif

void hwPoll(uint32_t now) {
#if defined(DEVICE_M9)
    screenServiceWakeButton(s_bootBtn, digitalRead(PIN_BOOT_BTN) == LOW, now, "BOOT button");
    uint8_t k = 0;
    while (xQueueReceive(s_m9Queue, &k, 0) == pdTRUE) {
#ifdef PLATY_SERIAL_KEYS
        Serial.printf("[kb] key 0x%02X\n", k);
#endif
        // Centre held: the controller times it and sends its own code.
        if (k == M9_KEY_ENTER_LONG) {
            if (screenAsleep()) screenTryWake("centre hold");
            else screenSleep("centre hold");
            continue;
        }
        // The keys face outward with no lid, so only the d-pad centre wakes
        // the screen; any other key pressed while it is dark is dropped.
        if (screenAsleep()) {
            if (k == M9_KEY_ENTER) screenTryWake("centre");
            continue;
        }
        input(k);
    }
#elif defined(DEVICE_TDECK)
    if ((int32_t)(now - s_tbNextMs) >= 0) {
        noInterrupts();
        const int16_t dx = s_tbX, dy = s_tbY;
        s_tbX = s_tbY = 0;
        interrupts();
        if (dx || dy) {
            s_tbNextMs = now + 45;
            s_tbLastMoveMs = now;
            if (abs(dx) > abs(dy)) input(dx > 0 ? RK_RIGHT : RK_LEFT);
            else input(dy > 0 ? RK_DOWN : RK_UP);
        }
    }
    // The click is the only wake gesture (the keyboard and touch panel are
    // exposed to pockets), and holding it 2 s puts the screen to sleep, so
    // Enter goes out on release. The switch chatters while rolling; clicks
    // right after motion are ignored.
    const bool click = digitalRead(PIN_TB_CLICK) == LOW;
    if (click && !s_tbClickDown) {
        s_tbClickSinceMs = now;
        s_tbClickClaimed = now - s_tbLastMoveMs <= 160;
    }
    if (click && !s_tbClickClaimed) {
        if (screenAsleep()) s_tbClickClaimed = screenTryWake("trackball click");
        else if (now - s_tbClickSinceMs >= kTbSleepHoldMs) {
            s_tbClickClaimed = true;
            screenSleep("trackball hold");
        }
    } else if (!click && s_tbClickDown && !s_tbClickClaimed) {
        input(RK_ENTER);
    }
    s_tbClickDown = click;

    if (!s_present) {
        if ((int32_t)(now - s_nextProbeMs) < 0) return;
        s_nextProbeMs = now + 1000;
        probe();
        if (!s_present) return;
    }
    if (Wire.requestFrom((uint8_t)KB_I2C_ADDR, (uint8_t)1) != 1) return;
    uint8_t k = Wire.read();
    if (k == 0x00) return;
    // Only the chord letters cost a matrix read, not every keystroke.
    if ((k == 'f' || k == 'F') && altHeld()) k = RK_FAVORITE;
#ifdef PLATY_SERIAL_KEYS
    Serial.printf("[kb] key 0x%02X\n", k);
#endif
    input(k);
#elif defined(DEVICE_WIO_TRACKER_L2)
    // BOOT button: short press = Back, hold = Home. On a dark screen a press
    // wakes it instead (and is used up by that).
    const bool down = digitalRead(PIN_USER_BUTTON) == LOW;
    if (down && !s_btnDown) {
        s_btnSinceMs = now;
        s_btnLong = false;
    }
    if (down && screenAsleep()) {
        screenTryWake("BOOT button");
        s_btnLong = true;
    } else if (down && !s_btnLong && now - s_btnSinceMs > 700) {
        s_btnLong = true;
        input(RK_HOME);
    } else if (!down && s_btnDown && !s_btnLong && now - s_btnSinceMs > 30) {
        input(RK_BACK);
    }
    s_btnDown = down;
    // Top Wake button (on the expander): the screen button. Only read while the
    // expander signals an input change or a press is being timed.
    if (digitalRead(PIN_EXPANDER_INT) == LOW || s_wakeBtn.raw || s_wakeBtn.stable)
        screenServiceWakeButton(s_wakeBtn, wioIoWakePressed(), now, "Wake button");
#elif defined(DEVICE_MESH_DECK)
    if (!s_present && (int32_t)(now - s_nextProbeMs) >= 0) {
        s_nextProbeMs = now + 2000;
        s_present = meshDeckKeyboardBegin();
        if (s_present) Serial.println("[kb] Mesh Deck keyboard found");
    }
    if (s_present) {
        uint8_t keys[8];
        const int n = meshDeckKeyboardScan(keys, (int)sizeof(keys));
        for (int i = 0; i < n; i++) {
#ifdef PLATY_SERIAL_KEYS
            Serial.printf("[kb] key 0x%02X\n", keys[i]);
#endif
            input(keys[i]);
        }
    }
    screenServiceWakeButton(s_bootBtn, digitalRead(PIN_BOOT_BTN) == LOW, now, "BOOT button");
    if ((int32_t)(now - s_mdNextPollMs) < 0) return;
    s_mdNextPollMs = now + kMdPollMs;
    uint8_t port;
    if (!meshDeckReadButtons(port)) return;
    screenServiceWakeButton(s_mdScreenBtn, !(port & (1u << MD_BTN_R2)), now, "R button");
    const uint8_t down = (uint8_t)~port, pressed = (uint8_t)(down & s_mdPrev);
    s_mdPrev = port;
    static const struct { uint8_t bit, key; } kArrows[] = {
        {MD_BTN_UP, RK_UP}, {MD_BTN_DOWN, RK_DOWN}, {MD_BTN_LEFT, RK_LEFT}, {MD_BTN_RIGHT, RK_RIGHT}};
    bool held = false;
    for (const auto &a : kArrows) {
        const uint8_t m = (uint8_t)(1u << a.bit);
        if (pressed & m) {
            input(a.key);
            s_mdRepeatAtMs = now + kMdRepeatDelayMs;
        } else if ((down & m) && !held && (int32_t)(now - s_mdRepeatAtMs) >= 0) {
            input(a.key);
            s_mdRepeatAtMs = now + kMdRepeatMs;
        }
        if (down & m) held = true;
    }
    const uint8_t sel = (uint8_t)(1u << MD_BTN_SELECT);
    if (pressed & sel) {
        s_mdSelSinceMs = now;
        s_mdSelLong = false;
    } else if ((down & sel) && !s_mdSelLong && now - s_mdSelSinceMs >= kMdHoldBackMs) {
        s_mdSelLong = true;
        input(RK_BACK);
    } else if (!(down & sel) && s_mdSelSinceMs && !s_mdSelLong) {
        input(RK_ENTER);
        s_mdSelSinceMs = 0;
    }
    if (!(down & sel)) s_mdSelSinceMs = 0;
#elif defined(DEVICE_TLORA_PAGER)
    screenServiceWakeButton(s_bootBtn, digitalRead(PIN_BOOT_BTN) == LOW, now, "BOOT button");
    noInterrupts();
    const int16_t steps = s_rotSteps;
    s_rotSteps = 0;
    interrupts();
    if (steps) s_lastRotMs = now;
    // A positive count moves down lists and text (confirmed on hardware).
    // With Shift or Sym held it moves right/left instead (pans the map sideways).
    const bool sideways = steps && pagerModifierHeld();
    if (sideways) pagerModifierUsed();
    for (int16_t i = 0; i < abs(steps); i++)
        input(sideways ? (steps > 0 ? RK_RIGHT : RK_LEFT) : (steps > 0 ? RK_DOWN : RK_UP));
    // The click works as the T-Deck's trackball click: it wakes the screen,
    // holding it 2 s puts the screen to sleep, so Enter goes out on release.
    // Clicks right after turning the wheel are its detents chattering.
    const bool click = digitalRead(PIN_ROT_CLICK) == LOW;
    if (click && !s_clickDown) {
        s_clickSinceMs = now;
        s_clickClaimed = now - s_lastRotMs <= 90;
    }
    if (click && !s_clickClaimed) {
        if (screenAsleep()) s_clickClaimed = screenTryWake("wheel click");
        else if (now - s_clickSinceMs >= kClickSleepHoldMs) {
            s_clickClaimed = true;
            screenSleep("wheel hold");
        }
    } else if (!click && s_clickDown && !s_clickClaimed) {
        input(RK_ENTER);
    }
    s_clickDown = click;

    if (!s_present) {
        if ((int32_t)(now - s_nextProbeMs) < 0) return;
        s_nextProbeMs = now + 2000;
        s_present = pagerKeyboardBegin();
        if (!s_present) return;
        Serial.println("[kb] Pager keyboard found");
    }
    // INT (active low) says the FIFO holds something; a slow timed poll
    // backs it up for an event that lands between a drain and its ack.
    if (digitalRead(PIN_KB_INT) != LOW && (int32_t)(now - s_nextKbPollMs) < 0) return;
    s_nextKbPollMs = now + 120;
    uint8_t keys[10];
    const int n = pagerKeyboardScan(keys, (int)sizeof(keys));
    for (int i = 0; i < n; i++) {
#ifdef PLATY_SERIAL_KEYS
        Serial.printf("[kb] key 0x%02X\n", keys[i]);
#endif
        input(keys[i]);
    }
#elif defined(DEVICE_TDECK_PRO)
    // The side button is the screen button.
    screenServiceWakeButton(s_bootBtn, digitalRead(PIN_BOOT_BTN) == LOW, now, "side button");
    if (!s_present) {
        if ((int32_t)(now - s_nextProbeMs) < 0) return;
        s_nextProbeMs = now + 2000;
        s_present = tdeckProKeyboardBegin();
        if (!s_present) return;
        Serial.println("[kb] T-Deck Pro keyboard found");
    }
    if (digitalRead(PIN_KB_INT) != LOW && (int32_t)(now - s_nextKbPollMs) < 0) return;
    s_nextKbPollMs = now + 120;
    tdeckProDrain();
#elif defined(DEVICE_TANMATSU)
    // Volume down is the screen button (the power button belongs to the coprocessor).
    screenServiceWakeButton(s_bootBtn, digitalRead(PIN_BOOT_BTN) == LOW, now, "volume down");
    uint8_t m[TANMATSU_KEYBOARD_BYTES];
    if (!tanmatsuCoprocReadKeys(m)) {
        if (s_present) Serial.println("[kb] Tanmatsu keyboard read failed");
        s_present = false;
        return;
    }
    if (!s_present) {
        s_present = true;
        memcpy(s_tmPrev, m, sizeof(m));
        return;
    }
    for (int b = 0; b < TANMATSU_KEYBOARD_BYTES * 8; b++) {
        if (!tmBit(m, b) || tmBit(s_tmPrev, b)) continue;
        const uint8_t k = tmKey(b, m);
        if (!k) continue;
#ifdef PLATY_SERIAL_KEYS
        Serial.printf("[kb] bit %d key 0x%02X\n", b, k);
#endif
        input(k);
        const bool rep = k == RK_UP || k == RK_DOWN || k == RK_LEFT || k == RK_RIGHT || k == RK_BKSP;
        s_tmRepeatKey = rep ? (uint8_t)b : 0xFF;
        s_tmRepeatAtMs = now + kTmRepeatDelayMs;
    }
    if (s_tmRepeatKey != 0xFF && tmBit(m, s_tmRepeatKey) && (int32_t)(now - s_tmRepeatAtMs) >= 0) {
        input(tmKey(s_tmRepeatKey, m));
        s_tmRepeatAtMs = now + kTmRepeatMs;
    }
    memcpy(s_tmPrev, m, sizeof(m));
#elif defined(DEVICE_TAB5)
    if (!s_t5Present) return;
    // INT (active low) says events are queued; a slow poll covers a missed edge.
    if (digitalRead(kT5Int) == LOW || now - s_t5LastPollMs >= kT5IdlePollMs) {
        s_t5LastPollMs = now;
        uint8_t e;
        int n = 0;
        while (n < 16 && t5Read8(kT5RegEvent, e) && e != kT5NoEvent) {
            ++n;
            const int row = (e >> 4) & 0x07, col = e & 0x0F;
            if (row >= kT5Rows || col >= kT5Cols) continue;
#ifdef PLATY_SERIAL_KEYS
            Serial.printf("[kb] event 0x%02X\n", e);
#endif
            if (e & 0x80) {
                if (const uint8_t k = t5Press(row, col, now)) input(k);
            } else {
                t5Release(row, col, now);
            }
        }
        if (n) t5Write8(kT5RegIntStatus, 0);
    }
    if (s_t5HeldPos != 0xFF && (int32_t)(now - s_t5RepeatAtMs) >= 0) {
        input(s_t5HeldKey);
        s_t5RepeatAtMs = now + kT5RepeatMs;
    }
    t5ShiftLed();
#elif defined(DEVICE_CARDPUTER_ZERO)
    // The kernel decodes the matrix, layers and autorepeat (linux/app/keys_linux.cpp).
    (void)now;
    while (const uint8_t k = czeroReadKey()) {
#ifdef PLATY_SERIAL_KEYS
        Serial.printf("[kb] key 0x%02X\n", k);
#endif
        input(k);
    }
#else
    (void)now;
#endif
}

}  // namespace

void keyboardBegin() {
    hwBegin();
    s_indev = lv_indev_create();
    lv_indev_set_type(s_indev, LV_INDEV_TYPE_KEYPAD);
    lv_indev_set_read_cb(s_indev, readCb);
}

void keyboardPoll() {
#ifdef PLATY_SERIAL_KEYS
    // Debug builds: raw key codes (keys.h) typed on the serial console act as key presses.
    while (Serial.available() > 0) input((uint8_t)Serial.read());
#endif
    const uint32_t now = millis();
    if ((int32_t)(now - s_nextPollMs) < 0) return;
    s_nextPollMs = now + 15;
    hwPoll(now);
}

void keyboardServiceDuringRefresh() {
#if defined(DEVICE_TDECK_PRO)
    static uint32_t nextMs = 0;
    const uint32_t now = millis();
    if (s_present && (int32_t)(now - nextMs) >= 0 && digitalRead(PIN_KB_INT) == LOW) {
        nextMs = now + 10;
        tdeckProDrain();
    }
#endif
}

uint32_t keyboardLastInputMs() { return s_lastInputMs; }

void keyboardSetHotkeyHandler(KeyboardHotkeyHandler h) { s_hotkey = h; }

lv_indev_t *keyboardIndev() { return s_indev; }

bool keyboardAttached() {
#if defined(DEVICE_TAB5)
    return s_t5Present;
#elif HAS_KEYBOARD
    return s_present;
#else
    return false;
#endif
}

#if defined(DEVICE_TDECK)
// The backlight belongs to the keyboard's own ESP32-C3: command 0x01 then a
// duty (keyboard firmware from 2024-12-25 on; older ones ignore it). One
// command per transmission, as the C3 misreads a second one batched behind it.
void keyboardSetBacklight(uint8_t duty) {
    if (!s_present) return;
    Wire.beginTransmission((uint8_t)KB_I2C_ADDR);
    Wire.write((uint8_t)0x01);
    Wire.write(duty);
    (void)Wire.endTransmission();
}
#elif defined(DEVICE_TLORA_PAGER)
// A plain enable line: any duty lights it fully.
void keyboardSetBacklight(uint8_t duty) { digitalWrite(PIN_KB_BL, duty ? HIGH : LOW); }
#elif defined(DEVICE_TDECK_PRO)
void keyboardSetBacklight(uint8_t duty) { ledcWrite(KB_BL_PWM_CH, duty); }
#endif
