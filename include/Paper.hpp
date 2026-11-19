#pragma once
// Paper -- core::PaperBlock laid out on pages and drawn with Pango on Cairo
// (s076). ONE layout for both ways a note reaches paper: a PDF file
// (Cairo's PDF surface) and Print (Gtk::PrintOperation, whose dialog also
// offers Print to File). What goes on the page is core/Paper's decision;
// this only measures, breaks pages and draws.
//
// Units are POINTS throughout (1/72 in): the PDF surface is in points, and
// Print sets its unit to points. Pango runs at 72 dpi with hinted metrics
// off, so a layout measured on one context draws the same on another.
#include "core/Paper.hpp"

#include <cairomm/context.h>
#include <gdkmm/pixbuf.h>
#include <pangomm/layout.h>

#include <memory>
#include <string>
#include <vector>

namespace jot {

class Paper {
public:
    Paper(std::vector<core::PaperBlock> blocks, std::string title, std::string attach_dir);

    // Lay out for a page `w` x `h` with `margin` all round (the printable
    // area for Print, the whole sheet for PDF). Call again to re-lay.
    void paginate(const Cairo::RefPtr<Cairo::Context>& cr, double w, double h, double margin);
    int pages() const { return static_cast<int>(m_pages.size()); }
    // Draw page `n` (0-based), the footer included.
    void draw_page(const Cairo::RefPtr<Cairo::Context>& cr, int n) const;

private:
    struct Item;
    struct Placed { int item; int first, last; double y; };   // lines [first, last] at content y
    std::vector<core::PaperBlock> m_blocks;
    std::string m_title, m_attach;
    std::vector<std::shared_ptr<Item>> m_items;
    std::vector<std::vector<Placed>> m_pages;
    Glib::RefPtr<Pango::Context> m_pango;
    double m_w = 0, m_h = 0, m_margin = 0;
};

// The paper size for a new PDF: the desktop's default (Letter in the US, A4
// most elsewhere), in points.
void paper_default_size(double& w, double& h);

// Write `paper` as a PDF at `path`. False and `err` set when it cannot.
bool paper_write_pdf(Paper& paper, const std::string& path, const std::string& title, std::string& err);

}  // namespace jot
