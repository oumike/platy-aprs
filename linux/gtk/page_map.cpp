// SPDX-License-Identifier: GPL-3.0-or-later
// Map: OpenStreetMap tiles (the same server and on-disk cache as the LCD
// map, src/ui/map_view.cpp) with the stations heard on top. Drag to pan,
// scroll or the buttons to zoom, click a station for its details.
#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFi.h>

#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "czero_paths.h"
#include "gapp.h"
#include "services/data_store.h"
#include "services/favorites.h"
#include "services/router.h"
#include "util/geo.h"
#include "version.h"

namespace gapp {
namespace {

constexpr const char *kTileBase = "http://maps.camillia.sumat.org";
constexpr int kTile = 256, kMinZoom = 2, kMaxZoom = 17;
constexpr size_t kMaxPng = 512 * 1024;
constexpr size_t kMaxTiles = 400;          // decoded tiles kept in memory
constexpr uint32_t kRetryMs = 30000;       // after a failed download

uint64_t tileKey(int z, long x, long y) { return ((uint64_t)z << 56) | ((uint64_t)(uint32_t)x << 28) | (uint32_t)y; }

std::string tilePath(int z, long x, long y) {
    return czeroDataDir() + "/sd/platy/tiles/" + std::to_string(z) + "/" + std::to_string(x) + "/" +
           std::to_string(y) + ".png";
}

void mkdirs(const std::string &dir) {
    std::string p;
    for (size_t i = 1; i <= dir.size(); ++i) {
        if (i == dir.size() || dir[i] == '/') {
            p = dir.substr(0, i);
            mkdir(p.c_str(), 0755);
        }
    }
}

bool download(int z, long x, long y, std::vector<uint8_t> &out) {
    char url[128];
    snprintf(url, sizeof(url), "%s/%d/%ld/%ld.png", kTileBase, z, x, y);
    WiFiClient client;
    HTTPClient http;
    http.setReuse(false);
    http.setConnectTimeout(5000);
    http.setTimeout(10000);
    if (!http.begin(client, url)) return false;
    http.addHeader("User-Agent", APP_ID "/" APP_VERSION);
    const char *hdrs[] = {"x-blocked"};
    http.collectHeaders(hdrs, 1);
    const int code = http.GET();
    if (code != HTTP_CODE_OK || http.hasHeader("x-blocked")) {
        Serial.printf("[map] tile %d/%ld/%ld HTTP %d%s\n", z, x, y, code, http.hasHeader("x-blocked") ? " blocked" : "");
        http.end();
        return false;
    }
    int remaining = http.getSize();
    if (remaining > (int)kMaxPng) {
        http.end();
        return false;
    }
    WiFiClient *s = http.getStreamPtr();
    out.clear();
    uint8_t buf[4096];
    uint32_t deadline = millis() + 10000;
    while (remaining != 0 && (int32_t)(millis() - deadline) < 0) {
        const int avail = s->available();
        if (avail <= 0) {
            if (!http.connected()) break;
            delay(2);
            continue;
        }
        const int r = s->readBytes(buf, std::min<size_t>(sizeof(buf), (size_t)avail));
        if (r <= 0) break;
        out.insert(out.end(), buf, buf + r);
        if (out.size() > kMaxPng) break;
        if (remaining > 0) remaining -= r;
        deadline = millis() + 10000;
    }
    http.end();
    return remaining <= 0 && !out.empty() && out.size() <= kMaxPng;
}

struct Job {
    int z;
    long x, y;
};

struct Done {
    class MapPage *page;
    Job job;
    bool ok;
};

class MapPage : public Page {
public:
    MapPage() {
        root_ = gtk_overlay_new();
        area_ = gtk_drawing_area_new();
        gtk_widget_set_can_focus(area_, true);
        gtk_widget_add_events(area_, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK |
                                         GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
        g_signal_connect(area_, "draw", G_CALLBACK(+[](GtkWidget *, cairo_t *cr, gpointer p) -> gboolean {
            static_cast<MapPage *>(p)->draw(cr);
            return true;
        }), this);
        g_signal_connect(area_, "button-press-event", G_CALLBACK(+[](GtkWidget *, GdkEventButton *e, gpointer p) {
            return (gboolean) static_cast<MapPage *>(p)->press(e);
        }), this);
        g_signal_connect(area_, "button-release-event", G_CALLBACK(+[](GtkWidget *, GdkEventButton *e, gpointer p) {
            return (gboolean) static_cast<MapPage *>(p)->release(e);
        }), this);
        g_signal_connect(area_, "motion-notify-event", G_CALLBACK(+[](GtkWidget *, GdkEventMotion *e, gpointer p) {
            return (gboolean) static_cast<MapPage *>(p)->motion(e);
        }), this);
        g_signal_connect(area_, "scroll-event", G_CALLBACK(+[](GtkWidget *, GdkEventScroll *e, gpointer p) {
            return (gboolean) static_cast<MapPage *>(p)->scroll(e);
        }), this);
        gtk_container_add(GTK_CONTAINER(root_), area_);

        // Zoom and centre, top right.
        GtkWidget *ctl = vbox(2);
        addClass(ctl, "map-bar");
        gtk_widget_set_halign(ctl, GTK_ALIGN_END);
        gtk_widget_set_valign(ctl, GTK_ALIGN_START);
        gtk_widget_set_margin_top(ctl, 8);
        gtk_widget_set_margin_end(ctl, 8);
        auto iconBtn = [&](const char *icon, const char *tip, std::function<void()> f) {
            GtkWidget *b = gtk_button_new_from_icon_name(icon, GTK_ICON_SIZE_BUTTON);
            gtk_widget_set_tooltip_text(b, tip);
            onClicked(b, std::move(f));
            gtk_box_pack_start(GTK_BOX(ctl), b, false, false, 0);
        };
        iconBtn("zoom-in-symbolic", "Zoom in", [this] { zoomAt(zoom_ + 1, width() / 2.0, height() / 2.0); });
        iconBtn("zoom-out-symbolic", "Zoom out", [this] { zoomAt(zoom_ - 1, width() / 2.0, height() / 2.0); });
        iconBtn("find-location-symbolic", "My position", [this] { centerOnMe(true); });
        iconBtn("zoom-fit-best-symbolic", "Show every station", [this] { fitAll(); });
        gtk_overlay_add_overlay(GTK_OVERLAY(root_), ctl);

        // Attribution and tile status, bottom left.
        GtkWidget *foot = hbox(8);
        addClass(foot, "map-bar");
        gtk_widget_set_halign(foot, GTK_ALIGN_START);
        gtk_widget_set_valign(foot, GTK_ALIGN_END);
        gtk_widget_set_margin_start(foot, 6);
        gtk_widget_set_margin_bottom(foot, 6);
        GtkWidget *attr = label("\xC2\xA9 OpenStreetMap contributors", "small", false);
        gtk_widget_set_margin_start(attr, 4);
        status_ = label("", "small", false);
        addClass(status_, "dim");
        gtk_widget_set_margin_end(status_, 4);
        gtk_box_pack_start(GTK_BOX(foot), attr, false, false, 0);
        gtk_box_pack_start(GTK_BOX(foot), status_, false, false, 0);
        gtk_overlay_add_overlay(GTK_OVERLAY(root_), foot);
        gtk_overlay_set_overlay_pass_through(GTK_OVERLAY(root_), foot, true);

        // The picked station, bottom.
        pick_ = vbox(4);
        addClass(pick_, "card");
        gtk_widget_set_halign(pick_, GTK_ALIGN_CENTER);
        gtk_widget_set_valign(pick_, GTK_ALIGN_END);
        gtk_widget_set_margin_bottom(pick_, 40);
        gtk_widget_set_margin_start(pick_, 8);
        gtk_widget_set_margin_end(pick_, 8);
        pickCall_ = label("", "bold", false);
        pickInfo_ = label("", "dim");
        gtk_label_set_max_width_chars(GTK_LABEL(pickInfo_), 50);
        GtkWidget *pb = hbox(6);
        gtk_box_pack_start(GTK_BOX(pb), button("Details", [this] { section(Section::Stations, sel_); }), false,
                           false, 0);
        pickMsg_ = button("Message", [this] { section(Section::Messages, sel_); });
        gtk_box_pack_start(GTK_BOX(pb), pickMsg_, false, false, 0);
        GtkWidget *close = gtk_button_new_from_icon_name("window-close-symbolic", GTK_ICON_SIZE_MENU);
        gtk_button_set_relief(GTK_BUTTON(close), GTK_RELIEF_NONE);
        onClicked(close, [this] { select(""); });
        gtk_box_pack_end(GTK_BOX(pb), close, false, false, 0);
        for (GtkWidget *w : {pickCall_, pickInfo_, pb}) gtk_box_pack_start(GTK_BOX(pick_), w, false, false, 0);
        gtk_widget_set_no_show_all(pick_, true);
        gtk_overlay_add_overlay(GTK_OVERLAY(root_), pick_);

        std::thread([this] { worker(); }).detach();
    }

    GtkWidget *widget() override { return root_; }
    std::string title() const override { return "Map"; }

    void shown() override {
        if (!placed_) centerOnMe(false);
        gtk_widget_grab_focus(area_);
        gtk_widget_queue_draw(area_);
    }

    void open(const std::string &call) override {
        const Station *s = stationDbFind(call.c_str());
        if (!s || !s->hasPos) return;
        setCenter(s->lat, s->lon, std::max(zoom_, 12));
        select(call);
    }

    void restyle() override { gtk_widget_queue_draw(area_); }

    void tick() override {
        if (gen_ != g_dataGen || favGen_ != g_favGen) {
            gen_ = g_dataGen;
            favGen_ = g_favGen;
            if (!sel_.empty()) updatePick();
            gtk_widget_queue_draw(area_);
        }
        size_t pending;
        {
            std::lock_guard<std::mutex> l(mu_);
            pending = jobs_.size() + (busy_ ? 1 : 0);
        }
        std::string st;
        if (pending) st = "loading " + std::to_string(pending) + " tile" + (pending == 1 ? "" : "s");
        else if (failedRecently_) st = "some tiles failed (offline?)";
        setText(status_, st);
        // Failed tiles come back after a while.
        if (!pending && failedRecently_ && millis() - lastFail_ > kRetryMs) {
            failedRecently_ = false;
            gtk_widget_queue_draw(area_);
        }
    }

    void tileDone(const Done &d) {
        Tile &t = tiles_[tileKey(d.job.z, d.job.x, d.job.y)];
        t.queued = false;
        if (d.ok) {
            GError *err = nullptr;
            t.pb = gdk_pixbuf_new_from_file(tilePath(d.job.z, d.job.x, d.job.y).c_str(), &err);
            if (err) g_error_free(err);
        }
        if (!t.pb) {
            t.failedAt = millis();
            t.failed = true;
            failedRecently_ = true;
            lastFail_ = millis();
        }
        if (d.job.z == zoom_) gtk_widget_queue_draw(area_);
    }

private:
    struct Tile {
        GdkPixbuf *pb = nullptr;
        bool queued = false;
        bool failed = false;
        uint32_t failedAt = 0;
        uint32_t used = 0;
    };

    int width() const { return std::max(1, gtk_widget_get_allocated_width(area_)); }
    int height() const { return std::max(1, gtk_widget_get_allocated_height(area_)); }

    void setCenter(double lat, double lon, int z) {
        zoom_ = std::clamp(z, kMinZoom, kMaxZoom);
        cx_ = geo::lonToWorldX(lon, zoom_);
        cy_ = geo::latToWorldY(lat, zoom_);
        placed_ = true;
        gtk_widget_queue_draw(area_);
    }

    void centerOnMe(bool tell) {
        double lat, lon;
        if (myPosition(lat, lon)) {
            setCenter(lat, lon, placed_ ? std::max(zoom_, 11) : 12);
            return;
        }
        if (tell) banner("No position yet: no GPS fix and no fixed position set", true);
        if (!placed_) {
            if (!fitAll()) setCenter(39.0, -96.0, 4);
        }
    }

    bool fitAll() {
        double minLat = 90, maxLat = -90, minLon = 180, maxLon = -180;
        int n = 0;
        for (size_t i = 0; i < stationDbCount(); ++i) {
            const Station *s = stationDbAt(i);
            if (!s || !s->hasPos) continue;
            minLat = std::min(minLat, s->lat);
            maxLat = std::max(maxLat, s->lat);
            minLon = std::min(minLon, s->lon);
            maxLon = std::max(maxLon, s->lon);
            ++n;
        }
        double lat, lon;
        if (myPosition(lat, lon)) {
            minLat = std::min(minLat, lat);
            maxLat = std::max(maxLat, lat);
            minLon = std::min(minLon, lon);
            maxLon = std::max(maxLon, lon);
            ++n;
        }
        if (!n) return false;
        int z = kMaxZoom - 3;
        for (; z > kMinZoom; --z) {
            const double w = geo::lonToWorldX(maxLon, z) - geo::lonToWorldX(minLon, z);
            const double h = geo::latToWorldY(minLat, z) - geo::latToWorldY(maxLat, z);
            if (w <= width() - 80 && h <= height() - 80) break;
        }
        zoom_ = z;
        cx_ = (geo::lonToWorldX(minLon, z) + geo::lonToWorldX(maxLon, z)) / 2;
        cy_ = (geo::latToWorldY(minLat, z) + geo::latToWorldY(maxLat, z)) / 2;
        placed_ = true;
        gtk_widget_queue_draw(area_);
        return true;
    }

    void zoomAt(int z, double px, double py) {
        z = std::clamp(z, kMinZoom, kMaxZoom);
        if (z == zoom_) return;
        // Keep the point under the pointer where it is.
        const double wx = cx_ + (px - width() / 2.0), wy = cy_ + (py - height() / 2.0);
        const double f = std::ldexp(1.0, z - zoom_);
        cx_ = wx * f - (px - width() / 2.0);
        cy_ = wy * f - (py - height() / 2.0);
        zoom_ = z;
        placed_ = true;
        {
            std::lock_guard<std::mutex> l(mu_);
            curZoom_ = z;
        }
        gtk_widget_queue_draw(area_);
    }

    GdkPixbuf *tile(int z, long x, long y, bool fetch) {
        auto it = tiles_.find(tileKey(z, x, y));
        if (it != tiles_.end()) {
            Tile &t = it->second;
            t.used = frame_;
            if (t.pb || t.queued) return t.pb;
            if (t.failed && millis() - t.failedAt < kRetryMs) return nullptr;
            if (!fetch) return nullptr;
        } else if (!fetch) {
            return nullptr;
        }
        Tile &t = tiles_[tileKey(z, x, y)];
        t.used = frame_;
        t.failed = false;
        const std::string path = tilePath(z, x, y);
        struct stat st;
        if (stat(path.c_str(), &st) == 0 && st.st_size > 0) {
            t.pb = gdk_pixbuf_new_from_file(path.c_str(), nullptr);
            if (t.pb) return t.pb;
        }
        t.queued = true;
        {
            std::lock_guard<std::mutex> l(mu_);
            jobs_.push_back({z, x, y});
            curZoom_ = zoom_;
        }
        cv_.notify_one();
        return nullptr;
    }

    // A lower-zoom tile, scaled up, while the right one loads.
    bool drawFallback(cairo_t *cr, long x, long y, double sx, double sy) {
        for (int d = 1; d <= 4 && zoom_ - d >= 0; ++d) {
            const int pz = zoom_ - d;
            auto it = tiles_.find(tileKey(pz, x >> d, y >> d));
            if (it == tiles_.end() || !it->second.pb) continue;
            const int span = kTile >> d;
            const double ox = (double)((x & ((1L << d) - 1)) * span), oy = (double)((y & ((1L << d) - 1)) * span);
            cairo_save(cr);
            cairo_rectangle(cr, sx, sy, kTile, kTile);
            cairo_clip(cr);
            cairo_translate(cr, sx, sy);
            cairo_scale(cr, (double)(1 << d), (double)(1 << d));
            gdk_cairo_set_source_pixbuf(cr, it->second.pb, -ox, -oy);
            cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
            cairo_paint(cr);
            cairo_restore(cr);
            it->second.used = frame_;
            return true;
        }
        return false;
    }

    void evict() {
        if (tiles_.size() <= kMaxTiles) return;
        for (auto it = tiles_.begin(); it != tiles_.end() && tiles_.size() > kMaxTiles * 3 / 4;) {
            if (it->second.used + 3 < frame_ && !it->second.queued) {
                if (it->second.pb) g_object_unref(it->second.pb);
                it = tiles_.erase(it);
            } else {
                ++it;
            }
        }
    }

    void toScreen(double lat, double lon, double &x, double &y) const {
        x = geo::lonToWorldX(lon, zoom_) - cx_ + width() / 2.0;
        y = geo::latToWorldY(lat, zoom_) - cy_ + height() / 2.0;
        // The nearest copy of the world, for stations across the date line.
        const double world = (double)kTile * (double)(1L << zoom_);
        while (x < -world / 2) x += world;
        while (x > width() + world / 2) x -= world;
    }

    void text(cairo_t *cr, double x, double y, const char *s, uint32_t fg, uint32_t halo) {
        cairo_move_to(cr, x, y);
        cairo_text_path(cr, s);
        cairo_set_source_rgb(cr, ((halo >> 16) & 255) / 255.0, ((halo >> 8) & 255) / 255.0, (halo & 255) / 255.0);
        cairo_set_line_width(cr, 3);
        cairo_stroke(cr);
        cairo_move_to(cr, x, y);
        cairo_set_source_rgb(cr, ((fg >> 16) & 255) / 255.0, ((fg >> 8) & 255) / 255.0, (fg & 255) / 255.0);
        cairo_show_text(cr, s);
        // show_text leaves a current point: the next arc would draw a line from it.
        cairo_new_path(cr);
    }

    void rgb(cairo_t *cr, uint32_t c, double a = 1.0) {
        cairo_set_source_rgba(cr, ((c >> 16) & 255) / 255.0, ((c >> 8) & 255) / 255.0, (c & 255) / 255.0, a);
    }

    void draw(cairo_t *cr) {
        ++frame_;
        const int w = width(), h = height();
        const Palette &p = palette();
        cairo_set_source_rgb(cr, 0.82, 0.84, 0.86);
        cairo_paint(cr);
        const long n = 1L << zoom_;
        const double left = cx_ - w / 2.0, top = cy_ - h / 2.0;
        const long tx0 = (long)std::floor(left / kTile), ty0 = (long)std::floor(top / kTile);
        const long tx1 = (long)std::floor((left + w) / kTile), ty1 = (long)std::floor((top + h) / kTile);
        // Fetch from the centre out, so the middle of the map comes first.
        std::vector<std::pair<long, long>> order;
        for (long ty = ty0; ty <= ty1; ++ty)
            for (long tx = tx0; tx <= tx1; ++tx) order.push_back({tx, ty});
        const double mx = (tx0 + tx1) / 2.0, my = (ty0 + ty1) / 2.0;
        std::sort(order.begin(), order.end(), [&](auto a, auto b) {
            return std::hypot(a.first - mx, a.second - my) > std::hypot(b.first - mx, b.second - my);
        });
        for (auto [tx, ty] : order) {
            const double sx = tx * (double)kTile - left, sy = ty * (double)kTile - top;
            if (ty < 0 || ty >= n) {
                rgb(cr, p.bg);
                cairo_rectangle(cr, sx, sy, kTile, kTile);
                cairo_fill(cr);
                continue;
            }
            const long wx = ((tx % n) + n) % n;
            GdkPixbuf *pb = tile(zoom_, wx, ty, true);
            if (pb) {
                gdk_cairo_set_source_pixbuf(cr, pb, sx, sy);
                cairo_paint(cr);
            } else if (!drawFallback(cr, wx, ty, sx, sy)) {
                cairo_set_source_rgb(cr, 0.78, 0.80, 0.82);
                cairo_rectangle(cr, sx + 0.5, sy + 0.5, kTile - 1, kTile - 1);
                cairo_set_line_width(cr, 1);
                cairo_stroke(cr);
            }
        }
        evict();

        // Stations.
        cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size(cr, std::max(10, fontPx() - 2));
        // Dots first, then labels by priority (us, the picked station, favorites, the rest),
        // skipping any label that would overlap one already placed.
        struct Lbl { double x, y; std::string s; int prio; };
        std::vector<Lbl> lbls;
        for (size_t i = 0; i < stationDbCount(); ++i) {
            const Station *s = stationDbAt(i);
            if (!s || !s->hasPos) continue;
            double x, y;
            toScreen(s->lat, s->lon, x, y);
            if (x < -60 || y < -20 || x > w + 60 || y > h + 20) continue;
            const bool fav = favIs(s->call), picked = sel_ == s->call;
            const uint32_t c = fav ? 0xffb300 : (s->lastRfS ? 0x2e9d4f : 0x1e6fd9);
            const double r = picked ? 8 : 6;
            cairo_new_path(cr);
            cairo_arc(cr, x, y, r, 0, 2 * M_PI);
            rgb(cr, c);
            cairo_fill_preserve(cr);
            cairo_set_source_rgb(cr, 1, 1, 1);
            cairo_set_line_width(cr, 2);
            cairo_stroke(cr);
            if (picked) {
                cairo_new_path(cr);
                cairo_arc(cr, x, y, r + 5, 0, 2 * M_PI);
                rgb(cr, p.accent);
                cairo_set_line_width(cr, 3);
                cairo_stroke(cr);
            }
            lbls.push_back({x + r + 3, y + 4, s->call, picked ? 1 : fav ? 2 : 3});
        }
        // Us.
        double lat, lon;
        if (myPosition(lat, lon)) {
            double x, y;
            toScreen(lat, lon, x, y);
            cairo_move_to(cr, x, y - 10);
            cairo_line_to(cr, x + 8, y + 7);
            cairo_line_to(cr, x - 8, y + 7);
            cairo_close_path(cr);
            rgb(cr, p.accent);
            cairo_fill_preserve(cr);
            cairo_set_source_rgb(cr, 1, 1, 1);
            cairo_set_line_width(cr, 2);
            cairo_stroke(cr);
            lbls.push_back({x + 11, y + 4, g_config.fullCallsign().c_str(), 0});
        }
        std::stable_sort(lbls.begin(), lbls.end(), [](const Lbl &a, const Lbl &b) { return a.prio < b.prio; });
        cairo_font_extents_t fe;
        cairo_font_extents(cr, &fe);
        std::vector<std::array<double, 4>> placed;
        for (const Lbl &l : lbls) {
            cairo_text_extents_t te;
            cairo_text_extents(cr, l.s.c_str(), &te);
            const double x0 = l.x - 2, y0 = l.y - fe.ascent - 1, x1 = l.x + te.x_advance + 2, y1 = l.y + fe.descent + 1;
            bool clash = false;
            for (const auto &b : placed)
                if (x0 < b[2] && x1 > b[0] && y0 < b[3] && y1 > b[1]) { clash = true; break; }
            if (clash && l.prio > 1) continue;
            placed.push_back({x0, y0, x1, y1});
            text(cr, l.x, l.y, l.s.c_str(), 0x111111, 0xffffff);
        }
        // Scale: zoom, bottom right.
        char z[16];
        snprintf(z, sizeof(z), "z%d", zoom_);
        cairo_set_font_size(cr, 11);
        text(cr, w - 34, h - 10, z, 0x333333, 0xffffff);
    }

    bool press(GdkEventButton *e) {
        if (e->button != 1) return false;
        gtk_widget_grab_focus(area_);
        if (e->type == GDK_2BUTTON_PRESS) {
            zoomAt(zoom_ + 1, e->x, e->y);
            return true;
        }
        dragging_ = true;
        moved_ = false;
        dx_ = e->x;
        dy_ = e->y;
        return true;
    }

    bool motion(GdkEventMotion *e) {
        if (!dragging_) return false;
        if (!moved_ && std::hypot(e->x - dx_, e->y - dy_) < 4) return true;
        moved_ = true;
        cx_ -= e->x - dx_;
        cy_ -= e->y - dy_;
        dx_ = e->x;
        dy_ = e->y;
        placed_ = true;
        gtk_widget_queue_draw(area_);
        return true;
    }

    bool release(GdkEventButton *e) {
        if (e->button != 1 || !dragging_) return false;
        dragging_ = false;
        if (moved_) return true;
        // A click: the nearest station within reach.
        std::string best;
        double bestD = 16;
        for (size_t i = 0; i < stationDbCount(); ++i) {
            const Station *s = stationDbAt(i);
            if (!s || !s->hasPos) continue;
            double x, y;
            toScreen(s->lat, s->lon, x, y);
            const double d = std::hypot(x - e->x, y - e->y);
            if (d < bestD) {
                bestD = d;
                best = s->call;
            }
        }
        select(best);
        return true;
    }

    bool scroll(GdkEventScroll *e) {
        if (e->direction == GDK_SCROLL_UP) zoomAt(zoom_ + 1, e->x, e->y);
        else if (e->direction == GDK_SCROLL_DOWN) zoomAt(zoom_ - 1, e->x, e->y);
        else if (e->direction == GDK_SCROLL_SMOOTH) {
            scrollAcc_ += e->delta_y;
            if (scrollAcc_ <= -1) {
                zoomAt(zoom_ + 1, e->x, e->y);
                scrollAcc_ = 0;
            } else if (scrollAcc_ >= 1) {
                zoomAt(zoom_ - 1, e->x, e->y);
                scrollAcc_ = 0;
            }
        }
        return true;
    }

    void select(const std::string &call) {
        sel_ = call;
        gtk_widget_set_visible(pick_, !sel_.empty());
        if (!sel_.empty()) {
            gtk_widget_show_all(pick_);
            updatePick();
        }
        gtk_widget_queue_draw(area_);
    }

    void updatePick() {
        const Station *s = stationDbFind(sel_.c_str());
        if (!s) {
            select("");
            return;
        }
        setText(pickCall_, s->call);
        std::string in = "Heard " + ageText(s->lastHeardS) + " ago";
        double lat, lon;
        if (s->hasPos && myPosition(lat, lon)) {
            const double brg = geo::bearingDeg(lat, lon, s->lat, s->lon);
            in += ", " + geo::formatDistance(geo::distanceKm(lat, lon, s->lat, s->lon),
                                             g_config.units == Units::Metric) + " " + geo::compassPoint(brg);
        }
        const char *what = s->status[0] ? s->status : s->comment;
        if (*what) in += std::string("\n") + what;
        setText(pickInfo_, in);
        gtk_widget_set_visible(pickMsg_, !s->isObject);
    }

    // Downloads, newest request first; skips requests for another zoom.
    void worker() {
        for (;;) {
            Job j;
            {
                std::unique_lock<std::mutex> l(mu_);
                cv_.wait(l, [this] { return !jobs_.empty(); });
                j = jobs_.back();
                jobs_.pop_back();
                busy_ = true;
                if (j.z != curZoom_) {
                    busy_ = false;
                    auto *d = new Done{this, j, false};
                    g_idle_add(+[](gpointer p) -> gboolean {
                        auto *d = static_cast<Done *>(p);
                        // Not failed: just no longer wanted.
                        auto &t = d->page->tiles_[tileKey(d->job.z, d->job.x, d->job.y)];
                        t.queued = false;
                        delete d;
                        return G_SOURCE_REMOVE;
                    }, d);
                    continue;
                }
            }
            std::vector<uint8_t> png;
            bool ok = download(j.z, j.x, j.y, png);
            if (ok) {
                const std::string path = tilePath(j.z, j.x, j.y);
                mkdirs(path.substr(0, path.rfind('/')));
                const std::string tmp = path + ".part";
                FILE *f = fopen(tmp.c_str(), "wb");
                ok = f && fwrite(png.data(), 1, png.size(), f) == png.size();
                if (f) fclose(f);
                ok = ok && rename(tmp.c_str(), path.c_str()) == 0;
            }
            {
                std::lock_guard<std::mutex> l(mu_);
                busy_ = false;
            }
            auto *d = new Done{this, j, ok};
            g_idle_add(+[](gpointer p) -> gboolean {
                auto *d = static_cast<Done *>(p);
                d->page->tileDone(*d);
                delete d;
                return G_SOURCE_REMOVE;
            }, d);
        }
    }

    friend struct Done;
    GtkWidget *root_, *area_, *status_, *pick_, *pickCall_, *pickInfo_, *pickMsg_;
    std::map<uint64_t, Tile> tiles_;
    int zoom_ = 4;
    double cx_ = 0, cy_ = 0;
    bool placed_ = false;
    bool dragging_ = false, moved_ = false;
    double dx_ = 0, dy_ = 0, scrollAcc_ = 0;
    std::string sel_;
    uint32_t gen_ = ~0u, favGen_ = ~0u, frame_ = 0;
    bool failedRecently_ = false;
    uint32_t lastFail_ = 0;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Job> jobs_;
    int curZoom_ = 4;
    bool busy_ = false;
};

}  // namespace

Page *makeMapPage() { return new MapPage(); }

}  // namespace gapp
