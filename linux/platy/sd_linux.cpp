// SPDX-License-Identifier: GPL-3.0-or-later
// The "SD card" on Linux: a directory beside the config (<data dir>/sd), so
// logs, backups and map tiles land on the system disk.
#include "hal/sd_card.h"

#include <sys/statvfs.h>

#include "czero_paths.h"

namespace {
fs::FS s_sd("sd");
bool s_mounted = false;

bool statfs(uint64_t &total, uint64_t &avail) {
    struct statvfs v;
    if (statvfs(s_sd.root().c_str(), &v) != 0) return false;
    total = (uint64_t)v.f_blocks * v.f_frsize;
    avail = (uint64_t)v.f_bavail * v.f_frsize;
    return true;
}
}  // namespace

bool sdBegin() {
    s_mounted = !s_sd.root().empty();
    if (s_mounted) Serial.printf("[sd] storage in %s\n", s_sd.root().c_str());
    return s_mounted;
}
void sdLoop() {}
bool sdHasSlot() { return true; }
bool sdMounted() { return s_mounted; }
bool sdRemount() { return s_mounted || sdBegin(); }
uint32_t sdMountCount() { return s_mounted ? 1 : 0; }

uint64_t sdTotalBytes() {
    uint64_t t, a;
    return statfs(t, a) ? t : 0;
}
uint64_t sdUsedBytes() {
    uint64_t t, a;
    return statfs(t, a) ? t - a : 0;
}

String sdStatusText() {
    uint64_t total, avail;
    if (!s_mounted || !statfs(total, avail)) return "storage unavailable";
    char buf[48];
    snprintf(buf, sizeof(buf), "%.1f GB disk, %u%% used", total / (1024.0 * 1024.0 * 1024.0),
             total ? (unsigned)((total - avail) * 100 / total) : 0u);
    return buf;
}

fs::FS &sdFs() { return s_sd; }

bool sdMakeDirs(const char *path) {
    return s_mounted && czeroMkdirs(s_sd.hostPath(path));
}
