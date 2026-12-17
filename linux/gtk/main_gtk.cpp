// SPDX-License-Identifier: GPL-3.0-or-later
// Entry point for the Platy APRS desktop app: the firmware's services
// (src/main.cpp minus the display, keyboard and LVGL UI) on the GTK main loop,
// with GTK pages (gapp.cpp, page_*.cpp) in place of the LCD screens.
#include <Arduino.h>
#include <gtk/gtk.h>

#include <glib-unix.h>
#include <signal.h>
#include <unistd.h>

#include "config/config.h"
#include "czero_app.h"
#include "czero_paths.h"
#include "gapp.h"
#include "hal/audio.h"
#include "hal/board.h"
#include "hal/gps.h"
#include "hal/sd_card.h"
#include "net/aprs_is.h"
#include "net/web_server.h"
#include "net/wifi_manager.h"
#include "services/alerts.h"
#include "services/beacon.h"
#include "services/messages.h"
#include "services/ota.h"
#include "services/router.h"
#include "services/sd_log.h"
#include "transport/ble_kiss.h"
#include "transport/kiss_host.h"
#include "transport/lora_aprs.h"
#include "version.h"

void linuxAppFlushBeforeExit();

void czeroExit(int code) {
    linuxAppFlushBeforeExit();
    fflush(stdout);
    fflush(stderr);
    // Not exit(): worker threads are still running, and static destructors
    // would pull objects out from under them.
    _exit(code);
}

static void setupServices() {
    Serial.begin(115200);
    Serial.printf("[boot] %s %s (desktop)\n", APP_NAME, APP_VERSION);
    boardBegin();
    audioBegin();
    configBegin();
    setenv("TZ", g_config.timezone.c_str(), 1);
    tzset();
    sdBegin();
    routerBegin();
    messagesBegin();
    gpsBegin();
    gpsSetEnabled(g_config.gpsEnabled);
    wifiBegin();
    webBegin();
    otaBegin();
    aprsIsBegin();
    g_ble.begin();
    g_lora.begin();
    g_kissHost.begin();
}

// src/main.cpp's loop(), minus the screen, keyboard and UI.
static gboolean pump(gpointer) {
    wifiLoop();
    webLoop();
    otaLoop();
    g_lora.loop();
    routerLoop();
    aprsIsLoop();
    gpsSetEnabled(g_config.gpsEnabled);
    gpsLoop();
    beaconLoop();
    messagesLoop();
    sdLoop();
    sdLogLoop();
    alertsLoop();
    return G_SOURCE_CONTINUE;
}

static gboolean onUnixSignal(gpointer) {
    printf("[app] signal, saving and exiting\n");
    czeroExit(0);
    return G_SOURCE_REMOVE;
}

// The icon for every window, the "already running" dialog included. The
// package ships no icon theme entry, so it comes from the packaged PNG.
static void setDefaultIcon() {
    GdkPixbuf *src = gdk_pixbuf_new_from_file("/usr/share/platy-aprs/platy-aprs.png", nullptr);
    if (!src) return;
    GList *icons = nullptr;
    for (int size : {16, 24, 32, 48, 64, 128})
        icons = g_list_append(icons, gdk_pixbuf_scale_simple(src, size, size, GDK_INTERP_BILINEAR));
    gtk_window_set_default_icon_list(icons);
    g_list_free_full(icons, g_object_unref);
    g_object_unref(src);
}

int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    czeroSetArgv(argc, argv);
    czeroMkdirs(czeroDataDir());
    signal(SIGPIPE, SIG_IGN);

    // The window class (X11) and app id (Wayland) the desktop matches to the
    // menu entry, platy-aprs.desktop, for the taskbar's icon.
    g_set_prgname("platy-aprs");
    if (!gtk_init_check(&argc, &argv)) {
        fprintf(stderr, "[app] no display: the desktop app needs X11 or Wayland\n");
        return 1;
    }
    setDefaultIcon();
    printf("[app] Platy APRS desktop, data in %s\n", czeroDataDir().c_str());
    // One copy of the services at a time: the LCD app and this one share the
    // data directory, the radio and the web port.
    if (!czeroLockInstance()) {
        GtkWidget *d = gtk_message_dialog_new(nullptr, GTK_DIALOG_MODAL, GTK_MESSAGE_INFO, GTK_BUTTONS_OK,
                                              "Platy APRS is already running");
        gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d),
            "Close the other copy (on the LCD or the desktop) first.");
        gtk_dialog_run(GTK_DIALOG(d));
        return 0;
    }
    czeroInstallMenuEntry();
    g_unix_signal_add(SIGINT, onUnixSignal, nullptr);
    g_unix_signal_add(SIGTERM, onUnixSignal, nullptr);
    g_unix_signal_add(SIGHUP, onUnixSignal, nullptr);

    setupServices();
    g_timeout_add(5, pump, nullptr);
    gapp::startFrame();
    alertPlay(Alert::Boot);
    gtk_main();
    czeroExit(0);
}
