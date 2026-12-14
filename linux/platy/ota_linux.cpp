// SPDX-License-Identifier: GPL-3.0-or-later
// OTA on the CardputerZero: updates come as .deb packages from the
// CardputerZero app store (or apt), never over the air from the app itself.
#include "services/ota.h"

void otaBegin() {}
void otaLoop() {}

OtaStatus otaStatus() {
    OtaStatus s;
    s.state = OtaState::Idle;
    s.layoutOk = false;
    s.error = "Updates come from the CardputerZero app store";
    return s;
}

const char *otaStateName(OtaState s) {
    switch (s) {
        case OtaState::Idle: return "idle";
        case OtaState::Checking: return "checking";
        case OtaState::UpToDate: return "up-to-date";
        case OtaState::Available: return "available";
        case OtaState::Installing: return "installing";
        case OtaState::Done: return "done";
        case OtaState::Failed: return "failed";
    }
    return "?";
}

bool otaStartCheck() { return false; }
bool otaStartInstall() { return false; }
const char *otaAssetSlug() { return "cardputer-zero"; }
