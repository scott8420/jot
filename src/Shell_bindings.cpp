#include "Shell.hpp"
#include "TimelinePane.hpp"   // s059
#include "GraphPane.hpp"      // s071f
#include "core/Enclosures.hpp"
#include "DrawerPane.hpp"
#include "EditorPane.hpp"
#include "TreePane.hpp"
#include "TodayPane.hpp"
#include "InboxPane.hpp"
#include "TagsPane.hpp"
#include "ProjectsPane.hpp"
#include "SearchPane.hpp"
#include "Log.hpp"
#include "core/Recents.hpp"

#include <giomm/simpleactiongroup.h>
#include <gtkmm/eventcontrollerkey.h>
#include <glibmm/variant.h>

// Shell_bindings.cpp -- BINDINGS. What's wired to what: the win.* actions, the
// parameterised recents action group, the tree's selection signal, and the
// model's change callback. No slot bodies here -- those are handlers.

namespace jot {

void Shell::bind_actions() {  // bindings: actions + recents group + model callback
    // Plain win.* actions -> handler bodies (Shell_handlers.cpp).
    add_action("new-note",      sigc::mem_fun(*this, &Shell::on_new_note));
    add_action("dump-nodes",    sigc::mem_fun(*this, &Shell::on_dump_nodes));
    add_action("new-jots",      sigc::mem_fun(*this, &Shell::on_new_jots));
    add_action("open-jots",     sigc::mem_fun(*this, &Shell::on_open_jots));
    m_act_close_jots = add_action("close-jots", sigc::mem_fun(*this, &Shell::on_close_jots));   // s062b
    add_action("save-all",      sigc::mem_fun(*this, &Shell::on_save_all));
    add_action("save-as",       sigc::mem_fun(*this, &Shell::on_save_as));
    add_action("sync-pending",  sigc::mem_fun(*this, &Shell::on_sync_pending));     // s078
    add_action("backup-now",    sigc::mem_fun(*this, &Shell::on_backup_now));       // s075
    add_action("backup-restore", sigc::mem_fun(*this, &Shell::on_backup_restore)); // s075
    add_action("dump-registry", sigc::mem_fun(*this, &Shell::on_dump_registry));
    add_action("test-notify",   sigc::mem_fun(*this, &Shell::on_test_notify));
    add_action("about",         sigc::mem_fun(*this, &Shell::on_about));
    add_action("glance",        sigc::mem_fun(*this, &Shell::on_glance));        // s066
    add_action("cheat-sheet",   sigc::mem_fun(*this, &Shell::on_cheat_sheet));   // s030
    add_action("help",          sigc::mem_fun(*this, &Shell::on_help));          // s067
    // s071: a view's "?" -- the guide on that view's page; the tour as a note.
    add_action_with_parameter(
        "help-on", Glib::Variant<Glib::ustring>::variant_type(),
        [this](const Glib::VariantBase& param) {
            on_help_on(Glib::VariantBase::cast_dynamic<Glib::Variant<Glib::ustring>>(param).get());
        });
    add_action("help-here",     sigc::mem_fun(*this, &Shell::on_help_here));
    add_action("markdown-tour", sigc::mem_fun(*this, &Shell::on_markdown_tour));
    add_action("shortcuts",     sigc::mem_fun(*this, &Shell::on_shortcuts));
    add_action("preferences",   sigc::mem_fun(*this, &Shell::on_preferences));
    // s053b: the note's text size. The editor steps it and says so; the Shell
    // keeps it.
    // s071h: while the graph shows, the same keys zoom the graph.
    add_action("zoom-in",    [this]() { if (m_graph_on) m_graph->zoom_in();    else m_editor->zoom_in(); });
    add_action("zoom-out",   [this]() { if (m_graph_on) m_graph->zoom_out();   else m_editor->zoom_out(); });
    add_action("zoom-reset", [this]() { if (m_graph_on) m_graph->zoom_reset(); else m_editor->zoom_reset(); });
    // NOT close(), and the difference only appeared in s012: under residency a
    // close HIDES the window, so a Quit that closed would leave the process
    // running and the menu item doing nothing visible. Quit means quit, which
    // is a different question from what the X does, and request_quit() is the
    // one place that answers it (Shell_helpers.cpp).
    add_action("quit",          sigc::mem_fun(*this, &Shell::request_quit));
    add_action("import-md",     sigc::mem_fun(*this, &Shell::on_import_markdown));   // s021b
    add_action("import-md-folder", sigc::mem_fun(*this, &Shell::on_import_folder));  // s021c
    add_action("export-notes",  [this]() { on_export_notes(ExportAs::Markdown); });   // s071d
    add_action("export-all",    [this]() { on_export_all(ExportAs::Markdown); });     // s071d
    add_action("export-pdf",    [this]() { on_export_notes(ExportAs::Pdf); });        // s076
    add_action("export-all-pdf", [this]() { on_export_all(ExportAs::Pdf); });         // s076
    add_action("export-text",   [this]() { on_export_notes(ExportAs::Text); });       // s077
    add_action("export-odt",    [this]() { on_export_notes(ExportAs::Odt); });        // s077
    add_action("export-all-text", [this]() { on_export_all(ExportAs::Text); });       // s077
    add_action("export-all-odt",  [this]() { on_export_all(ExportAs::Odt); });        // s077
    add_action("print",         sigc::mem_fun(*this, &Shell::on_print));              // s076
    add_action("copy-link",     [this]() { on_copy_link(m_editor->current()); });
    // Capture has no handler of its own: the accel and the menu item both mean
    // "put the cursor in the box", and Enter in the box is what captures.
    add_action("capture",       sigc::mem_fun(*this, &Shell::focus_capture_bar));

    // The two toggles. STATEFUL actions, so the menu items draw a checkmark and
    // the header buttons draw pressed -- one source of truth for a thing with
    // two consumers, which is the shortcut registry's lesson applied to view
    // state. apply_layout_state() is the only writer.
    m_act_toggle_tree = add_action_bool(
        "toggle-tree", sigc::mem_fun(*this, &Shell::on_toggle_tree), m_prefs.show_tree);
    m_act_toggle_drawer = add_action_bool(
        "toggle-drawer", sigc::mem_fun(*this, &Shell::on_toggle_drawer), m_prefs.show_drawer);
    m_act_toggle_reading = add_action_bool(
        "toggle-reading", sigc::mem_fun(*this, &Shell::on_toggle_reading), m_prefs.reading);
    m_act_toggle_live = add_action_bool(
        "toggle-live", sigc::mem_fun(*this, &Shell::on_toggle_live), m_prefs.live_preview);
    // s034. The header's three-way view control. Derived from the two bools
    // above by apply_layout_state(), so it is never a second source of truth.
    add_action("timeline", sigc::mem_fun(*this, &Shell::on_toggle_timeline));   // s059
    add_action("graph", sigc::mem_fun(*this, &Shell::on_toggle_graph));         // s071f
    m_act_view_mode = add_action_radio_string(
        "view-mode", sigc::mem_fun(*this, &Shell::on_view_mode),
        m_prefs.reading ? "reading" : (m_prefs.live_preview ? "live" : "source"));
    // s009. Stateful for the same reason the two above are: the menu item and
    // the Today footer's check box are TWO CONSUMERS of one piece of state, and
    // the action is the thing they both read. A bool on the Shell with two
    // widgets setting it is how the menu ends up ticked and the box does not.
    m_act_toggle_desktop = add_action_bool(
        "toggle-desktop", sigc::mem_fun(*this, &Shell::on_toggle_desktop),
        m_prefs.desktop_tasks);
    add_action("desktop-sync", sigc::mem_fun(*this, &Shell::on_desktop_sync_now));
    m_act_toggle_notify = add_action_bool(
        "toggle-notify", sigc::mem_fun(*this, &Shell::on_toggle_notify),
        m_prefs.notify_due);
    m_act_toggle_background = add_action_bool(
        "toggle-background", sigc::mem_fun(*this, &Shell::on_toggle_background),
        m_prefs.background);

    // Held actions: these three are only offers when the selection permits
    // them, so update_note_actions() can grey them (helpers).
    m_act_new_child = add_action("new-child",      sigc::mem_fun(*this, &Shell::on_new_child));
    m_act_delete    = add_action("delete-note",    sigc::mem_fun(*this, &Shell::on_delete_note));
    // Stateful (s016c) so a menu draws it as a check item: "Protected", ticked
    // or not, instead of "Protect / unprotect". The handler still decides; the
    // tick is written by update_note_actions() from the model.
    m_act_protect   = add_action_bool("toggle-protect",
                                      sigc::mem_fun(*this, &Shell::on_toggle_protect), false);
    m_act_rename_note = add_action("rename-note", sigc::mem_fun(*this, &Shell::on_rename_note));

    // The three todo verbs. Two of them grey themselves on a note that is not
    // a todo -- a "tick" that does nothing on the thing you pointed at is the
    // kind of silence that teaches people the app is broken.
    //
    // Stateful for the same reason as toggle-protect: the note menu shows
    // "Todo", "Done", "Flagged" with a tick that says which way each will go.
    m_act_toggle_todo = add_action_bool("toggle-todo",
                                        sigc::mem_fun(*this, &Shell::on_toggle_todo), false);
    m_act_toggle_done = add_action_bool("toggle-done",
                                        sigc::mem_fun(*this, &Shell::on_toggle_done), false);
    m_act_toggle_flag = add_action_bool("toggle-flag",
                                        sigc::mem_fun(*this, &Shell::on_toggle_flag), false);
    // s028. Clean Up is app-level (the whole Inbox, not the selection); In Inbox
    // is a note verb, stateful so the note menu draws a tick.
    m_act_clean_up     = add_action("clean-up", sigc::mem_fun(*this, &Shell::on_clean_up));
    m_act_toggle_project = add_action_bool("toggle-project",                      // s037b
                                           sigc::mem_fun(*this, &Shell::on_toggle_project), false);
    add_action("new-project", sigc::mem_fun(*this, &Shell::on_new_project));      // s037b
    m_act_toggle_inbox = add_action_bool("toggle-inbox",
                                         sigc::mem_fun(*this, &Shell::on_toggle_inbox), false);
    // s029. Move to...: the selection's picker. The Inbox rows reach the same
    // picker through signal_move, for the row's own note.
    m_act_move_to = add_action("move-to", sigc::mem_fun(*this, &Shell::on_move_to));
    // s045: the navigator's undo and the outliner verbs. The KEYS for these are
    // bound by the tree (focus-scoped, like Delete) so Ctrl+Z in the note body
    // stays the text's own undo; the actions are here so the Edit menu and the
    // row menu reach them too.
    m_act_undo_nav  = add_action("undo-nav",    sigc::mem_fun(*this, &Shell::on_undo_nav));
    m_act_redo_nav  = add_action("redo-nav",    sigc::mem_fun(*this, &Shell::on_redo_nav));
    // s046: Ctrl+Z / Ctrl+Shift+Z / Ctrl+Y heard by the WINDOW, bubble phase
    // -- so only keys nothing else took. The tree's own capture-phase keys
    // still come first; the note body's undo is untouched (a key in a text box
    // or entry is never ours, even when it had nothing to undo). What this
    // catches is the keyboard sitting NOWHERE in particular -- after a menu
    // closed, a card clicked, a button pressed: Ctrl+Z there used to do
    // nothing at all. Scott, s046: "undo a delete".
    {
        auto win_keys = Gtk::EventControllerKey::create();
        win_keys->signal_key_pressed().connect(
            [this](guint keyval, guint, Gdk::ModifierType state) {
                const auto mods = state & (Gdk::ModifierType::CONTROL_MASK |
                                           Gdk::ModifierType::SHIFT_MASK |
                                           Gdk::ModifierType::ALT_MASK);
                const auto CTRL  = Gdk::ModifierType::CONTROL_MASK;
                const auto SHIFT = Gdk::ModifierType::SHIFT_MASK;
                const char* act = nullptr;
                if ((keyval == GDK_KEY_z || keyval == GDK_KEY_Z) && mods == CTRL)               act = "win.undo-nav";
                else if ((keyval == GDK_KEY_z || keyval == GDK_KEY_Z) && mods == (CTRL | SHIFT)) act = "win.redo-nav";
                else if ((keyval == GDK_KEY_y || keyval == GDK_KEY_Y) && mods == CTRL)          act = "win.redo-nav";
                if (!act) return false;
                if (focus_is_text()) return false;
                if (auto lg = log::get(log::Area::Shell)) lg->info("window key -> {}", act);
                activate_action(act);
                return true;
            }, false);
        add_controller(win_keys);
    }
    add_action("new-sibling", sigc::mem_fun(*this, &Shell::on_new_sibling));
    m_act_indent    = add_action("indent",      sigc::mem_fun(*this, &Shell::on_indent));
    m_act_outdent   = add_action("outdent",     sigc::mem_fun(*this, &Shell::on_outdent));
    m_act_move_up   = add_action("move-up",     sigc::mem_fun(*this, &Shell::on_move_up));
    m_act_move_down = add_action("move-down",   sigc::mem_fun(*this, &Shell::on_move_down));
    add_action("show-tags", sigc::mem_fun(*this, &Shell::on_show_tags));   // s035
    add_action("find", sigc::mem_fun(*this, &Shell::on_find));   // s038
    // s038b. The filter menu. Show and Due are radios, Flagged a check -- all
    // three set from the field's text by sync_find_actions(), and each writes
    // the text, never a state of its own.
    m_act_find_show = add_action_radio_string(
        "find-show", sigc::mem_fun(*this, &Shell::on_find_show), "");
    m_act_find_due = add_action_radio_string(
        "find-due", sigc::mem_fun(*this, &Shell::on_find_due), "");
    m_act_find_est = add_action_radio_string(                                  // s040
        "find-est", sigc::mem_fun(*this, &Shell::on_find_est), "");
    m_act_find_flagged = add_action_bool(
        "find-flagged", sigc::mem_fun(*this, &Shell::on_find_flagged), false);
    add_action_with_parameter(
        "find-open", Glib::Variant<Glib::ustring>::variant_type(),
        [this](const Glib::VariantBase& param) {
            on_open_perspective(
                Glib::VariantBase::cast_dynamic<Glib::Variant<Glib::ustring>>(param).get());
        });
    m_act_find_save = add_action("find-save", sigc::mem_fun(*this, &Shell::on_save_perspective));
    m_act_find_save->set_enabled(false);
    m_act_find_delete = add_action("find-delete", sigc::mem_fun(*this, &Shell::on_delete_perspective));
    m_act_find_delete->set_enabled(false);
    add_action("perspectives", sigc::mem_fun(*this, &Shell::on_perspectives));   // s038b Ctrl+J
    add_action("show-projects", sigc::mem_fun(*this, &Shell::on_show_projects));   // s037
    m_act_mark_reviewed = add_action("mark-reviewed", sigc::mem_fun(*this, &Shell::on_mark_reviewed));
    // s031. Where the selected project stands. A stateful STRING, like
    // left-view, so the note menu draws four radio items and the dot sits on
    // the state the model reports (update_note_actions is the only writer).
    m_act_project_state = add_action_radio_string(
        "project-state", sigc::mem_fun(*this, &Shell::on_project_state), "active");

    // Which half of the left pane shows. Stateful string, exactly like the two
    // pane toggles are stateful bools -- the tab buttons and the View menu's
    // radio items are two consumers of one state.
    m_act_left_view = add_action_radio_string(
        "left-view", sigc::mem_fun(*this, &Shell::on_left_view), "notes");

    // The location verbs, held for the same reason: with no jots folder open
    // (JOT_STRESS, or a first run still being answered) none of the three is
    // an offer, and update_jots_title() is the one place that decides.
    m_act_open_in_files = add_action("open-in-files",  sigc::mem_fun(*this, &Shell::on_open_in_files));
    m_act_copy_path     = add_action("copy-path",      sigc::mem_fun(*this, &Shell::on_copy_path));
    m_act_relocate      = add_action("relocate-jots",  sigc::mem_fun(*this, &Shell::on_relocate_jots));
    m_act_rename        = add_action("rename-jots",    sigc::mem_fun(*this, &Shell::on_rename_jots));

    // Recents: a "recents" action group with a PARAMETERISED open verb --
    // recents.open(<path>) carries each entry's path as its target, so one
    // action serves every menu row (CANON/Curvz: the proven parameterised-action
    // shape). clear is held so rebuild_recents_menu can grey it when empty.
    auto group = Gio::SimpleActionGroup::create();
    group->add_action_with_parameter(
        "open", Glib::Variant<Glib::ustring>::variant_type(),
        [this](const Glib::VariantBase& param) {
            const std::string p =
                Glib::VariantBase::cast_dynamic<Glib::Variant<Glib::ustring>>(param).get();
            on_recent_open(p);
        });
    m_recents_clear = Gio::SimpleAction::create("clear");
    m_recents_clear->signal_activate().connect(
        [this](const Glib::VariantBase&) { on_recent_clear(); });
    group->add_action(m_recents_clear);
    insert_action_group("recents", group);

    // The two directions of the surface<->model loop, wired once:
    //   tree row picked  -> the editor shows that node
    //   model changed    -> whichever surfaces the change can invalidate repaint
    // The second is what makes drag-and-drop correct: nothing rearranges a
    // widget in response to a drop; the model announces and the tree repaints.
    // s047: the count or the primary changed -- the menus grey for many, and
    // Note details says how many are selected.
    m_tree->signal_selection_changed().connect([this]() {
        update_note_actions();
        if (m_drawer) m_drawer->set_selection(m_tree->selection());   // s049: what they share
    });
    m_tree->signal_selected().connect(
        sigc::mem_fun(*this, &Shell::on_selection_changed));
    m_store->on_changed(sigc::mem_fun(*this, &Shell::on_model_changed));

    // The drawer does not know the tree exists. It says "go here" and the Shell
    // decides what that means -- which is why a backlink click can reveal a
    // collapsed ancestor without the drawer knowing what collapsing is.
    m_drawer->signal_goto().connect(sigc::mem_fun(*this, &Shell::on_goto_note));
    // Today says "go here" the same way the drawer does, and the Shell answers
    // it the same way -- reveal in the tree, load the note. Neither pane knows
    // the other exists.
    m_today->signal_goto().connect(sigc::mem_fun(*this, &Shell::on_goto_note));
    m_inbox->signal_goto().connect(sigc::mem_fun(*this, &Shell::on_goto_note));   // s028
    m_inbox->signal_move().connect([this](const core::NodeId& id) { open_move(id); });      // s029
    m_tags->signal_goto().connect(sigc::mem_fun(*this, &Shell::on_goto_note));    // s035
    m_projects->signal_goto().connect(sigc::mem_fun(*this, &Shell::on_goto_note));   // s037
    // s059: a click picks (Note details follows, the timeline stays); a
    // double-click opens the note in the timeline's place; Esc goes back.
    m_timeline->signal_pick().connect(sigc::mem_fun(*this, &Shell::on_goto_note));
    m_timeline->signal_open().connect([this](const core::NodeId& id) {
        on_goto_note(id);
        if (m_timeline_on) on_toggle_timeline();
    });
    m_timeline->signal_close().connect([this]() { if (m_timeline_on) on_toggle_timeline(); });
    // s071f: the graph, the same way -- click picks, double-click opens, Esc back.
    m_graph->signal_pick().connect(sigc::mem_fun(*this, &Shell::on_goto_note));
    m_graph->signal_open().connect([this](const core::NodeId& id) {
        on_goto_note(id);
        if (m_graph_on) on_toggle_graph();
    });
    m_graph->signal_close().connect([this]() { if (m_graph_on) on_toggle_graph(); });
    m_graph->set_view(m_prefs.gr_group, m_prefs.gr_show);
    m_graph->signal_view().connect([this](std::string group, std::string show) {
        if (group == m_prefs.gr_group && show == m_prefs.gr_show) return;
        m_prefs.gr_group = std::move(group);
        m_prefs.gr_show = std::move(show);
        core::save_prefs(m_prefs_file, m_prefs);
    });
    // s068: the timeline opens as it was left -- zoom, group, the Show set.
    m_timeline->set_view(m_prefs.tl_zoom, m_prefs.tl_group, m_prefs.tl_show);
    m_timeline->signal_view().connect([this](std::string zoom, std::string group, std::string show) {
        if (zoom == m_prefs.tl_zoom && group == m_prefs.tl_group && show == m_prefs.tl_show) return;
        m_prefs.tl_zoom = std::move(zoom);
        m_prefs.tl_group = std::move(group);
        m_prefs.tl_show = std::move(show);
        core::save_prefs(m_prefs_file, m_prefs);
    });
    m_search->signal_open().connect(sigc::mem_fun(*this, &Shell::on_search_open));   // s038
    m_projects->signal_new().connect(sigc::mem_fun(*this, &Shell::on_new_project));  // s037b
    m_drawer->signal_reviewed().connect([this]() { on_mark_reviewed(); });          // s037
    m_drawer->signal_gather().connect([this](std::string how) { on_packet_gather(std::move(how)); });  // s051
    m_drawer->signal_tag().connect(sigc::mem_fun(*this, &Shell::on_show_tag));    // s035
    m_drawer->signal_tag_add().connect([this](std::string n) { on_tag_edit(true, n); });      // s035b
    m_drawer->signal_tag_remove().connect([this](std::string n) { on_tag_edit(false, n); });  // s035b
    m_editor->signal_tag_activated().connect(sigc::mem_fun(*this, &Shell::on_show_tag));   // s035
    // s062: the strip over the note writes the same way Note details' field does.
    m_editor->signal_tag_add().connect([this](std::string n) { on_tag_edit(true, n); });
    m_editor->signal_tag_remove().connect([this](std::string n) { on_tag_edit(false, n); });
    // s062: leaving a note lifts the #tags typed in its text onto its list.
    m_editor->signal_leaving().connect([this](core::NodeId id) { lift_typed_tags(id); });
    m_editor->set_zoom(m_prefs.zoom);                                                        // s053b
    m_editor->signal_zoom().connect([this](int pct) {
        m_prefs.zoom = pct;
        core::save_prefs(m_prefs_file, m_prefs);
    });
    // The footer used to carry three check boxes that asked these actions to
    // flip. s016a moved the switches to Preferences alone; the footer keeps the
    // status lines and a button onto win.preferences, so there is nothing here
    // to connect any more.
    m_drawer->signal_copy_link().connect(sigc::mem_fun(*this, &Shell::on_copy_link));
    m_drawer->signal_pick_feeds().connect([this]() { open_feeds(m_editor->current()); });   // s058
    // s016b: the editor recognises an image arriving; the Shell decides where
    // it goes, because only the Shell knows whether there is a folder yet.
    m_editor->signal_files_dropped().connect(sigc::mem_fun(*this, &Shell::on_files_dropped));
    m_editor->signal_image_pasted().connect(sigc::mem_fun(*this, &Shell::on_image_pasted));
    // s021: the reading view asks; the Shell owns the mode and knows what a
    // link means. And it knows the store, so it answers "where is this image".
    // s021b: the tree says "these files, under here"; what they become is ours.
    m_tree->signal_files_dropped().connect(
        [this](std::vector<std::string> paths, core::NodeId parent) { import_files(paths, parent); });
    m_editor->signal_edit_requested().connect(sigc::mem_fun(*this, &Shell::on_edit_requested));
    m_editor->signal_link_activated().connect(sigc::mem_fun(*this, &Shell::on_read_link));
    m_editor->set_image_resolver([this](const std::string& target) -> std::string {
        const core::AttachStore* st = attach_store();
        if (!st) return {};
        std::string key = core::attachment_name(target);
        if (key.empty()) key = core::linked_key(target);
        return key.empty() ? std::string{} : core::enclosure_path(*st, key);
    });
    // s017: the drawer's enclosure rows ask; the Shell has the window and
    // the clipboard those verbs need.
    m_drawer->signal_enclosure_action().connect(sigc::mem_fun(*this, &Shell::on_enclosure_action));
}

}  // namespace jot
