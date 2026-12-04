#include "Paper.hpp"
#include "core/DataUri.hpp"   // s078b
#include "DataImage.hpp"       // s078b

#include <cairo-pdf.h>
#include <cairomm/surface.h>
#include <gtkmm/papersize.h>
#include <pango/pangocairo.h>

#include <algorithm>
#include <cmath>

// Paper.cpp -- see the header. Every number here is points.

namespace jot {

namespace {

using K = core::PaperBlock::Kind;

constexpr double kStep = 18;        // one level of nesting
constexpr double kGap = 7;          // a blank line
constexpr double kFooter = 20;      // room kept at the foot for the page line
constexpr const char* kBody = "Sans 10.5";
constexpr const char* kMono = "Monospace 9";

double heading_size(int level) {
    static const double s[6] = {20, 15.5, 13, 11.5, 10.5, 10.5};
    return s[std::clamp(level, 1, 6) - 1];
}

// Pixbuf (RGBA, straight alpha) -> Cairo ARGB32 (premultiplied), so the page
// needs nothing from GDK's own drawing helpers.
Cairo::RefPtr<Cairo::ImageSurface> surface_of(const Glib::RefPtr<Gdk::Pixbuf>& pb) {
    const int w = pb->get_width(), h = pb->get_height();
    auto surf = Cairo::ImageSurface::create(Cairo::Surface::Format::ARGB32, w, h);
    surf->flush();
    const int n = pb->get_n_channels();
    const int sstride = pb->get_rowstride();
    const guint8* src = pb->get_pixels();
    unsigned char* dst = surf->get_data();
    const int dstride = surf->get_stride();
    for (int y = 0; y < h; ++y) {
        const guint8* s = src + y * sstride;
        auto* d = reinterpret_cast<std::uint32_t*>(dst + y * dstride);
        for (int x = 0; x < w; ++x, s += n) {
            const unsigned a = (n == 4) ? s[3] : 255;
            const unsigned r = s[0] * a / 255, g = s[1] * a / 255, b = s[2] * a / 255;
            d[x] = (a << 24) | (r << 16) | (g << 8) | b;
        }
    }
    surf->mark_dirty();
    return surf;
}

bool markup_ok(const std::string& m) {
    return pango_parse_markup(m.c_str(), -1, 0, nullptr, nullptr, nullptr, nullptr);
}

}  // namespace

struct Paper::Item {
    K kind = K::Text;
    Glib::RefPtr<Pango::Layout> layout;
    double x = 0, width = 0;
    std::vector<double> top, height, base;   // per line, from the layout's top
    double before = 0;                       // space above when not at a page's top
    bool keep_next = false;                  // a heading: never last on a page
    // Image
    Cairo::RefPtr<Cairo::ImageSurface> img;
    double iw = 0, ih = 0;
};

Paper::Paper(std::vector<core::PaperBlock> blocks, std::string title, std::string attach_dir)
    : m_blocks(std::move(blocks)), m_title(std::move(title)), m_attach(std::move(attach_dir)) {}

void paper_default_size(double& w, double& h) {
    Gtk::PaperSize ps(Gtk::PaperSize::get_default());
    w = ps.get_width(Gtk::Unit::POINTS);
    h = ps.get_height(Gtk::Unit::POINTS);
    if (w < 100 || h < 100) { w = 612; h = 792; }   // Letter, if the desktop says nothing useful
}

void Paper::paginate(const Cairo::RefPtr<Cairo::Context>& cr, double w, double h, double margin) {
    m_w = w;
    m_h = h;
    m_margin = margin;
    m_items.clear();
    m_pages.clear();

    PangoContext* pc = pango_cairo_create_context(cr->cobj());
    pango_cairo_context_set_resolution(pc, 72);
    cairo_font_options_t* fo = cairo_font_options_create();
    cairo_font_options_set_hint_metrics(fo, CAIRO_HINT_METRICS_OFF);
    cairo_font_options_set_hint_style(fo, CAIRO_HINT_STYLE_NONE);
    pango_cairo_context_set_font_options(pc, fo);
    cairo_font_options_destroy(fo);
    m_pango = Glib::wrap(pc);   // takes the reference

    const double cw = w - 2 * margin;           // content width
    const double ch = h - 2 * margin - kFooter; // content height

    auto make_text = [&](const std::string& markup, const char* font, double x, double width,
                         double hang, double spacing) {
        auto it = std::make_shared<Item>();
        it->layout = Pango::Layout::create(m_pango);
        it->layout->set_font_description(Pango::FontDescription(font));
        it->layout->set_width(static_cast<int>(std::max(40.0, width) * PANGO_SCALE));
        it->layout->set_wrap(Pango::WrapMode::WORD_CHAR);
        if (hang > 0) it->layout->set_indent(static_cast<int>(-hang * PANGO_SCALE));
        pango_layout_set_line_spacing(it->layout->gobj(), static_cast<float>(spacing));
        if (markup_ok(markup)) it->layout->set_markup(markup);
        else it->layout->set_text(markup);
        it->x = x;
        it->width = width;
        auto iter = it->layout->get_iter();
        do {
            Pango::Rectangle ink, logical;
            iter.get_line_extents(ink, logical);
            it->top.push_back(logical.get_y() / double(PANGO_SCALE));
            it->height.push_back(logical.get_height() / double(PANGO_SCALE));
            it->base.push_back(iter.get_baseline() / double(PANGO_SCALE));
        } while (iter.next_line());
        return it;
    };
    // The width of a list mark, so the lines after the first hang under the words.
    auto mark_width = [&](const std::string& mark) {
        auto l = Pango::Layout::create(m_pango);
        l->set_font_description(Pango::FontDescription(kBody));
        l->set_markup(mark);
        int pw = 0, ph = 0;
        l->get_size(pw, ph);
        return pw / double(PANGO_SCALE);
    };

    double pending = 0;   // space a Gap asked for
    for (const auto& b : m_blocks) {
        std::shared_ptr<Item> it;
        const double x = std::min(b.indent * kStep, cw * 0.5);
        switch (b.kind) {
            case K::Gap:
                pending = std::max(pending, kGap);
                continue;
            case K::Heading: {
                const std::string font = std::string("Sans Bold ") + std::to_string(heading_size(b.level));
                std::string m = b.markup;
                if (b.level == 6) m = "<span foreground=\"#5e5c64\">" + m + "</span>";
                it = make_text(m, font.c_str(), 0, cw, 0, 1.1);
                it->before = b.level == 1 ? 4 : 10;
                it->keep_next = true;
                break;
            }
            case K::Text:
                it = make_text(b.markup, kBody, x, cw - x, 0, 1.25);
                it->before = 2;
                break;
            case K::Bullet:
            case K::Numbered:
            case K::Task: {
                std::string mark = b.kind == K::Bullet ? "•" : b.kind == K::Numbered ? b.number
                                 : (b.checked ? "☑" : "☐");
                mark += "  ";
                const double hang = mark_width(mark);
                it = make_text(mark + b.markup, kBody, x, cw - x, hang, 1.25);
                it->before = 2;
                break;
            }
            case K::Quote:
                it = make_text("<span foreground=\"#5e5c64\"><i>" + b.markup + "</i></span>", kBody, 14, cw - 14, 0,
                               1.25);
                it->before = 3;
                break;
            case K::Code:
                it = make_text(b.markup, kMono, x + 8, cw - x - 16, 0, 1.15);
                it->before = 6;
                break;
            case K::Rule:
                it = std::make_shared<Item>();
                it->top = {0};
                it->height = {12};
                it->base = {0};
                it->before = 2;
                break;
            case K::Image: {
                const std::string path = core::paper_image_path(b.target, m_attach);
                Glib::RefPtr<Gdk::Pixbuf> pb;
                if (core::is_data_uri(b.target)) {
                    pb = pixbuf_from_data_uri(b.target);   // s078b: stored in the text
                } else if (!path.empty()) {
                    try { pb = Gdk::Pixbuf::create_from_file(path); } catch (const Glib::Error&) {}
                }
                if (!pb) {   // what it was, in words, where the picture would be
                    const std::string name = b.alt.empty() ? b.target : b.alt;
                    it = make_text("<span foreground=\"#77767b\">[picture: " + core::paper_escape(name) + "]</span>",
                                   kBody, x, cw - x, 0, 1.25);
                    it->before = 2;
                    break;
                }
                it = std::make_shared<Item>();
                it->kind = K::Image;
                // 96 px to the inch on screen is 72 points; never wider than the
                // column, never taller than most of a page.
                double iw = pb->get_width() * 0.75, ih = pb->get_height() * 0.75;
                const double maxw = cw - x, maxh = ch * 0.85;
                const double s = std::min({1.0, maxw / iw, maxh / ih});
                iw *= s;
                ih *= s;
                // Enough pixels for 300 dpi and no more: a phone photo would
                // otherwise go into the PDF at full size.
                const int want = static_cast<int>(std::ceil(iw * 300.0 / 72.0));
                if (pb->get_width() > want && want > 0)
                    pb = pb->scale_simple(want, std::max(1, static_cast<int>(std::lround(
                                              double(pb->get_height()) * want / pb->get_width()))),
                                          Gdk::InterpType::BILINEAR);
                it->img = surface_of(pb);
                it->iw = iw;
                it->ih = ih;
                it->x = x;
                it->top = {0};
                it->height = {ih};
                it->base = {0};
                it->before = 6;
                break;
            }
        }
        it->kind = (b.kind == K::Image && !it->img) ? K::Text : b.kind;   // a picture that would not load is words
        it->before += pending;
        pending = 0;
        m_items.push_back(std::move(it));
    }

    // Break into pages, line by line.
    m_pages.emplace_back();
    double y = 0;
    for (int i = 0; i < static_cast<int>(m_items.size()); ++i) {
        const Item& it = *m_items[static_cast<std::size_t>(i)];
        if (!m_pages.back().empty()) y += it.before;
        const int n = static_cast<int>(it.top.size());
        if (it.keep_next && !m_pages.back().empty()) {
            // A heading with less than its own height and two lines of what
            // follows left under it starts the next page.
            double next = 0;
            if (i + 1 < static_cast<int>(m_items.size())) {
                const Item& nx = *m_items[static_cast<std::size_t>(i + 1)];
                const int k = std::min<int>(2, static_cast<int>(nx.top.size()));
                if (k > 0) next = nx.top[static_cast<std::size_t>(k - 1)] + nx.height[static_cast<std::size_t>(k - 1)] + nx.before;
            }
            const double mine = it.top.back() + it.height.back();
            if (y + mine + next > ch) {
                m_pages.emplace_back();
                y = 0;
            }
        }
        int first = 0;
        double origin = y - it.top[0];   // content y of the layout's top for this run of lines
        for (int l = 0; l < n; ++l) {
            const double bottom = origin + it.top[static_cast<std::size_t>(l)] + it.height[static_cast<std::size_t>(l)];
            if (bottom > ch + 0.01 && !(m_pages.back().empty() && l == first)) {
                if (l > first) m_pages.back().push_back({i, first, l - 1, origin});
                m_pages.emplace_back();
                first = l;
                origin = -it.top[static_cast<std::size_t>(l)];
            }
        }
        m_pages.back().push_back({i, first, n - 1, origin});
        y = origin + it.top.back() + it.height.back();
    }
    if (m_pages.back().empty() && m_pages.size() > 1) m_pages.pop_back();
}

void Paper::draw_page(const Cairo::RefPtr<Cairo::Context>& cr, int n) const {
    if (n < 0 || n >= pages()) return;
    const double cw = m_w - 2 * m_margin;
    cr->save();
    cr->translate(m_margin, m_margin);
    for (const Placed& p : m_pages[static_cast<std::size_t>(n)]) {
        const Item& it = *m_items[static_cast<std::size_t>(p.item)];
        const auto f = static_cast<std::size_t>(p.first), l = static_cast<std::size_t>(p.last);
        const double top = p.y + it.top[f];
        const double bottom = p.y + it.top[l] + it.height[l];
        switch (it.kind) {
            case K::Rule:
                cr->set_source_rgb(0.75, 0.75, 0.75);
                cr->set_line_width(0.6);
                cr->move_to(0, std::round(top + 6) + 0.3);
                cr->line_to(cw, std::round(top + 6) + 0.3);
                cr->stroke();
                continue;
            case K::Image:
                cr->save();
                cr->translate(it.x, top);
                cr->scale(it.iw / it.img->get_width(), it.ih / it.img->get_height());
                cr->set_source(it.img, 0, 0);
                cr->paint();
                cr->restore();
                continue;
            case K::Code:
                cr->set_source_rgb(0.95, 0.95, 0.95);
                cr->rectangle(it.x - 8, top - 4, it.width + 16, bottom - top + 8);
                cr->fill();
                break;
            case K::Quote:
                cr->set_source_rgb(0.80, 0.80, 0.80);
                cr->rectangle(it.x - 10, top, 2.5, bottom - top);
                cr->fill();
                break;
            default:
                break;
        }
        if (!it.layout) continue;
        cr->set_source_rgb(0.1, 0.1, 0.1);
        auto iter = it.layout->get_iter();
        for (std::size_t k = 0; k <= l; ++k) {
            if (k >= f) {
                Pango::Rectangle ink, logical;
                iter.get_line_extents(ink, logical);
                cr->move_to(it.x + logical.get_x() / double(PANGO_SCALE), p.y + it.base[k]);
                pango_cairo_show_layout_line(cr->cobj(), pango_layout_iter_get_line_readonly(iter.gobj()));
            }
            if (!iter.next_line()) break;
        }
    }
    cr->restore();

    // The foot: the note's title, and where this page is.
    auto foot = Pango::Layout::create(m_pango);
    foot->set_font_description(Pango::FontDescription("Sans 8"));
    cr->set_source_rgb(0.47, 0.46, 0.48);
    const double fy = m_h - m_margin - 10;
    foot->set_width(static_cast<int>((m_w - 2 * m_margin - 80) * PANGO_SCALE));
    foot->set_ellipsize(Pango::EllipsizeMode::END);
    foot->set_text(m_title);
    cr->move_to(m_margin, fy);
    pango_cairo_show_layout(cr->cobj(), foot->gobj());
    if (pages() > 1) {
        auto pg = Pango::Layout::create(m_pango);
        pg->set_font_description(Pango::FontDescription("Sans 8"));
        pg->set_text(std::to_string(n + 1) + " of " + std::to_string(pages()));
        int pw = 0, ph = 0;
        pg->get_size(pw, ph);
        cr->move_to(m_w - m_margin - pw / double(PANGO_SCALE), fy);
        pango_cairo_show_layout(cr->cobj(), pg->gobj());
    }
}

bool paper_write_pdf(Paper& paper, const std::string& path, const std::string& title, std::string& err) {
    double w = 612, h = 792;
    paper_default_size(w, h);
    try {
        auto surf = Cairo::PdfSurface::create(path, w, h);
        cairo_pdf_surface_set_metadata(surf->cobj(), CAIRO_PDF_METADATA_TITLE, title.c_str());
        cairo_pdf_surface_set_metadata(surf->cobj(), CAIRO_PDF_METADATA_CREATOR, "jot");
        auto cr = Cairo::Context::create(surf);
        paper.paginate(cr, w, h, 54);
        for (int i = 0; i < paper.pages(); ++i) {
            paper.draw_page(cr, i);
            cr->show_page();
        }
        surf->finish();
        if (const auto st = cairo_surface_status(surf->cobj()); st != CAIRO_STATUS_SUCCESS) {
            err = cairo_status_to_string(st);
            return false;
        }
    } catch (const std::exception& e) {
        err = e.what();
        return false;
    }
    return true;
}

}  // namespace jot
