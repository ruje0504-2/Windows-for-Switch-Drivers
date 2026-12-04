/* SPDX-License-Identifier: ISC */
#ifndef SWIFI_WINDOWS_FIRMWARE_EVENTS_H
#define SWIFI_WINDOWS_FIRMWARE_EVENTS_H

#include "../core/msgbuf_control.h"
#include "../core/WifiEscan.h"

typedef struct SWIFI_LINK_EVENT {
    uint32_t Type, Status, Reason;
    uint16_t Flags;
} SWIFI_LINK_EVENT;

static inline int SwifiDecodeLinkEvent(const swifi_event_completion *e, SWIFI_LINK_EVENT *event)
{
    const uint8_t *p = e->data;
    if (e->firmware_status || e->ifidx || !p || e->length < 72 || p[12] != 0x88 || p[13] != 0x6c ||
        p[19] || p[20] != 0x10 || p[21] != 0x18 || p[22] || p[23] != 1 || p[70] ||
        SwifiScanBe32(p + 44) > e->length - 72u) return 0;
    event->Flags = (uint16_t)(p[26] << 8 | p[27]);
    event->Type = SwifiScanBe32(p + 28);
    event->Status = SwifiScanBe32(p + 32);
    event->Reason = SwifiScanBe32(p + 36);
    return 1;
}

typedef struct SWIFI_SCAN SWIFI_SCAN;
typedef struct SWIFI_JOIN SWIFI_JOIN;
uint8_t SwifiScanFirmwareEvent(SWIFI_SCAN *scan, const swifi_event_completion *event);
uint8_t SwifiJoinEvent(SWIFI_JOIN *join, const swifi_event_completion *event);

/* The control-ring worker retains the DMA buffer across both calls. Escan
 * claims its own notifications. The association state machine consumes
 * SET_SSID, link loss, deauthentication and roam events on the same ring. */
static inline uint8_t SwifiRouteFirmwareEvent(SWIFI_SCAN *scan, SWIFI_JOIN *join,
    const swifi_event_completion *event)
{
    if (!event || event->firmware_status || event->ifidx)
        return 0;
    if (SwifiScanFirmwareEvent(scan, event))
        return 1;
    return SwifiJoinEvent(join, event);
}
#endif
