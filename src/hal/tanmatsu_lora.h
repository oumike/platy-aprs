#pragma once
// Tanmatsu LoRa: the SX1262 hangs off the ESP32-C6, which runs Nicolai
// Electronics' tanmatsu-radio firmware and exposes it as a small RPC over
// ESP-Hosted custom data (msg id 1; protocol: main/lora_protocol.h, MIT).
// Ported from camillia-mt. The class presents the part of RadioLib's SX1262
// API that lora_aprs.cpp uses and returns RADIOLIB_ERR_* codes, so the
// transport keeps one code path.
#include <stddef.h>
#include <stdint.h>

// Powers the C6 up and brings ESP-Hosted up on the Tanmatsu's SDIO pins. Must
// run before anything touches Wi-Fi: the core latches its SDIO pin map on
// first init. Idempotent.
bool tanmatsuHostedBegin();

class TanmatsuLora {
public:
    int16_t reset();
    int16_t begin(float freq, float bw, uint8_t sf, uint8_t cr, uint8_t syncWord, int8_t power,
                  uint16_t preambleLength, float tcxoVoltage);

    int16_t setOutputPower(int8_t power);
    int16_t setRxBoostedGainMode(bool enabled, bool persist = true);
    // The C6 owns CRC, the RF switch and the PA current limit.
    int16_t setCRC(uint8_t) { return 0; }
    int16_t setDio2AsRfSwitch(bool) { return 0; }
    int16_t setCurrentLimit(float) { return 0; }
    // Called (from the ESP-Hosted task) for each received packet.
    void setDio1Action(void (*func)(void));

    int16_t standby();
    int16_t sleep() { return standby(); }
    int16_t startReceive(uint32_t = 0, uint32_t = 0, uint32_t = 0, size_t = 0);

    // The C6 acknowledges a packet once it is on the air, so the request runs
    // on a task of its own; txDone() turns true when it has returned.
    int16_t startTransmit(const uint8_t *data, size_t len);
    bool txDone() const;
    int16_t finishTransmit();

    // Received packets are queued here, so "a packet waits" is a level.
    bool rxPending() const;
    size_t getPacketLength(bool update = true);
    int16_t readData(uint8_t *data, size_t len);
    float getRSSI() const { return _lastRssi; }
    float getSNR() const { return _lastSnr; }

private:
    struct __attribute__((packed)) Config {
        uint32_t frequency;
        uint8_t sf;
        uint16_t bandwidth;
        uint8_t cr;
        uint8_t syncWord;
        uint16_t preamble;
        uint8_t power;
        uint8_t rampTime;
        bool crc;
        bool invertIq;
        bool ldro;
        bool rxBoost;
        bool useDcdc;
        bool afc;
    };

    int16_t pushConfig();
    int16_t setMode(uint32_t mode);
    uint32_t timeOnAirMs(size_t len) const;
    static void txTask(void *self);

    Config _cfg = {};
    float _bwKhz = 125.0f;
    uint32_t _mode = 0;
    bool _begun = false;
    float _lastRssi = 0.0f;
    float _lastSnr = 0.0f;
};
