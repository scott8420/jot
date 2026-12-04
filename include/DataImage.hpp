#pragma once
#include <gdkmm/pixbuf.h>
#include <string>

// s078b: a data: URI picture (core/DataUri) through gdk-pixbuf's loaders --
// the same loaders a file goes through, so PNG, JPEG, GIF and (where librsvg's
// loader is installed, as it is on GNOME) SVG all draw. One place, three users:
// the editor (Live and Reading), print / PDF, and the ODT export's sizing.
namespace jot {

// Null when the target is not a data URI or no loader can read it.
Glib::RefPtr<Gdk::Pixbuf> pixbuf_from_data_uri(const std::string& target);

}  // namespace jot
