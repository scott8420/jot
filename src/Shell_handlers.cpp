#include <algorithm>
#include "Shell.hpp"
#include "TimelinePane.hpp"   // s059
#include "GraphPane.hpp"      // s071f
#include "TaskCard.hpp"
#include "core/DoneWhen.hpp"
#include "core/Gather.hpp"
#include "core/Packet.hpp"
#include "Appearance.hpp"
#include "AboutWindow.hpp"
#include "HelpWindow.hpp"
#include "core/Help.hpp"
#include "GlanceWindow.hpp"
#include "ShortcutsDialog.hpp"
#include "PreferencesWindow.hpp"
#include "DrawerPane.hpp"
#include "EditorPane.hpp"
#include "TreePane.hpp"
#include "TodayPane.hpp"
#include "InboxPane.hpp"
#include "TagsPane.hpp"
#include "ProjectsPane.hpp"
#include "SearchPane.hpp"
#include "PerspectiveDialog.hpp"
#include "core/Inbox.hpp"
#include "core/Tags.hpp"
#include "core/Review.hpp"
#include "core/Filing.hpp"
#include "Log.hpp"
#include "Registry.hpp"
#include "core/Recents.hpp"
#include "core/Import.hpp"
#include "core/Export.hpp"   // s071d
#include "core/Paper.hpp"    // s076
#include "Paper.hpp"         // s076
#include "core/Odt.hpp"      // s077
#include <gdk-pixbuf/gdk-pixbuf.h>
#include "core/DataUri.hpp"   // s078b
#include "DataImage.hpp"       // s078b
#include <fstream>
#include "core/Search.hpp"   // s071: query_active, for the "?" on Find

#include <gtkmm/filedialog.h>
#include <gtkmm/filefilter.h>
#include <giomm/liststore.h>
#include <gdkmm/clipboard.h>
#include <gdkmm/texture.h>
#include <gtkmm/filelauncher.h>
#include <gtkmm/urilauncher.h>
#include <giomm/appinfo.h>
#include <giomm/asyncresult.h>
#include <giomm/resource.h>   // s071: the markdown tour
#include <giomm/file.h>
#include <glibmm/miscutils.h>
#include <glibmm/main.h>

#include <ctime>
#include <filesystem>

// Shell_handlers.cpp -- HANDLERS. Slot bodies: what a user action actually does.
// Each is small and single-concern; orchestration it shares lives in helpers.

#include "core/Selection.hpp"

namespace jot {

// ── notes ───────────────────────────────────────────────────────────────────
// Every one of these is a model call and nothing else. The tree and the editor
// find out the same way an outside change would tell them: on_model_changed.

void Shell::on_new_note() {  // handler: new top-level note
    core::NodeId id;
    undoable("New note", {}, false, [&] { id = m_undo.create("", ""); return std::vector<core::NodeId>{id}; });
    if (!id.empty()) m_tree->select(id);
    on_selection_changed(id);
    m_editor->focus_capture();
}

void Shell::on_new_child() {  // handler: new note under the selection
    const auto parent = m_tree->selected();
    if (parent.empty()) return on_new_note();
    core::NodeId id;
    undoable("New child note", {}, false,
             [&] { id = m_undo.create(parent, ""); return std::vector<core::NodeId>{id}; });
    if (!id.empty()) m_tree->select(id);
    on_selection_changed(id);
    m_editor->focus_capture();
}

void Shell::on_delete_note() {  // handler: delete the selected subtree(s)
    // s047: every selected note -- the ROOTS of the selection (a note under
    // another selected one goes with it), one undo step for the lot.
    const auto roots = core::selection_roots(*m_store, m_tree->selection());
    if (roots.empty()) return;
    // s045: undoable -- the whole subtree, text and all, comes back with Ctrl+Z.
    const core::Node* n = m_store->find(roots.front());
    const std::string label = roots.size() > 1
        ? "Delete " + std::to_string(roots.size()) + " notes"
        : "Delete \u201c" + (n && !n->title.empty() ? n->title : std::string("Untitled")) + "\u201d";
    // s046: where the selection goes -- the next sibling, else the one
    // before, else the parent. Chosen BEFORE the delete (afterwards there is
    // no "beside it" to ask about).
    const core::NodeId next = core::neighbour_after_delete_all(*m_store, roots);
    std::size_t gone = 0;
    undoable(label, roots, true, [&] {
        for (const auto& id : roots) if (m_undo.remove(id)) ++gone;   // a protected one is refused, the rest go
        return std::vector<core::NodeId>{};
    });
    if (gone < roots.size())
        if (auto lg = log::get(log::Area::Model))
            lg->info("delete: {} of {} refused (protected, here or below)", roots.size() - gone, roots.size());
    if (gone == 0) return;
    // s046 (Scott: "undo a delete" did not work). A delete from a MENU left
    // the keyboard on the closed menu -- Ctrl+Z reached nobody, and nothing
    // was selected. Now the neighbour is selected and the tree has the keys.
    const core::NodeId land = m_store->find(next) ? next : core::NodeId{};
    if (!land.empty()) { m_tree->select(land); on_selection_changed(land); }
    keys_to_tree(land);
}

// s046. Give the tree the keyboard on `id` once the rebuild the last model
// write queued has run (a row focused before it is torn down by it --
// s045's lesson, hence low priority).
void Shell::keys_to_tree(const core::NodeId& id) {  // helper
    Glib::signal_idle().connect_once([this, id]() { if (m_tree) m_tree->focus_row(id); },
                                     Glib::PRIORITY_LOW);
}

// s047. One toggle verb over the whole selection: on for all unless every
// one already is (core::turn_on), one undo step, the label counting them.
// `applies` drops the notes the verb means nothing to (Tick on a plain note).
void Shell::toggle_many(const char* on_word, const char* off_word,
                        const std::function<bool(const core::Node&)>& is_on,
                        const std::function<bool(const core::Node&)>& applies,
                        const std::function<void(const core::NodeId&, bool)>& set) {  // helper
    std::vector<core::NodeId> ids;
    for (const auto& id : m_tree->selection())
        if (const core::Node* n = m_store->find(id); n && applies(*n)) ids.push_back(id);
    if (ids.empty()) return;
    const bool on = core::turn_on(*m_store, ids, is_on);
    std::string label = on ? on_word : off_word;
    if (ids.size() > 1) label += " " + std::to_string(ids.size()) + " notes";
    undoable(label, ids, false, [&] {
        for (const auto& id : ids) set(id, on);
        return std::vector<core::NodeId>{};
    });
    update_note_actions();
}

void Shell::on_toggle_protect() {  // handler: lock/unlock the selection
    toggle_many("Protect", "Unprotect", [](const core::Node& n) { return n.protect; },
                [](const core::Node&) { return true; },
                [this](const core::NodeId& id, bool on) { m_undo.set_protect(id, on); });
}

// Enter in the capture line. The box keeps the focus afterwards, because the
// thought you just captured is very often followed by another one -- and
// because moving the cursor somewhere else would be the app deciding you were
// finished.
void Shell::on_capture_activate() {  // handler: Enter in the capture line
    const std::string text = std::string(m_capture.get_text());
    if (text.find_first_not_of(" \t") == std::string::npos) return;
    capture(text);
    m_capture.set_text("");
}

// ── the three todo verbs ────────────────────────────────────────────────────
// Each is two lines because the model already knows how to do the work and the
// drawer already knows how to show it. They exist so that a todo is reachable
// from the keyboard and from a right-click, not only from a pane that can be
// hidden -- ticking something off should never require opening a panel.
void Shell::on_toggle_todo() {  // handler: make the selection todos (or not)
    toggle_many("Make a todo", "Not a todo", [](const core::Node& n) { return n.task.is_task; },
                [](const core::Node& n) { return !n.protect; },
                [this](const core::NodeId& id, bool on) { m_undo.make_task(id, on); });
}

void Shell::on_toggle_done() {  // handler: tick/untick the selection
    toggle_many("Tick", "Untick", [](const core::Node& n) { return n.task.done; },
                [](const core::Node& n) { return n.task.is_task && !n.protect; },
                [this](const core::NodeId& id, bool on) { m_undo.set_done(id, on); });
}

void Shell::on_toggle_flag() {  // handler: flag/unflag the selection
    toggle_many("Flag", "Unflag", [](const core::Node& n) { return n.task.flagged; },
                [](const core::Node& n) { return n.task.is_task && !n.protect; },
                [this](const core::NodeId& id, bool on) { m_undo.set_flagged(id, on); });
}

// F2 and the context menu's Rename both land here. The tree owns what an inline
// rename IS; this only says which row -- and it switches to the Notes view
// first, because renaming a row that is not on screen would look like nothing
// happening at all.
void Shell::on_rename_note() {  // handler: rename in the tree
    const auto id = m_tree->selected();
    if (id.empty()) return;
    on_left_view("notes");   // s035: was change_state, which lit the tab but left the stack where it was
    end_search();            // s038: the row to rename is in the tree, not the results
    m_tree->begin_rename(id);
}

// Notes <-> Today. The action holds the state; this is the one writer of what
// the stack shows, which is why the tab buttons and the menu items cannot
// disagree about which view is up.
void Shell::on_left_view(const Glib::ustring& which) {  // handler: Notes | Inbox | Today | Tags
    if (m_act_left_view) m_act_left_view->set_state(Glib::Variant<Glib::ustring>::create(which));
    const Glib::ustring page =
        (which == "today" || which == "inbox" || which == "tags" || which == "projects")
            ? which : "notes";
    m_left_stack.set_visible_child(page);
    if (page == "today") m_today->refresh();   // it may have been away a while
    if (page == "inbox") m_inbox->refresh();   // ages ("3 h ago") move with the clock
    if (page == "tags")  m_tags->refresh();    // s035: skipped while hidden, so never stale here
    if (page == "projects") m_projects->refresh();   // s037: the same
}

// s038. Ctrl+F: the Find field over the Notes tab, side pane shown if it was
// hidden, what was typed last selected so typing replaces it.
void Shell::on_find() {  // handler: Ctrl+F
    if (m_timeline_on) {   // s059: the timeline's own find takes it
        m_timeline->focus_find();
        return;
    }
    if (m_graph_on) {      // s071f: and the graph's
        m_graph->focus_find();
        return;
    }
    if (!m_prefs.show_tree) {
        m_prefs.show_tree = true;
        apply_layout_state();
    }
    on_left_view("notes");
    m_find.grab_focus();
    m_find.select_region(0, -1);
}

// s038b. The filter menu's three controls each rewrite the field's text;
// the results and the menu follow from the text (set_find_text). The Notes
// tab comes forward, because the results are where the filter is seen.
void Shell::on_find_show(const Glib::ustring& show) {  // handler: Show: ...
    on_find();
    set_find_text(core::query_set_show(m_find.get_text().raw(), show.raw()));
}

void Shell::on_find_due(const Glib::ustring& due) {  // handler: Due: ...
    on_find();
    set_find_text(core::query_set_due(m_find.get_text().raw(), due.raw()));
}

void Shell::on_find_est(const Glib::ustring& est) {  // handler: Time: ...
    on_find();
    set_find_text(core::query_set_est(m_find.get_text().raw(), est.raw()));
}

void Shell::on_find_flagged() {  // handler: Flagged only
    on_find();
    const std::string q = m_find.get_text().raw();
    set_find_text(core::query_set_flagged(q, !core::query_flagged(q)));
}

// s038b. A perspective is its query: put it in the field and the results are
// the view. Nothing else is remembered -- edit the text and it is a new query
// (Save again to keep it under the same name).
void Shell::on_open_perspective(const std::string& name) {  // handler: a perspective
    const core::Perspective* p = core::perspective_named(m_prefs.perspectives, name);
    if (!p) return;
    on_find();
    set_find_text(p->query);
    if (auto lg = log::get(log::Area::Shell)) lg->info("perspective '{}': {}", p->name, p->query);
}

// s038b. Save as Perspective...: the field's text under a name. The name
// offered is the one it already has, if it is a saved query, so "Save" after
// a tweak is "Replace".
void Shell::on_save_perspective() {  // handler: Save as Perspective...
    const std::string q = m_find.get_text().raw();
    if (!core::query_active(q)) return;   // greyed in the menu; Ctrl+J could still reach here
    std::string suggested;
    if (const core::Perspective* p = core::perspective_for(m_prefs.perspectives, q)) suggested = p->name;
    m_persp_dialog.reset();
    m_persp_dialog = std::make_unique<PerspectiveDialog>(
        *this, q, core::describe_query(q), suggested,
        [this](const std::string& n) { return core::perspective_named(m_prefs.perspectives, n) != nullptr; },
        [this, q](const std::string& name) {
            if (!core::perspective_save(m_prefs.perspectives, name, q)) return;
            core::save_prefs(m_prefs_file, m_prefs);   // now, not at quit
            build_find_menu();
            if (m_search) m_search->refresh();          // the summary names it
            if (auto lg = log::get(log::Area::Shell)) lg->info("perspective saved '{}': {}", name, q);
        });
    m_persp_dialog->present();
}

void Shell::on_delete_perspective() {  // handler: Delete This Perspective
    const core::Perspective* p = core::perspective_for(m_prefs.perspectives, m_find.get_text().raw());
    if (!p) return;
    const std::string name = p->name;
    core::perspective_remove(m_prefs.perspectives, name);
    core::save_prefs(m_prefs_file, m_prefs);
    build_find_menu();
    if (m_search) m_search->refresh();   // the query stays in the field: Save brings it back
    if (auto lg = log::get(log::Area::Shell)) lg->info("perspective deleted '{}'", name);
}

// s038b. Ctrl+J: the Find field, and its filter menu open on it.
void Shell::on_perspectives() {  // handler: Ctrl+J
    on_find();
    m_find_menu.popup();
}

// s038. A search hit: open the note, the first match selected and in view.
// The results stay up, so the next hit is one click away; Esc in the field
// goes back to the tree.
void Shell::on_search_open(const core::NodeId& id, int cp, int len) {  // handler: a search hit
    if (id.empty() || !m_store || !m_store->find(id)) return;
    on_goto_note(id);
    if (cp >= 0 && !m_prefs.reading) m_editor->select_range(cp, len);
}

// s037. Ctrl+Shift+P: the Projects view, side pane shown if it was hidden.
// Pressed again while it is up, it flips Review <-> All projects -- the
// second press is the next thing you would do, as s036's was for Tags.
void Shell::on_show_projects() {  // handler: Ctrl+Shift+P
    const bool was_up = m_prefs.show_tree && m_left_stack.get_visible_child_name() == "projects";
    if (was_up) m_projects->set_review_mode(!m_projects->review_mode());
    else        m_projects->set_review_mode(true);
    if (!m_prefs.show_tree) {
        m_prefs.show_tree = true;
        apply_layout_state();
    }
    on_left_view("projects");   // the one writer of what the stack shows
}

// s037. Ctrl+Shift+R, the note menu, Note details' button: the selected
// project has had its look. While Review is up the next one due opens, so a
// review is read, Ctrl+Shift+R, read -- OmniFocus's Mark Reviewed walk.
// Allowed on a protected note: like the Inbox mark, it is about your
// attention, not the note's content.
void Shell::on_mark_reviewed() {  // handler: mark the selection reviewed
    const auto id = m_tree->selected();
    if (id.empty() || !m_store || !core::is_project(*m_store, id)) return;
    core::mark_reviewed(m_undo, id, static_cast<std::int64_t>(std::time(nullptr)));
    if (auto lg = log::get(log::Area::Shell)) lg->info("reviewed {}", id);
    if (m_prefs.show_tree && m_left_stack.get_visible_child_name() == "projects" &&
        m_projects->review_mode()) {
        const core::NodeId next = m_projects->first_due();
        if (!next.empty()) on_goto_note(next);
    }
    update_note_actions();
}

// ─────────────────────────────────────────────────────────────────────────────
// s051 (J2): GATHER FOR SENDING. A packet whose items are all in: ask where,
// copy every item's file there under the item's own name (core/Gather), then
// stamp the packet sent -- through the undo door, so Ctrl+Z takes the stamp
// back (the copies, being the user's now, stay where they were made). The
// choice is for THAT note: if another is on screen when the dialog returns,
// it still gathers the one it was asked for.
// ─────────────────────────────────────────────────────────────────────────────
void Shell::on_packet_gather(std::string how) {  // handler: Gather for sending
    const auto id = m_tree->selected();
    const core::Node* n = (m_store && !id.empty()) ? m_store->find(id) : nullptr;
    if (!n || !n->packet) return;

    if (how == "again") {   // s053: comes back next year
        core::NodeId made;
        {
            core::Gesture step(m_undo, "Do it again");
            made = core::packet_again(m_undo, id);
        }
        if (auto lg = log::get(log::Area::Shell)) lg->info("again: {} -> {}", id, made);
        if (!made.empty())
            Glib::signal_idle().connect_once([this, made]() { on_goto_note(made); });
        return;
    }
    if (how == "show") {
        std::error_code ec;
        if (n->sent_to.empty() || !std::filesystem::exists(n->sent_to, ec)) {
            report_problem("That is not there any more",
                           n->sent_to.empty() ? std::string("jot does not know where it went.")
                                              : n->sent_to + " has been moved or deleted.");
            return;
        }
        auto launcher = Gtk::FileLauncher::create(Gio::File::create_for_path(n->sent_to));
        launcher->open_containing_folder(*this, [this, launcher](Glib::RefPtr<Gio::AsyncResult>& r) {
            try {
                launcher->open_containing_folder_finish(r);
            } catch (const Glib::Error& e) {
                if (e.matches(GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED)) return;
                report_problem("Could not show it in Files", e.what());
            }
        });
        return;
    }

    const core::AttachStore* store = attach_store();
    const core::PacketState st = core::packet_state(n->body);
    const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
    const core::GatherPlan plan =
        core::gather_plan(n->title, st, store ? *store : core::AttachStore{}, now);
    if (auto lg = log::get(log::Area::Io))
        lg->info("gather: {} '{}' -- {} of {} in, {} file(s), {} paper, {} problem(s)", how, n->title,
                 st.in, st.total, plan.files.size(), plan.paper, plan.problems.size());
    if (!st.complete()) {
        report_problem("Not everything is in yet", core::packet_line(st));
        return;
    }
    if (!plan.problems.empty()) {
        std::string detail;
        for (const auto& p : plan.problems) detail += p + "\n";
        report_problem("Some of its files are not there", detail +
                       "\nRelink them from Note details › Enclosures, then gather again.");
        return;
    }

    // Start where the last one went, else at home.
    std::string start = Glib::get_home_dir();
    {
        std::error_code ec;
        const auto last = std::filesystem::path(n->sent_to).parent_path();
        if (!n->sent_to.empty() && std::filesystem::is_directory(last, ec)) start = last.string();
    }
    auto dialog = Gtk::FileDialog::create();
    dialog->set_initial_folder(Gio::File::create_for_path(start));

    const auto finish = [this, id, now](bool ok, const std::string& made, const std::string& err) {
        if (!ok) {
            report_problem("Could not gather it", err);
            return;
        }
        m_undo.set_sent(id, now, made);
        if (auto lg = log::get(log::Area::Io)) lg->info("gather: sent {} -> {}", id, made);
        queue_drawer_refresh();
    };

    if (how == "zip") {
        dialog->set_title("Gather for sending \u2014 save the zip");
        dialog->set_initial_name(plan.name + ".zip");
        dialog->save(*this, [this, dialog, plan, finish](Glib::RefPtr<Gio::AsyncResult>& r) {
            Glib::RefPtr<Gio::File> picked;
            try {
                picked = dialog->save_finish(r);
            } catch (const Glib::Error&) {
                return;   // cancelled
            }
            if (!picked || picked->get_path().empty()) return;
            std::string err;
            const std::string path = picked->get_path();
            const bool ok = core::gather_to_zip(plan, path, err);
            finish(ok, path, err);
        });
        return;
    }
    dialog->set_title("Gather for sending \u2014 choose where the folder goes");
    dialog->set_accept_label("Gather Here");
    dialog->select_folder(*this, [this, dialog, plan, finish](Glib::RefPtr<Gio::AsyncResult>& r) {
        Glib::RefPtr<Gio::File> dir;
        try {
            dir = dialog->select_folder_finish(r);
        } catch (const Glib::Error&) {
            return;   // cancelled
        }
        if (!dir || dir->get_path().empty()) return;
        std::string made, err;
        const bool ok = core::gather_to_folder(plan, dir->get_path(), made, err);
        finish(ok, made, err);
    });
}

// s037b. ⋮ › Project › Is a Project: said on purpose, the opposite of what
// it is now -- so unticking an inferred project stores Off, not Auto.
void Shell::on_toggle_project() {  // handler: the selection is / is not a project
    const auto id = m_tree->selected();
    if (id.empty() || !m_store || !m_store->find(id)) return;
    const bool now = core::is_project(*m_store, id);
    core::set_project_mark(m_undo, id, now ? core::ProjectMark::Off : core::ProjectMark::On);
    update_note_actions();
}

// s037b. The Projects tab's +: a new top-level note that IS a project from
// the start (On, not inferred -- it has nothing under it yet), opened and put
// into rename in the tree, where its first step goes next (Ctrl+Shift+N).
void Shell::on_new_project() {  // handler: Projects tab + -> a new project
    if (!m_store) return;
    core::NodeId id;
    core::as_step(m_undo, "New project", {}, false, [&] {   // s046b: one step, not two
        id = m_undo.create("", "New project");
        if (!id.empty()) core::set_project_mark(m_undo, id, core::ProjectMark::On);
    });
    if (id.empty()) return;
    if (auto lg = log::get(log::Area::Shell)) lg->info("new project {}", id);
    on_goto_note(id);
    // The create queued a tree rebuild on an idle; a rename begun now would sit
    // in a row that rebuild destroys (seen under Xvfb: GTK scrolling to a freed
    // widget, then the crash). Idles run in order, so this one runs after it.
    Glib::signal_idle().connect_once([this, id]() {
        if (!m_store || !m_store->find(id)) return;
        on_left_view("notes");
        end_search();   // s038
        m_tree->reveal(id);
        m_tree->begin_rename(id);
    });
}

// s035. Ctrl+Shift+T: the Tags view, side pane shown if it was hidden. If the
// note you are on carries a tag and nothing is picked yet, its first tag is
// picked -- "show me this note's context" is why you pressed it from a note.
void Shell::on_show_tags() {  // handler: Ctrl+Shift+T
    // s036: pressed again while Tags is up, or with nothing to pick for you,
    // it lands in the search over the chips -- the next thing you would do.
    const bool was_up = m_prefs.show_tree && m_left_stack.get_visible_child_name() == "tags";
    if (m_tags->selected().empty())
        if (const core::Node* n = m_store->find(m_editor->current())) {
            const auto keys = core::node_tag_keys(*n);
            if (!keys.empty()) m_tags->select(keys.front());
        }
    if (!m_prefs.show_tree) {
        m_prefs.show_tree = true;
        apply_layout_state();
    }
    on_left_view("tags");   // the one writer of what the stack shows
    if (was_up || m_tags->selected().empty()) m_tags->focus_search();
}

// s035b. Note details' tag field. core writes the edit to the tag line; the
// EDITOR applies it, so it is one undo step like typing and the cursor stays
// put. The body comes from the editor's buffer, not the store, so an edit
// typed a moment ago and not yet written through is not lost.
void Shell::on_tag_edit(bool add, const std::string& name) {  // handler: tag field
    // s049: several selected -- the tag goes on (or off) every one, ONE step.
    // The note in the editor takes its edit through the editor (its buffer is
    // the body's writer); the others are written through the door.
    // s062: tags are the note's LIST now (front matter, not the text), so this
    // is a set_tags on each -- no editor buffer involved.
    std::vector<core::NodeId> ids;
    if (m_tree->selection_size() > 1) {
        ids = core::writable(m_undo, m_tree->selection(), false);
    } else {
        const core::NodeId id = m_editor->current();
        const core::Node* n = id.empty() ? nullptr : m_store->find(id);
        if (!n || n->protect) return;
        ids.push_back(id);
    }
    std::vector<core::NodeId> changing;
    for (const auto& id : ids)
        if (const core::Node* n = m_undo.find(id))
            if (core::tags_with(n->tags, name, add) != n->tags) changing.push_back(id);
    if (auto lg = log::get(log::Area::Shell))
        lg->info("tag {} #{} on {} note(s): {} change(s)", add ? "add" : "remove", name, ids.size(),
                 changing.size());
    if (changing.empty()) return;   // already carried, or not on the list
    const std::string label =
        core::many_label((add ? "Add tag #" : "Remove tag #") + name, changing.size());
    core::as_step(m_undo, label, changing, false, [&] {
        for (const auto& id : changing)
            if (const core::Node* n = m_undo.find(id))
                m_undo.set_tags(id, core::tags_with(n->tags, name, add));
    });
    queue_drawer_refresh();
}

void Shell::lift_typed_tags(const core::NodeId& id) {  // helper: s062
    const core::Node* n = id.empty() ? nullptr : m_store->find(id);
    if (!n || n->protect || n->body.find('#') == std::string::npos) return;
    if (core::scan(n->body).tags.empty()) return;
    bool lifted = false;
    core::as_step(m_undo, "Tags from the text", {id}, false,
                  [&] { lifted = core::lift_note_tags(m_undo, id); });
    if (auto lg = log::get(log::Area::Shell))
        if (lifted) lg->info("tags: lifted the typed #tags of {} onto its list", id);
}

// s035. A #tag clicked -- in the drawer, Ctrl+click in the note, a plain click
// in Reading. The Tags view comes up with that tag picked.
void Shell::on_show_tag(const std::string& tag) {  // handler: a tag clicked
    if (auto lg = log::get(log::Area::Shell)) lg->info("show tag #{}", tag);
    m_tags->select(tag);
    if (!m_prefs.show_tree) {
        m_prefs.show_tree = true;
        apply_layout_state();
    }
    on_left_view("tags");   // the one writer of what the stack shows
}

// s028. Clean Up: every processed Inbox mark cleared, in one go. core decides
// what "processed" is; this only asks and reports.
void Shell::on_clean_up() {  // handler: clear processed Inbox marks
    if (!m_store) return;
    std::size_t n = 0;
    core::as_step(m_undo, "Clean Up", {}, false, [&] { n = core::clean_up(m_undo); });   // s046b
    if (auto lg = log::get(log::Area::Shell)) lg->info("clean up: {} cleared", n);
}

// s028. The note menu's "In Inbox": put a note on the Inbox to deal with later,
// or take it off by hand. Allowed on a protected note -- the mark is about your
// processing, not the note's content.
// s031. A project's state, from the note menu's Project submenu. core decides
// what Completed means on a todo (its tick); this only names the word.
void Shell::on_project_state(const Glib::ustring& which) {  // handler: set the selection's project state
    const auto id = m_tree->selected();
    if (id.empty() || !m_store) return;
    core::ProjectState s = core::ProjectState::Active;
    if (which == "on-hold")        s = core::ProjectState::OnHold;
    else if (which == "completed") s = core::ProjectState::Completed;
    else if (which == "dropped")   s = core::ProjectState::Dropped;
    bool ok = false;
    core::as_step(m_undo, std::string("Project: ") + core::project_state_name(s), {id}, false,
                  [&] { ok = core::set_project_state(m_undo, id, s); });   // s046b
    if (auto lg = log::get(log::Area::Shell))
        lg->info("project state: {} -> {}{}", id, core::project_state_name(s), ok ? "" : " (refused)");
    update_note_actions();   // the radio dot follows the model, not the click
}

void Shell::on_toggle_inbox() {  // handler: selection in / out of the Inbox
    toggle_many("Into the Inbox", "Out of the Inbox", [](const core::Node& n) { return n.inbox; },
                [](const core::Node&) { return true; },
                [this](const core::NodeId& id, bool on) { m_undo.set_inbox(id, on); });
}

// ─────────────────────────────────────────────────────────────────────────────
// s029. Move to... -- file a note by typing where it goes.
//
// The picker reports a place; the move is made HERE, through the model, after
// asking can_move once more -- the picker offered only legal places, but the
// question is cheap and the model is the one that has to keep the promise.
// The move appends: filing puts a note at the end of its new home, the same
// as a drop onto a row's middle.
// ─────────────────────────────────────────────────────────────────────────────
void Shell::on_move_to() {  // handler: Move to... on the selection
    if (!m_tree) return;
    // s047: with several selected, the picker is opened for the primary and
    // the pick moves every root of the selection there (one undo step).
    const auto roots = core::selection_roots(*m_store, m_tree->selection());
    if (roots.size() > 1) open_move(m_tree->selected(), roots);
    else open_move(m_tree->selected());
}

// s058 (J4): Feeds › Choose… -- the Move picker in its Feed purpose. The
// choice is one write through the undo door ("Feeds").
void Shell::open_feeds(const core::NodeId& id) {
    const core::Node* n = (id.empty() || !m_store) ? nullptr : m_store->find(id);
    if (!n || n->protect) return;
    m_move_dialog.reset();
    m_move_dialog = std::make_unique<MoveDialog>(
        *this, *m_store, id, std::vector<core::NodeId>{},
        [this, id](const core::NodeId& goal) {
            const bool ok = !goal.empty() && m_undo.set_feeds(id, goal);
            if (auto lg = log::get(log::Area::Shell))
                lg->info("feeds: {} -> {} {}", id, goal, ok ? "set" : "no change");
        },
        MoveDialog::Purpose::Feed);
    m_move_dialog->present();
}

void Shell::open_move(const core::NodeId& id, std::vector<core::NodeId> many) {  // handler: the picker, for any note
    const core::Node* n = (id.empty() || !m_store) ? nullptr : m_store->find(id);
    if (!n || n->protect) return;
    // Recent belongs to THIS jots folder (prefs, keyed by its path); the
    // scratch buffer has no path and so no Recent.
    const std::string folder = m_project ? m_project->dir() : std::string{};
    std::vector<core::NodeId> recent;
    if (!folder.empty())
        if (auto it = m_prefs.move_recent.find(folder); it != m_prefs.move_recent.end())
            recent = it->second;
    // One at a time; the old one is hidden (modal), so destroying it here is
    // not destroying a widget from inside its own event.
    m_move_dialog.reset();
    m_move_dialog = std::make_unique<MoveDialog>(
        *this, *m_store, id, std::move(recent), [this, id, folder, many](const core::NodeId& target) {
            // s047: the ones the model allows go; one that would land inside
            // itself (another selected note's subtree) stays, and the log says.
            const std::vector<core::NodeId> ids = many.empty() ? std::vector<core::NodeId>{id} : many;
            std::vector<core::NodeId> go;
            for (const auto& m : ids) {
                std::string why;
                if (m_store && core::can_move(*m_store, m, target, &why)) go.push_back(m);
                else if (auto lg = log::get(log::Area::Shell)) lg->warn("move to: {} refused ({})", m, why);
            }
            if (go.empty()) return;
            bool ok = false;
            undoable(go.size() > 1 ? "Move " + std::to_string(go.size()) + " notes" : std::string("Move to\u2026"),
                     go, true, [&] {
                         for (const auto& m : go) ok = m_undo.move(m, target, -1) || ok;
                         return std::vector<core::NodeId>{};
                     });
            if (ok && !folder.empty() && !target.empty()) {
                auto& list = m_prefs.move_recent[folder];
                core::remember_target(list, target);
                // Saved now, not at quit: a background jot may never quit cleanly.
                core::save_prefs(m_prefs_file, m_prefs);
            }
            if (auto lg = log::get(log::Area::Shell))
                lg->info("move to: {} {}", id, ok ? "moved" : "no change");
        });
    m_move_dialog->present();
}

void Shell::on_selection_changed(const core::NodeId& id) {  // handler: tree row -> editor
    // Leaving a note is a natural moment to land its deferred body write: the
    // one you just left is the one you would most regret losing.
    if (m_project && m_project->dirty()) m_project->flush();
    m_editor->show_node(id);
    // The note being left may have had its links edited, and the index is only
    // as current as the last idle. Land it before moving on, or the drawer on
    // the new note shows a backlink the old note no longer declares.
    if (!m_editor->current().empty()) m_links.update(*m_store, m_editor->current());
    m_drawer->show_node(id);
    // s057b: the note on show is marked in every list, not only the tree.
    set_current_note(id);
    if (m_timeline) m_timeline->set_current(id);   // s059
    if (m_graph) m_graph->set_current(id);         // s071f
    for (Gtk::Widget* w : {static_cast<Gtk::Widget*>(m_today.get()), static_cast<Gtk::Widget*>(m_inbox.get()),
                           static_cast<Gtk::Widget*>(m_tags.get()), static_cast<Gtk::Widget*>(m_projects.get()),
                           static_cast<Gtk::Widget*>(m_search.get())})
        if (w) mark_current(*w);
    // s054: what the tree's chip says now, so a box ticked in the text that
    // changes it can be noticed (queue_drawer_refresh).
    m_dw_seen_id = id;
    m_dw_seen    = m_store ? core::done_count(core::done_state(*m_store, id)) : std::string{};
    update_note_actions();
}

// The one place the surfaces learn anything. The Change kind decides what
// repaints: a body edit changes no row, so it must not rebuild the tree -- at
// 5000 nodes that would be a full repaint per keystroke.
void Shell::on_model_changed(core::NodeSource::Change what, const core::NodeId& id) {
    // s045: a step the TREE recorded (a tick, a drag, a rename) changes what
    // Undo / Redo would do; cheap enough to ask on every change.
    update_undo_actions();
    using C = core::NodeSource::Change;
    // QUEUED, not immediate. A model change can arrive from inside a click on
    // a tree row -- the drawer's date entries commit on focus-leave -- and a
    // synchronous rebuild would destroy the row the gesture is still using.
    // See queue_tree_rebuild().
    if (what != C::Body) queue_tree_rebuild();
    // s028: any change but a keystroke can change the Inbox -- a capture, a
    // move (filed), a tick (done), a rename, the mark itself.
    if (what != C::Body) queue_inbox_refresh();
    // s035: tags are in bodies, so every change counts -- debounced, and only
    // while the Tags view is the one showing.
    queue_tags_refresh();
    // s056: so does Today › Errands (a place is a tag) -- same debounce, only
    // while it is the view on show. Other changes already refresh Today.
    if (what == C::Body && m_today && m_today->reads_text() &&
        m_left_stack.get_visible_child_name() == "today") {
        m_errands_refresh.disconnect();
        m_errands_refresh = Glib::signal_timeout().connect([this]() {
            if (m_today) m_today->refresh();
            return false;
        }, 400);
    }
    // s037: a tick, a move, a state, a new child -- not a keystroke.
    if (what != C::Body) queue_projects_refresh();
    queue_timeline_refresh();   // s059: a word typed can change a find match, a title its row
    queue_graph_refresh();      // s071f
    queue_search_refresh();   // s038: a word typed can make or break a match
    // s052: a packet's nudge set, or a folder opened, speaks within the second
    // rather than at the next minute tick. The outbox keeps a burst of these
    // from asking twice.
    if ((what == C::Flags || what == C::Reload) && m_prefs.notify_due)
        Glib::signal_idle().connect_once([this]() { check_due_notifications(); });

    switch (what) {
        case C::Reload:
            m_links.rebuild(*m_store);
            refresh_tasks(true);
            m_tree->select("");
            m_editor->show_node("");
            m_drawer->show_node("");
            break;
        case C::Removed:
            // A removal takes a SUBTREE, so any number of ids are gone and the
            // one we were handed is only the root of the cut. Rebuilding the
            // index is O(bodies) and a delete is rare; walking the vanished
            // subtree to erase each one would need the subtree, which is
            // precisely what no longer exists to be walked.
            m_links.rebuild(*m_store);
            refresh_tasks(true);          // the cut subtree may have held todos
            if (!m_editor->current().empty() && !m_store->find(m_editor->current())) {
                m_tree->select("");
                m_editor->show_node("");
            }
            // The drawer on an IDLE in both arms (s017 fix): its rows hold live
            // controllers now -- a menu button with an open popover, a
            // double-click gesture -- and a rebuild from inside an event being
            // delivered to one of them is the gtk_widget_get_parent CRITICAL.
            // An idle refresh of a vanished note shows the empty drawer.
            queue_drawer_refresh();   // a backlink may have just died, too
            break;
        case C::Task:
            // A task edit can change what is AVAILABLE somewhere else entirely
            // -- ticking a step makes its sequential sibling the next action,
            // three rows down and possibly under a collapsed parent. So the
            // whole report is re-derived rather than the one row repainted.
            refresh_tasks(false, id);
            // s055: and when it is a STEP of the note on show -- the drawer's
            // done-when count and a deadline's runway are read from the
            // children, so ticking one in Today must reach them.
            if (id == m_editor->current()) queue_drawer_refresh();   // idle: see Removed
            else if (const core::Node* t = m_store->find(id);
                     t && ((!t->parent_id.empty() && t->parent_id == m_editor->current()) ||
                           // s058: a FEEDER of the note on show, wherever it sits --
                           // or one that just stopped feeding it.
                           (!t->task.feeds.empty() && t->task.feeds == m_editor->current()) ||
                           m_drawer->shows_fed()))
                queue_drawer_refresh();
            break;
        case C::Moved:
            // A move changes DOCUMENT ORDER, and document order is what decides
            // which child of a sequential parent is the next action. Dragging a
            // step up the list is how you prioritise in jot -- so a drag has to
            // reach the report, and this is the line that makes it.
            refresh_tasks(true);
            [[fallthrough]];
        case C::Flags:
            // Protection makes the editor read-only, and the drawer carries the
            // parent and the protected state -- both are invalidated by a change
            // neither of them authored. (This is what the status line used to do.)
            if (id == m_editor->current()) m_editor->refresh();
            queue_drawer_refresh();   // idle: see Removed
            break;
        case C::Title: {
            // TWO surfaces can rename: the tree's inline rename and the
            // drawer's Name field. Neither talks to the other -- both write
            // through the model and both hear about it here, which is the only
            // arrangement in which adding a THIRD rename surface later costs
            // nothing. (There WERE three; the editor's title entry was cut in
            // s006, and cutting it touched nothing but its own file because of
            // exactly this.)
            //
            // The drawer is told the new title rather than asked to reload, and
            // ignores it while its field has focus -- focus is how a pane knows
            // it was the author.
            const core::Node* n = m_store->find(id);
            if (n && id == m_editor->current()) m_drawer->title_changed_elsewhere(n->title);
            // And separately: a title change ANYWHERE can change what a link
            // row says, because the drawer shows a target's current title
            // rather than the label the link was written with.
            queue_drawer_refresh();
            break;
        }
        case C::Body:
            // Every keystroke lands here. Coalesced to one idle, exactly as the
            // editor coalesces its restyle -- rescanning a body per keystroke to
            // maintain an index is a typing-latency cost for a panel that only
            // has to be right by the time you look at it.
            queue_drawer_refresh();
            break;
        case C::Created:
            break;   // a new note has no links, no backlinks, and is not a todo
    }
    update_note_actions();
}

// ── diagnostics ─────────────────────────────────────────────────────────────

void Shell::on_dump_nodes() {  // handler: print the model tree
    // registry::dump()'s sibling, one layer down: ids and parents rather than
    // widget names. This is what you want the first time a link resolves to
    // nothing, and it is also how you check that a drag moved rather than copied.
    if (auto lg = log::get(log::Area::Model)) lg->info("\n{}", core::dump(*m_store));
}

void Shell::on_dump_registry() {  // handler: print the live widget tree
    // The debuggability payoff, on demand. Same call works from a gdb prompt.
    registry::dump();
}

// ── jots ────────────────────────────────────────────────────────────────────

// New jots: a NAME, not a folder chooser. The user says what these jots are
// called and jot makes `<name>.jots` -- the suffix is never typed and the
// preview shows the whole path before anything is created.
//
// If there are unsaved notes on screen, this IS the save: adopting them into
// the folder being made is obviously better than creating it empty and
// dropping them. The dialog says so in its own words.
void Shell::on_new_jots() {  // handler: name a new jots folder
    const bool adopting = scratch_has_content();
    name_jots(adopting ? JotsFolderDialog::Mode::Save : JotsFolderDialog::Mode::New,
              default_jots_location(), "",
              [this, adopting](const std::string& target) {
                  if (adopting) save_scratch(target);
                  else          open_jots(target);
              });
}

// Rename: a move that stays put. Same core verb as relocate -- the folder is
// renamed within its own parent -- and safe for the same reason: nothing
// inside holds a path, so nothing inside is read.
void Shell::on_rename_jots() {  // handler: rename in place
    if (!m_project) return;
    const std::filesystem::path here(m_project->dir());
    name_jots(JotsFolderDialog::Mode::Rename, here.parent_path().string(),
              core::jots_display_name(m_project->dir()),
              [this](const std::string& target) { relocate_to(target); });
}

void Shell::on_save_all() {  // handler: land every deferred write now
    if (!m_project) return;
    const bool had_work = m_project->dirty();
    const bool ok = m_project->flush();
    if (auto lg = log::get(log::Area::Io))
        lg->info("save all: {}", !had_work ? "nothing outstanding" : (ok ? "written" : "FAILED"));
}

void Shell::on_open_jots() {  // handler: folder chooser -> open that jots folder
    // Leaving the scratch buffer is leaving it, whether by closing the window
    // or by opening something else. One guard, every exit.
    guard_scratch([this]() { open_jots_chooser(); });
}

void Shell::open_jots_chooser() {
    auto dialog = Gtk::FileDialog::create();
    dialog->set_title("Open or create a jots folder");
    // s057b (Scott: "the dialog does not remember the last folder"): start
    // where the last Open looked -- the folder the chosen one sits in -- else
    // beside the jots folder in use, so a sibling .jots is one click away.
    {
        std::error_code ec;
        std::string start = m_prefs.open_from;
        if (start.empty() || !std::filesystem::is_directory(start, ec)) {
            start.clear();
            if (!m_recents.empty())
                start = std::filesystem::path(m_recents.front()).parent_path().string();
        }
        if (!start.empty() && std::filesystem::is_directory(start, ec)) {
            dialog->set_initial_folder(Gio::File::create_for_path(start));
            if (auto lg = log::get(log::Area::Shell)) lg->info("open-jots: starting in '{}'", start);
        }
    }
    dialog->select_folder(*this,
        [this, dialog](const Glib::RefPtr<Gio::AsyncResult>& result) {
            try {
                auto dir = dialog->select_folder_finish(result);
                if (!dir) return;
                const std::string folder = dir->get_path();
                if (!folder.empty()) {   // s057b: remember where we looked
                    m_prefs.open_from = std::filesystem::path(folder).parent_path().string();
                    core::save_prefs(m_prefs_file, m_prefs);
                }
                // An empty folder becomes a jots folder; a jots folder is opened.
                // There is no separate "new jots folder" verb, because there is no
                // difference between the two on disk.
                if (!folder.empty()) open_jots(folder);
            } catch (const Glib::Error& e) {
                if (auto lg = log::get(log::Area::Shell))
                    lg->info("open-jots: dialog dismissed ({})", e.what());
            }
        });
}

// ── where the jots live ─────────────────────────────────────────────────────
// Three verbs on one location. Each is short because the work is elsewhere:
// the path resolution is in helpers, the move itself is in core where it can
// be tested, and the state of these actions is greyed by update_jots_title().

void Shell::on_open_in_files() {  // handler: show the jots folder in the file manager
    if (!m_project) return;
    // Gio rather than Gtk::FileLauncher: launching a URI is a GIO concern, it
    // has been stable for a decade, and it does not tie this call to a GTK
    // version floor that Scott's Fedora and the sandbox would have to agree on.
    try {
        Gio::AppInfo::launch_default_for_uri(
            Gio::File::create_for_path(m_project->dir())->get_uri());
    } catch (const Glib::Error& e) {
        report_problem("Could not open the folder",
                       std::string(e.what()) + "\n\n" + m_project->dir());
    }
}

void Shell::on_copy_path() {  // handler: jots folder path -> clipboard
    if (!m_project) return;
    get_clipboard()->set_text(m_project->dir());
    if (auto lg = log::get(log::Area::Shell)) lg->info("copied path '{}'", m_project->dir());
}

void Shell::on_relocate_jots() {  // handler: choose a destination, move the whole folder
    if (!m_project) return;
    const std::filesystem::path here(m_project->dir());

    auto dialog = Gtk::FileDialog::create();
    dialog->set_title("Move your jots \u2014 choose where the folder should go");
    // The chooser picks the DESTINATION PARENT and the folder keeps its name.
    // Picking the new folder itself would make "relocate" and "rename" one
    // gesture, and a rename that silently moves is how you end up with two
    // jots folders and no memory of which is which.
    std::error_code ec;
    if (std::filesystem::is_directory(here.parent_path(), ec))
        dialog->set_initial_folder(Gio::File::create_for_path(here.parent_path().string()));

    dialog->select_folder(*this,
        [this, dialog, here](const Glib::RefPtr<Gio::AsyncResult>& result) {
            try {
                auto dir = dialog->select_folder_finish(result);
                if (!dir) return;
                const std::string parent = dir->get_path();
                if (parent.empty()) return;
                relocate_to((std::filesystem::path(parent) / here.filename()).string());
            } catch (const Glib::Error& e) {
                if (auto lg = log::get(log::Area::Shell))
                    lg->info("relocate: dialog dismissed ({})", e.what());
            }
        });
}

void Shell::on_recent_open(const std::string& path) {  // handler: open a recent jots folder
    if (path.empty()) return;
    if (!std::filesystem::exists(path)) {
        core::recents_remove(m_recents, path);
        core::save_recents(m_recents_file, m_recents);
        rebuild_recents_menu();
        if (auto lg = log::get(log::Area::Recents))
            lg->warn("open '{}': gone -- pruned", path);
        return;
    }
    if (auto lg = log::get(log::Area::Recents)) lg->info("open '{}'", path);
    guard_scratch([this, path]() { open_jots(path); });   // which also moves it to the front
}

void Shell::on_recent_clear() {  // handler: empty the recents list
    m_recents.clear();
    core::save_recents(m_recents_file, m_recents);
    rebuild_recents_menu();
}

// ── windows ─────────────────────────────────────────────────────────────────

// s066: the Glance at Today. Built once, re-presented; it reads the same
// store and index Today does, and core/Glance decides every line.
void Shell::on_glance() {  // handler: open the Glance at Today
    if (!m_glance) {
        m_glance = std::make_unique<GlanceWindow>();
        m_glance->set_mail_to(m_prefs.glance_to);
        m_glance->set_save_dir(m_prefs.glance_dir);
        m_glance->signal_goto().connect(sigc::mem_fun(*this, &Shell::on_goto_note));
        m_glance->signal_help().connect([this]() { on_help_on("glance", m_glance.get()); });
        m_glance->signal_prefs().connect([this](std::string to, std::string dir) {
            if (to == m_prefs.glance_to && dir == m_prefs.glance_dir) return;
            m_prefs.glance_to = std::move(to);
            m_prefs.glance_dir = std::move(dir);
            core::save_prefs(m_prefs_file, m_prefs);
        });
    }
    const bool have = static_cast<bool>(m_store);
    m_glance->set_source(have ? &m_undo : nullptr, have ? &m_tasks : nullptr);
    m_glance->show(*this);
}

// s070: the user's keys. Saved as changes only; the registry takes them, and
// every reader follows -- the accelerators here, the menus (GTK reads the
// accels), the cheat sheet, the guide's Try keys, the shortcuts window.
void Shell::apply_keys(const core::KeyOverrides& o) {  // helper: the user's keys, everywhere
    core::set_key_overrides(o);
    m_prefs.key_overrides = core::key_overrides();   // what stood after cleaning
    core::save_prefs(m_prefs_file, m_prefs);
    rewire_accels();
    if (m_shortcuts) m_shortcuts->refresh();
    if (m_help) m_help->refresh_keys();
    if (m_preferences) m_preferences->set_keys_changed(static_cast<int>(core::key_overrides().size()));
    if (auto lg = log::get(log::Area::Shell))
        lg->info("keys: {} changed", core::key_overrides().size());
}

void Shell::rewire_accels() {  // helper: the accelerators from the registry as it stands
    auto app = get_application();
    if (!app) return;
    for (const auto& s : core::shortcut_registry()) {
        if (s.action.empty()) continue;
        std::vector<Glib::ustring> accels(s.accels.begin(), s.accels.end());
        app->set_accels_for_action(s.action, accels);   // an empty list takes the key away
    }
}

// s067: jot Help. One window, two pages -- the Guide (core::help_topics) and
// the Cheat Sheet (core::cheat_sheet, s030). Built once, re-presented; neither
// page's content is written here, and a page's Try comes back as a verb name.
void Shell::ensure_help() {  // helper: build the Help window once
    if (m_help) return;
    m_help = std::make_unique<HelpWindow>();
    m_help->signal_try().connect(sigc::mem_fun(*this, &Shell::on_help_try));
    // s068: the guide opens on the page it was left at, across restarts.
    m_help->set_topic(m_prefs.help_page);
    m_help->signal_page().connect([this](std::string id) {
        if (id == m_prefs.help_page) return;
        m_prefs.help_page = std::move(id);
        core::save_prefs(m_prefs_file, m_prefs);
    });
}

void Shell::on_help() {  // handler: open jot Help on the Guide (s067)
    ensure_help();
    m_help->show_guide(*this);
}

// s071: a view's "?" -- the guide, open on the page for that view. Not F1:
// F1 opens where the reader left off (s068); the "?" is where you ARE.
void Shell::on_help_on(const std::string& page, Gtk::Window* parent) {  // handler
    ensure_help();
    const std::string id = core::help_topic(page) ? page : core::help_page_for(page);
    m_help->show_guide(parent ? *parent : static_cast<Gtk::Window&>(*this), id);
    if (auto lg = log::get(log::Area::Shell)) lg->info("help: '?' -> page '{}'", id);
}

void Shell::on_help_here() {  // handler: the left pane's "?" -- the tab on show
    std::string view = m_left_stack.get_visible_child_name();
    if (view == "notes" && core::query_active(m_find.get_text().raw())) view = "find";
    else if (view == "today" && m_today) view = m_today->view_name();
    if (auto lg = log::get(log::Area::Shell)) lg->info("help: '?' on the {} view", view);
    on_help_on(core::help_page_for(view));
}

// s071: jot Help › Writing in markdown › "Make the markdown tour a note".
// The tour rides in the binary (gresource), so there is no file to find; it
// becomes an ordinary top-level note, one Ctrl+Z, shown at once.
void Shell::on_markdown_tour() {  // handler
    auto lg = log::get(log::Area::Shell);
    if (!m_store) return;
    std::string body;
    try {
        auto bytes = Gio::Resource::lookup_data_global("/io/github/scott8420/Jot/text/markdown-tour.md");
        gsize n = 0;
        const auto* p = static_cast<const char*>(bytes->get_data(n));
        body.assign(p, n);
    } catch (const Glib::Error& e) {
        if (lg) lg->error("markdown tour: not in the binary ({})", e.what());
        return;
    }
    const std::string title = core::import_title(body, "markdown-tour.md");
    core::NodeId id;
    {
        core::Gesture step(m_undo, "Markdown tour");
        id = m_undo.create("", title);
        if (!id.empty()) m_undo.set_body(id, body);
    }
    if (id.empty()) {
        if (lg) lg->info("markdown tour: the note could not be made");
        return;
    }
    present();
    // On the Notes tab, out of any Find, so the new note is seen where it sits.
    end_search();
    if (auto lv = lookup_action("left-view"))
        lv->activate(Glib::Variant<Glib::ustring>::create("notes"));
    on_goto_note(id);
    if (lg) lg->info("markdown tour: made '{}' ({} byte(s))", title, body.size());
}

void Shell::on_cheat_sheet() {  // handler: open the cheat sheet (s030; s067: Help's second page)
    // The content is not written here: core::cheat_sheet() is the list, and its
    // keys come from the shortcut registry, so the sheet cannot advertise a key
    // jot does not bind.
    ensure_help();
    m_help->show_keys(*this);
    if (auto lg = log::get(log::Area::Shell))
        lg->info("cheat sheet: open, {} lines", m_help->visible_lines());
}

// A guide page's Try it: "win.timeline", "win.left-view::inbox". Run on THIS
// window's action map, as the menu would -- the help window never reaches in.
// The main window comes forward so the reader sees what happened; the Help
// window, transient for it, stays above.
void Shell::on_help_try(const std::string& detailed) {  // handler: run a guide page's verb
    std::string name, target;
    core::help_split_action(detailed, name, target);
    const std::string bare = name.rfind("win.", 0) == 0 ? name.substr(4) : name;
    auto action = lookup_action(bare);
    auto lg = log::get(log::Area::Shell);
    if (!action || !action->get_enabled()) {
        if (lg) lg->info("help: try '{}' -- {}", detailed, action ? "not available now" : "no such verb");
        return;
    }
    present();
    if (target.empty()) action->activate();
    else action->activate(Glib::Variant<Glib::ustring>::create(target));
    if (lg) lg->info("help: try '{}' ran", detailed);
}

void Shell::on_shortcuts() {  // handler: open the keyboard reference
    // Same lifetime stone as About: build once, re-present. The window's CONTENT
    // is not written here -- it renders by walking core::shortcut_registry(),
    // the same list bind_accelerators() wires from, so the two can't drift.
    if (!m_shortcuts) {
        m_shortcuts = std::make_unique<ShortcutsDialog>();
        // s069: its foot links to Help's two pages.
        m_shortcuts->signal_cheat_sheet().connect(sigc::mem_fun(*this, &Shell::on_cheat_sheet));
        m_shortcuts->signal_guide().connect(sigc::mem_fun(*this, &Shell::on_help));
        m_shortcuts->signal_keys().connect(sigc::mem_fun(*this, &Shell::apply_keys));   // s070
    }
    m_shortcuts->show(*this);
}

void Shell::on_preferences() {  // handler: open the preferences window
    // The same lifetime stone as About and the shortcuts window: built once,
    // re-presented. Built LAZILY because most sessions never open it -- and
    // because the hotkey row reads GNOME's settings on every show(), so there
    // is nothing to gain by having it exist early.
    if (!m_preferences) {
        m_preferences = std::make_unique<PreferencesWindow>();
        // The rows do not own the state; they ASK. Routing through the action
        // is what keeps the menu item and the preferences row in step
        // without either of them knowing the others
        // exist -- the same wiring the footer got in s009 and s012.
        m_preferences->signal_desktop_toggled().connect(
            [this](bool) { activate_action("win.toggle-desktop"); });
        m_preferences->signal_notify_toggled().connect(
            [this](bool) { activate_action("win.toggle-notify"); });
        m_preferences->signal_background_toggled().connect(
            [this](bool) { activate_action("win.toggle-background"); });
        // s019: no menu item mirrors this one, so no action -- the box is
        // the only writer, and the Shell just keeps and saves it.
        // s050b: the highlight colour. Like drop_links, the row is its only
        // writer; the Shell keeps it and Appearance repaints.
        // s070: Keyboard.
        m_preferences->set_keys_changed(static_cast<int>(core::key_overrides().size()));
        m_preferences->signal_edit_keys().connect([this]() {
            if (!m_shortcuts) on_shortcuts();
            m_shortcuts->show(*this, true);
        });
        m_preferences->signal_reset_keys().connect([this]() { apply_keys({}); });
        m_preferences->signal_accent_chosen().connect([this](std::string hex) {
            m_prefs.accent = hex;
            core::save_prefs(m_prefs_file, m_prefs);
            appearance::set_chosen_accent(hex);
            if (auto lg = log::get(log::Area::App))
                lg->info("highlight colour: {}", hex.empty() ? "the desktop's" : hex);
        });
        // s075: Backups. The box is the only writer of backups_on.
        m_preferences->signal_backup_toggled().connect([this](bool on) {
            m_prefs.backups_on = on;
            core::save_prefs(m_prefs_file, m_prefs);
            if (auto lg = log::get(log::Area::Io)) lg->info("automatic backups {}", on ? "on" : "off");
            refresh_backup_prefs();
            if (on) backup_auto();
        });
        m_preferences->signal_backup_choose().connect([this]() { on_backup_choose(); });
        m_preferences->signal_backup_reset().connect([this]() {
            m_prefs.backup_dir.clear();
            core::save_prefs(m_prefs_file, m_prefs);
            m_backup_problem.clear();
            refresh_backup_prefs();
            backup_auto();
        });
        m_preferences->signal_backup_now().connect([this]() { on_backup_now(); });
        m_preferences->signal_backup_restore().connect([this]() { on_backup_restore(); });
        m_preferences->signal_drop_links_toggled().connect([this](bool on) {
            m_prefs.drop_links = on;
            core::save_prefs(m_prefs_file, m_prefs);
            if (auto lg = log::get(log::Area::Io))
                lg->info("dropped files will be {}", on ? "linked" : "copied");
        });
    }
    m_preferences->set_desktop_available(Desktop::compiled_in());
    m_preferences->set_desktop_on(m_prefs.desktop_tasks);
    m_preferences->set_notify_on(m_prefs.notify_due);
    m_preferences->set_background_on(m_prefs.background);
    m_preferences->set_drop_links_on(m_prefs.drop_links);
    m_preferences->set_accent(m_prefs.accent, appearance::desktop_accent());   // s050b
    refresh_backup_prefs();                                                    // s075
    m_preferences->show(*this);
}

void Shell::on_about() {  // handler: open the About window (dialog-lifetime exemplar)
    // Lazily build once, then re-present. Hide-on-close singleton (CANON:
    // "Lifetime shape is design") -- the X hides it, so one instance lives for
    // the session and its named children never re-register.
    if (!m_about) m_about = std::make_unique<AboutWindow>(*this);
    m_about->present();
}

// ─────────────────────────────────────────────────────────────────────────────
// on_save_as -- write a SECOND jots folder with everything in it, and switch.
//
// One implementation for two situations, because they are the same operation:
// `Project::adopt()` walks any NodeSource and copies the tree into a fresh
// folder. From the scratch buffer it is the close prompt's Save arm, reached
// on purpose rather than on the way out. From an open folder it is a copy --
// and the original is left EXACTLY as it is, which is the promise the dialog
// makes and the reason adopt refuses a destination that already has notes.
//
// The flush first is not optional: adopt reads the MODEL, but the folder we
// are leaving behind has to be complete on disk before we stop writing to it.
// Skipping it would leave the last two seconds of typing only in the copy.
// ─────────────────────────────────────────────────────────────────────────────
void Shell::on_save_as() {  // handler: a second jots folder, and switch to it
    if (m_project) m_project->flush();

    const auto mode = m_project ? JotsFolderDialog::Mode::SaveAs
                                : JotsFolderDialog::Mode::Save;
    // Offer the current name as the starting point when there is one: "Save as"
    // almost always means a variant of what you have, and retyping the name to
    // add a word to it is the most common thing this dialog is asked to do.
    const std::string suggested =
        m_project ? core::jots_display_name(m_project->dir()) : std::string{};

    name_jots(mode, default_jots_location(), suggested,
              [this](const std::string& target) { save_scratch(target); });
}

// ── the view toggles ────────────────────────────────────────────────────────
// Each writes its own flag and then calls ONE apply_layout_state(). Two writers
// for one layout is how the two panes end up disagreeing about whose turn it is.

void Shell::on_toggle_tree() {  // handler: show/hide the tree
    if (m_applying_layout) return;
    m_prefs.show_tree = !m_prefs.show_tree;
    apply_layout_state();
}

void Shell::on_toggle_drawer() {  // handler: show/hide the metadata drawer
    if (m_applying_layout) return;
    m_prefs.show_drawer = !m_prefs.show_drawer;
    apply_layout_state();
}

// s021 -- Source <-> Reading. One flag, one writer (apply_layout_state), the
// same as the two pane toggles: the header button and the menu item draw from
// the action, the editor is told.
void Shell::on_toggle_reading() {  // handler
    if (m_applying_layout) return;
    m_timeline_on = false;   // s059: a note view asked for brings the note back
    m_graph_on = false;      // s071f
    m_prefs.reading = !m_prefs.reading;
    apply_layout_state();
}

// s022 -- Live Preview on/off. Independent of Reading: it says what EDITING
// looks like, so it can be flipped while Reading shows and takes effect on the
// way back.
void Shell::on_toggle_live() {  // handler
    if (m_applying_layout) return;
    m_timeline_on = false;   // s059
    m_graph_on = false;      // s071f
    m_prefs.live_preview = !m_prefs.live_preview;
    apply_layout_state();
}

// s034 -- a click on Source | Live | Reading. Maps the pick onto the two flags
// and lets the one writer do the rest. Reading leaves Live as it was (see
// build_view_modes).
void Shell::on_view_mode(const Glib::ustring& m) {  // handler
    if (m_applying_layout) return;
    if (m == "timeline") {   // s059: the fourth button
        if (!m_timeline_on) on_toggle_timeline();
        return;
    }
    if (m == "graph") {      // s071f: the fifth
        if (!m_graph_on) on_toggle_graph();
        return;
    }
    const bool was_timeline = m_timeline_on || m_graph_on;
    m_timeline_on = false;
    m_graph_on = false;
    if (m == "reading") {
        m_prefs.reading = true;
    } else {
        m_prefs.reading = false;
        m_prefs.live_preview = (m == "live");
    }
    apply_layout_state();
    if (was_timeline) m_editor->focus_capture();
}

// s059. The timeline in the note's place, or the note back. Not kept across
// restarts: jot opens on the note, where capture lands.
void Shell::on_toggle_timeline() {  // handler: Ctrl+Shift+L
    m_timeline_on = !m_timeline_on;
    if (m_timeline_on) m_graph_on = false;   // s071f: one picture at a time
    apply_layout_state();
    if (m_timeline_on) {
        m_timeline->set_current(m_editor->current());
        m_timeline->opened();
    } else {
        m_editor->focus_capture();
    }
    if (auto lg = log::get(log::Area::Shell)) lg->info("timeline: {}", m_timeline_on ? "shown" : "hidden");
}

// s071f. The graph in the note's place, or the note back -- the timeline's
// shape. Not kept across restarts: jot opens on the note.
void Shell::on_toggle_graph() {  // handler: Ctrl+Shift+B
    m_graph_on = !m_graph_on;
    if (m_graph_on) m_timeline_on = false;
    apply_layout_state();
    if (m_graph_on) {
        m_graph->set_current(m_editor->current());
        m_graph->opened();
    } else {
        m_editor->focus_capture();
    }
    if (auto lg = log::get(log::Area::Shell)) lg->info("graph: {}", m_graph_on ? "shown" : "hidden");
}

// A double-click in Reading, or a capture, wants to type. Place the cursor
// first (the editor maps the click back to the source), then let the one
// writer flip the rest.
void Shell::on_edit_requested(int source_cp) {  // handler
    if (!m_prefs.reading) return;
    m_prefs.reading = false;
    m_editor->set_reading(false, source_cp);
    apply_layout_state();
}

// A link clicked in Reading. What a target MEANS is the Shell's: a jot: link
// is a note (revealed in the tree, as a drawer link is), an attachment or a
// file:// is an enclosure (opened the way its row's Open does), anything with
// a scheme goes to the desktop.
void Shell::on_read_link(std::string target) {  // handler
    if (const std::string id = core::link_node_id(target); !id.empty()) {
        if (!m_store->find(id)) {
            report_problem("That note is gone", "The link points at a note that no longer exists.");
            return;
        }
        on_goto_note(id);
        return;
    }
    std::string key = core::attachment_name(target);
    if (key.empty()) key = core::linked_key(target);
    if (!key.empty()) {
        on_enclosure_action("open", key);
        return;
    }
    if (target.find(':') == std::string::npos) {
        report_problem("jot does not know where this goes", target);
        return;
    }
    auto launcher = Gtk::UriLauncher::create(target);
    launcher->launch(*this, [this, launcher, target](Glib::RefPtr<Gio::AsyncResult>& r) {
        try {
            launcher->launch_finish(r);
        } catch (const Glib::Error& e) {
            if (e.matches(GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED)) return;
            report_problem("Could not open " + target, e.what());
        }
    });
}

// ─────────────────────────────────────────────────────────────────────────────
// on_toggle_desktop -- the projection on or off.
//
// TURNING IT OFF CLEARS THE LIST, immediately and synchronously. It does not
// merely stop updating: a desktop still showing yesterday's todos after you
// untick the box is worse than one showing none, because you cannot tell by
// looking that it is stale. The one place a lie is expensive here is the one
// place the user cannot see jot.
//
// Turning it ON syncs at once and does not wait for the debounce -- the tick is
// a request, and a request that takes effect a second and a half later reads as
// a broken tick.
// ─────────────────────────────────────────────────────────────────────────────
void Shell::on_toggle_desktop() {  // handler: turn the desktop projection on/off
    m_prefs.desktop_tasks = !m_prefs.desktop_tasks;
    m_act_toggle_desktop->set_state(Glib::Variant<bool>::create(m_prefs.desktop_tasks));
    if (m_preferences) m_preferences->set_desktop_on(m_prefs.desktop_tasks);
    core::save_prefs(m_prefs_file, m_prefs);

    m_desktop_timer.disconnect();
    if (m_prefs.desktop_tasks) {
        run_desktop_sync(/*force=*/true);
    } else {
        // clear() may come back PENDING if the first connect is still in
        // flight. disconnect() knows that and DEFERS the drop rather than
        // cancelling it -- untick during a connect must still get the rows off
        // the desktop, or last session's todos sit there forever.
        const auto r = m_desktop.clear();
        m_desktop.disconnect();
        m_desktop_sig.clear();
        on_desktop_result(r);
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// on_toggle_notify -- due notifications on or off.
//
// Turning it OFF does not clear the announced set, and that is deliberate.
// Those keys are "things you have already been told about", not a projection of
// anything; wiping them would mean a user who turns notifications off for an
// afternoon gets re-told about every open deadline the moment they turn them
// back on. Off means quiet, not amnesia.
// ─────────────────────────────────────────────────────────────────────────────
void Shell::on_toggle_notify() {  // handler: turn due notifications on/off
    m_prefs.notify_due = !m_prefs.notify_due;
    m_act_toggle_notify->set_state(Glib::Variant<bool>::create(m_prefs.notify_due));
    if (m_preferences) m_preferences->set_notify_on(m_prefs.notify_due);
    core::save_prefs(m_prefs_file, m_prefs);

    start_notify_timer();
    show_notify_status();
    show_background_status();   // the residency line says what notify costs without it
    if (m_prefs.notify_due) check_due_notifications();
}

// ─────────────────────────────────────────────────────────────────────────────
// on_toggle_background -- does closing the window quit jot?
//
// The switch changes what the X DOES, which makes it the one preference in jot
// that can surprise someone who never read it. So the footer line under it says
// the consequence in words rather than restating the label, and Quit keeps
// working identically either way.
//
// Turning it OFF while the window is open is the only moment this can be
// reached from -- with no window there is no check box -- so there is no
// "release a hold on a process nobody can see" case to handle. The hold is
// applied and released in exactly one place, and this is one of its two callers.
// ─────────────────────────────────────────────────────────────────────────────
void Shell::on_toggle_background() {  // handler: stay running with no window, or don't
    m_prefs.background = !m_prefs.background;
    m_act_toggle_background->set_state(Glib::Variant<bool>::create(m_prefs.background));
    if (m_preferences) m_preferences->set_background_on(m_prefs.background);
    core::save_prefs(m_prefs_file, m_prefs);

    apply_background_hold();
    show_background_status();
    show_notify_status();

    if (auto lg = log::get(log::Area::Shell))
        lg->info("background residency {}", m_prefs.background ? "on" : "off");
}

// The manual verb. It FORCES past the fingerprint, because the one occasion you
// reach for "do it now" is when you suspect the desktop and jot disagree -- and
// a fingerprint says they agree by construction. An escape hatch that consults
// the thing you are trying to escape is not one.
void Shell::on_desktop_sync_now() {  // handler: rewrite the desktop list now
    if (!m_prefs.desktop_tasks) {
        show_desktop_status("Tick the box first \u2014 nothing is being written.");
        return;
    }
    m_desktop_timer.disconnect();
    run_desktop_sync(/*force=*/true);
}

// ─────────────────────────────────────────────────────────────────────────────
// on_goto_note -- a drawer link row was activated.
//
// REVEAL, not select. The target of a backlink is very often somewhere you are
// not looking: under a collapsed parent, in a branch you folded away last week.
// TreePane::select() is a no-op on a row that is not currently emitted, so a
// bare select would have made roughly half of all backlink clicks do nothing at
// all -- and do nothing SILENTLY, which is the worst version.
// ─────────────────────────────────────────────────────────────────────────────
void Shell::on_goto_note(const core::NodeId& id) {  // handler: drawer link -> tree
    if (id.empty() || !m_store->find(id)) return;
    m_tree->reveal(id);
    on_selection_changed(id);
}

// ─────────────────────────────────────────────────────────────────────────────
// on_copy_link -- `[Title](jot:<id>)` onto the clipboard.
//
// This is the answer to "I need to see the uuid" -- which was never the actual
// need. Nobody wants an id; they want a link, and handing over an id to
// transcribe by hand was asking the user to do the one part a machine is better
// at. The id stays folded away in the drawer's Identity disclosure for the
// genuine developer case (correlating with the log and notes/<uuid>.md).
// ─────────────────────────────────────────────────────────────────────────────
void Shell::on_copy_link(const core::NodeId& id) {  // handler: link -> clipboard
    const core::Node* n = id.empty() ? nullptr : m_store->find(id);
    if (!n) return;
    const std::string title = n->title.empty() ? std::string("Untitled") : n->title;
    const std::string link = "[" + title + "](" + core::kJotScheme + n->id + ")";
    get_clipboard()->set_text(link);
    if (auto lg = log::get(log::Area::Shell)) lg->info("copied link: {}", link);
}

// ─────────────────────────────────────────────────────────────────────────────
// Files in (s016b images; s018 any file). Copy first, reference second: by the
// time the note says `![..](attachments/x.png)` or `[..](attachments/x.pdf)`,
// the file is already on disk. The other order would
// leave a window in which the note points at nothing.
// ─────────────────────────────────────────────────────────────────────────────
void Shell::on_files_dropped(std::vector<std::string> paths, int offset, bool flip) {  // handler
    auto& store = ingest_store();
    const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
    // s019: the preference says copy or link; Shift on the drop (a MOVE) says
    // the other one. Decided once for the whole drop.
    const bool link = m_prefs.drop_links != flip;
    if (auto lg = log::get(log::Area::Io))
        lg->info("drop: {} ({}{})", link ? "link" : "copy",
                 m_prefs.drop_links ? "pref link" : "pref copy", flip ? ", flipped" : "");
    std::vector<std::pair<std::string, std::string>> added;
    std::vector<std::string> failed;
    for (const auto& p : paths) {
        std::string err;
        const std::string name = link ? core::link_file(store, p, now, err)
                                      : core::ingest_file(store, p, now, err);
        if (name.empty()) {
            failed.push_back(p + " (" + err + ")");
            continue;
        }
        if (auto lg = log::get(log::Area::Io))
            lg->info("enclosure: '{}' -> {}/{}", p, store.dir, name);
        added.emplace_back(name, core::image_label(p));
    }
    place_enclosures(added, offset);
    if (!failed.empty()) {
        std::string detail;
        for (const auto& f : failed) detail += f + "\n";
        report_problem(failed.size() == 1 ? "A file could not be enclosed"
                                          : "Some files could not be enclosed",
                       detail);
    }
}

void Shell::on_image_pasted(std::string png, int offset) {  // handler
    auto& store = ingest_store();
    const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
    std::string err;
    const std::string name =
        core::ingest_bytes(store, png, core::paste_filename(now), "clipboard", now, err);
    if (name.empty()) {
        report_problem("The pasted image could not be saved", err);
        return;
    }
    if (auto lg = log::get(log::Area::Io))
        lg->info("enclosure: pasted {} byte(s) -> {}/{}", png.size(), store.dir, name);
    place_enclosures({{name, "pasted image"}}, offset);
}

// ─────────────────────────────────────────────────────────────────────────────
// Enclosures out (s017). Every verb resolves the name through
// core::enclosure_path -- the one place a name becomes a path -- and every
// failure is said on screen, because each of these is something the user
// asked for and would otherwise watch do nothing.
//
// Open and Show in Files hand the file to the desktop (GtkFileLauncher, which
// goes through the OpenURI portal when there is one and gio otherwise). Copy
// Image puts a TEXTURE on the clipboard, so it pastes as a picture anywhere
// -- including back into jot, where it becomes a new enclosure. Save a Copy
// asks where, then core::copy_out writes it; the enclosure is never touched.
// ─────────────────────────────────────────────────────────────────────────────
void Shell::on_enclosure_action(std::string verb, std::string key) {  // handler
    const core::AttachStore* store = attach_store();
    const std::string path = store ? core::enclosure_path(*store, key) : std::string{};
    const bool linked = core::is_linked_key(key);
    // What a message calls it: the attachment name, or a linked file's own name.
    const std::string name = linked ? std::filesystem::path(path).filename().string() : key;

    // s019: Relink is the one verb for a file that is NOT there -- that is
    // what it is for -- so it goes before the presence check.
    if (verb == "relink") {
        if (!linked) return;   // a stale menu; embedded files are not relinked
        auto dialog = Gtk::FileDialog::create();
        dialog->set_title("Relink \u201c" + name + "\u201d");
        // Start where it used to be, if that folder is still there.
        const auto dir = std::filesystem::path(path).parent_path();
        std::error_code ec;
        if (std::filesystem::is_directory(dir, ec))
            dialog->set_initial_folder(Gio::File::create_for_path(dir.string()));
        dialog->open(*this, [this, dialog, key, name](Glib::RefPtr<Gio::AsyncResult>& r) {
            Glib::RefPtr<Gio::File> picked;
            try {
                picked = dialog->open_finish(r);
            } catch (const Glib::Error&) {
                return;   // cancelled
            }
            if (!picked || picked->get_path().empty()) return;
            std::string err;
            const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
            const std::string nk = core::relink(ingest_store(), key, picked->get_path(), now, err);
            if (nk.empty()) {
                report_problem("Could not relink " + name, err);
                return;
            }
            const int n = retarget_everywhere(key, nk);
            if (auto lg = log::get(log::Area::Io))
                lg->info("enclosure relinked: {} -> {} ({} reference(s))", key, nk, n);
        });
        return;
    }
    // s020: CONVERT -- change how this note carries the file.
    if (verb == "embed" || verb == "link") {
        if (!current_note_editable()) {
            report_problem(verb == "embed" ? "Could not embed " + name : "Could not link " + name,
                           "This note is protected, so its references can\u2019t be changed.");
            return;
        }
    }
    if (verb == "embed") {
        if (!linked) return;   // a stale menu
        std::string err;
        const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
        const std::string en = core::embed_copy(ingest_store(), key, now, err);
        if (en.empty()) {
            report_problem("Could not embed a copy of " + name, err);
            return;
        }
        const int n = retarget_current(key, en);
        if (auto lg = log::get(log::Area::Io))
            lg->info("enclosure embedded: {} -> {}/{} ({} reference(s))", key, ingest_store().dir,
                     en, n);
        return;
    }
    if (verb == "link") {
        if (linked) return;   // a stale menu
        const std::string original = store ? core::original_of(*store, key) : std::string{};
        if (original.empty()) {
            report_problem("Could not link " + name, "jot does not know where this file came from.");
            return;
        }
        std::error_code ec;
        if (std::filesystem::is_regular_file(original, ec)) {
            convert_to_link(key, original);
            return;
        }
        // The original moved or went: choose it, starting where it used to be
        // -- Relink's dialog, for the same reason.
        auto dialog = Gtk::FileDialog::create();
        dialog->set_title("Link \u201c" + name + "\u201d to\u2026");
        const auto dir = std::filesystem::path(original).parent_path();
        if (std::filesystem::is_directory(dir, ec))
            dialog->set_initial_folder(Gio::File::create_for_path(dir.string()));
        const core::NodeId note = m_editor->current();
        dialog->open(*this, [this, dialog, key, note](Glib::RefPtr<Gio::AsyncResult>& r) {
            Glib::RefPtr<Gio::File> picked;
            try {
                picked = dialog->open_finish(r);
            } catch (const Glib::Error&) {
                return;   // cancelled
            }
            // The choice was for THAT note; if another is on screen now, the
            // edit would land somewhere nobody asked for.
            if (m_editor->current() != note) return;
            if (picked && !picked->get_path().empty()) convert_to_link(key, picked->get_path());
        });
        return;
    }
    if (verb == "accept") {
        std::string err;
        if (!linked || !core::accept_change(ingest_store(), key, err)) {
            report_problem("Could not accept the change to " + name, err);
            return;
        }
        if (m_project) m_project->enclosures_changed();
        if (auto lg = log::get(log::Area::Io)) lg->info("enclosure change accepted: {}", key);
        queue_drawer_refresh();
        return;
    }

    if (path.empty() || !std::filesystem::is_regular_file(path)) {
        report_problem("That file is not there",
                       linked ? path + " is not there any more. Relink it from the row\u2019s menu."
                              : name + " is not in the attachments folder.");
        return;
    }
    auto file = Gio::File::create_for_path(path);
    if (auto lg = log::get(log::Area::Io)) lg->info("enclosure {}: {}", verb, path);

    if (verb == "open" || verb == "reveal") {
        auto launcher = Gtk::FileLauncher::create(file);
        const bool open = (verb == "open");
        auto done = [this, launcher, open, name](Glib::RefPtr<Gio::AsyncResult>& r) {
            try {
                if (open) launcher->launch_finish(r);
                else      launcher->open_containing_folder_finish(r);
            } catch (const Glib::Error& e) {
                // Dismissing the app chooser is not a failure worth a dialog.
                if (e.matches(GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED)) return;
                report_problem(open ? "Could not open " + name : "Could not show " + name,
                               e.what());
            }
        };
        if (open) launcher->launch(*this, done);
        else      launcher->open_containing_folder(*this, done);
        return;
    }

    if (verb == "copy") {
        // The menu offers Copy Image only on an image row; this is the guard
        // for a stale menu or a hand-fired action, not the usual road.
        if (!core::is_image_filename(name)) {
            report_problem("Could not copy " + name, "Copy Image is for pictures; use Save a Copy.");
            return;
        }
        try {
            auto tex = Gdk::Texture::create_from_file(file);
            get_clipboard()->set_texture(tex);
        } catch (const Glib::Error& e) {
            report_problem("Could not copy " + name, e.what());
        }
        return;
    }

    if (verb == "save") {
        auto dialog = Gtk::FileDialog::create();
        dialog->set_title("Save a Copy");
        dialog->set_initial_name(name);
        dialog->save(*this, [this, dialog, key, name](Glib::RefPtr<Gio::AsyncResult>& r) {
            Glib::RefPtr<Gio::File> dest;
            try {
                dest = dialog->save_finish(r);
            } catch (const Glib::Error&) {
                return;   // cancelled
            }
            if (!dest || dest->get_path().empty()) return;
            // Re-resolved here, not captured: the store may have been swapped
            // while the dialog was open (Save As), and the name is what the
            // user chose, not the path it had a minute ago.
            const core::AttachStore* now = attach_store();
            std::string err;
            if (!now || !core::copy_out(*now, key, dest->get_path(), err)) {
                report_problem("Could not save a copy of " + name, err);
                return;
            }
            if (auto lg = log::get(log::Area::Io))
                lg->info("enclosure saved: {} -> {}", name, dest->get_path());
        });
        return;
    }
}

// Link Instead's second half (s020): record the link, point this note at it.
// The embedded copy stays in attachments/ -- nothing in the store is deleted,
// and another note may still carry it.
void Shell::convert_to_link(const std::string& name, const std::string& abs_path) {  // helper
    if (!current_note_editable()) return;   // the note changed under an open dialog
    std::string err;
    const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
    const std::string lk = core::link_instead(ingest_store(), name, abs_path, now, err);
    if (lk.empty()) {
        report_problem("Could not link " + name, err);
        return;
    }
    const int n = retarget_current(name, lk);
    if (auto lg = log::get(log::Area::Io))
        lg->info("enclosure linked instead: {} -> {} ({} reference(s))", name, lk, n);
}

// ─────────────────────────────────────────────────────────────────────────────
// Import (s021b). Two roads -- this dialog and a drop on the tree -- and one
// helper, so they cannot disagree about what a file becomes. core::Import
// reads it, titles it and points its pictures home; this makes the notes.
// ─────────────────────────────────────────────────────────────────────────────
void Shell::on_import_markdown() {  // handler
    auto dialog = Gtk::FileDialog::create();
    dialog->set_title("Import Markdown");
    auto filters = Gio::ListStore<Gtk::FileFilter>::create();
    auto md = Gtk::FileFilter::create();
    md->set_name("Markdown and text");
    for (const char* g : {"*.md", "*.MD", "*.markdown", "*.txt"}) md->add_pattern(g);
    filters->append(md);
    auto all = Gtk::FileFilter::create();
    all->set_name("All files");
    all->add_pattern("*");
    filters->append(all);
    dialog->set_filters(filters);
    dialog->open_multiple(*this, [this, dialog](Glib::RefPtr<Gio::AsyncResult>& r) {
        std::vector<Glib::RefPtr<Gio::File>> picked;
        try {
            picked = dialog->open_multiple_finish(r);
        } catch (const Glib::Error&) {
            return;   // cancelled
        }
        std::vector<std::string> paths;
        for (const auto& f : picked)
            if (f && !f->get_path().empty()) paths.push_back(f->get_path());
        import_files(paths, "");   // top level, like New note
    });
}

// ─────────────────────────────────────────────────────────────────────────────
// s071d -- Export. Scott: "top levels are files and included notes and tasks
// are inside. Think of an outline of the object." core/Export writes every
// byte; this picks the notes and the folder, then shows what was made.
// ─────────────────────────────────────────────────────────────────────────────
void Shell::on_export_notes(ExportAs as) {  // handler: the selected notes, each its own outline file
    if (!m_store) return;
    std::vector<core::NodeId> sel = m_tree->selection();
    if (sel.empty() && m_editor && !m_editor->current().empty()) sel.push_back(m_editor->current());
    const auto roots = core::export_roots(*m_store, sel);
    if (roots.empty()) return;
    // s077: what the format is called, and its file ending.
    const char* what = as == ExportAs::Pdf ? " as PDF" : as == ExportAs::Text ? " as Text"
                     : as == ExportAs::Odt ? " as ODT" : "";
    const char* ext = as == ExportAs::Pdf ? ".pdf" : as == ExportAs::Text ? ".txt"
                    : as == ExportAs::Odt ? ".odt" : ".md";
    auto dialog = Gtk::FileDialog::create();
    if (roots.size() == 1) {
        // One note: a Save dialog, its title as the starting name -- yours to
        // change (Scott: "allow a new name and not always use its title").
        const core::Node* n = m_store->find(roots.front());
        dialog->set_title(std::string("Export the Note") + what);
        std::string initial = core::export_file_name(n ? n->title : std::string{});
        initial = initial.substr(0, initial.size() - 3) + ext;   // s076
        dialog->set_initial_name(initial);
        dialog->save(*this, [this, dialog, roots, as](Glib::RefPtr<Gio::AsyncResult>& r) {
            Glib::RefPtr<Gio::File> file;
            try { file = dialog->save_finish(r); } catch (const Glib::Error&) { return; }
            if (!file || file->get_path().empty()) return;
            const std::filesystem::path p(file->get_path());
            export_into(roots, p.parent_path().string(), {p.filename().string()}, as);
        });
        return;
    }
    // Several: a folder, each file named for its note ("Name 2.md" if taken).
    dialog->set_title("Export " + std::to_string(roots.size()) + " Notes" + what + " To");
    dialog->select_folder(*this, [this, dialog, roots, as](Glib::RefPtr<Gio::AsyncResult>& r) {
        Glib::RefPtr<Gio::File> dir;
        try { dir = dialog->select_folder_finish(r); } catch (const Glib::Error&) { return; }
        if (dir && !dir->get_path().empty()) export_into(roots, dir->get_path(), {}, as);
    });
}

void Shell::on_export_all(ExportAs as) {  // handler: every top-level note, into a new folder you name
    if (!m_store) return;
    const auto roots = m_store->children("");
    if (roots.empty()) return;
    const std::string stem = m_project ? core::jots_display_name(m_project->dir()) : std::string("jot");
    const char* kind = as == ExportAs::Pdf ? " pdf " : as == ExportAs::Text ? " text "
                     : as == ExportAs::Odt ? " odt " : " export ";
    std::string initial = core::export_file_name(stem + kind +
                                                 Glib::DateTime::create_now_local().format("%Y-%m-%d").raw());
    initial.resize(initial.size() - 3);   // a folder, not a .md
    auto dialog = Gtk::FileDialog::create();
    dialog->set_title("Export All -- Name the New Folder");
    dialog->set_initial_name(initial);
    dialog->save(*this, [this, dialog, roots, as](Glib::RefPtr<Gio::AsyncResult>& r) {
        Glib::RefPtr<Gio::File> file;
        try { file = dialog->save_finish(r); } catch (const Glib::Error&) { return; }
        if (!file || file->get_path().empty()) return;
        std::filesystem::path dest(file->get_path());
        std::error_code ec;
        // A folder that is already there and has things in it is never mixed
        // into: the next free name beside it.
        if (std::filesystem::exists(dest, ec) && !std::filesystem::is_empty(dest, ec))
            dest = dest.parent_path() / core::export_free_name(dest.parent_path().string(),
                                                               dest.filename().string());
        export_into(roots, dest.string(), {}, as);
    });
}

void Shell::export_into(const std::vector<core::NodeId>& roots, const std::string& dest,
                        const std::vector<std::string>& names, ExportAs as) {  // helper
    if (m_editor) lift_typed_tags(m_editor->current());   // what is on screen, as it will be kept
    const core::AttachStore* store = attach_store();
    const auto now = static_cast<std::int64_t>(std::time(nullptr));
    core::ExportResult r;
    if (as != ExportAs::Markdown) {
        // s076 PDF, s077 Text and ODT: each root its own file, built from the
        // page blocks -- pictures inside (or named), so nothing goes beside.
        const char* ext = as == ExportAs::Pdf ? ".pdf" : as == ExportAs::Text ? ".txt" : ".odt";
        std::error_code ec;
        std::filesystem::create_directories(dest, ec);
        if (ec) r.problems.push_back("cannot make " + dest + " (" + ec.message() + ")");
        else {
            const std::string attach = store ? store->dir : std::string{};
            const core::ExportPlan plan = core::export_plan(*m_store, roots, dest, ext, names);
            for (const auto& [id, name] : plan.files) {
                const core::Node* n = m_store->find(id);
                const std::string title = n && !n->title.empty() ? n->title : std::string("Untitled");
                const auto blocks = core::paper_blocks(core::export_outline(*m_store, id, {}, now, true));
                const std::string path = (std::filesystem::path(dest) / name).string();
                std::string err;
                bool ok = false;
                if (as == ExportAs::Pdf) {
                    Paper paper(blocks, title, attach);
                    ok = paper_write_pdf(paper, path, title, err);
                } else {
                    std::string bytes;
                    if (as == ExportAs::Text) bytes = core::paper_text(blocks);
                    else {
                        core::OdtPage page;
                        paper_default_size(page.width_pt, page.height_pt);
                        const core::ImageSize size = [](const std::string& p, int& w, int& h) {
                            if (core::is_data_uri(p)) {          // s078b: stored in the text
                                auto pb = pixbuf_from_data_uri(p);
                                if (!pb) return false;
                                w = pb->get_width();
                                h = pb->get_height();
                                return true;
                            }
                            return gdk_pixbuf_get_file_info(p.c_str(), &w, &h) != nullptr;
                        };
                        core::OdtResult od = core::odt_document(blocks, title, attach, size, page, now);
                        for (auto& pr : od.problems) r.problems.push_back(name + ": " + pr);
                        bytes = std::move(od.bytes);
                    }
                    std::ofstream f(path, std::ios::binary | std::ios::trunc);
                    ok = f && (f << bytes) && (f.flush(), bool(f));
                    if (!ok) err = "could not write the file";
                }
                if (!ok) {
                    r.problems.push_back("cannot write " + name + " (" + err + ")");
                    continue;
                }
                r.files.push_back(name);
            }
        }
    } else {
        r = core::export_to(*m_store, roots, dest, store ? store->dir : std::string{}, now, names);
    }
    if (auto lg = log::get(log::Area::Io))
        lg->info("export ({}): {} file(s), {} note(s), {} attachment(s) -> '{}'{}",
                 as == ExportAs::Pdf ? "pdf" : as == ExportAs::Text ? "text" : as == ExportAs::Odt ? "odt" : "md",
                 r.files.size(), r.notes, r.attachments, dest,
                 r.problems.empty() ? "" : fmt::format(" -- {} problem(s)", r.problems.size()));
    if (!r.problems.empty()) {
        std::string detail;
        for (const auto& p : r.problems) detail += p + "\n";
        report_problem(r.files.empty() ? "Nothing was exported" : "Some of the export did not go", detail);
    }
    if (r.files.empty()) return;
    // Show it: the folder in Files, the way Gather does (s051).
    auto launcher = Gtk::FileLauncher::create(Gio::File::create_for_path(dest));
    launcher->launch(*this, [launcher](Glib::RefPtr<Gio::AsyncResult>& res) {
        try { launcher->launch_finish(res); } catch (const Glib::Error&) {}
    });
}

// ─────────────────────────────────────────────────────────────────────────────
// s076 -- Print. Scott: "print only the open note". The open note as its
// outline (the notes and todos under it inside it, as Export writes it),
// laid out by Paper -- the same pages Export as PDF makes. GNOME's dialog
// picks the printer and also offers Print to File.
// ─────────────────────────────────────────────────────────────────────────────
void Shell::on_print() {  // handler: Ctrl+P
    if (!m_store || !m_editor || m_print_op) return;
    const core::NodeId id = m_editor->current();
    const core::Node* n = id.empty() ? nullptr : m_store->find(id);
    if (!n) return;
    lift_typed_tags(id);
    const auto now = static_cast<std::int64_t>(std::time(nullptr));
    const core::AttachStore* store = attach_store();
    const std::string title = n->title.empty() ? std::string("Untitled") : n->title;
    auto paper = std::make_shared<Paper>(core::paper_blocks(core::export_outline(*m_store, id, {}, now, true)),
                                         title, store ? store->dir : std::string{});

    auto op = Gtk::PrintOperation::create();
    op->set_job_name(title);
    op->set_unit(Gtk::Unit::POINTS);
    op->set_allow_async(true);
    op->set_embed_page_setup(true);
    auto settings = m_print_settings ? m_print_settings->copy() : Gtk::PrintSettings::create();
    // Print to File starts with the note's name, not "output".
    std::string base = core::export_file_name(title);
    settings->set(GTK_PRINT_SETTINGS_OUTPUT_BASENAME, base.substr(0, base.size() - 3));
    op->set_print_settings(settings);
    if (m_page_setup) op->set_default_page_setup(m_page_setup);
    Gtk::PrintOperation* raw = op.get();
    op->signal_begin_print().connect([paper, raw](const Glib::RefPtr<Gtk::PrintContext>& ctx) {
        paper->paginate(ctx->get_cairo_context(), ctx->get_width(), ctx->get_height(), 36);
        raw->set_n_pages(std::max(1, paper->pages()));
        if (auto lg = log::get(log::Area::Io))
            lg->info("print: {:.0f} x {:.0f} pt, {} page(s)", ctx->get_width(), ctx->get_height(), paper->pages());
    });
    op->signal_draw_page().connect([paper](const Glib::RefPtr<Gtk::PrintContext>& ctx, int nr) {
        paper->draw_page(ctx->get_cairo_context(), nr);
    });
    op->signal_done().connect([this, raw](Gtk::PrintOperation::Result res) {
        if (res == Gtk::PrintOperation::Result::APPLY) m_print_settings = raw->get_print_settings();
        if (res == Gtk::PrintOperation::Result::ERROR) report_problem("The note did not print", "");
        // Let go on idle, not inside the operation's own signal.
        Glib::signal_idle().connect_once([this]() { m_print_op.reset(); });
    });
    m_print_op = op;
    try {
        op->run(Gtk::PrintOperation::Action::PRINT_DIALOG, *this);   // "done" lets it go, either way
    } catch (const Glib::Error& e) {
        report_problem("The note did not print", e.what());
        m_print_op.reset();
    }
}

void Shell::on_import_folder() {  // handler
    auto dialog = Gtk::FileDialog::create();
    dialog->set_title("Import Markdown Folder");
    dialog->select_folder(*this, [this, dialog](Glib::RefPtr<Gio::AsyncResult>& r) {
        Glib::RefPtr<Gio::File> dir;
        try {
            dir = dialog->select_folder_finish(r);
        } catch (const Glib::Error&) {
            return;   // cancelled
        }
        if (dir && !dir->get_path().empty()) import_files({dir->get_path()}, "");
    });
}

// One file -> one note under `parent`. Empty id (and a line in `failed`) if not.
core::NodeId Shell::import_file(const std::string& p, const core::NodeId& parent,
                                std::vector<std::string>& failed) {  // helper
    const std::string name = std::filesystem::path(p).filename().string();
    if (!core::is_markdown_filename(p)) {
        failed.push_back(name + " (not markdown -- drop it on a note to attach it)");
        return {};
    }
    core::ImportedNote n;
    std::string err;
    if (!core::import_markdown(p, n, err)) {
        failed.push_back(name + " (" + err + ")");
        return {};
    }
    const core::NodeId id = m_undo.create(parent, n.title);
    if (id.empty()) {
        failed.push_back(name + " (the note could not be made here)");
        return {};
    }
    m_undo.set_body(id, n.body);
    // s062: the file's own tags, then any #word in its text, onto the list.
    if (!n.tags.empty()) m_undo.set_tags(id, n.tags);
    core::lift_note_tags(m_undo, id);
    if (auto lg = log::get(log::Area::Io))
        lg->info("imported '{}' -> {} '{}' ({} byte(s), {} picture(s) linked)", p, id, n.title,
                 n.body.size(), n.pictures);
    return id;
}

// A plan -> notes, depth first, in the plan's order. A folder is a parent note
// with an empty body, named after the folder. Returns the item's own note.
core::NodeId Shell::import_item(const core::ImportItem& item, const core::NodeId& parent,
                                std::vector<std::string>& failed, int& made) {  // helper
    if (!item.folder) {
        const core::NodeId id = import_file(item.path, parent, failed);
        if (!id.empty()) ++made;
        return id;
    }
    const core::NodeId id = m_undo.create(parent, item.title);
    if (id.empty()) {
        failed.push_back(item.title + "/ (the note could not be made here)");
        return {};
    }
    for (const auto& c : item.children) import_item(c, id, failed, made);
    return id;
}

// Every road in ends here (s021b, s021c): the Files dialog, the Folder dialog,
// and a drop on the tree -- which may hold files AND folders at once.
void Shell::import_files(const std::vector<std::string>& paths, const core::NodeId& parent) {  // helper
    if (paths.empty() || !m_store) return;
    std::vector<std::string> failed;
    core::NodeId last;
    int made = 0;
    {
    core::Gesture step(m_undo, paths.size() == 1 ? "Import" : "Import " + std::to_string(paths.size()));   // s046b: one Ctrl+Z
    for (const auto& p : paths) {
        std::error_code ec;
        if (std::filesystem::is_directory(p, ec)) {
            core::ImportItem plan;
            bool truncated = false;
            if (!core::plan_folder_import(p, plan, 2000, &truncated)) {
                failed.push_back(std::filesystem::path(p).filename().string() +
                                 "/ (no markdown files in it)");
                continue;
            }
            const int before = made;
            const core::NodeId id = import_item(plan, parent, failed, made);
            if (!id.empty()) last = id;
            if (truncated)
                failed.push_back(plan.title + "/ (stopped at 2000 files -- import the rest "
                                 "folder by folder)");
            if (auto lg = log::get(log::Area::Io))
                lg->info("imported folder '{}' -> {} ({} note(s))", p, id, made - before);
            continue;
        }
        const core::NodeId id = import_file(p, parent, failed);
        if (!id.empty()) { last = id; ++made; }
    }
    }   // s046b: the import's step closes here
    // The last thing imported is what you are looking at -- for a folder, its
    // parent note, so the whole import is on screen under it.
    if (!last.empty()) on_goto_note(last);
    if (!failed.empty()) {
        std::string detail;
        for (const auto& f : failed) detail += f + "\n";
        report_problem(failed.size() == 1 ? "Something was not imported"
                                          : "Some things were not imported",
                       detail);
    }
}

}  // namespace jot

namespace jot {

// ─────────────────────────────────────────────────────────────────────────────
// s045 -- the navigator's undo, and the outliner verbs.
//
// Scott: "easier ways to build up and take down, with undo, in the navigator".
// Each verb is a model call wrapped in undoable(), so Ctrl+Z (in the tree) or
// Edit › Undo puts it back -- a delete with its whole subtree and text, under
// the same ids. The keys are the outliner's: Enter for a sibling, Tab /
// Shift+Tab to indent / outdent, Alt+Up / Alt+Down to reorder; the tree binds
// them while IT has focus, so none of them is taken from the note body.
// ─────────────────────────────────────────────────────────────────────────────

// s046b. The editor writes its body into the model but never reads it back
// on a Body change (every keystroke would reload it). An undo that changed
// the text of the note on screen -- a tag added in Note details, an import
// undone -- has to put that text in front of you, or the next keystroke
// would write the old text back over the undo.
void Shell::sync_editor_body() {  // helper
    const core::NodeId cur = m_editor ? m_editor->current() : core::NodeId{};
    const core::Node* n = cur.empty() || !m_store ? nullptr : m_store->find(cur);
    if (n && n->body != m_editor->body_text()) m_editor->refresh();
}

void Shell::on_undo_nav() {  // handler: undo the last navigator step
    if (!m_store) return;
    const std::string what = m_journal.undo(*m_store);
    if (what.empty()) return;
    sync_editor_body();   // s046b: a step may have changed the text on screen
    const core::NodeId f = m_journal.last_focus();
    if (!f.empty() && m_store->find(f)) {
        // s049: a group set together comes back selected together.
        m_tree->select_many(m_journal.last_selection(), f);
        on_selection_changed(m_tree->selected());
    }
    if (auto lg = log::get(log::Area::Shell)) lg->info("undo: {}", what);
    update_undo_actions();
    keys_to_tree(!f.empty() && m_store->find(f) ? f : core::NodeId{});   // s046: the next Ctrl+Z is the outline's too
}

void Shell::on_redo_nav() {  // handler: redo the last undone step
    if (!m_store) return;
    const std::string what = m_journal.redo(*m_store);
    if (what.empty()) return;
    sync_editor_body();   // s046b: a step may have changed the text on screen
    const core::NodeId f = m_journal.last_focus();
    if (!f.empty() && m_store->find(f)) {
        // s049: a group set together comes back selected together.
        m_tree->select_many(m_journal.last_selection(), f);
        on_selection_changed(m_tree->selected());
    }
    if (auto lg = log::get(log::Area::Shell)) lg->info("redo: {}", what);
    update_undo_actions();
    keys_to_tree(!f.empty() && m_store->find(f) ? f : core::NodeId{});   // s046
}

// Enter: a new note right after the selection, same parent, already in rename
// -- type its name, Enter, and Enter again for the next. With nothing
// selected it is a new top-level note.
void Shell::on_new_sibling() {  // handler: Enter in the tree
    const core::NodeId sel = m_tree->selected();
    const core::Node* n = sel.empty() ? nullptr : m_store->find(sel);
    const core::NodeId parent = n ? n->parent_id : core::NodeId{};
    int at = -1;
    if (n) {
        const auto sibs = m_store->children(parent);
        at = static_cast<int>(std::find(sibs.begin(), sibs.end(), sel) - sibs.begin()) + 1;
    }
    core::NodeId id;
    undoable("New note", {}, false, [&] {
        id = m_undo.create(parent, "");
        if (!id.empty() && at >= 0) m_undo.move(id, parent, at);
        return std::vector<core::NodeId>{id};
    });
    if (id.empty()) return;
    on_left_view("notes");
    m_tree->select(id);
    on_selection_changed(id);
    // AFTER the tree rebuild the create queued (an idle of its own): a rename
    // opened now would be torn down by that rebuild -- its entry loses focus,
    // which ends the rename -- and the name typed next would go nowhere.
    Glib::signal_idle().connect_once([this, id]() {
        if (!m_store || !m_store->find(id)) return;
        m_tree->select(id);
        m_tree->begin_rename(id);
    }, Glib::PRIORITY_LOW);
}

// Tab: under the note just above it, as its last child.
void Shell::on_indent() {  // handler: Tab in the tree
    const core::NodeId id = m_tree->selected();
    const core::Node* n = id.empty() ? nullptr : m_store->find(id);
    if (!n) return;
    const auto sibs = m_store->children(n->parent_id);
    const auto it = std::find(sibs.begin(), sibs.end(), id);
    if (it == sibs.begin() || it == sibs.end()) return;   // nothing above to go under
    const core::NodeId above = *(it - 1);
    if (!core::can_move(*m_store, id, above, nullptr)) return;
    undoable("Indent", {id}, true, [&] { m_undo.move(id, above, -1); return std::vector<core::NodeId>{}; });
    m_tree->focus_row(id);
}

// Shift+Tab: out of its parent, to just after it.
void Shell::on_outdent() {  // handler: Shift+Tab in the tree
    const core::NodeId id = m_tree->selected();
    const core::Node* n = id.empty() ? nullptr : m_store->find(id);
    if (!n || n->parent_id.empty()) return;               // already top level
    const core::Node* p = m_store->find(n->parent_id);
    if (!p) return;
    const auto sibs = m_store->children(p->parent_id);
    const int at = static_cast<int>(std::find(sibs.begin(), sibs.end(), p->id) - sibs.begin()) + 1;
    if (!core::can_move(*m_store, id, p->parent_id, nullptr)) return;
    undoable("Outdent", {id}, true, [&] { m_undo.move(id, p->parent_id, at); return std::vector<core::NodeId>{}; });
    m_tree->focus_row(id);
}

void Shell::on_move_up() {  // handler: Alt+Up in the tree
    const core::NodeId id = m_tree->selected();
    const core::Node* n = id.empty() ? nullptr : m_store->find(id);
    if (!n) return;
    const auto sibs = m_store->children(n->parent_id);
    const int i = static_cast<int>(std::find(sibs.begin(), sibs.end(), id) - sibs.begin());
    if (i <= 0) return;
    undoable("Move up", {id}, false, [&] { m_undo.move(id, n->parent_id, i - 1); return std::vector<core::NodeId>{}; });
    m_tree->focus_row(id);
}

void Shell::on_move_down() {  // handler: Alt+Down in the tree
    const core::NodeId id = m_tree->selected();
    const core::Node* n = id.empty() ? nullptr : m_store->find(id);
    if (!n) return;
    const auto sibs = m_store->children(n->parent_id);
    const int i = static_cast<int>(std::find(sibs.begin(), sibs.end(), id) - sibs.begin());
    if (i < 0 || i + 1 >= static_cast<int>(sibs.size())) return;
    // move() counts the index before taking the node out: one past the next.
    undoable("Move down", {id}, false, [&] { m_undo.move(id, n->parent_id, i + 2); return std::vector<core::NodeId>{}; });
    m_tree->focus_row(id);
}

}  // namespace jot
