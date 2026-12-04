#include "EditorPane.hpp"
#include "core/Zoom.hpp"
#include "Menus.hpp"
#include "core/Tags.hpp"
#include "Log.hpp"

#include "core/Enclosures.hpp"
#include "core/DataUri.hpp"   // s078b
#include "DataImage.hpp"       // s078b

#include <gdkmm/clipboard.h>
#include <gdkmm/device.h>
#include <gdkmm/seat.h>
#include <gdkmm/contentformats.h>
#include <gdkmm/texture.h>
#include <gtkmm/button.h>
#include <gtkmm/cssprovider.h>
#include <gtkmm/icontheme.h>
#include <gtkmm/label.h>
#include <gtkmm/picture.h>
#include <gtkmm/popover.h>
#include <gtkmm/scrolledwindow.h>
#include <gtkmm/separator.h>
#include <glibmm/main.h>
#include <algorithm>
#include <memory>
#include <set>
#include <pango/pango-attributes.h>

// EditorPane.cpp -- the note surface. Reads and writes through NodeSource only,
// and gets every styling answer from core::scan.

namespace jot {
namespace {

// Dim grey for syntax marks. A fixed mid-grey ON PURPOSE: the body's own text
// colour comes from whatever theme Appearance::follow_system() landed on, and a
// mid-grey is legible against both ends of that without this file having to
// know which one is current or re-tag the buffer when the desktop flips. If a
// theme ever makes it wrong, the fix is a colour that follows the theme's
// dim-label, not a second tag table.
constexpr double MARK_R = 0.55, MARK_G = 0.55, MARK_B = 0.58;

Gdk::RGBA rgba(double r, double g, double b, double a = 1.0) {
    Gdk::RGBA c;
    c.set_rgba(r, g, b, a);
    return c;
}

// s021b: code's tint. A mid-grey at low alpha, for the same reason MARK is a
// mid-grey: it reads against a light AND a dark theme without knowing which.
constexpr double CODE_A = 0.13;

// The bubble's look, installed once per display. `alpha(currentColor, ..)`
// follows the theme's text colour, so the bubble is a shade darker than the
// page in light mode and a shade lighter in dark mode.
void install_code_css() {
    static bool done = false;
    if (done) return;
    auto display = Gdk::Display::get_default();
    if (!display) return;
    auto css = Gtk::CssProvider::create();
    css->load_from_data(
        ".jot-codeblock { background-color: alpha(currentColor, 0.07);"
        "                 border-radius: 8px; padding: 4px 6px 10px 12px; }"
        ".jot-codeblock .jot-code { font-family: monospace; }"
        ".jot-codeblock .jot-code-lang { font-size: smaller; opacity: 0.6; }");
    gtk_style_context_add_provider_for_display(display->gobj(), GTK_STYLE_PROVIDER(css->gobj()),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    done = true;
}

}  // namespace

EditorPane::EditorPane(std::string_view name)
    : widgets::Box(name, Gtk::Orientation::VERTICAL, 6),
      m_fmt_bar("editor.fmt", Gtk::Orientation::HORIZONTAL, 2),
      m_fmt_heading("editor.fmt.heading"),
      m_scroll("editor.scroll"),
      m_body("editor.body"),
      m_status("editor.status"),
      m_stack("editor.stack"),
      m_overlay("editor.overlay"),
      m_zoom_chip("editor.zoom_chip"),
      m_read_scroll("editor.read_scroll"),
      m_read("editor.read") {
    set_margin(12);

    m_body.set_wrap_mode(Gtk::WrapMode::WORD_CHAR);
    // NOT monospace any more, and that is the visible half of this milestone.
    // s003 set it because the body showed markdown as source and source wants a
    // fixed pitch. The body is now prose that happens to carry marks, so it
    // gets the reading font and `code` gets monospace back via its own tag.
    m_body.set_left_margin(10);
    m_body.set_right_margin(10);
    m_body.set_top_margin(8);
    m_body.set_bottom_margin(8);
    m_body.set_pixels_below_lines(2);
    m_scroll.set_child(m_body);
    m_scroll.set_policy(Gtk::PolicyType::AUTOMATIC, Gtk::PolicyType::AUTOMATIC);
    m_scroll.set_vexpand(true);
    m_scroll.set_has_frame(true);

    // ── the reading view (s021) ─────────────────────────────────────────────
    // A second TextView, never editable, with the same margins and the same
    // tag table, so a heading is the same size in both and flipping between
    // them does not make the note jump. Selectable: copying from a note you
    // are reading is the most ordinary thing to want.
    m_read.set_wrap_mode(Gtk::WrapMode::WORD_CHAR);
    m_read.set_left_margin(10);
    m_read.set_right_margin(10);
    m_read.set_top_margin(8);
    m_read.set_bottom_margin(8);
    m_read.set_pixels_below_lines(4);
    m_read.set_editable(false);
    m_read.set_cursor_visible(false);
    m_read_scroll.set_child(m_read);
    m_read_scroll.set_policy(Gtk::PolicyType::AUTOMATIC, Gtk::PolicyType::AUTOMATIC);
    m_read_scroll.set_vexpand(true);
    m_read_scroll.set_has_frame(true);

    m_stack.add(m_scroll, "source");
    m_stack.add(m_read_scroll, "reading");
    m_stack.set_transition_type(Gtk::StackTransitionType::CROSSFADE);
    m_stack.set_transition_duration(120);
    m_stack.set_vexpand(true);
    build_format_bar();
    append(m_fmt_bar);
    build_tag_strip();   // s062: the note's tags, over its text
    // s053b: the zoom. Both text views carry `jot-note-text`, and ONE sheet
    // sets its font-size as a percent -- headings (tag scales), code, drawn
    // bullets and Reading's code bubbles all follow, being relative to it.
    m_body.add_css_class("jot-note-text");
    m_read.add_css_class("jot-note-text");
    m_overlay.set_child(m_stack);
    m_overlay.set_vexpand(true);
    m_zoom_chip.add_css_class("jot-zoom-chip");
    m_zoom_chip.set_halign(Gtk::Align::END);
    m_zoom_chip.set_valign(Gtk::Align::END);
    m_zoom_chip.set_margin_end(18);
    m_zoom_chip.set_margin_bottom(12);
    m_zoom_chip.set_can_focus(false);
    m_zoom_chip.set_tooltip_text("Text size \u2014 click for 100% (Ctrl+0). "
                                 "Ctrl+= bigger, Ctrl+\u2212 smaller, or Ctrl+scroll.");
    m_zoom_chip.set_visible(false);
    m_zoom_chip.signal_clicked().connect([this]() { zoom_reset(); });
    m_overlay.add_overlay(m_zoom_chip);
    // Ctrl+scroll over the note, in CAPTURE so the scrolled windows never see
    // it (a plain scroll still scrolls).
    m_zoom_wheel = Gtk::EventControllerScroll::create();
    m_zoom_wheel->set_flags(Gtk::EventControllerScroll::Flags::VERTICAL);
    m_zoom_wheel->set_propagation_phase(Gtk::PropagationPhase::CAPTURE);
    m_zoom_wheel->signal_scroll().connect(
        [this](double, double dy) {
            const auto st = m_zoom_wheel->get_current_event_state();
            if ((st & Gdk::ModifierType::CONTROL_MASK) != Gdk::ModifierType::CONTROL_MASK) {
                m_zoom_scroll = 0.0;
                return false;
            }
            m_zoom_scroll += dy;
            while (m_zoom_scroll <= -1.0) { m_zoom_scroll += 1.0; zoom_in(); }
            while (m_zoom_scroll >= 1.0)  { m_zoom_scroll -= 1.0; zoom_out(); }
            return true;
        },
        false);
    m_overlay.add_controller(m_zoom_wheel);
    // s053c: and on the right-click menu of the note, in every view -- GTK
    // adds these below its own Cut / Copy / Paste.
    {
        auto extra = Gio::Menu::create();
        extra->append_section(menus::zoom_menu());
        m_body.set_extra_menu(extra);
        m_read.set_extra_menu(extra);
    }
    append(m_overlay);
    set_zoom(m_zoom);

    m_read_click = Gtk::GestureClick::create();
    m_read_click->set_button(GDK_BUTTON_PRIMARY);
    m_read_click->signal_released().connect(
        [this](int n, double x, double y) { on_read_click(n, x, y); });
    m_read.add_controller(m_read_click);
    m_read_motion = Gtk::EventControllerMotion::create();
    m_read_motion->signal_motion().connect([this](double x, double y) { on_read_motion(x, y); });
    m_read.add_controller(m_read_motion);

    // ── the status line, RETIRED ────────────────────────────────────────────
    // It existed to prove by looking that a drag preserved identity instead of
    // minting a new id the way Notr's did. That test has been run and it held,
    // and everything else it carried -- the parent, the child count, the
    // protected state -- is now in the drawer, where it has room to say the
    // parent's TITLE instead of its id.
    //
    // What survives is the blank state and only the blank state: an editor
    // showing nothing, with no explanation, looks broken rather than empty. It
    // is hidden the moment a note is shown.
    m_status.set_xalign(0.0f);
    m_status.add_css_class("dim-label");
    m_status.set_wrap(true);
    append(m_status);

    build_tags();

    m_body.get_buffer()->signal_changed().connect([this]() {
        write_body();
        queue_restyle();
    });
    // s027: an erase that takes a newline with it may have removed a list
    // item. BEFORE the default handler, while the range still holds the text.
    m_body.get_buffer()->signal_erase().connect(
        [this](Gtk::TextBuffer::iterator& a, Gtk::TextBuffer::iterator& b) {
            if (m_loading || m_applying || m_undoing || m_renumber_queued || m_id.empty()) return;
            if (a.get_line() == b.get_line()) return;
            m_renumber_queued = true;
            Glib::signal_idle().connect_once([this]() { renumber_after_delete(); });
        },
        false);
    m_body.get_buffer()->signal_undo().connect([this]() { m_undoing = true; }, false);
    m_body.get_buffer()->signal_undo().connect([this]() { m_undoing = false; }, true);
    m_body.get_buffer()->signal_redo().connect([this]() { m_undoing = true; }, false);
    m_body.get_buffer()->signal_redo().connect([this]() { m_undoing = false; }, true);
    // s022: the reveal follows the cursor. mark-set fires for every mark on
    // every keystroke; on_cursor_moved looks only at the two that bound the
    // cursor and the selection, and returns at once if their lines held.
    m_body.get_buffer()->signal_mark_set().connect(
        [this](const Gtk::TextBuffer::iterator&, const Glib::RefPtr<Gtk::TextBuffer::Mark>& m) {
            auto buf = m_body.get_buffer();
            if (m == buf->get_insert() || m == buf->get_selection_bound()) on_cursor_moved();
        });

    // Click-to-tick. Attached to the TextView and deliberately NOT claiming the
    // event: a click that misses a checkbox must still place the cursor, which
    // is what a text view's own handler is for.
    m_click = Gtk::GestureClick::create();
    m_click->set_button(GDK_BUTTON_PRIMARY);
    m_click->signal_released().connect(
        [this](int n, double x, double y) { on_body_click(n, x, y); });
    m_body.add_controller(m_click);

    // s023: Live Preview draws over the text, and what it draws can be
    // clicked. CAPTURE, so a hit on a drawn box or a Copy button is claimed
    // before the text view places a cursor there (which would reveal the
    // line and take the thing you clicked away). A miss is not claimed.
    m_body.draw_above = [this](GtkSnapshot* snap) { draw_live(snap); };
    m_press = Gtk::GestureClick::create();
    m_press->set_button(GDK_BUTTON_PRIMARY);
    m_press->set_propagation_phase(Gtk::PropagationPhase::CAPTURE);
    m_press->signal_pressed().connect(
        [this](int n, double x, double y) { on_body_press(n, x, y); });
    m_body.add_controller(m_press);
    // s025b: which mouse button state the text view is in. A legacy
    // controller sees raw presses and releases -- a click gesture does not
    // report a release once the pointer has dragged -- and claims nothing.
    // The reveal runs on idle AFTER the release, so every release handler
    // (the text view's, on_body_click's) has finished on the old layout.
    m_button_watch = Gtk::EventControllerLegacy::create();
    m_button_watch->set_propagation_phase(Gtk::PropagationPhase::CAPTURE);
    m_button_watch->signal_event().connect([this](const Glib::RefPtr<const Gdk::Event>& ev) {
        const auto t = ev->get_event_type();
        if (t == Gdk::Event::Type::BUTTON_PRESS) {
            m_button_down = true;
        } else if (t == Gdk::Event::Type::BUTTON_RELEASE) {
            m_button_down = false;
            if (m_reveal_pending) Glib::signal_idle().connect_once([this]() { flush_reveal(); });
        }
        return false;
    }, false);
    m_body.add_controller(m_button_watch);
    // A release the note never hears (a text drag that became a drop
    // somewhere else) must not leave the reveal stuck. The next pointer
    // motion over the note with no button in ITS state, or any key, says the
    // button is up. Event state, not a device query: under Xvfb the device
    // reported no button mid-drag and the reveal fired under the drag.
    auto unstick = [this](const char* why) {
        if (!m_button_down) return;
        m_button_down = false;
        if (auto lg = log::get(log::Area::Editor)) lg->debug("live: release missed ({})", why);
        if (m_reveal_pending) Glib::signal_idle().connect_once([this]() { flush_reveal(); });
    };
    m_button_watch->signal_event().connect([unstick](const Glib::RefPtr<const Gdk::Event>& ev) {
        const auto t = ev->get_event_type();
        const auto held = Gdk::ModifierType::BUTTON1_MASK | Gdk::ModifierType::BUTTON2_MASK |
                          Gdk::ModifierType::BUTTON3_MASK;
        if (t == Gdk::Event::Type::MOTION_NOTIFY && (ev->get_modifier_state() & held) == Gdk::ModifierType{})
            unstick("motion, no button");
        else if (t == Gdk::Event::Type::KEY_PRESS)
            unstick("key");
        return false;
    }, false);

    m_body_motion = Gtk::EventControllerMotion::create();
    m_body_motion->signal_motion().connect([this](double x, double y) { on_body_motion(x, y); });
    m_body.add_controller(m_body_motion);

    // ── a drop of files (s016b) ─────────────────────────────────────────────
    // CAPTURE phase, on the text view itself: GtkTextView has its own drop
    // target for text, in the bubble phase, and a drag from Files offers the
    // file list AS text too (the uri). Heard second, a dropped photo would
    // arrive as the string "file:///home/..." typed into the note. Heard
    // first, it arrives as a file. A drop that holds no image is refused and
    // nothing is inserted -- non-image enclosures are a later milestone.
    // s019: every action, so a modified drag is not refused and we can SEE
    // which one arrived. Scott's log: on GNOME Wayland a held Ctrl+Shift never
    // reaches jot -- Wayland has no LINK action, and Files holds the keyboard.
    // What the compositor does pass is the drag ACTION (Shift -> MOVE). A
    // MOVE or ASK is read as "the other mode", and is never FINISHED as a
    // move: see kAccept and on_drop.
    m_drop = Gtk::DropTarget::create(GDK_TYPE_FILE_LIST, kAccept);
    m_drop->set_propagation_phase(Gtk::PropagationPhase::CAPTURE);
    m_drop->signal_drop().connect(
        [this](const Glib::ValueBase& v, double x, double y) { return on_drop(v, x, y); },
        false);
    m_body.add_controller(m_drop);

    // ── a paste of a picture (s016b) ────────────────────────────────────────
    // "paste-clipboard" is the keybinding signal Ctrl+V AND the context menu
    // both emit, so hooking it covers both. Connected with the C API because
    // gtkmm 4.10 does not wrap it; run before the default handler, which it
    // stops only when the clipboard holds an image and NO text.
    g_signal_connect(m_body.gobj(), "paste-clipboard", G_CALLBACK(&EditorPane::paste_trampoline),
                     this);

    show_node("");
}

// ─────────────────────────────────────────────────────────────────────────────
// Enclosures in. Recognise, locate, emit -- nothing here writes a file.
// ─────────────────────────────────────────────────────────────────────────────
const Gdk::DragAction EditorPane::kAccept = Gdk::DragAction::COPY | Gdk::DragAction::MOVE |
                                             Gdk::DragAction::LINK | Gdk::DragAction::ASK;

bool EditorPane::on_drop(const Glib::ValueBase& value, double x, double y) {
    if (!m_body.get_editable() || m_id.empty()) return false;
    auto* list = static_cast<GdkFileList*>(g_value_get_boxed(value.gobj()));
    if (!list) return false;

    std::vector<std::string> paths;
    GSList* files = gdk_file_list_get_files(list);
    for (GSList* l = files; l; l = l->next) {
        char* p = g_file_get_path(G_FILE(l->data));
        if (p) paths.emplace_back(p);   // any file (s018); a folder is refused by the ingest, aloud
        g_free(p);
    }
    g_slist_free(files);

    if (paths.empty()) {
        if (auto lg = log::get(log::Area::Editor))
            lg->info("drop refused: nothing local among the dropped files");
        return false;
    }

    int bx = 0, by = 0;
    m_body.window_to_buffer_coords(Gtk::TextWindowType::WIDGET, static_cast<int>(x),
                                   static_cast<int>(y), bx, by);
    Gtk::TextIter it;
    m_body.get_iter_at_location(it, bx, by);
    const int offset = it.get_offset();

    // s019: did the drop ask for the OTHER mode? Scott's log (s019c) settled
    // it for GNOME Wayland: only the ACTION witness below (a Shift-drag
    // arrives as MOVE, raw=2) ever fires. The first three are kept for X11,
    // where GTK's own Ctrl+Shift = LINK convention does reach us:
    //   the drop event's modifiers, the keyboard's modifiers right now, and
    //   the action the source settled on (LINK and not COPY).
    const auto kBoth = Gdk::ModifierType::CONTROL_MASK | Gdk::ModifierType::SHIFT_MASK;
    const auto ev_state = m_drop->get_current_event_state();
    const bool by_event = (ev_state & kBoth) == kBoth;
    bool by_keyboard = false;
    if (auto display = m_body.get_display())
        if (auto seat = display->get_default_seat())
            if (auto kb = seat->get_keyboard())
                by_keyboard = (kb->get_modifier_state() & kBoth) == kBoth;
    bool by_action = false;
    if (auto drop = m_drop->get_current_drop()) {
        const auto a = drop->get_actions();
        by_action = (a & Gdk::DragAction::LINK) == Gdk::DragAction::LINK &&
                    (a & Gdk::DragAction::COPY) != Gdk::DragAction::COPY;
    }
    // s019c: a MOVE or an ASK is a modified drag too. The raw action is
    // logged as bits (1 copy, 2 move, 4 link, 8 ask) so a drag nobody here
    // can make still says what it was.
    int raw = -1;
    bool by_move = false;
    if (auto drop = m_drop->get_current_drop()) {
        const auto a = drop->get_actions();
        raw = static_cast<int>(a);
        by_move = (a & Gdk::DragAction::COPY) != Gdk::DragAction::COPY &&
                  ((a & Gdk::DragAction::MOVE) == Gdk::DragAction::MOVE ||
                   (a & Gdk::DragAction::ASK) == Gdk::DragAction::ASK);
        // NEVER let the source believe it was moved: GTK finishes the drop
        // with (our actions & its actions), so narrowing ours to COPY makes a
        // MOVE finish as "nothing" and Files deletes nothing. Restored on an
        // idle, after GTK has finished this drop.
        if (by_move) {
            m_drop->set_actions(Gdk::DragAction::COPY);
            Glib::signal_idle().connect_once([this]() { m_drop->set_actions(kAccept); });
        }
    }
    const bool flip = by_event || by_keyboard || by_action || by_move;
    if (auto lg = log::get(log::Area::Editor))
        lg->info("drop: {} file(s) at offset {}; flip={} (event={} keyboard={} action={} "
                 "move={} raw={})",
                 paths.size(), offset, flip, by_event, by_keyboard, by_action, by_move, raw);
    m_sig_dropped.emit(paths, offset, flip);
    return true;
}

void EditorPane::paste_trampoline(GtkTextView*, gpointer self) {
    static_cast<EditorPane*>(self)->on_paste_clipboard();
}

void EditorPane::on_paste_clipboard() {
    if (!m_body.get_editable() || m_id.empty()) return;
    auto clip = m_body.get_clipboard();
    auto formats = clip ? clip->get_formats() : Glib::RefPtr<Gdk::ContentFormats>{};
    if (!formats) return;
    // Text wins whenever there is text. An app that copies a selection often
    // offers a picture of it as well (office suites do), and the user copied
    // WORDS. Only a clipboard that is a picture and nothing readable becomes
    // an enclosure -- a screenshot, a browser's Copy Image.
    const bool image = formats->contain_gtype(GDK_TYPE_TEXTURE);
    const bool text  = formats->contain_gtype(G_TYPE_STRING);
    if (!image || text) return;

    g_signal_stop_emission_by_name(m_body.gobj(), "paste-clipboard");
    const int offset = cursor_offset();
    const core::NodeId id = m_id;
    if (auto lg = log::get(log::Area::Editor)) lg->info("paste: an image, at offset {}", offset);

    clip->read_texture_async([this, clip, offset, id](Glib::RefPtr<Gio::AsyncResult>& r) {
        Glib::RefPtr<Gdk::Texture> tex;
        try {
            tex = clip->read_texture_finish(r);
        } catch (const Glib::Error& e) {
            if (auto lg = log::get(log::Area::Editor))
                lg->warn("paste: the clipboard image could not be read: {}", e.what());
            return;
        }
        // The note may have changed while the clipboard answered. An image
        // pasted into one note must not land in the next one you clicked.
        if (!tex || id != m_id) return;
        auto bytes = tex->save_to_png_bytes();
        if (!bytes) return;
        gsize n = 0;
        const auto* data = static_cast<const char*>(bytes->get_data(n));
        m_sig_pasted.emit(std::string(data, n), offset);
    }, Glib::RefPtr<Gio::Cancellable>{});
}

int EditorPane::cursor_offset() const {
    auto buf = const_cast<Gtk::TextView&>(static_cast<const Gtk::TextView&>(m_body)).get_buffer();
    return buf->get_insert()->get_iter().get_offset();
}

void EditorPane::select_range(int cp, int len) {
    if (cp < 0 || m_id.empty()) return;
    const core::NodeId id = m_id;
    Glib::signal_idle().connect_once([this, id, cp, len]() {
        if (m_id != id) return;                      // moved on before the idle ran
        auto buf = m_body.get_buffer();
        const int n = buf->end().get_offset();
        auto a = buf->get_iter_at_offset(std::min(cp, n));
        auto b = buf->get_iter_at_offset(std::min(cp + std::max(len, 0), n));
        buf->select_range(a, b);
        m_body.scroll_to(buf->get_insert(), 0.2);
        m_body.grab_focus();
    });
}

bool EditorPane::insert_block(int cp_offset, const std::string& text) {
    if (!m_body.get_editable() || m_id.empty() || text.empty()) return false;
    auto buf = m_body.get_buffer();
    auto it = buf->get_iter_at_offset(cp_offset);
    std::string block = text;
    if (!it.starts_line()) block = "\n" + block;
    if (!it.ends_line()) block += "\n";
    it = buf->insert(it, block);
    buf->place_cursor(it);
    return true;
}

// ─────────────────────────────────────────────────────────────────────────────
// build_tags -- the tag table, created ONCE, in core::all_styles() order.
//
// The order is load-bearing. GtkTextTag priority is creation order and later
// wins, and core::all_styles() puts Mark last precisely so a dimmed asterisk
// inside a bold run stays dimmed. Iterating that list rather than writing the
// tags out by hand is what keeps the scan and the table from drifting: a style
// added to the enum without a case below fails to compile.
// ─────────────────────────────────────────────────────────────────────────────
void EditorPane::build_tags() {
    make_tags(m_body.get_buffer(), m_tags);
    make_tags(m_read.get_buffer(), m_read_tags);   // s021: one table, two buffers
    // s021b: in SOURCE, a fenced block's lines -- fences included -- sit on
    // one full-width tint, so the block is a block while you edit it. The
    // lines INSIDE get this tag INSTEAD of Code (see restyle): Code carries
    // the inline tint, and stacked on the paragraph tint it doubled every
    // glyph's shade. (A "transparent" text background to cancel it drew
    // BLACK under GTK 4.14 -- seen under Xvfb, s021b.)
    m_codeblock_tag = m_body.get_buffer()->create_tag("md-codeblock");
    m_codeblock_tag->property_paragraph_background_rgba() = rgba(0.5, 0.5, 0.5, CODE_A);
    m_codeblock_tag->property_family() = "monospace";
    m_codeblock_tag->property_scale() = 0.92;

    // s035b: the tag line (core::find_tag_line) as a band -- a callout across
    // the foot of the note, in Live Preview and Reading. Green from the tags'
    // own colour at low alpha, so it reads on a light and a dark theme alike.
    for (auto* which : {&m_tagline_tag, &m_read_tagline_tag}) {
        auto buf = which == &m_tagline_tag ? m_body.get_buffer() : m_read.get_buffer();
        *which = buf->create_tag(which == &m_tagline_tag ? "md-tagline" : "md-tagline-read");
        (*which)->property_paragraph_background_rgba() = rgba(0.42, 0.56, 0.36, 0.14);
        (*which)->property_pixels_above_lines() = 6;
        (*which)->property_pixels_below_lines() = 6;
        (*which)->property_left_margin() = 16;
    }

    // s023: room at the left of a bullet / task line whose mark is hidden, so
    // the drawn glyph has somewhere to sit. The view's own margin is 10.
    m_hang_tag = m_body.get_buffer()->create_tag("md-hang");
    m_hang_tag->property_left_margin() = 32;

    // s022: Live Preview's one tag. Created LAST so nothing outranks it.
    m_hidden_tag = m_body.get_buffer()->create_tag("md-hidden");
    m_hidden_tag->property_invisible() = true;
}

void EditorPane::make_tags(const Glib::RefPtr<Gtk::TextBuffer>& buf,
                           std::map<core::Style, Glib::RefPtr<Gtk::TextTag>>& out) {
    for (const core::Style s : core::all_styles()) {
        auto tag = buf->create_tag(core::tag_name(s));
        switch (s) {
            case core::Style::Mark:
                tag->property_foreground_rgba() = rgba(MARK_R, MARK_G, MARK_B);
                break;
            // Headings scale rather than name a point size, so they stay
            // proportional to whatever the user's document font is.
            case core::Style::H1:
                tag->property_scale() = PANGO_SCALE_XX_LARGE;
                tag->property_weight() = Pango::Weight::BOLD;
                tag->property_pixels_above_lines() = 14;
                break;
            case core::Style::H2:
                tag->property_scale() = PANGO_SCALE_X_LARGE;
                tag->property_weight() = Pango::Weight::BOLD;
                tag->property_pixels_above_lines() = 12;
                break;
            case core::Style::H3:
                tag->property_scale() = PANGO_SCALE_LARGE;
                tag->property_weight() = Pango::Weight::BOLD;
                tag->property_pixels_above_lines() = 10;
                break;
            case core::Style::H4:
            case core::Style::H5:
            case core::Style::H6:
                tag->property_weight() = Pango::Weight::BOLD;
                tag->property_pixels_above_lines() = 8;
                break;
            case core::Style::Bold:
                tag->property_weight() = Pango::Weight::BOLD;
                break;
            case core::Style::Italic:
                tag->property_style() = Pango::Style::ITALIC;
                break;
            case core::Style::Code:
                tag->property_family() = "monospace";
                tag->property_scale() = 0.92;
                // s021b: inline `code` sits on a faint tint, like everywhere
                // else markdown is read.
                tag->property_background_rgba() = rgba(0.5, 0.5, 0.5, CODE_A);
                break;
            case core::Style::Strike:
                tag->property_strikethrough() = true;
                tag->property_foreground_rgba() = rgba(MARK_R, MARK_G, MARK_B);
                break;
            case core::Style::Link:
                tag->property_underline() = Pango::Underline::SINGLE;
                tag->property_foreground_rgba() = rgba(0.26, 0.52, 0.88);
                break;
            case core::Style::Tag:
                // A tag reads as a label, not as a link. s035 made it clickable
                // (Ctrl+click here, a plain click in Reading -> the Tags view)
                // and it still gets NO underline: a line of #tags underlined
                // reads as a row of links to somewhere else, and a tag is a word
                // in your own text. Reading shows the hand on hover.
                tag->property_foreground_rgba() = rgba(0.42, 0.56, 0.36);
                tag->property_weight() = Pango::Weight::SEMIBOLD;
                break;
            case core::Style::Quote:
                tag->property_style() = Pango::Style::ITALIC;
                tag->property_left_margin() = 28;
                tag->property_foreground_rgba() = rgba(MARK_R, MARK_G, MARK_B);
                break;
            case core::Style::TaskDone:
                // A done task dims and strikes rather than disappearing. The
                // whole reason tasks live inside prose in jot is that the prose
                // is the record; a finished line still has to be readable.
                tag->property_strikethrough() = true;
                tag->property_foreground_rgba() = rgba(MARK_R, MARK_G, MARK_B);
                break;
            case core::Style::Rule:
                // A `---` line reads as an actual rule when it is struck
                // through: three hyphens with a line across them is a line.
                tag->property_strikethrough() = true;
                break;
        }
        out.emplace(s, tag);
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// restyle -- rescan the whole body and re-apply every tag.
//
// WHOLE BUFFER, not the edited line, and that is not laziness: a fence opened
// on line 3 changes what every line below it is, so there is no correct
// line-local markdown restyle. The selftest holds the scan to 14ms on a
// 16000-line body, which is far past any note, so the honest cheap thing is to
// do all of it.
// ─────────────────────────────────────────────────────────────────────────────
void EditorPane::restyle() {
    auto buf = m_body.get_buffer();
    if (!buf) return;

    m_styling = true;
    const auto b = buf->begin(), e = buf->end();
    for (const auto& [style, tag] : m_tags) buf->remove_tag(tag, b, e);
    if (m_codeblock_tag) buf->remove_tag(m_codeblock_tag, b, e);
    if (m_hidden_tag) buf->remove_tag(m_hidden_tag, b, e);
    if (m_hang_tag) buf->remove_tag(m_hang_tag, b, e);
    if (m_tagline_tag) buf->remove_tag(m_tagline_tag, b, e);
    for (const auto& [h, tag] : m_room_tags) buf->remove_tag(tag, b, e);

    // include_hidden_chars=TRUE, and since s022 it matters: Live Preview's
    // marks are invisible text, and `false` would scan -- and WRITE TO DISK --
    // the note with its marks missing.
    // .raw() because the scanner works in bytes and Glib::ustring's own
    // iteration is in characters -- taking the bytes here, and taking the
    // codepoint offsets back out of the scan, is the whole of the UTF-8 story
    // on this side of the seam.
    m_text = buf->get_text(/*include_hidden_chars=*/true).raw();
    m_scan = core::scan(m_text);

    // s021b: a code-block line is styled by md-codeblock below, not by Code.
    std::set<int> block_lines;
    for (const auto& ln : m_scan.lines)
        if (ln.block == core::Block::Code) block_lines.insert(ln.cp_begin);
    for (const auto& sp : m_scan.spans) {
        if (sp.style == core::Style::Code && block_lines.count(sp.cp_begin)) continue;
        const auto it = m_tags.find(sp.style);
        if (it == m_tags.end()) continue;
        buf->apply_tag(it->second,
                       buf->get_iter_at_offset(sp.cp_begin),
                       buf->get_iter_at_offset(sp.cp_end));
    }
    if (m_codeblock_tag)
        for (const auto& ln : m_scan.lines)
            if (ln.block == core::Block::Fence || ln.block == core::Block::Code) {
                auto lb = buf->get_iter_at_offset(ln.cp_begin);
                auto le = lb;
                le.forward_line();   // the newline too, so the tint spans the whole line
                buf->apply_tag(m_codeblock_tag, lb, le);
            }
    m_reveal_first = m_reveal_last = -1;   // force: the scan is new
    apply_live();
    apply_tagline();
    m_styling = false;
    if (m_reading) render_reading();   // s021: the view follows the source
}

// Coalesce to one restyle per idle. Typing fires `changed` per keystroke, and
// restyling on each of them would put a whole-buffer scan in the keystroke
// path. This is the shape Folio's sp_auto_sense uses, and the reason it uses
// it.
void EditorPane::queue_restyle() {
    if (m_restyle_queued || m_styling) return;
    m_restyle_queued = true;
    Glib::signal_idle().connect_once([this]() {
        m_restyle_queued = false;
        restyle();
    });
}

// ─────────────────────────────────────────────────────────────────────────────
// Live Preview (s022, s023). core::live_view decides; this tags and draws. Only ever from a
// FRESH scan: restyle calls it right after scanning, and a cursor move with a
// restyle still queued waits for that restyle rather than hide by offsets one
// keystroke old.
// ─────────────────────────────────────────────────────────────────────────────
void EditorPane::set_live(bool on) {
    if (on == m_live) return;
    m_live = on;
    m_reveal_first = m_reveal_last = -1;
    const bool was = m_styling;
    m_styling = true;
    apply_live();
    apply_tagline();
    m_styling = was;
    if (auto lg = log::get(log::Area::Editor))
        lg->info("view: live preview {} (note={})", on ? "on" : "off", m_id);
}

// s035b. Source shows the tag line as the text it is; Live Preview draws it
// as a band. Whole line plus its newline, so the tint spans the width.
void EditorPane::apply_tagline() {
    auto buf = m_body.get_buffer();
    if (!buf || !m_tagline_tag) return;
    buf->remove_tag(m_tagline_tag, buf->begin(), buf->end());
    if (!m_live) return;
    const core::TagLine tl = core::find_tag_line(m_text);
    if (!tl.found) return;
    auto lb = buf->get_iter_at_offset(tl.cp_begin);
    auto le = buf->get_iter_at_offset(tl.cp_end);
    if (!le.is_end()) le.forward_line();
    buf->apply_tag(m_tagline_tag, lb, le);
}

std::string EditorPane::body_text() const {
    auto buf = m_body.get_buffer();
    return buf ? buf->get_text(/*include_hidden_chars=*/true).raw() : std::string();
}

bool EditorPane::apply_outside_edit(const core::FmtEdit& ed) {
    if (!ed.ok || m_id.empty() || !m_body.get_editable()) return false;
    auto buf = m_body.get_buffer();
    const int cur = buf->get_insert()->get_iter().get_offset();
    const int removed = ed.cp_end - ed.cp_begin;
    const int added = static_cast<int>(Glib::ustring(ed.text).size());
    int keep = cur;
    if (cur >= ed.cp_end) keep = cur - removed + added;
    else if (cur > ed.cp_begin) keep = ed.cp_begin;
    core::FmtEdit e = ed;
    e.sel_begin = e.sel_end = keep;
    return apply_edit(e);
}

void EditorPane::apply_live() {
    auto buf = m_body.get_buffer();
    if (!buf || !m_hidden_tag) return;
    int first = -1, last = -1, sel_b = -1, sel_e = -1;
    std::pair<int, int> runs{-1, -1};
    std::vector<int> marks;
    if (m_live) {
        const auto ia = buf->get_insert()->get_iter();
        const auto ib = buf->get_selection_bound()->get_iter();
        first = std::min(ia.get_line(), ib.get_line());
        last  = std::max(ia.get_line(), ib.get_line());
        sel_b = std::min(ia.get_offset(), ib.get_offset());
        sel_e = std::max(ia.get_offset(), ib.get_offset());
        runs  = core::touched_runs(m_scan, sel_b, sel_e);
        marks = core::touched_marks(m_scan, first, last, sel_b, sel_e);
        if (first == m_reveal_first && last == m_reveal_last && runs == m_reveal_runs &&
            marks == m_reveal_marks)
            return;
    }
    m_reveal_first = first;
    m_reveal_last  = last;
    m_reveal_runs  = runs;
    m_reveal_marks = std::move(marks);
    const auto b = buf->begin(), e = buf->end();
    buf->remove_tag(m_hidden_tag, b, e);
    buf->remove_tag(m_hang_tag, b, e);
    for (const auto& [h, tag] : m_room_tags) buf->remove_tag(tag, b, e);
    m_images.clear();
    m_view = core::LiveView{};
    if (!m_live) {
        m_body.queue_draw();
        return;
    }

    m_view = core::live_view(m_scan, m_text, first, last, sel_b, sel_e);
    const int n = e.get_offset();
    auto hide = [&](int from, int to) {
        from = std::max(0, from);
        to   = std::min(to, n);
        if (to > from)
            buf->apply_tag(m_hidden_tag, buf->get_iter_at_offset(from), buf->get_iter_at_offset(to));
    };
    for (const auto& r : m_view.hidden) hide(r.begin, r.end);

    const int nlines = buf->get_line_count();
    for (const int line : m_view.hang_lines) {
        if (line >= nlines) continue;
        auto lb = buf->get_iter_at_line(line);
        auto le = lb;
        if (!le.ends_line()) le.forward_to_line_end();
        buf->apply_tag(m_hang_tag, lb, le);
    }

    // Pictures: hidden only if they load -- a missing one keeps its marks,
    // which then say what is missing. Fitted to the column, never enlarged.
    const int vw = m_body.get_width();
    const int maxw = vw > 200 ? std::min(520, vw - 60) : 520;
    for (const auto& d : m_view.decos) {
        if (d.kind != core::LiveDeco::Kind::Image || d.line >= nlines) continue;
        auto tex = texture_for(d.target);
        if (!tex || tex->get_width() <= 0) continue;
        const int w = std::min(tex->get_width(), maxw);
        const int h = tex->get_height() * w / tex->get_width();
        hide(d.cp, d.cp_end);
        auto& room = m_room_tags[h];
        if (!room) {
            room = buf->create_tag();
            room->property_pixels_below_lines() = h + 8;
        }
        auto lb = buf->get_iter_at_line(d.line);
        auto le = lb;
        if (!le.ends_line()) le.forward_to_line_end();
        buf->apply_tag(room, lb, le);
        m_images.push_back({d.line, tex, w, h});
    }
    m_body.queue_draw();
}

Glib::RefPtr<Gdk::Texture> EditorPane::texture_for(const std::string& target) {
    // s078b: a picture stored in the text itself. Cached by a hash of the
    // whole URI (it can be 100 KB -- not a key to keep twice), and a failure
    // IS cached: unlike a file, a data URI cannot turn up later unchanged.
    if (core::is_data_uri(target)) {
        const std::string key = "data#" + std::to_string(std::hash<std::string>{}(target)) + "#" +
                                std::to_string(target.size());
        if (auto it = m_tex_cache.find(key); it != m_tex_cache.end()) return it->second;
        Glib::RefPtr<Gdk::Texture> tex;
        if (auto pb = pixbuf_from_data_uri(target)) tex = Gdk::Texture::create_for_pixbuf(pb);
        m_tex_cache[key] = tex;
        return tex;
    }
    const std::string path = m_resolve ? m_resolve(target) : std::string{};
    if (path.empty()) return {};
    if (auto it = m_tex_cache.find(path); it != m_tex_cache.end()) return it->second;
    Glib::RefPtr<Gdk::Texture> tex;
    try {
        tex = Gdk::Texture::create_from_file(Gio::File::create_for_path(path));
    } catch (const Glib::Error&) {
        return {};   // not cached: the file may turn up
    }
    m_tex_cache[path] = tex;
    return tex;
}

// ─────────────────────────────────────────────────────────────────────────────
// draw_live (s023) -- Live Preview's pictures, in the text view's layer above
// the text, in BUFFER coordinates: they scroll and re-wrap with the text and
// nothing ever has to be moved. Hit areas are recorded as they are drawn.
// ─────────────────────────────────────────────────────────────────────────────
void EditorPane::draw_live(GtkSnapshot* snap) {
    m_box_hits.clear();
    m_copy_hits.clear();
    if (!m_live || (m_view.decos.empty() && m_images.empty())) return;
    auto buf = m_body.get_buffer();
    const int nlines = buf->get_line_count();
    Gdk::Rectangle vis;
    m_body.get_visible_rect(vis);
    GdkRGBA fg;
    gtk_widget_get_color(GTK_WIDGET(m_body.gobj()), &fg);
    const double right = vis.get_x() + vis.get_width() - m_body.get_right_margin();

    auto where = [this](const Gtk::TextBuffer::iterator& it) {
        Gdk::Rectangle strong, weak;
        m_body.get_cursor_locations(it, strong, weak);
        return strong;
    };
    auto cairo_over = [snap](double x, double y, double w, double h) {
        graphene_rect_t gr = GRAPHENE_RECT_INIT(static_cast<float>(x), static_cast<float>(y),
                                                static_cast<float>(w), static_cast<float>(h));
        return gtk_snapshot_append_cairo(snap, &gr);
    };

    for (const auto& d : m_view.decos) {
        if (d.line >= nlines) continue;
        using K = core::LiveDeco::Kind;
        if (d.kind == K::Bullet || d.kind == K::Box) {
            // NOT get_iter_location: with invisible text before it, GTK 4.14
            // reports x as if the hidden marks were still there (logged:
            // x=49 for text drawn at 32). The cursor's own position is right.
            const Gdk::Rectangle r = where(buf->get_iter_at_offset(d.cp));
            const double cy = r.get_y() + r.get_height() / 2.0;
            const double k = m_zoom / 100.0;   // s053b: marks grow with the text
            if (d.kind == K::Bullet) {
                cairo_t* cr = cairo_over(r.get_x() - 16 * k, r.get_y(), 16 * k, r.get_height());
                cairo_set_source_rgba(cr, fg.red, fg.green, fg.blue, 0.75);
                cairo_arc(cr, r.get_x() - 9 * k, cy, 2.6 * k, 0, 2 * G_PI);
                cairo_fill(cr);
                cairo_destroy(cr);
            } else {
                const double S = 14 * k;
                const double bx = r.get_x() - 21 * k, by = cy - S / 2;
                cairo_t* cr = cairo_over(bx - 2, by - 2, S + 4, S + 4);
                const double rad = 3 * k;
                cairo_new_sub_path(cr);
                cairo_arc(cr, bx + S - rad, by + rad, rad, -G_PI / 2, 0);
                cairo_arc(cr, bx + S - rad, by + S - rad, rad, 0, G_PI / 2);
                cairo_arc(cr, bx + rad, by + S - rad, rad, G_PI / 2, G_PI);
                cairo_arc(cr, bx + rad, by + rad, rad, G_PI, 3 * G_PI / 2);
                cairo_close_path(cr);
                if (d.checked) {
                    cairo_set_source_rgba(cr, 0.26, 0.52, 0.88, 1.0);
                    cairo_fill(cr);
                    cairo_set_source_rgba(cr, 1, 1, 1, 1);
                    cairo_set_line_width(cr, 2 * k);
                    cairo_move_to(cr, bx + 3.5 * k, by + 7.5 * k);
                    cairo_line_to(cr, bx + 6 * k, by + 10 * k);
                    cairo_line_to(cr, bx + 10.5 * k, by + 4.5 * k);
                    cairo_stroke(cr);
                } else {
                    cairo_set_source_rgba(cr, fg.red, fg.green, fg.blue, 0.55);
                    cairo_set_line_width(cr, 1.4);
                    cairo_stroke(cr);
                }
                cairo_destroy(cr);
                m_box_hits.push_back({Gdk::Rectangle(static_cast<int>(bx) - 3, static_cast<int>(by) - 3,
                                                     static_cast<int>(S) + 6, static_cast<int>(S) + 6),
                                      d.line});
            }
        } else if (d.kind == K::Rule) {
            auto it = buf->get_iter_at_line(d.line);
            int y = 0, h = 0;
            m_body.get_line_yrange(it, y, h);
            const Gdk::Rectangle r = where(it);
            const double x0 = r.get_x(), yy = y + h / 2.0;
            cairo_t* cr = cairo_over(x0, yy - 1, right - x0, 2);
            cairo_set_source_rgba(cr, fg.red, fg.green, fg.blue, 0.3);
            cairo_rectangle(cr, x0, yy - 0.5, right - x0, 1);
            cairo_fill(cr);
            cairo_destroy(cr);
        } else if (d.kind == K::Code) {
            auto it = buf->get_iter_at_line(d.line);
            int y = 0, h = 0;
            m_body.get_line_yrange(it, y, h);
            const double ix = right - 20, iy = y + 2;
            // The info string ("cpp"), dimmed, left of the button.
            if (!d.lang.empty()) {
                auto layout = m_body.create_pango_layout(d.lang);
                Pango::FontDescription fd = m_body.get_pango_context()->get_font_description();
                fd.set_size(fd.get_size() * 85 / 100);
                layout->set_font_description(fd);
                int lw = 0, lh = 0;
                layout->get_pixel_size(lw, lh);
                GdkRGBA dim = fg;
                dim.alpha = 0.55f;
                graphene_point_t pt = GRAPHENE_POINT_INIT(static_cast<float>(ix - 8 - lw),
                                                          static_cast<float>(iy + (16 - lh) / 2.0));
                gtk_snapshot_save(snap);
                gtk_snapshot_translate(snap, &pt);
                gtk_snapshot_append_layout(snap, layout->gobj(), &dim);
                gtk_snapshot_restore(snap);
            }
            auto theme = Gtk::IconTheme::get_for_display(m_body.get_display());
            auto icon = theme->lookup_icon(m_copied_line == d.line ? "object-select-symbolic"
                                                                   : "edit-copy-symbolic",
                                           16, m_body.get_scale_factor());
            if (icon) {
                graphene_point_t pt = GRAPHENE_POINT_INIT(static_cast<float>(ix), static_cast<float>(iy));
                gtk_snapshot_save(snap);
                gtk_snapshot_translate(snap, &pt);
                gtk_symbolic_paintable_snapshot_symbolic(GTK_SYMBOLIC_PAINTABLE(icon->gobj()), snap,
                                                         16, 16, &fg, 1);
                gtk_snapshot_restore(snap);
            }
            m_copy_hits.push_back({Gdk::Rectangle(static_cast<int>(ix) - 4, static_cast<int>(iy) - 3, 24, 22),
                                   d.line});
        }
    }

    for (const auto& im : m_images) {
        if (im.line >= nlines) continue;
        auto it = buf->get_iter_at_line(im.line);
        int y = 0, h = 0;
        m_body.get_line_yrange(it, y, h);
        const Gdk::Rectangle r = where(it);
        graphene_rect_t gr = GRAPHENE_RECT_INIT(static_cast<float>(r.get_x()),
                                                static_cast<float>(y + h - im.h - 6),
                                                static_cast<float>(im.w), static_cast<float>(im.h));
        gtk_snapshot_append_texture(snap, im.tex->gobj(), &gr);
    }
}

namespace {
bool hit(const Gdk::Rectangle& r, int x, int y) {
    return x >= r.get_x() && x < r.get_x() + r.get_width() && y >= r.get_y() &&
           y < r.get_y() + r.get_height();
}
}  // namespace

void EditorPane::on_body_press(int n_press, double x, double y) {
    if (n_press != 1 || m_id.empty()) return;
    int bx = 0, by = 0;
    m_body.window_to_buffer_coords(Gtk::TextWindowType::WIDGET, static_cast<int>(x),
                                   static_cast<int>(y), bx, by);
    if (m_live) {
        for (const auto& h : m_box_hits) {
            if (!hit(h.r, bx, by)) continue;
            m_press->set_state(Gtk::EventSequenceState::CLAIMED);
            if (!m_body.get_editable() || h.line >= static_cast<int>(m_scan.lines.size())) return;
            const auto& ln = m_scan.lines[static_cast<std::size_t>(h.line)];
            if (ln.cp_box_begin >= 0) toggle_task_at(h.line, ln.cp_box_begin - ln.cp_begin);
            return;
        }
        for (const auto& h : m_copy_hits) {
            if (!hit(h.r, bx, by)) continue;
            m_press->set_state(Gtk::EventSequenceState::CLAIMED);
            for (const auto& d : m_view.decos)
                if (d.kind == core::LiveDeco::Kind::Code && d.line == h.line) {
                    m_body.get_clipboard()->set_text(d.code);
                    if (auto lg = log::get(log::Area::Editor))
                        lg->info("live: code copied ({} byte(s))", d.code.size());
                    m_copied_line = h.line;
                    m_body.queue_draw();
                    Glib::signal_timeout().connect_once([this]() {
                        m_copied_line = -1;
                        m_body.queue_draw();
                    }, 1500);
                    break;
                }
            return;
        }
    }
    // Ctrl+click follows a link, in Source and Live Preview alike -- a plain
    // click is for putting the cursor in the label.
    const auto state = m_press->get_current_event_state();
    if ((state & Gdk::ModifierType::CONTROL_MASK) != Gdk::ModifierType::CONTROL_MASK) return;
    Gtk::TextBuffer::iterator it;
    int trailing = 0;
    if (!m_body.get_iter_at_position(it, trailing, bx, by)) return;
    const int off = it.get_offset();
    for (const auto& lk : m_scan.links) {
        if (lk.image || off < lk.cp_begin || off >= lk.cp_end) continue;
        m_press->set_state(Gtk::EventSequenceState::CLAIMED);
        if (auto lg = log::get(log::Area::Editor)) lg->info("editor: ctrl+click follow {}", lk.target);
        m_sig_link.emit(lk.target);
        return;
    }
    // s035: a #tag follows the same way, to the Tags view.
    for (const auto& tg : m_scan.tags) {
        if (off < tg.cp_begin || off >= tg.cp_end) continue;
        m_press->set_state(Gtk::EventSequenceState::CLAIMED);
        if (auto lg = log::get(log::Area::Editor)) lg->info("editor: ctrl+click tag #{}", tg.name);
        m_sig_tag.emit(tg.name);
        return;
    }
}

void EditorPane::on_body_motion(double x, double y) {
    bool hot = false;
    if (m_live) {
        int bx = 0, by = 0;
        m_body.window_to_buffer_coords(Gtk::TextWindowType::WIDGET, static_cast<int>(x),
                                       static_cast<int>(y), bx, by);
        for (const auto& h : m_box_hits) hot = hot || hit(h.r, bx, by);
        for (const auto& h : m_copy_hits) hot = hot || hit(h.r, bx, by);
    }
    gtk_widget_set_cursor_from_name(GTK_WIDGET(m_body.gobj()), hot ? "pointer" : "text");
}

void EditorPane::on_cursor_moved() {
    if (!m_live || m_loading || m_styling || m_restyle_queued) return;
    if (m_button_down) {
        // Mid-click (or mid-drag): the text view is hit-testing the layout
        // as it stands. Changing the invisible tags now swaps the line's
        // layout under it -- see m_button_watch. Wait for the release.
        if (!m_reveal_pending)
            if (auto lg = log::get(log::Area::Editor)) lg->debug("live: reveal deferred (button down)");
        m_reveal_pending = true;
        return;
    }
    m_styling = true;
    apply_live();
    m_styling = false;
}

void EditorPane::flush_reveal() {
    if (!m_reveal_pending || m_button_down) return;
    m_reveal_pending = false;
    if (!m_live || m_loading || m_styling || m_restyle_queued) return;
    if (auto lg = log::get(log::Area::Editor)) lg->debug("live: reveal after release");
    m_styling = true;
    apply_live();
    m_styling = false;
}

// ─────────────────────────────────────────────────────────────────────────────
// The format bar (s024). Every button is one core::Fmt; core::format says what
// the edit is and this applies it as ONE user action, so a single Ctrl+Z takes
// it back. The source stays the truth: nothing here is a style, it is text.
//
// Text glyphs, all of them, for now. Icons were tried first: under Xvfb the
// theme said it HAD view-list-bullet-symbolic and drew a broken-image square,
// so has_icon() is no guard. Scott is drawing jot's icons (Curvz); these are
// placeholders that cannot go blank in the meantime.
// ─────────────────────────────────────────────────────────────────────────────
void EditorPane::build_format_bar() {
    using F = core::Fmt;
    m_fmt_bar.add_css_class("toolbar");
    m_fmt_bar.set_margin_start(2);

    auto make = [this](const char* wname, F f, const char* markup, const char* tip) {
        auto* b = Gtk::make_managed<widgets::Button>(wname);
        auto* l = Gtk::make_managed<Gtk::Label>();
        l->set_markup(markup);
        b->set_child(*l);
        b->set_tooltip_text(tip);
        b->add_css_class("flat");
        // A click must not take focus from the note: the selection it acts on
        // lives there, and the next keystroke should land there too.
        b->set_focus_on_click(false);
        b->signal_clicked().connect([this, f]() { apply_format(f); });
        return b;
    };
    auto sep = [this](const char* wname) {
        auto* s = Gtk::make_managed<widgets::Separator>(wname, Gtk::Orientation::VERTICAL);
        s->set_margin_start(4);
        s->set_margin_end(4);
        m_fmt_bar.append(*s);
    };

    // Heading: one button, a short menu -- three levels and back to plain.
    m_fmt_heading.set_label("H");
    m_fmt_heading.set_tooltip_text("Heading");
    m_fmt_heading.set_always_show_arrow(true);
    m_fmt_heading.add_css_class("flat");
    m_fmt_heading.set_focus_on_click(false);
    auto* pop  = Gtk::make_managed<Gtk::Popover>();
    auto* list = Gtk::make_managed<widgets::Box>("editor.fmt.heading.list",
                                                 Gtk::Orientation::VERTICAL, 0);
    struct H { const char* wname; F f; const char* markup; };
    for (const H& h : {H{"editor.fmt.h1", F::H1, "<span size='x-large' weight='bold'>Heading 1</span>"},
                       H{"editor.fmt.h2", F::H2, "<span size='large' weight='bold'>Heading 2</span>"},
                       H{"editor.fmt.h3", F::H3, "<b>Heading 3</b>"},
                       H{"editor.fmt.plain", F::Plain, "Plain text"}}) {
        auto* b = Gtk::make_managed<widgets::Button>(h.wname);
        auto* l = Gtk::make_managed<Gtk::Label>();
        l->set_markup(h.markup);
        l->set_xalign(0.0f);
        b->set_child(*l);
        b->add_css_class("flat");
        b->set_focus_on_click(false);
        const F f = h.f;
        b->signal_clicked().connect([this, pop, f]() {
            pop->popdown();
            apply_format(f);
        });
        list->append(*b);
    }
    pop->set_child(*list);
    m_fmt_heading.set_popover(*pop);
    m_fmt_bar.append(m_fmt_heading);

    sep("editor.fmt.sep1");
    m_fmt_bar.append(*make("editor.fmt.bold",   F::Bold,   "<b>B</b>", "Bold (Ctrl+B)"));
    m_fmt_bar.append(*make("editor.fmt.italic", F::Italic, "<i>I</i>", "Italic (Ctrl+I)"));
    m_fmt_bar.append(*make("editor.fmt.strike", F::Strike, "<s>S</s>", "Strikethrough"));
    m_fmt_bar.append(*make("editor.fmt.code",   F::Code,   "<tt>&lt;/&gt;</tt>", "Inline code"));
    m_fmt_bar.append(*make("editor.fmt.link",   F::Link,   "<u>Link</u>",
                           "Link (Ctrl+K)"));
    sep("editor.fmt.sep2");
    m_fmt_bar.append(*make("editor.fmt.bullet",   F::Bullet,   "<b>•</b>", "Bulleted list"));
    m_fmt_bar.append(*make("editor.fmt.numbered", F::Numbered, "1.", "Numbered list"));
    m_fmt_bar.append(*make("editor.fmt.task",     F::Task,     "☐", "Task"));
    m_fmt_bar.append(*make("editor.fmt.quote",    F::Quote,    "<b>“</b>", "Quote"));
    m_fmt_bar.append(*make("editor.fmt.codeblock", F::CodeBlock, "<tt>{ }</tt>",
                           "Code block"));

    // The keys: on the NOTE, not the application -- an app accel would fire
    // from the tree or a rename field too, and Ctrl+B in a name field is not
    // a request to bold the note (the s016c lesson, TreePane's Delete).
    m_fmt_keys = Gtk::EventControllerKey::create();
    m_fmt_keys->signal_key_pressed().connect(
        [this](guint keyval, guint, Gdk::ModifierType state) {
            const auto mods = state & (Gdk::ModifierType::CONTROL_MASK |
                                       Gdk::ModifierType::SHIFT_MASK |
                                       Gdk::ModifierType::ALT_MASK);
            if (mods != Gdk::ModifierType::CONTROL_MASK) return false;
            switch (gdk_keyval_to_lower(keyval)) {
                case GDK_KEY_b: apply_format(core::Fmt::Bold);   return true;
                case GDK_KEY_i: apply_format(core::Fmt::Italic); return true;
                case GDK_KEY_k: apply_format(core::Fmt::Link);   return true;
                default: return false;
            }
        }, false);
    m_body.add_controller(m_fmt_keys);

    // s025: Enter and Tab in a list. CAPTURE, because the text view claims
    // both keys itself (a newline, a tab character) in its own handler; heard
    // first, a list line gets its mark carried or its indent moved, and
    // anything that is not ours (core says ok == false) falls through to the
    // text view untouched. While an input method is composing, Enter belongs
    // to it -- committing a word must not also start a list item.
    g_signal_connect(m_body.gobj(), "preedit-changed",
                     G_CALLBACK(+[](GtkTextView*, const char* pre, gpointer self) {
                         static_cast<EditorPane*>(self)->m_preedit = pre && *pre;
                     }), this);
    m_list_keys = Gtk::EventControllerKey::create();
    m_list_keys->set_propagation_phase(Gtk::PropagationPhase::CAPTURE);
    m_list_keys->signal_key_pressed().connect(
        [this](guint keyval, guint, Gdk::ModifierType state) { return on_list_key(keyval, state); },
        false);
    m_body.add_controller(m_list_keys);
}

bool EditorPane::on_list_key(guint keyval, Gdk::ModifierType state) {
    if (m_preedit || m_id.empty() || m_reading || !m_body.get_editable()) return false;
    const auto mods = state & (Gdk::ModifierType::CONTROL_MASK | Gdk::ModifierType::SHIFT_MASK |
                               Gdk::ModifierType::ALT_MASK | Gdk::ModifierType::SUPER_MASK);
    const bool shift = mods == Gdk::ModifierType::SHIFT_MASK;
    const bool plain = mods == Gdk::ModifierType{};

    enum { None, Enter, In, Out, Back } what = None;
    if ((keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter) && plain) what = Enter;
    else if (keyval == GDK_KEY_BackSpace && plain && m_live) what = Back;   // s027: the mark is drawn
    else if (keyval == GDK_KEY_Tab && plain) what = In;
    else if ((keyval == GDK_KEY_ISO_Left_Tab || keyval == GDK_KEY_Tab) && shift) what = Out;
    if (what == None) return false;

    auto buf = m_body.get_buffer();
    Gtk::TextBuffer::iterator s, e;
    buf->get_selection_bounds(s, e);
    const std::string text = buf->get_text(/*include_hidden_chars=*/true);
    const core::FmtEdit ed =
        what == Enter ? core::enter(text, s.get_offset(), e.get_offset())
        : what == Back ? core::backspace(text, s.get_offset(), e.get_offset())
                       : core::indent(text, s.get_offset(), e.get_offset(), what == Out);
    if (!ed.ok) return false;          // not a list line: the text view's key
    apply_edit(ed);
    m_body.scroll_to(buf->get_insert());
    if (auto lg = log::get(log::Area::Editor))
        lg->debug("list key {}: note={} [{},{}) +{} renumber",
                  what == Enter ? "enter" : what == In ? "tab" : what == Out ? "shift+tab" : "backspace",
                  m_id, ed.cp_begin, ed.cp_end, ed.then.size());
    return true;
}

bool EditorPane::apply_edit(const core::FmtEdit& ed) {
    if (!ed.ok) return false;
    auto buf = m_body.get_buffer();
    // A verb that was ours but changed nothing (Shift+Tab at the top level)
    // must not touch the buffer: an erase-and-reinsert of the same text is
    // still a modification, and the store would hear about it.
    const auto a = buf->get_iter_at_offset(ed.cp_begin), b = buf->get_iter_at_offset(ed.cp_end);
    const bool same = buf->get_text(a, b, /*include_hidden_chars=*/true).raw() == ed.text;
    if (same && ed.then.empty()) {
        buf->select_range(buf->get_iter_at_offset(ed.sel_begin), buf->get_iter_at_offset(ed.sel_end));
        return true;
    }
    // s027: the edit and the renumbering it caused are ONE undo step.
    m_applying = true;
    buf->begin_user_action();
    if (!same) {
        auto it = buf->erase(buf->get_iter_at_offset(ed.cp_begin), buf->get_iter_at_offset(ed.cp_end));
        if (!ed.text.empty()) buf->insert(it, ed.text);
    }
    for (auto p = ed.then.rbegin(); p != ed.then.rend(); ++p) {
        auto it = buf->erase(buf->get_iter_at_offset(p->cp_begin), buf->get_iter_at_offset(p->cp_end));
        if (!p->text.empty()) buf->insert(it, p->text);
    }
    buf->end_user_action();
    m_applying = false;
    buf->select_range(buf->get_iter_at_offset(ed.sel_begin), buf->get_iter_at_offset(ed.sel_end));
    return true;
}

void EditorPane::renumber_after_delete() {
    m_renumber_queued = false;
    if (m_loading || m_reading || m_id.empty() || !m_body.get_editable()) return;
    auto buf = m_body.get_buffer();
    Gtk::TextBuffer::iterator s, e;
    buf->get_selection_bounds(s, e);
    const std::string text = buf->get_text(/*include_hidden_chars=*/true);
    const core::FmtEdit ed = core::renumber(text, s.get_offset(), e.get_offset());
    if (!ed.ok) return;
    apply_edit(ed);
    if (auto lg = log::get(log::Area::Editor))
        lg->debug("renumber after delete: note={} {} number(s)", m_id, ed.then.size());
}

void EditorPane::apply_format(core::Fmt f) {
    if (m_id.empty() || m_reading || !m_body.get_editable()) return;
    auto buf = m_body.get_buffer();
    Gtk::TextBuffer::iterator s, e;
    buf->get_selection_bounds(s, e);
    // include_hidden_chars: Live Preview's marks are tagged invisible, and an
    // edit computed without them would land in the wrong place (s022).
    const std::string text = buf->get_text(/*include_hidden_chars=*/true);
    const core::FmtEdit ed = core::format(text, s.get_offset(), e.get_offset(), f);
    apply_edit(ed);
    if (auto lg = log::get(log::Area::Editor))
        lg->debug("format {}: note={} [{},{}) -> {}", static_cast<int>(f), m_id, ed.cp_begin,
                  ed.cp_end, ed.ok ? "edit" : "nothing");
    m_body.grab_focus();
}

void EditorPane::set_source(core::NodeSource* src) {
    m_src = src;
    show_node("");
}

void EditorPane::set_editable(bool on) {
    m_body.set_editable(on);
    m_body.set_cursor_visible(on);
    m_fmt_bar.set_sensitive(on);   // s024: a protected note is not written into
}

void EditorPane::show_node(const core::NodeId& id) {
    // s062: the note being left -- its typed #tags go to its list. Told on an
    // IDLE, once this note is fully shown: lifting rewrites the old note,
    // and a model change arriving mid-show_node would re-enter it.
    if (!m_id.empty() && m_id != id) {
        const core::NodeId left = m_id;
        Glib::signal_idle().connect_once([this, left]() { m_sig_leaving.emit(left); });
    }
    if (m_id != id) m_tag_adding = false;
    m_loading = true;
    m_id = id;

    const core::Node* n = (m_src && !id.empty()) ? m_src->find(id) : nullptr;
    if (!n) {
        m_id.clear();
        m_body.get_buffer()->set_text("");
        m_status.set_text(m_blank_hint);
        m_status.set_visible(true);
        set_editable(false);
        m_loading = false;
        refresh_tag_strip();
        restyle();          // clears m_scan, so a stale click can't find a box
        return;
    }

    m_body.get_buffer()->set_text(n->body);
    set_editable(!n->protect);

    // Protection is the one fact the drawer carries that ALSO changes what this
    // pane lets you do, so it needs a tell that survives the drawer being
    // hidden -- and in full focus mode, with both side panes gone, this line is
    // the ONLY surface left. A read-only note whose only tell is that typing
    // does nothing is a bug report waiting to happen.
    //
    // It rides on the retired status line, which exists for the blank state and
    // was already the right shape: one dim line under the body that is there
    // when there is something to say and gone when there is not.
    if (n->protect) {
        m_status.set_text("Protected \u2014 read-only");
        m_status.set_visible(true);
    } else {
        m_status.set_visible(false);
    }

    m_loading = false;
    refresh_tag_strip();

    // Immediately, not queued: switching notes must not show one frame of
    // unstyled source before the idle runs.
    restyle();
}

// A new note exists to be typed into. Anything that makes the user click before
// they can write is a longer capture path than a paper scrap has.
void EditorPane::focus_capture() {
    // s021: a capture means typing, and Reading cannot be typed into. Ask
    // for Source first -- the Shell owns the mode.
    if (m_reading) m_sig_edit.emit(-1);
    if (m_body.get_editable()) m_body.grab_focus();
}

void EditorPane::refresh() {
    // The status line and the protected state are the parts an outside change
    // (a drag, a protect toggle) can invalidate. Re-reading the whole node is
    // the same cost and can't fall out of step with the model.
    const core::NodeId id = m_id;
    show_node(id);
}

void EditorPane::write_body() {
    if (m_loading || m_styling || !m_src || m_id.empty()) return;
    auto buf = m_body.get_buffer();
    m_src->set_body(m_id, buf->get_text(/*include_hidden_chars=*/true));
}

// ─────────────────────────────────────────────────────────────────────────────
// on_body_click -- tick a checkbox by clicking it.
//
// This is the first place jot is a todo app rather than a notes app, and it is
// three lines of gesture plus the scan we already had. The hit area is the
// three characters of the box itself and nothing wider: a task line's text is
// text, and clicking it has to put a cursor there like any other line.
// ─────────────────────────────────────────────────────────────────────────────
void EditorPane::on_body_click(int n_press, double x, double y) {
    if (n_press != 1 || !m_body.get_editable()) return;

    int bx = 0, by = 0;
    m_body.window_to_buffer_coords(Gtk::TextWindowType::WIDGET,
                                   static_cast<int>(x), static_cast<int>(y), bx, by);
    Gtk::TextBuffer::iterator it;
    int trailing = 0;
    if (!m_body.get_iter_at_position(it, trailing, bx, by)) return;

    toggle_task_at(it.get_line(), it.get_line_offset());
}

bool EditorPane::toggle_task_at(int line, int cp_offset) {
    if (line < 0 || line >= static_cast<int>(m_scan.lines.size())) return false;
    const core::Line& ln = m_scan.lines[static_cast<std::size_t>(line)];
    if (ln.block != core::Block::Task || ln.cp_box_begin < 0) return false;

    // cp_box_begin is an offset into the whole buffer; get_line_offset() is an
    // offset into the line. Comparing the two directly would put the hit area
    // on a different line the moment the note has more than one -- convert.
    const int box_in_line     = ln.cp_box_begin - ln.cp_begin;
    const int box_in_line_end = ln.cp_box_end   - ln.cp_begin;
    if (cp_offset < box_in_line || cp_offset >= box_in_line_end) return false;

    auto buf = m_body.get_buffer();
    const int state_cp = ln.cp_box_begin + 1;     // the character between [ and ]
    auto s = buf->get_iter_at_offset(state_cp);
    auto e = buf->get_iter_at_offset(state_cp + 1);

    // Deliberately NOT guarded by m_styling: this edit SHOULD reach the store
    // and SHOULD trigger a restyle, exactly as if it had been typed. Ticking a
    // box is a note edit, not a view state.
    buf->erase(s, e);
    buf->insert(buf->get_iter_at_offset(state_cp), ln.checked ? " " : "x");

    if (auto lg = log::get(log::Area::Editor))
        lg->debug("task toggled: note={} line={} -> {}", m_id, line,
                  ln.checked ? "open" : "done");

    // The scan in hand is now one character out of date. It is rebuilt on the
    // idle that the edit above just queued; until then, refuse further hits
    // rather than act on stale offsets.
    m_scan.lines[static_cast<std::size_t>(line)].cp_box_begin = -1;
    return true;
}

// ─────────────────────────────────────────────────────────────────────────────
// The reading view (s021). core::render decides what it says; this only puts
// it in a buffer, swaps each U+FFFC for a real child anchor (one codepoint for
// one codepoint, so no offset moves), and answers clicks.
// ─────────────────────────────────────────────────────────────────────────────
void EditorPane::set_reading(bool on, int source_cp) {
    if (on == m_reading && source_cp < 0) return;
    m_reading = on;
    m_fmt_bar.set_visible(!on);   // s024: Reading has nothing to write into
    auto body = m_body.get_buffer();
    if (on) {
        render_reading();
        m_stack.set_visible_child("reading");
        // Keep your place: the source cursor's line, found in the render.
        const int at = core::rendered_cp(m_rendered, body->get_insert()->get_iter().get_offset());
        // Keep your place -- but only once the page HAS a size. A stack page
        // shown this frame is still 0x0 on the next idle, and scroll_to
        // against a zero-page adjustment lands on junk that then sticks
        // (s022, Xvfb: scrolled down AND sideways, readw=0 page=0). A tick
        // callback runs per frame; wait for a real page, at most ~1 s.
        auto tries = std::make_shared<int>(0);
        m_read.add_tick_callback([this, at, tries](const Glib::RefPtr<Gdk::FrameClock>&) {
            auto v = m_read_scroll.get_vadjustment();
            if ((m_read.get_height() <= 0 || v->get_page_size() <= 0) && ++*tries < 60)
                return true;   // not laid out yet; next frame
            auto rb = m_read.get_buffer();
            auto it = rb->get_iter_at_offset(at);
            m_read.scroll_to(it, 0.2);
            m_read_scroll.get_hadjustment()->set_value(0);   // wrapped text never scrolls sideways
            return false;
        });
    } else {
        m_stack.set_visible_child("source");
        if (source_cp >= 0) body->place_cursor(body->get_iter_at_offset(source_cp));
        Glib::signal_idle().connect_once([this]() {
            m_body.scroll_to(m_body.get_buffer()->get_insert(), 0.2);
            if (m_body.get_editable()) m_body.grab_focus();
        });
    }
    if (auto lg = log::get(log::Area::Editor))
        lg->info("view: {} (note={})", on ? "reading" : "source", m_id);
}

void EditorPane::render_reading() {
    auto body = m_body.get_buffer();
    auto rb   = m_read.get_buffer();
    const double keep = m_read_scroll.get_vadjustment()->get_value();

    m_rendered = core::render(body->get_text(true).raw());
    rb->set_text(m_rendered.text);
    for (const auto& sp : m_rendered.spans) {
        const auto it = m_read_tags.find(sp.style);
        if (it == m_read_tags.end()) continue;
        rb->apply_tag(it->second, rb->get_iter_at_offset(sp.cp_begin),
                      rb->get_iter_at_offset(sp.cp_end));
    }

    // s035b: the tag line's band, mapped into the rendered text.
    if (m_read_tagline_tag) {
        const core::TagLine tl = core::find_tag_line(body->get_text(true).raw());
        if (tl.found) {
            auto lb = rb->get_iter_at_offset(core::rendered_cp(m_rendered, tl.cp_begin));
            auto le = rb->get_iter_at_offset(core::rendered_cp(m_rendered, tl.cp_end));
            if (!le.is_end()) le.forward_line();
            rb->apply_tag(m_read_tagline_tag, lb, le);
        }
    }

    // Anchors from the END, so replacing one never disturbs the next. Each
    // is a placeholder deleted and an anchor created in the same place.
    for (auto a = m_rendered.anchors.rbegin(); a != m_rendered.anchors.rend(); ++a) {
        auto it = rb->get_iter_at_offset(a->cp);
        if (it.get_char() != 0xFFFC) continue;   // a mismatch: leave it, never guess
        auto next = it;
        next.forward_char();
        it = rb->erase(it, next);
        auto anchor = rb->create_child_anchor(it);

        Gtk::Widget* w = nullptr;
        if (a->kind == core::RenderAnchor::Kind::Code) {
            w = code_bubble(a->code, a->lang);
        } else if (a->kind == core::RenderAnchor::Kind::Rule) {
            auto* sep = Gtk::make_managed<Gtk::Separator>(Gtk::Orientation::HORIZONTAL);
            sep->set_size_request(420, -1);
            sep->set_margin_top(8);
            sep->set_margin_bottom(8);
            w = sep;
        } else {
            // s023: through the cache Live Preview shares -- no re-decode
            // per re-render any more.
            Glib::RefPtr<Gdk::Texture> tex = texture_for(a->target);
            if (tex) {
                // Fit a column, never enlarge: a 4000-px photo becomes 520
                // wide; an icon stays an icon.
                constexpr int kMaxW = 520;
                const int tw = tex->get_width(), th = tex->get_height();
                const int w0 = std::min(tw, kMaxW);
                const int h0 = tw > 0 ? th * w0 / tw : th;
                auto* pic = Gtk::make_managed<Gtk::Picture>(tex);
                pic->set_can_shrink(true);
                pic->set_content_fit(Gtk::ContentFit::CONTAIN);
                pic->set_size_request(w0, h0);
                pic->set_tooltip_text(a->label.empty() ? a->target : a->label);
                w = pic;
            } else {
                // Said, not dropped: a picture the note names and jot cannot
                // show is a fact about the note.
                auto* lab = Gtk::make_managed<Gtk::Label>(
                    "\U0001F5BC " + (a->label.empty() ? a->target : a->label) + " (not found)");
                lab->add_css_class("dim-label");
                w = lab;
            }
        }
        m_read.add_child_at_anchor(*w, anchor);
    }

    Glib::signal_idle().connect_once(
        [this, keep]() { m_read_scroll.get_vadjustment()->set_value(keep); });
}

int EditorPane::read_offset_at(double x, double y) {
    int bx = 0, by = 0;
    m_read.window_to_buffer_coords(Gtk::TextWindowType::WIDGET, static_cast<int>(x),
                                   static_cast<int>(y), bx, by);
    Gtk::TextBuffer::iterator it;
    int trailing = 0;
    if (!m_read.get_iter_at_position(it, trailing, bx, by)) return -1;
    return it.get_offset();
}

void EditorPane::on_read_click(int n_press, double x, double y) {
    const int off = read_offset_at(x, y);
    if (off < 0) return;
    // A double-click is "edit here" -- asked BEFORE the selection test,
    // because the view's own double-click has just selected the word.
    if (n_press == 2) {
        auto rb = m_read.get_buffer();
        rb->place_cursor(rb->get_iter_at_offset(off));   // drop the word selection
        m_sig_edit.emit(core::source_cp(m_rendered, off));
        return;
    }
    // A selection made by dragging is not a click on what it ended over.
    if (m_read.get_buffer()->get_has_selection()) return;

    if (n_press == 1) {
        for (const auto& bx : m_rendered.boxes) {
            if (off != bx.cp) continue;
            if (!m_body.get_editable()) return;   // protected: the box is a picture of a box
            if (bx.line >= static_cast<int>(m_scan.lines.size())) return;
            const auto& ln = m_scan.lines[static_cast<std::size_t>(bx.line)];
            if (ln.cp_box_begin >= 0) toggle_task_at(bx.line, ln.cp_box_begin - ln.cp_begin);
            return;
        }
        for (const auto& lk : m_rendered.links)
            if (off >= lk.cp_begin && off < lk.cp_end) {
                if (auto lg = log::get(log::Area::Editor)) lg->info("reading: follow {}", lk.target);
                m_sig_link.emit(lk.target);
                return;
            }
        // s035: a tag keeps its hash in Reading (core::render), so the rendered
        // offset maps back to the source scan's tag ranges.
        if (const std::string tg = tag_at_read(off); !tg.empty()) {
            if (auto lg = log::get(log::Area::Editor)) lg->info("reading: tag #{}", tg);
            m_sig_tag.emit(tg);
        }
        return;
    }
}

std::string EditorPane::tag_at_read(int off) const {
    if (off < 0) return {};
    const int src = core::source_cp(m_rendered, off);
    for (const auto& tg : m_scan.tags)
        if (src >= tg.cp_begin && src < tg.cp_end) return tg.name;
    return {};
}

void EditorPane::on_read_motion(double x, double y) {
    const int off = read_offset_at(x, y);
    bool hot = false;
    if (off >= 0) {
        for (const auto& bx : m_rendered.boxes) hot = hot || off == bx.cp;
        for (const auto& lk : m_rendered.links) hot = hot || (off >= lk.cp_begin && off < lk.cp_end);
        hot = hot || !tag_at_read(off).empty();   // s035
    }
    // The C call: gtkmm 4.10 does not wrap set_cursor_from_name.
    gtk_widget_set_cursor_from_name(GTK_WIDGET(m_read.gobj()), hot ? "pointer" : "text");
}

// s021b -- a fenced block in Reading: a rounded tint, the language (if the
// fence named one) and a Copy button top-right, then the code, monospace,
// selectable, never wrapped (a wrapped line of code is a different line of
// code), scrolling sideways if it is wide. Copy puts EXACTLY the text between
// the fences on the clipboard -- no backticks, no trailing newline.
Gtk::Widget* EditorPane::code_bubble(const std::string& code, const std::string& lang) {
    install_code_css();
    auto* box = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::VERTICAL, 2);
    box->add_css_class("jot-codeblock");
    box->set_name("editor.code_bubble");
    // As wide as the page, so every bubble has the same right edge.
    // s053c: Reading is rendered as it is switched to, before it has a width
    // of its own -- the Source page beside it is the same width and has one.
    int page = m_read.get_width();
    if (page <= 200) page = m_scroll.get_width();
    box->set_size_request(page > 200 ? page - 40 : 560, -1);

    auto* head = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 4);
    auto* lang_l = Gtk::make_managed<Gtk::Label>(lang);
    lang_l->add_css_class("jot-code-lang");
    lang_l->set_xalign(0.0f);
    lang_l->set_hexpand(true);
    head->append(*lang_l);

    auto* copy = Gtk::make_managed<Gtk::Button>();
    copy->set_name("editor.code_copy");
    copy->set_icon_name("edit-copy-symbolic");
    copy->set_has_frame(false);
    copy->set_tooltip_text("Copy code");
    copy->signal_clicked().connect([this, copy, code]() {
        m_read.get_clipboard()->set_text(code);
        if (auto lg = log::get(log::Area::Editor))
            lg->info("reading: code copied ({} byte(s))", code.size());
        // Say it worked, then go back. The button is held for the timeout:
        // a re-render in the meantime would otherwise free it under us.
        copy->set_icon_name("object-select-symbolic");
        copy->set_tooltip_text("Copied");
        copy->reference();
        Glib::signal_timeout().connect_once(
            [copy]() {
                copy->set_icon_name("edit-copy-symbolic");
                copy->set_tooltip_text("Copy code");
                copy->unreference();
            },
            1500);
    });
    head->append(*copy);
    box->append(*head);

    auto* text = Gtk::make_managed<Gtk::Label>(code);
    text->add_css_class("jot-code");
    text->set_xalign(0.0f);
    text->set_selectable(true);
    text->set_wrap(false);
    auto* sc = Gtk::make_managed<Gtk::ScrolledWindow>();
    sc->set_policy(Gtk::PolicyType::AUTOMATIC, Gtk::PolicyType::NEVER);
    sc->set_propagate_natural_height(true);
    sc->set_child(*text);
    box->append(*sc);
    return box;
}


// ─────────────────────────────────────────────────────────────────────────────
// s053b -- ZOOM. One display-wide sheet, rewritten on each change, sets the
// font-size of every `jot-note-text` view. A percent of the theme's size, so
// GNOME's Large Text still counts and this multiplies it.
// ─────────────────────────────────────────────────────────────────────────────
namespace {
Glib::RefPtr<Gtk::CssProvider>& zoom_css() {
    static Glib::RefPtr<Gtk::CssProvider> css;
    if (!css) {
        css = Gtk::CssProvider::create();
        if (auto display = Gdk::Display::get_default())
            gtk_style_context_add_provider_for_display(display->gobj(), GTK_STYLE_PROVIDER(css->gobj()),
                                                       GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
        css->load_from_data(
            "button.jot-zoom-chip, button.jot-zoom-chip:hover { border-radius: 999px; "
            "padding: 2px 10px; min-height: 0; font-size: smaller; font-weight: 600; "
            "background: alpha(black, 0.6); background-image: none; color: white; "
            "box-shadow: none; border: none; outline: none; }"
            "button.jot-zoom-chip:hover { background: alpha(black, 0.75); }"
            "button.jot-zoom-chip label { color: white; }");
    }
    return css;
}
Glib::RefPtr<Gtk::CssProvider>& zoom_size_css() {
    static Glib::RefPtr<Gtk::CssProvider> css;
    if (!css) {
        css = Gtk::CssProvider::create();
        if (auto display = Gdk::Display::get_default())
            gtk_style_context_add_provider_for_display(display->gobj(), GTK_STYLE_PROVIDER(css->gobj()),
                                                       GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    }
    return css;
}
}  // namespace

void EditorPane::set_zoom(int pct) {
    m_zoom = core::zoom_clamp(pct);
    zoom_css();
    // The ticks in Live Preview are real check buttons anchored in the text,
    // and a widget's size does not follow font-size -- so they are told.
    const int box = std::max(12, 14 * m_zoom / 100);
    zoom_size_css()->load_from_data(
        "textview.jot-note-text { font-size: " + std::to_string(m_zoom) + "%; }"
        "textview.jot-note-text check { min-width: " + std::to_string(box) + "px; min-height: " +
        std::to_string(box) + "px; -gtk-icon-size: " + std::to_string(box) + "px; }");
    m_zoom_chip.set_label(core::zoom_text(m_zoom));
    m_zoom_chip.set_visible(m_zoom != core::kZoomDefault);
    // Live Preview's drawn bullets and boxes are sized by the zoom; the room
    // the hang tag leaves for them grows with it (10 px margin + 22 at 100%).
    if (m_hang_tag) m_hang_tag->property_left_margin() = 10 + static_cast<int>(22 * m_zoom / 100.0 + 0.5);
    m_body.queue_draw();
    if (auto lg = log::get(log::Area::Editor)) lg->info("editor: zoom {}%", m_zoom);
}

void EditorPane::step_zoom(int pct) {
    const int was = m_zoom;
    set_zoom(pct);
    if (m_zoom != was) m_sig_zoom.emit(m_zoom);
}
void EditorPane::zoom_in()    { step_zoom(core::zoom_in(m_zoom)); }
void EditorPane::zoom_out()   { step_zoom(core::zoom_out(m_zoom)); }
void EditorPane::zoom_reset() { step_zoom(core::kZoomDefault); }

}  // namespace jot

namespace jot {

// ─────────────────────────────────────────────────────────────────────────────
// The tag strip (s062). Scott: tags "a hidden part of the note at the top of the
// markdown like an inline metadata area" -- shown "like the bubbles". They are
// Node::tags (the file's front matter), so the strip is the only place a note
// shows them; the text never carries them.
// ─────────────────────────────────────────────────────────────────────────────
void EditorPane::set_blank_hint(const std::string& text) {
    m_blank_hint = text;
    if (m_id.empty()) m_status.set_text(m_blank_hint);
}

void EditorPane::build_tag_strip() {
    static bool css_done = false;
    if (!css_done) {
        if (auto display = Gdk::Display::get_default()) {
            auto css = Gtk::CssProvider::create();
            css->load_from_data(
                ".jot-tagstrip { padding: 0 2px; }"
                // The accent itself is Appearance's (GTK has no name for it).
                ".jot-tagchip { border-radius: 999px; padding: 0 2px 0 4px; }"
                ".jot-tagchip button { min-height: 22px; padding: 0 4px; }"
                ".jot-tagchip .jot-tagchip-name { font-weight: 600; }"
                ".jot-tagchip .jot-tagchip-x { opacity: 0.55; min-width: 18px; }"
                ".jot-tagchip .jot-tagchip-x:hover { opacity: 1; }"
                ".jot-tagstrip-add { min-height: 22px; padding: 0 8px; border-radius: 999px; opacity: 0.6; }"
                ".jot-tagstrip-add:hover { opacity: 1; }"
                ".jot-tagstrip-entry { min-height: 22px; border-radius: 999px; }");
            gtk_style_context_add_provider_for_display(
                display->gobj(), GTK_STYLE_PROVIDER(css->gobj()),
                GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
            css_done = true;
        }
    }
    m_tag_strip = Gtk::make_managed<widgets::Box>("editor.tagstrip", Gtk::Orientation::HORIZONTAL, 4);
    m_tag_strip->add_css_class("jot-tagstrip");
    m_tag_strip->set_visible(false);
    append(*m_tag_strip);
}

void EditorPane::refresh_tag_strip() {
    if (!m_tag_strip) return;
    while (auto* c = m_tag_strip->get_first_child()) m_tag_strip->remove(*c);
    m_tag_strip_entry = nullptr;
    const core::Node* n = (m_src && !m_id.empty()) ? m_src->find(m_id) : nullptr;
    if (!n) { m_tag_strip->set_visible(false); return; }
    m_tag_strip->set_visible(true);

    for (const auto& name : n->tags) {
        const std::string key = core::tag_key(name);
        auto* chip = Gtk::make_managed<widgets::Box>(widgets::unregistered, "editor.tagchip." + key,
                                                     Gtk::Orientation::HORIZONTAL, 0);
        chip->add_css_class("jot-tagchip");
        chip->set_valign(Gtk::Align::CENTER);
        auto* b = Gtk::make_managed<widgets::Button>(widgets::unregistered, "editor.tag." + key);
        auto* l = Gtk::make_managed<widgets::Label>(widgets::unregistered, "editor.tag.label." + key);
        l->set_text("#" + name);
        l->add_css_class("jot-tagchip-name");
        b->set_child(*l);
        b->set_has_frame(false);
        b->set_can_focus(false);
        b->set_tooltip_text("Show everything tagged #" + name);
        b->signal_clicked().connect([this, name]() { m_sig_tag.emit(name); });
        chip->append(*b);
        if (!n->protect) {
            auto* x = Gtk::make_managed<widgets::Button>(widgets::unregistered, "editor.tag_x." + key);
            x->set_label("\u00d7");
            x->set_has_frame(false);
            x->set_can_focus(false);
            x->add_css_class("jot-tagchip-x");
            x->set_tooltip_text("Take #" + name + " off this note");
            // On an idle: the x is destroyed by the repaint its own click causes.
            x->signal_clicked().connect([this, name]() {
                Glib::signal_idle().connect_once([this, name]() { m_sig_tag_remove.emit(name); });
            });
            chip->append(*x);
        }
        m_tag_strip->append(*chip);
    }
    if (n->protect) {
        if (n->tags.empty()) m_tag_strip->set_visible(false);
        return;
    }

    // + : a button that becomes a field. Enter adds and stays open for the
    // next; Esc (or leaving it empty) folds it back.
    auto* add = Gtk::make_managed<widgets::Button>(widgets::unregistered, "editor.tag_add");
    add->set_label(n->tags.empty() ? "+ Add a tag" : "+");
    add->set_has_frame(false);
    add->add_css_class("jot-tagstrip-add");
    add->set_valign(Gtk::Align::CENTER);
    add->set_tooltip_text("Add a tag to this note. Typing #word in the text does it too.");
    auto* entry = Gtk::make_managed<widgets::Entry>(widgets::unregistered, "editor.tag_entry");
    entry->set_placeholder_text("tag");
    entry->add_css_class("jot-tagstrip-entry");
    entry->set_width_chars(12);
    entry->set_valign(Gtk::Align::CENTER);
    entry->set_visible(false);
    m_tag_strip_entry = entry;
    add->signal_clicked().connect([this, add, entry]() {
        m_tag_adding = true;
        add->set_visible(false);
        entry->set_visible(true);
        entry->grab_focus();
    });
    // Enter adds and the field stays open for the next (the repaint reopens
    // it, m_tag_adding); Enter on an empty field folds it.
    entry->signal_activate().connect([this, add, entry]() {
        const std::string typed = std::string(entry->get_text());
        if (typed.find_first_not_of(" \t#") == std::string::npos) {
            m_tag_adding = false;
            entry->set_visible(false);
            add->set_visible(true);
            m_body.grab_focus();
            return;
        }
        const std::string t = core::clean_tag_name(typed);
        if (t.empty()) { entry->add_css_class("error"); return; }
        Glib::signal_idle().connect_once([this, t]() { m_sig_tag_add.emit(t); });
    });
    entry->signal_changed().connect([entry]() { entry->remove_css_class("error"); });
    auto keys = Gtk::EventControllerKey::create();
    keys->signal_key_pressed().connect(
        [add, entry, this](guint kv, guint, Gdk::ModifierType) {
            if (kv != GDK_KEY_Escape) return false;
            m_tag_adding = false;
            entry->set_text("");
            entry->set_visible(false);
            add->set_visible(true);
            m_body.grab_focus();
            return true;
        },
        false);
    entry->add_controller(keys);
    m_tag_strip->append(*add);
    m_tag_strip->append(*entry);
    if (m_tag_adding) {
        add->set_visible(false);
        entry->set_visible(true);
        entry->grab_focus();
    }
}

}  // namespace jot
