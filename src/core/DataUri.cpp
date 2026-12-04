#include "core/DataUri.hpp"

#include <cctype>

namespace jot::core {

namespace {

std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

int b64(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-') return 62;   // standard and URL-safe
    if (c == '/' || c == '_') return 63;
    return -1;
}

int hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool unbase64(const std::string& in, std::size_t from, std::string& out) {
    out.clear();
    out.reserve((in.size() - from) * 3 / 4);
    unsigned acc = 0;
    int bits = 0;
    for (std::size_t i = from; i < in.size(); ++i) {
        const char c = in[i];
        if (c == '=') break;                                    // padding: the end
        if (std::isspace(static_cast<unsigned char>(c))) continue;
        const int v = b64(c);
        if (v < 0) return false;                                // not base64 at all
        acc = (acc << 6) | static_cast<unsigned>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((acc >> bits) & 0xFF));
        }
    }
    return !out.empty();
}

std::string unpercent(const std::string& in, std::size_t from) {
    std::string out;
    out.reserve(in.size() - from);
    for (std::size_t i = from; i < in.size(); ++i) {
        if (in[i] == '%' && i + 2 < in.size() && hex(in[i + 1]) >= 0 && hex(in[i + 2]) >= 0) {
            out.push_back(static_cast<char>(hex(in[i + 1]) * 16 + hex(in[i + 2])));
            i += 2;
        } else {
            out.push_back(in[i]);
        }
    }
    return out;
}

}  // namespace

bool is_data_uri(const std::string& target) {
    std::size_t i = 0;
    while (i < target.size() && std::isspace(static_cast<unsigned char>(target[i]))) ++i;
    return target.size() - i >= 5 && lower(target.substr(i, 5)) == "data:";
}

bool decode_data_uri(const std::string& target, DataUri& out) {
    out = DataUri{};
    if (!is_data_uri(target)) return false;
    const std::size_t start = target.find(':') + 1;
    const std::size_t comma = target.find(',', start);
    if (comma == std::string::npos) return false;

    // The header: a media type, then ;params, one of which may be base64.
    const std::string head = lower(target.substr(start, comma - start));
    bool base64 = false;
    std::size_t p = 0;
    bool first = true;
    while (p <= head.size()) {
        std::size_t semi = head.find(';', p);
        std::string part = head.substr(p, semi == std::string::npos ? std::string::npos : semi - p);
        while (!part.empty() && std::isspace(static_cast<unsigned char>(part.back()))) part.pop_back();
        while (!part.empty() && std::isspace(static_cast<unsigned char>(part.front()))) part.erase(0, 1);
        if (first) { if (part.find('/') != std::string::npos) out.mime = part; first = false; }
        else if (part == "base64") base64 = true;
        if (semi == std::string::npos) break;
        p = semi + 1;
    }

    if (base64) return unbase64(target, comma + 1, out.bytes);
    out.bytes = unpercent(target, comma + 1);
    return !out.bytes.empty();
}

std::string data_uri_ext(const std::string& mime) {
    if (mime == "image/png")                         return ".png";
    if (mime == "image/jpeg" || mime == "image/jpg") return ".jpg";
    if (mime == "image/gif")                         return ".gif";
    if (mime == "image/svg+xml")                     return ".svg";
    if (mime == "image/webp")                        return ".webp";
    if (mime == "image/bmp")                         return ".bmp";
    if (mime == "image/tiff")                        return ".tif";
    return {};
}

}  // namespace jot::core
