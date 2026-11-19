#pragma once
// core::Paper -- a note's outline as blocks for a PAGE (s076: print, PDF).
//
// Scott, Nov 19: "print and export in text, pdf, odt formats" -- and print
// "only the open note". The page shows the same outline Export writes
// (core::export_outline, paper mode: no front matter, the facts under the
// title), with its marks gone: what each line IS (heading, box, bullet,
// quote, code, picture, rule) and its words as Pango markup -- bold, italic,
// code, strike, links, tags. The drawing (Pango on Cairo) is in src/Paper.cpp;
// every decision about WHAT goes on the page is made here, headless, under
// the selftest.
//
// Not a second markdown parser: core::scan says which bytes are syntax
// (Style::Mark) and what each line is; this keeps the rest.
#include <string>
#include <vector>

namespace jot::core {

struct PaperBlock {
    enum class Kind { Heading, Text, Bullet, Numbered, Task, Quote, Code, Rule, Image, Gap };
    Kind        kind = Kind::Text;
    int         level = 0;       // Heading: 1..6
    int         indent = 0;      // list / text nesting, in steps (two spaces of source each)
    bool        checked = false; // Task
    std::string number;          // Numbered: "1." as written
    std::string markup;          // Pango markup -- escaped, marks gone (Code: the lines, escaped)
    std::string target;          // Image: the link target as written ("attachments/a.png")
    std::string alt;             // Image: its label
};

// The blocks of a markdown text, in order. Blank lines are one Gap (never
// first, never two in a row); consecutive plain lines stay one Text block,
// joined by "\n" -- a line break in a note is a line break on paper.
std::vector<PaperBlock> paper_blocks(const std::string& md);

// A picture's target as a file: "attachments/a.png" / "./attachments/a.png"
// -> attach_dir/a.png; an absolute path or file:// as itself; "" for anything
// else (a web address -- the page shows its label instead).
std::string paper_image_path(const std::string& target, const std::string& attach_dir);

// Text with the five XML characters escaped -- what Pango markup wants.
std::string paper_escape(const std::string& s);

// ── s077: the same blocks for formats that are not Pango ───────────────────
// A block's markup read back as runs of one look each. paper_blocks writes
// only a handful of tags, and this reads exactly those -- not general markup.
struct PaperRun {
    enum : unsigned {
        Bold = 1, Italic = 2, Strike = 4, Code = 8, Link = 16, Tag = 32, Grey = 64,
    };
    unsigned    look = 0;
    std::string text;   // plain UTF-8, entities undone; "\n" is a line break
};
std::vector<PaperRun> paper_runs(const std::string& markup);

// The markup's words alone.
std::string paper_plain(const std::string& markup);

// The blocks as a plain text file (s077, Export › Text): a title underlined
// with "=", a level-2 heading with "-", boxes as ☐ / ☑, bullets as •,
// two spaces a level, quotes as "> ", code four spaces in, a picture as
// "[picture: name]", one blank line between parts. Ends with a newline.
std::string paper_text(const std::vector<PaperBlock>& blocks);

}  // namespace jot::core
