#include "../boot_trial.h"
#include <initializer_list>
#include <cassert>
#include <cstdio>

int main() {
    using DesktopOta::BootTrial;
    BootTrial stable;
    stable.Connected();
    assert(!stable.Pending() && !stable.Tick(0,true) && !stable.Claim());
    for (uint32_t start : {0u, UINT32_MAX-4000u}) {
        BootTrial trial;
        trial.Begin();
        assert(trial.Pending() && !trial.Tick(start,true) && !trial.Claim());
        trial.Connected();
        assert(!trial.Tick(start,false));
        for (unsigned ms=0;ms<20000;ms+=200) {
            assert(!trial.Tick(start+ms,ms<500));
            trial.Connected();
            assert(!trial.Claim());
        }
        assert(trial.Tick(start+20000,true));
        assert(!trial.Tick(start+20200,true));
        assert(trial.Claim() && !trial.Claim() && !trial.Pending() && !trial.Expire());
    }
    BootTrial stalled;
    stalled.Begin();
    stalled.Connected();
    for (unsigned i=0;i<20000;i+=200) assert(!stalled.Tick(i,true));
    for (unsigned i=30000;i<50000;i+=200) assert(!stalled.Tick(i,true));
    assert(stalled.Tick(50000,true) && stalled.Expire() && !stalled.Claim());
    BootTrial offline;
    offline.Begin();
    assert(offline.Expire());
    offline.Connected();
    assert(!offline.Tick(190000,true) && !offline.Claim());
    puts("PASS startup, premature confirmation, late/duplicate protocol, stall, timeout and wrap");
}
