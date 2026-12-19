// SPDX-License-Identifier: GPL-3.0-or-later
// BLE KISS TNC link over BlueZ (D-Bus), the Linux counterpart of
// src/transport/ble_kiss.cpp (NimBLE). Same behaviour: one worker owns the
// link, the main loop posts commands and reads status and frames.
//
// The worker runs its own GLib main context, so it neither needs nor disturbs
// the GTK app's main loop. Notifications arrive on a socket from
// AcquireNotify where BlueZ offers one, else as PropertiesChanged signals
// after StartNotify. Pairing, when the TNC asks for it, is BlueZ's: the
// desktop's agent, or just-works.
#include "transport/ble_kiss.h"

#include <gio/gio.h>
#include <gio/gunixfdlist.h>
#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

#include "config/config.h"
#include "kiss/kiss.h"

BleKissTransport g_ble;

namespace {

constexpr uint32_t kBackoffMinS = 5;
constexpr uint32_t kBackoffMaxS = 120;
constexpr int kCallTimeoutMs = 20000;
constexpr size_t kRxQueueMax = 12;
constexpr size_t kTxQueueMax = 6;

enum : uint32_t {
    CMD_SCAN = 1 << 0,
    CMD_RECONFIGURE = 1 << 1,
    CMD_CONNECT = 1 << 2,
    CMD_DISCONNECT = 1 << 3,
    CMD_FORGET = 1 << 4,
};

std::mutex s_mtx;   // guards everything shared with the main loop
std::deque<RxFrame> s_rxQ, s_txQ;
std::atomic<uint32_t> s_cmds{0};
uint32_t s_scanSeconds = 8;
BleStatus s_status{BleState::Off, false, "", "", "", 0, 0, 0, 0};
std::vector<BleScanResult> s_results;
std::vector<BleBond> s_bonds;
String s_forgetAddr;
uint8_t s_forgetAddrType = 0;
bool s_started = false;

struct TncConfig {
    String addr, name, svc, wr, nt;
    uint8_t addrType = 0;
    bool autoConnect = false, rfLink = false;
} s_published;

// Worker-private state.
GDBusConnection *s_bus;
GMainContext *s_ctx;
std::string s_adapter;   // "/org/bluez/hci0"
std::string s_devPath, s_wrPath, s_ntPath;
bool s_writeNoRsp;
uint16_t s_mtu = 23;
int s_notifyFd = -1;
guint s_notifySub;
bool s_linked;
bool s_wantConnected;
uint32_t s_backoffS = kBackoffMinS;
uint32_t s_nextAttemptMs;
uint32_t s_nextLinkCheckMs;
uint32_t s_scanEndMs;
bool s_scanning;
bool s_rxSeen;
TncConfig s_cfg;

String lower(String s) {
    s.trim();
    s.toLowerCase();
    return s;
}

std::string upper(const String &s) {
    std::string r = s.c_str();
    for (auto &c : r) c = (char)toupper((unsigned char)c);
    return r;
}

kiss::Decoder s_decoder([](uint8_t, uint8_t cmd, const uint8_t *data, size_t len) {
    const char *why = cmd != kiss::CMD_DATA        ? "not a data frame"
                      : len < 16                    ? "too short"
                      : len > sizeof(RxFrame::data) ? "too long"
                                                    : nullptr;
    std::lock_guard<std::mutex> g(s_mtx);
    if (!why && s_rxQ.size() < kRxQueueMax) {
        RxFrame f;
        f.len = len;
        memcpy(f.data, data, len);
        s_rxQ.push_back(f);
        s_status.rxFrames++;
        return;
    }
    if (!why) why = "receive queue full";
    s_status.rxDropped++;
    Serial.printf("[ble] rx KISS frame dropped, %s (type %u, %u bytes)\n", why, cmd, (unsigned)len);
});

void onData(const uint8_t *d, size_t n) {
    {
        std::lock_guard<std::mutex> g(s_mtx);
        s_status.rxBytes += n;
    }
    if (!s_rxSeen) {
        s_rxSeen = true;
        char hex[3 * 8 + 1] = "";
        for (size_t i = 0; i < n && i < 8; i++) snprintf(hex + 3 * i, 4, " %02x", d[i]);
        Serial.printf("[ble] first data from TNC since connect: %u bytes:%s%s\n", (unsigned)n, hex,
                      n > 8 ? " ..." : "");
    }
    s_decoder.feed(d, n);
}

void setState(BleState st, const String &err = String()) {
    std::lock_guard<std::mutex> g(s_mtx);
    s_status.state = st;
    if (err.length() || st == BleState::Connected) s_status.lastError = err;
}

// ---- D-Bus helpers --------------------------------------------------------

GVariant *call(const std::string &path, const char *iface, const char *method, GVariant *args,
               const GVariantType *reply, String *err = nullptr, int timeoutMs = kCallTimeoutMs) {
    GError *e = nullptr;
    GVariant *r = g_dbus_connection_call_sync(s_bus, "org.bluez", path.c_str(), iface, method, args, reply,
                                              G_DBUS_CALL_FLAGS_NONE, timeoutMs, nullptr, &e);
    if (!r) {
        if (err) {
            // "GDBus.Error:org.bluez.Error.Failed: le-connection-abort-by-local" -> the message.
            gchar *remote = g_dbus_error_get_remote_error(e);
            g_dbus_error_strip_remote_error(e);
            *err = String(e->message);
            if (remote && !*e->message) *err = remote;
            g_free(remote);
        }
        g_error_free(e);
    }
    return r;
}

GVariant *getProp(const std::string &path, const char *iface, const char *prop) {
    GVariant *r = call(path, "org.freedesktop.DBus.Properties", "Get", g_variant_new("(ss)", iface, prop),
                       G_VARIANT_TYPE("(v)"), nullptr, 5000);
    if (!r) return nullptr;
    GVariant *v;
    g_variant_get(r, "(v)", &v);
    g_variant_unref(r);
    return v;
}

bool getBoolProp(const std::string &path, const char *iface, const char *prop) {
    GVariant *v = getProp(path, iface, prop);
    if (!v) return false;
    const bool b = g_variant_is_of_type(v, G_VARIANT_TYPE_BOOLEAN) && g_variant_get_boolean(v);
    g_variant_unref(v);
    return b;
}

// Every object BlueZ knows: a{oa{sa{sv}}}. Callers unref.
GVariant *managedObjects() {
    GVariant *r = call("/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects", nullptr,
                       G_VARIANT_TYPE("(a{oa{sa{sv}}})"), nullptr, 5000);
    if (!r) return nullptr;
    GVariant *objs = g_variant_get_child_value(r, 0);
    g_variant_unref(r);
    return objs;
}

std::string lookupStr(GVariant *props, const char *key) {
    const char *s = nullptr;
    if (g_variant_lookup(props, key, "&s", &s) && s) return s;
    return std::string();
}

bool findAdapter() {
    GVariant *objs = managedObjects();
    if (!objs) return false;
    GVariantIter it;
    const char *path;
    GVariant *ifaces;
    g_variant_iter_init(&it, objs);
    while (g_variant_iter_next(&it, "{&o@a{sa{sv}}}", &path, &ifaces)) {
        GVariant *a = g_variant_lookup_value(ifaces, "org.bluez.Adapter1", nullptr);
        if (a) {
            if (s_adapter.empty()) s_adapter = path;
            g_variant_unref(a);
        }
        g_variant_unref(ifaces);
    }
    g_variant_unref(objs);
    if (s_adapter.empty()) return false;
    if (!getBoolProp(s_adapter, "org.bluez.Adapter1", "Powered")) {
        GVariant *r = call(s_adapter, "org.freedesktop.DBus.Properties", "Set",
                           g_variant_new("(ssv)", "org.bluez.Adapter1", "Powered", g_variant_new_boolean(TRUE)),
                           nullptr);
        if (r) g_variant_unref(r);
    }
    return true;
}

std::string devicePath(const String &addr) {
    std::string p = s_adapter + "/dev_" + upper(addr);
    std::replace(p.begin(), p.end(), ':', '_');
    return p;
}

// Rebuilds the scan list and the bond list from BlueZ's objects.
void refreshDevices(bool scanList) {
    GVariant *objs = managedObjects();
    if (!objs) return;
    std::vector<BleScanResult> results;
    std::vector<BleBond> bonds;
    const std::string svc = lower(s_cfg.svc).c_str();
    GVariantIter it;
    const char *path;
    GVariant *ifaces;
    g_variant_iter_init(&it, objs);
    while (g_variant_iter_next(&it, "{&o@a{sa{sv}}}", &path, &ifaces)) {
        GVariant *d = g_variant_lookup_value(ifaces, "org.bluez.Device1", G_VARIANT_TYPE("a{sv}"));
        if (d && strncmp(path, s_adapter.c_str(), s_adapter.size()) == 0) {
            const String addr = lower(String(lookupStr(d, "Address").c_str()));
            const uint8_t type = lookupStr(d, "AddressType") == "random" ? 1 : 0;
            gboolean paired = FALSE, bonded = FALSE;
            g_variant_lookup(d, "Paired", "b", &paired);
            g_variant_lookup(d, "Bonded", "b", &bonded);
            if (paired || bonded) bonds.push_back({addr, type});
            gint16 rssi = 0;
            const std::string name = lookupStr(d, "Name");
            // Only devices seen in this scan carry an RSSI; unnamed ones are not useful.
            if (scanList && g_variant_lookup(d, "RSSI", "n", &rssi) && !name.empty()) {
                BleScanResult r{addr, type, String(name.c_str()), (int8_t)rssi, false};
                const gchar **uuids = nullptr;
                if (!svc.empty() && g_variant_lookup(d, "UUIDs", "^a&s", &uuids) && uuids) {
                    for (const gchar **u = uuids; *u; u++)
                        if (g_ascii_strcasecmp(*u, svc.c_str()) == 0) r.kissService = true;
                    g_free(uuids);
                }
                if (results.size() < 32) results.push_back(r);
            }
        }
        if (d) g_variant_unref(d);
        g_variant_unref(ifaces);
    }
    g_variant_unref(objs);
    std::lock_guard<std::mutex> g(s_mtx);
    if (scanList) s_results = std::move(results);
    s_bonds = std::move(bonds);
}

bool startDiscovery() {
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&b, "{sv}", "Transport", g_variant_new_string("le"));
    g_variant_builder_add(&b, "{sv}", "DuplicateData", g_variant_new_boolean(FALSE));
    GVariant *r = call(s_adapter, "org.bluez.Adapter1", "SetDiscoveryFilter", g_variant_new("(a{sv})", &b), nullptr);
    if (r) g_variant_unref(r);
    String err;
    r = call(s_adapter, "org.bluez.Adapter1", "StartDiscovery", nullptr, nullptr, &err);
    if (r) g_variant_unref(r);
    // InProgress: someone else (the desktop) is already scanning; that serves.
    return r || err.indexOf("progress") >= 0;
}

void stopDiscovery() {
    GVariant *r = call(s_adapter, "org.bluez.Adapter1", "StopDiscovery", nullptr, nullptr);
    if (r) g_variant_unref(r);
}

// ---- The link -------------------------------------------------------------

bool linkUp() { return s_linked; }

void closeNotify() {
    if (s_notifyFd >= 0) {
        close(s_notifyFd);
        s_notifyFd = -1;
    }
    if (s_notifySub) {
        g_dbus_connection_signal_unsubscribe(s_bus, s_notifySub);
        s_notifySub = 0;
    }
}

void dropLink() {
    closeNotify();
    s_linked = false;
    if (!s_devPath.empty()) {
        GVariant *r = call(s_devPath, "org.bluez.Device1", "Disconnect", nullptr, nullptr);
        if (r) g_variant_unref(r);
    }
}

void scheduleRetry(const String &err) {
    s_nextAttemptMs = millis() + s_backoffS * 1000;
    s_backoffS = std::min(s_backoffS * 2, kBackoffMaxS);
    setState(BleState::Waiting, err);
    Serial.printf("[ble] %s; retry in %lus\n", err.c_str(), (unsigned long)(s_nextAttemptMs - millis()) / 1000);
}

void onValueChanged(GDBusConnection *, const gchar *, const gchar *, const gchar *, const gchar *,
                    GVariant *params, gpointer) {
    const char *iface;
    GVariant *changed;
    g_variant_get(params, "(&s@a{sv}@as)", &iface, &changed, nullptr);
    if (strcmp(iface, "org.bluez.GattCharacteristic1") == 0) {
        GVariant *v = g_variant_lookup_value(changed, "Value", G_VARIANT_TYPE_BYTESTRING);
        if (v) {
            gsize n = 0;
            const uint8_t *d = (const uint8_t *)g_variant_get_fixed_array(v, &n, 1);
            if (n) onData(d, n);
            g_variant_unref(v);
        }
    }
    g_variant_unref(changed);
}

// Finds the KISS characteristics under the device; false if absent.
bool findCharacteristics(bool &canNotify, bool &canWrite, bool &canWriteNoRsp) {
    GVariant *objs = managedObjects();
    if (!objs) return false;
    const std::string svcWant = lower(s_cfg.svc).c_str(), wrWant = lower(s_cfg.wr).c_str(),
                      ntWant = lower(s_cfg.nt).c_str();
    std::string svcPath;
    s_wrPath.clear();
    s_ntPath.clear();
    // Services first, then characteristics under the matching service.
    for (int pass = 0; pass < 2; pass++) {
        GVariantIter it;
        const char *path;
        GVariant *ifaces;
        g_variant_iter_init(&it, objs);
        while (g_variant_iter_next(&it, "{&o@a{sa{sv}}}", &path, &ifaces)) {
            const char *want = pass == 0 ? "org.bluez.GattService1" : "org.bluez.GattCharacteristic1";
            GVariant *p = g_variant_lookup_value(ifaces, want, G_VARIANT_TYPE("a{sv}"));
            const std::string ps = path;
            if (p && pass == 0 && ps.rfind(s_devPath + "/", 0) == 0 &&
                g_ascii_strcasecmp(lookupStr(p, "UUID").c_str(), svcWant.c_str()) == 0) {
                svcPath = ps;
            } else if (p && pass == 1 && !svcPath.empty() && ps.rfind(svcPath + "/", 0) == 0) {
                const std::string uuid = lookupStr(p, "UUID");
                const gchar **flags = nullptr;
                bool notify = false, write = false, writeNoRsp = false;
                if (g_variant_lookup(p, "Flags", "^a&s", &flags) && flags) {
                    for (const gchar **f = flags; *f; f++) {
                        if (!strcmp(*f, "notify") || !strcmp(*f, "indicate")) notify = true;
                        if (!strcmp(*f, "write")) write = true;
                        if (!strcmp(*f, "write-without-response")) writeNoRsp = true;
                    }
                    g_free(flags);
                }
                if (g_ascii_strcasecmp(uuid.c_str(), wrWant.c_str()) == 0) {
                    s_wrPath = ps;
                    canWrite = write;
                    canWriteNoRsp = writeNoRsp;
                }
                if (g_ascii_strcasecmp(uuid.c_str(), ntWant.c_str()) == 0) {
                    s_ntPath = ps;
                    canNotify = notify;
                }
            }
            if (p) g_variant_unref(p);
            g_variant_unref(ifaces);
        }
    }
    g_variant_unref(objs);
    return !svcPath.empty() && !s_wrPath.empty() && !s_ntPath.empty();
}

bool subscribe() {
    // AcquireNotify: a socket carrying each notification as one datagram.
    GUnixFDList *outFds = nullptr;
    GError *e = nullptr;
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    GVariant *r = g_dbus_connection_call_with_unix_fd_list_sync(
        s_bus, "org.bluez", s_ntPath.c_str(), "org.bluez.GattCharacteristic1", "AcquireNotify",
        g_variant_new("(a{sv})", &b), G_VARIANT_TYPE("(hq)"), G_DBUS_CALL_FLAGS_NONE, 5000, nullptr, &outFds,
        nullptr, &e);
    if (r) {
        gint32 idx;
        guint16 mtu;
        g_variant_get(r, "(hq)", &idx, &mtu);
        g_variant_unref(r);
        s_notifyFd = outFds ? g_unix_fd_list_get(outFds, idx, nullptr) : -1;
        if (outFds) g_object_unref(outFds);
        if (s_notifyFd >= 0) {
            s_mtu = mtu;
            Serial.printf("[ble] notifications via AcquireNotify, MTU %u\n", mtu);
            return true;
        }
    } else {
        Serial.printf("[ble] AcquireNotify unavailable (%s); using StartNotify\n", e->message);
        g_error_free(e);
    }
    // Indications, or an older BlueZ: Value changes as PropertiesChanged signals.
    s_notifySub = g_dbus_connection_signal_subscribe(s_bus, "org.bluez", "org.freedesktop.DBus.Properties",
                                                     "PropertiesChanged", s_ntPath.c_str(), nullptr,
                                                     G_DBUS_SIGNAL_FLAGS_NONE, onValueChanged, nullptr, nullptr);
    String err;
    r = call(s_ntPath, "org.bluez.GattCharacteristic1", "StartNotify", nullptr, nullptr, &err);
    if (!r) {
        Serial.printf("[ble] StartNotify failed: %s\n", err.c_str());
        return false;
    }
    g_variant_unref(r);
    return true;
}

// Radios such as the VR-N7600 accept a central they don't know only while in
// pairing mode, so bond on the first connection: later reconnects then work
// without it. A failed bond (TNC without pairing) leaves the link as it was.
void bondIfNeeded() {
    if (!getBoolProp(s_devPath, "org.bluez.Device1", "Paired")) {
        String err;
        GVariant *r = call(s_devPath, "org.bluez.Device1", "Pair", nullptr, nullptr, &err, 30000);
        if (r) g_variant_unref(r);
        Serial.printf("[ble] pairing %s%s\n", r ? "ok" : "failed: ", r ? "" : err.c_str());
        if (!r) return;
    }
    GVariant *r = call(s_devPath, "org.freedesktop.DBus.Properties", "Set",
                       g_variant_new("(ssv)", "org.bluez.Device1", "Trusted", g_variant_new_boolean(TRUE)), nullptr);
    if (r) g_variant_unref(r);
}

void tryConnect() {
    setState(BleState::Connecting);
    Serial.printf("[ble] connecting to %s (%s type %u)\n", s_cfg.name.c_str(), s_cfg.addr.c_str(), s_cfg.addrType);
    s_devPath = devicePath(s_cfg.addr);
    // BlueZ connects only to devices it has seen: discover until it appears.
    GVariant *known = getProp(s_devPath, "org.bluez.Device1", "Address");
    if (known) {
        g_variant_unref(known);
    } else {
        startDiscovery();
        const uint32_t until = millis() + 10000;
        while (!known && (int32_t)(millis() - until) < 0) {
            g_main_context_iteration(s_ctx, FALSE);
            delay(250);
            known = getProp(s_devPath, "org.bluez.Device1", "Address");
        }
        stopDiscovery();
        if (!known) {
            scheduleRetry("TNC not found");
            return;
        }
        g_variant_unref(known);
    }
    // KISS runs over GATT, so the link must be LE. Radios such as the VR-N7600
    // advertise without the "BR/EDR not supported" flag, so BlueZ treats them as
    // dual-mode and tries a classic link first, which the radio refuses
    // (br-connection-refused). PreferredBearer (BlueZ 5.80+) only exists when
    // bluetoothd runs with Experimental = true in /etc/bluetooth/main.conf.
    String err;
    GVariant *r = call(s_devPath, "org.freedesktop.DBus.Properties", "Set",
                       g_variant_new("(ssv)", "org.bluez.Device1", "PreferredBearer", g_variant_new_string("le")),
                       nullptr, &err);
    if (r) g_variant_unref(r);
    const bool preferLe = r != nullptr;
    r = call(s_devPath, "org.bluez.Device1", "Connect", nullptr, nullptr, &err);
    if (!r) {
        String why = "connect failed (" + err + ")";
        if (err.startsWith("br-") && !preferLe) why += "; classic BT tried, see USAGE.md";
        scheduleRetry(why);
        return;
    }
    g_variant_unref(r);
    const uint32_t until = millis() + 10000;
    while (!getBoolProp(s_devPath, "org.bluez.Device1", "ServicesResolved")) {
        if ((int32_t)(millis() - until) >= 0) {
            dropLink();
            scheduleRetry("services not resolved");
            return;
        }
        delay(100);
    }
    bondIfNeeded();
    bool canNotify = false, canWrite = false, canWriteNoRsp = false;
    if (!findCharacteristics(canNotify, canWrite, canWriteNoRsp)) {
        dropLink();
        scheduleRetry(s_wrPath.empty() && s_ntPath.empty() ? "KISS service not found"
                                                            : "KISS characteristics not found");
        return;
    }
    s_decoder.reset();
    s_rxSeen = false;
    s_mtu = 23;
    Serial.printf("[ble] notify char: notify/indicate=%d\n", canNotify);
    if (!subscribe()) {
        dropLink();
        scheduleRetry("subscribe failed");
        return;
    }
    // Prefer write-without-response, as Mobilinkd's own app does: the VR-N7600
    // doesn't answer acknowledged writes, and the stalled ATT request drops the link.
    s_writeNoRsp = canWriteNoRsp || !canWrite;
    Serial.printf("[ble] write char props: write=%d noRsp=%d -> %s\n", canWrite, canWriteNoRsp,
                  s_writeNoRsp ? "no-response" : "with-response");
    s_linked = true;
    s_backoffS = kBackoffMinS;
    s_nextLinkCheckMs = millis() + 1000;
    {
        std::lock_guard<std::mutex> g(s_mtx);
        s_status.mtu = s_mtu;
    }
    setState(BleState::Connected);
    Serial.printf("[ble] connected, MTU %u\n", s_mtu);
}

bool writeChunk(const uint8_t *d, size_t n) {
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&b, "{sv}", "type", g_variant_new_string(s_writeNoRsp ? "command" : "request"));
    GVariant *bytes = g_variant_new_fixed_array(G_VARIANT_TYPE_BYTE, d, n, 1);
    String err;
    GVariant *r = call(s_wrPath, "org.bluez.GattCharacteristic1", "WriteValue",
                       g_variant_new("(@aya{sv})", bytes, &b), nullptr, &err, 5000);
    if (!r) {
        Serial.printf("[ble] write failed: %s\n", err.c_str());
        return false;
    }
    g_variant_unref(r);
    return true;
}

void sendPending() {
    for (;;) {
        RxFrame f;
        {
            std::lock_guard<std::mutex> g(s_mtx);
            if (s_txQ.empty()) return;
            f = s_txQ.front();
            s_txQ.pop_front();
        }
        if (!linkUp()) {
            Serial.printf("[ble] tx %u bytes dropped: link down\n", (unsigned)f.len);
            continue;
        }
        auto enc = kiss::encodeData(f.data, f.len, 0);
        const size_t chunk = std::max<int>(20, (int)s_mtu - 3);
        bool ok = true;
        for (size_t off = 0; ok && off < enc.size(); off += chunk)
            ok = writeChunk(enc.data() + off, std::min(chunk, enc.size() - off));
        if (ok) {
            std::lock_guard<std::mutex> g(s_mtx);
            s_status.txFrames++;
        }
        Serial.printf("[ble] tx %u bytes %s\n", (unsigned)enc.size(), ok ? "ok" : "FAILED");
    }
}

void readNotifyFd() {
    if (s_notifyFd < 0) return;
    for (;;) {
        pollfd p{s_notifyFd, POLLIN, 0};
        if (poll(&p, 1, 0) <= 0) return;
        if (p.revents & (POLLHUP | POLLERR)) {
            closeNotify();   // the link check below sees the drop
            return;
        }
        uint8_t buf[600];
        const ssize_t n = read(s_notifyFd, buf, sizeof buf);
        if (n <= 0) {
            closeNotify();
            return;
        }
        onData(buf, (size_t)n);
    }
}

void loadConfig() {
    std::lock_guard<std::mutex> g(s_mtx);
    s_cfg = s_published;
    s_cfg.addr = lower(s_cfg.addr);
    s_status.peerAddress = s_cfg.addr;
    s_status.peerName = s_cfg.name;
}

void worker() {
    s_ctx = g_main_context_new();
    g_main_context_push_thread_default(s_ctx);
    GError *e = nullptr;
    s_bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, nullptr, &e);
    if (!s_bus || !findAdapter()) {
        Serial.printf("[ble] no Bluetooth adapter (%s)\n", e ? e->message : "BlueZ not running?");
        if (e) g_error_free(e);
        setState(BleState::Off, "no Bluetooth adapter");
        return;
    }
    Serial.printf("[ble] BlueZ adapter %s\n", s_adapter.c_str());
    loadConfig();
    s_wantConnected = s_cfg.autoConnect && s_cfg.addr.length() && s_cfg.rfLink;
    s_nextAttemptMs = millis() + 1000;
    setState(s_cfg.addr.length() ? (s_wantConnected ? BleState::Waiting : BleState::Idle) : BleState::Off);
    refreshDevices(false);

    uint32_t nextScanRefreshMs = 0;
    for (;;) {
        const uint32_t cmds = s_cmds.exchange(0);

        if (cmds & (CMD_RECONFIGURE | CMD_DISCONNECT | CMD_CONNECT)) {
            const String prevAddr = s_cfg.addr;
            const String prevSvc = s_cfg.svc + s_cfg.wr + s_cfg.nt;
            loadConfig();
            if (cmds & CMD_DISCONNECT) s_wantConnected = false;
            else if (cmds & CMD_CONNECT) s_wantConnected = s_cfg.addr.length() > 0;
            else s_wantConnected = s_cfg.addr.length() && (s_cfg.autoConnect || linkUp());
            if (!s_cfg.rfLink) s_wantConnected = false;

            const bool targetChanged = prevAddr != s_cfg.addr || prevSvc != s_cfg.svc + s_cfg.wr + s_cfg.nt;
            if (linkUp() && (!s_wantConnected || targetChanged)) dropLink();
            if (!linkUp()) {
                s_backoffS = kBackoffMinS;
                s_nextAttemptMs = millis();
                setState(s_cfg.addr.length() ? (s_wantConnected ? BleState::Waiting : BleState::Idle)
                                             : BleState::Off);
            }
        }

        if (cmds & CMD_FORGET) {
            String addr;
            {
                std::lock_guard<std::mutex> g(s_mtx);
                addr = lower(s_forgetAddr);
            }
            const bool hitsLink = linkUp() && (!addr.length() || addr == s_cfg.addr);
            if (hitsLink) dropLink();
            refreshDevices(false);
            std::vector<BleBond> bonds;
            {
                std::lock_guard<std::mutex> g(s_mtx);
                bonds = s_bonds;
            }
            bool ok = true;
            for (const auto &b : bonds) {
                if (addr.length() && b.address != addr) continue;
                GVariant *r = call(s_adapter, "org.bluez.Adapter1", "RemoveDevice",
                                   g_variant_new("(o)", devicePath(b.address).c_str()), nullptr);
                if (r) g_variant_unref(r);
                else ok = false;
            }
            Serial.printf("[ble] forget bond %s: %s\n", addr.length() ? addr.c_str() : "(all)", ok ? "ok" : "failed");
            refreshDevices(false);
            if (hitsLink) {
                s_backoffS = kBackoffMinS;
                s_nextAttemptMs = millis() + 1000;
                setState(s_wantConnected ? BleState::Waiting : BleState::Idle);
            }
        }

        if (cmds & CMD_SCAN) {
            {
                std::lock_guard<std::mutex> g(s_mtx);
                s_results.clear();
                s_status.scanning = true;
            }
            s_scanning = startDiscovery();
            s_scanEndMs = millis() + s_scanSeconds * 1000;
            if (!s_scanning) {
                std::lock_guard<std::mutex> g(s_mtx);
                s_status.scanning = false;
            }
        }
        if (s_scanning && (int32_t)(millis() - nextScanRefreshMs) >= 0) {
            nextScanRefreshMs = millis() + 1000;
            refreshDevices(true);
            if ((int32_t)(millis() - s_scanEndMs) >= 0) {
                stopDiscovery();
                s_scanning = false;
                std::lock_guard<std::mutex> g(s_mtx);
                s_status.scanning = false;
            }
        }

        g_main_context_iteration(s_ctx, FALSE);
        readNotifyFd();

        // Detect link loss.
        if (s_linked && (int32_t)(millis() - s_nextLinkCheckMs) >= 0) {
            s_nextLinkCheckMs = millis() + 1000;
            if (!getBoolProp(s_devPath, "org.bluez.Device1", "Connected")) {
                closeNotify();
                s_linked = false;
                Serial.println("[ble] disconnected");
                if (s_wantConnected && s_cfg.autoConnect) scheduleRetry("link lost");
                else {
                    s_wantConnected = false;
                    setState(BleState::Idle);
                }
            }
        }

        if (!linkUp() && s_wantConnected && !s_scanning && (int32_t)(millis() - s_nextAttemptMs) >= 0) {
            tryConnect();
            refreshDevices(false);
        }

        sendPending();
        {
            std::lock_guard<std::mutex> g(s_mtx);
            s_status.nextAttemptInS = s_status.state == BleState::Waiting && (int32_t)(s_nextAttemptMs - millis()) > 0
                                          ? (s_nextAttemptMs - millis()) / 1000
                                          : 0;
        }
        delay(20);
    }
}

void publishConfig() {
    TncConfig c{g_config.tncAddress,     g_config.tncName,       g_config.tncServiceUuid,
                g_config.tncWriteUuid,   g_config.tncNotifyUuid, g_config.tncAddressType,
                g_config.tncAutoConnect, g_config.rfLink == RfLink::Ble};
    std::lock_guard<std::mutex> g(s_mtx);
    s_published = c;
}

void post(uint32_t cmd) { s_cmds |= cmd; }

}  // namespace

const char *bleStateName(BleState s) {
    switch (s) {
        case BleState::Off: return "not configured";
        case BleState::Idle: return "disconnected";
        case BleState::Waiting: return "waiting";
        case BleState::Connecting: return "connecting";
        case BleState::Connected: return "connected";
    }
    return "?";
}

void BleKissTransport::begin() {
    if (s_started) return;
    s_started = true;
    publishConfig();
    std::thread(worker).detach();
}

bool BleKissTransport::connected() const {
    std::lock_guard<std::mutex> g(s_mtx);
    return s_status.state == BleState::Connected;
}

bool BleKissTransport::sendAx25(const uint8_t *data, size_t len) {
    if (!connected() || len > sizeof(RxFrame::data)) return false;
    RxFrame f;
    f.len = len;
    memcpy(f.data, data, len);
    std::lock_guard<std::mutex> g(s_mtx);
    if (s_txQ.size() >= kTxQueueMax) return false;
    s_txQ.push_back(f);
    return true;
}

bool BleKissTransport::receive(RxFrame &out) {
    std::lock_guard<std::mutex> g(s_mtx);
    if (s_rxQ.empty()) return false;
    out = s_rxQ.front();
    s_rxQ.pop_front();
    return true;
}

void BleKissTransport::startScan(uint32_t seconds) {
    s_scanSeconds = constrain(seconds, 2u, 30u);
    {
        std::lock_guard<std::mutex> g(s_mtx);
        s_status.scanning = true;
    }
    post(CMD_SCAN);
}

std::vector<BleScanResult> BleKissTransport::scanResults() {
    std::vector<BleScanResult> r;
    {
        std::lock_guard<std::mutex> g(s_mtx);
        r = s_results;
    }
    std::sort(r.begin(), r.end(), [](const BleScanResult &a, const BleScanResult &b) {
        if (a.kissService != b.kissService) return a.kissService;
        return a.rssi > b.rssi;
    });
    return r;
}

void BleKissTransport::reconfigure() {
    publishConfig();
    post(CMD_RECONFIGURE);
}

void BleKissTransport::connectNow() {
    publishConfig();
    post(CMD_CONNECT);
}

void BleKissTransport::disconnect() {
    publishConfig();
    post(CMD_DISCONNECT);
}

std::vector<BleBond> BleKissTransport::bonds() {
    std::lock_guard<std::mutex> g(s_mtx);
    return s_bonds;
}

void BleKissTransport::forgetBond(const String &address, uint8_t addressType) {
    {
        std::lock_guard<std::mutex> g(s_mtx);
        s_forgetAddr = address;
        s_forgetAddrType = addressType;
    }
    post(CMD_FORGET);
}

BleStatus BleKissTransport::status() {
    std::lock_guard<std::mutex> g(s_mtx);
    return s_status;
}
