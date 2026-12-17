#include "board.h"
#include "board_pins.h"
#include <Arduino.h>
#if defined(DEVICE_WIO_TRACKER_L2)
#include <Wire.h>
#include "wio_l2_io.h"
#elif defined(DEVICE_MESH_DECK)
#include "mesh_deck_io.h"
#elif defined(DEVICE_TLORA_PAGER)
#include "tlora_pager_io.h"
#elif defined(DEVICE_TDECK_PRO)
#include "tdeck_pro_io.h"
#elif defined(DEVICE_TANMATSU)
#include "tanmatsu_coproc.h"
#include "tanmatsu_lora.h"
#elif defined(DEVICE_TAB5)
#include "tab5_io.h"
#endif

static uint16_t s_battMv = 0;
static uint32_t s_battLastMs = 0;

#if defined(DEVICE_WIO_TRACKER_L2)
// ADS1115 single shot, AIN0 vs GND, +/-2.048 V, 128 SPS.
static bool adsReadMv(uint32_t &mv) {
    Wire.beginTransmission(ADS1115_ADDR);
    Wire.write(0x01);
    Wire.write(0xC5);
    Wire.write(0x83);
    if (Wire.endTransmission() != 0) return false;
    delay(10);
    Wire.beginTransmission(ADS1115_ADDR);
    Wire.write(0x00);
    if (Wire.endTransmission(false) != 0) return false;
    if (Wire.requestFrom((int)ADS1115_ADDR, 2) != 2) return false;
    const int16_t raw = (int16_t)((Wire.read() << 8) | Wire.read());
    if (raw <= 0) return false;
    mv = (uint32_t)raw * 2048UL / 32768UL;
    return true;
}
#endif

#if defined(DEVICE_CARDPUTER_ZERO)
// The bq27220 fuel gauge, as the kernel's power-supply class exposes it.
static long czBattRead(const char *attr) {
    char path[96];
    snprintf(path, sizeof(path), LINUX_BATTERY "/%s", attr);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    long v = -1;
    if (fscanf(f, "%ld", &v) != 1) v = -1;
    fclose(f);
    return v;
}
#endif

void boardBegin() {
#if defined(DEVICE_M9)
    // Every device on the shared SPI bus must be deselected before the panel
    // starts talking, or the LR1110 / SD card can drive MISO.
    pinMode(PIN_LORA_CS, OUTPUT);
    digitalWrite(PIN_LORA_CS, HIGH);
    pinMode(PIN_SD_CS, OUTPUT);
    digitalWrite(PIN_SD_CS, HIGH);

    pinMode(PIN_PERIPH_POWER, OUTPUT);
    digitalWrite(PIN_PERIPH_POWER, LOW);   // rail ON
    delay(50);

    // GPS off until gpsBegin() decides (EN active-LOW; RST HIGH asserts reset).
    pinMode(PIN_GPS_EN, OUTPUT);
    digitalWrite(PIN_GPS_EN, HIGH);
    pinMode(PIN_GPS_RST, OUTPUT);
    digitalWrite(PIN_GPS_RST, LOW);

    pinMode(PIN_BUZZER, OUTPUT);
    digitalWrite(PIN_BUZZER, LOW);

    analogSetPinAttenuation(PIN_BATT_ADC, ADC_11db);
#elif defined(DEVICE_TDECK)
    pinMode(PIN_POWER_ON, OUTPUT);
    digitalWrite(PIN_POWER_ON, HIGH);
    pinMode(PIN_LORA_CS, OUTPUT);
    digitalWrite(PIN_LORA_CS, HIGH);
    pinMode(PIN_SD_CS, OUTPUT);
    digitalWrite(PIN_SD_CS, HIGH);
    pinMode(PIN_TFT_CS, OUTPUT);
    digitalWrite(PIN_TFT_CS, HIGH);
    analogSetPinAttenuation(PIN_BATT_ADC, ADC_11db);
    delay(100);   // keyboard MCU and touch controller boot
#elif defined(DEVICE_WIO_TRACKER_L2)
    pinMode(PIN_LORA_CS, OUTPUT);
    digitalWrite(PIN_LORA_CS, HIGH);
    wioIoBegin();
#elif defined(DEVICE_MESH_DECK)
    pinMode(PIN_LORA_CS, OUTPUT);
    digitalWrite(PIN_LORA_CS, HIGH);
    meshDeckIoBegin();   // touch must be out of reset before the panel init
#elif defined(DEVICE_CROWPANEL_35)
    // Route the expansion slot to the LoRa module, not the microphone.
    pinMode(PIN_SLOT_SELECT, OUTPUT);
    digitalWrite(PIN_SLOT_SELECT, LOW);
    pinMode(PIN_LORA_CS, OUTPUT);
    digitalWrite(PIN_LORA_CS, HIGH);
    pinMode(PIN_SD_CS, OUTPUT);
    digitalWrite(PIN_SD_CS, HIGH);
    delay(10);
#elif defined(DEVICE_CROWPANEL_50)
    pinMode(PIN_LORA_CS, OUTPUT);
    digitalWrite(PIN_LORA_CS, HIGH);
#elif defined(DEVICE_TLORA_PAGER)
    // Everything on the shared SPI bus deselected, then the expander powers the
    // radio, GPS, keyboard and SD rails.
    pinMode(PIN_LORA_CS, OUTPUT);
    digitalWrite(PIN_LORA_CS, HIGH);
    pinMode(PIN_SD_CS, OUTPUT);
    digitalWrite(PIN_SD_CS, HIGH);
    pinMode(PIN_TFT_CS, OUTPUT);
    digitalWrite(PIN_TFT_CS, HIGH);
    pagerIoBegin();
#elif defined(DEVICE_TDECK_PRO)
    // Everything on the shared SPI bus deselected, the radio powered, GPS off
    // until gpsSetEnabled() turns it on.
    for (int pin : {PIN_TFT_CS, PIN_LORA_CS, PIN_SD_CS}) {
        pinMode(pin, OUTPUT);
        digitalWrite(pin, HIGH);
    }
    pinMode(PIN_LORA_POWER, OUTPUT);
    digitalWrite(PIN_LORA_POWER, HIGH);
    pinMode(PIN_GPS_EN, OUTPUT);
    digitalWrite(PIN_GPS_EN, LOW);
    tdeckProIoBegin();
    delay(20);
#elif defined(DEVICE_TANMATSU)
    // The coprocessor first (keyboard, backlights, C6 power), then the C6:
    // ESP-Hosted must be up on this board's SDIO pins before anything touches
    // Wi-Fi, and the LoRa radio is behind it too.
    if (tanmatsuCoprocBegin()) tanmatsuCoprocSetDisplayBacklight(0);   // dark until the panel is up
    tanmatsuHostedBegin();
#elif defined(DEVICE_TAB5)
    tab5Begin();
#endif
}

int boardTiltOrientation() {
#if defined(DEVICE_TAB5)
    return tab5ImuOrientation();
#else
    return -1;
#endif
}

uint16_t boardBatteryMilliVolts() {
    const uint32_t now = millis();
#if !HAS_BATTERY
    (void)now;
    return 0;
#elif defined(DEVICE_MESH_DECK)
    if (s_battMv != 0 && now - s_battLastMs < 5000) return s_battMv;
    s_battLastMs = now;
    if (const uint16_t mv = meshDeckBatteryMv()) s_battMv = mv;
    return s_battMv;
#elif defined(DEVICE_TLORA_PAGER)
    if (s_battMv != 0 && now - s_battLastMs < 5000) return s_battMv;
    s_battLastMs = now;
    // The charger's ADC; the first reading lands one call after the first.
    if (const uint16_t mv = pagerBatteryMv()) s_battMv = mv;
    return s_battMv;
#elif defined(DEVICE_TDECK_PRO)
    if (s_battMv != 0 && now - s_battLastMs < 5000) return s_battMv;
    s_battLastMs = now;
    if (const uint16_t mv = tdeckProBatteryMv()) s_battMv = mv;
    return s_battMv;
#elif defined(DEVICE_TANMATSU)
    if (s_battMv != 0 && now - s_battLastMs < 5000) return s_battMv;
    s_battLastMs = now;
    if (const uint16_t mv = tanmatsuCoprocBatteryMv())
        s_battMv = s_battMv == 0 ? mv : (uint16_t)((s_battMv * 3 + mv) / 4);
    return s_battMv;
#elif defined(DEVICE_TAB5)
    if (s_battLastMs != 0 && now - s_battLastMs < 5000) return s_battMv;
    s_battLastMs = now | 1;
    s_battMv = tab5BatteryMv();
    return s_battMv;
#elif defined(DEVICE_CARDPUTER_ZERO)
    if (s_battMv != 0 && now - s_battLastMs < 5000) return s_battMv;
    s_battLastMs = now;
    if (const long uv = czBattRead("voltage_now"); uv > 0) s_battMv = (uint16_t)(uv / 1000);
    return s_battMv;
#else
    if (s_battMv != 0 && now - s_battLastMs < 5000) return s_battMv;
    s_battLastMs = now;
    uint32_t sum = 0;
    int good = 0;
#if defined(DEVICE_WIO_TRACKER_L2)
    if (wioIoSet(EXP_BATT_SENSE_EN, true)) {
        delay(10);
        for (int i = 0; i < 4; i++) {
            uint32_t mv;
            if (adsReadMv(mv) && mv > 500 && mv < 2400) {
                sum += mv;
                good++;
            }
        }
        wioIoSet(EXP_BATT_SENSE_EN, false);
    }
#else
    // On the M9 this is ADC2, which is arbitrated with Wi-Fi; a failed or
    // nonsense sample is dropped and the previous value kept.
    for (int i = 0; i < 8; i++) {
        const uint32_t mv = analogReadMilliVolts(PIN_BATT_ADC);
        if (mv > 500 && mv < 2400) {
            sum += mv;
            good++;
        }
    }
#endif
    if (good > 0) {
        const uint16_t mv = (uint16_t)((sum / good) * BATT_DIVIDER);
        s_battMv = s_battMv == 0 ? mv : (uint16_t)((s_battMv * 3 + mv) / 4);
    }
    return s_battMv;
#endif
}

int boardBatteryPercent() {
#if !HAS_BATTERY
    return -1;
#elif defined(DEVICE_MESH_DECK)
    // The MAX17048 tracks charge itself; better than a voltage curve.
    static int pct = -1;
    static uint32_t lastMs = 0;
    if (lastMs == 0 || millis() - lastMs >= 5000) {
        lastMs = millis() | 1;
        if (const int p = meshDeckBatteryPercent(); p >= 0) pct = p;
    }
    return pct;
#elif defined(DEVICE_TDECK_PRO)
    // The BQ27220 gauge when it answers, else the charger's voltage.
    static int pct = -1;
    static uint32_t lastMs = 0;
    if (lastMs == 0 || millis() - lastMs >= 5000) {
        lastMs = millis() | 1;
        pct = tdeckProBatteryPercent();
    }
    if (pct >= 0) return pct;
    const uint16_t mv = boardBatteryMilliVolts();
    if (mv == 0) return -1;
    if (mv >= 4150) return 100;
    if (mv <= 3300) return 0;
    return (int)((mv - 3300) * 100 / (4150 - 3300));
#elif defined(DEVICE_TAB5)
    // A 2S pack: per-cell curve on half the pack voltage; none on USB alone.
    const uint16_t mv = boardBatteryMilliVolts();
    if (mv == 0) return -1;
    const int pct = ((int)(mv / 2) - 3300) * 100 / 800;
    return pct < 0 ? 0 : pct > 100 ? 100 : pct;
#elif defined(DEVICE_CARDPUTER_ZERO)
    static int pct = -1;
    static uint32_t lastMs = 0;
    if (lastMs == 0 || millis() - lastMs >= 5000) {
        lastMs = millis() | 1;
        const long p = czBattRead("capacity");
        pct = p >= 0 && p <= 100 ? (int)p : -1;
    }
    return pct;
#else
    const uint16_t mv = boardBatteryMilliVolts();
    if (mv == 0) return -1;
    if (mv >= 4150) return 100;
    if (mv <= 3300) return 0;
    return (int)((mv - 3300) * 100 / (4150 - 3300));
#endif
}

const char *boardName() { return BOARD_NAME; }
