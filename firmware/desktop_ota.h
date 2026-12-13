#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

namespace DesktopOta {
enum class Phase { Checking, Ready, Current, Download, Waiting, Write, Verify, Restart, Paused, Error };

struct Status {
    Status() = default;
    Status(std::string text, bool update, bool working)
        : message(std::move(text)), ready(update), busy(working) {}

    std::string message;
    bool ready = false;
    bool busy = false;
    Phase phase = Phase::Error;
    std::string source;
    std::string target;
    size_t done = 0;
    size_t total = 0;
    size_t rate = 0;
};

class BackgroundNetwork {
public:
    BackgroundNetwork();
    ~BackgroundNetwork();
    BackgroundNetwork(const BackgroundNetwork&) = delete;
    BackgroundNetwork& operator=(const BackgroundNetwork&) = delete;
    explicit operator bool() const { return active_; }
private:
    bool active_ = false;
};

void Check();
void Install();
bool Installing();
Status GetStatus();
void StartBootCheck();
void ProtocolReady();
bool BootCheckDue(uint32_t now, bool idle);
void ConfirmBoot();
}
