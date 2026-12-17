#include "launcher_layout.h"

bool launcherHosted(const AppSlot *apps, size_t n, uint32_t runningAddress) {
    for (size_t i = 0; i < n; ++i) {
        const bool host = apps[i].subtype == 0x00 || apps[i].subtype == 0x20;
        if (host && apps[i].address != runningAddress) return true;
    }
    return false;
}
