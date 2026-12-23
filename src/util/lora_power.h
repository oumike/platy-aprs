#pragma once
#include <cstdint>

// LoRa TX power on the Mesh Deck's LoRa Pager 1W (E22-900M30S): an external PA
// after the SX1262, so the 1W has a High power switch instead of a dBm setting.
// Everything else transmits the configured chip power.
constexpr int8_t kPager1wGainDb = 8;     // datasheet figure, not yet measured
constexpr int8_t kPager1wChipLow = 14;   // about 22 dBm out, the standard Pager's level
constexpr int8_t kPager1wChipHigh = 22;  // about 30 dBm (1 W) out

int8_t loraChipDbm(int8_t configuredDbm, bool pager1w, bool highPower);
int8_t loraOutputDbm(int8_t chipDbm, bool pager1w);
