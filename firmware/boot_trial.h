#pragma once
#include <atomic>
#include <cstdint>

namespace DesktopOta {
// The app reports readiness, but only the LVGL task advances the observation window.
// A startup panic during the first idle layout must leave the image unconfirmed.
class BootTrial {
public:
    void Begin() { state_=Waiting; }
    void Connected() {
        State expected=Waiting;
        state_.compare_exchange_strong(expected,Observing);
    }
    bool Pending() const { return state_!=Inactive; }
    bool Expire() {
        State prior=state_.load();
        while (prior!=Inactive && prior!=Expired) {
            if (state_.compare_exchange_weak(prior,Expired)) return true;
        }
        return false;
    }
    bool Tick(uint32_t now, bool idle) {
        if (state_!=Observing) return false;
        if (!started_ && !idle) return false;
        if (!started_ || now-last_>2000) {
            started_=true;
            since_=now;
        }
        last_=now;
        if (now-since_<20000) return false;
        State expected=Observing;
        return state_.compare_exchange_strong(expected,Queued);
    }
    bool Claim() {
        State expected=Queued;
        return state_.compare_exchange_strong(expected,Inactive);
    }
private:
    enum State { Inactive, Waiting, Observing, Queued, Expired };
    std::atomic<State> state_{Inactive};
    bool started_=false;
    uint32_t since_=0, last_=0;
};
}
