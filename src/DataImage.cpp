#include "DataImage.hpp"
#include "core/DataUri.hpp"
#include "Log.hpp"

#include <gdkmm/pixbufloader.h>

namespace jot {

Glib::RefPtr<Gdk::Pixbuf> pixbuf_from_data_uri(const std::string& target) {
    core::DataUri d;
    if (!core::decode_data_uri(target, d)) return {};

    // By the declared type first; a URI that lies about its type, or carries
    // none, gets the loader that sniffs the bytes.
    auto load = [&d](bool by_type) -> Glib::RefPtr<Gdk::Pixbuf> {
        try {
            auto loader = by_type ? Gdk::PixbufLoader::create(d.mime, true) : Gdk::PixbufLoader::create();
            loader->write(reinterpret_cast<const guint8*>(d.bytes.data()), d.bytes.size());
            loader->close();
            return loader->get_pixbuf();
        } catch (const Glib::Error& e) {
            if (auto lg = log::get(log::Area::Io))
                lg->debug("datauri: {} loader: {}", by_type ? d.mime : std::string("sniffing"), e.what());
            return {};
        }
    };
    Glib::RefPtr<Gdk::Pixbuf> pb;
    if (!d.mime.empty()) pb = load(true);
    if (!pb) pb = load(false);
    if (!pb) {
        if (auto lg = log::get(log::Area::Io))
            lg->info("datauri: a {} picture ({} bytes) could not be read", d.mime.empty() ? "untyped" : d.mime,
                     d.bytes.size());
    }
    return pb;
}

}  // namespace jot
