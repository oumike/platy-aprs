// SPDX-License-Identifier: GPL-3.0-or-later
#include "gapp.h"

#include <Arduino.h>

#include <algorithm>
#include <ctime>
#include <memory>

#include "hal/gps.h"
#include "net/aprs_is.h"
#include "net/wifi_manager.h"
#include "services/data_store.h"
#include "services/messages.h"
#include "transport/ble_kiss.h"
#include "transport/kiss_host.h"
#include "transport/lora_aprs.h"
#include "util/geo.h"
#include "version.h"

namespace gapp {
namespace {

constexpr int kWideMin = 720;   // px: below this the sidebar shrinks to its icons
constexpr int kRailMin = 400;   // px: and below this it slides over the page from ☰
constexpr int kClockMin = 460;  // px: below this the header drops the clock

struct Frame {
    GtkWidget *win = nullptr;
    GtkWidget *menuBtn = nullptr, *backBtn = nullptr, *title = nullptr, *status = nullptr;
    GtkWidget *bannerRev = nullptr, *bannerLbl = nullptr;
    guint bannerTimer = 0;
    GtkWidget *sidebar = nullptr;       // the list box (in a scrolled window)
    GtkWidget *sideBox = nullptr;       // the whole sidebar, which moves between:
    GtkWidget *dockSlot = nullptr;      // its place beside the page
    GtkWidget *overlayRev = nullptr;    // and, narrowest, over the page
    GtkWidget *overlaySlot = nullptr;
    GtkWidget *version = nullptr;
    std::vector<GtkWidget *> sideLabels, sideIcons, sideRows;
    int wantWidth = 0;                  // the width asked for when the layout last flipped
    GtkWidget *stack = nullptr;
    GtkWidget *badge = nullptr;         // unread count on Messages: beside its name
    GtkWidget *railBadge = nullptr;     // and on its icon, when narrow
    GtkCssProvider *css = nullptr;
    Page *pages[(int)Section::Count] = {};
    Section cur = Section::Home;
    enum Mode { Tiny, Rail, Wide } mode = Wide;
    bool wide = true;                   // mode == Wide
    bool laidOut = false;
    int width = 0;
    // What restyle depends on, to notice changes made in the web config.
    UiTheme theme;
    uint32_t accent = 0;
    bool accentLight = false;
    TextSize textSize;
    Units units;
};
Frame F;
Palette s_pal;

const char *const kSectionName[] = {"Home", "Messages", "Stations", "Monitor", "Map", "Settings"};
const char *const kSectionIcon[] = {"go-home-symbolic", "mail-unread-symbolic", "system-users-symbolic",
                                    "utilities-terminal-symbolic", "mark-location-symbolic",
                                    "preferences-system-symbolic"};

void makePalette() {
    const bool light = g_config.theme == UiTheme::Light;
    Palette p;
    if (light) {
        p = {0xdde0e4, 0xc6ccd3, 0xf2f4f6, 0x1d2430, 0x5f6b7a, 0, 0, 0x1f9d55, 0xc77700, 0xd32f2f, 0x1565c0};
    } else {
        p = {0x2f2519, 0x4a3f35, 0x3b3127, 0xede6df, 0x9aa4b2, 0, 0, 0x4cd07d, 0xffb347, 0xff5c5c, 0x3fa7ff};
    }
    p.accent = g_config.accentColor & 0xFFFFFF;
    p.accentText = g_config.accentLightText ? 0xffffff : 0x111111;
    s_pal = p;
}

void loadCss() {
    makePalette();
    const Palette &p = s_pal;
    const std::string bg = colorHex(p.bg), bar = colorHex(p.bar), card = colorHex(p.card), text = colorHex(p.text),
                      dim = colorHex(p.dim), acc = colorHex(p.accent), accT = colorHex(p.accentText),
                      green = colorHex(p.green), amber = colorHex(p.amber), red = colorHex(p.red), out = colorHex(p.out);
    const int px = fontPx();
    std::string css;
    css += "window.platy, window.platy dialog, dialog.platy { background-color: " + bg + "; color: " + text +
           "; font-size: " + std::to_string(px) + "px; }\n";
    css += ".platy-header { background-color: " + bar + "; padding: 3px 6px; }\n";
    css += ".platy-header button { padding: 2px 8px; min-height: 0; }\n";
    css += ".platy-title { font-weight: bold; font-size: 1.1em; }\n";
    css += ".platy-sidebar, .platy-sidebar list { background-color: " + bar + "; }\n";
    css += ".platy-sidebar row { padding: 9px 14px; color: " + text + "; }\n";
    css += ".platy-sidebar row:selected { background-color: " + acc + "; color: " + accT + "; }\n";
    css += ".platy-sidebar row:selected label, .platy-sidebar row:selected image { color: " + accT + "; }\n";
    css += ".platy-sidebar.rail row { padding: 8px 10px; }\n";
    css += ".platy-overlay-sidebar { box-shadow: 4px 0 12px rgba(0,0,0,0.45); }\n";
    css += ".platy-page { background-color: " + bg + "; }\n";
    css += ".card { background-color: " + card + "; border-radius: 8px; padding: 10px 12px; }\n";
    css += ".card-title { font-weight: bold; color: " + dim + "; font-size: 0.85em; }\n";
    css += ".dim { color: " + dim + "; }\n";
    css += ".green { color: " + green + "; }\n.amber { color: " + amber + "; }\n.red { color: " + red + "; }\n";
    css += ".out { color: " + out + "; }\n";
    css += ".bold { font-weight: bold; }\n.big { font-size: 1.35em; font-weight: bold; }\n";
    css += ".small { font-size: 0.85em; }\n";
    css += ".mono { font-family: monospace; }\n";
    css += ".badge { background-color: " + amber + "; color: #111111; border-radius: 9px; padding: 0 6px;"
           " font-weight: bold; font-size: 0.85em; }\n";
    css += ".rail-badge { font-size: 0.7em; padding: 0 4px; border-radius: 7px; }\n";
    css += ".banner { background-color: " + acc + "; color: " + accT + "; padding: 6px 12px; }\n";
    css += ".banner.error { background-color: " + red + "; color: #ffffff; }\n";
    css += "button.accent { background-image: none; background-color: " + acc + "; color: " + accT +
           "; border-color: shade(" + acc + ", 0.8); text-shadow: none; }\n";
    css += "button.accent label { color: " + accT + "; }\n";
    css += "button.accent:disabled { opacity: 0.5; }\n";
    css += ".bubble-in { background-color: " + card + "; border-radius: 12px; padding: 6px 10px; }\n";
    css += ".bubble-out { background-color: alpha(" + acc + ", 0.28); border-radius: 12px; padding: 6px 10px; }\n";
    css += ".platy-list, .platy-list row { background-color: " + bg + "; }\n";
    css += ".platy-list row { padding: 6px 10px; border-bottom: 1px solid alpha(" + dim + ", 0.18); color: " + text +
           "; }\n";
    // Not left to the system theme, which may not follow Platy's dark mode.
    css += ".platy-list row label:not(.dim):not(.badge):not(.green):not(.amber):not(.red):not(.out) { color: " +
           text + "; }\n";
    css += ".platy-list row:selected { background-color: alpha(" + acc + ", 0.35); color: " + text + "; }\n";
    css += ".platy-list row:selected label { color: " + text + "; }\n";
    css += ".platy-list row:selected label.dim { color: " + dim + "; }\n";
    css += "textview.monitor, textview.monitor text { background-color: " + bg + "; color: " + text +
           "; font-family: monospace; }\n";
    css += ".map-bar { background-color: alpha(" + bar + ", 0.85); border-radius: 6px; padding: 2px; }\n";
    if (!F.css) {
        F.css = gtk_css_provider_new();
        gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(F.css),
                                                  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    }
    gtk_css_provider_load_from_data(F.css, css.c_str(), -1, nullptr);
    g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme",
                 g_config.theme == UiTheme::Dark, nullptr);
    F.theme = g_config.theme;
    F.accent = g_config.accentColor;
    F.accentLight = g_config.accentLightText;
    F.textSize = g_config.textSize;
    F.units = g_config.units;
}

void restyleAll() {
    loadCss();
    for (Page *p : F.pages)
        if (p) p->restyle();
}

Page *curPage() { return F.pages[(int)F.cur]; }

void updateHeader() {
    Page *p = curPage();
    gtk_label_set_text(GTK_LABEL(F.title), p ? p->title().c_str() : APP_NAME);
    gtk_widget_set_visible(F.backBtn, p && p->canBack());
    gtk_widget_set_visible(F.menuBtn, F.mode == Frame::Tiny);
}

Frame::Mode modeFor(int width) {
    return width >= kWideMin ? Frame::Wide : width >= kRailMin ? Frame::Rail : Frame::Tiny;
}

void showOverlaySidebar(bool show) {
    gtk_revealer_set_reveal_child(GTK_REVEALER(F.overlayRev), show);
    // A hidden revealer still takes the clicks over its area on some themes.
    if (show) gtk_widget_show(F.overlayRev);
}

void moveSidebar(GtkWidget *to) {
    GtkWidget *parent = gtk_widget_get_parent(F.sideBox);
    if (parent == to) return;
    g_object_ref(F.sideBox);
    if (parent) gtk_container_remove(GTK_CONTAINER(parent), F.sideBox);
    gtk_box_pack_start(GTK_BOX(to), F.sideBox, true, true, 0);
    g_object_unref(F.sideBox);
    gtk_widget_show(F.sideBox);
}

void showBadges() {
    const uint32_t unread = messagesUnread();
    const std::string n = std::to_string(unread);
    gtk_widget_set_visible(F.badge, unread > 0 && F.mode != Frame::Rail);
    gtk_widget_set_visible(F.railBadge, unread > 0 && F.mode == Frame::Rail);
    setText(F.badge, n);
    setText(F.railBadge, n);
}

// Wide: icons and names. Narrower: a rail of icons, named by their tooltips.
// Narrowest: icons and names again, sliding over the page from the ☰ button.
void layoutSidebar() {
    const bool rail = F.mode == Frame::Rail;
    if (F.mode == Frame::Tiny) {
        moveSidebar(F.overlaySlot);
        gtk_widget_hide(F.dockSlot);
    } else {
        moveSidebar(F.dockSlot);
        gtk_widget_show(F.dockSlot);
        gtk_widget_hide(F.overlayRev);
    }
    gtk_revealer_set_reveal_child(GTK_REVEALER(F.overlayRev), false);
    for (GtkWidget *l : F.sideLabels) gtk_widget_set_visible(l, !rail);
    for (GtkWidget *i : F.sideIcons) gtk_image_set_pixel_size(GTK_IMAGE(i), rail ? 22 : 16);
    for (GtkWidget *r : F.sideRows) gtk_widget_set_has_tooltip(r, rail);
    // Room at each icon's top right, where Messages shows its count; on all
    // of them so the icons line up.
    for (GtkWidget *i : F.sideIcons) {
        gtk_widget_set_margin_start(i, rail ? 4 : 0);
        gtk_widget_set_margin_end(i, rail ? 4 : 0);
        gtk_widget_set_margin_top(i, rail ? 4 : 0);
    }
    gtk_widget_set_visible(F.version, !rail);
    gtk_widget_set_size_request(F.sideBox, rail ? -1 : 190, -1);
    if (rail) addClass(F.sideBox, "rail");
    else removeClass(F.sideBox, "rail");
    showBadges();
}

void applyLayout() {
    layoutSidebar();
    for (Page *p : F.pages)
        if (p) p->layout(F.wide);
    updateHeader();
}

gboolean relayoutIdle(gpointer) {
    const Frame::Mode m = modeFor(F.width);
    if (m != F.mode || !F.laidOut) {
        const bool shrank = m < F.mode;
        F.mode = m;
        F.wide = m == Frame::Wide;
        F.laidOut = true;
        applyLayout();
        // Without a window manager to hold it, GTK grows the window back to
        // the wider layout's minimum before this runs: give it the width asked for.
        if (shrank && F.wantWidth > 0 && F.wantWidth < F.width) {
            int cw, ch;
            gtk_window_get_size(GTK_WINDOW(F.win), &cw, &ch);
            gtk_window_resize(GTK_WINDOW(F.win), F.wantWidth, ch);
        }
    }
    return G_SOURCE_REMOVE;
}

void setWidth(int width) {
    if (width == F.width && F.laidOut) return;
    const bool crossed = modeFor(width) != modeFor(F.width) || !F.laidOut;
    if (crossed) F.wantWidth = width;
    F.width = width;
    // Not here: changing the widget tree during an allocation is undefined.
    if (crossed) g_idle_add(relayoutIdle, nullptr);
}

// The window's real size, which is what the layout follows: the wide layout
// needs more room than the narrow one, so the allocation alone never drops
// below the wide minimum when the window manager shrinks the window.
gboolean onConfigure(GtkWidget *, GdkEventConfigure *e, gpointer) {
    setWidth(e->width);
    return false;
}

std::string statusMarkup() {
    auto span = [](const char *cls, const std::string &t) {
        uint32_t c = s_pal.dim;
        if (!strcmp(cls, "green")) c = s_pal.green;
        else if (!strcmp(cls, "amber")) c = s_pal.amber;
        else if (!strcmp(cls, "red")) c = s_pal.red;
        char *esc = g_markup_escape_text(t.c_str(), -1);
        std::string s = "<span foreground=\"" + colorHex(c) + "\">" + esc + "</span>";
        g_free(esc);
        return s;
    };
    std::string m;
    switch (g_config.rfLink) {
    case RfLink::Lora: {
        const LoraStatus s = g_lora.status();
        m += span(s.state == LoraState::Failed ? "red" : (s.state == LoraState::Off ? "dim" : "green"), "LoRa");
        break;
    }
    case RfLink::Ble: {
        const BleStatus s = g_ble.status();
        m += span(s.state == BleState::Connected ? "green" : (s.state == BleState::Connecting ? "amber" : "dim"),
                  "BLE");
        break;
    }
    case RfLink::KissTcp:
    case RfLink::KissSerial: {
        const KissHostStatus s = g_kissHost.status();
        m += span(s.state == KissHostState::Connected ? "green"
                  : s.state == KissHostState::Connecting ? "amber" : "red", "KISS");
        break;
    }
    case RfLink::Off:
        m += span("dim", "RF off");
        break;
    }
    if (g_config.aprsIsEnabled) {
        const AprsIsStatus s = aprsIsStatus();
        m += "  " + span(s.connected ? (s.verified ? "green" : "amber") : "red", "IS");
    }
    if (g_config.gpsEnabled) {
        const GpsFix f = gpsFix();
        m += "  " + span(f.valid ? "green" : (f.alive ? "amber" : "red"), "GPS");
    }
    if (F.width >= kClockMin || F.wide) {
        const time_t now = time(nullptr);
        if (now > 1600000000) {
            char buf[16];
            struct tm tm;
            localtime_r(&now, &tm);
            strftime(buf, sizeof(buf), "%H:%M", &tm);
            m += "  ";
            m += buf;
        }
    }
    return m;
}

gboolean onTick(gpointer) {
    if (F.theme != g_config.theme || F.accent != g_config.accentColor || F.accentLight != g_config.accentLightText ||
        F.textSize != g_config.textSize || F.units != g_config.units)
        restyleAll();
    const std::string m = statusMarkup();
    const char *old = gtk_label_get_label(GTK_LABEL(F.status));
    if (!old || m != old) gtk_label_set_markup(GTK_LABEL(F.status), m.c_str());
    showBadges();
    if (Page *p = curPage()) p->tick();
    updateHeader();
    if (gtk_window_is_active(GTK_WINDOW(F.win))) gtk_window_set_urgency_hint(GTK_WINDOW(F.win), false);
    return G_SOURCE_CONTINUE;
}

void onIncoming(const ChatMsg &m) {
    banner(std::string("Message from ") + m.peer + ": " + m.text);
    if (!gtk_window_is_active(GTK_WINDOW(F.win))) gtk_window_set_urgency_hint(GTK_WINDOW(F.win), true);
}

gboolean hideBanner(gpointer) {
    gtk_revealer_set_reveal_child(GTK_REVEALER(F.bannerRev), false);
    F.bannerTimer = 0;
    return G_SOURCE_REMOVE;
}

GtkWidget *buildSidebar() {
    F.sidebar = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(F.sidebar), GTK_SELECTION_BROWSE);
    for (int i = 0; i < (int)Section::Count; ++i) {
        GtkWidget *row = hbox(10);
        // The icon, with room at its top right for the unread count when narrow.
        GtkWidget *ico = gtk_overlay_new();
        GtkWidget *img = gtk_image_new_from_icon_name(kSectionIcon[i], GTK_ICON_SIZE_MENU);
        gtk_container_add(GTK_CONTAINER(ico), img);
        F.sideIcons.push_back(img);
        gtk_box_pack_start(GTK_BOX(row), ico, false, false, 0);
        GtkWidget *l = label(kSectionName[i], nullptr, false);
        gtk_label_set_xalign(GTK_LABEL(l), 0);
        gtk_widget_set_no_show_all(l, true);
        F.sideLabels.push_back(l);
        gtk_box_pack_start(GTK_BOX(row), l, true, true, 0);
        if (i == (int)Section::Messages) {
            F.badge = label("0", "badge", false);
            gtk_widget_set_no_show_all(F.badge, true);
            gtk_widget_set_valign(F.badge, GTK_ALIGN_CENTER);
            gtk_box_pack_end(GTK_BOX(row), F.badge, false, false, 0);
            F.railBadge = label("0", "badge", false);
            addClass(F.railBadge, "rail-badge");
            gtk_widget_set_no_show_all(F.railBadge, true);
            gtk_widget_set_halign(F.railBadge, GTK_ALIGN_END);
            gtk_widget_set_valign(F.railBadge, GTK_ALIGN_START);
            gtk_overlay_add_overlay(GTK_OVERLAY(ico), F.railBadge);
        }
        gtk_widget_set_tooltip_text(row, kSectionName[i]);
        gtk_list_box_insert(GTK_LIST_BOX(F.sidebar), row, -1);
        F.sideRows.push_back(row);
    }
    g_signal_connect(F.sidebar, "row-activated", G_CALLBACK(+[](GtkListBox *, GtkListBoxRow *row, gpointer) {
        section((Section)gtk_list_box_row_get_index(row));
        if (F.mode == Frame::Tiny) showOverlaySidebar(false);
    }), nullptr);
    GtkWidget *box = vbox(0);
    addClass(box, "platy-sidebar");
    GtkWidget *sc = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sc), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(sc), F.sidebar);
    gtk_box_pack_start(GTK_BOX(box), sc, true, true, 0);
    GtkWidget *ver = label(std::string(APP_NAME " ") + APP_VERSION, "dim", false);
    addClass(ver, "small");
    gtk_widget_set_margin_bottom(ver, 6);
    gtk_widget_set_margin_start(ver, 14);
    gtk_label_set_xalign(GTK_LABEL(ver), 0);
    gtk_widget_set_no_show_all(ver, true);
    gtk_box_pack_end(GTK_BOX(box), ver, false, false, 0);
    F.version = ver;
    F.sideBox = box;
    return box;
}

GtkWidget *buildHeader() {
    GtkWidget *h = hbox(4);
    addClass(h, "platy-header");
    F.menuBtn = gtk_button_new_from_icon_name("open-menu-symbolic", GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(F.menuBtn, "Sections");
    gtk_widget_set_no_show_all(F.menuBtn, true);
    onClicked(F.menuBtn, [] {
        showOverlaySidebar(!gtk_revealer_get_reveal_child(GTK_REVEALER(F.overlayRev)));
    });
    F.backBtn = gtk_button_new_from_icon_name("go-previous-symbolic", GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(F.backBtn, "Back (Esc)");
    gtk_widget_set_no_show_all(F.backBtn, true);
    onClicked(F.backBtn, [] {
        if (Page *p = curPage()) p->back();
        updateHeader();
    });
    F.title = label(APP_NAME, "platy-title", false);
    gtk_label_set_ellipsize(GTK_LABEL(F.title), PANGO_ELLIPSIZE_END);
    gtk_label_set_xalign(GTK_LABEL(F.title), 0);
    F.status = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(F.status), 1);
    gtk_box_pack_start(GTK_BOX(h), F.menuBtn, false, false, 0);
    gtk_box_pack_start(GTK_BOX(h), F.backBtn, false, false, 0);
    gtk_box_pack_start(GTK_BOX(h), F.title, true, true, 4);
    gtk_box_pack_end(GTK_BOX(h), F.status, false, false, 4);
    return h;
}

gboolean onKey(GtkWidget *, GdkEventKey *e, gpointer) {
    const bool ctrl = e->state & GDK_CONTROL_MASK;
    if (e->keyval == GDK_KEY_Escape) {
        if (F.mode == Frame::Tiny && gtk_revealer_get_reveal_child(GTK_REVEALER(F.overlayRev))) {
            showOverlaySidebar(false);
            return true;
        }
        if (Page *p = curPage(); p && p->canBack()) {
            p->back();
            updateHeader();
            return true;
        }
    }
    if (ctrl && e->keyval >= GDK_KEY_1 && e->keyval < GDK_KEY_1 + (int)Section::Count) {
        section((Section)(e->keyval - GDK_KEY_1));
        return true;
    }
    if (ctrl && (e->keyval == GDK_KEY_q || e->keyval == GDK_KEY_Q)) {
        gtk_widget_destroy(F.win);
        return true;
    }
    return false;
}

}  // namespace

std::string colorHex(uint32_t rgb) {
    char b[8];
    snprintf(b, sizeof(b), "#%06x", (unsigned)(rgb & 0xFFFFFF));
    return b;
}

const Palette &palette() { return s_pal; }

int fontPx() {
    switch (g_config.textSize) {
    case TextSize::Small: return 12;
    case TextSize::Large: return 17;
    case TextSize::XLarge: return 20;
    default: return 14;
    }
}

void section(Section s, const std::string &arg) {
    if ((int)s < 0 || s >= Section::Count) return;
    F.cur = s;
    Page *p = curPage();
    gtk_stack_set_visible_child(GTK_STACK(F.stack), p->widget());
    GtkListBoxRow *row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(F.sidebar), (int)s);
    if (row && gtk_list_box_get_selected_row(GTK_LIST_BOX(F.sidebar)) != row)
        gtk_list_box_select_row(GTK_LIST_BOX(F.sidebar), row);
    p->shown();
    if (!arg.empty()) p->open(arg);
    p->tick();
    updateHeader();
}

Section currentSection() { return F.cur; }
void retitle() { if (F.win) updateHeader(); }
bool wide() { return F.wide; }
GtkWindow *window() { return GTK_WINDOW(F.win); }

void banner(const std::string &text, bool error) {
    if (!F.bannerLbl) return;
    gtk_label_set_text(GTK_LABEL(F.bannerLbl), text.c_str());
    GtkWidget *box = gtk_bin_get_child(GTK_BIN(F.bannerRev));
    if (error) addClass(box, "error");
    else removeClass(box, "error");
    gtk_revealer_set_reveal_child(GTK_REVEALER(F.bannerRev), true);
    if (F.bannerTimer) g_source_remove(F.bannerTimer);
    F.bannerTimer = g_timeout_add(error ? 6000 : 4000, hideBanner, nullptr);
}

std::string applyConfig(const AppConfig &nextIn) {
    AppConfig next = nextIn;
    const String problem = configValidate(next);
    if (problem.length()) return problem.c_str();
    const bool wifiChanged = next.wifiSsid != g_config.wifiSsid || next.wifiPassword != g_config.wifiPassword ||
                             next.hostname != g_config.hostname || next.wifiEnabled != g_config.wifiEnabled;
    const bool tzChanged = next.timezone != g_config.timezone;
    const bool tncChanged = next.tncAddress != g_config.tncAddress ||
                            next.tncAddressType != g_config.tncAddressType ||
                            next.tncServiceUuid != g_config.tncServiceUuid ||
                            next.tncWriteUuid != g_config.tncWriteUuid ||
                            next.tncNotifyUuid != g_config.tncNotifyUuid ||
                            next.tncAutoConnect != g_config.tncAutoConnect || next.rfLink != g_config.rfLink;
    const bool loraChanged = next.rfLink != g_config.rfLink || next.loraFreqMhz != g_config.loraFreqMhz ||
                             next.loraSf != g_config.loraSf || next.loraBwKhz != g_config.loraBwKhz ||
                             next.loraCr != g_config.loraCr || next.loraPowerDbm != g_config.loraPowerDbm;
    const bool kissChanged = next.rfLink != g_config.rfLink || next.kissHost != g_config.kissHost ||
                             next.kissPort != g_config.kissPort || next.kissDevice != g_config.kissDevice ||
                             next.kissBaud != g_config.kissBaud;
    std::swap(g_config, next);
    if (!configSave()) {
        std::swap(g_config, next);   // all or nothing
        return "Could not write the config file";
    }
    if (tzChanged) {
        setenv("TZ", g_config.timezone.c_str(), 1);
        tzset();
    }
    if (wifiChanged) {
        if (next.wifiEnabled != g_config.wifiEnabled) wifiSetEnabled(g_config.wifiEnabled);
        wifiApplyConfig();
    }
    if (tncChanged) g_ble.reconfigure();
    if (loraChanged) g_lora.reconfigure();
    if (kissChanged) g_kissHost.reconfigure();
    restyleAll();
    return "";
}

bool confirm(const std::string &question, const std::string &yes) {
    GtkWidget *d = gtk_message_dialog_new(window(), GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE,
                                          "%s", question.c_str());
    gtk_dialog_add_button(GTK_DIALOG(d), "Cancel", GTK_RESPONSE_CANCEL);
    gtk_dialog_add_button(GTK_DIALOG(d), yes.c_str(), GTK_RESPONSE_OK);
    gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
    const int r = gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
    return r == GTK_RESPONSE_OK;
}

bool askText(const std::string &title, const std::string &prompt, std::string &text, int maxLen) {
    GtkWidget *d = gtk_dialog_new_with_buttons(title.c_str(), window(),
                                               (GtkDialogFlags)(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
                                               "Cancel", GTK_RESPONSE_CANCEL, "OK", GTK_RESPONSE_OK, nullptr);
    gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
    GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(d));
    gtk_container_set_border_width(GTK_CONTAINER(area), 12);
    gtk_box_set_spacing(GTK_BOX(area), 8);
    gtk_box_pack_start(GTK_BOX(area), label(prompt), false, false, 0);
    GtkWidget *e = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(e), text.c_str());
    if (maxLen > 0) gtk_entry_set_max_length(GTK_ENTRY(e), maxLen);
    gtk_entry_set_activates_default(GTK_ENTRY(e), true);
    gtk_box_pack_start(GTK_BOX(area), e, false, false, 0);
    gtk_widget_show_all(area);
    const int r = gtk_dialog_run(GTK_DIALOG(d));
    if (r == GTK_RESPONSE_OK) text = entryText(e);
    gtk_widget_destroy(d);
    return r == GTK_RESPONSE_OK;
}

void info(const std::string &title, const std::string &text) {
    GtkWidget *d = gtk_message_dialog_new(window(), GTK_DIALOG_MODAL, GTK_MESSAGE_INFO, GTK_BUTTONS_OK, "%s",
                                          title.c_str());
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", text.c_str());
    gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
}

GtkWidget *label(const std::string &text, const char *cssClass, bool wrap) {
    GtkWidget *l = gtk_label_new(text.c_str());
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    if (wrap) {
        gtk_label_set_line_wrap(GTK_LABEL(l), true);
        gtk_label_set_line_wrap_mode(GTK_LABEL(l), PANGO_WRAP_WORD_CHAR);
    }
    if (cssClass) addClass(l, cssClass);
    return l;
}

void setText(GtkWidget *l, const std::string &text) {
    const char *old = gtk_label_get_text(GTK_LABEL(l));
    if (!old || text != old) gtk_label_set_text(GTK_LABEL(l), text.c_str());
}

GtkWidget *button(const std::string &text, std::function<void()> onClick, const char *cssClass) {
    GtkWidget *b = gtk_button_new_with_label(text.c_str());
    if (cssClass) addClass(b, cssClass);
    if (onClick) onClicked(b, std::move(onClick));
    return b;
}

void addClass(GtkWidget *w, const char *c) { gtk_style_context_add_class(gtk_widget_get_style_context(w), c); }
void removeClass(GtkWidget *w, const char *c) {
    gtk_style_context_remove_class(gtk_widget_get_style_context(w), c);
}
GtkWidget *vbox(int spacing) { return gtk_box_new(GTK_ORIENTATION_VERTICAL, spacing); }
GtkWidget *hbox(int spacing) { return gtk_box_new(GTK_ORIENTATION_HORIZONTAL, spacing); }

GtkWidget *scrolled(GtkWidget *child, bool hscroll) {
    GtkWidget *sc = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sc), hscroll ? GTK_POLICY_AUTOMATIC : GTK_POLICY_NEVER,
                                   GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(sc), child);
    return sc;
}

GtkWidget *card(const std::string &title, GtkWidget *body) {
    GtkWidget *c = vbox(6);
    addClass(c, "card");
    if (!title.empty()) {
        std::string up = title;
        for (char &ch : up) ch = (char)toupper((unsigned char)ch);
        gtk_box_pack_start(GTK_BOX(c), label(up, "card-title", false), false, false, 0);
    }
    gtk_box_pack_start(GTK_BOX(c), body, true, true, 0);
    return c;
}

namespace {
struct Closure {
    std::function<void()> f;
};
void freeClosure(gpointer data, GClosure *) { delete static_cast<Closure *>(data); }
void runClosure(GtkWidget *, gpointer data) { static_cast<Closure *>(data)->f(); }
void connect(GtkWidget *w, const char *signal, std::function<void()> f) {
    g_signal_connect_data(w, signal, G_CALLBACK(runClosure), new Closure{std::move(f)}, freeClosure,
                          (GConnectFlags)0);
}
}  // namespace

void onDestroy(GtkWidget *w, std::function<void()> f) { connect(w, "destroy", std::move(f)); }
void onClicked(GtkWidget *b, std::function<void()> f) { connect(b, "clicked", std::move(f)); }
void onActivate(GtkWidget *e, std::function<void()> f) { connect(e, "activate", std::move(f)); }
void onChanged(GtkWidget *w, std::function<void()> f) { connect(w, "changed", std::move(f)); }

std::string entryText(GtkWidget *e) { return gtk_entry_get_text(GTK_ENTRY(e)); }

void clearContainer(GtkWidget *c) {
    GList *kids = gtk_container_get_children(GTK_CONTAINER(c));
    for (GList *k = kids; k; k = k->next) gtk_widget_destroy(GTK_WIDGET(k->data));
    g_list_free(kids);
}

std::string clockText(time_t epoch, uint32_t up) {
    char buf[32];
    if (epoch > 1600000000) {
        struct tm tm;
        localtime_r(&epoch, &tm);
        const time_t now = time(nullptr);
        struct tm today;
        localtime_r(&now, &today);
        if (tm.tm_yday == today.tm_yday && tm.tm_year == today.tm_year) strftime(buf, sizeof(buf), "%H:%M:%S", &tm);
        else strftime(buf, sizeof(buf), "%b %d %H:%M", &tm);
        return buf;
    }
    snprintf(buf, sizeof(buf), "+%lus", (unsigned long)up);
    return buf;
}

std::string ageText(uint32_t up) {
    const uint32_t now = uptimeS();
    return geo::formatAge(now >= up ? now - up : 0);
}

void startFrame() {
    loadCss();
    F.win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    addClass(F.win, "platy");
    gtk_window_set_title(GTK_WINDOW(F.win), APP_NAME);
    int dw = 1000, dh = 680;
    if (GdkDisplay *d = gdk_display_get_default())
        if (GdkMonitor *m = gdk_display_get_primary_monitor(d) ? gdk_display_get_primary_monitor(d)
                                                                : gdk_display_get_monitor(d, 0)) {
            GdkRectangle wa;
            gdk_monitor_get_workarea(m, &wa);
            dw = std::min(dw, std::max(300, wa.width));
            dh = std::min(dh, std::max(220, wa.height));
        }
    gtk_window_set_default_size(GTK_WINDOW(F.win), dw, dh);
    gtk_widget_set_size_request(F.win, 300, 220);
    g_signal_connect(F.win, "destroy", G_CALLBACK(+[](GtkWidget *, gpointer) { gtk_main_quit(); }), nullptr);
    g_signal_connect(F.win, "key-press-event", G_CALLBACK(onKey), nullptr);
    g_signal_connect(F.win, "configure-event", G_CALLBACK(onConfigure), nullptr);

    GtkWidget *root = vbox(0);
    gtk_container_add(GTK_CONTAINER(F.win), root);
    gtk_box_pack_start(GTK_BOX(root), buildHeader(), false, false, 0);

    F.bannerRev = gtk_revealer_new();
    gtk_revealer_set_transition_type(GTK_REVEALER(F.bannerRev), GTK_REVEALER_TRANSITION_TYPE_SLIDE_DOWN);
    GtkWidget *bbox = hbox(6);
    addClass(bbox, "banner");
    F.bannerLbl = label("", nullptr, true);
    gtk_box_pack_start(GTK_BOX(bbox), F.bannerLbl, true, true, 0);
    GtkWidget *bclose = gtk_button_new_from_icon_name("window-close-symbolic", GTK_ICON_SIZE_MENU);
    gtk_button_set_relief(GTK_BUTTON(bclose), GTK_RELIEF_NONE);
    onClicked(bclose, [] { hideBanner(nullptr); });
    gtk_box_pack_end(GTK_BOX(bbox), bclose, false, false, 0);
    gtk_container_add(GTK_CONTAINER(F.bannerRev), bbox);
    gtk_box_pack_start(GTK_BOX(root), F.bannerRev, false, false, 0);

    GtkWidget *overlay = gtk_overlay_new();
    gtk_box_pack_start(GTK_BOX(root), overlay, true, true, 0);
    GtkWidget *body = hbox(0);
    gtk_container_add(GTK_CONTAINER(overlay), body);
    F.dockSlot = vbox(0);
    gtk_box_pack_start(GTK_BOX(body), F.dockSlot, false, false, 0);
    gtk_box_pack_start(GTK_BOX(F.dockSlot), buildSidebar(), true, true, 0);
    F.stack = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(F.stack), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
    gtk_stack_set_transition_duration(GTK_STACK(F.stack), 120);
    gtk_box_pack_start(GTK_BOX(body), F.stack, true, true, 0);

    F.overlayRev = gtk_revealer_new();
    gtk_revealer_set_transition_type(GTK_REVEALER(F.overlayRev), GTK_REVEALER_TRANSITION_TYPE_SLIDE_RIGHT);
    gtk_widget_set_halign(F.overlayRev, GTK_ALIGN_START);
    gtk_widget_set_valign(F.overlayRev, GTK_ALIGN_FILL);
    gtk_widget_set_no_show_all(F.overlayRev, true);
    F.overlaySlot = vbox(0);
    addClass(F.overlaySlot, "platy-overlay-sidebar");
    gtk_container_add(GTK_CONTAINER(F.overlayRev), F.overlaySlot);
    gtk_widget_show(F.overlaySlot);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), F.overlayRev);
    g_signal_connect(F.overlayRev, "notify::child-revealed", G_CALLBACK(+[](GObject *o, GParamSpec *, gpointer) {
        if (!gtk_revealer_get_child_revealed(GTK_REVEALER(o)) && !gtk_revealer_get_reveal_child(GTK_REVEALER(o)))
            gtk_widget_hide(GTK_WIDGET(o));
    }), nullptr);


    F.pages[(int)Section::Home] = makeHomePage();
    F.pages[(int)Section::Messages] = makeMessagesPage();
    F.pages[(int)Section::Stations] = makeStationsPage();
    F.pages[(int)Section::Monitor] = makeMonitorPage();
    F.pages[(int)Section::Map] = makeMapPage();
    F.pages[(int)Section::Settings] = makeSettingsPage();
    for (int i = 0; i < (int)Section::Count; ++i) {
        GtkWidget *w = F.pages[i]->widget();
        addClass(w, "platy-page");
        gtk_stack_add_named(GTK_STACK(F.stack), w, kSectionName[i]);
    }

    messagesSetIncomingHook(onIncoming);
    gtk_widget_show_all(gtk_bin_get_child(GTK_BIN(F.win)));
    // Lay out for the screen before the window first shows: the wide layout's
    // minimum would otherwise open the window wider than a small screen.
    F.width = dw;
    F.mode = modeFor(dw);
    F.wide = F.mode == Frame::Wide;
    F.laidOut = true;
    applyLayout();
    gtk_widget_show(F.win);
    if (const char *start = getenv("PLATY_GTK_SECTION")) {
        for (int i = 0; i < (int)Section::Count; ++i)
            if (!g_ascii_strcasecmp(start, kSectionName[i])) F.cur = (Section)i;
    }
    section(F.cur);
    g_timeout_add(250, onTick, nullptr);
    onTick(nullptr);
}

}  // namespace gapp
