/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <stdio.h>
#include "../src/fan_cadence.h"
int main(void)
{
    struct sw_fan_cadence c = {.band=SwFanNormal};
    for(unsigned i=0;i<2;++i) sw_fan_cadence_sample(&c,52,1,0,1);
    assert(c.band==SwFanCool && sw_fan_period(c.band)==4000 && sw_fan_conversion(c.band)==2);
    assert(sw_fan_period(c.band) < 5000); /* frozen event freshness */
    sw_fan_cadence_sample(&c,56,1,0,1);
    assert(c.band==SwFanNormal && sw_fan_period(c.band)==4000 && sw_fan_conversion(c.band)==2);
    sw_fan_cadence_sample(&c,44,1,1,1);
    assert(c.band==SwFanHot && sw_fan_period(c.band)==1000 && sw_fan_conversion(c.band)==4);
    for(unsigned i=0;i<4;++i) sw_fan_cadence_sample(&c,63,1,0,1);
    assert(c.band==SwFanHot);
    sw_fan_cadence_sample(&c,62,1,0,1); assert(c.band==SwFanHot);
    sw_fan_cadence_sample(&c,62,1,0,1); assert(c.band==SwFanNormal);
    sw_fan_cadence_sample(&c,65,1,0,0); assert(c.band==SwFanHot);
    sw_fan_cadence_sample(&c,75,1,0,1);
    assert(c.band==SwFanCritical && sw_fan_conversion(c.band)==5 && sw_fan_period(c.band)==1000);
    sw_fan_cadence_sample(&c,73,1,0,0); assert(c.band==SwFanCritical);
    for(unsigned i=0;i<2;++i) sw_fan_cadence_sample(&c,60,1,0,0);
    assert(c.band==SwFanNormal);
    sw_fan_cadence_sample(&c,0,0,0,0); assert(c.band==SwFanCritical);
    puts("PASS TMP451 conversion rates, event escalation, thermal thresholds, hysteresis and failure");
}
