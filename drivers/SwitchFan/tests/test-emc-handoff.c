/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdio.h>
#include "integration/switch-lite/windows/SwitchFan/src/t214/emc_gpu_vote.h"
#include "../src/t214/emc_handoff.h"

int main(void)
{
    LITE_EMC_HANDOFF h = {LITE_EMC_HANDOFF_MAGIC, 1, sizeof(h),
        0x2120, 0x83, 7, 0x40028fc0, 1659, 1675};
    assert(LiteEmcHandoffValid(&h));
    assert(LiteEmcMailRegion(h.MailAddress) == LITE_EMC_REGION_IRAM);
    h.MailAddress = LITE_EMC_IRAM_BASE;
    assert(LiteEmcHandoffValid(&h));
    h.MailAddress = LITE_EMC_IRAM_BASE + LITE_EMC_IRAM_SIZE - 128u;
    assert(LiteEmcHandoffValid(&h));
    h.MailAddress += 4u;
    assert(!LiteEmcHandoffValid(&h));
    h.MailAddress = LITE_EMC_MAIL_BASE + LITE_EMC_MAIL_SIZE - 128u;
    assert(LiteEmcHandoffValid(&h));
    assert(LiteEmcMailRegion(h.MailAddress) == LITE_EMC_REGION_DRAM);
    h.MailAddress += 4u;
    assert(!LiteEmcHandoffValid(&h));
    h.MailAddress = LITE_EMC_MAIL_BASE + 1u;
    assert(!LiteEmcHandoffValid(&h));
    h.MailAddress = 0xfffffffcu;
    assert(!LiteEmcHandoffValid(&h));
    h.MailAddress = 0x40028fc0;
    h.Channel = 0;
    assert(!LiteEmcHandoffValid(&h));
    h.Channel = 7;
    h.Magic = 0;
    assert(!LiteEmcHandoffValid(&h));
    /* A pending failed raise cannot acknowledge a later stop/release vote.
     * Retain the existing guard until BPMP has confirmed the clock is down. */
    struct tg_emc_gpu_vote vote = {0};
    assert(tg_emc_gpu_request(&vote,740000,false));
    const uint32_t raised = vote.request;
    assert(!tg_emc_gpu_ack(&vote,raised,735000,true));
    assert(tg_emc_gpu_ack(&vote,raised,740000,true));
    assert(!tg_emc_gpu_request(&vote,0,false));
    assert(tg_emc_gpu_request(&vote,0,true) && !vote.guard_uv);
    vote.failed=vote.request;
    assert(!tg_emc_gpu_ack(&vote,vote.failed,740000,true));
    assert(!tg_emc_gpu_ack(&vote,raised,740000,true));
    puts("PASS: IRAM/DRAM EMC handoff, bounds, alignment and channel ownership (host only)");
    return 0;
}
