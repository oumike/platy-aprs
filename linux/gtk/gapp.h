// SPDX-License-Identifier: GPL-3.0-or-later
// The desktop app's frame: one window with a header (menu, Back, title,
// status), a sidebar of sections and a stack of section pages. The sidebar
// shows icons and names when the window is wide, only icons when it is
// narrow, and slides over the page from ☰ when it is narrower still, so the
// same app fits a 320 px panel and a desktop monitor. Pages read the
// firmware's stores (data_store.h, messages.h …) on the GTK main thread, the
// same thread that runs the services (main_gtk.cpp).
#pragma once

#include <gtk/gtk.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "config/config.h"

namespace gapp {

enum class Section { Home, Messages, Stations, Monitor, Map, Settings, Count };

class Page {
public:
    virtual ~Page() = default;
    virtual GtkWidget *widget() = 0;
    // The header title; may follow the page's own sub-view (a thread, a station).
    virtual std::string title() const = 0;
    // Picked in the sidebar or opened from another page.
    virtual void shown() {}
    // About 4 times a second while visible.
    virtual void tick() {}
    // The theme, units or text size changed.
    virtual void restyle() {}
    // The window crossed the wide/narrow line (and once at start).
    virtual void layout(bool wide) { (void)wide; }
    // Opened with an argument (a callsign, a peer) from another page.
    virtual void open(const std::string &arg) { (void)arg; }
    // Back pressed: true when the page closed a sub-view itself.
    virtual bool back() { return false; }
    // Whether Back has something to do on this page.
    virtual bool canBack() const { return false; }
};

Page *makeHomePage();
Page *makeMessagesPage();
Page *makeStationsPage();
Page *makeMonitorPage();
Page *makeMapPage();
Page *makeSettingsPage();

// Navigation: shows a section (and hands it `arg` when not empty).
void section(Section s, const std::string &arg = "");
Section currentSection();
// Asks the frame to read the page's title() and canBack() again.
void retitle();
bool wide();
GtkWindow *window();
// A message across the top for a few seconds.
void banner(const std::string &text, bool error = false);

// Saves `next` as the config and applies what changed (links, Wi-Fi, time
// zone, theme), as the web config does. Empty on success, else the reason.
std::string applyConfig(const AppConfig &next);

// Theme colours as "#rrggbb".
std::string colorHex(uint32_t rgb);
struct Palette {
    uint32_t bg, bar, card, text, dim, accent, accentText, green, amber, red, out;
};
const Palette &palette();
int fontPx();

// Modal helpers on the main window.
bool confirm(const std::string &question, const std::string &yes = "OK");
bool askText(const std::string &title, const std::string &prompt, std::string &text, int maxLen = 0);
void info(const std::string &title, const std::string &text);

// Widget helpers, styled by the frame's CSS classes.
GtkWidget *label(const std::string &text, const char *cssClass = nullptr, bool wrap = true);
void setText(GtkWidget *label, const std::string &text);   // only when it changed
GtkWidget *button(const std::string &text, std::function<void()> onClick, const char *cssClass = nullptr);
void addClass(GtkWidget *w, const char *cssClass);
void removeClass(GtkWidget *w, const char *cssClass);
GtkWidget *vbox(int spacing = 6);
GtkWidget *hbox(int spacing = 6);
GtkWidget *scrolled(GtkWidget *child, bool hscroll = false);
// A titled card (a frame with padding) holding `body`.
GtkWidget *card(const std::string &title, GtkWidget *body);
void onDestroy(GtkWidget *w, std::function<void()> f);
void onClicked(GtkWidget *b, std::function<void()> f);
void onActivate(GtkWidget *entry, std::function<void()> f);
void onChanged(GtkWidget *editableOrCombo, std::function<void()> f);
std::string entryText(GtkWidget *entry);
void clearContainer(GtkWidget *container);

// "12:34:56" local time, or the uptime when the clock is not set.
std::string clockText(time_t epoch, uint32_t uptimeS);
// "5m" since `uptimeS`.
std::string ageText(uint32_t uptimeS);

// Builds the window and shows the first section (main_gtk.cpp).
void startFrame();

}  // namespace gapp
