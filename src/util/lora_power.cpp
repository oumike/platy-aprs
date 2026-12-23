#include "lora_power.h"

int8_t loraChipDbm(int8_t configuredDbm, bool pager1w, bool highPower) {
    if (!pager1w) return configuredDbm;
    return highPower ? kPager1wChipHigh : kPager1wChipLow;
}

int8_t loraOutputDbm(int8_t chipDbm, bool pager1w) {
    return pager1w ? (int8_t)(chipDbm + kPager1wGainDb) : chipDbm;
}
