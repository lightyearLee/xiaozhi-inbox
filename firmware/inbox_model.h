#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct DeskMessage {
    std::string id, title, text;
    bool operator==(const DeskMessage& that) const {
        return id == that.id && title == that.title && text == that.text;
    }
};

namespace DeskInbox {
inline constexpr size_t MaxPending = 64;
inline constexpr size_t MaxSeen = 100;

struct State {
    std::vector<DeskMessage> current, pending;
    std::vector<std::string> seen;
};

inline bool Contains(const std::vector<DeskMessage>& list, const std::string& id) {
    return std::any_of(list.begin(), list.end(), [&](const DeskMessage& item) { return item.id == id; });
}

inline bool Merge(State& state, std::vector<DeskMessage> incoming, size_t& added) {
    const auto previous_pending = state.pending.size();
    added = 0;
    for (const auto& item : incoming) {
        const auto old = std::find_if(state.pending.begin(), state.pending.end(),
                                      [&](const DeskMessage& message) { return message.id == item.id; });
        if (old != state.pending.end()) *old = item;
        else if (!Contains(state.current, item.id) &&
                 std::find(state.seen.begin(), state.seen.end(), item.id) == state.seen.end()) {
            if (state.pending.size() >= MaxPending) return false;
            state.pending.push_back(item);
        }
    }
    added = state.pending.size() - previous_pending;
    state.current = std::move(incoming);
    return true;
}

inline bool Confirm(State& state, const std::string& id) {
    if (state.pending.empty() || state.pending.front().id != id) return false;
    state.seen.erase(std::remove(state.seen.begin(), state.seen.end(), id), state.seen.end());
    state.seen.push_back(id);
    if (state.seen.size() > MaxSeen) state.seen.erase(state.seen.begin(), state.seen.end() - MaxSeen);
    state.pending.erase(state.pending.begin());
    return true;
}

// Count UTF-8 bytes while rejecting overlong, surrogate and out-of-range scalars.
inline size_t CodePoint(const char* data, size_t size, uint32_t& value) {
    if (!size) return 0;
    const auto first = static_cast<uint8_t>(*data);
    if (first < 0x80) {
        value = first;
        return first ? 1 : 0;
    }
    if (first < 0xc2 || first > 0xf4) return 0;
    const size_t count = first <= 0xdf ? 2 : first <= 0xef ? 3 : 4;
    if (count > size) return 0;
    value = first & (0x7f >> count);
    for (size_t i = 1; i < count; ++i) {
        const auto ch = static_cast<uint8_t>(data[i]);
        if ((ch & 0xc0) != 0x80) return 0;
        value = (value << 6) | (ch & 0x3f);
    }
    const uint32_t minimum = count == 2 ? 0x80 : count == 3 ? 0x800 : 0x10000;
    return value >= minimum && value <= 0x10ffff && !(value >= 0xd800 && value <= 0xdfff) ? count : 0;
}

inline bool ValidUtf8(const std::string& text) {
    for (size_t pos = 0; pos < text.size();) {
        uint32_t scalar = 0;
        const auto advance = CodePoint(text.data() + pos, text.size() - pos, scalar);
        if (!advance) return false;
        pos += advance;
    }
    return true;
}
}
