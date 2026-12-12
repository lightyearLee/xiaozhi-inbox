#pragma once
#include <atomic>
#include <cstdint>
#include <esp_timer.h>

namespace DeskNetworkNotice {
inline std::atomic<const char*> message{nullptr};
inline std::atomic<uint32_t> shown_ms{0};

inline uint32_t NowMs() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }

// Notices are fixed string literals. Never store server or access point data here.
inline void Show(const char* notice) {
    shown_ms.store(NowMs());
    message.store(notice);
}

inline const char* Current() {
    const auto* notice = message.load();
    return notice && NowMs() - shown_ms.load() < 2500 ? notice : nullptr;
}
}
