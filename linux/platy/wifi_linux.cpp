// SPDX-License-Identifier: GPL-3.0-or-later
// Wi-Fi on Linux belongs to NetworkManager: status comes from the system
// (the WiFi shim), there is no setup AP, and scans and connections go through
// nmcli on a worker thread so the UI never waits on it. The clock and time
// zone are the system's too.
#include "net/wifi_manager.h"

#include <WiFi.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>

#include "config/config.h"

namespace {
std::mutex s_lock;
std::vector<WifiNetwork> s_scan;
bool s_scanValid = false;
std::atomic<bool> s_scanRunning{false};
std::atomic<bool> s_connectRunning{false};
bool s_wasUp = false;

// nmcli -t escapes ':' and '\' inside fields with a backslash.
std::vector<std::string> splitTerse(const char *line) {
    std::vector<std::string> out(1);
    for (const char *c = line; *c && *c != '\n'; c++) {
        if (*c == '\\' && c[1]) {
            out.back() += *++c;
        } else if (*c == ':') {
            out.emplace_back();
        } else {
            out.back() += *c;
        }
    }
    return out;
}

// Single-quoted for /bin/sh.
std::string shQuote(const String &s) {
    std::string q = "'";
    for (const char *c = s.c_str(); *c; c++) {
        if (*c == '\'') q += "'\\''";
        else q += *c;
    }
    return q + "'";
}

void runScan() {
    std::vector<WifiNetwork> nets;
    if (FILE *p = popen("nmcli -t -f SSID,SIGNAL,SECURITY dev wifi list --rescan yes 2>/dev/null", "r")) {
        char line[512];
        while (fgets(line, sizeof line, p)) {
            const auto f = splitTerse(line);
            if (f.size() < 3 || f[0].empty()) continue;
            // nmcli SIGNAL is a percentage; map it onto a rough dBm scale.
            const int pct = atoi(f[1].c_str());
            WifiNetwork n{String(f[0].c_str()), (int8_t)(pct / 2 - 100), !f[2].empty() && f[2] != "--"};
            bool dup = false;
            for (auto &e : nets) {
                if (e.ssid == n.ssid) {
                    if (n.rssi > e.rssi) e = n;
                    dup = true;
                    break;
                }
            }
            if (!dup) nets.push_back(n);
        }
        pclose(p);
    }
    std::sort(nets.begin(), nets.end(), [](const WifiNetwork &a, const WifiNetwork &b) { return a.rssi > b.rssi; });
    std::lock_guard<std::mutex> g(s_lock);
    s_scan = std::move(nets);
    s_scanValid = true;
}
}  // namespace

const char *apReasonStr(ApReason r) {
    switch (r) {
        case ApReason::Setup: return "setup";
        case ApReason::Fallback: return "fallback";
        case ApReason::Manual: return "manual";
        default: return "none";
    }
}

void wifiBegin() {
    WiFi.mode(WIFI_STA);
    Serial.println("[wifi] managed by the system (NetworkManager)");
}

void wifiLoop() {
    const bool up = wifiStaConnected();
    if (up != s_wasUp) Serial.printf("[wifi] %s\n", up ? "network up" : "network down");
    s_wasUp = up;
}

void wifiApplyConfig() {}
bool wifiOpenSetupAp() { return false; }

void wifiSetEnabled(bool on) {
    g_config.wifiEnabled = on;
    configSave();
}

bool wifiStaConnected() { return WiFi.status() == WL_CONNECTED; }

WifiStatus wifiStatus() {
    WifiStatus s;
    s.enabled = true;
    s.apActive = false;
    s.apReason = ApReason::None;
    s.apClients = 0;
    s.staConnected = wifiStaConnected();
    s.staSsid = s.staConnected ? WiFi.SSID() : String();
    s.staConfigured = s.staConnected;
    s.staIp = s.staConnected ? WiFi.localIP().toString() : String();
    s.rssi = s.staConnected ? (int8_t)WiFi.RSSI() : 0;
    s.hostname = WiFi.getHostname();
    return s;
}

bool wifiScanStart() {
    if (s_scanRunning.exchange(true)) return true;
    std::thread([] {
        runScan();
        s_scanRunning = false;
    }).detach();
    return true;
}

bool wifiScanRunning() { return s_scanRunning; }

bool wifiScanResults(std::vector<WifiNetwork> &out) {
    std::lock_guard<std::mutex> g(s_lock);
    if (!s_scanValid) return false;
    out = s_scan;
    return true;
}

bool wifiConnectTo(const String &ssid, const String &password, String &err) {
    if (ssid.isEmpty() || ssid.length() > 32) {
        err = "Network name must be 1-32 characters";
        return false;
    }
    if (s_connectRunning.exchange(true)) {
        err = "Already connecting";
        return false;
    }
    // NetworkManager keeps the credentials; an empty password reuses a saved
    // connection of that name.
    std::string cmd = "nmcli dev wifi connect " + shQuote(ssid);
    if (password.length()) cmd += " password " + shQuote(password);
    cmd += " >/dev/null 2>&1";
    std::thread([cmd] {
        const int rc = system(cmd.c_str());
        Serial.printf("[wifi] nmcli connect %s\n", rc == 0 ? "ok" : "failed");
        s_connectRunning = false;
    }).detach();
    return true;
}
