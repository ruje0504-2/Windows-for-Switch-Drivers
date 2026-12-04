/* SPDX-License-Identifier: ISC */
#include "../windows/firmware_events.h"
#include "../core/rx_metadata.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void VOID;
typedef uint8_t UCHAR, UINT8, BOOLEAN;
typedef uint16_t UINT16, USHORT;
typedef uint32_t ULONG, WDI_ASSOC_STATUS;
typedef int32_t LONG, NTSTATUS;
typedef uint64_t ULONGLONG;
typedef unsigned KIRQL;
#define TRUE 1
#define FALSE 0
#define NT_SUCCESS(s) ((s) >= 0)
#define STATUS_SUCCESS 0
#define STATUS_NOT_SUPPORTED (-1)
#define STATUS_NOT_FOUND (-2)
#define MAXUSHORT UINT16_MAX
#define RtlEqualMemory(a,b,n) (!memcmp(a,b,n))
#define RtlCopyMemory memcpy
enum { WDI_ASSOC_STATUS_SUCCESS, WDI_ASSOC_STATUS_PEER_DEAUTHENTICATED = 13,
    WDI_ASSOC_STATUS_PEER_DISASSOCIATED = 14, WDI_ASSOC_STATUS_DISASSOCIATE_UNABLE_TO_MAINTAIN = 61 };
enum { WDI_INDICATION_DISASSOCIATION, WDI_INDICATION_LINK_STATE_CHANGE, SwifiLinkRefreshFailed };
typedef struct { UCHAR Address[6]; } mac;
typedef struct { UCHAR *pElements; ULONG ElementCount; } blob;
typedef struct {
    struct { mac MacAddress; WDI_ASSOC_STATUS DisassociationWABIReason; } DisconnectIndicationParameters;
    struct { BOOLEAN DeauthFrame_IsPresent, DisassociationFrame_IsPresent; } Optional;
    blob DeauthFrame, DisassociationFrame;
} WDI_INDICATION_DISASSOCIATION_PARAMETERS;
typedef struct { struct {
    mac PeerMACAddress; ULONG TxLinkSpeed, RxLinkSpeed; UCHAR LinkQuality;
} LinkStateChangeParameters; } WDI_INDICATION_LINK_STATE_CHANGE_PARAMETERS;
typedef struct { ULONG Reserved; } WDI_MESSAGE_HEADER;
typedef struct { BOOLEAN Enabled, Associated, SampleValid; LONG SampleDbm; ULONGLONG SampleTime; UCHAR Peer[6]; } data;
typedef struct { struct { int ProtocolLock; } Hw; data Data; void *Station; unsigned Report; } SWIFI_DEVICE;
struct SWIFI_JOIN {
    SWIFI_DEVICE *Owner; int *Lock, Tlv; BOOLEAN Online, Poisoned, Leaving, Announced;
    struct { UCHAR Peer[6]; } *Active;
    struct { BOOLEAN Running; } *Control;
    ULONG Port, PeerPort, TxKbps, RxKbps, IndicatedTx, IndicatedRx; LONG IndicatedQuality;
};
typedef struct { SWIFI_JOIN *Join; } LINK_WORK, *WDFWORKITEM;
#define LinkWorkContext(w) (w)
static ULONGLONG KeQueryInterruptTime(void) { return 100000000; }
static void KeAcquireSpinLock(int *l, KIRQL *k) { assert(!*l); ++*l; *k = 0; }
static void KeReleaseSpinLock(int *l, KIRQL k) { assert(*l == 1 && !k); --*l; }
static void WdfWaitLockAcquire(int *l, void *timeout) { assert(!timeout && !*l); ++*l; }
static void WdfWaitLockRelease(int *l) { assert(*l == 1); --*l; }
static void SwifiReportCount(unsigned *r, ULONG which) { assert(which == SwifiLinkRefreshFailed); ++*r; }
static ULONG failed_command, calls, fail_indication, media, indicated;
static NTSTATUS SwifiFirmwareLinkQuery(void *c, ULONG cmd, void *buffer, USHORT len, USHORT *n, void *error)
{
    assert(c && !error); ++calls;
    if (cmd == failed_command) return -10;
    if (cmd == 262) return STATUS_NOT_SUPPORTED; /* Exercise the rate fallback. */
    if (cmd == 12) { assert(len == 4); *(ULONG *)buffer = 100; }
    else { assert(cmd == 127 && len == 12); *(LONG *)buffer = -50; }
    *n = 4; return 0;
}
static void MediaState(SWIFI_JOIN *j, BOOLEAN connected) { assert(connected && !j->Owner->Hw.ProtocolLock); ++media; }
static ULONG expect_status, expect_reason;
static const UCHAR peer[6] = {2,1,2,3,4,5};
static NTSTATUS GenerateWdiIndicationDisassociationFromIhv(WDI_INDICATION_DISASSOCIATION_PARAMETERS *p,
    size_t hdr, int *tlv, ULONG *length, UINT8 **out)
{
    assert(hdr == sizeof(WDI_MESSAGE_HEADER) && tlv);
    assert(!memcmp(peer,p->DisconnectIndicationParameters.MacAddress.Address,6));
    assert(p->DisconnectIndicationParameters.DisassociationWABIReason == expect_status);
    assert(p->Optional.DeauthFrame_IsPresent == (expect_reason && expect_status == 13));
    assert(p->Optional.DisassociationFrame_IsPresent == (expect_reason && expect_status == 14));
    if (expect_reason) {
        blob body = expect_status == 13 ? p->DeauthFrame : p->DisassociationFrame;
        assert(body.ElementCount == 2 && SwifiScanLe16(body.pElements) == expect_reason);
    }
    *out = malloc(hdr); *length = (ULONG)hdr; return 0;
}
static NTSTATUS GenerateWdiIndicationLinkStateChangeFromIhv(WDI_INDICATION_LINK_STATE_CHANGE_PARAMETERS *p,
    size_t hdr, int *tlv, ULONG *length, UINT8 **out)
{
    assert(tlv && p->LinkStateChangeParameters.TxLinkSpeed == 50000 && p->LinkStateChangeParameters.RxLinkSpeed == 42000);
    *out = malloc(hdr); *length = (ULONG)hdr; return 0;
}
static NTSTATUS Indicate(SWIFI_JOIN *j, UINT16 id, UINT8 *out, ULONG n)
{
    assert(j && out && n == sizeof(WDI_MESSAGE_HEADER)); (void)id; ++indicated;
    return fail_indication ? -3 : 0;
}
#define FreeGenerated free
#include "link-under-test.inc"

int main(void)
{
    SWIFI_JOIN j = {0};
    uint8_t packet[72] = {[12]=0x88,[13]=0x6c,[20]=0x10,[21]=0x18,[23]=1,
        [26]=0x12,[27]=4,[34]=0x12,[35]=0x34,[38]=0x01,[39]=0x04};
    swifi_event_completion raw = {.data=packet,.length=72};
    SWIFI_LINK_EVENT e;
    for (unsigned i = 0; i < 5; ++i) {
        const unsigned type[] = {5,6,11,12,16};
        packet[31] = (UCHAR)type[i]; assert(SwifiDecodeLinkEvent(&raw,&e));
        assert(e.Type == type[i] && e.Status == 0x1234 && e.Reason == 0x104 && e.Flags == 0x1204);
        expect_status = type[i] < 10 ? 13 : type[i] < 16 ? 14 : 61;
        expect_reason = type[i] == 16 ? 0 : e.Reason;
        assert(DownStatus(&e) == expect_status && !Disassociated(&j,peer,expect_status,&e));
    }
    packet[27] |= 1; assert(SwifiDecodeLinkEvent(&raw,&e) && DownStatus(&e) == WDI_ASSOC_STATUS_SUCCESS);
    raw.length = 71; assert(!SwifiDecodeLinkEvent(&raw,&e));
    raw.length = 72; packet[47] = 1; assert(!SwifiDecodeLinkEvent(&raw,&e));
    e.Type = 6; e.Reason = 0x10004; expect_status = 13; expect_reason = 0;
    assert(!Disassociated(&j,peer,expect_status,&e));

    SWIFI_DEVICE d = {.Station=&d};
    int lock = 0;
    LINK_WORK work = {&j};
    j.Active = calloc(1,sizeof(*j.Active)); j.Control = calloc(1,sizeof(*j.Control));
    assert(j.Active && j.Control); memcpy(j.Active->Peer,peer,6); memcpy(d.Data.Peer,peer,6);
    j.Owner=&d; j.Lock=&lock; j.Online=j.Announced=j.Control->Running=d.Data.Enabled=d.Data.Associated=1;
    j.TxKbps=8000; j.RxKbps=42000; indicated=0;
    for (unsigned i=0; i<3; ++i) {
        const unsigned cmd[] = {262,12,127}; failed_command = cmd[i]; calls = 0;
        ReadLink(&work);
        assert(calls == i+1 && d.Report == i+1 && !indicated && !media && j.TxKbps == 8000);
        assert(!lock && !d.Hw.ProtocolLock && j.Control->Running && !j.Poisoned);
    }
    failed_command = 0; ReadLink(&work);
    assert(media == 1 && indicated == 1 && j.TxKbps == 50000 && d.Report == 3);
    free(j.Active); free(j.Control);
    puts("PASS: firmware endian fields, WiFiCx reason bodies, E_LINK loss and transient ReadLink failures");
}
