#pragma once

#include <cstddef>
#include <cstdint>

// One app partition: its flash address and ESP-IDF subtype (0x00 factory,
// 0x10.. ota_N, 0x20 test).
struct AppSlot {
    uint32_t address;
    uint8_t subtype;
};

// True when bmorcelli's Launcher installed this firmware: Launcher keeps itself
// in a factory or test app and boots us from another slot. Our own table has
// neither, so a factory/test app that isn't the running one means Launcher.
bool launcherHosted(const AppSlot *apps, size_t n, uint32_t runningAddress);
