#include "core/Odt.hpp"
#include "core/DataUri.hpp"   // s078b

#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

// core/Odt.cpp -- see the header.

namespace jot::core {

// ── the document ─────────────────────────────────────────────────────────
namespace {

using K = PaperBlock::Kind;

std::string xml(const std::string& s) {
    std::string o;
    for (char c : s) {
        switch (c) {
            case '&': o += "&amp;"; break;
            case '<': o += "&lt;"; break;
            case '>': o += "&gt;"; break;
            case '"': o += "&quot;"; break;
            default: o += c;
        }
    }
    return o;
}

std::string pt(double v) {
    char b[32];
    std::snprintf(b, sizeof b, "%.2fpt", v);
    return b;
}

// Text for inside a paragraph: spaces kept the ODF way, tabs and line breaks
// as their elements.
std::string odf_text(const std::string& s, bool at_start) {
    std::string o;
    std::size_t i = 0;
    bool start = at_start;
    while (i < s.size()) {
        const char c = s[i];
        if (c == '\n') { o += "<text:line-break/>"; ++i; start = true; continue; }
        if (c == '\t') { o += "<text:tab/>"; ++i; start = false; continue; }
        if (c == ' ') {
            std::size_t n = 0;
            while (i + n < s.size() && s[i + n] == ' ') ++n;
            if (start) o += "<text:s text:c=\"" + std::to_string(n) + "\"/>";
            else {
                o += ' ';
                if (n > 1) o += "<text:s text:c=\"" + std::to_string(n - 1) + "\"/>";
            }
            i += n;
            start = false;
            continue;
        }
        switch (c) {
            case '&': o += "&amp;"; break;
            case '<': o += "&lt;"; break;
            case '>': o += "&gt;"; break;
            default: o += c;
        }
        ++i;
        start = false;
    }
    return o;
}

std::string mime_of(const std::string& name) {
    std::string ext = name.substr(name.rfind('.') == std::string::npos ? name.size() : name.rfind('.') + 1);
    for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (ext == "png") return "image/png";
    if (ext == "jpg" || ext == "jpeg") return "image/jpeg";
    if (ext == "gif") return "image/gif";
    if (ext == "svg") return "image/svg+xml";
    if (ext == "webp") return "image/webp";
    if (ext == "bmp") return "image/bmp";
    return "application/octet-stream";
}

struct Body {
    std::string out;
    std::set<unsigned> looks;   // text styles used: T<look>
    std::set<int> indents;      // paragraph styles used: PI<n>

    std::string runs(const std::string& markup) {
        std::string o;
        bool first = true;
        for (const auto& r : paper_runs(markup)) {
            const std::string t = odf_text(r.text, first);
            first = false;
            if (r.look == 0) { o += t; continue; }
            looks.insert(r.look);
            o += "<text:span text:style-name=\"T" + std::to_string(r.look) + "\">" + t + "</text:span>";
        }
        return o;
    }
    std::string para_style(int indent) {
        if (indent <= 0) return "Text_20_body";
        indents.insert(indent);
        return "PI" + std::to_string(indent);
    }
};

// A list open in the body: what kind, how deep, and whether an item is open in it.
struct OpenList { K kind; bool done; int depth; bool item; };

}  // namespace

std::string odt_content_xml(const std::vector<PaperBlock>& blocks, const std::string& attach_dir,
                            const ImageSize& size, double column_pt, std::vector<ZipEntry>* pictures,
                            std::vector<std::string>* problems) {
    Body b;
    std::vector<OpenList> lists;
    std::map<std::string, std::string> pic_name;   // file -> Pictures/imgN.ext
    int frames = 0;

    auto close_item = [&]() {
        if (!lists.empty() && lists.back().item) {
            b.out += "</text:list-item>";
            lists.back().item = false;
        }
    };
    auto close_list = [&]() {
        close_item();
        b.out += "</text:list>";
        lists.pop_back();
    };
    auto close_deeper = [&](int depth) {   // every list deeper than `depth`
        while (!lists.empty() && lists.back().depth > depth) close_list();
    };
    auto close_all = [&]() { close_deeper(-1); };
    auto list_style = [](K k, bool done) {
        return k == K::Bullet ? "LB" : k == K::Numbered ? "LN" : done ? "LD" : "LT";
    };

    // A paragraph that belongs inside the open item `indent - 1` deep, when
    // there is one; else a paragraph of its own, indented.
    auto in_item = [&](int indent) -> bool {
        if (indent <= 0 || lists.empty()) { close_all(); return false; }
        close_deeper(indent - 1);
        if (!lists.empty() && lists.back().depth == indent - 1 && lists.back().item) return true;
        close_all();
        return false;
    };

    auto picture = [&](const PaperBlock& p, double col) -> std::string {
        // s078b: a picture stored in the text is its own bytes; the size
        // callback is handed the data URI itself and knows what to do with it.
        const bool inline_pic = is_data_uri(p.target);
        const std::string path = inline_pic ? p.target : paper_image_path(p.target, attach_dir);
        int w = 0, h = 0;
        std::string bytes;
        if (inline_pic) {
            DataUri d;
            if (size && decode_data_uri(p.target, d) && size(p.target, w, h) && w > 0 && h > 0)
                bytes = std::move(d.bytes);
        } else if (!path.empty() && size && size(path, w, h) && w > 0 && h > 0) {
            std::ifstream f(path, std::ios::binary);
            std::ostringstream ss;
            if (f) ss << f.rdbuf();
            bytes = ss.str();
        }
        if (bytes.empty()) {
            if (problems) problems->push_back("picture " + (p.target.empty() ? p.alt : p.target) + " could not be read");
            b.looks.insert(PaperRun::Grey);
            return "<text:span text:style-name=\"T" + std::to_string(PaperRun::Grey) + "\">[picture: " +
                   xml(p.alt.empty() ? p.target : p.alt) + "]</text:span>";
        }
        auto it = pic_name.find(path);
        if (it == pic_name.end()) {
            std::string ext;
            if (inline_pic) {
                DataUri d;
                decode_data_uri(p.target, d);
                ext = data_uri_ext(d.mime);
            } else {
                const auto dot = path.rfind('.');
                ext = dot == std::string::npos ? "" : path.substr(dot);
                if (ext.find('/') != std::string::npos) ext.clear();
            }
            const std::string name = "Pictures/img" + std::to_string(pic_name.size() + 1) + ext;
            it = pic_name.emplace(path, name).first;
            if (pictures) pictures->push_back({name, std::move(bytes)});
        }
        double iw = w * 0.75, ih = h * 0.75;
        const double s = std::min({1.0, std::max(36.0, col) / iw, 600.0 / ih});
        iw *= s;
        ih *= s;
        ++frames;
        return "<draw:frame draw:style-name=\"fr1\" draw:name=\"Picture " + std::to_string(frames) +
               "\" text:anchor-type=\"as-char\" svg:width=\"" + pt(iw) + "\" svg:height=\"" + pt(ih) +
               "\" draw:z-index=\"0\"><draw:image xlink:href=\"" + it->second +
               "\" xlink:type=\"simple\" xlink:show=\"embed\" xlink:actuate=\"onLoad\"/>"
               "<svg:title>" + xml(p.alt) + "</svg:title></draw:frame>";
    };

    for (const auto& bl : blocks) {
        switch (bl.kind) {
            case K::Gap:
                break;
            case K::Heading:
                close_all();
                b.out += "<text:h text:style-name=\"Heading_20_" + std::to_string(std::clamp(bl.level, 1, 6)) +
                         "\" text:outline-level=\"" + std::to_string(std::clamp(bl.level, 1, 6)) + "\">" +
                         b.runs(bl.markup) + "</text:h>";
                break;
            case K::Text:
                if (in_item(bl.indent))
                    b.out += "<text:p text:style-name=\"List_20_Item\">" + b.runs(bl.markup) + "</text:p>";
                else
                    b.out += "<text:p text:style-name=\"" + b.para_style(bl.indent) + "\">" + b.runs(bl.markup) + "</text:p>";
                break;
            case K::Bullet:
            case K::Numbered:
            case K::Task: {
                const bool done = bl.kind == K::Task && bl.checked;
                const int d = bl.indent;
                close_deeper(d);
                if (!lists.empty() && lists.back().depth == d &&
                    (lists.back().kind != bl.kind || lists.back().done != done))
                    close_list();
                if (!lists.empty() && lists.back().depth == d) close_item();
                if (lists.empty() || lists.back().depth < d) {
                    // A list deeper than an open item goes inside that item; with
                    // no item to hold it, it starts at the top.
                    if (!lists.empty() && !lists.back().item) close_all();
                    b.out += std::string("<text:list text:style-name=\"") + list_style(bl.kind, done) + "\">";
                    lists.push_back({bl.kind, done, d, false});
                }
                b.out += "<text:list-item>";
                lists.back().item = true;
                b.out += "<text:p text:style-name=\"List_20_Item\">" + b.runs(bl.markup) + "</text:p>";
                break;
            }
            case K::Quote:
                close_all();
                b.out += "<text:p text:style-name=\"Quotations\">" + b.runs(bl.markup) + "</text:p>";
                break;
            case K::Code: {
                close_all();
                const std::string code = paper_plain(bl.markup);
                std::size_t i = 0;
                while (true) {
                    const std::size_t e = code.find('\n', i);
                    const std::string line = code.substr(i, e == std::string::npos ? std::string::npos : e - i);
                    b.out += "<text:p text:style-name=\"Preformatted_20_Text\">" + odf_text(line, true) + "</text:p>";
                    if (e == std::string::npos) break;
                    i = e + 1;
                }
                break;
            }
            case K::Rule:
                close_all();
                b.out += "<text:p text:style-name=\"Horizontal_20_Line\"/>";
                break;
            case K::Image: {
                const double col = column_pt - 18.0 * bl.indent;
                if (in_item(bl.indent))
                    b.out += "<text:p text:style-name=\"List_20_Item\">" + picture(bl, col) + "</text:p>";
                else
                    b.out += "<text:p text:style-name=\"" + b.para_style(bl.indent) + "\">" + picture(bl, col) + "</text:p>";
                break;
            }
        }
    }
    close_all();

    // The automatic styles this body used.
    std::string autos = "<style:style style:name=\"fr1\" style:family=\"graphic\"><style:graphic-properties "
                        "style:vertical-pos=\"top\" style:vertical-rel=\"baseline\"/></style:style>";
    for (int n : b.indents)
        autos += "<style:style style:name=\"PI" + std::to_string(n) + "\" style:family=\"paragraph\" "
                 "style:parent-style-name=\"Text_20_body\"><style:paragraph-properties fo:margin-left=\"" +
                 pt(18.0 * n) + "\"/></style:style>";
    for (unsigned m : b.looks) {
        std::string p;
        if (m & PaperRun::Bold) p += " fo:font-weight=\"bold\" style:font-weight-asian=\"bold\" style:font-weight-complex=\"bold\"";
        if (m & PaperRun::Italic) p += " fo:font-style=\"italic\" style:font-style-asian=\"italic\" style:font-style-complex=\"italic\"";
        if (m & PaperRun::Strike) p += " style:text-line-through-style=\"solid\" style:text-line-through-type=\"single\"";
        if (m & PaperRun::Code) p += " style:font-name=\"Liberation Mono\" fo:background-color=\"#ececec\"";
        if (m & PaperRun::Link)
            p += " fo:color=\"#1a5fb4\" style:text-underline-style=\"solid\" style:text-underline-width=\"auto\" "
                 "style:text-underline-color=\"font-color\"";
        else if (m & PaperRun::Tag) p += " fo:color=\"#1a5fb4\"";
        else if (m & PaperRun::Grey) p += " fo:color=\"#77767b\"";
        autos += "<style:style style:name=\"T" + std::to_string(m) + "\" style:family=\"text\"><style:text-properties" +
                 p + "/></style:style>";
    }

    return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
           "<office:document-content "
           "xmlns:office=\"urn:oasis:names:tc:opendocument:xmlns:office:1.0\" "
           "xmlns:style=\"urn:oasis:names:tc:opendocument:xmlns:style:1.0\" "
           "xmlns:text=\"urn:oasis:names:tc:opendocument:xmlns:text:1.0\" "
           "xmlns:draw=\"urn:oasis:names:tc:opendocument:xmlns:drawing:1.0\" "
           "xmlns:fo=\"urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0\" "
           "xmlns:xlink=\"http://www.w3.org/1999/xlink\" "
           "xmlns:svg=\"urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0\" "
           "office:version=\"1.3\">"
           "<office:font-face-decls>"
           "<style:font-face style:name=\"Liberation Mono\" svg:font-family=\"'Liberation Mono'\" "
           "style:font-family-generic=\"modern\" style:font-pitch=\"fixed\"/>"
           "</office:font-face-decls>"
           "<office:automatic-styles>" + autos + "</office:automatic-styles>"
           "<office:body><office:text>" + b.out + "</office:text></office:body></office:document-content>";
}

namespace {

std::string list_levels_bullet(const std::vector<std::string>& chars, const char* font) {
    std::string s;
    for (int lv = 1; lv <= 10; ++lv) {
        const std::string& ch = chars[static_cast<std::size_t>(lv - 1) % chars.size()];
        s += "<text:list-level-style-bullet text:level=\"" + std::to_string(lv) + "\" text:bullet-char=\"" + ch +
             "\"><style:list-level-properties text:list-level-position-and-space-mode=\"label-alignment\">"
             "<style:list-level-label-alignment text:label-followed-by=\"listtab\" text:list-tab-stop-position=\"" +
             pt(18.0 * lv) + "\" fo:text-indent=\"-14pt\" fo:margin-left=\"" + pt(18.0 * lv) +
             "\"/></style:list-level-properties>";
        if (font) s += std::string("<style:text-properties style:font-name=\"") + font + "\"/>";
        s += "</text:list-level-style-bullet>";
    }
    return s;
}

std::string list_levels_number() {
    std::string s;
    for (int lv = 1; lv <= 10; ++lv)
        s += "<text:list-level-style-number text:level=\"" + std::to_string(lv) +
             "\" style:num-suffix=\".\" style:num-format=\"1\"><style:list-level-properties "
             "text:list-level-position-and-space-mode=\"label-alignment\"><style:list-level-label-alignment "
             "text:label-followed-by=\"listtab\" text:list-tab-stop-position=\"" + pt(18.0 * lv) +
             "\" fo:text-indent=\"-16pt\" fo:margin-left=\"" + pt(18.0 * lv) +
             "\"/></style:list-level-properties></text:list-level-style-number>";
    return s;
}

std::string styles_xml(const OdtPage& page) {
    static const double hs[6] = {20, 15.5, 13, 11.5, 10.5, 10.5};
    std::string heads;
    for (int i = 1; i <= 6; ++i)
        heads += "<style:style style:name=\"Heading_20_" + std::to_string(i) + "\" style:display-name=\"Heading " +
                 std::to_string(i) + "\" style:family=\"paragraph\" style:parent-style-name=\"Heading\" "
                 "style:next-style-name=\"Text_20_body\" style:default-outline-level=\"" + std::to_string(i) +
                 "\" style:class=\"text\"><style:paragraph-properties fo:margin-top=\"" + pt(i == 1 ? 4 : 12) +
                 "\" fo:margin-bottom=\"" + pt(4) + "\" fo:keep-with-next=\"always\"/><style:text-properties "
                 "fo:font-size=\"" + pt(hs[i - 1]) + "\" fo:font-weight=\"bold\"" +
                 (i == 6 ? " fo:color=\"#5e5c64\"" : "") + "/></style:style>";
    return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
           "<office:document-styles "
           "xmlns:office=\"urn:oasis:names:tc:opendocument:xmlns:office:1.0\" "
           "xmlns:style=\"urn:oasis:names:tc:opendocument:xmlns:style:1.0\" "
           "xmlns:text=\"urn:oasis:names:tc:opendocument:xmlns:text:1.0\" "
           "xmlns:fo=\"urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0\" "
           "xmlns:svg=\"urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0\" "
           "office:version=\"1.3\">"
           "<office:font-face-decls>"
           "<style:font-face style:name=\"Liberation Sans\" svg:font-family=\"'Liberation Sans'\" "
           "style:font-family-generic=\"swiss\" style:font-pitch=\"variable\"/>"
           "<style:font-face style:name=\"Liberation Mono\" svg:font-family=\"'Liberation Mono'\" "
           "style:font-family-generic=\"modern\" style:font-pitch=\"fixed\"/>"
           "<style:font-face style:name=\"DejaVu Sans\" svg:font-family=\"'DejaVu Sans'\" "
           "style:font-family-generic=\"swiss\" style:font-pitch=\"variable\"/>"
           "</office:font-face-decls>"
           "<office:styles>"
           "<style:default-style style:family=\"paragraph\"><style:text-properties style:font-name=\"Liberation Sans\" "
           "fo:font-size=\"10.5pt\" fo:language=\"en\" fo:country=\"US\"/></style:default-style>"
           "<style:style style:name=\"Standard\" style:family=\"paragraph\" style:class=\"text\"/>"
           "<style:style style:name=\"Text_20_body\" style:display-name=\"Text body\" style:family=\"paragraph\" "
           "style:parent-style-name=\"Standard\" style:class=\"text\"><style:paragraph-properties "
           "fo:margin-top=\"0pt\" fo:margin-bottom=\"5pt\" fo:line-height=\"125%\"/></style:style>"
           "<style:style style:name=\"List_20_Item\" style:display-name=\"List Item\" style:family=\"paragraph\" "
           "style:parent-style-name=\"Standard\" style:class=\"list\"><style:paragraph-properties "
           "fo:margin-top=\"0pt\" fo:margin-bottom=\"2pt\" fo:line-height=\"125%\"/></style:style>"
           "<style:style style:name=\"Heading\" style:family=\"paragraph\" style:parent-style-name=\"Standard\" "
           "style:next-style-name=\"Text_20_body\" style:class=\"text\"/>" + heads +
           "<style:style style:name=\"Quotations\" style:family=\"paragraph\" style:parent-style-name=\"Standard\" "
           "style:class=\"html\"><style:paragraph-properties fo:margin-left=\"14pt\" fo:margin-top=\"3pt\" "
           "fo:margin-bottom=\"6pt\" style:contextual-spacing=\"true\" fo:padding-left=\"8pt\" fo:border-left=\"2.5pt solid #cccccc\" "
           "fo:border-right=\"none\" fo:border-top=\"none\" fo:border-bottom=\"none\"/><style:text-properties "
           "fo:font-style=\"italic\" fo:color=\"#5e5c64\"/></style:style>"
           "<style:style style:name=\"Preformatted_20_Text\" style:display-name=\"Preformatted Text\" "
           "style:family=\"paragraph\" style:parent-style-name=\"Standard\" style:class=\"html\">"
           "<style:paragraph-properties fo:margin-top=\"6pt\" fo:margin-bottom=\"8pt\" "
           "style:contextual-spacing=\"true\" fo:background-color=\"#f2f2f2\" fo:padding-left=\"6pt\"/><style:text-properties "
           "style:font-name=\"Liberation Mono\" fo:font-size=\"9pt\"/></style:style>"
           "<style:style style:name=\"Horizontal_20_Line\" style:display-name=\"Horizontal Line\" "
           "style:family=\"paragraph\" style:parent-style-name=\"Standard\" style:class=\"html\">"
           "<style:paragraph-properties fo:margin-top=\"0pt\" fo:margin-bottom=\"8pt\" "
           "fo:border-bottom=\"0.6pt solid #c0c0c0\" fo:padding=\"0pt\" fo:border-left=\"none\" "
           "fo:border-right=\"none\" fo:border-top=\"none\" style:join-border=\"false\"/><style:text-properties fo:font-size=\"6pt\"/>"
           "</style:style>"
           "<text:list-style style:name=\"LB\" style:display-name=\"jot bullets\">" +
           list_levels_bullet({"•", "◦", "▪"}, nullptr) + "</text:list-style>"
           "<text:list-style style:name=\"LN\" style:display-name=\"jot numbers\">" + list_levels_number() +
           "</text:list-style>"
           "<text:list-style style:name=\"LT\" style:display-name=\"jot todos\">" +
           list_levels_bullet({"☐"}, "DejaVu Sans") + "</text:list-style>"
           "<text:list-style style:name=\"LD\" style:display-name=\"jot todos done\">" +
           list_levels_bullet({"☑"}, "DejaVu Sans") + "</text:list-style>"
           "</office:styles>"
           "<office:automatic-styles><style:page-layout style:name=\"pm1\"><style:page-layout-properties "
           "fo:page-width=\"" + pt(page.width_pt) + "\" fo:page-height=\"" + pt(page.height_pt) +
           "\" style:print-orientation=\"portrait\" fo:margin-top=\"" + pt(page.margin_pt) +
           "\" fo:margin-bottom=\"" + pt(page.margin_pt) + "\" fo:margin-left=\"" + pt(page.margin_pt) +
           "\" fo:margin-right=\"" + pt(page.margin_pt) + "\"/></style:page-layout></office:automatic-styles>"
           "<office:master-styles><style:master-page style:name=\"Standard\" style:page-layout-name=\"pm1\"/>"
           "</office:master-styles></office:document-styles>";
}

}  // namespace

OdtResult odt_document(const std::vector<PaperBlock>& blocks, const std::string& title,
                       const std::string& attach_dir, const ImageSize& size, const OdtPage& page,
                       std::int64_t when) {
    OdtResult r;
    std::vector<ZipEntry> pics;
    const std::string content =
        odt_content_xml(blocks, attach_dir, size, page.width_pt - 2 * page.margin_pt, &pics, &r.problems);
    const std::string meta =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<office:document-meta xmlns:office=\"urn:oasis:names:tc:opendocument:xmlns:office:1.0\" "
        "xmlns:meta=\"urn:oasis:names:tc:opendocument:xmlns:meta:1.0\" "
        "xmlns:dc=\"http://purl.org/dc/elements/1.1/\" office:version=\"1.3\"><office:meta>"
        "<meta:generator>jot</meta:generator><dc:title>" + xml(title) + "</dc:title></office:meta>"
        "</office:document-meta>";
    std::string manifest =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<manifest:manifest xmlns:manifest=\"urn:oasis:names:tc:opendocument:xmlns:manifest:1.0\" "
        "manifest:version=\"1.3\">"
        "<manifest:file-entry manifest:full-path=\"/\" manifest:version=\"1.3\" "
        "manifest:media-type=\"application/vnd.oasis.opendocument.text\"/>"
        "<manifest:file-entry manifest:full-path=\"content.xml\" manifest:media-type=\"text/xml\"/>"
        "<manifest:file-entry manifest:full-path=\"styles.xml\" manifest:media-type=\"text/xml\"/>"
        "<manifest:file-entry manifest:full-path=\"meta.xml\" manifest:media-type=\"text/xml\"/>";
    for (const auto& p : pics)
        manifest += "<manifest:file-entry manifest:full-path=\"" + p.name + "\" manifest:media-type=\"" +
                    mime_of(p.name) + "\"/>";
    manifest += "</manifest:manifest>";

    std::vector<ZipEntry> entries;
    entries.push_back({"mimetype", "application/vnd.oasis.opendocument.text"});
    entries.push_back({"META-INF/manifest.xml", manifest});
    entries.push_back({"content.xml", content});
    entries.push_back({"styles.xml", styles_xml(page)});
    entries.push_back({"meta.xml", meta});
    for (auto& p : pics) entries.push_back(std::move(p));
    r.bytes = zip_store(entries, when);
    return r;
}

}  // namespace jot::core
