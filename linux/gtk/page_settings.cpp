// SPDX-License-Identifier: GPL-3.0-or-later
// Settings: every option the web config has, as cards in one scrolling form.
// Changes stay in the form until Save, which validates and applies them as
// the web config does (gapp::applyConfig). Fields sit beside their labels
// when the window is wide and under them when it is narrow.
#include <Arduino.h>

#include <algorithm>
#include <cmath>
#include <functional>

#include "czero_paths.h"
#include "gapp.h"
#include "hal/gps.h"
#include "net/wifi_manager.h"
#include "services/alerts.h"
#include "transport/ble_kiss.h"
#include "version.h"

namespace gapp {
namespace {

struct Binding {
    std::function<void(const AppConfig &)> load;
    std::function<void(AppConfig &)> store;
};

struct SymbolPreset {
    const char *name;
    char table, code;
};
const SymbolPreset kSymbols[] = {
    {"Car", '/', '>'},        {"Truck", '/', 'k'},      {"Van", '/', 'v'},       {"Jeep", '/', 'j'},
    {"Motorcycle", '/', '<'}, {"Bicycle", '/', 'b'},    {"Jogger", '/', '['},    {"House", '/', '-'},
    {"Portable", '/', '/'},   {"Hiker", '/', '['},      {"Phone", '/', '$'},     {"Laptop", '/', 'l'},
    {"Boat", '/', 's'},       {"Aircraft", '/', '\''},  {"Balloon", '/', 'O'},   {"RV", '/', 'R'},
    {"Weather station", '/', '_'}, {"Digipeater", '/', '#'}, {"iGate", 'R', '&'}, {"Emergency", '/', 'o'},
};

constexpr int kFormMax = 720;

const float kBandwidths[] = {62.5f, 125.0f, 250.0f, 500.0f};
const uint32_t kBauds[] = {1200, 4800, 9600, 19200, 38400, 57600, 115200};

class SettingsPage : public Page {
public:
    SettingsPage() {
        root_ = vbox(0);
        form_ = vbox(12);
        gtk_container_set_border_width(GTK_CONTAINER(form_), 12);
        GtkWidget *center = hbox(0);
        gtk_box_set_center_widget(GTK_BOX(center), form_);
        scroll_ = scrolled(center);
        // The form is a column at most kFormMax wide, centred. EXTERNAL: its
        // width never becomes the window's minimum; fitForm() follows the view.
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll_), GTK_POLICY_EXTERNAL, GTK_POLICY_AUTOMATIC);
        g_signal_connect(scroll_, "size-allocate", G_CALLBACK(+[](GtkWidget *, GdkRectangle *a, gpointer p) {
            auto *self = static_cast<SettingsPage *>(p);
            if (a->width == self->viewW_) return;
            self->viewW_ = a->width;
            g_idle_add(+[](gpointer q) -> gboolean {
                static_cast<SettingsPage *>(q)->fitForm();
                return G_SOURCE_REMOVE;
            }, p);
        }), this);
        gtk_box_pack_start(GTK_BOX(root_), scroll_, true, true, 0);

        buildStation();
        buildBeacon();
        buildRf();
        buildAprsIs();
        buildAppearance();
        buildAlerts();
        buildQuick();
        buildLcd();
        buildNetwork();
        buildAbout();

        // Save and Revert, always in view.
        gtk_box_pack_start(GTK_BOX(root_), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), false, false, 0);
        GtkWidget *bar = hbox(8);
        gtk_container_set_border_width(GTK_CONTAINER(bar), 8);
        dirtyLbl_ = label("", "amber", false);
        gtk_box_pack_start(GTK_BOX(bar), dirtyLbl_, true, true, 0);
        revertBtn_ = button("Revert", [this] { load(); });
        saveBtn_ = button("Save", [this] { save(); }, "accent");
        gtk_box_pack_end(GTK_BOX(bar), saveBtn_, false, false, 0);
        gtk_box_pack_end(GTK_BOX(bar), revertBtn_, false, false, 0);
        gtk_box_pack_start(GTK_BOX(root_), bar, false, false, 0);
        load();
    }

    GtkWidget *widget() override { return root_; }
    std::string title() const override { return "Settings"; }

    void shown() override {
        // The web config may have changed things since.
        if (!dirty_) load();
    }

    void layout(bool wide) override {
        wide_ = wide;
        for (GtkWidget *r : rows_)
            gtk_orientable_set_orientation(GTK_ORIENTABLE(r), wide ? GTK_ORIENTATION_HORIZONTAL
                                                                  : GTK_ORIENTATION_VERTICAL);
        for (GtkWidget *l : rowLabels_) gtk_widget_set_size_request(l, wide ? 180 : -1, -1);
        fitForm();
    }

    void fitForm() {
        int sb = 0;
        if (GtkWidget *v = gtk_scrolled_window_get_vscrollbar(GTK_SCROLLED_WINDOW(scroll_)))
            if (gtk_widget_get_visible(v)) gtk_widget_get_preferred_width(v, &sb, nullptr);
        const int w = std::min(kFormMax, std::max(0, viewW_ - sb));
        if (w > 0) gtk_widget_set_size_request(form_, w, -1);
    }

    int viewW_ = 0;

    void open(const std::string &where) override {
        GtkWidget *target = where == "station" ? stationCard_ : where == "rf" ? rfCard_ : nullptr;
        if (!target) return;
        g_idle_add(+[](gpointer p) -> gboolean {
            auto *w = static_cast<GtkWidget *>(p);
            GtkWidget *sc = gtk_widget_get_ancestor(w, GTK_TYPE_SCROLLED_WINDOW);
            GtkWidget *child = gtk_bin_get_child(GTK_BIN(sc));
            int x = 0, y = 0;
            if (gtk_widget_translate_coordinates(w, child, 0, 0, &x, &y))
                gtk_adjustment_set_value(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(sc)), y);
            return G_SOURCE_REMOVE;
        }, target);
    }

    void tick() override {
        updateVisibility();
        if (bleScanUntil_ && millis() > bleScanUntil_) {
            bleScanUntil_ = 0;
            showScanResults();
        }
        setText(dirtyLbl_, dirty_ ? "Unsaved changes" : "");
        gtk_widget_set_sensitive(saveBtn_, dirty_);
        gtk_widget_set_sensitive(revertBtn_, dirty_);
        std::string tnc = g_config.tncAddress.length()
                              ? std::string(g_config.tncName.length() ? g_config.tncName.c_str() : "TNC") + " (" +
                                    g_config.tncAddress.c_str() + ")"
                              : std::string("None chosen");
        if (pendingTnc_) tnc = pendingTncName_ + " (" + pendingTncAddr_ + "), not saved yet";
        setText(tncLbl_, tnc);
        std::string pass = std::to_string(scratchPasscode());
        setText(passHint_, "Your passcode: " + pass + " (leave at -1 to use it)");
    }

private:
    // ── Form building ──────────────────────────────────────────────────────
    GtkWidget *newCard(const std::string &title, GtkWidget **body) {
        *body = vbox(8);
        GtkWidget *c = card(title, *body);
        gtk_box_pack_start(GTK_BOX(form_), c, false, false, 0);
        return c;
    }

    GtkWidget *row(GtkWidget *body, const std::string &text, GtkWidget *w, const std::string &help = "") {
        GtkWidget *r = hbox(8);
        GtkWidget *l = label(text, nullptr, true);
        gtk_widget_set_valign(l, GTK_ALIGN_CENTER);
        gtk_widget_set_size_request(l, wide_ ? 180 : -1, -1);
        gtk_box_pack_start(GTK_BOX(r), l, false, false, 0);
        GtkWidget *col = vbox(2);
        gtk_box_pack_start(GTK_BOX(col), w, false, false, 0);
        if (!help.empty()) {
            GtkWidget *h = label(help, "dim");
            addClass(h, "small");
            gtk_box_pack_start(GTK_BOX(col), h, false, false, 0);
        }
        gtk_box_pack_start(GTK_BOX(r), col, true, true, 0);
        gtk_box_pack_start(GTK_BOX(body), r, false, false, 0);
        rows_.push_back(r);
        rowLabels_.push_back(l);
        return r;
    }

    void markDirty() {
        if (!loading_) dirty_ = true;
    }

    GtkWidget *textField(GtkWidget *body, const std::string &text, String AppConfig::*field, int maxLen,
                         const std::string &help = "", bool upper = false, bool password = false) {
        GtkWidget *e = gtk_entry_new();
        if (maxLen) gtk_entry_set_max_length(GTK_ENTRY(e), maxLen);
        if (password) gtk_entry_set_visibility(GTK_ENTRY(e), false);
        onChanged(e, [this, e, upper] {
            if (upper) {
                std::string s = entryText(e), u = s;
                for (char &c : u) c = (char)toupper((unsigned char)c);
                if (u != s) {
                    const int pos = gtk_editable_get_position(GTK_EDITABLE(e));
                    gtk_entry_set_text(GTK_ENTRY(e), u.c_str());
                    gtk_editable_set_position(GTK_EDITABLE(e), pos);
                    return;
                }
            }
            markDirty();
        });
        bind([e, field](const AppConfig &c) { gtk_entry_set_text(GTK_ENTRY(e), (c.*field).c_str()); },
             [e, field](AppConfig &c) { c.*field = entryText(e).c_str(); });
        row(body, text, e, help);
        return e;
    }

    GtkWidget *spinField(GtkWidget *body, const std::string &text, double lo, double hi, double step, int digits,
                         std::function<double(const AppConfig &)> get, std::function<void(AppConfig &, double)> set,
                         const std::string &help = "") {
        GtkWidget *s = gtk_spin_button_new_with_range(lo, hi, step);
        gtk_spin_button_set_digits(GTK_SPIN_BUTTON(s), digits);
        gtk_widget_set_halign(s, GTK_ALIGN_START);
        g_signal_connect(s, "value-changed", G_CALLBACK(+[](GtkSpinButton *, gpointer p) {
            static_cast<SettingsPage *>(p)->markDirty();
        }), this);
        bind([s, get](const AppConfig &c) { gtk_spin_button_set_value(GTK_SPIN_BUTTON(s), get(c)); },
             [s, set](AppConfig &c) {
                 gtk_spin_button_update(GTK_SPIN_BUTTON(s));
                 set(c, gtk_spin_button_get_value(GTK_SPIN_BUTTON(s)));
             });
        row(body, text, s, help);
        return s;
    }

    GtkWidget *switchField(GtkWidget *body, const std::string &text, bool AppConfig::*field,
                           const std::string &help = "") {
        GtkWidget *sw = gtk_switch_new();
        gtk_widget_set_halign(sw, GTK_ALIGN_START);
        g_signal_connect(sw, "notify::active", G_CALLBACK(+[](GObject *, GParamSpec *, gpointer p) {
            static_cast<SettingsPage *>(p)->markDirty();
        }), this);
        bind([sw, field](const AppConfig &c) { gtk_switch_set_active(GTK_SWITCH(sw), c.*field); },
             [sw, field](AppConfig &c) { c.*field = gtk_switch_get_active(GTK_SWITCH(sw)); });
        row(body, text, sw, help);
        return sw;
    }

    GtkWidget *comboField(GtkWidget *body, const std::string &text, const std::vector<std::string> &options,
                          std::function<int(const AppConfig &)> get, std::function<void(AppConfig &, int)> set,
                          const std::string &help = "") {
        GtkWidget *cb = gtk_combo_box_text_new();
        for (const std::string &o : options) gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(cb), o.c_str());
        gtk_widget_set_halign(cb, GTK_ALIGN_START);
        onChanged(cb, [this] { markDirty(); });
        bind([cb, get](const AppConfig &c) { gtk_combo_box_set_active(GTK_COMBO_BOX(cb), get(c)); },
             [cb, set](AppConfig &c) {
                 const int i = gtk_combo_box_get_active(GTK_COMBO_BOX(cb));
                 if (i >= 0) set(c, i);
             });
        row(body, text, cb, help);
        return cb;
    }

    void bind(std::function<void(const AppConfig &)> l, std::function<void(AppConfig &)> s) {
        binds_.push_back({std::move(l), std::move(s)});
    }

    // ── Cards ──────────────────────────────────────────────────────────────
    void buildStation() {
        GtkWidget *b;
        stationCard_ = newCard("Station", &b);
        call_ = textField(b, "Callsign", &AppConfig::callsign, 6, "3-6 letters and digits, without the SSID", true);
        spinField(b, "SSID", 0, 15, 1, 0, [](const AppConfig &c) { return (double)c.ssid; },
                  [](AppConfig &c, double v) { c.ssid = (uint8_t)v; }, "9 mobile, 7 handheld, 0 home");
        // Symbol: a preset, or the table and code by hand.
        GtkWidget *sym = hbox(6);
        symPreset_ = gtk_combo_box_text_new();
        for (const SymbolPreset &s : kSymbols) gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(symPreset_), s.name);
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(symPreset_), "Other");
        symTable_ = gtk_entry_new();
        symCode_ = gtk_entry_new();
        for (GtkWidget *e : {symTable_, symCode_}) {
            gtk_entry_set_max_length(GTK_ENTRY(e), 1);
            gtk_entry_set_width_chars(GTK_ENTRY(e), 2);
        }
        gtk_widget_set_tooltip_text(symTable_, "Table: / primary, \\ alternate, or an overlay character");
        gtk_widget_set_tooltip_text(symCode_, "Symbol code");
        gtk_box_pack_start(GTK_BOX(sym), symPreset_, false, false, 0);
        gtk_box_pack_start(GTK_BOX(sym), symTable_, false, false, 0);
        gtk_box_pack_start(GTK_BOX(sym), symCode_, false, false, 0);
        onChanged(symPreset_, [this] {
            const int i = gtk_combo_box_get_active(GTK_COMBO_BOX(symPreset_));
            if (i < 0 || i >= (int)G_N_ELEMENTS(kSymbols) || syncingSym_) return;
            syncingSym_ = true;
            gtk_entry_set_text(GTK_ENTRY(symTable_), std::string(1, kSymbols[i].table).c_str());
            gtk_entry_set_text(GTK_ENTRY(symCode_), std::string(1, kSymbols[i].code).c_str());
            syncingSym_ = false;
            markDirty();
        });
        auto symEdited = [this] {
            if (syncingSym_) return;
            syncPreset();
            markDirty();
        };
        onChanged(symTable_, symEdited);
        onChanged(symCode_, symEdited);
        bind([this](const AppConfig &c) {
                 syncingSym_ = true;
                 gtk_entry_set_text(GTK_ENTRY(symTable_), std::string(1, c.symbolTable).c_str());
                 gtk_entry_set_text(GTK_ENTRY(symCode_), std::string(1, c.symbolCode).c_str());
                 syncingSym_ = false;
                 syncPreset();
             },
             [this](AppConfig &c) {
                 const std::string t = entryText(symTable_), s = entryText(symCode_);
                 c.symbolTable = t.empty() ? '/' : t[0];
                 c.symbolCode = s.empty() ? '>' : s[0];
             });
        row(b, "Symbol", sym, "The icon others see on their maps");
        textField(b, "Comment", &AppConfig::comment, 43, "Sent with each position, up to 43 characters");
        textField(b, "Path", &AppConfig::path, 40, "Digipeaters: WIDE1-1,WIDE2-1 mobile, WIDE2-1 fixed, empty for none",
                  true);
    }

    void syncPreset() {
        const std::string t = entryText(symTable_), s = entryText(symCode_);
        int idx = (int)G_N_ELEMENTS(kSymbols);
        for (int i = 0; i < (int)G_N_ELEMENTS(kSymbols); ++i)
            if (!t.empty() && !s.empty() && kSymbols[i].table == t[0] && kSymbols[i].code == s[0]) {
                idx = i;
                break;
            }
        const bool was = syncingSym_;
        syncingSym_ = true;
        gtk_combo_box_set_active(GTK_COMBO_BOX(symPreset_), idx);
        syncingSym_ = was;
    }

    void buildBeacon() {
        GtkWidget *b;
        newCard("Beacon and position", &b);
        beaconMode_ = comboField(b, "Beacon", {"Off", "GPS position", "Fixed position"},
                                 [](const AppConfig &c) {
                                     return c.beaconMode == BeaconMode::Gps ? 1 : c.beaconMode == BeaconMode::Fixed ? 2 : 0;
                                 },
                                 [](AppConfig &c, int i) {
                                     c.beaconMode = i == 1 ? BeaconMode::Gps : i == 2 ? BeaconMode::Fixed : BeaconMode::Off;
                                 });
        switchField(b, "GPS receiver", &AppConfig::gpsEnabled, "Off saves power; beacons then need a fixed position");
        smartSw_ = gtk_switch_new();
        gtk_widget_set_halign(smartSw_, GTK_ALIGN_START);
        g_signal_connect(smartSw_, "notify::active", G_CALLBACK(+[](GObject *, GParamSpec *, gpointer p) {
            static_cast<SettingsPage *>(p)->markDirty();
        }), this);
        bind([this](const AppConfig &c) { gtk_switch_set_active(GTK_SWITCH(smartSw_), c.smart.enabled); },
             [this](AppConfig &c) { c.smart.enabled = gtk_switch_get_active(GTK_SWITCH(smartSw_)); });
        row(b, "SmartBeaconing", smartSw_, "Beacons more often when moving fast or turning (GPS mode)");
        interval_ = spinField(b, "Interval (seconds)", 60, 7200, 30, 0,
                              [](const AppConfig &c) { return (double)std::max<uint16_t>(60, c.beaconIntervalS); },
                              [](AppConfig &c, double v) { c.beaconIntervalS = (uint16_t)v; },
                              "Without SmartBeaconing, and for fixed positions");
        fixed_ = vbox(8);
        gtk_box_pack_start(GTK_BOX(b), fixed_, false, false, 0);
        lat_ = spinField(fixed_, "Fixed latitude", -90, 90, 0.0001, 5, [](const AppConfig &c) { return c.fixedLat; },
                         [](AppConfig &c, double v) { c.fixedLat = v; });
        lon_ = spinField(fixed_, "Fixed longitude", -180, 180, 0.0001, 5, [](const AppConfig &c) { return c.fixedLon; },
                         [](AppConfig &c, double v) { c.fixedLon = v; });
        spinField(fixed_, "Fixed altitude (m)", -500, 9000, 1, 0, [](const AppConfig &c) { return (double)c.fixedAltM; },
                  [](AppConfig &c, double v) { c.fixedAltM = (int32_t)v; });
        GtkWidget *useGps = button("Use the GPS position", [this] {
            const GpsFix f = gpsFix();
            if (!f.valid) {
                banner("No GPS fix right now", true);
                return;
            }
            gtk_spin_button_set_value(GTK_SPIN_BUTTON(lat_), f.lat);
            gtk_spin_button_set_value(GTK_SPIN_BUTTON(lon_), f.lon);
        });
        gtk_widget_set_halign(useGps, GTK_ALIGN_START);
        row(fixed_, "", useGps);

        smart_ = vbox(8);
        gtk_box_pack_start(GTK_BOX(b), smart_, false, false, 0);
        auto sp = [&](const char *t, double lo, double hi, double step, uint16_t SmartBeaconConfig::*f,
                      const char *help = "") {
            spinField(smart_, t, lo, hi, step, 0, [f](const AppConfig &c) { return (double)(c.smart.*f); },
                      [f](AppConfig &c, double v) { c.smart.*f = (uint16_t)v; }, help);
        };
        sp("Slow rate (s)", 60, 7200, 30, &SmartBeaconConfig::slowRateS, "Beacon this often when stopped or slow");
        sp("Fast rate (s)", 30, 1800, 10, &SmartBeaconConfig::fastRateS, "And this often at the fast speed");
        sp("Slow speed (km/h)", 1, 200, 1, &SmartBeaconConfig::slowSpeedKmh);
        sp("Fast speed (km/h)", 2, 300, 1, &SmartBeaconConfig::fastSpeedKmh);
        sp("Minimum turn (\xC2\xB0)", 5, 120, 1, &SmartBeaconConfig::minTurnDeg, "Corner pegging");
        sp("Turn slope", 1, 255, 1, &SmartBeaconConfig::turnSlope);
        sp("Minimum turn time (s)", 5, 120, 1, &SmartBeaconConfig::minTurnTimeS);
    }

    void buildRf() {
        GtkWidget *b;
        rfCard_ = newCard("RF link", &b);
        std::vector<std::string> links;
        for (int i = 0; i <= (int)RfLink::KissSerial; ++i) links.push_back(rfLinkLabel((RfLink)i));
        rfLink_ = comboField(b, "Radio", links, [](const AppConfig &c) { return (int)c.rfLink; },
                             [](AppConfig &c, int i) { c.rfLink = (RfLink)i; },
                             "How packets reach the air; APRS-IS works with any of them");

        lora_ = vbox(8);
        gtk_box_pack_start(GTK_BOX(b), lora_, false, false, 0);
        spinField(lora_, "Frequency (MHz)", 150, 960, 0.025, 3, [](const AppConfig &c) { return (double)c.loraFreqMhz; },
                  [](AppConfig &c, double v) { c.loraFreqMhz = (float)v; }, "LoRa APRS: 433.775 (EU/US 70 cm)");
        spinField(lora_, "Spreading factor", 7, 12, 1, 0, [](const AppConfig &c) { return (double)c.loraSf; },
                  [](AppConfig &c, double v) { c.loraSf = (uint8_t)v; });
        comboField(lora_, "Bandwidth", {"62.5 kHz", "125 kHz", "250 kHz", "500 kHz"},
                   [](const AppConfig &c) {
                       for (int i = 0; i < 4; ++i)
                           if (c.loraBwKhz == kBandwidths[i]) return i;
                       return 1;
                   },
                   [](AppConfig &c, int i) { c.loraBwKhz = kBandwidths[i]; });
        comboField(lora_, "Coding rate", {"4/5", "4/6", "4/7", "4/8"},
                   [](const AppConfig &c) { return std::clamp((int)c.loraCr - 5, 0, 3); },
                   [](AppConfig &c, int i) { c.loraCr = (uint8_t)(i + 5); });
        spinField(lora_, "Power (dBm)", -9, 22, 1, 0, [](const AppConfig &c) { return (double)c.loraPowerDbm; },
                  [](AppConfig &c, double v) { c.loraPowerDbm = (int8_t)v; });

        ble_ = vbox(8);
        gtk_box_pack_start(GTK_BOX(b), ble_, false, false, 0);
        tncLbl_ = label("");
        GtkWidget *tb = vbox(6);
        gtk_box_pack_start(GTK_BOX(tb), tncLbl_, false, false, 0);
        GtkWidget *tbb = hbox(6);
        scanBtn_ = button("Scan", [this] {
            g_ble.startScan(8);
            bleScanUntil_ = millis() + 8500;
            gtk_widget_set_sensitive(scanBtn_, false);
            banner("Scanning for Bluetooth TNCs for 8 seconds\xE2\x80\xA6");
        });
        gtk_box_pack_start(GTK_BOX(tbb), scanBtn_, false, false, 0);
        gtk_box_pack_start(GTK_BOX(tbb), button("Forget", [this] {
            if (!g_config.tncAddress.length() && !pendingTnc_) return;
            if (!confirm("Forget the chosen TNC and its pairing?", "Forget")) return;
            g_ble.forgetBond(g_config.tncAddress, g_config.tncAddressType);
            pendingTnc_ = true;
            pendingTncName_ = "";
            pendingTncAddr_ = "";
            pendingTncType_ = 0;
            markDirty();
        }), false, false, 0);
        gtk_box_pack_start(GTK_BOX(tb), tbb, false, false, 0);
        row(ble_, "Bluetooth TNC", tb, "A KISS TNC over Bluetooth LE (Mobilinkd, B.B. Link, \xE2\x80\xA6)");
        bind([this](const AppConfig &) { pendingTnc_ = false; },
             [this](AppConfig &c) {
                 if (!pendingTnc_) return;
                 c.tncName = pendingTncName_.c_str();
                 c.tncAddress = pendingTncAddr_.c_str();
                 c.tncAddressType = pendingTncType_;
             });
        switchField(ble_, "Connect automatically", &AppConfig::tncAutoConnect,
                    "At start, and again when the link drops");
        GtkWidget *adv = vbox(8);
        textField(adv, "KISS service UUID", &AppConfig::tncServiceUuid, 36);
        textField(adv, "Write characteristic", &AppConfig::tncWriteUuid, 36);
        textField(adv, "Notify characteristic", &AppConfig::tncNotifyUuid, 36,
                  "The defaults suit most TNCs (Mobilinkd, B.B. Link, CA2RXU)");
        GtkWidget *exp = gtk_expander_new("Advanced: BLE UUIDs");
        gtk_container_add(GTK_CONTAINER(exp), adv);
        gtk_box_pack_start(GTK_BOX(ble_), exp, false, false, 0);

        kissTcp_ = vbox(8);
        gtk_box_pack_start(GTK_BOX(b), kissTcp_, false, false, 0);
        textField(kissTcp_, "KISS host", &AppConfig::kissHost, 64, "Direwolf, soundmodem\xE2\x80\xA6");
        spinField(kissTcp_, "KISS port", 1, 65535, 1, 0, [](const AppConfig &c) { return (double)c.kissPort; },
                  [](AppConfig &c, double v) { c.kissPort = (uint16_t)v; });
        kissSerial_ = vbox(8);
        gtk_box_pack_start(GTK_BOX(b), kissSerial_, false, false, 0);
        textField(kissSerial_, "Serial device", &AppConfig::kissDevice, 64, "/dev/ttyUSB0, /dev/ttyACM0, /dev/rfcomm0");
        std::vector<std::string> bauds;
        for (uint32_t bd : kBauds) bauds.push_back(std::to_string(bd));
        comboField(kissSerial_, "Baud rate", bauds,
                   [](const AppConfig &c) {
                       for (int i = 0; i < (int)G_N_ELEMENTS(kBauds); ++i)
                           if (kBauds[i] == c.kissBaud) return i;
                       return 2;
                   },
                   [](AppConfig &c, int i) { c.kissBaud = kBauds[i]; });
    }

    void buildAprsIs() {
        GtkWidget *b;
        newCard("APRS-IS, iGate and digipeater", &b);
        switchField(b, "APRS-IS", &AppConfig::aprsIsEnabled, "Connect to the APRS internet system");
        textField(b, "Server", &AppConfig::aprsIsServer, 64);
        spinField(b, "Port", 1, 65535, 1, 0, [](const AppConfig &c) { return (double)c.aprsIsPort; },
                  [](AppConfig &c, double v) { c.aprsIsPort = (uint16_t)v; });
        pass_ = spinField(b, "Passcode", -1, 32767, 1, 0, [](const AppConfig &c) { return (double)c.aprsIsPasscode; },
                          [](AppConfig &c, double v) { c.aprsIsPasscode = (int32_t)v; });
        passHint_ = label("", "dim");
        addClass(passHint_, "small");
        gtk_box_pack_start(GTK_BOX(gtk_widget_get_parent(pass_)), passHint_, false, false, 0);
        textField(b, "Filter", &AppConfig::aprsIsFilter, 100, "m/50: everything within 50 km of you");
        switchField(b, "Gate RF to APRS-IS", &AppConfig::igateRfToIs, "Receive-only iGate");
        switchField(b, "Gate messages to RF", &AppConfig::igateIsToRfMsgs,
                    "Messages from APRS-IS for stations heard nearby on RF");
        switchField(b, "Digipeater", &AppConfig::digiEnabled, "Repeat WIDE1-1 packets (fill-in digi)");
    }

    void buildAppearance() {
        GtkWidget *b;
        newCard("Appearance", &b);
        comboField(b, "Theme", {"Dark", "Light"}, [](const AppConfig &c) { return (int)c.theme; },
                   [](AppConfig &c, int i) { c.theme = (UiTheme)i; });
        std::vector<std::string> sizes;
        for (int i = 0; i <= (int)TextSize::XLarge; ++i) sizes.push_back(textSizeLabel((TextSize)i));
        comboField(b, "Text size", sizes, [](const AppConfig &c) { return (int)c.textSize; },
                   [](AppConfig &c, int i) { c.textSize = (TextSize)i; });
        // Accent: a preset or any colour.
        GtkWidget *acc = hbox(6);
        accent_ = gtk_combo_box_text_new();
        for (int i = 0; i < kAccentPresetCount; ++i)
            gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(accent_), kAccentPresets[i].name);
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(accent_), "Custom");
        accentBtn_ = gtk_color_button_new();
        gtk_box_pack_start(GTK_BOX(acc), accent_, false, false, 0);
        gtk_box_pack_start(GTK_BOX(acc), accentBtn_, false, false, 0);
        onChanged(accent_, [this] {
            const int i = gtk_combo_box_get_active(GTK_COMBO_BOX(accent_));
            if (syncingAccent_ || i < 0 || i >= kAccentPresetCount) return;
            setAccentButton(kAccentPresets[i].rgb);
            suggestAccentText();
            markDirty();
        });
        g_signal_connect(accentBtn_, "color-set", G_CALLBACK(+[](GtkColorButton *, gpointer p) {
            auto *self = static_cast<SettingsPage *>(p);
            self->syncAccentPreset(self->accentRgb());
            self->suggestAccentText();
            self->markDirty();
        }), this);
        bind([this](const AppConfig &c) {
                 setAccentButton(c.accentColor);
                 syncAccentPreset(c.accentColor);
             },
             [this](AppConfig &c) { c.accentColor = accentRgb(); });
        row(b, "Accent colour", acc, "Buttons and highlights");
        accentText_ = comboField(b, "Button text", {"Dark", "White"},
                                 [](const AppConfig &c) { return c.accentLightText ? 1 : 0; },
                                 [](AppConfig &c, int i) { c.accentLightText = i == 1; },
                                 "Picking a colour chooses the one that reads best");
        comboField(b, "Units", {"Imperial (mi, mph, ft)", "Metric (km, km/h, m)"},
                   [](const AppConfig &c) { return (int)c.units; }, [](AppConfig &c, int i) { c.units = (Units)i; });
        switchField(b, "Spell check", &AppConfig::spellCheck, "Suggest fixes for misspelt words in messages");
    }

    uint32_t accentRgb() {
        GdkRGBA c;
        gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(accentBtn_), &c);
        return ((uint32_t)std::lround(c.red * 255) << 16) | ((uint32_t)std::lround(c.green * 255) << 8) |
               (uint32_t)std::lround(c.blue * 255);
    }
    void setAccentButton(uint32_t rgb) {
        GdkRGBA c = {((rgb >> 16) & 255) / 255.0, ((rgb >> 8) & 255) / 255.0, (rgb & 255) / 255.0, 1.0};
        gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(accentBtn_), &c);
    }
    void suggestAccentText() {
        gtk_combo_box_set_active(GTK_COMBO_BOX(accentText_), accentPrefersDarkText(accentRgb()) ? 0 : 1);
    }
    void syncAccentPreset(uint32_t rgb) {
        int idx = kAccentPresetCount;
        for (int i = 0; i < kAccentPresetCount; ++i)
            if (kAccentPresets[i].rgb == (rgb & 0xFFFFFF)) idx = i;
        syncingAccent_ = true;
        gtk_combo_box_set_active(GTK_COMBO_BOX(accent_), idx);
        syncingAccent_ = false;
    }

    void buildAlerts() {
        GtkWidget *b;
        newCard("Sounds and logging", &b);
        std::vector<std::string> sounds;
        for (int i = 0; i < kAlertSoundCount; ++i) sounds.push_back(alertSoundLabel((AlertSound)i));
        GtkWidget *snd = comboField(b, "Alert sound", sounds, [](const AppConfig &c) { return (int)c.alertSound; },
                                    [](AppConfig &c, int i) { c.alertSound = (AlertSound)i; });
        GtkWidget *prev = button("Preview", [snd] {
            const int i = gtk_combo_box_get_active(GTK_COMBO_BOX(snd));
            if (i >= 0) alertPreview((AlertSound)i);
        });
        gtk_box_pack_start(GTK_BOX(gtk_widget_get_parent(snd)), prev, false, false, 0);
        gtk_orientable_set_orientation(GTK_ORIENTABLE(gtk_widget_get_parent(snd)), GTK_ORIENTATION_HORIZONTAL);
        spinField(b, "Volume (%)", 0, 100, 10, 0, [](const AppConfig &c) { return (double)c.volumePct; },
                  [](AppConfig &c, double v) { c.volumePct = (uint8_t)(std::lround(v / 10) * 10); });
        switchField(b, "Packet log files", &AppConfig::sdLog,
                    "One file a day in " + czeroDataDir() + "/sd/platy/logs");
        switchField(b, "Log APRS-IS packets too", &AppConfig::sdLogIs);
    }

    void buildQuick() {
        GtkWidget *b;
        newCard("Quick messages", &b);
        for (size_t i = 0; i < AppConfig::kQuickMsgCount; ++i) {
            GtkWidget *e = gtk_entry_new();
            gtk_entry_set_max_length(GTK_ENTRY(e), 67);
            onChanged(e, [this] { markDirty(); });
            bind([e, i](const AppConfig &c) { gtk_entry_set_text(GTK_ENTRY(e), c.quickMsgs[i].c_str()); },
                 [e, i](AppConfig &c) { c.quickMsgs[i] = entryText(e).c_str(); });
            row(b, std::to_string(i + 1), e);
        }
    }

    static int nearestAge(int v) {
        int best = 0;
        for (int i = 1; i < kMonitorAgeCount; ++i)
            if (std::abs(kMonitorAgeSecs[i] - v) < std::abs(kMonitorAgeSecs[best] - v)) best = i;
        return best;
    }

    // Settings for the LCD app on the CardputerZero's own screen.
    void buildLcd() {
        GtkWidget *b;
        newCard("LCD app", &b);
        spinField(b, "Brightness (%)", 4, 100, 5, 0,
                  [](const AppConfig &c) { return std::round(c.brightness * 100.0 / 255); },
                  [](AppConfig &c, double v) { c.brightness = (uint8_t)std::clamp(std::lround(v * 255 / 100), 10L, 255L); },
                  "The CardputerZero's screen");
        std::vector<std::string> ages;
        for (int i = 0; i < kMonitorAgeCount; ++i) {
            const int s = kMonitorAgeSecs[i];
            ages.push_back(s < 60 ? std::to_string(s) + " s"
                                  : std::to_string(s / 60) + " min" + (s % 60 ? " " + std::to_string(s % 60) + " s" : ""));
        }
        comboField(b, "Monitor age refresh", ages,
                   [](const AppConfig &c) { return nearestAge(c.monitorAgeSecs); },
                   // A value between stops (set over the web API) stays unless the choice changes.
                   [](AppConfig &c, int i) {
                       if (i != nearestAge(c.monitorAgeSecs)) c.monitorAgeSecs = kMonitorAgeSecs[i];
                   },
                   "How often its Monitor updates packet ages");
    }

    void buildNetwork() {
        GtkWidget *b;
        newCard("Network and time", &b);
        switchField(b, "Networking", &AppConfig::wifiEnabled,
                    "Off: no APRS-IS, map tiles or web config. Wi-Fi itself is set up in the system's network settings.");
        textField(b, "Hostname", &AppConfig::hostname, 32);
        textField(b, "Web config password", &AppConfig::adminPassword, 64,
                  "For the web config on port " + std::to_string(WEB_PORT) + "; empty for none", false, true);
        std::vector<std::string> tzs;
        for (int i = 0; i < kTzPresetCount; ++i) tzs.push_back(kTzPresets[i].name);
        tzs.push_back("Other (POSIX TZ below)");
        tzPreset_ = gtk_combo_box_text_new();
        for (const std::string &t : tzs) gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(tzPreset_), t.c_str());
        row(b, "Time zone", tzPreset_);
        tz_ = textField(b, "POSIX TZ", &AppConfig::timezone, 64, "e.g. EST5EDT,M3.2.0,M11.1.0");
        onChanged(tzPreset_, [this] {
            const int i = gtk_combo_box_get_active(GTK_COMBO_BOX(tzPreset_));
            if (syncingTz_ || i < 0 || i >= kTzPresetCount) return;
            gtk_entry_set_text(GTK_ENTRY(tz_), kTzPresets[i].tz);
        });
        onChanged(tz_, [this] { syncTz(); });
    }

    void syncTz() {
        const std::string v = entryText(tz_);
        int idx = kTzPresetCount;
        for (int i = 0; i < kTzPresetCount; ++i)
            if (v == kTzPresets[i].tz) idx = i;
        syncingTz_ = true;
        gtk_combo_box_set_active(GTK_COMBO_BOX(tzPreset_), idx);
        syncingTz_ = false;
    }

    void buildAbout() {
        GtkWidget *b;
        newCard("About", &b);
        GtkWidget *l = label(std::string(APP_NAME " ") + APP_VERSION + "\nData: " + czeroDataDir() +
                             "\nThe LCD app and this one share their settings, messages and logs; one runs at a time.");
        gtk_label_set_selectable(GTK_LABEL(l), true);
        gtk_box_pack_start(GTK_BOX(b), l, false, false, 0);
    }

    // ── Behaviour ──────────────────────────────────────────────────────────
    void load() {
        loading_ = true;
        for (Binding &bd : binds_) bd.load(g_config);
        syncTz();
        loading_ = false;
        dirty_ = false;
        updateVisibility();
    }

    AppConfig collect() {
        AppConfig next = g_config;
        for (Binding &bd : binds_) bd.store(next);
        return next;
    }

    int32_t scratchPasscode() {
        AppConfig c;
        c.callsign = entryText(call_).c_str();
        c.aprsIsPasscode = -1;
        return c.effectivePasscode();
    }

    void save() {
        const AppConfig next = collect();
        const std::string err = applyConfig(next);
        if (!err.empty()) {
            banner(err, true);
            return;
        }
        pendingTnc_ = false;
        dirty_ = false;
        banner("Settings saved");
        load();
    }

    void updateVisibility() {
        const int link = gtk_combo_box_get_active(GTK_COMBO_BOX(rfLink_));
        gtk_widget_set_visible(lora_, link == (int)RfLink::Lora);
        gtk_widget_set_visible(ble_, link == (int)RfLink::Ble);
        gtk_widget_set_visible(kissTcp_, link == (int)RfLink::KissTcp);
        gtk_widget_set_visible(kissSerial_, link == (int)RfLink::KissSerial);
        const int mode = gtk_combo_box_get_active(GTK_COMBO_BOX(beaconMode_));
        gtk_widget_set_visible(fixed_, mode == 2);
        gtk_widget_set_visible(smart_, mode == 1 && smartOn());
        gtk_widget_set_sensitive(scanBtn_, !bleScanUntil_);
    }

    bool smartOn() { return gtk_switch_get_active(GTK_SWITCH(smartSw_)); }

    void showScanResults() {
        gtk_widget_set_sensitive(scanBtn_, true);
        const std::vector<BleScanResult> res = g_ble.scanResults();
        if (res.empty()) {
            banner("No Bluetooth devices found. Is the TNC on and in range?", true);
            return;
        }
        GtkWidget *d = gtk_dialog_new_with_buttons("Choose a TNC", window(),
                                                   (GtkDialogFlags)(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
                                                   "Cancel", GTK_RESPONSE_CANCEL, "Choose", GTK_RESPONSE_OK, nullptr);
        gtk_window_set_default_size(GTK_WINDOW(d), 380, 320);
        GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(d));
        GtkWidget *list = gtk_list_box_new();
        addClass(list, "platy-list");
        for (const BleScanResult &r : res) {
            GtkWidget *row = gtk_list_box_row_new();
            std::string t = std::string(r.name.length() ? r.name.c_str() : "(no name)") + "\n" + r.address.c_str() +
                            "  " + std::to_string(r.rssi) + " dBm" + (r.kissService ? "  KISS" : "");
            gtk_container_add(GTK_CONTAINER(row), label(t, r.kissService ? "bold" : nullptr));
            gtk_list_box_insert(GTK_LIST_BOX(list), row, -1);
        }
        g_signal_connect(list, "row-activated", G_CALLBACK(+[](GtkListBox *, GtkListBoxRow *, gpointer dlg) {
            gtk_dialog_response(GTK_DIALOG(dlg), GTK_RESPONSE_OK);
        }), d);
        gtk_box_pack_start(GTK_BOX(area), scrolled(list), true, true, 0);
        gtk_widget_show_all(area);
        const int r = gtk_dialog_run(GTK_DIALOG(d));
        GtkListBoxRow *sel = gtk_list_box_get_selected_row(GTK_LIST_BOX(list));
        if (r == GTK_RESPONSE_OK && sel) {
            const BleScanResult &pick = res[gtk_list_box_row_get_index(sel)];
            pendingTnc_ = true;
            pendingTncName_ = pick.name.c_str();
            pendingTncAddr_ = pick.address.c_str();
            pendingTncType_ = pick.addressType;
            markDirty();
            banner("Save to connect to " + std::string(pick.name.length() ? pick.name.c_str() : pick.address.c_str()));
        }
        gtk_widget_destroy(d);
    }

    GtkWidget *root_, *form_, *scroll_, *dirtyLbl_, *saveBtn_, *revertBtn_;
    GtkWidget *stationCard_, *rfCard_;
    GtkWidget *call_, *symPreset_, *symTable_, *symCode_;
    GtkWidget *beaconMode_, *interval_, *fixed_, *lat_, *lon_, *smart_, *smartSw_ = nullptr;
    GtkWidget *rfLink_, *lora_, *ble_, *kissTcp_, *kissSerial_, *tncLbl_, *scanBtn_;
    GtkWidget *pass_, *passHint_;
    GtkWidget *accent_, *accentBtn_, *accentText_;
    GtkWidget *tzPreset_, *tz_;
    std::vector<GtkWidget *> rows_, rowLabels_;
    std::vector<Binding> binds_;
    bool loading_ = false, dirty_ = false, wide_ = true;
    bool syncingSym_ = false, syncingAccent_ = false, syncingTz_ = false;
    uint32_t bleScanUntil_ = 0;
    bool pendingTnc_ = false;
    std::string pendingTncName_, pendingTncAddr_;
    uint8_t pendingTncType_ = 0;
};

}  // namespace

Page *makeSettingsPage() { return new SettingsPage(); }

}  // namespace gapp
