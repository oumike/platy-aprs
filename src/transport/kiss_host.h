#pragma once
#include <Arduino.h>
#include "transport.h"

// A KISS TNC reached through the host OS (HAS_KISS_HOST boards): Direwolf's
// or a network TNC's KISS TCP port, or a serial / USB TNC. Used when
// g_config.rfLink is KissTcp or KissSerial; it reconnects on its own with a
// backoff. Implemented in linux/platy/kiss_host_linux.cpp.

enum class KissHostState : uint8_t { Off, Waiting, Connecting, Connected };

struct KissHostStatus {
    KissHostState state = KissHostState::Off;
    String endpoint;    // "localhost:8001", "/dev/ttyUSB0 @ 9600"
    String lastError;
    uint32_t rxFrames = 0, txFrames = 0, rxDropped = 0;
    uint32_t nextAttemptInS = 0;
};

class KissHostTransport : public PacketTransport {
public:
    void begin();
    const char *name() const override { return "KISS"; }
    bool connected() const override;
    bool sendAx25(const uint8_t *data, size_t len) override;
    bool receive(RxFrame &out) override;
    // Re-reads g_config (rfLink and the kiss* fields) and reconnects.
    void reconfigure();
    void connectNow();   // skip the backoff
    KissHostStatus status();
};

extern KissHostTransport g_kissHost;

const char *kissHostStateName(KissHostState s);
