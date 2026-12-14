// SPDX-License-Identifier: GPL-3.0-or-later
// Monitor: the raw packet log, newest at the bottom, coloured by direction
// (received on RF, sent, from APRS-IS), with a filter, pause and clear.
#include <Arduino.h>

#include "gapp.h"
#include "services/data_store.h"

namespace gapp {
namespace {

constexpr int kMaxLines = 3000;

class MonitorPage : public Page {
public:
    MonitorPage() {
        root_ = vbox(0);
        GtkWidget *bar = hbox(6);
        gtk_container_set_border_width(GTK_CONTAINER(bar), 6);
        filter_ = gtk_search_entry_new();
        gtk_entry_set_width_chars(GTK_ENTRY(filter_), 4);
        gtk_entry_set_placeholder_text(GTK_ENTRY(filter_), "Filter (callsign, text)");
        g_signal_connect(filter_, "search-changed", G_CALLBACK(+[](GtkSearchEntry *, gpointer p) {
            static_cast<MonitorPage *>(p)->reload();
        }), this);
        gtk_box_pack_start(GTK_BOX(bar), filter_, true, true, 0);
        showIs_ = gtk_check_button_new_with_label("APRS-IS");
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(showIs_), true);
        gtk_widget_set_tooltip_text(showIs_, "Show packets from the internet");
        g_signal_connect(showIs_, "toggled", G_CALLBACK(+[](GtkToggleButton *, gpointer p) {
            static_cast<MonitorPage *>(p)->reload();
        }), this);
        gtk_box_pack_start(GTK_BOX(bar), showIs_, false, false, 0);
        pause_ = gtk_toggle_button_new();
        gtk_button_set_image(GTK_BUTTON(pause_), gtk_image_new_from_icon_name("media-playback-pause-symbolic",
                                                                             GTK_ICON_SIZE_BUTTON));
        gtk_widget_set_tooltip_text(pause_, "Pause");
        g_signal_connect(pause_, "toggled", G_CALLBACK(+[](GtkToggleButton *b, gpointer p) {
            auto *self = static_cast<MonitorPage *>(p);
            const bool paused = gtk_toggle_button_get_active(b);
            gtk_button_set_image(GTK_BUTTON(b), gtk_image_new_from_icon_name(
                paused ? "media-playback-start-symbolic" : "media-playback-pause-symbolic", GTK_ICON_SIZE_BUTTON));
            gtk_widget_set_tooltip_text(GTK_WIDGET(b), paused ? "Resume" : "Pause");
            if (!paused) self->tick();
        }), this);
        gtk_box_pack_start(GTK_BOX(bar), pause_, false, false, 0);
        GtkWidget *clear = button("", [] {
            if (confirm("Clear the packet log?", "Clear")) packetLogClear();
        });
        gtk_button_set_label(GTK_BUTTON(clear), nullptr);
        gtk_button_set_image(GTK_BUTTON(clear), gtk_image_new_from_icon_name("edit-clear-all-symbolic",
                                                                            GTK_ICON_SIZE_BUTTON));
        gtk_widget_set_tooltip_text(clear, "Clear the log");
        gtk_box_pack_start(GTK_BOX(bar), clear, false, false, 0);
        gtk_box_pack_start(GTK_BOX(root_), bar, false, false, 0);

        buf_ = gtk_text_buffer_new(nullptr);
        tTime_ = gtk_text_buffer_create_tag(buf_, "time", nullptr);
        tRx_ = gtk_text_buffer_create_tag(buf_, "rx", nullptr);
        tTx_ = gtk_text_buffer_create_tag(buf_, "tx", nullptr);
        tIs_ = gtk_text_buffer_create_tag(buf_, "is", nullptr);
        tKind_ = gtk_text_buffer_create_tag(buf_, "kind", "weight", PANGO_WEIGHT_BOLD, nullptr);
        view_ = gtk_text_view_new_with_buffer(buf_);
        addClass(view_, "monitor");
        gtk_text_view_set_editable(GTK_TEXT_VIEW(view_), false);
        gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(view_), false);
        gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view_), GTK_WRAP_WORD_CHAR);
        gtk_text_view_set_left_margin(GTK_TEXT_VIEW(view_), 8);
        gtk_text_view_set_right_margin(GTK_TEXT_VIEW(view_), 8);
        gtk_text_view_set_top_margin(GTK_TEXT_VIEW(view_), 6);
        gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(view_), 6);
        gtk_text_view_set_pixels_below_lines(GTK_TEXT_VIEW(view_), 3);
        // Wrapped lines line up under the packet, not the time.
        gtk_text_view_set_indent(GTK_TEXT_VIEW(view_), 0);
        scroll_ = scrolled(view_);
        gtk_box_pack_start(GTK_BOX(root_), scroll_, true, true, 0);
        GtkTextIter end;
        gtk_text_buffer_get_end_iter(buf_, &end);
        endMark_ = gtk_text_buffer_create_mark(buf_, "end", &end, false);
        status_ = label("", "dim", false);
        addClass(status_, "small");
        gtk_widget_set_margin_start(status_, 8);
        gtk_widget_set_margin_bottom(status_, 2);
        gtk_box_pack_start(GTK_BOX(root_), status_, false, false, 0);
        restyle();
    }

    GtkWidget *widget() override { return root_; }
    std::string title() const override { return "Monitor"; }
    void shown() override {
        if (clears_ != packetLogClears()) reload();
        else tick();
    }
    void restyle() override {
        const Palette &p = palette();
        g_object_set(tTime_, "foreground", colorHex(p.dim).c_str(), nullptr);
        g_object_set(tRx_, "foreground", colorHex(p.text).c_str(), nullptr);
        g_object_set(tTx_, "foreground", colorHex(p.out).c_str(), nullptr);
        g_object_set(tIs_, "foreground", colorHex(p.dim).c_str(), nullptr);
    }

    void tick() override {
        if (clears_ != packetLogClears()) {
            reload();
            return;
        }
        if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(pause_))) {
            const uint32_t behind = packetLogLastSeq() - lastSeq_;
            setText(status_, behind ? "Paused, " + std::to_string(behind) + " new" : std::string("Paused"));
            return;
        }
        if (packetLogLastSeq() == lastSeq_) {
            updateStatus();
            return;
        }
        const bool atBottom = isAtBottom();
        // packetLogAt(0) is the newest; collect what's new, then add oldest first.
        size_t n = 0;
        const size_t count = packetLogCount();
        while (n < count) {
            const LogEntry *e = packetLogAt(n);
            if (!e || e->seq <= lastSeq_) break;
            ++n;
        }
        for (size_t i = n; i-- > 0;) append(packetLogAt(i));
        lastSeq_ = packetLogLastSeq();
        trim();
        if (atBottom) scrollToEnd();
        updateStatus();
    }

private:
    bool isAtBottom() {
        GtkAdjustment *a = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll_));
        return gtk_adjustment_get_value(a) + gtk_adjustment_get_page_size(a) >= gtk_adjustment_get_upper(a) - 30;
    }

    void scrollToEnd() { gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(view_), endMark_, 0, false, 0, 1); }

    void reload() {
        clears_ = packetLogClears();
        gtk_text_buffer_set_text(buf_, "", 0);
        lines_ = 0;
        const size_t count = packetLogCount();
        for (size_t i = count; i-- > 0;) append(packetLogAt(i));
        lastSeq_ = packetLogLastSeq();
        trim();
        scrollToEnd();
        updateStatus();
    }

    void updateStatus() {
        std::string s = std::to_string(packetLogCount()) + " packets in the log";
        if (lines_ != (int)packetLogCount()) s += ", " + std::to_string(lines_) + " shown";
        setText(status_, s);
    }

    void append(const LogEntry *e) {
        if (!e) return;
        if (e->viaIs && !e->tx && !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(showIs_))) return;
        const std::string q = entryText(filter_);
        if (!q.empty() && !strcasestr(e->raw, q.c_str())) return;
        GtkTextIter end;
        gtk_text_buffer_get_end_iter(buf_, &end);
        const std::string t = clockText(e->epoch, e->uptimeS) + "  ";
        gtk_text_buffer_insert_with_tags(buf_, &end, t.c_str(), -1, tTime_, nullptr);
        GtkTextTag *tag = e->tx ? tTx_ : (e->viaIs ? tIs_ : tRx_);
        const char *kind = e->tx ? (e->viaIs ? "IS>" : "TX ") : (e->viaIs ? "IS " : "RX ");
        gtk_text_buffer_insert_with_tags(buf_, &end, kind, -1, tag, tKind_, nullptr);
        gtk_text_buffer_insert_with_tags(buf_, &end, " ", -1, tag, nullptr);
        gtk_text_buffer_insert_with_tags(buf_, &end, e->raw, -1, tag, nullptr);
        gtk_text_buffer_insert(buf_, &end, "\n", 1);
        ++lines_;
    }

    void trim() {
        if (lines_ <= kMaxLines) return;
        GtkTextIter a, b;
        gtk_text_buffer_get_start_iter(buf_, &a);
        gtk_text_buffer_get_iter_at_line(buf_, &b, lines_ - kMaxLines);
        gtk_text_buffer_delete(buf_, &a, &b);
        lines_ = kMaxLines;
    }

    GtkWidget *root_, *filter_, *showIs_, *pause_, *view_, *scroll_, *status_;
    GtkTextBuffer *buf_;
    GtkTextTag *tTime_, *tRx_, *tTx_, *tIs_, *tKind_;
    GtkTextMark *endMark_;
    uint32_t lastSeq_ = 0, clears_ = ~0u;
    int lines_ = 0;
};

}  // namespace

Page *makeMonitorPage() { return new MonitorPage(); }

}  // namespace gapp
