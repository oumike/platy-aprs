// SPDX-License-Identifier: GPL-3.0-or-later
// Messages: the conversations on the left and the open one on the right when
// the window is wide; when it is narrow, the open one under a drop-down list
// of the conversations.
#include <Arduino.h>

#include <algorithm>

#include "gapp.h"
#include "services/messages.h"
#include "services/router.h"
#include "util/spell.h"

namespace gapp {
namespace {

std::string upperTrim(std::string s) {
    s.erase(0, s.find_first_not_of(" \t"));
    s.erase(s.find_last_not_of(" \t") + 1);
    for (char &c : s) c = (char)toupper((unsigned char)c);
    return s;
}

const char *peerOf(GtkListBoxRow *row) { return (const char *)g_object_get_data(G_OBJECT(row), "peer"); }

// The ⋯ menu: what applies to every conversation.
GtkWidget *moreButton() {
    GtkWidget *more = gtk_menu_button_new();
    gtk_widget_set_tooltip_text(more, "More");
    gtk_button_set_image(GTK_BUTTON(more), gtk_image_new_from_icon_name("view-more-symbolic", GTK_ICON_SIZE_BUTTON));
    GtkWidget *menu = gtk_menu_new();
    auto item = [menu](const char *text, void (*f)()) {
        GtkWidget *mi = gtk_menu_item_new_with_label(text);
        g_signal_connect(mi, "activate", G_CALLBACK(+[](GtkMenuItem *, gpointer fn) {
            reinterpret_cast<void (*)()>(fn)();
        }), reinterpret_cast<gpointer>(f));
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
    };
    item("Mark all read", [] { messagesMarkAllRead(); });
    item("Delete all conversations", [] {
        if (confirm("Delete every conversation, including messages still being sent?", "Delete all"))
            messagesDeleteAll();
    });
    gtk_widget_show_all(menu);
    gtk_menu_button_set_popup(GTK_MENU_BUTTON(more), menu);
    return more;
}

class MessagesPage : public Page {
public:
    MessagesPage() {
        root_ = hbox(0);

        // Conversations.
        left_ = vbox(0);
        gtk_widget_set_size_request(left_, 260, -1);
        GtkWidget *bar = hbox(6);
        gtk_container_set_border_width(GTK_CONTAINER(bar), 6);
        gtk_box_pack_start(GTK_BOX(bar), button("New message", [this] { newMessage(); }, "accent"), false, false,
                           0);
        gtk_box_pack_end(GTK_BOX(bar), moreButton(), false, false, 0);
        gtk_box_pack_start(GTK_BOX(left_), bar, false, false, 0);
        threads_ = gtk_list_box_new();
        addClass(threads_, "platy-list");
        gtk_list_box_set_selection_mode(GTK_LIST_BOX(threads_), GTK_SELECTION_SINGLE);
        gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(threads_), true);
        empty_ = label("No messages yet. Start one with New message, or wait for one to arrive.", "dim");
        gtk_widget_set_margin_start(empty_, 12);
        gtk_widget_set_margin_end(empty_, 12);
        gtk_widget_set_margin_top(empty_, 12);
        gtk_list_box_set_placeholder(GTK_LIST_BOX(threads_), empty_);
        gtk_widget_show(empty_);
        g_signal_connect(threads_, "row-activated", G_CALLBACK(+[](GtkListBox *, GtkListBoxRow *row, gpointer p) {
            static_cast<MessagesPage *>(p)->openPeer(peerOf(row));
        }), this);
        gtk_box_pack_start(GTK_BOX(left_), scrolled(threads_), true, true, 0);
        gtk_box_pack_start(GTK_BOX(root_), left_, false, false, 0);
        sep_ = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
        gtk_box_pack_start(GTK_BOX(root_), sep_, false, false, 0);

        // Narrow: the conversations as a drop-down list, over the open one.
        rightCol_ = vbox(0);
        narrowBar_ = hbox(6);
        gtk_container_set_border_width(GTK_CONTAINER(narrowBar_), 6);
        combo_ = gtk_combo_box_text_new();
        gtk_widget_set_tooltip_text(combo_, "Conversations");
        GList *cells = gtk_cell_layout_get_cells(GTK_CELL_LAYOUT(combo_));
        for (GList *c = cells; c; c = c->next) g_object_set(c->data, "ellipsize", PANGO_ELLIPSIZE_END, nullptr);
        g_list_free(cells);
        onChanged(combo_, [this] {
            if (syncing_) return;
            const char *id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(combo_));
            if (id && *id) openPeer(id);
            else closePeer();
        });
        GtkWidget *newBtn = gtk_button_new_from_icon_name("mail-message-new-symbolic", GTK_ICON_SIZE_BUTTON);
        gtk_widget_set_tooltip_text(newBtn, "New message");
        onClicked(newBtn, [this] { newMessage(); });
        gtk_box_pack_start(GTK_BOX(narrowBar_), combo_, true, true, 0);
        gtk_box_pack_start(GTK_BOX(narrowBar_), newBtn, false, false, 0);
        gtk_box_pack_start(GTK_BOX(narrowBar_), moreButton(), false, false, 0);
        gtk_widget_show_all(narrowBar_);
        gtk_widget_set_no_show_all(narrowBar_, true);   // after: show_all skips a no-show-all widget's children
        gtk_box_pack_start(GTK_BOX(rightCol_), narrowBar_, false, false, 0);
        narrowSep_ = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
        gtk_widget_set_no_show_all(narrowSep_, true);
        gtk_box_pack_start(GTK_BOX(rightCol_), narrowSep_, false, false, 0);

        // The open conversation.
        right_ = gtk_stack_new();
        pick_ = label("", "dim", true);
        gtk_label_set_xalign(GTK_LABEL(pick_), 0.5);
        gtk_label_set_justify(GTK_LABEL(pick_), GTK_JUSTIFY_CENTER);
        gtk_widget_set_margin_start(pick_, 12);
        gtk_widget_set_margin_end(pick_, 12);
        gtk_stack_add_named(GTK_STACK(right_), pick_, "none");
        GtkWidget *conv = vbox(0);
        GtkWidget *ch = hbox(6);
        gtk_container_set_border_width(GTK_CONTAINER(ch), 6);
        peerLbl_ = label("", "big", false);
        gtk_label_set_ellipsize(GTK_LABEL(peerLbl_), PANGO_ELLIPSIZE_END);
        gtk_box_pack_start(GTK_BOX(ch), peerLbl_, true, true, 4);
        gtk_box_pack_end(GTK_BOX(ch), button("Delete", [this] { deleteThread(); }), false, false, 0);
        gtk_box_pack_end(GTK_BOX(ch), button("Station", [this] { section(Section::Stations, peer_); }), false,
                         false, 0);
        gtk_box_pack_start(GTK_BOX(conv), ch, false, false, 0);
        gtk_box_pack_start(GTK_BOX(conv), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), false, false, 0);
        bubbles_ = vbox(6);
        gtk_container_set_border_width(GTK_CONTAINER(bubbles_), 10);
        gtk_widget_set_valign(bubbles_, GTK_ALIGN_END);
        convScroll_ = scrolled(bubbles_);
        gtk_box_pack_start(GTK_BOX(conv), convScroll_, true, true, 0);
        hint_ = label("", "amber");
        gtk_widget_set_margin_start(hint_, 8);
        gtk_widget_set_no_show_all(hint_, true);
        gtk_box_pack_start(GTK_BOX(conv), hint_, false, false, 2);
        GtkWidget *comp = hbox(6);
        gtk_container_set_border_width(GTK_CONTAINER(comp), 6);
        entry_ = gtk_entry_new();
        gtk_entry_set_max_length(GTK_ENTRY(entry_), 67);
        gtk_entry_set_width_chars(GTK_ENTRY(entry_), 6);
        gtk_entry_set_placeholder_text(GTK_ENTRY(entry_), "Message (67 characters)");
        onActivate(entry_, [this] { send(); });
        g_signal_connect(entry_, "key-press-event", G_CALLBACK(+[](GtkWidget *, GdkEventKey *e, gpointer p) -> gboolean {
            return static_cast<MessagesPage *>(p)->spellKey(e->keyval);
        }), this);
        onChanged(entry_, [this] {
            updateCount();
            checkSpelling();
        });
        quick_ = gtk_menu_button_new();
        gtk_widget_set_tooltip_text(quick_, "Quick messages");
        gtk_button_set_image(GTK_BUTTON(quick_), gtk_image_new_from_icon_name("document-edit-symbolic",
                                                                              GTK_ICON_SIZE_BUTTON));
        count_ = label("0/67", "dim", false);
        addClass(count_, "small");
        sendBtn_ = button("Send", [this] { send(); }, "accent");
        gtk_box_pack_start(GTK_BOX(comp), entry_, true, true, 0);
        gtk_box_pack_start(GTK_BOX(comp), count_, false, false, 0);
        gtk_box_pack_start(GTK_BOX(comp), quick_, false, false, 0);
        gtk_box_pack_start(GTK_BOX(comp), sendBtn_, false, false, 0);
        // Spell suggestions for the word just finished, above the entry.
        spellBar_ = hbox(6);
        gtk_widget_set_margin_start(spellBar_, 6);
        gtk_widget_set_no_show_all(spellBar_, true);
        gtk_box_pack_start(GTK_BOX(conv), spellBar_, false, false, 0);
        gtk_box_pack_start(GTK_BOX(conv), comp, false, false, 0);
        gtk_stack_add_named(GTK_STACK(right_), conv, "conv");
        gtk_box_pack_start(GTK_BOX(rightCol_), right_, true, true, 0);
        gtk_box_pack_start(GTK_BOX(root_), rightCol_, true, true, 0);
        buildQuickMenu();
    }

    GtkWidget *widget() override { return root_; }
    std::string title() const override { return "Messages"; }
    void layout(bool wide) override {
        wide_ = wide;
        showPanes();
    }
    void open(const std::string &peer) override { openPeer(upperTrim(peer)); }
    void shown() override {
        gen_ = ~0u;
        buildQuickMenu();
    }
    void restyle() override { gen_ = ~0u; }

    void tick() override {
        if (gen_ != g_msgGen) {
            gen_ = g_msgGen;
            rebuildThreads();
            if (!peer_.empty()) rebuildConversation();
        }
        // Reading the open conversation marks it read, while someone can see it.
        if (!peer_.empty() && gtk_window_is_active(window()) && gtk_widget_get_mapped(bubbles_)) {
            for (const ChatThread &t : messagesThreads())
                if (t.peer == peer_.c_str() && t.unread) messagesMarkRead(peer_.c_str());
        }
        const bool can = routerCanSend();
        const std::string why = can ? "" : std::string(routerSendBlocked().c_str());
        setText(hint_, why);
        gtk_widget_set_visible(hint_, !why.empty());
        gtk_widget_set_sensitive(sendBtn_, can);
    }

    void openPeer(const std::string &peer) {
        if (peer.empty()) return;
        peer_ = peer;
        setText(peerLbl_, peer_);
        gtk_entry_set_text(GTK_ENTRY(entry_), "");
        selectRow();
        rebuildCombo();
        rebuildConversation();
        showPanes();
        gtk_widget_grab_focus(entry_);
    }

    void closePeer() {
        peer_.clear();
        gtk_list_box_unselect_all(GTK_LIST_BOX(threads_));
        rebuildCombo();
        showPanes();
    }

private:
    void showPanes() {
        const bool open = !peer_.empty();
        gtk_stack_set_visible_child_name(GTK_STACK(right_), open ? "conv" : "none");
        gtk_widget_set_visible(left_, wide_);
        gtk_widget_set_visible(sep_, wide_);
        gtk_widget_set_visible(narrowBar_, !wide_);
        gtk_widget_set_visible(narrowSep_, !wide_);
        // Narrow, the drop-down list names the station.
        gtk_widget_set_visible(peerLbl_, wide_);
        setText(pick_, !wide_ ? "Pick a conversation from the list above, or start a new one."
                       : messagesThreads().empty() ? "No conversation open. Start one with New message."
                                                   : "Pick a conversation, or start a new one.");
    }

    // The drop-down list: a "pick one" entry, then every conversation (and the
    // open one, before its first message).
    void rebuildCombo() {
        syncing_ = true;
        gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(combo_));
        const auto &threads = messagesThreads();
        const std::string head = threads.empty() ? std::string("No conversations")
                                                 : "Conversations (" + std::to_string(threads.size()) + ")";
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo_), "", head.c_str());
        bool listed = false;
        for (const ChatThread &t : threads) {
            std::string text = t.peer.c_str();
            if (t.unread) text += "  \xE2\x80\xA2 " + std::to_string(t.unread) + " new";
            gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo_), t.peer.c_str(), text.c_str());
            if (peer_ == t.peer.c_str()) listed = true;
        }
        if (!peer_.empty() && !listed)
            gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo_), peer_.c_str(), peer_.c_str());
        gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo_), peer_.c_str());
        syncing_ = false;
    }

    void selectRow() {
        GList *rows = gtk_container_get_children(GTK_CONTAINER(threads_));
        GtkListBoxRow *sel = nullptr;
        for (GList *r = rows; r; r = r->next) {
            const char *p = peerOf(GTK_LIST_BOX_ROW(r->data));
            if (p && peer_ == p) sel = GTK_LIST_BOX_ROW(r->data);
        }
        g_list_free(rows);
        if (sel) gtk_list_box_select_row(GTK_LIST_BOX(threads_), sel);
        else gtk_list_box_unselect_all(GTK_LIST_BOX(threads_));
    }

    void rebuildThreads() {
        clearContainer(threads_);
        for (const ChatThread &t : messagesThreads()) {
            GtkWidget *row = gtk_list_box_row_new();
            g_object_set_data_full(G_OBJECT(row), "peer", g_strdup(t.peer.c_str()), g_free);
            GtkWidget *v = vbox(2);
            GtkWidget *top = hbox(6);
            GtkWidget *name = label(t.peer.c_str(), "bold", false);
            gtk_box_pack_start(GTK_BOX(top), name, true, true, 0);
            if (t.unread) {
                GtkWidget *b = label(std::to_string(t.unread), "badge", false);
                gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
                gtk_box_pack_end(GTK_BOX(top), b, false, false, 0);
            }
            GtkWidget *when = label(clockText(t.lastEpoch, t.lastUptimeS), "dim", false);
            addClass(when, "small");
            gtk_box_pack_end(GTK_BOX(top), when, false, false, 0);
            gtk_box_pack_start(GTK_BOX(v), top, false, false, 0);
            std::string last = (t.lastOutgoing ? "You: " : "") + std::string(t.lastText.c_str());
            GtkWidget *l = label(last, "dim", false);
            gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
            gtk_box_pack_start(GTK_BOX(v), l, false, false, 0);
            gtk_container_add(GTK_CONTAINER(row), v);
            gtk_widget_show_all(row);
            gtk_list_box_insert(GTK_LIST_BOX(threads_), row, -1);
        }
        selectRow();
        rebuildCombo();
        showPanes();
    }

    void rebuildConversation() {
        clearContainer(bubbles_);
        const size_t n = messagesCount();
        int shown = 0;
        for (size_t i = 0; i < n; ++i) {
            const ChatMsg *m = messagesAt(i);
            if (!m || peer_ != m->peer) continue;
            ++shown;
            GtkWidget *b = vbox(2);
            addClass(b, m->outgoing ? "bubble-out" : "bubble-in");
            GtkWidget *t = label(m->text, nullptr, true);
            gtk_label_set_selectable(GTK_LABEL(t), true);
            gtk_label_set_max_width_chars(GTK_LABEL(t), 46);
            gtk_box_pack_start(GTK_BOX(b), t, false, false, 0);
            std::string meta = clockText(m->epoch, m->uptimeS);
            const char *cls = "dim";
            if (m->outgoing) {
                meta += "  ";
                switch (m->state) {
                case MsgState::Pending:
                    meta += m->tries ? "Sending, try " + std::to_string(m->tries) : std::string("Sending");
                    break;
                case MsgState::Acked: meta += "\xE2\x9C\x93 Delivered"; cls = "green"; break;
                case MsgState::Rejected: meta += "Rejected"; cls = "red"; break;
                case MsgState::Failed: meta += "Not delivered"; cls = "red"; break;
                default: meta += msgStateName(m->state); break;
                }
            } else {
                meta += std::string("  via ") + msgViaName(m->via);
                if (m->relay[0]) meta += std::string(" (") + m->relay + ")";
            }
            GtkWidget *ml = label(meta, cls, false);
            addClass(ml, "small");
            if (!m->outgoing && m->path[0]) gtk_widget_set_tooltip_text(ml, m->path);
            GtkWidget *mrow = hbox(6);
            gtk_box_pack_start(GTK_BOX(mrow), ml, false, false, 0);
            if (m->outgoing && (m->state == MsgState::Failed || m->state == MsgState::Rejected)) {
                const uint32_t seq = m->seq;
                GtkWidget *rb = button("Retry", [seq] {
                    String err;
                    if (!messagesRetry(seq, err)) banner(std::string("Not sent: ") + err.c_str(), true);
                });
                gtk_button_set_relief(GTK_BUTTON(rb), GTK_RELIEF_NONE);
                gtk_box_pack_start(GTK_BOX(mrow), rb, false, false, 0);
            }
            gtk_box_pack_start(GTK_BOX(b), mrow, false, false, 0);
            gtk_widget_set_halign(b, m->outgoing ? GTK_ALIGN_END : GTK_ALIGN_START);
            if (m->outgoing) gtk_widget_set_margin_start(b, 40);
            else gtk_widget_set_margin_end(b, 40);
            gtk_box_pack_start(GTK_BOX(bubbles_), b, false, false, 0);
        }
        if (!shown) {
            GtkWidget *l = label("No messages with " + peer_ + " yet.", "dim");
            gtk_widget_set_halign(l, GTK_ALIGN_CENTER);
            gtk_box_pack_start(GTK_BOX(bubbles_), l, false, false, 0);
        }
        gtk_widget_show_all(bubbles_);
        g_idle_add(+[](gpointer p) -> gboolean {
            GtkAdjustment *a = gtk_scrolled_window_get_vadjustment(
                GTK_SCROLLED_WINDOW(static_cast<MessagesPage *>(p)->convScroll_));
            gtk_adjustment_set_value(a, gtk_adjustment_get_upper(a));
            return G_SOURCE_REMOVE;
        }, this);
    }

    void updateCount() {
        setText(count_, std::to_string(gtk_entry_get_text_length(GTK_ENTRY(entry_))) + "/67");
    }

    static bool spellWordChar(char c) { return isalnum((unsigned char)c) || c == '\'' || (unsigned char)c >= 0x80; }

    void hideSpelling() {
        gtk_widget_hide(spellBar_);
        spellBtns_.clear();
        spellOpts_.clear();
        spellSel_ = -1;
    }
    void clearSpelling() {
        gtk_container_foreach(GTK_CONTAINER(spellBar_), +[](GtkWidget *c, gpointer) { gtk_widget_destroy(c); },
                              nullptr);
        hideSpelling();
    }

    void applySpelling(size_t start, size_t n, const std::string &repl) {
        std::string t = gtk_entry_get_text(GTK_ENTRY(entry_));
        if (start + n > t.size()) return hideSpelling();
        t.replace(start, n, repl);
        spellEditing_ = true;
        gtk_entry_set_text(GTK_ENTRY(entry_), t.c_str());
        spellEditing_ = false;
        spellPrev_ = t;
        const glong chars = g_utf8_strlen(t.c_str(), (gssize)(start + repl.size() + 1));
        gtk_widget_grab_focus(entry_);
        gtk_editable_set_position(GTK_EDITABLE(entry_), (gint)chars);
        hideSpelling();
    }

    void selectSpelling(int i) {
        if (spellSel_ >= 0) removeClass(spellBtns_[spellSel_], "accent");
        spellSel_ = i;
        addClass(spellBtns_[spellSel_], "accent");
    }

    // Keys in the message box while suggestions show: Left/Right (or Tab)
    // pick one, Enter swaps it in. Untouched, Enter still sends.
    bool spellKey(guint key) {
        const int n = (int)spellBtns_.size();
        if (!n || !gtk_widget_get_visible(spellBar_)) return false;
        switch (key) {
            case GDK_KEY_Right:
            case GDK_KEY_Tab:
                selectSpelling(spellSel_ < 0 ? 0 : (spellSel_ + 1) % n);
                return true;
            case GDK_KEY_Left:
            case GDK_KEY_ISO_Left_Tab:
                selectSpelling(spellSel_ < 0 ? n - 1 : (spellSel_ + n - 1) % n);
                return true;
            case GDK_KEY_Return:
            case GDK_KEY_KP_Enter:
                if (spellSel_ < 0) return false;
                applySpelling(spellStart_, spellLen_, spellOpts_[spellSel_]);
                return true;
            default:
                return false;
        }
    }

    // When a word has just been finished by a space or punctuation and it is
    // not in the list, offer up to three replacements; clicking one swaps it
    // in. Typing on simply ignores them.
    void checkSpelling() {
        const std::string text = gtk_entry_get_text(GTK_ENTRY(entry_));
        const std::string prev = std::move(spellPrev_);
        spellPrev_ = text;
        if (spellEditing_) return;
        clearSpelling();
        if (!g_config.spellCheck || text.size() != prev.size() + 1) return;
        // One byte typed: it sits where the old and new text first differ.
        size_t at = 0;
        while (at < prev.size() && prev[at] == text[at]) ++at;
        if (text.compare(at + 1, std::string::npos, prev, at, std::string::npos) != 0) return;
        const size_t caret = at + 1;
        if (caret < 2) return;
        const char boundary = text[caret - 1];
        if (spellWordChar(boundary)) return;
        size_t end = caret - 1, start = end;
        while (start > 0 && spellWordChar(text[start - 1])) --start;
        // A word glued to the caret on the right is not finished.
        if (caret < text.size() && spellWordChar(text[caret])) return;
        const size_t n = end - start;
        const char *w = text.c_str() + start;
        if (!spell::shouldCheck(w, n)) return;
        const spell::Dict &d = spell::english();
        if (spell::known(d, w, n)) return;
        char out[spell::kMaxSuggest][spell::kMaxWord + 1];
        const int got = spell::suggest(d, w, n, out, spell::kMaxSuggest);
        spellStart_ = start;
        spellLen_ = n;
        for (int i = 0; i < got; ++i) {
            const std::string repl = out[i];
            if (text.size() - n + repl.size() > 67) continue;
            GtkWidget *b = button(repl, [this, start, n, repl] { applySpelling(start, n, repl); });
            gtk_widget_set_can_focus(b, false);
            gtk_box_pack_start(GTK_BOX(spellBar_), b, false, false, 0);
            spellBtns_.push_back(b);
            spellOpts_.push_back(repl);
        }
        if (spellBtns_.empty()) return;
        gtk_widget_show_all(spellBar_);
        gtk_widget_show(spellBar_);
    }

    void buildQuickMenu() {
        GtkWidget *menu = gtk_menu_new();
        for (size_t i = 0; i < AppConfig::kQuickMsgCount; ++i) {
            if (!g_config.quickMsgs[i].length()) continue;
            GtkWidget *mi = gtk_menu_item_new_with_label(g_config.quickMsgs[i].c_str());
            g_object_set_data(G_OBJECT(mi), "page", this);
            g_signal_connect(mi, "activate", G_CALLBACK(+[](GtkMenuItem *mi, gpointer) {
                auto *self = static_cast<MessagesPage *>(g_object_get_data(G_OBJECT(mi), "page"));
                gtk_entry_set_text(GTK_ENTRY(self->entry_), gtk_menu_item_get_label(mi));
                gtk_widget_grab_focus(self->entry_);
                gtk_editable_set_position(GTK_EDITABLE(self->entry_), -1);
            }), nullptr);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
        }
        gtk_widget_show_all(menu);
        gtk_menu_button_set_popup(GTK_MENU_BUTTON(quick_), menu);
    }

    void send() {
        const std::string text = entryText(entry_);
        if (peer_.empty() || text.empty()) return;
        String err;
        if (messagesSend(peer_.c_str(), text.c_str(), err)) {
            gtk_entry_set_text(GTK_ENTRY(entry_), "");
        } else {
            banner(std::string("Not sent: ") + err.c_str(), true);
        }
    }

    void newMessage() {
        std::string to;
        if (!askText("New message", "To which station? (callsign, with -SSID if it has one)", to, 9)) return;
        to = upperTrim(to);
        if (to.empty()) return;
        openPeer(to);
    }

    void deleteThread() {
        if (peer_.empty()) return;
        if (!confirm("Delete the conversation with " + peer_ + "?", "Delete")) return;
        messagesDeleteThread(peer_.c_str());
        closePeer();
    }

    GtkWidget *root_, *left_, *sep_, *right_, *threads_, *empty_;
    GtkWidget *rightCol_, *narrowBar_, *narrowSep_, *combo_, *pick_;
    bool syncing_ = false;   // rebuilding the drop-down list, not the user picking
    GtkWidget *peerLbl_, *bubbles_, *convScroll_, *hint_, *entry_, *quick_, *count_, *sendBtn_;
    GtkWidget *spellBar_ = nullptr;
    std::vector<GtkWidget *> spellBtns_;   // the suggestion buttons, left to right
    std::vector<std::string> spellOpts_;
    int spellSel_ = -1;                     // picked with the keys, -1 for none
    size_t spellStart_ = 0, spellLen_ = 0;  // the word they replace, in bytes
    std::string spellPrev_;
    bool spellEditing_ = false;
    std::string peer_;
    bool wide_ = true;
    uint32_t gen_ = ~0u;
};

}  // namespace

Page *makeMessagesPage() { return new MessagesPage(); }

}  // namespace gapp
