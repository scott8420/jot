#include "Menus.hpp"

namespace jot::menus {

Glib::RefPtr<Gio::Menu> note_menu(bool with_view) {
    auto menu = Gio::Menu::create();

    auto make = Gio::Menu::create();
    make->append("New note", "win.new-note");
    make->append("New child note", "win.new-child");
    make->append("Import Markdown Files\u2026", "win.import-md");            // s021b
    make->append("Import Markdown Folder\u2026", "win.import-md-folder");    // s021c
    // s076: one Export, the format inside it -- markdown first, as before.
    auto exp = Gio::Menu::create();
    exp->append("Markdown\u2026", "win.export-notes");                          // s071d
    exp->append("PDF\u2026", "win.export-pdf");                                 // s076
    exp->append("Text\u2026", "win.export-text");                               // s077
    exp->append("ODT (LibreOffice)\u2026", "win.export-odt");                   // s077
    make->append_submenu("Export", exp);
    make->append("Print\u2026", "win.print");                                   // s076
    menu->append_section(make);

    // A todo IS a note (D2), so its three states are note verbs and live here,
    // not in a menu of their own.
    auto todo = Gio::Menu::create();
    todo->append("Todo", "win.toggle-todo");
    todo->append("Done", "win.toggle-done");
    todo->append("Flagged", "win.toggle-flag");
    todo->append("In Inbox", "win.toggle-inbox");   // s028
    // s031. Where a project stands. A submenu, not four more rows here: most
    // notes are not projects, and the menu should not shout at every one.
    auto project = Gio::Menu::create();
    project->append("Active", "win.project-state::active");
    project->append("On Hold", "win.project-state::on-hold");
    project->append("Completed", "win.project-state::completed");
    project->append("Dropped", "win.project-state::dropped");
    // s037. Its own section: a verb about the project, not a fifth state.
    auto look = Gio::Menu::create();
    look->append("Mark Reviewed", "win.mark-reviewed");
    // s037b. Said on purpose, first in the submenu: is this a project at all.
    auto is = Gio::Menu::create();
    is->append("Is a Project", "win.toggle-project");
    project->prepend_section(is);
    project->append_section(look);
    todo->append_submenu("Project", project);
    menu->append_section(todo);

    // s045: building up and taking down -- the outliner verbs. The keys
    // (Enter, Tab, Shift+Tab, Alt+Up / Down) work in the tree; this is where
    // they can be found.
    auto arrange = Gio::Menu::create();
    arrange->append("New Note Below", "win.new-sibling");
    arrange->append("Indent", "win.indent");
    arrange->append("Outdent", "win.outdent");
    arrange->append("Move Up", "win.move-up");
    arrange->append("Move Down", "win.move-down");
    menu->append_section(arrange);

    // s053c (Scott): how this note looks -- the view, and its text size.
    if (with_view) {
    auto view = Gio::Menu::create();
    auto mode = Gio::Menu::create();
    mode->append("Reading view", "win.toggle-reading");
    mode->append("Live preview", "win.toggle-live");
    view->append_section(mode);
    view->append_section(zoom_menu());
    auto viewsec = Gio::Menu::create();
    viewsec->append_submenu("View", view);
    menu->append_section(viewsec);
    }

    auto name = Gio::Menu::create();
    name->append("Rename", "win.rename-note");
    name->append("Move to\u2026", "win.move-to");   // s029
    name->append("Copy link", "win.copy-link");
    menu->append_section(name);

    // Last and together: the two that change what else you are allowed to do.
    auto guard = Gio::Menu::create();
    guard->append("Protected", "win.toggle-protect");
    guard->append("Delete", "win.delete-note");
    menu->append_section(guard);

    return menu;
}

Glib::RefPtr<Gio::Menu> zoom_menu() {
    auto z = Gio::Menu::create();
    z->append("Zoom In", "win.zoom-in");
    z->append("Zoom Out", "win.zoom-out");
    z->append("Actual Size", "win.zoom-reset");
    return z;
}

}  // namespace jot::menus
