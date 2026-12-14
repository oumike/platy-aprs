// SPDX-License-Identifier: GPL-3.0-or-later
// Home: what the station is doing, as cards that flow into columns when the
// window is wide (station and beacon, RF link, APRS-IS, GPS, network, traffic).
#include <Arduino.h>

#include "gapp.h"
#include "hal/gps.h"
#include "net/aprs_is.h"
#include "net/wifi_manager.h"
#include "services/beacon.h"
#include "services/data_store.h"
#include "services/messages.h"
#include "services/router.h"
#include "transport/ble_kiss.h"
#include "transport/kiss_host.h"
#include "transport/lora_aprs.h"
#include "util/geo.h"
#include "version.h"

namespace gapp {
namespace {

std::string fmtPos(double lat, double lon) {
    char b[48];
    snprintf(b, sizeof(b), "%.5f, %.5f", lat, lon);
    return b;
}

std::string fmtSecs(uint32_t s) { return geo::formatAge(s); }

class HomePage : public Page {
public:
    HomePage() {
        root_ = vbox(0);
        flow_ = gtk_flow_box_new();
        gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(flow_), GTK_SELECTION_NONE);
        gtk_flow_box_set_homogeneous(GTK_FLOW_BOX(flow_), true);
        gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(flow_), 1);
        gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(flow_), 3);
        gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(flow_), 10);
        gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(flow_), 10);
        gtk_widget_set_valign(flow_, GTK_ALIGN_START);
        gtk_container_set_border_width(GTK_CONTAINER(flow_), 10);
        gtk_box_pack_start(GTK_BOX(root_), scrolled(flow_), true, true, 0);

        // Station and beacon.
        GtkWidget *st = vbox(4);
        call_ = label("", "big", false);
        gtk_box_pack_start(GTK_BOX(st), call_, false, false, 0);
        pos_ = label("", "dim");
        gtk_box_pack_start(GTK_BOX(st), pos_, false, false, 0);
        beacon_ = label("");
        gtk_box_pack_start(GTK_BOX(st), beacon_, false, false, 0);
        beaconErr_ = label("", "red");
        gtk_widget_set_no_show_all(beaconErr_, true);
        gtk_box_pack_start(GTK_BOX(st), beaconErr_, false, false, 0);
        GtkWidget *row = hbox(6);
        gtk_box_pack_start(GTK_BOX(row), button("Beacon now", [] {
            String err;
            if (beaconNow(err)) banner("Beacon sent");
            else banner(std::string("Beacon not sent: ") + err.c_str(), true);
        }, "accent"), false, false, 0);
        gtk_box_pack_start(GTK_BOX(row), button("Edit station", [] { section(Section::Settings, "station"); }),
                           false, false, 0);
        gtk_box_pack_start(GTK_BOX(st), row, false, false, 4);
        add(card("Station", st));

        // RF link.
        GtkWidget *rf = vbox(4);
        rfKind_ = label("", "bold");
        rfState_ = label("");
        rfStats_ = label("", "dim");
        rfErr_ = label("", "red");
        gtk_widget_set_no_show_all(rfErr_, true);
        for (GtkWidget *w : {rfKind_, rfState_, rfStats_, rfErr_}) gtk_box_pack_start(GTK_BOX(rf), w, false, false, 0);
        GtkWidget *rrow = hbox(6);
        rfConnect_ = button("Connect", [] {
            if (g_config.rfLink == RfLink::Ble) g_ble.connectNow();
            else if (rfLinkIsKissHost(g_config.rfLink)) g_kissHost.connectNow();
        });
        rfDisconnect_ = button("Disconnect", [] { g_ble.disconnect(); });
        gtk_widget_set_no_show_all(rfConnect_, true);
        gtk_widget_set_no_show_all(rfDisconnect_, true);
        gtk_box_pack_start(GTK_BOX(rrow), rfConnect_, false, false, 0);
        gtk_box_pack_start(GTK_BOX(rrow), rfDisconnect_, false, false, 0);
        gtk_box_pack_start(GTK_BOX(rrow), button("Settings", [] { section(Section::Settings, "rf"); }), false,
                           false, 0);
        gtk_box_pack_start(GTK_BOX(rf), rrow, false, false, 4);
        add(card("RF link", rf));

        // APRS-IS.
        GtkWidget *is = vbox(4);
        isState_ = label("", "bold");
        isStats_ = label("", "dim");
        isErr_ = label("", "red");
        gtk_widget_set_no_show_all(isErr_, true);
        for (GtkWidget *w : {isState_, isStats_, isErr_}) gtk_box_pack_start(GTK_BOX(is), w, false, false, 0);
        add(card("APRS-IS", is));

        // GPS.
        GtkWidget *g = vbox(4);
        gpsState_ = label("", "bold");
        gpsInfo_ = label("", "dim");
        for (GtkWidget *w : {gpsState_, gpsInfo_}) gtk_box_pack_start(GTK_BOX(g), w, false, false, 0);
        add(card("GPS", g));

        // Traffic.
        GtkWidget *t = vbox(4);
        traffic_ = label("");
        lastMsg_ = label("", "dim");
        for (GtkWidget *w : {traffic_, lastMsg_}) gtk_box_pack_start(GTK_BOX(t), w, false, false, 0);
        GtkWidget *trow = hbox(6);
        msgBtn_ = button("Messages", [] { section(Section::Messages); });
        gtk_box_pack_start(GTK_BOX(trow), msgBtn_, false, false, 0);
        gtk_box_pack_start(GTK_BOX(trow), button("Stations", [] { section(Section::Stations); }), false, false, 0);
        gtk_box_pack_start(GTK_BOX(t), trow, false, false, 4);
        add(card("Traffic", t));

        // Network.
        GtkWidget *n = vbox(4);
        net_ = label("");
        web_ = label("", "dim");
        gtk_label_set_selectable(GTK_LABEL(web_), true);
        for (GtkWidget *w : {net_, web_}) gtk_box_pack_start(GTK_BOX(n), w, false, false, 0);
        add(card("Network", n));
    }

    GtkWidget *widget() override { return root_; }
    std::string title() const override { return "Home"; }

    void tick() override {
        // A quarter-second tick is plenty for the counters.
        setText(call_, g_config.fullCallsign().c_str());
        double lat, lon;
        if (myPosition(lat, lon)) setText(pos_, fmtPos(lat, lon) + "   symbol " + g_config.symbolTable +
                                                    g_config.symbolCode);
        else setText(pos_, "No position yet");

        const BeaconStatus b = beaconStatus();
        std::string bt = std::string("Beacon: ") + b.mode;
        if (b.sentAny) bt += ", last " + fmtSecs(b.lastAgoS) + " ago";
        if (b.nextInS >= 0) bt += ", next in " + fmtSecs((uint32_t)b.nextInS);
        if (b.waitingFor.length()) bt += std::string("\nWaiting for ") + b.waitingFor.c_str();
        setText(beacon_, bt);
        gtk_widget_set_visible(beaconErr_, b.lastError.length() > 0);
        setText(beaconErr_, b.lastError.c_str());

        tickRf();
        tickIs();
        tickGps();

        std::string tr = std::to_string(stationDbCount()) + " stations heard, " +
                         std::to_string(packetLogLastSeq()) + " packets\n";
        const uint32_t unread = messagesUnread();
        tr += unread ? std::to_string(unread) + " unread message" + (unread == 1 ? "" : "s")
                     : std::string("No unread messages");
        tr += "\nUp " + fmtSecs(uptimeS());
        setText(traffic_, tr);
        const HeardMessage &hm = lastMessage();
        if (hm.valid)
            setText(lastMsg_, std::string("Last heard: ") + hm.from + " \xE2\x86\x92 " + hm.to + ": " + hm.text +
                                  " (" + ageText(hm.uptimeS) + " ago)");
        else setText(lastMsg_, "");

        const WifiStatus w = wifiStatus();
        std::string nt;
        if (!w.enabled) nt = "Networking off in Settings";
        else if (w.staConnected) nt = std::string("Connected") + (w.staSsid.length() ? " to " : "") +
                                      w.staSsid.c_str() + "\n" + w.staIp.c_str();
        else nt = "Not connected";
        setText(net_, nt);
        if (w.staConnected && w.staIp.length())
            setText(web_, std::string("Web config: http://") + w.staIp.c_str() +
                              (WEB_PORT == 80 ? "" : ":" + std::to_string(WEB_PORT)) + "/");
        else setText(web_, "");
    }

private:
    // A wrapping label asks for its whole text as its natural width, which
    // would leave the flow box one card wide: cap it near the card's width.
    static void capLabels(GtkWidget *w) {
        if (GTK_IS_LABEL(w)) {
            if (gtk_label_get_line_wrap(GTK_LABEL(w))) gtk_label_set_max_width_chars(GTK_LABEL(w), 26);
        } else if (GTK_IS_CONTAINER(w)) {
            gtk_container_foreach(GTK_CONTAINER(w), +[](GtkWidget *c, gpointer) { capLabels(c); }, nullptr);
        }
    }

    void add(GtkWidget *c) {
        capLabels(c);
        gtk_widget_set_size_request(c, 250, -1);
        gtk_flow_box_insert(GTK_FLOW_BOX(flow_), c, -1);
    }

    void tickRf() {
        std::string kind = rfLinkLabel(g_config.rfLink), state, stats, err;
        bool canConnect = false, canDisconnect = false;
        switch (g_config.rfLink) {
        case RfLink::Lora: {
            const LoraStatus s = g_lora.status();
            char b[160];
            snprintf(b, sizeof(b), "%s, %.3f MHz SF%u BW%g", loraStateName(s.state), s.freqMhz,
                     (unsigned)g_config.loraSf, (double)g_config.loraBwKhz);
            state = b;
            snprintf(b, sizeof(b), "RX %lu  TX %lu  bad %lu", (unsigned long)s.rxFrames, (unsigned long)s.txFrames,
                     (unsigned long)s.rxBad);
            stats = b;
            if (s.lastRxS) {
                snprintf(b, sizeof(b), "\nLast packet %s ago, RSSI %.0f dBm, SNR %.1f dB",
                         ageText(s.lastRxS).c_str(), (double)s.lastRssi, (double)s.lastSnr);
                stats += b;
            }
            err = s.lastError.c_str();
            break;
        }
        case RfLink::Ble: {
            const BleStatus s = g_ble.status();
            state = bleStateName(s.state);
            if (s.peerName.length() || s.peerAddress.length())
                state += std::string(": ") + (s.peerName.length() ? s.peerName : s.peerAddress).c_str();
            else if (!g_config.tncAddress.length()) state += ": no TNC chosen";
            if (s.state == BleState::Waiting) state += ", retry in " + std::to_string(s.nextAttemptInS) + "s";
            stats = "RX " + std::to_string(s.rxFrames) + "  TX " + std::to_string(s.txFrames);
            err = s.lastError.c_str();
            canConnect = s.state != BleState::Connected && s.state != BleState::Connecting &&
                         g_config.tncAddress.length();
            canDisconnect = s.state == BleState::Connected || s.state == BleState::Connecting;
            break;
        }
        case RfLink::KissTcp:
        case RfLink::KissSerial: {
            const KissHostStatus s = g_kissHost.status();
            state = std::string(kissHostStateName(s.state)) + ": " + s.endpoint.c_str();
            if (s.state == KissHostState::Waiting) state += ", retry in " + std::to_string(s.nextAttemptInS) + "s";
            stats = "RX " + std::to_string(s.rxFrames) + "  TX " + std::to_string(s.txFrames);
            err = s.lastError.c_str();
            canConnect = s.state == KissHostState::Waiting;
            break;
        }
        case RfLink::Off:
            state = "No radio: APRS-IS only";
            break;
        }
        setText(rfKind_, kind);
        setText(rfState_, state);
        setText(rfStats_, stats);
        setText(rfErr_, err);
        gtk_widget_set_visible(rfErr_, !err.empty());
        gtk_widget_set_visible(rfConnect_, canConnect);
        gtk_widget_set_visible(rfDisconnect_, canDisconnect);
    }

    void tickIs() {
        if (!g_config.aprsIsEnabled) {
            setText(isState_, "Off");
            setText(isStats_, "Turn it on in Settings to gate and to send over the internet.");
            gtk_widget_set_visible(isErr_, false);
            return;
        }
        const AprsIsStatus s = aprsIsStatus();
        std::string st = s.state;
        if (!s.connected && (!g_config.callsign.length() || g_config.callsign.equalsIgnoreCase("N0CALL")))
            st = "Set your callsign to log in";
        if (st.size()) st[0] = (char)toupper((unsigned char)st[0]);
        if (s.connected && s.server.length()) st += std::string(" to ") + s.server.c_str();
        if (s.connected) st += s.verified ? " (verified)" : " (receive only: passcode not accepted)";
        setText(isState_, st);
        std::string stats = "Lines RX " + std::to_string(s.rxLines) + "  TX " + std::to_string(s.txLines);
        stats += "\nGated RF\xE2\x86\x92IS " + std::to_string(s.gatedRfToIs) + "  IS\xE2\x86\x92RF " +
                 std::to_string(s.gatedIsToRf);
        if (s.connected) stats += "\nConnected " + fmtSecs(s.connectedForS);
        setText(isStats_, stats);
        setText(isErr_, s.lastError.c_str());
        gtk_widget_set_visible(isErr_, s.lastError.length() > 0 && !s.connected);
    }

    void tickGps() {
        const GpsFix f = gpsFix();
        if (!g_config.gpsEnabled) {
            setText(gpsState_, "Off");
            setText(gpsInfo_, g_config.beaconMode == BeaconMode::Fixed ? "Beacons use the fixed position."
                                                                       : "");
            return;
        }
        if (!f.alive) {
            setText(gpsState_, "No receiver data");
            setText(gpsInfo_, "Checking for a GPS on the serial ports and gpsd.");
            return;
        }
        const bool metric = g_config.units == Units::Metric;
        setText(gpsState_, f.valid ? "Fix" : "Searching");
        std::string in = std::to_string(f.sats) + " satellites";
        if (f.hdop > 0) {
            char b[24];
            snprintf(b, sizeof(b), ", HDOP %.1f", f.hdop);
            in += b;
        }
        if (f.valid) {
            in += "\n" + fmtPos(f.lat, f.lon);
            if (f.hasAlt) in += "\nAltitude " + geo::formatAltitude(f.altM * 3.28084, metric);
            in += "\nSpeed " + geo::formatSpeed(f.speedKmh / 1.852, metric);
            if (f.speedKmh > 3) in += " heading " + std::to_string(f.course) + "\xC2\xB0";
        }
        setText(gpsInfo_, in);
    }

    GtkWidget *root_, *flow_;
    GtkWidget *call_, *pos_, *beacon_, *beaconErr_;
    GtkWidget *rfKind_, *rfState_, *rfStats_, *rfErr_, *rfConnect_, *rfDisconnect_;
    GtkWidget *isState_, *isStats_, *isErr_;
    GtkWidget *gpsState_, *gpsInfo_;
    GtkWidget *traffic_, *lastMsg_, *msgBtn_;
    GtkWidget *net_, *web_;
};

}  // namespace

Page *makeHomePage() { return new HomePage(); }

}  // namespace gapp
