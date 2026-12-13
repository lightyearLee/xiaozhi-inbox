#include "../radio_policy.h"
#include <cassert>
#include <cstdio>
int main() {
    using namespace RadioPolicy;
    Refill r;
    assert(!r.Ready(159,50000,false) && r.Ready(160,0,false));
    int64_t now=18040000;
    for (unsigned t : {4000u,8000u,12000u,12000u}) {
        r.Underrun(now);
        assert(r.target==t && !r.Ready(480,t-481,false));
        assert(r.Ready(480,t-480,false) && r.Ready(0,0,true));
        assert(r.Ready(480,192*1024*1000/16000,false));
        now+=26880000;
    }
    r.Underrun(now+60000001);
    assert(r.target==4000);
    // A replay of the measured 32.697-second receive pause, with and without prefill.
    constexpr unsigned pause=32697;
    assert((ReadRetries(45000)+1)*ReadMs>pause);
    assert(Adjustment(45000)==0 && Adjustment(60001)<0);
    for (unsigned initial : {StartMs,45000u}) {
        int buffer=initial;
        for(unsigned t=0;t<pause;++t) --buffer;
        assert((buffer<0)==(initial==StartMs));
        printf("Gap %u ms, starting reserve %u ms, margin %d ms\n",pause,initial,buffer);
    }
    puts("PASS refill, EOF, reserve, repeated loss, MP3 minimum cache");
}
