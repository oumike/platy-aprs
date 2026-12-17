#include "board_pins.h"
#if defined(DEVICE_TAB5)
#include "tab5_io.h"

#include <Arduino.h>
#include <esp_private/esp_system_attr.h>
#include <esp_system.h>
#include <hal/wdt_hal.h>
#include <math.h>
#define LGFX_USE_V1
#include <LovyanGFX.hpp>

#include "config/config.h"
#include "esp32-hal-hosted.h"
#include "tab5_bmi270_config.h"

namespace {

// ---- System I2C (lgfx::i2c port 1), shared with the touch (tab5_panel.cpp) ---

bool regWrite(uint8_t addr, uint8_t reg, uint8_t v) {
    return lgfx::i2c::writeRegister8(TAB5_I2C_PORT, addr, reg, v, 0, I2C_FREQ).has_value();
}

bool regRead(uint8_t addr, uint8_t reg, uint8_t *out, size_t n) {
    return lgfx::i2c::readRegister(TAB5_I2C_PORT, addr, reg, out, n, I2C_FREQ).has_value();
}

// ---- Full restart -------------------------------------------------------------

// esp_restart() on the P4 is a CPU reset that leaves the MIPI-DSI host half set
// up, and the panel then stays dark. A shutdown handler turns every software
// restart into a full system reset through the RTC watchdog (monster-cyberspace).
void fullRestart() {
    wdt_hal_context_t rwdt = RWDT_HAL_CONTEXT_DEFAULT();
    wdt_hal_write_protect_disable(&rwdt);
    wdt_hal_config_stage(&rwdt, WDT_STAGE0, 20000, WDT_STAGE_ACTION_RESET_SYSTEM);
    wdt_hal_enable(&rwdt);
    wdt_hal_write_protect_enable(&rwdt);
    for (;;) {
    }
}

// ---- PI4IOE5V6408 expander 0x44: C6 power, USB-A 5 V, charger ----------------

constexpr uint8_t kExpDir = 0x03, kExpOut = 0x05, kExpHiZ = 0x07, kExpPullEn = 0x0B, kExpPullSel = 0x0D;
// As LovyanGFX's M5Tab5 (and M5Unified): C6 powered, USB-A 5 V on, charger on.
constexpr uint8_t kExp2Out = 0b10001001;

bool exp2Setup(bool c6On) {
    const uint8_t out = c6On ? kExp2Out : (uint8_t)(kExp2Out & ~(1u << TAB5_EXP2_C6_POWER));
    return regWrite(TAB5_EXP2_ADDR, kExpOut, out) && regWrite(TAB5_EXP2_ADDR, kExpHiZ, 0b00000110) &&
           regWrite(TAB5_EXP2_ADDR, kExpPullSel, 0b10111001) && regWrite(TAB5_EXP2_ADDR, kExpPullEn, 0b11111001) &&
           regWrite(TAB5_EXP2_ADDR, kExpDir, 0b10111001);
}

// ---- PI4IOE5V6408 expander 0x43: panel and touch resets, 5 V out -------------

// Antenna internal, amplifier off, 5 V out on, LCD_RST an input with a pull-up
// (never driven high), touch and camera out of reset (monster-cyberspace).
constexpr uint8_t kExp1Out = 0b01110100, kExp1HiZ = 0b00001000, kExp1Pull = 0b00010000, kExp1Dir = 0b01100111;
constexpr uint8_t kExp1Resets = (1u << 4) | (1u << 5);   // LCD_RST, TP_RST
constexpr int kTouchIntPin = 23;

// The panel and touch held in reset 100 ms with TP_INT pulled high, then 100 ms
// to start (M5's bsp_reset_tp). Without it the ST7121's touch reports one
// stuck point.
bool exp1Setup() {
    pinMode(kTouchIntPin, INPUT_PULLUP);
    bool ok = regWrite(TAB5_EXP1_ADDR, kExpOut, kExp1Out & ~kExp1Resets) &&
              regWrite(TAB5_EXP1_ADDR, kExpHiZ, kExp1HiZ) && regWrite(TAB5_EXP1_ADDR, kExpPullSel, kExp1Pull) &&
              regWrite(TAB5_EXP1_ADDR, kExpPullEn, kExp1Pull) &&
              regWrite(TAB5_EXP1_ADDR, kExpDir, kExp1Dir | kExp1Resets);
    delay(100);
    ok = regWrite(TAB5_EXP1_ADDR, kExpDir, kExp1Dir) && regWrite(TAB5_EXP1_ADDR, kExpOut, kExp1Out) && ok;
    delay(100);
    pinMode(kTouchIntPin, INPUT);
    return ok;
}

// ---- BMI270 (accelerometer only) --------------------------------------------

constexpr uint8_t kBmiChipId = 0x24;
constexpr uint8_t kBmiRegChipId = 0x00, kBmiRegAccX = 0x0C, kBmiRegStatus = 0x21, kBmiRegInitCtrl = 0x59,
                  kBmiRegInitAddr0 = 0x5B, kBmiRegInitAddr1 = 0x5C, kBmiRegInitData = 0x5E,
                  kBmiRegPwrConf = 0x7C, kBmiRegPwrCtrl = 0x7D, kBmiRegCmd = 0x7E;
uint8_t s_imuAddr = 0;

bool imuProbe(uint8_t a) {
    uint8_t id = 0;
    return regRead(a, kBmiRegChipId, &id, 1) && id == kBmiChipId;
}

bool imuUpload() {
    using tab5_imu::kBmi270Config;
    constexpr size_t kChunk = 64;
    for (size_t off = 0; off < sizeof(kBmi270Config); off += kChunk) {
        const size_t n = std::min(kChunk, sizeof(kBmi270Config) - off);
        // The address counts 16-bit words: low 4 bits, then the rest.
        if (!regWrite(s_imuAddr, kBmiRegInitAddr0, (off / 2) & 0x0F) ||
            !regWrite(s_imuAddr, kBmiRegInitAddr1, (uint8_t)((off / 2) >> 4)))
            return false;
        uint8_t buf[1 + kChunk];
        buf[0] = kBmiRegInitData;
        memcpy(buf + 1, kBmi270Config + off, n);
        if (!lgfx::i2c::transactionWrite(TAB5_I2C_PORT, s_imuAddr, buf, (uint8_t)(n + 1), I2C_FREQ).has_value())
            return false;
    }
    return true;
}

bool imuBegin() {
    if (imuProbe(TAB5_IMU_ADDR)) s_imuAddr = TAB5_IMU_ADDR;
    else if (imuProbe(TAB5_IMU_ADDR_ALT)) s_imuAddr = TAB5_IMU_ADDR_ALT;
    else return false;
    regWrite(s_imuAddr, kBmiRegCmd, 0xB6);   // soft reset
    delay(2);
    bool ok = regWrite(s_imuAddr, kBmiRegPwrConf, 0x00);   // advanced power save off, for the upload
    delay(1);
    ok = ok && regWrite(s_imuAddr, kBmiRegInitCtrl, 0x00) && imuUpload() && regWrite(s_imuAddr, kBmiRegInitCtrl, 0x01);
    uint8_t status = 0;
    for (int i = 0; ok && i < 30 && (status & 0x0F) != 1; ++i) {
        delay(5);
        regRead(s_imuAddr, kBmiRegStatus, &status, 1);
    }
    ok = ok && (status & 0x0F) == 1 && regWrite(s_imuAddr, kBmiRegPwrCtrl, 0x04);   // accelerometer on
    if (!ok) {
        Serial.printf("[tab5] IMU init failed (status 0x%02x)\n", status);
        s_imuAddr = 0;
        return false;
    }
    Serial.printf("[tab5] BMI270 at 0x%02x\n", s_imuAddr);
    return true;
}

// Gravity in the native portrait panel's axes (x right, y down), signs as
// monster-cyberspace checked on hardware.
bool imuGravity(float &gx, float &gy, float &gz) {
    if (!s_imuAddr) return false;
    uint8_t b[6];
    if (!regRead(s_imuAddr, kBmiRegAccX, b, sizeof b)) return false;
    int16_t raw[3];
    for (int i = 0; i < 3; ++i) raw[i] = (int16_t)(b[2 * i] | (b[2 * i + 1] << 8));
    gx = raw[0];
    gy = raw[1];
    gz = -raw[2];
    return true;
}

// ---- INA226 -----------------------------------------------------------------

constexpr uint8_t kInaConfig = 0x00, kInaBus = 0x02;
constexpr uint16_t kInaConfigValue = (2u << 9) | (4u << 6) | (4u << 3) | 7u;   // 16 avg, 1.1 ms, continuous
bool s_inaReady = false;

bool hostedUp = false;

}  // namespace

// WiFi.mode(WIFI_OFF) would tear ESP-Hosted down, and Bluetooth lives behind the
// same link: Wi-Fi off stops only the C6's Wi-Fi driver. Linked with
// -Wl,--wrap=hostedDeinitWiFi (env:tab5).
extern "C" bool __wrap_hostedDeinitWiFi() { return true; }

void tab5Begin() {
    esp_register_shutdown_handler(fullRestart);
    if (!lgfx::i2c::init(TAB5_I2C_PORT, PIN_I2C_SDA, PIN_I2C_SCL).has_value())
        Serial.println("[tab5] system I2C init failed");
    if (!exp1Setup()) Serial.println("[tab5] IO expander 0x43 not answering");
    // The C6 off and on, so it starts fresh with the host (M5Unified).
    if (exp2Setup(false)) {
        delay(100);
        exp2Setup(true);
        delay(100);
    } else {
        Serial.println("[tab5] IO expander 0x44 not answering");
    }
    if (!hostedSetPins(PIN_C6_SDIO_CLK, PIN_C6_SDIO_CMD, PIN_C6_SDIO_D0, PIN_C6_SDIO_D1, PIN_C6_SDIO_D2,
                       PIN_C6_SDIO_D3, PIN_C6_SDIO_RST))
        Serial.println("[tab5] ESP-Hosted refused the SDIO pins");
    imuBegin();
}

bool tab5HostedBleBegin() {
    if (!hostedUp) {
        if (!hostedIsInitialized() && !hostedInitWiFi()) {
            Serial.println("[tab5] ESP-Hosted init failed");
            return false;
        }
        uint32_t hMaj = 0, hMin = 0, hPat = 0, sMaj = 0, sMin = 0, sPat = 0;
        hostedGetHostVersion(&hMaj, &hMin, &hPat);
        hostedGetSlaveVersion(&sMaj, &sMin, &sPat);
        Serial.printf("[tab5] ESP-Hosted up: host %lu.%lu.%lu, C6 %lu.%lu.%lu\n", (unsigned long)hMaj,
                      (unsigned long)hMin, (unsigned long)hPat, (unsigned long)sMaj, (unsigned long)sMin,
                      (unsigned long)sPat);
        hostedUp = true;
    }
    return hostedInitBLE();
}

uint16_t tab5BatteryMv() {
    if (!s_inaReady) {
        const uint8_t cfg[] = {kInaConfig, (uint8_t)(kInaConfigValue >> 8), (uint8_t)kInaConfigValue};
        s_inaReady = lgfx::i2c::transactionWrite(TAB5_I2C_PORT, TAB5_INA226_ADDR, cfg, 3, I2C_FREQ).has_value();
        if (!s_inaReady) return 0;
    }
    uint8_t b[2];
    if (!regRead(TAB5_INA226_ADDR, kInaBus, b, 2)) return 0;
    const uint32_t mv = (uint32_t)((b[0] << 8) | b[1]) * 125 / 100;   // 1.25 mV a step
    return mv < 5000 ? 0 : (uint16_t)mv;   // under 5 V: no pack, running from USB
}

namespace {
// Panel rotation -> Orientation (display.cpp's panelRotation with TFT_ROTATION 1).
int orientationFor(int rotation) {
    static const int8_t kOrient[4] = {(int8_t)Orientation::Portrait180, (int8_t)Orientation::Landscape,
                                      (int8_t)Orientation::Portrait, (int8_t)Orientation::Landscape180};
    return rotation < 0 ? -1 : kOrient[rotation & 3];
}
}  // namespace

int tab5ImuOrientation() {
    // Which panel rotation gravity points "down" in (LovyanGFX: rotation 0 is
    // native portrait, frame down = +y; 1: -x; 2: -y; 3: +x), taken once it
    // has held 500 ms within 35 degrees; lying flat keeps the last one.
    static int s_settled = -1, s_candidate = -1;
    static uint32_t s_since = 0, s_lastMs = 0;
    const uint32_t now = millis();
    if (s_lastMs && now - s_lastMs < 100) return orientationFor(s_settled);
    s_lastMs = now | 1;
    float gx, gy, gz;
    if (!imuGravity(gx, gy, gz)) return orientationFor(s_settled);
    const float plane = sqrtf(gx * gx + gy * gy);
    const float total = sqrtf(gx * gx + gy * gy + gz * gz);
    int pick = -1;
    if (total > 0 && plane >= 0.42f * total) {
        static const float kDown[4][2] = {{0, 1}, {-1, 0}, {0, -1}, {1, 0}};
        float best = cosf(35.f * (float)M_PI / 180.f);
        for (int r = 0; r < 4; ++r) {
            const float c = (kDown[r][0] * gx + kDown[r][1] * gy) / plane;
            if (c >= best) {
                best = c;
                pick = r;
            }
        }
    }
    if (pick < 0 || pick == s_settled) {
        s_candidate = -1;
    } else if (pick != s_candidate) {
        s_candidate = pick;
        s_since = now;
    } else if (now - s_since >= 500) {
        s_settled = pick;
        s_candidate = -1;
        Serial.printf("[tab5] tilt: panel rotation %d\n", pick);
    }
    return orientationFor(s_settled);
}
#endif
