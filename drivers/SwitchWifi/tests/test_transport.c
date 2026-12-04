/* SPDX-License-Identifier: ISC */
/* Production ISR, DPC, passive kick and AFI register operations. */
#include "../core/msgbuf_ring.h"
#include "../platform/tegra_resources.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef void VOID, *PVOID, *WDFINTERRUPT, *WDFDPC, *WDFWORKITEM;
typedef uint32_t ULONG, *PULONG;
typedef uint64_t ULONGLONG;
typedef int32_t LONG;
typedef uint16_t USHORT;
typedef uint8_t UCHAR, BOOLEAN, *PUCHAR;
typedef int *PKSPIN_LOCK;
typedef struct { PUCHAR Host; } SWIFI_PCIE_RESOURCES;
typedef struct { swifi_ring Core; } SWIFI_WIN_RING;
#define TRUE 1
#define FALSE 0
#define MAXULONG UINT32_MAX
#define NT_SUCCESS(x) ((x) >= 0)
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#include "transport-types.inc"

static struct { SWIFI_WIN_TRANSPORT *Transport; } context;
static SWIFI_WIN_TRANSPORT t;
static SWIFI_WIN_RING rings[3];
static ULONG host[SWIFI_HOST_LENGTH/4], endpoint[0x150/4];
static SWIFI_PCIE_RESOURCES bus = {(PUCHAR)host};
static int data_lock, irq_lock, dpcs, kicks, faults, reads, w1c_writes, notify_count;
static int more, watchdog_status;
static ULONGLONG now;
static ULONGLONG KeQueryInterruptTime(void) { return now; }
typedef struct { ULONG DpcTimeLimit, DpcTimeCount, DpcWatchdogLimit, DpcWatchdogCount; } KDPC_WATCHDOG_INFORMATION;
static KDPC_WATCHDOG_INFORMATION watchdog;
#define SwifiInterruptContext(h) ((void)(h), &context)
#define REG(off) host[(SWIFI_AFI_OFFSET + (off))/4]
#define LINK host[(SWIFI_ROOT_OFFSET + 0x90)/4]

static ULONG READ_REGISTER_ULONG(PULONG addr)
{
    if (addr == &endpoint[0x48/4]) { assert(LINK == (1u << 29)); ++reads; }
    return *addr;
}
static void WRITE_REGISTER_ULONG(PULONG addr, ULONG value)
{
    if (addr == &REG(0x190)) {
        assert(!(value & (0x1f001f00u | 0x00100010u)));
        ++w1c_writes;
        *addr &= ~value;
    } else if (addr == &endpoint[0x48/4]) *addr &= ~value;
    else *addr = value;
}
static LONG InterlockedExchange(volatile LONG *p, LONG v) { LONG old = *p; *p = v; return old; }
static void InterlockedOr(volatile LONG *p, LONG v) { *p |= v; }
static void WdfDpcEnqueue(WDFDPC d) { assert(d == &dpcs && !dpcs); ++dpcs; }
static void WdfWorkItemEnqueue(WDFWORKITEM k) { assert(k == &kicks && !kicks && !irq_lock && !data_lock); ++kicks; }
static int KeQueryDpcWatchdogInformation(KDPC_WATCHDOG_INFORMATION *w)
{
    assert(!data_lock && !irq_lock); *w = watchdog; return watchdog_status;
}
static void WdfInterruptAcquireLock(WDFINTERRUPT i) { (void)i; assert(!data_lock && !irq_lock); ++irq_lock; }
static void WdfInterruptReleaseLock(WDFINTERRUPT i) { (void)i; assert(irq_lock == 1); --irq_lock; }
static void KeAcquireSpinLockAtDpcLevel(PKSPIN_LOCK l) { assert(!irq_lock && !*l); ++*l; }
static void KeReleaseSpinLockFromDpcLevel(PKSPIN_LOCK l) { assert(*l == 1); --*l; }
static swifi_result drain(swifi_ring *r, uint16_t n, swifi_ring_handler h, void *c, uint16_t *p, int *m)
{
    (void)r; (void)h; (void)c; assert(n == 32 && data_lock && !irq_lock);
    *p = more ? n : 0; *m = more; return SWIFI_OK;
}
#define swifi_ring_drain drain
static void notify(void *c) { (void)c; assert(!irq_lock && !data_lock); ++notify_count; }
static void recover(void *c, swifi_result why)
{
    (void)c; assert(!irq_lock && !data_lock && why == SWIFI_PROTOCOL_ERROR); ++faults;
}
#include "transport-under-test.inc"

static void reset(void)
{
    memset(&t, 0, sizeof(t)); memset(host, 0, sizeof(host)); memset(endpoint, 0, sizeof(endpoint));
    assert(!irq_lock && !data_lock);
    dpcs = kicks = faults = reads = w1c_writes = notify_count = more = watchdog_status = 0;
    now = 0;
    watchdog = (KDPC_WATCHDOG_INFORMATION){10,10,100,100};
    context.Transport = &t; t.Kick = &kicks; t.Dpc = &dpcs; t.D2h = rings;
    t.DataLock = &data_lock; t.Registers = (PUCHAR)endpoint; t.Bus = &bus;
    t.Callbacks.Notify = notify; t.Callbacks.ScheduleRecovery = recover;
    t.Armed = t.Ready = 1; REG(0xb4) = 1; LINK = 1u << 29;
}
static void dpc(void) { assert(dpcs == 1); --dpcs; SwifiDpc(t.Dpc); }
static void arm(void) { endpoint[0x48/4] = 1u<<16; assert(SwifiIsr(NULL,0)); assert(!REG(0xb4)); }
static void storm(unsigned code)
{
    reset();
    for (unsigned n = 1; n <= 256; ++n) {
        REG(0xb8) = code;
        assert(SwifiIsr(NULL,0) == (code != 0 || n == 256));
        assert(t.NoCause == n && t.NoCauseMax == n);
        if (n < 256) assert(!dpcs && !t.Faulted && REG(0xb4));
    }
    assert(t.Faulted && t.HostFault && !REG(0xb4)); dpc(); assert(faults == 1 && !t.Armed);
}
int main(void)
{
    storm(0); storm(6); storm(10);
    reset();
    for (unsigned n=0; n<300; ++n) {
        REG(0xb8)=10; assert(SwifiIsr(NULL,0)); now+=500001;
    }
    assert(t.NoCauseMax==1 && !t.Faulted && !dpcs);
    reset();
    for (unsigned n=0; n<255; ++n) assert(!SwifiIsr(NULL,0));
    now=500001; assert(!SwifiIsr(NULL,0) && t.NoCause==1 && t.NoCauseMax==255);
    for (unsigned n=1; n<255; ++n) assert(!SwifiIsr(NULL,0));
    now+=500000; assert(SwifiIsr(NULL,0) && t.HostFault && t.NoCauseMax==256);
    reset(); assert(!SwifiIsr(NULL,0)); assert(RearmInterrupt(&t) == IrqNone && t.NoCause == 1);
    arm(); assert(!t.NoCause && t.NoCauseMax == 1); dpc(); assert(!t.Servicing && REG(0xb4));
    reset(); REG(0xb8) = 6; REG(0x190) = 0x00100111;
    assert(SwifiIsr(NULL,0)); assert(w1c_writes == 1 && REG(0x190) == 0x00100110);
    REG(0xb8) = 6; assert(SwifiIsr(NULL,0)); assert(w1c_writes == 1);
    for (unsigned n = 0; n < 2; ++n) {
        reset(); LINK = n ? MAXULONG : 0; assert(SwifiIsr(NULL,0)); dpc();
        assert(!reads && !REG(0xb4) && t.HostFault && faults == 1);
    }
    reset(); endpoint[0x48/4] = MAXULONG; assert(SwifiIsr(NULL,0)); dpc(); assert(faults == 1);
    for (unsigned rearm = 0; rearm <= 1; ++rearm) {
        reset(); arm(); more = !rearm;
        for (unsigned n = 1; n <= 64; ++n) {
            if (rearm) endpoint[0x48/4] = 1u << 16;
            dpc(); assert(!REG(0xb4) && t.ChainMax == n && t.Servicing);
        }
        assert(!dpcs && kicks == 1 && !t.Chain && t.Yields == 1);
        assert(!SwifiIsr(NULL,0) && !dpcs);
        --kicks; SwifiKick(t.Kick); more = 0; dpc(); assert(!dpcs && !t.Servicing && REG(0xb4));
    }
    for (unsigned n = 0; n < 3; ++n) {
        reset(); arm(); more = 1;
        if (n == 0) watchdog.DpcWatchdogCount = 50;
        if (n == 1) watchdog.DpcTimeCount = 5;
        if (n == 2) watchdog_status = -1;
        dpc(); assert(kicks && !dpcs && t.Yields == 1);
        t.Ready = 0; SwifiKick(t.Kick); assert(!dpcs);
    }
    for (unsigned mask=1; mask<=3; ++mask) {
        reset(); arm(); more=1;
        if (mask&1) watchdog.DpcTimeLimit=watchdog.DpcTimeCount=0;
        if (mask&2) watchdog.DpcWatchdogLimit=watchdog.DpcWatchdogCount=0;
        dpc(); assert(dpcs==1 && !kicks && t.Chain==1);
        if (mask==1) watchdog.DpcWatchdogCount=50;
        if (mask==2) watchdog.DpcTimeCount=5;
        if (mask==3) {
            for (unsigned i=1; i<63; ++i) dpc();
            assert(t.Chain==63 && !kicks);
        }
        dpc(); assert(kicks==1 && !dpcs && !t.Chain && t.Yields==1);
    }
    puts("PASS: production ISR, W1C, RP link, bounded busy/rearm chains, watchdog and passive kick");
    return 0;
}
