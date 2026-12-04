/* SPDX-License-Identifier: ISC */
/* Production registry policy and connected escan scheduling with a model clock. */
#include "../windows/firmware_events.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
typedef void VOID;
typedef uint8_t UCHAR, BOOLEAN;
typedef uint16_t USHORT;
typedef int16_t SHORT;
typedef uint32_t ULONG, *PULONG;
typedef uint64_t ULONGLONG;
typedef int NTSTATUS, WDI_PORT_ID;
typedef const wchar_t *PCWSTR, *UNICODE_STRING;
typedef int *WDFKEY;
#define NT_SUCCESS(s) ((s)>=0)
#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS 0
#define STATUS_NOT_SUPPORTED (-1)
#define STATUS_NOT_FOUND (-2)
#define STATUS_IO_TIMEOUT (-3)
#define STATUS_INVALID_PARAMETER (-4)
#define STATUS_UNSUCCESSFUL (-5)
#define MAXULONG UINT32_MAX
#define PLUGPLAY_REGKEY_DEVICE 0
#define KEY_QUERY_VALUE 1
#define WDF_NO_OBJECT_ATTRIBUTES NULL
#define RtlInitUnicodeString(n,s) (*(n)=(s))
#define RtlCopyMemory memcpy
#define SCAN_MS(n) ((ULONGLONG)(n)*10000)
enum { DefaultScanMs=30000 };
typedef struct { BOOLEAN Running; } SWIFI_WIN_CONTROL;
typedef struct { UCHAR Channels[SwifiScanChannels]; ULONG ChannelCount, IoctlVersion; } SWIFI_FIRMWARE_INFO;
typedef struct { struct { SWIFI_WIN_CONTROL Control; int Device; } Hw; ULONG Report; } SWIFI_DEVICE;
static int key, open_key, closes, commands, fail_at;
static ULONG reject_mask;
static NTSTATUS transport_error = STATUS_IO_TIMEOUT;
static ULONG settings[3], beacon, power, period;
static NTSTATUS WdfDeviceOpenRegistryKey(int d, int k, int a, void *attr, WDFKEY *out)
{ (void)d; assert(!k && a==KEY_QUERY_VALUE && !attr); *out=open_key ? &key : NULL; return open_key ? 0 : -1; }
static NTSTATUS WdfRegistryQueryULong(WDFKEY k, UNICODE_STRING *s, ULONG *v)
{
    assert(k==&key);
    unsigned i=!wcscmp(*s,L"BeaconTimeout") ? 0 : !wcscmp(*s,L"PowerMode") ? 1 : 2;
    assert(i!=2 || !wcscmp(*s,L"KeepAliveMs")); *v=settings[i]; return 0;
}
static void WdfRegistryClose(WDFKEY k) { assert(k==&key); ++closes; }
static NTSTATUS setting_status(SHORT *error)
{
    ++commands;
    assert(error && commands <= 3);
    static const SHORT rejected[] = {-2, -24, -23};
    *error = (reject_mask & (1u << (commands-1))) ? rejected[commands-1] : 0;
    if (*error) return *error == -23 ? STATUS_NOT_SUPPORTED : STATUS_UNSUCCESSFUL;
    return commands == fail_at ? transport_error : STATUS_SUCCESS;
}
static NTSTATUS SwifiFirmwareCommand(SWIFI_WIN_CONTROL *c, int i, ULONG id, ULONG *v, size_t n, void *a, SHORT *e)
{ assert(c && !i && id==86 && n==4 && !a); power=*v; return setting_status(e); }
static NTSTATUS SwifiFirmwareIovarSet(SWIFI_WIN_CONTROL *c, int i, const char *name, const void *data, size_t n, SHORT *e)
{
    const UCHAR *p = data;
    assert(c && !i);
    if (!strcmp(name,"bcn_timeout")) {
        assert(n == sizeof(beacon)); memcpy(&beacon, data, n); return setting_status(e);
    }
    assert(!strcmp(name,"mkeep_alive") && n==11);
    assert(SwifiScanLe16(p)==1 && SwifiScanLe16(p+2)==11 && !p[8] && !p[9] && !p[10]);
    period=SwifiScanLe32(p+4); return setting_status(e);
}
static void SwifiReportTuning(ULONG *r, ULONG mask) { *r=mask; }
static ULONGLONG now;
static ULONGLONG KeQueryInterruptTime(void) { return now; }
static NTSTATUS SwifiFirmwareGetU32(SWIFI_WIN_CONTROL *c, int i, const char *name, ULONG *v)
{
    assert(c && !i && !strcmp(name,"per_chan_info"));
    *v = 3 | ((*v & 255) == 52 ? 0x08u : (*v & 255) == 56 ? 0x10u : 0u); return 0;
}
struct SWIFI_SCAN {
    ULONGLONG Deadline, MaximumEnd, BatchEnd, HomeUntil;
    ULONG NextChannel, Repeat;
    USHORT Sync;
    BOOLEAN Online, Draining, DoneMemory;
    NTSTATUS DrainStatus;
    int *Lock;
    SWIFI_WIN_CONTROL *Control;
    SWIFI_FIRMWARE_INFO *Info;
    SWIFI_SCAN_SPEC Spec;
};
typedef struct { SWIFI_SCAN *Scan; } TIMER, *WDFTIMER;
#define ScanTimerContext(t) (t)
static UCHAR channels[8], passive[8];
static unsigned scans, finished, aborts;
static void WdfWaitLockAcquire(int *l, void *t) { assert(!*l && !t); ++*l; }
static void WdfWaitLockRelease(int *l) { assert(*l==1); --*l; }
static NTSTATUS SwifiScanIssue(SWIFI_WIN_CONTROL *c, SWIFI_FIRMWARE_INFO *i, const SWIFI_SCAN_SPEC *s, USHORT sync)
{
    assert(c && i && sync && s->ChannelCount==1 && s->HomeMs==45 && scans<8);
    channels[scans]=s->Channels[0]; passive[scans++]=s->Passive; return 0;
}
static void Finish(SWIFI_SCAN *s, NTSTATUS status, BOOLEAN restore)
{ assert(s->DoneMemory && status==0 && restore); ++finished; s->DoneMemory=0; }
static int AbortLocked(SWIFI_SCAN *s, NTSTATUS reason) { (void)s; (void)reason; ++aborts; return 0; }
static int IndicateBatch(SWIFI_SCAN *s) { (void)s; return 0; }
static int KeepBss(SWIFI_SCAN *s, SWIFI_SCAN_BSS *b) { (void)s; (void)b; return 0; }
static void ArmTimer(SWIFI_SCAN *s) { (void)s; }
static void Poison(SWIFI_SCAN *s, NTSTATUS reason) { (void)s; (void)reason; assert(0); }
#include "link-policy-under-test.inc"
int main(void)
{
    SWIFI_DEVICE d={0};
    assert(!MaintainLink(&d) && commands==3 && beacon==8 && power==0 && period==55000 && !closes);
    open_key=1; commands=0; settings[0]=4; settings[1]=2; settings[2]=0; reject_mask=2;
    assert(!MaintainLink(&d) && commands==3 && beacon==4 && power==2 && !period && d.Report==2 && closes==1);
    for (reject_mask=1; reject_mask<=7; ++reject_mask) {
        commands=0; assert(!MaintainLink(&d) && commands==3 && d.Report==reject_mask);
    }
    commands=0; reject_mask=0; fail_at=2;
    assert(MaintainLink(&d)==STATUS_IO_TIMEOUT && commands==2);
    for (fail_at=1; fail_at<=3; ++fail_at) {
        /* Unmatched transport errors must survive even after a prior firmware rejection. */
        const NTSTATUS errors[] = {STATUS_IO_TIMEOUT, -7, -8}; /* timeout, cancel, device error */
        transport_error=errors[fail_at-1]; reject_mask=(1u << (fail_at-1))-1u; commands=0;
        assert(MaintainLink(&d)==transport_error && commands==fail_at && d.Report==reject_mask);
    }
    reject_mask=0;
    commands=0; settings[0]=settings[1]=settings[2]=MAXULONG; assert(!MaintainLink(&d) && !commands);
    fail_at=0; settings[0]=0; settings[1]=7; settings[2]=0x80000000u;
    assert(!MaintainLink(&d) && beacon==8 && !power && period==55000);

    SWIFI_WIN_CONTROL ctl={.Running=1}; int lock=0;
    SWIFI_FIRMWARE_INFO info={.IoctlVersion=2,.ChannelCount=4,.Channels={1,52,56,149}};
    SWIFI_SCAN s={.Info=&info,.Control=&ctl,.Lock=&lock,.DoneMemory=1,.Online=1,.Repeat=2};
    s.Spec.HomeMs=45;
    assert(!PrepareChannels(&ctl,&info,&s.Spec,0,0));
    assert(s.Spec.ChannelCount==3 && !s.Spec.PassiveChannel[0] && s.Spec.PassiveChannel[1]);
    TIMER timer={&s};
    assert(!NextScan(&s) && scans==1);
    UCHAR wire[72]={[12]=0x88,[13]=0x6c,[20]=0x10,[21]=0x18,[23]=1,[31]=69};
    swifi_event_completion ev={.data=wire,.length=72};
    for (unsigned i=0;i<6;++i) {
        assert(SwifiScanFirmwareEvent(&s,&ev)); assert(scans==i+1);
        if (i==5) break;
        assert(s.HomeUntil==now+SCAN_MS(45));
        assert(SwifiScanFirmwareEvent(&s,&ev) && scans==i+1); /* duplicate during home dwell */
        now+=SCAN_MS(45)-1; ScanTimer(&timer); assert(scans==i+1);
        ++now; ScanTimer(&timer); assert(scans==i+2 && !s.HomeUntil);
    }
    const UCHAR expected[]={1,52,149,1,52,149}, modes[]={0,1,0,0,1,0};
    assert(finished==1 && !aborts && !memcmp(channels,expected,6) && !memcmp(passive,modes,6));
    puts("PASS: firmware maintenance defaults/overrides/unsupported and complete active/passive home-dwell scans");
}
