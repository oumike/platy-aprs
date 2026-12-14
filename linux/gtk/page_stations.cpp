// SPDX-License-Identifier: GPL-3.0-or-later
// Stations: everyone heard, favourites first, then the most recent; with a
// search and a filter, and the picked station's details beside the list when
// the window is wide (in place of it when narrow).
#include <Arduino.h>

#include <map>
#include <set>

#include "gapp.h"
#include "services/data_store.h"
#include "services/favorites.h"
#include "services/router.h"
#include "util/geo.h"

namespace gapp {
namespace {

enum Filter { All, Favs, Rf, WithPos, Weather };
const char *const kFilters[] = {"All", "Favorites", "Heard on RF", "With position", "Weather"};

struct Row {
    GtkWidget *row, *star, *call, *age, *info;
    bool fav = false;
    uint32_t lastHeard = 0;
    bool rf = false, pos = false, wx = false;
    std::string search;   // upper-case call, comment, status
};

std::string detailText(const Station *s) {
    const bool metric = g_config.units == Units::Metric;
    std::string t;
    char buf[160];
    if (s->isObject) t += std::string("Object from ") + s->owner + "\n";
    t += "Heard " + ageText(s->lastHeardS) + " ago, " + std::to_string(s->packets) + " packet" +
         (s->packets == 1 ? "" : "s") + (s->viaIs ? " (last via APRS-IS)" : "") + "\n";
    if (s->lastRfS) t += "Last heard on RF " + ageText(s->lastRfS) + " ago\n";
    t += std::string("Last packet: ") + aprs::typeName(s->lastType) + "\n";
    if (s->hasPos) {
        snprintf(buf, sizeof(buf), "Position: %.5f, %.5f   symbol %c%c\n", s->lat, s->lon, s->symTable, s->symCode);
        t += buf;
        double myLat, myLon;
        if (myPosition(myLat, myLon)) {
            const double brg = geo::bearingDeg(myLat, myLon, s->lat, s->lon);
            t += "Distance: " + geo::formatDistance(geo::distanceKm(myLat, myLon, s->lat, s->lon), metric) + " " +
                 geo::compassPoint(brg) + " (" + std::to_string((int)brg) + "\xC2\xB0)\n";
        }
    }
    if (s->hasCourseSpeed)
        t += "Moving: " + geo::formatSpeed(s->speedKnots, metric) + " heading " + std::to_string(s->course) +
             "\xC2\xB0\n";
    if (s->hasAlt) t += "Altitude: " + geo::formatAltitude(s->altFeet, metric) + "\n";
    if (s->hasWeather) {
        t += "Weather:";
        if (s->hasTempF)
            t += metric ? " " + std::to_string((s->tempF - 32) * 5 / 9) + "\xC2\xB0" "C"
                        : " " + std::to_string(s->tempF) + "\xC2\xB0" "F";
        if (s->hasWind) {
            if (metric)
                snprintf(buf, sizeof(buf), ", wind %d\xC2\xB0 %.0f km/h gust %.0f", s->windDir, s->windMph * 1.609,
                         s->gustMph * 1.609);
            else snprintf(buf, sizeof(buf), ", wind %d\xC2\xB0 %d mph gust %d", s->windDir, s->windMph, s->gustMph);
            t += buf;
        }
        if (s->hasHumidity) t += ", humidity " + std::to_string(s->humidity) + "%";
        if (s->hasPressure) {
            snprintf(buf, sizeof(buf), ", %.1f mbar", (double)s->pressureMbar);
            t += buf;
        }
        t += "\n";
    }
    if (s->status[0]) t += std::string("Status: ") + s->status + "\n";
    if (s->comment[0]) t += std::string("Comment: ") + s->comment + "\n";
    if (s->relay[0]) t += std::string("Relayed to RF by ") + s->relay + "\n";
    if (s->path[0]) t += std::string("Path: ") + s->path + "\n";
    return t;
}

std::string upper(std::string s) {
    for (char &c : s) c = (char)toupper((unsigned char)c);
    return s;
}

class StationsPage : public Page {
public:
    StationsPage() {
        root_ = hbox(0);
        left_ = vbox(0);
        GtkWidget *bar = hbox(6);
        gtk_container_set_border_width(GTK_CONTAINER(bar), 6);
        search_ = gtk_search_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(search_), "Search");
        gtk_entry_set_width_chars(GTK_ENTRY(search_), 4);
        g_signal_connect(search_, "search-changed", G_CALLBACK(+[](GtkSearchEntry *, gpointer p) {
            auto *self = static_cast<StationsPage *>(p);
            self->query_ = upper(entryText(self->search_));
            gtk_list_box_invalidate_filter(GTK_LIST_BOX(self->list_));
            self->updateCount();
        }), this);
        filter_ = gtk_combo_box_text_new();
        for (const char *f : kFilters) gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(filter_), f);
        gtk_combo_box_set_active(GTK_COMBO_BOX(filter_), 0);
        onChanged(filter_, [this] {
            filterKind_ = (Filter)gtk_combo_box_get_active(GTK_COMBO_BOX(filter_));
            gtk_list_box_invalidate_filter(GTK_LIST_BOX(list_));
            updateCount();
        });
        gtk_box_pack_start(GTK_BOX(bar), search_, true, true, 0);
        gtk_box_pack_start(GTK_BOX(bar), filter_, false, false, 0);
        gtk_box_pack_start(GTK_BOX(left_), bar, false, false, 0);
        count_ = label("", "dim", false);
        addClass(count_, "small");
        gtk_widget_set_margin_start(count_, 10);
        gtk_box_pack_start(GTK_BOX(left_), count_, false, false, 0);
        list_ = gtk_list_box_new();
        addClass(list_, "platy-list");
        gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(list_), true);
        GtkWidget *ph = label("No stations heard yet.", "dim");
        gtk_widget_set_margin_start(ph, 12);
        gtk_widget_set_margin_top(ph, 12);
        gtk_widget_show(ph);
        gtk_list_box_set_placeholder(GTK_LIST_BOX(list_), ph);
        gtk_list_box_set_sort_func(GTK_LIST_BOX(list_), sortRows, this, nullptr);
        gtk_list_box_set_filter_func(GTK_LIST_BOX(list_), filterRow, this, nullptr);
        g_signal_connect(list_, "row-activated", G_CALLBACK(+[](GtkListBox *, GtkListBoxRow *row, gpointer p) {
            static_cast<StationsPage *>(p)->openCall(
                (const char *)g_object_get_data(G_OBJECT(row), "call"));
        }), this);
        gtk_box_pack_start(GTK_BOX(left_), scrolled(list_), true, true, 0);
        gtk_box_pack_start(GTK_BOX(root_), left_, false, false, 0);
        sep_ = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
        gtk_box_pack_start(GTK_BOX(root_), sep_, false, false, 0);

        right_ = gtk_stack_new();
        GtkWidget *pick = label("Pick a station to see what it sent.", "dim");
        gtk_label_set_xalign(GTK_LABEL(pick), 0.5);
        gtk_stack_add_named(GTK_STACK(right_), pick, "none");
        GtkWidget *d = vbox(8);
        gtk_container_set_border_width(GTK_CONTAINER(d), 12);
        GtkWidget *head = hbox(6);
        dCall_ = label("", "big", false);
        gtk_label_set_selectable(GTK_LABEL(dCall_), true);
        gtk_box_pack_start(GTK_BOX(head), dCall_, false, false, 0);
        gtk_box_pack_start(GTK_BOX(d), head, false, false, 0);
        GtkWidget *acts = gtk_flow_box_new();
        gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(acts), GTK_SELECTION_NONE);
        gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(acts), 4);
        favBtn_ = button("Favorite", [this] {
            favToggle(call_.c_str());
            refreshDetail();
        });
        msgBtn_ = button("Message", [this] { section(Section::Messages, call_); }, "accent");
        mapBtn_ = button("Show on map", [this] { section(Section::Map, call_); });
        for (GtkWidget *b : {msgBtn_, favBtn_, mapBtn_}) gtk_flow_box_insert(GTK_FLOW_BOX(acts), b, -1);
        gtk_box_pack_start(GTK_BOX(d), acts, false, false, 0);
        dText_ = label("");
        gtk_label_set_selectable(GTK_LABEL(dText_), true);
        gtk_box_pack_start(GTK_BOX(d), dText_, false, false, 0);
        GtkWidget *rawTitle = label("LAST PACKET", "card-title", false);
        gtk_box_pack_start(GTK_BOX(d), rawTitle, false, false, 4);
        dRaw_ = label("", "mono");
        gtk_label_set_selectable(GTK_LABEL(dRaw_), true);
        addClass(dRaw_, "small");
        gtk_box_pack_start(GTK_BOX(d), dRaw_, false, false, 0);
        GtkWidget *dsc = scrolled(d);
        gtk_stack_add_named(GTK_STACK(right_), dsc, "detail");
        gtk_box_pack_start(GTK_BOX(root_), right_, true, true, 0);
    }

    GtkWidget *widget() override { return root_; }
    std::string title() const override { return (!wide_ && !call_.empty()) ? call_ : "Stations"; }
    bool canBack() const override { return !wide_ && !call_.empty(); }
    bool back() override {
        if (call_.empty()) return false;
        call_.clear();
        gtk_list_box_unselect_all(GTK_LIST_BOX(list_));
        showPanes();
        return true;
    }
    void layout(bool wide) override {
        wide_ = wide;
        showPanes();
    }
    void open(const std::string &call) override {
        refreshList();
        openCall(upper(call).c_str());
    }
    void shown() override { refreshList(); }
    void restyle() override {
        refreshList();
        refreshDetail();
    }

    void tick() override {
        // The list once a second (ages, new stations); the detail with it.
        if (++ticks_ % 4 && dataGen_ == g_dataGen && favGen_ == g_favGen) return;
        refreshList();
        refreshDetail();
    }

    void openCall(const char *call) {
        if (!call || !*call) return;
        call_ = call;
        auto it = rows_.find(call_);
        if (it != rows_.end()) gtk_list_box_select_row(GTK_LIST_BOX(list_), GTK_LIST_BOX_ROW(it->second.row));
        refreshDetail();
        showPanes();
    }

private:
    static gint sortRows(GtkListBoxRow *a, GtkListBoxRow *b, gpointer p) {
        auto *self = static_cast<StationsPage *>(p);
        const Row *ra = self->rowOf(a), *rb = self->rowOf(b);
        if (!ra || !rb) return 0;
        if (ra->fav != rb->fav) return ra->fav ? -1 : 1;
        if (ra->lastHeard != rb->lastHeard) return ra->lastHeard > rb->lastHeard ? -1 : 1;
        return 0;
    }
    static gboolean filterRow(GtkListBoxRow *r, gpointer p) {
        auto *self = static_cast<StationsPage *>(p);
        const Row *row = self->rowOf(r);
        return row && self->passes(*row);
    }
    bool passes(const Row &r) const {
        switch (filterKind_) {
        case Favs: if (!r.fav) return false; break;
        case Rf: if (!r.rf) return false; break;
        case WithPos: if (!r.pos) return false; break;
        case Weather: if (!r.wx) return false; break;
        default: break;
        }
        return query_.empty() || r.search.find(query_) != std::string::npos;
    }
    const Row *rowOf(GtkListBoxRow *r) const {
        const char *c = (const char *)g_object_get_data(G_OBJECT(r), "call");
        if (!c) return nullptr;
        auto it = rows_.find(c);
        return it == rows_.end() ? nullptr : &it->second;
    }

    void updateCount() {
        int shown = 0;
        for (auto &kv : rows_)
            if (passes(kv.second)) ++shown;
        const size_t n = rows_.size();
        setText(count_, shown == (int)n ? std::to_string(n) + " station" + (n == 1 ? "" : "s")
                                        : std::to_string(shown) + " of " + std::to_string(n) + " stations");
    }

    void refreshList() {
        dataGen_ = g_dataGen;
        favGen_ = g_favGen;
        const bool metric = g_config.units == Units::Metric;
        double myLat = 0, myLon = 0;
        const bool haveMe = myPosition(myLat, myLon);
        std::set<std::string> seen;
        bool reorder = false;
        const size_t n = stationDbCount();
        for (size_t i = 0; i < n; ++i) {
            const Station *s = stationDbAt(i);
            if (!s) continue;
            seen.insert(s->call);
            auto it = rows_.find(s->call);
            if (it == rows_.end()) {
                Row r;
                r.row = gtk_list_box_row_new();
                g_object_set_data_full(G_OBJECT(r.row), "call", g_strdup(s->call), g_free);
                GtkWidget *v = vbox(2);
                GtkWidget *top = hbox(6);
                r.star = label("\xE2\x98\x85", "amber", false);
                r.call = label(s->call, "bold", false);
                r.age = label("", "dim", false);
                addClass(r.age, "small");
                gtk_box_pack_start(GTK_BOX(top), r.star, false, false, 0);
                gtk_box_pack_start(GTK_BOX(top), r.call, true, true, 0);
                gtk_box_pack_end(GTK_BOX(top), r.age, false, false, 0);
                r.info = label("", "dim", false);
                gtk_label_set_ellipsize(GTK_LABEL(r.info), PANGO_ELLIPSIZE_END);
                addClass(r.info, "small");
                gtk_box_pack_start(GTK_BOX(v), top, false, false, 0);
                gtk_box_pack_start(GTK_BOX(v), r.info, false, false, 0);
                gtk_container_add(GTK_CONTAINER(r.row), v);
                gtk_widget_show_all(r.row);
                gtk_widget_set_no_show_all(r.star, true);
                gtk_list_box_insert(GTK_LIST_BOX(list_), r.row, -1);
                it = rows_.emplace(s->call, r).first;
                reorder = true;
            }
            Row &r = it->second;
            const bool fav = favIs(s->call);
            if (fav != r.fav || s->lastHeardS != r.lastHeard) reorder = true;
            r.fav = fav;
            r.lastHeard = s->lastHeardS;
            r.rf = s->lastRfS != 0;
            r.pos = s->hasPos;
            r.wx = s->hasWeather;
            r.search = upper(std::string(s->call) + " " + s->comment + " " + s->status + " " + s->owner);
            gtk_widget_set_visible(r.star, fav);
            setText(r.age, ageText(s->lastHeardS));
            std::string info;
            if (s->hasPos && haveMe) {
                const double brg = geo::bearingDeg(myLat, myLon, s->lat, s->lon);
                info = geo::formatDistance(geo::distanceKm(myLat, myLon, s->lat, s->lon), metric) + " " +
                       geo::compassPoint(brg);
            }
            const char *what = s->status[0] ? s->status : s->comment;
            if (*what) info += (info.empty() ? "" : "  \xC2\xB7  ") + std::string(what);
            if (info.empty()) info = aprs::typeName(s->lastType);
            if (!s->lastRfS) info = "IS  " + info;
            setText(r.info, info);
        }
        for (auto it = rows_.begin(); it != rows_.end();) {
            if (seen.count(it->first)) {
                ++it;
                continue;
            }
            gtk_widget_destroy(it->second.row);
            it = rows_.erase(it);
        }
        if (reorder) gtk_list_box_invalidate_sort(GTK_LIST_BOX(list_));
        gtk_list_box_invalidate_filter(GTK_LIST_BOX(list_));
        updateCount();
    }

    void refreshDetail() {
        if (call_.empty()) return;
        const Station *s = stationDbFind(call_.c_str());
        setText(dCall_, call_);
        if (!s) {
            setText(dText_, "This station is no longer in the list.");
            setText(dRaw_, "");
            gtk_widget_set_sensitive(mapBtn_, false);
            return;
        }
        setText(dText_, detailText(s));
        setText(dRaw_, s->lastRaw);
        gtk_widget_set_sensitive(mapBtn_, s->hasPos);
        gtk_button_set_label(GTK_BUTTON(favBtn_), favIs(s->call) ? "\xE2\x98\x85 Favorite" : "\xE2\x98\x86 Favorite");
        gtk_widget_set_visible(msgBtn_, !s->isObject);
    }

    void showPanes() {
        const bool open = !call_.empty();
        gtk_stack_set_visible_child_name(GTK_STACK(right_), open ? "detail" : "none");
        if (wide_) {
            gtk_widget_show(left_);
            gtk_widget_show(sep_);
            gtk_widget_show(right_);
            gtk_widget_set_size_request(left_, 300, -1);
            gtk_box_set_child_packing(GTK_BOX(root_), left_, false, false, 0, GTK_PACK_START);
        } else {
            gtk_widget_set_visible(left_, !open);
            gtk_widget_hide(sep_);
            gtk_widget_set_visible(right_, open);
            gtk_widget_set_size_request(left_, -1, -1);
            gtk_box_set_child_packing(GTK_BOX(root_), left_, true, true, 0, GTK_PACK_START);
        }
        retitle();
    }

    GtkWidget *root_, *left_, *sep_, *right_, *search_, *filter_, *count_, *list_;
    GtkWidget *dCall_, *dText_, *dRaw_, *favBtn_, *msgBtn_, *mapBtn_;
    std::map<std::string, Row> rows_;
    std::string call_, query_;
    Filter filterKind_ = All;
    bool wide_ = true;
    uint32_t dataGen_ = ~0u, favGen_ = ~0u;
    unsigned ticks_ = 0;
};

}  // namespace

Page *makeStationsPage() { return new StationsPage(); }

}  // namespace gapp
