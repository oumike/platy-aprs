#include "config.h"
#include "aprs/passcode.h"
#include <LittleFS.h>
#include "services/launcher.h"
#if !PLATY_LINUX
#include <Preferences.h>
#endif
#include <sys/stat.h>
#include <limits>
#include <memory>
#include <type_traits>

AppConfig g_config;

const char *alertSoundKey(AlertSound s) {
    switch (s) {
        case AlertSound::Chirpy: return "chirpy";
        case AlertSound::Bass: return "bass";
        case AlertSound::Off: return "off";
        default: return "default";
    }
}

const char *orientationKey(Orientation o) {
    static const char *const k[] = {"landscape", "landscape180", "portrait", "portrait180"};
    return k[(uint8_t)o & 3];
}

const char *orientationLabel(Orientation o) {
    static const char *const k[] = {"Landscape", "Landscape 180", "Portrait", "Portrait 180"};
    return k[(uint8_t)o & 3];
}

const char *textSizeKey(TextSize t) {
    static const char *const k[] = {"small", "medium", "large", "xlarge"};
    return k[(uint8_t)t & 3];
}

const char *textSizeLabel(TextSize t) {
    static const char *const k[] = {"Small", "Medium", "Large", "X-Large"};
    return k[(uint8_t)t & 3];
}

const char *ledColorKey(LedColor c) {
    static const char *const kKeys[kLedColorCount] = {"off", "red", "green", "blue",
                                                       "yellow", "cyan", "magenta", "white"};
    return (uint8_t)c < kLedColorCount ? kKeys[(uint8_t)c] : "off";
}

// Keep in step with ACC in web_ui.h.
const AccentPreset kAccentPresets[] = {
    {"Orange", kAccentDefault}, {"Red", 0xD32F2F}, {"Pink", 0xC2185B},  {"Purple", 0x8E24AA}, {"Blue", 0x1565C0},
    {"Cyan", 0x00BCD4},         {"Teal", 0x00796B}, {"Green", 0x2E7D32}, {"Yellow", 0xFBC02D}, {"Grey", 0x546E7A},
};
const int kAccentPresetCount = sizeof(kAccentPresets) / sizeof(kAccentPresets[0]);

// WCAG relative luminance; black text wins when L > ~0.18.
bool accentPrefersDarkText(uint32_t rgb) {
    auto lin = [](uint32_t v) {
        const float c = v / 255.0f;
        return c <= 0.03928f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
    };
    const float l = 0.2126f * lin(rgb >> 16 & 0xFF) + 0.7152f * lin(rgb >> 8 & 0xFF) + 0.0722f * lin(rgb & 0xFF);
    return (l + 0.05f) / 0.05f >= 1.05f / (l + 0.05f);
}

const char *accentLabel(uint32_t rgb) {
    for (int i = 0; i < kAccentPresetCount; i++)
        if (kAccentPresets[i].rgb == rgb) return kAccentPresets[i].name;
    return "Custom";
}

const uint16_t kLedTimeoutSecs[] = {5, 10, 15, 30, 60, 120, 300, 0};
const int kLedTimeoutCount = sizeof(kLedTimeoutSecs) / sizeof(kLedTimeoutSecs[0]);
const uint16_t kMonitorAgeSecs[] = {15, 30, 45, 60, 120, 180, 240, 300, 600, 900, 1200, 1500, 1800};
const int kMonitorAgeCount = sizeof(kMonitorAgeSecs) / sizeof(kMonitorAgeSecs[0]);

const TzPreset kTzPresets[] = {
    {"US Eastern", "EST5EDT,M3.2.0,M11.1.0"},
    {"US Central", "CST6CDT,M3.2.0,M11.1.0"},
    {"US Mountain", "MST7MDT,M3.2.0,M11.1.0"},
    {"US Arizona", "MST7"},
    {"US Pacific", "PST8PDT,M3.2.0,M11.1.0"},
    {"US Alaska", "AKST9AKDT,M3.2.0,M11.1.0"},
    {"US Hawaii", "HST10"},
    {"UTC", "UTC0"},
    {"UK", "GMT0BST,M3.5.0/1,M10.5.0"},
    {"Central Europe", "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Eastern Europe", "EET-2EEST,M3.5.0/3,M10.5.0/4"},
    {"Japan", "JST-9"},
    {"Australia Eastern", "AEST-10AEDT,M10.1.0,M4.1.0/3"},
    {"New Zealand", "NZST-12NZDT,M9.5.0,M4.1.0/3"},
};
const int kTzPresetCount = sizeof(kTzPresets) / sizeof(kTzPresets[0]);

const char *tzLabel(const String &tz) {
    for (int i = 0; i < kTzPresetCount; i++)
        if (tz == kTzPresets[i].tz) return kTzPresets[i].name;
    return "Custom";
}

static const char *kPath = "/config.json";
static const char *kTmpPath = "/config.json.tmp";

const char *rfLinkKey(RfLink l) {
    switch (l) {
        case RfLink::Lora: return "lora";
        case RfLink::Off: return "off";
        case RfLink::KissTcp: return "kissTcp";
        case RfLink::KissSerial: return "kissSerial";
        default: return "ble";
    }
}

const char *rfLinkLabel(RfLink l) {
    switch (l) {
        case RfLink::Lora: return "LoRa radio";
        case RfLink::Off: return "Off";
        case RfLink::KissTcp: return "KISS TCP";
        case RfLink::KissSerial: return "KISS serial";
        default: return "BLE TNC";
    }
}

String AppConfig::fullCallsign() const {
    String s = callsign;
    s.toUpperCase();
    if (ssid > 0) s += "-" + String(ssid);
    return s;
}

int32_t AppConfig::effectivePasscode() const {
    return aprsIsPasscode >= 0 ? aprsIsPasscode : aprsPasscode(callsign.c_str());
}

static const char *beaconModeStr(BeaconMode m) {
    switch (m) {
        case BeaconMode::Gps: return "gps";
        case BeaconMode::Fixed: return "fixed";
        default: return "off";
    }
}

static BeaconMode beaconModeFrom(const char *s, BeaconMode def) {
    if (!s) return def;
    if (!strcmp(s, "gps")) return BeaconMode::Gps;
    if (!strcmp(s, "fixed")) return BeaconMode::Fixed;
    if (!strcmp(s, "off")) return BeaconMode::Off;
    return def;
}

void configToJson(const AppConfig &c, JsonObject o) {
    JsonObject st = o["station"].to<JsonObject>();
    st["callsign"] = c.callsign;
    st["ssid"] = c.ssid;
    st["symbolTable"] = String(c.symbolTable);
    st["symbolCode"] = String(c.symbolCode);
    st["comment"] = c.comment;
    st["path"] = c.path;

    o["gps"]["enabled"] = c.gpsEnabled;
    JsonObject b = o["beacon"].to<JsonObject>();
    b["mode"] = beaconModeStr(c.beaconMode);
    b["lat"] = c.fixedLat;
    b["lon"] = c.fixedLon;
    b["altM"] = c.fixedAltM;
    b["intervalS"] = c.beaconIntervalS;
    JsonObject sb = b["smart"].to<JsonObject>();
    sb["enabled"] = c.smart.enabled;
    sb["slowRateS"] = c.smart.slowRateS;
    sb["fastRateS"] = c.smart.fastRateS;
    sb["slowSpeedKmh"] = c.smart.slowSpeedKmh;
    sb["fastSpeedKmh"] = c.smart.fastSpeedKmh;
    sb["minTurnDeg"] = c.smart.minTurnDeg;
    sb["turnSlope"] = c.smart.turnSlope;
    sb["minTurnTimeS"] = c.smart.minTurnTimeS;

    JsonObject is = o["aprsis"].to<JsonObject>();
    is["enabled"] = c.aprsIsEnabled;
    is["server"] = c.aprsIsServer;
    is["port"] = c.aprsIsPort;
    is["passcode"] = c.aprsIsPasscode;
    is["computedPasscode"] = aprsPasscode(c.callsign.c_str());
    is["filter"] = c.aprsIsFilter;
    is["rfToIs"] = c.igateRfToIs;
    is["isToRfMsgs"] = c.igateIsToRfMsgs;

    o["digi"]["enabled"] = c.digiEnabled;

    o["rfLink"] = rfLinkKey(c.rfLink);
    JsonObject lr = o["lora"].to<JsonObject>();
    lr["freqMhz"] = c.loraFreqMhz;
    lr["sf"] = c.loraSf;
    lr["bwKhz"] = c.loraBwKhz;
    lr["cr"] = c.loraCr;
    lr["powerDbm"] = c.loraPowerDbm;
    lr["pager1w"] = c.pager1w;
    lr["highPower"] = c.pagerHighPower;

    JsonObject t = o["tnc"].to<JsonObject>();
    t["name"] = c.tncName;
    t["address"] = c.tncAddress;
    t["addressType"] = c.tncAddressType;
    t["serviceUuid"] = c.tncServiceUuid;
    t["writeUuid"] = c.tncWriteUuid;
    t["notifyUuid"] = c.tncNotifyUuid;
    t["autoConnect"] = c.tncAutoConnect;

    JsonObject kh = o["kiss"].to<JsonObject>();
    kh["host"] = c.kissHost;
    kh["port"] = c.kissPort;
    kh["device"] = c.kissDevice;
    kh["baud"] = c.kissBaud;

    JsonObject w = o["wifi"].to<JsonObject>();
    w["enabled"] = c.wifiEnabled;
    w["ssid"] = c.wifiSsid;
    w["passwordSet"] = c.wifiPassword.length() > 0;
    w["hostname"] = c.hostname;

    JsonObject d = o["device"].to<JsonObject>();
    d["units"] = c.units == Units::Metric ? "metric" : "imperial";
    d["sound"] = alertSoundKey(c.alertSound);
    d["volume"] = c.volumePct;
    d["brightness"] = c.brightness;
    d["screenOnSecs"] = c.screenOnSecs;
    d["screenSaver"] = c.screenSaver;
    d["monitorAgeSecs"] = c.monitorAgeSecs;
    d["theme"] = c.theme == UiTheme::Light ? "light" : "dark";
    d["orientation"] = orientationKey(c.orientation);
    d["autoRotate"] = c.autoRotate;
    d["textSize"] = textSizeKey(c.textSize);
    char hex[8];
    snprintf(hex, sizeof(hex), "#%06lx", (unsigned long)(c.accentColor & 0xFFFFFF));
    d["accentColor"] = hex;
    d["accentText"] = c.accentLightText ? "light" : "dark";
    d["ledColor"] = ledColorKey(c.ledColor);
    d["ledTimeoutSecs"] = c.ledTimeoutSecs;
    d["kbBlink"] = c.kbBlink;
    d["vibrate"] = c.vibrate;
    d["spellCheck"] = c.spellCheck;
    d["otaAutoInstall"] = c.otaAutoInstall;
    d["timezone"] = c.timezone;
    d["adminPasswordSet"] = c.adminPassword.length() > 0;

    JsonObject lg = o["log"].to<JsonObject>();
    lg["enabled"] = c.sdLog;
    lg["includeIs"] = c.sdLogIs;

    o["favorites"] = c.favorites;

    JsonObject q = o["quickMessages"].to<JsonObject>();
    for (size_t i = 0; i < AppConfig::kQuickMsgCount; i++) q["m" + String(i + 1)] = c.quickMsgs[i];
}

template <typename T>
static void take(JsonObjectConst o, const char *key, T &dst) {
    JsonVariantConst v = o[key];
    if (!v.isNull() && v.is<T>()) dst = v.as<T>();
}

static void takeStr(JsonObjectConst o, const char *key, String &dst) {
    JsonVariantConst v = o[key];
    if (v.is<const char *>()) dst = v.as<const char *>();
}

static void takeChar(JsonObjectConst o, const char *key, char &dst) {
    JsonVariantConst v = o[key];
    if (v.is<const char *>()) {
        const char *s = v.as<const char *>();
        if (s && s[0]) dst = s[0];
    }
}

// The first number configFromJson() could not store, as a message.
static String s_badNum;

// A present number must fit the field; converting would wrap or zero it.
template <typename T>
static void takeNum(JsonObjectConst o, const char *key, T &dst) {
    JsonVariantConst v = o[key];
    if (v.isNull()) return;
    if (v.is<T>()) {
        dst = v.as<T>();
        return;
    }
    if (s_badNum.length()) return;
    char msg[96];
    if (std::is_floating_point<T>::value) snprintf(msg, sizeof(msg), "%s must be a number", key);
    else
        snprintf(msg, sizeof(msg), "%s must be a whole number from %lld to %llu", key,
                 (long long)std::numeric_limits<T>::min(), (unsigned long long)std::numeric_limits<T>::max());
    s_badNum = msg;
}

String configFromJson(AppConfig &c, JsonObjectConst o) {
    s_badNum = "";
    JsonObjectConst st = o["station"];
    if (st) {
        takeStr(st, "callsign", c.callsign);
        c.callsign.trim();
        c.callsign.toUpperCase();
        takeNum(st, "ssid", c.ssid);
        takeChar(st, "symbolTable", c.symbolTable);
        takeChar(st, "symbolCode", c.symbolCode);
        takeStr(st, "comment", c.comment);
        takeStr(st, "path", c.path);
        c.path.trim();
        c.path.toUpperCase();
    }
    if (o["gps"]["enabled"].is<bool>()) c.gpsEnabled = o["gps"]["enabled"].as<bool>();
    JsonObjectConst b = o["beacon"];
    if (b) {
        c.beaconMode = beaconModeFrom(b["mode"] | (const char *)nullptr, c.beaconMode);
        takeNum(b, "lat", c.fixedLat);
        takeNum(b, "lon", c.fixedLon);
        takeNum(b, "altM", c.fixedAltM);
        takeNum(b, "intervalS", c.beaconIntervalS);
        JsonObjectConst sb = b["smart"];
        if (sb) {
            take(sb, "enabled", c.smart.enabled);
            takeNum(sb, "slowRateS", c.smart.slowRateS);
            takeNum(sb, "fastRateS", c.smart.fastRateS);
            takeNum(sb, "slowSpeedKmh", c.smart.slowSpeedKmh);
            takeNum(sb, "fastSpeedKmh", c.smart.fastSpeedKmh);
            takeNum(sb, "minTurnDeg", c.smart.minTurnDeg);
            takeNum(sb, "turnSlope", c.smart.turnSlope);
            takeNum(sb, "minTurnTimeS", c.smart.minTurnTimeS);
        }
    }
    JsonObjectConst is = o["aprsis"];
    if (is) {
        take(is, "enabled", c.aprsIsEnabled);
        takeStr(is, "server", c.aprsIsServer);
        takeNum(is, "port", c.aprsIsPort);
        takeNum(is, "passcode", c.aprsIsPasscode);
        takeStr(is, "filter", c.aprsIsFilter);
        take(is, "rfToIs", c.igateRfToIs);
        take(is, "isToRfMsgs", c.igateIsToRfMsgs);
    }
    JsonObjectConst dg = o["digi"];
    if (dg) take(dg, "enabled", c.digiEnabled);

    if (o["rfLink"].is<const char *>()) {
        const char *rl = o["rfLink"].as<const char *>();
        c.rfLink = strcmp(rl, "lora") == 0         ? RfLink::Lora
                   : strcmp(rl, "off") == 0        ? RfLink::Off
                   : strcmp(rl, "kissTcp") == 0    ? RfLink::KissTcp
                   : strcmp(rl, "kissSerial") == 0 ? RfLink::KissSerial
                                                   : RfLink::Ble;
        const RfLink fallback = HAS_BLE ? RfLink::Ble : HAS_LORA ? RfLink::Lora : RfLink::Off;
        if (!HAS_BLE && c.rfLink == RfLink::Ble) c.rfLink = fallback;
        if (!HAS_LORA && c.rfLink == RfLink::Lora) c.rfLink = fallback;
        if (!HAS_KISS_SERIAL && c.rfLink == RfLink::KissSerial) c.rfLink = HAS_KISS_HOST ? RfLink::KissTcp : fallback;
        if (!HAS_KISS_HOST && c.rfLink == RfLink::KissTcp) c.rfLink = fallback;
    }
    JsonObjectConst lr = o["lora"];
    if (lr) {
        takeNum(lr, "freqMhz", c.loraFreqMhz);
        takeNum(lr, "sf", c.loraSf);
        takeNum(lr, "bwKhz", c.loraBwKhz);
        takeNum(lr, "cr", c.loraCr);
        takeNum(lr, "powerDbm", c.loraPowerDbm);
        take(lr, "pager1w", c.pager1w);
        take(lr, "highPower", c.pagerHighPower);
    }

    JsonObjectConst t = o["tnc"];
    if (t) {
        takeStr(t, "name", c.tncName);
        takeStr(t, "address", c.tncAddress);
        takeNum(t, "addressType", c.tncAddressType);
        takeStr(t, "serviceUuid", c.tncServiceUuid);
        takeStr(t, "writeUuid", c.tncWriteUuid);
        takeStr(t, "notifyUuid", c.tncNotifyUuid);
        take(t, "autoConnect", c.tncAutoConnect);
    }
    JsonObjectConst kh = o["kiss"];
    if (kh) {
        takeStr(kh, "host", c.kissHost);
        takeNum(kh, "port", c.kissPort);
        takeStr(kh, "device", c.kissDevice);
        takeNum(kh, "baud", c.kissBaud);
        c.kissHost.trim();
        c.kissDevice.trim();
        if (c.kissPort == 0) c.kissPort = 8001;
    }
    JsonObjectConst w = o["wifi"];
    if (w) {
        take(w, "enabled", c.wifiEnabled);
        takeStr(w, "ssid", c.wifiSsid);
        String pw;
        takeStr(w, "password", pw);
        if (pw.length()) c.wifiPassword = pw;
        if (w["clearPassword"] | false) c.wifiPassword = "";
        takeStr(w, "hostname", c.hostname);
    }
    JsonObjectConst lg = o["log"];
    if (lg) {
        take(lg, "enabled", c.sdLog);
        take(lg, "includeIs", c.sdLogIs);
    }
    JsonObjectConst d = o["device"];
    if (d) {
        const char *u = d["units"] | (const char *)nullptr;
        if (u) c.units = strcmp(u, "metric") == 0 ? Units::Metric : Units::Imperial;
        if (const char *s = d["sound"] | (const char *)nullptr) {
            for (uint8_t i = 0; i < kAlertSoundCount; i++)
                if (!strcmp(s, alertSoundKey((AlertSound)i))) c.alertSound = (AlertSound)i;
        } else if (d["buzzer"].is<bool>()) {   // older configs: a plain on/off
            c.alertSound = d["buzzer"].as<bool>() ? AlertSound::Default : AlertSound::Off;
        }
        if (d["volume"].is<long>()) {
            const long v = d["volume"].as<long>();
            c.volumePct = (uint8_t)(v < 0 ? 0 : v > 100 ? 100 : (v + 5) / 10 * 10);
        }
        if (d["brightness"].is<long>()) {
            const long b = d["brightness"].as<long>();
            c.brightness = (uint8_t)(b < 0 ? 0 : b > 255 ? 255 : b);
        }
        takeNum(d, "screenOnSecs", c.screenOnSecs);
        take(d, "screenSaver", c.screenSaver);
        if (d["monitorAgeSecs"].is<long>()) {
            const long v = d["monitorAgeSecs"].as<long>();
            c.monitorAgeSecs = (uint16_t)(v < kMonitorAgeMinSecs ? kMonitorAgeMinSecs : v > kMonitorAgeMaxSecs ? kMonitorAgeMaxSecs : v);
        }
        if (d["theme"].is<const char *>()) c.theme = !strcmp(d["theme"].as<const char *>(), "light") ? UiTheme::Light : UiTheme::Dark;
        if (d["orientation"].is<const char *>()) {
            for (uint8_t i = 0; i < 4; i++)
                if (!strcmp(d["orientation"].as<const char *>(), orientationKey((Orientation)i))) c.orientation = (Orientation)i;
        }
        take(d, "autoRotate", c.autoRotate);
        if (d["textSize"].is<const char *>()) {
            for (uint8_t i = 0; i < 4; i++)
                if (!strcmp(d["textSize"].as<const char *>(), textSizeKey((TextSize)i))) c.textSize = (TextSize)i;
        }
        if (d["accentColor"].is<const char *>()) {
            // "#rrggbb" or "rrggbb"; anything else keeps the current colour.
            const char *s = d["accentColor"].as<const char *>();
            if (*s == '#') s++;
            bool ok = strlen(s) == 6;
            for (const char *p = s; ok && *p; p++) ok = isxdigit((unsigned char)*p);
            if (ok) c.accentColor = strtoul(s, nullptr, 16);
        }
        if (d["accentText"].is<const char *>()) c.accentLightText = !strcmp(d["accentText"].as<const char *>(), "light");
        if (d["ledColor"].is<const char *>()) {
            const char *s = d["ledColor"].as<const char *>();
            for (uint8_t i = 0; i < kLedColorCount; i++)
                if (!strcmp(s, ledColorKey((LedColor)i))) c.ledColor = (LedColor)i;
        }
        if (d["kbBlink"].is<bool>()) c.kbBlink = d["kbBlink"].as<bool>();
        take(d, "vibrate", c.vibrate);
        take(d, "spellCheck", c.spellCheck);
        if (d["ledTimeoutSecs"].is<long>()) {
            // Only the offered choices; anything else keeps the current one.
            const long v = d["ledTimeoutSecs"].as<long>();
            for (int i = 0; i < kLedTimeoutCount; i++)
                if (v == kLedTimeoutSecs[i]) c.ledTimeoutSecs = kLedTimeoutSecs[i];
        }
        take(d, "otaAutoInstall", c.otaAutoInstall);
        takeStr(d, "timezone", c.timezone);
        String pw;
        takeStr(d, "adminPassword", pw);
        if (pw.length()) c.adminPassword = pw;
        if (d["clearAdminPassword"] | false) c.adminPassword = "";
    }
    takeStr(o, "favorites", c.favorites);
    JsonObjectConst q = o["quickMessages"];
    if (q)
        for (size_t i = 0; i < AppConfig::kQuickMsgCount; i++) {
            takeStr(q, ("m" + String(i + 1)).c_str(), c.quickMsgs[i]);
            c.quickMsgs[i].trim();
        }
    return s_badNum;
}

String configValidate(const AppConfig &c) {
    if (c.callsign.length() < 3 || c.callsign.length() > 6) return "Callsign must be 3-6 characters";
    for (char ch : c.callsign) {
        if (!isalnum((unsigned char)ch)) return "Callsign may only contain letters and digits";
    }
    if (c.ssid > 15) return "SSID must be 0-15";
    if (c.symbolTable != '/' && c.symbolTable != '\\' && !isalnum((unsigned char)c.symbolTable))
        return "Symbol table must be '/', '\\' or an overlay character";
    if (c.symbolCode < '!' || c.symbolCode > '~') return "Invalid symbol code";
    if (c.comment.length() > 43) return "Comment is limited to 43 characters";
    for (const String &m : c.quickMsgs)
        if (m.length() > 67) return "Quick messages are limited to 67 characters";
    if (c.fixedLat < -90 || c.fixedLat > 90) return "Latitude out of range";
    if (c.fixedLon < -180 || c.fixedLon > 180) return "Longitude out of range";
    if (c.beaconIntervalS != 0 && c.beaconIntervalS < 60) return "Beacon interval must be at least 60 s";
    if (c.smart.fastRateS < 30) return "SmartBeaconing fast rate must be at least 30 s";
    if (c.smart.slowRateS < c.smart.fastRateS) return "SmartBeaconing slow rate must be at least the fast rate";
    if (c.smart.slowSpeedKmh >= c.smart.fastSpeedKmh) return "SmartBeaconing slow speed must be below fast speed";
    if (c.aprsIsPort == 0) return "APRS-IS port must be 1-65535";
    if (c.aprsIsPasscode < -1 || c.aprsIsPasscode > 32767) return "Passcode must be -1 (auto) or 0-32767";
    if (c.loraFreqMhz < 150 || c.loraFreqMhz > 960) return "LoRa frequency must be 150-960 MHz";
    if (c.loraSf < 7 || c.loraSf > 12) return "LoRa spreading factor must be 7-12";
    if (c.loraBwKhz != 62.5f && c.loraBwKhz != 125.0f && c.loraBwKhz != 250.0f && c.loraBwKhz != 500.0f)
        return "LoRa bandwidth must be 62.5, 125, 250 or 500 kHz";
    if (c.loraCr < 5 || c.loraCr > 8) return "LoRa coding rate must be 5-8 (4/5-4/8)";
    if (c.loraPowerDbm < -9 || c.loraPowerDbm > 22) return "LoRa power must be -9 to 22 dBm";
    if (c.rfLink == RfLink::KissTcp && c.kissHost.isEmpty()) return "KISS TCP needs a host";
    if (c.rfLink == RfLink::KissSerial && !c.kissDevice.startsWith("/dev/"))
        return "KISS serial device must be a /dev path";
    if (c.wifiSsid.length() > 32) return "Wi-Fi SSID too long";
    if (c.wifiPassword.length() > 0 && c.wifiPassword.length() < 8) return "Wi-Fi password must be at least 8 characters";
#ifndef DEVICE_TDECK_PRO
    if (c.brightness < 10) return "Brightness must be 10-255";
#endif
    if (c.screenOnSecs > 86400) return "Screen timeout must be at most 86400 s";
    if (c.hostname.length() == 0 || c.hostname.length() > 32) return "Hostname must be 1-32 characters";
    return "";
}

void configResetToDefaults() { g_config = AppConfig(); }

static bool s_fresh = false;
bool configIsFresh() { return s_fresh; }

static bool storedFileExists(const char *path) {
#if PLATY_LINUX
    return LittleFS.exists(path);   // the shim keeps files in the data directory
#else
    // stat() rather than LittleFS.exists(), which logs an error when the file is absent.
    struct stat st;
    return stat((String("/littlefs") + path).c_str(), &st) == 0;
#endif
}

// Loads one stored copy into g_config; false if it is absent or unreadable.
static bool loadFile(const char *path) {
    if (!storedFileExists(path)) return false;
    File f = LittleFS.open(path, "r");
    if (!f) return false;
    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, f);
    f.close();
    if (err) {
        Serial.printf("[config] %s: parse error %s\n", path, err.c_str());
        return false;
    }
    // The stored file carries the secrets under the same keys the web API accepts.
    const String problem = configFromJson(g_config, doc.as<JsonObjectConst>());
    if (problem.length()) Serial.printf("[config] %s: %s (kept the default)\n", path, problem.c_str());
    return true;
}

#if !PLATY_LINUX
// Under Launcher the "spiffs" partition, if any, belongs to another app (and
// LittleFS.begin(true) would format it), so the config goes to NVS instead.
static const char *kNvsNs = "platy";
static const char *kNvsKey = "config";

static bool nvsBegin() {
    Preferences p;
    if (!p.begin(kNvsNs, true) || !p.isKey(kNvsKey)) {
        p.end();
        Serial.println("[config] no config in NVS yet; using defaults");
        s_fresh = true;
        return true;
    }
    const size_t len = p.getBytesLength(kNvsKey);
    std::unique_ptr<char[]> buf(new char[len + 1]);
    const size_t got = p.getBytes(kNvsKey, buf.get(), len);
    p.end();
    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, buf.get(), got);
    if (err) {
        Serial.printf("[config] NVS: parse error %s; using defaults\n", err.c_str());
        return false;
    }
    const String problem = configFromJson(g_config, doc.as<JsonObjectConst>());
    if (problem.length()) Serial.printf("[config] NVS: %s (kept the default)\n", problem.c_str());
    Serial.printf("[config] loaded from NVS, station %s\n", g_config.fullCallsign().c_str());
    return true;
}

static bool nvsSave(const JsonDocument &doc) {
    String json;
    serializeJson(doc, json);
    Preferences p;
    if (!p.begin(kNvsNs, false)) return false;
    // One key, so a power cut leaves either the old or the new copy.
    const bool ok = p.putBytes(kNvsKey, json.c_str(), json.length()) == json.length();
    p.end();
    if (!ok) Serial.printf("[config] NVS save failed (%u bytes)\n", (unsigned)json.length());
    return ok;
}
#endif

bool configBegin() {
#if !PLATY_LINUX
    if (launcherIsHost()) return nvsBegin();
#endif
    if (!LittleFS.begin(true)) {
        Serial.println("[config] LittleFS mount failed; using defaults");
        return false;
    }
    const bool any = storedFileExists(kPath) || storedFileExists(kTmpPath);
    if (!any) {
        Serial.println("[config] no config yet; using defaults");
        s_fresh = true;
        return true;
    }
    if (!loadFile(kPath)) {
        // Older firmware removed the config before renaming the new copy over it.
        if (!loadFile(kTmpPath)) {
            Serial.println("[config] no readable config; using defaults");
            return false;
        }
        Serial.println("[config] recovered the last saved copy");
        LittleFS.rename(kTmpPath, kPath);
    }
    Serial.printf("[config] loaded, station %s\n", g_config.fullCallsign().c_str());
    return true;
}

bool configSave() {
    JsonDocument doc;
    configToJson(g_config, doc.to<JsonObject>());
    doc["wifi"]["password"] = g_config.wifiPassword;
    doc["device"]["adminPassword"] = g_config.adminPassword;
#if !PLATY_LINUX
    if (launcherIsHost()) return nvsSave(doc);
#endif
    File f = LittleFS.open(kTmpPath, "w");
    if (!f) return false;
    const size_t want = measureJson(doc);
    const size_t n = serializeJson(doc, f);
    f.close();
    if (n != want) {   // e.g. the filesystem is full: keep the current file
        LittleFS.remove(kTmpPath);
        return false;
    }
    // LittleFS renames over an existing file atomically.
    return LittleFS.rename(kTmpPath, kPath);
}
