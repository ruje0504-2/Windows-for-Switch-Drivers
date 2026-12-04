/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <stdio.h>
#include "integration/switch-lite/windows/SwitchFan/src/t214/emc_gpu_vote.h"

int main(void)
{
    const uint64_t windows[] = {20000000, 30000000, 60000000};
    for (unsigned i = 0; i < 3; ++i) {
        uint64_t w = windows[i], stamp = 71;
        for (uint64_t t = stamp; t <= stamp + w + 2; t += (t == stamp ? w - 1 : 1)) {
            assert(tg_emc_gpu_consumer_live(stamp,t,w,false) == (t - stamp <= w));
        }
        assert(!tg_emc_gpu_consumer_live(0,stamp,w,true));
        assert(tg_emc_gpu_consumer_live(stamp,stamp+w+1,w,true));
        assert(!tg_emc_gpu_consumer_live(stamp,stamp-1,w,false));
    }
    assert(tg_emc_gpu_wait_live(true,1,0,UINT64_MAX));
    assert(!tg_emc_gpu_wait_live(true,0,0,0));
    assert(tg_emc_gpu_wait_live(true,0,1,30000001));
    assert(!tg_emc_gpu_wait_live(true,0,1,30000002));
    assert(!tg_emc_gpu_wait_live(false,1,100,100));
    puts("PASS legacy and WAIT liveness, ABI gate, 3-second grace and suspend");
}
