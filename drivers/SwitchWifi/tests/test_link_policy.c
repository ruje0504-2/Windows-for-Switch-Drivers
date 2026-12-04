/* SPDX-License-Identifier: ISC */
/* Production registry policy and connected escan scheduling with a model clock. */
#include "../windows/firmware_events.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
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
#define STATUS_INVALID_DEVICE_STATE (-6)
#define STATUS_CANCELLED (-7)
#define STATUS_DEVICE_PROTOCOL_ERROR (-8)
#define MAXULONG UINT32_MAX
#define PLUGPLAY_REGKEY_DEVICE 0
#define KEY_QUERY_VALUE 1
#define WDF_NO_OBJECT_ATTRIBUTES NULL
#define RtlInitUnicodeString(n,s) (*(n)=(s))
#define RtlCopyMemory memcpy
#define SCAN_MS(n) ((ULONGLONG)(n)*10000)
enum { DefaultScanMs=30000, AbortMs=2000, WDI_TASK_SCAN=1, IO_NO_INCREMENT=0 };
typedef NTSTATUS NDIS_STATUS;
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
    switch (*v & 255) {
    case 52: *v=3|0x08; break; /* radar */
    case 56: *v=3|0x10; break; /* inactive */
    case 60: *v=3|0x20; break; /* passive */
    case 64: *v=3|0x40; break; /* restricted */
    default: *v=3; break;
    }
    return 0;
}
struct SWIFI_SCAN {
    ULONGLONG Deadline, MaximumEnd, BatchEnd, HomeUntil;
    ULONG NextChannel, Repeat, Count, Idle, Policy;
    USHORT Sync;
    BOOLEAN Online, Draining;
    void *DoneMemory, *Timer;
    struct { NDIS_STATUS Status; } *Done;
    SWIFI_DEVICE *Device;
    NTSTATUS DrainStatus;
    int *Lock;
    SWIFI_WIN_CONTROL *Control;
    SWIFI_FIRMWARE_INFO *Info;
    SWIFI_SCAN_SPEC Spec;
};
typedef struct { SWIFI_SCAN *Scan; } TIMER, *WDFTIMER;
#define ScanTimerContext(t) (t)
static UCHAR channels[16], passive[16];
static unsigned channel_count;
static unsigned scans, finished, aborts, emitted, restores, faults;
static NTSTATUS issue_status, abort_status, final_status;
static void WdfWaitLockAcquire(int *l, void *t) { assert(!*l && !t); ++*l; }
static void WdfWaitLockRelease(int *l) { assert(*l==1); --*l; }
static NTSTATUS SwifiScanIssue(SWIFI_WIN_CONTROL *c, SWIFI_FIRMWARE_INFO *i, const SWIFI_SCAN_SPEC *s, USHORT sync)
{
    assert(c && i && sync && s->ChannelCount && channel_count+s->ChannelCount<=sizeof(channels));
    if (s->HomeMs) assert(s->ChannelCount==1 && s->HomeMs==45);
    ++scans;
    for (unsigned n=0; n<s->ChannelCount; ++n) {
        UCHAR ch=s->Channels[n]; assert(ch!=56);
        if (ch==52 || ch==60 || ch==64) assert(s->Passive);
        channels[channel_count]=ch; passive[channel_count++]=s->Passive;
    }
    return issue_status;
}
static NTSTATUS SwifiScanAbortFirmware(SWIFI_WIN_CONTROL *ctl) { assert(ctl->Running); ++aborts; return abort_status; }
static NTSTATUS SwifiScanRestore(SWIFI_WIN_CONTROL *ctl, ULONG *policy) { assert(ctl->Running && policy); ++restores; return 0; }
static int IndicateBatch(SWIFI_SCAN *s) {
    unsigned n=s->Count>3 ? 3 : s->Count; assert(n); s->Count-=n; emitted+=n; return 0;
}
static void Discard(SWIFI_SCAN *s) { s->Count=0; s->BatchEnd=0; }
static void WdfTimerStop(void *timer, BOOLEAN wait) { (void)timer; assert(!wait); }
static void WdfObjectDelete(void *memory) { assert(memory); }
#define SwifiDeviceContext(d) (d)
static void SwifiReportScan(ULONG *r, NTSTATUS status) { assert(r); final_status=status; }
static void WifiDeviceReceiveIndication(SWIFI_DEVICE *d, unsigned id, void *mem) {
    assert(d && id==WDI_TASK_SCAN && mem); ++finished;
}
static void KeSetEvent(ULONG *idle, unsigned inc, BOOLEAN wait) { assert(!inc && !wait); *idle=1; }
static int KeepBss(SWIFI_SCAN *s, SWIFI_SCAN_BSS *b) { (void)s; (void)b; return 0; }
static void ArmTimer(SWIFI_SCAN *s) { (void)s; }
static void Poison(SWIFI_SCAN *s, NTSTATUS reason) { assert(s && !NT_SUCCESS(reason)); ++faults; }
#include "link-policy-under-test.inc"

enum deadline_case { HomeDeadline, BeforeIssue, ActiveDeadline, CancelDraining, Disconnected,
    AbortFailed, AbortNotAcknowledged, CancelAtHome, IssueFailed };
static void scan_deadlines(SWIFI_SCAN *s, TIMER *timer, const swifi_event_completion *terminal)
{
    for (enum deadline_case mode=HomeDeadline; mode<=IssueFailed; ++mode) {
        s->DoneMemory=s->Done=calloc(1,sizeof(*s->Done));
        void *done=s->DoneMemory; assert(done);
        s->Count=5; s->NextChannel=1; s->Repeat=1; s->Spec.HomeMs=45;
        s->Deadline=s->MaximumEnd=now; s->Draining=FALSE; s->HomeUntil=0;
        finished=emitted=aborts=restores=faults=0; abort_status=issue_status=0;
        NTSTATUS expected=STATUS_SUCCESS;
        switch (mode) {
        case HomeDeadline:
            s->HomeUntil=now+SCAN_MS(45); ScanTimer(timer); break;
        case BeforeIssue:
            assert(NextScan(s)==STATUS_SUCCESS); break;
        case CancelAtHome:
            expected=STATUS_CANCELLED; s->HomeUntil=now+1; assert(!AbortLocked(s,expected)); break;
        case IssueFailed:
            expected=issue_status=STATUS_IO_TIMEOUT; s->HomeUntil=now;
            s->MaximumEnd=s->Deadline=now+10000; ScanTimer(timer); break;
        default:
            if (mode==Disconnected) { s->Spec.HomeMs=0; expected=STATUS_IO_TIMEOUT; }
            if (mode==AbortFailed) expected=abort_status=STATUS_IO_TIMEOUT;
            ScanTimer(timer);
            if (mode==AbortFailed) break;
            assert(s->Draining && !finished && !emitted && aborts==1);
            if (mode==CancelDraining) { expected=STATUS_CANCELLED; AbortLocked(s,expected); }
            if (mode==AbortNotAcknowledged) {
                expected=STATUS_IO_TIMEOUT; now=s->Deadline; ScanTimer(timer);
            } else assert(SwifiScanFirmwareEvent(s,terminal));
            break;
        }
        assert(finished==1 && !s->DoneMemory && !s->Count && final_status==expected);
        assert(emitted==(expected==STATUS_SUCCESS ? 5u : 0u));
        assert(faults==(unsigned)(mode==AbortFailed || mode==AbortNotAcknowledged));
        assert(restores==1-faults); free(done);
    }
}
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
        const NTSTATUS errors[] = {STATUS_IO_TIMEOUT, STATUS_CANCELLED, STATUS_DEVICE_PROTOCOL_ERROR};
        transport_error=errors[fail_at-1]; reject_mask=(1u << (fail_at-1))-1u; commands=0;
        assert(MaintainLink(&d)==transport_error && commands==fail_at && d.Report==reject_mask);
    }
    reject_mask=0;
    commands=0; settings[0]=settings[1]=settings[2]=MAXULONG; assert(!MaintainLink(&d) && !commands);
    fail_at=0; settings[0]=0; settings[1]=7; settings[2]=0x80000000u;
    assert(!MaintainLink(&d) && beacon==8 && !power && period==55000);

    SWIFI_WIN_CONTROL ctl={.Running=1}; int lock=0;
    SWIFI_FIRMWARE_INFO info={.IoctlVersion=2,.ChannelCount=4,.Channels={1,52,56,149}};
    SWIFI_SCAN s={.Info=&info,.Control=&ctl,.Lock=&lock,.Device=&d,.Online=1,.Repeat=2};
    s.DoneMemory=s.Done=calloc(1,sizeof(*s.Done));
    void *done=s.DoneMemory; assert(done);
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
    free(done); scan_deadlines(&s,&timer,&ev);
    for (unsigned active_only=0; active_only<2; ++active_only) {
        SWIFI_FIRMWARE_INFO mixed={.IoctlVersion=2,.ChannelCount=7,.Channels={1,6,52,56,60,64,149}};
        SWIFI_SCAN idle={.Info=&mixed,.Control=&ctl,.Device=&d,.Lock=&lock,.Online=1,.Repeat=1};
        idle.DoneMemory=idle.Done=calloc(1,sizeof(*idle.Done)); done=idle.DoneMemory; assert(done);
        issue_status=0; finished=scans=channel_count=0;
        assert(!PrepareChannels(&ctl,&mixed,&idle.Spec,(BOOLEAN)active_only,0));
        assert(!NextScan(&idle));
        while (!finished) assert(SwifiScanFirmwareEvent(&idle,&ev));
        const UCHAR mixed_channels[]={1,6,52,60,64,149}, mixed_modes[]={0,0,1,1,1,0};
        const UCHAR allowed[]={1,6,149};
        if (active_only) assert(scans==1 && channel_count==3 && !memcmp(channels,allowed,3));
        else assert(scans==3 && channel_count==6 && !memcmp(channels,mixed_channels,6) && !memcmp(passive,mixed_modes,6));
        free(done);
    }
    puts("PASS: raw firmware refusals, transport errors, legal scan channels and partial BSS delivery only at policy deadlines");
}
