#pragma once
#include <charconv>
#include <cstddef>
#include <string_view>

namespace OtaRange {
inline bool ReadNumber(std::string_view& text, size_t& n) {
    const auto result = std::from_chars(text.data(), text.data() + text.size(), n);
    if (result.ec != std::errc{}) return false;
    text.remove_prefix(result.ptr - text.data());
    return true;
}

inline bool Consume(std::string_view& text, std::string_view token) {
    if (text.substr(0, token.size()) != token) return false;
    text.remove_prefix(token.size());
    return true;
}

// The requested offset and signed length are authoritative.
inline bool Match(std::string_view header, size_t offset, size_t length, size_t& end) {
    size_t first = 0, last = 0, total = 0;
    if (!Consume(header, "bytes ") || !ReadNumber(header, first) || !Consume(header, "-") ||
        !ReadNumber(header, last) || !Consume(header, "/") || !ReadNumber(header, total) ||
        !header.empty() || first != offset || total != length || last < first || last >= total) return false;
    end = last + 1;
    return true;
}

inline size_t EndOfChunk(size_t offset, size_t length, size_t chunk) {
    return length - offset < chunk ? length : offset + chunk;
}
}
