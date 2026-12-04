/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SWITCHFAN_CADENCE_H
#define SWITCHFAN_CADENCE_H
#include <stdint.h>
enum sw_fan_band { SwFanCool, SwFanNormal, SwFanHot, SwFanCritical };
struct sw_fan_cadence {
    enum sw_fan_band band;
    unsigned down_samples;
};
static inline unsigned sw_fan_period(enum sw_fan_band band)
{
    const unsigned ms[] = {4000, 4000, 1000, 1000};
    return ms[band];
}
static inline uint8_t sw_fan_conversion(enum sw_fan_band band)
{
    const uint8_t rate[] = {0x02, 0x02, 0x04, 0x05};
    return rate[band];
}
static inline void sw_fan_cadence_sample(struct sw_fan_cadence *s, unsigned temp,
                                         int valid, int busy, int cool_allowed)
{
    enum sw_fan_band next = SwFanNormal;
    if (!valid || temp >= 75) next = SwFanCritical;
    else if (busy || temp >= 65) next = SwFanHot;
    else if (cool_allowed && temp <= 55) next = SwFanCool;
    if (next < s->band) {
        const unsigned exit_temp[] = {0, 52, 62, 72};
        if (temp > exit_temp[s->band]) { s->down_samples = 0; return; }
        if (++s->down_samples < 2) return;
        /* Require the full cool entry hysteresis even when skipping Normal. */
        if (next == SwFanCool && temp > 52) next = SwFanNormal;
    }
    s->band = next;
    s->down_samples = 0;
}
#endif
