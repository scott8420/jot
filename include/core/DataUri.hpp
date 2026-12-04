#pragma once
#include <string>

// ─────────────────────────────────────────────────────────────────────────────
// core/DataUri -- s078b. A picture that lives INSIDE the note text:
//
//     ![Zig-zag endpaper](data:image/svg+xml;base64,PHN2Zy...)
//
// Imports and pastes bring these in (Scott, Dec 4: "jot should be able to draw
// embedded images"). Until s078b every picture went through the attachment
// resolver, which has no answer for a target that is not a file name, so the
// marks -- a screenful of base64 -- were all that showed.
//
// GTK-free so the decode is under the selftest: what comes out is handed to an
// image loader, and a decode that quietly drops a byte is a picture that does
// not draw with nothing to say why.
//
// RFC 2397:  data:[<mediatype>][;base64],<data>
//   * no ;base64 -> the payload is percent-encoded text (a hand-written SVG)
//   * base64 is read TOLERANTLY -- spaces and newlines are skipped (a long
//     line wrapped by some editor), and both the standard and URL-safe
//     alphabets are taken.
// ─────────────────────────────────────────────────────────────────────────────
namespace jot::core {

struct DataUri {
    std::string mime;    // "image/svg+xml"; lower-cased, parameters dropped; "" when not given
    std::string bytes;   // the decoded payload
};

// Cheap: does the target START like one? (case-insensitive "data:")
bool is_data_uri(const std::string& target);

// The whole decode. False = not a data URI, or a payload that does not decode.
bool decode_data_uri(const std::string& target, DataUri& out);

// A file extension for a picture of that type, with the dot: ".png", ".svg"...
// "" for a type jot does not know -- the caller decides what that means.
std::string data_uri_ext(const std::string& mime);

}  // namespace jot::core
