#pragma once
// core::Odt -- the page blocks as an OpenDocument text file (s077, Export ›
// ODT…). Scott, Nov 19: "print and export in text, pdf, odt formats".
//
// Written by jot itself, no library: an .odt is a zip holding `mimetype`
// (first, stored, never compressed -- that is how a reader knows it), a
// manifest, styles.xml, content.xml, meta.xml and the pictures. Everything is
// STORED (no compression): valid ODF, and pictures are compressed already.
// `when` dates the zip's entries.
//
// What LibreOffice gets: real headings (outline levels, so its Navigator
// shows the outline), real lists -- bullets, numbers, and todos as ☐ / ☑
// lists -- nested, a todo's text inside its item; quotes, code (one
// paragraph a line, spaces kept), rules, pictures embedded at their size
// (never wider than the column); bold, italic, strike, code, link words,
// #tags and done todos styled as on the PDF.
//
// GTK-free. A picture's pixel size comes from the caller (GDK in the app, a
// table in the selftest), so this never decodes an image.
#include "core/Gather.hpp"   // zip_store, ZipEntry
#include "core/Paper.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace jot::core {

// The zip is core/Gather's stored-zip writer (s051) -- one writer, two users.

// ── the document ─────────────────────────────────────────────────────────
struct OdtPage {
    double width_pt = 612, height_pt = 792, margin_pt = 54;   // Letter, 0.75 in
};

// Pixel size of the picture at `path`; false when it is not one.
using ImageSize = std::function<bool(const std::string& path, int& w, int& h)>;

struct OdtResult {
    std::string bytes;                   // the .odt file
    std::vector<std::string> problems;   // pictures that could not be read
};

// The .odt for `blocks`. Pictures are found with paper_image_path(target,
// attach_dir); one that cannot be read is "[picture: name]" in grey.
OdtResult odt_document(const std::vector<PaperBlock>& blocks, const std::string& title,
                       const std::string& attach_dir, const ImageSize& size, const OdtPage& page = {},
                       std::int64_t when = 0);

// content.xml alone -- what the selftest reads.
std::string odt_content_xml(const std::vector<PaperBlock>& blocks, const std::string& attach_dir,
                            const ImageSize& size, double column_pt,
                            std::vector<ZipEntry>* pictures = nullptr,
                            std::vector<std::string>* problems = nullptr);

}  // namespace jot::core
