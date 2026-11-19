#include "core/Paper.hpp"

#include "core/Markdown.hpp"

#include <algorithm>

// core/Paper.cpp -- see the header.

namespace jot::core {

namespace {

enum : unsigned {
    kBold = 1, kItalic = 2, kCode = 4, kStrike = 8, kLink = 16, kTag = 32, kDone = 64,
};

unsigned bit_of(Style s) {
    switch (s) {
        case Style::Bold:     return kBold;
        case Style::Italic:   return kItalic;
        case Style::Code:     return kCode;
        case Style::Strike:   return kStrike;
        case Style::Link:     return kLink;
        case Style::Tag:      return kTag;
        case Style::TaskDone: return kDone;
        default:              return 0;
    }
}

// The Pango tags for a style set, opened in this order and closed in reverse.
// Colours are mid-tones that read on white paper and print in grey.
std::string open_tags(unsigned m) {
    std::string s;
    if (m & kDone)   s += "<span foreground=\"#77767b\" strikethrough=\"true\">";
    if (m & kBold)   s += "<b>";
    if (m & kItalic) s += "<i>";
    if (m & kStrike) s += "<s>";
    if (m & kCode)   s += "<span font_family=\"monospace\" background=\"#ececec\">";
    if (m & kLink)   s += "<span foreground=\"#1a5fb4\" underline=\"single\">";
    if (m & kTag)    s += "<span foreground=\"#1a5fb4\">";
    return s;
}

std::string close_tags(unsigned m) {
    std::string s;
    if (m & kTag)    s += "</span>";
    if (m & kLink)   s += "</span>";
    if (m & kCode)   s += "</span>";
    if (m & kStrike) s += "</s>";
    if (m & kItalic) s += "</i>";
    if (m & kBold)   s += "</b>";
    if (m & kDone)   s += "</span>";
    return s;
}

struct Range { int b, e; };

// Bytes [from, to) of `t` as markup: Mark bytes and the `skip` ranges left
// out, every other byte escaped and wrapped in the styles over it.
std::string inline_markup(const std::string& t, const Scan& sc, int from, int to,
                          const std::vector<Range>& skip) {
    std::vector<const Span*> here;
    for (const auto& sp : sc.spans)
        if (sp.end > from && sp.begin < to) here.push_back(&sp);
    std::string out;
    unsigned cur = 0;
    for (int i = from; i < to; ++i) {
        bool hidden = false;
        unsigned m = 0;
        for (const Span* sp : here) {
            if (i < sp->begin || i >= sp->end) continue;
            if (sp->style == Style::Mark) hidden = true;
            m |= bit_of(sp->style);
        }
        for (const auto& r : skip)
            if (i >= r.b && i < r.e) hidden = true;
        if (hidden) continue;
        if (m != cur) {
            out += close_tags(cur);
            out += open_tags(m);
            cur = m;
        }
        const char c = t[static_cast<std::size_t>(i)];
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&apos;"; break;
            default: out += c;
        }
    }
    out += close_tags(cur);
    return out;
}

int leading_spaces(const std::string& t, int b, int e) {
    int n = 0;
    while (b + n < e && (t[static_cast<std::size_t>(b + n)] == ' ' || t[static_cast<std::size_t>(b + n)] == '\t'))
        n += 1;
    return n;
}

}  // namespace

std::string paper_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&apos;"; break;
            default: out += c;
        }
    }
    return out;
}

std::vector<PaperBlock> paper_blocks(const std::string& md) {
    using K = PaperBlock::Kind;
    std::vector<PaperBlock> out;
    const Scan sc = scan(md);

    auto gap = [&]() {
        if (!out.empty() && out.back().kind != K::Gap) out.push_back(PaperBlock{K::Gap});
    };

    std::string code;          // the open fence's lines
    bool in_code = false;
    for (std::size_t li = 0; li < sc.lines.size(); ++li) {
        const Line& ln = sc.lines[li];
        const int b = ln.begin, e = ln.end;
        const std::string raw = md.substr(static_cast<std::size_t>(b), static_cast<std::size_t>(e - b));

        if (ln.block == Block::Fence) {
            if (in_code) {
                PaperBlock pb{K::Code};
                if (!code.empty() && code.back() == '\n') code.pop_back();
                pb.markup = paper_escape(code);
                out.push_back(std::move(pb));
                code.clear();
            }
            in_code = !in_code;
            continue;
        }
        if (ln.block == Block::Code || in_code) {
            code += raw + "\n";
            continue;
        }
        if (raw.find_first_not_of(" \t") == std::string::npos) {
            gap();
            continue;
        }
        if (ln.block == Block::Rule) {
            out.push_back(PaperBlock{K::Rule});
            continue;
        }

        // The pictures on this line: their own blocks, after its words.
        std::vector<Range> skip;
        std::vector<PaperBlock> pics;
        for (const auto& lk : sc.links) {
            if (lk.line != static_cast<int>(li) || !lk.image) continue;
            skip.push_back({lk.begin, lk.end});
            PaperBlock pb{K::Image};
            pb.target = lk.target;
            pb.alt = lk.label;
            pics.push_back(std::move(pb));
        }

        const int lead = leading_spaces(md, b, e);
        int from = ln.content;
        if (ln.block == Block::Paragraph) from = b + lead;
        std::string words = inline_markup(md, sc, from, e, skip);
        // Trailing spaces (two of them are a markdown line break) say nothing on paper.
        while (!words.empty() && words.back() == ' ') words.pop_back();

        PaperBlock pb;
        switch (ln.block) {
            case Block::Heading:
                pb.kind = K::Heading;
                pb.level = ln.level;
                break;
            case Block::Bullet:
                pb.kind = K::Bullet;
                pb.indent = ln.level / 2;
                break;
            case Block::Numbered: {
                pb.kind = K::Numbered;
                pb.indent = ln.level / 2;
                std::string num = md.substr(static_cast<std::size_t>(b + ln.level),
                                            static_cast<std::size_t>(ln.content - b - ln.level));
                while (!num.empty() && (num.back() == ' ' || num.back() == '\t')) num.pop_back();
                pb.number = paper_escape(num);
                break;
            }
            case Block::Task:
                pb.kind = K::Task;
                pb.indent = ln.level / 2;
                pb.checked = ln.checked;
                break;
            case Block::Quote:
                pb.kind = K::Quote;
                break;
            default:
                pb.kind = K::Text;
                pb.indent = lead / 2;
                break;
        }
        pb.markup = std::move(words);
        const bool listy = pb.kind == K::Task || pb.kind == K::Bullet || pb.kind == K::Numbered;
        const int pic_indent = listy ? pb.indent + 1 : (pb.kind == K::Text ? pb.indent : 0);
        if (!pb.markup.empty() || listy) {
            // Plain lines next to each other are one paragraph, broken where
            // the note breaks them.
            if (pb.kind == K::Text && !out.empty() && out.back().kind == K::Text &&
                out.back().indent == pb.indent && pics.empty())
                out.back().markup += "\n" + pb.markup;
            else if (pb.kind == K::Quote && !out.empty() && out.back().kind == K::Quote)
                out.back().markup += "\n" + pb.markup;
            else
                out.push_back(std::move(pb));
        }
        for (auto& p : pics) {
            p.indent = pic_indent;
            out.push_back(std::move(p));
        }
    }
    if (in_code && !code.empty()) {   // a fence never closed: still code
        PaperBlock pb{K::Code};
        if (code.back() == '\n') code.pop_back();
        pb.markup = paper_escape(code);
        out.push_back(std::move(pb));
    }
    while (!out.empty() && out.back().kind == K::Gap) out.pop_back();
    return out;
}

std::vector<PaperRun> paper_runs(const std::string& markup) {
    std::vector<PaperRun> out;
    std::vector<unsigned> stack;   // the look each open tag added
    unsigned look = 0;
    std::string cur;
    auto flush = [&]() {
        if (cur.empty()) return;
        if (!out.empty() && out.back().look == look) out.back().text += cur;
        else out.push_back(PaperRun{look, cur});
        cur.clear();
    };
    std::size_t i = 0;
    while (i < markup.size()) {
        const char c = markup[i];
        if (c == '<') {
            const std::size_t e = markup.find('>', i);
            if (e == std::string::npos) { cur += markup.substr(i); break; }
            const std::string tag = markup.substr(i + 1, e - i - 1);
            i = e + 1;
            flush();
            if (!tag.empty() && tag[0] == '/') {
                if (!stack.empty()) stack.pop_back();
            } else {
                unsigned add = 0;
                if (tag == "b") add = PaperRun::Bold;
                else if (tag == "i") add = PaperRun::Italic;
                else if (tag == "s") add = PaperRun::Strike;
                else if (tag.rfind("span", 0) == 0) {
                    if (tag.find("monospace") != std::string::npos) add |= PaperRun::Code;
                    if (tag.find("underline") != std::string::npos) add |= PaperRun::Link;
                    if (tag.find("strikethrough") != std::string::npos) add |= PaperRun::Strike | PaperRun::Grey;
                    else if (tag.find("#1a5fb4") != std::string::npos && !(add & PaperRun::Link)) add |= PaperRun::Tag;
                    else if (tag.find("foreground") != std::string::npos && !(add & PaperRun::Link)) add |= PaperRun::Grey;
                }
                stack.push_back(add);
            }
            look = 0;
            for (unsigned a : stack) look |= a;
            continue;
        }
        if (c == '&') {
            const std::size_t e = markup.find(';', i);
            const std::string ent = e == std::string::npos ? "" : markup.substr(i, e - i + 1);
            if (ent == "&amp;") cur += '&';
            else if (ent == "&lt;") cur += '<';
            else if (ent == "&gt;") cur += '>';
            else if (ent == "&quot;") cur += '"';
            else if (ent == "&apos;") cur += '\'';
            else { cur += c; ++i; continue; }
            i = e + 1;
            continue;
        }
        cur += c;
        ++i;
    }
    flush();
    return out;
}

std::string paper_plain(const std::string& markup) {
    std::string s;
    for (const auto& r : paper_runs(markup)) s += r.text;
    return s;
}

std::string paper_text(const std::vector<PaperBlock>& blocks) {
    using K = PaperBlock::Kind;
    std::string out;
    auto blank = [&]() {
        if (out.empty() || (out.size() >= 2 && out.compare(out.size() - 2, 2, "\n\n") == 0)) return;
        out += "\n";
    };
    // Every line of `text` with `first` before the first and `rest` before the others.
    auto put = [&](const std::string& text, const std::string& first, const std::string& rest) {
        std::size_t i = 0;
        bool one = true;
        while (true) {
            const std::size_t e = text.find('\n', i);
            const std::string line = text.substr(i, e == std::string::npos ? std::string::npos : e - i);
            out += (one ? first : rest) + line + "\n";
            one = false;
            if (e == std::string::npos) break;
            i = e + 1;
        }
    };
    // The width a line of text takes, counted in characters, for underlines.
    auto width = [](const std::string& s) {
        int n = 0;
        for (unsigned char c : s) if ((c & 0xC0) != 0x80) ++n;
        return n;
    };
    K prev = K::Gap;
    for (const auto& b : blocks) {
        const std::string pad(static_cast<std::size_t>(b.indent) * 2, ' ');
        const bool listy = b.kind == K::Bullet || b.kind == K::Numbered || b.kind == K::Task;
        const bool prev_listy = prev == K::Bullet || prev == K::Numbered || prev == K::Task;
        switch (b.kind) {
            case K::Gap:
                blank();
                break;
            case K::Heading: {
                blank();
                const std::string t = paper_plain(b.markup);
                out += t + "\n";
                if (b.level <= 2) out += std::string(static_cast<std::size_t>(std::max(3, width(t))), b.level == 1 ? '=' : '-') + "\n";
                out += "\n";
                break;
            }
            case K::Text:
                // Text right under a list item is its text, not a new part.
                if (!(prev_listy && b.indent > 0)) blank();
                put(paper_plain(b.markup), pad, pad);
                break;
            case K::Bullet:
            case K::Numbered:
            case K::Task: {
                if (!prev_listy && prev != K::Text) blank();
                const std::string mark = b.kind == K::Bullet ? "\u2022 " : b.kind == K::Numbered ? paper_plain(b.number) + " "
                                       : (b.checked ? "\u2611 " : "\u2610 ");
                put(paper_plain(b.markup), pad + mark, pad + std::string(static_cast<std::size_t>(width(mark)), ' '));
                break;
            }
            case K::Quote:
                blank();
                put(paper_plain(b.markup), "> ", "> ");
                break;
            case K::Code:
                blank();
                put(paper_plain(b.markup), pad + "    ", pad + "    ");
                blank();
                break;
            case K::Rule:
                blank();
                out += "* * *\n";
                blank();
                break;
            case K::Image:
                put("[picture: " + (b.alt.empty() ? b.target : b.alt) + "]", pad, pad);
                break;
        }
        if (b.kind != K::Gap) prev = b.kind;
    }
    while (out.size() >= 2 && out.compare(out.size() - 2, 2, "\n\n") == 0) out.pop_back();
    if (!out.empty() && out.back() != '\n') out += "\n";
    return out;
}

std::string paper_image_path(const std::string& target, const std::string& attach_dir) {
    std::string t = target;
    if (t.rfind("./", 0) == 0) t = t.substr(2);
    if (t.rfind("attachments/", 0) == 0) {
        const std::string name = t.substr(12);
        if (name.empty() || name.find("..") != std::string::npos || name.find('/') != std::string::npos ||
            attach_dir.empty())
            return {};
        return attach_dir + "/" + name;
    }
    if (t.rfind("file://", 0) == 0) return t.substr(7);
    if (!t.empty() && t.front() == '/') return t;
    return {};
}

}  // namespace jot::core
