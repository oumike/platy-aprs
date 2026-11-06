#include "board_pins.h"

#if defined(DEVICE_TANMATSU)

#include "tanmatsu_lora.h"
#include "tanmatsu_coproc.h"

#include <Arduino.h>
#pragma push_macro("ARDUINO_USB_CDC_ON_BOOT")
#undef ARDUINO_USB_CDC_ON_BOOT
#include <RadioLib.h>
#pragma pop_macro("ARDUINO_USB_CDC_ON_BOOT")
#include <math.h>
#include <string.h>

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include "esp32-hal-hosted.h"
#include "esp_hosted_misc.h"

namespace {

constexpr uint32_t kMsgLora = 1;

enum : uint32_t {
    kTypeAck = 0x00,
    kTypeNack = 0x01,
    kTypeSetMode = 0x03,
    kTypeSetConfig = 0x05,
    kTypeGetStatus = 0x06,
    kTypePacketRx = 0x07,
    kTypePacketTx = 0x08,
};

enum : uint32_t {
    kModeStandbyRc = 0x01,
    kModeRx = 0x05,
};

struct __attribute__((packed)) Header {
    uint32_t seq;
    uint32_t type;
};

struct __attribute__((packed)) RxWire {
    uint8_t rssiRaw;
    int8_t snrRaw;
    uint8_t signalRssiRaw;
    uint8_t length;
    uint8_t data[256];
};

struct RxItem {
    uint16_t len;
    float rssi;
    float snr;
    uint8_t data[256];
};

constexpr uint32_t kReplyCap = 64;
constexpr uint32_t kRpcTimeoutMs = 1000;

SemaphoreHandle_t sLock = nullptr;   // one outstanding request at a time
SemaphoreHandle_t sDone = nullptr;   // given by the callback on a reply
QueueHandle_t sRxQueue = nullptr;
uint32_t sSeq = 0;
volatile uint32_t sPendingSeq = 0;
volatile uint32_t sReplyType = 0;
uint8_t sReply[kReplyCap];
volatile size_t sReplyLen = 0;
uint8_t sReqBuf[sizeof(Header) + 256];
bool sHostedUp = false;
bool sCallbackRegistered = false;
void (*sDio1)(void) = nullptr;

// Transmit worker.
TaskHandle_t sTxTask = nullptr;
SemaphoreHandle_t sTxGo = nullptr;
uint8_t sTxData[256];
size_t sTxLen = 0;
uint32_t sTxTimeoutMs = 0;
volatile bool sTxBusy = false, sTxDone = false;
volatile int16_t sTxResult = RADIOLIB_ERR_NONE;

void onPeerData(uint32_t msgId, const uint8_t *data, size_t len, void *) {
    if (msgId != kMsgLora || len < sizeof(Header)) return;
    Header hdr;
    memcpy(&hdr, data, sizeof(hdr));
    const uint8_t *payload = data + sizeof(Header);
    const size_t payloadLen = len - sizeof(Header);

    if (hdr.type == kTypePacketRx && hdr.seq == 0) {
        if (payloadLen < 4 || !sRxQueue) return;
        RxWire wire;
        memset(&wire, 0, sizeof(wire));
        memcpy(&wire, payload, payloadLen < sizeof(wire) ? payloadLen : sizeof(wire));
        RxItem item;
        item.len = wire.length;
        if (item.len > payloadLen - 4) item.len = (uint16_t)(payloadLen - 4);
        item.rssi = wire.rssiRaw / -2.0f;
        item.snr = wire.snrRaw / 4.0f;
        memcpy(item.data, wire.data, item.len);
        if (xQueueSend(sRxQueue, &item, 0) == pdTRUE && sDio1) sDio1();
        return;
    }
    if (hdr.seq != 0 && hdr.seq == sPendingSeq) {
        const size_t n = payloadLen < kReplyCap ? payloadLen : kReplyCap;
        memcpy(sReply, payload, n);
        sReplyLen = n;
        sReplyType = hdr.type;
        sPendingSeq = 0;
        xSemaphoreGive(sDone);
    }
}

int16_t request(uint32_t type, const void *payload, size_t len, uint32_t timeoutMs,
                void *reply = nullptr, size_t replyCap = 0) {
    if (!sHostedUp || !sLock) return RADIOLIB_ERR_CHIP_NOT_FOUND;
    if (len > 256) return RADIOLIB_ERR_PACKET_TOO_LONG;
    xSemaphoreTake(sLock, portMAX_DELAY);
    if (++sSeq == 0) sSeq = 1;   // 0 is reserved for unsolicited RX
    const Header hdr = {sSeq, type};
    memcpy(sReqBuf, &hdr, sizeof(hdr));
    if (len) memcpy(sReqBuf + sizeof(hdr), payload, len);

    xSemaphoreTake(sDone, 0);   // drop a stale give from a timed-out request
    sPendingSeq = sSeq;
    int16_t result = RADIOLIB_ERR_NONE;
    if (esp_hosted_send_custom_data(kMsgLora, sReqBuf, sizeof(hdr) + len) != ESP_OK) {
        result = RADIOLIB_ERR_SPI_WRITE_FAILED;
    } else if (xSemaphoreTake(sDone, pdMS_TO_TICKS(timeoutMs)) != pdTRUE) {
        result = RADIOLIB_ERR_RX_TIMEOUT;
    } else if (sReplyType == kTypeNack || (sReplyType != type && sReplyType != kTypeAck)) {
        result = RADIOLIB_ERR_UNKNOWN;
    } else if (reply && replyCap) {
        memcpy(reply, sReply, sReplyLen < replyCap ? sReplyLen : replyCap);
    }
    sPendingSeq = 0;
    xSemaphoreGive(sLock);
    return result;
}

}  // namespace

// WiFi.mode(WIFI_OFF) would tear ESP-Hosted down, and the core cannot bring it
// back. The LoRa radio lives behind the same link, so Wi-Fi off stops only the
// C6's Wi-Fi driver. Linked with -Wl,--wrap=hostedDeinitWiFi (env:tanmatsu).
extern "C" bool __wrap_hostedDeinitWiFi() { return true; }

bool tanmatsuHostedBegin() {
    if (sHostedUp) return true;
    if (!tanmatsuCoprocBegin()) {
        Serial.println("[tanmatsu] coprocessor not responding; radio stays off");
        return false;
    }
    // Cold-start the C6 so it waits for the host when SDIO comes up; the reset
    // line the hosted stack would toggle is not wired on this board.
    if (!tanmatsuCoprocRadioPowerCycle()) Serial.println("[tanmatsu] C6 power cycle failed");
    if (!hostedSetPins(PIN_C6_SDIO_CLK, PIN_C6_SDIO_CMD, PIN_C6_SDIO_D0, PIN_C6_SDIO_D1,
                       PIN_C6_SDIO_D2, PIN_C6_SDIO_D3, PIN_C6_SDIO_RST_DUMMY)) {
        if (!hostedIsInitialized()) return false;   // already up with other pins
    }
    // Held by Wi-Fi, so nothing else tears the link down.
    if (!hostedInitWiFi()) {
        Serial.println("[tanmatsu] ESP-Hosted init failed");
        return false;
    }
    uint32_t hMaj = 0, hMin = 0, hPat = 0, sMaj = 0, sMin = 0, sPat = 0;
    hostedGetHostVersion(&hMaj, &hMin, &hPat);
    hostedGetSlaveVersion(&sMaj, &sMin, &sPat);
    Serial.printf("[tanmatsu] ESP-Hosted up: host %lu.%lu.%lu, C6 %lu.%lu.%lu\n", (unsigned long)hMaj,
                  (unsigned long)hMin, (unsigned long)hPat, (unsigned long)sMaj, (unsigned long)sMin,
                  (unsigned long)sPat);
    sHostedUp = true;
    return true;
}

void TanmatsuLora::txTask(void *) {
    for (;;) {
        if (xSemaphoreTake(sTxGo, portMAX_DELAY) != pdTRUE) continue;
        sTxResult = request(kTypePacketTx, sTxData, sTxLen, sTxTimeoutMs);
        sTxBusy = false;
        sTxDone = true;   // polled through txDone(); the RX IRQ stays for packets
    }
}

int16_t TanmatsuLora::reset() {
    if (!tanmatsuHostedBegin()) return RADIOLIB_ERR_CHIP_NOT_FOUND;
    if (!sLock) {
        sLock = xSemaphoreCreateMutex();
        sDone = xSemaphoreCreateBinary();
        sRxQueue = xQueueCreate(8, sizeof(RxItem));
        sTxGo = xSemaphoreCreateBinary();
        xTaskCreate(txTask, "lora_tx", 4096, nullptr, 2, &sTxTask);
    }
    if (!sCallbackRegistered) {
        if (esp_hosted_register_custom_callback(kMsgLora, onPeerData, nullptr) != ESP_OK) {
            Serial.println("[tanmatsu] LoRa callback registration failed");
            return RADIOLIB_ERR_CHIP_NOT_FOUND;
        }
        sCallbackRegistered = true;
    }
    return RADIOLIB_ERR_NONE;
}

int16_t TanmatsuLora::begin(float freq, float bw, uint8_t sf, uint8_t cr, uint8_t syncWord, int8_t power,
                            uint16_t preambleLength, float) {
    if (!sCallbackRegistered) {
        const int16_t r = reset();
        if (r != RADIOLIB_ERR_NONE) return r;
    }
    // A status round trip is the cheapest proof the C6 runs the LoRa server.
    uint8_t status[2 + 1 + 16] = {};
    const int16_t state = request(kTypeGetStatus, nullptr, 0, kRpcTimeoutMs, status, sizeof(status));
    if (state != RADIOLIB_ERR_NONE) {
        Serial.printf("[tanmatsu] C6 LoRa status failed: %d\n", state);
        return RADIOLIB_ERR_CHIP_NOT_FOUND;
    }
    char version[17] = {};
    memcpy(version, status + 3, 16);
    Serial.printf("[tanmatsu] C6 LoRa: chip=%s errors=0x%04x fw=%s\n", status[2] == 1 ? "SX1268" : "SX1262",
                  (unsigned)(status[0] | (status[1] << 8)), version);
    // Drop anything heard under an earlier configuration.
    xQueueReset(sRxQueue);

    _cfg.frequency = (uint32_t)lroundf(freq * 1000000.0f);
    _cfg.sf = sf;
    _bwKhz = bw;
    _cfg.bandwidth = (uint16_t)bw;   // 62.5 -> 62, which is what the C6 expects
    _cfg.cr = cr;
    _cfg.syncWord = syncWord;
    _cfg.preamble = preambleLength;
    _cfg.power = (uint8_t)(power > LORA_MAX_POWER_DBM ? LORA_MAX_POWER_DBM : power);
    _cfg.rampTime = 40;
    _cfg.crc = true;
    _cfg.invertIq = false;
    _cfg.useDcdc = true;
    _cfg.afc = false;
    _begun = true;
    return pushConfig();
}

int16_t TanmatsuLora::pushConfig() {
    if (!_begun) return RADIOLIB_ERR_NONE;
    const float symMs = (float)(1UL << _cfg.sf) / _bwKhz;
    _cfg.ldro = symMs > 16.0f;
    // The C6 leaves the modem in standby after a config change.
    const int16_t state = request(kTypeSetConfig, &_cfg, sizeof(_cfg), kRpcTimeoutMs);
    _mode = kModeStandbyRc;
    return state;
}

int16_t TanmatsuLora::setOutputPower(int8_t power) {
    if (power < -9) return RADIOLIB_ERR_INVALID_OUTPUT_POWER;
    _cfg.power = (uint8_t)(power > LORA_MAX_POWER_DBM ? LORA_MAX_POWER_DBM : power);
    return pushConfig();
}

int16_t TanmatsuLora::setRxBoostedGainMode(bool enabled, bool) {
    _cfg.rxBoost = enabled;
    return pushConfig();
}

void TanmatsuLora::setDio1Action(void (*func)(void)) { sDio1 = func; }

int16_t TanmatsuLora::setMode(uint32_t mode) {
    const int16_t state = request(kTypeSetMode, &mode, sizeof(mode), kRpcTimeoutMs);
    if (state == RADIOLIB_ERR_NONE) _mode = mode;
    return state;
}

int16_t TanmatsuLora::standby() { return setMode(kModeStandbyRc); }

int16_t TanmatsuLora::startReceive(uint32_t, uint32_t, uint32_t, size_t) {
    // The C6 stays in RX across received packets.
    if (_mode == kModeRx) return RADIOLIB_ERR_NONE;
    return setMode(kModeRx);
}

int16_t TanmatsuLora::startTransmit(const uint8_t *data, size_t len) {
    if (!sTxGo) return RADIOLIB_ERR_CHIP_NOT_FOUND;
    if (len == 0 || len > 253) return RADIOLIB_ERR_PACKET_TOO_LONG;
    if (sTxBusy) return RADIOLIB_ERR_UNKNOWN;
    memcpy(sTxData, data, len);
    sTxLen = len;
    sTxTimeoutMs = timeOnAirMs(len) * 5 / 4 + 1500;
    sTxDone = false;
    sTxBusy = true;
    xSemaphoreGive(sTxGo);
    return RADIOLIB_ERR_NONE;
}

bool TanmatsuLora::txDone() const { return sTxDone; }

int16_t TanmatsuLora::finishTransmit() {
    sTxDone = false;
    // The C6 restores RX only if it was in RX; armRx() sets it either way.
    _mode = kModeStandbyRc;
    return sTxResult;
}

bool TanmatsuLora::rxPending() const { return sRxQueue && uxQueueMessagesWaiting(sRxQueue) > 0; }

size_t TanmatsuLora::getPacketLength(bool) {
    RxItem item;
    if (!sRxQueue || xQueuePeek(sRxQueue, &item, 0) != pdTRUE) return 0;
    return item.len;
}

int16_t TanmatsuLora::readData(uint8_t *data, size_t len) {
    RxItem item;
    if (!sRxQueue || xQueueReceive(sRxQueue, &item, 0) != pdTRUE) return RADIOLIB_ERR_RX_TIMEOUT;
    memcpy(data, item.data, item.len < len ? item.len : len);
    _lastRssi = item.rssi;
    _lastSnr = item.snr;
    return RADIOLIB_ERR_NONE;
}

uint32_t TanmatsuLora::timeOnAirMs(size_t len) const {
    const int sf = _cfg.sf ? _cfg.sf : 12;
    const int cr = _cfg.cr ? _cfg.cr : 5;
    const float tSym = (float)(1UL << sf) / (_bwKhz * 1000.0f);
    const int de = tSym > 0.016f ? 1 : 0;
    const float preamble = _cfg.preamble ? _cfg.preamble : 8;
    const int num = 8 * (int)len - 4 * sf + 28 + 16;
    const int den = 4 * (sf - 2 * de);
    const float payloadSym = 8.0f + fmaxf(ceilf((float)num / (float)den) * cr, 0.0f);
    return (uint32_t)(((preamble + 4.25f) + payloadSym) * tSym * 1000.0f);
}

#endif  // DEVICE_TANMATSU
