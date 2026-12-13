#pragma once
#include <algorithm>
#include <cstdint>
namespace RadioPolicy {
constexpr unsigned StartMs=3400;
constexpr unsigned ReadMs=5000;
constexpr unsigned BackgroundMs=12000;
inline unsigned ReadRetries(unsigned ms) {
    // At low reserve give a live socket another chance instead of an immediate TLS restart.
    return ms>=40000 ? 7 : ms>=15000 ? 3 : 1;
}
inline int Adjustment(unsigned ms) {
    if (ms<8000) return 25;
    if (ms<20000) return 18;
    if (ms<45000) return 10;
    return ms>60000 ? -10 : 0;
}
struct Refill {
    unsigned target=0;
    int64_t previous=0;
    void Underrun(int64_t us) {
        target=(!target || us-previous>60000000) ? 4000 : std::min(12000u,target+4000);
        previous=us;
    }
    bool Ready(unsigned pcm,unsigned input,bool finished) const {
        return finished || (pcm>=160 && pcm+input>=target);
    }
};
}
