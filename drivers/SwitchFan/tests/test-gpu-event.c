/* SPDX-License-Identifier: GPL-2.0-only */
/* Execute the production handlers with a cancellable manual queue. */
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "integration/switch-lite/windows/SwitchFan/src/t214/emc_gpu_vote.h"
typedef uint32_t ULONG;
typedef uint64_t ULONGLONG;
typedef uintptr_t ULONG_PTR;
typedef int32_t LONG, NTSTATUS;
typedef bool BOOLEAN;
typedef void VOID, *PVOID, *WDFWORKITEM, *WDFDEVICE;
typedef struct mock_request {
    struct tg_gpu_platform_event p;
    unsigned char extra[32];
    int status, completions, mode, refs;
    size_t bytes;
} *WDFREQUEST;
typedef struct mock_queue {
    WDFREQUEST requests[4];
    void *device;
    int fail_forward;
    void (*before_insert)(WDFREQUEST,struct mock_queue *);
    void (*after_insert)(WDFREQUEST,struct mock_queue *);
    pthread_mutex_t framework;
} *WDFQUEUE;
typedef pthread_mutex_t *WDFSPINLOCK;
typedef void EVT_WDF_IO_QUEUE_IO_CANCELED_ON_QUEUE(WDFQUEUE, WDFREQUEST);
#define TRUE true
#define FALSE false
#define KernelMode 0
#define NT_SUCCESS(s) ((s)>=0)
#define NT_ASSERT assert
#define RTL_NUMBER_OF(a) (sizeof(a)/sizeof(*(a)))
enum {STATUS_DEVICE_NOT_READY=-12,STATUS_INSUFFICIENT_RESOURCES=-11,STATUS_NOT_FOUND=-10,STATUS_NO_MORE_ENTRIES=-9,STATUS_CANCELLED=-8,STATUS_ACCESS_DENIED,STATUS_NOT_SUPPORTED,STATUS_INFO_LENGTH_MISMATCH,
      STATUS_REVISION_MISMATCH,STATUS_INVALID_PARAMETER,STATUS_SUCCESS=0};
#define STATUS_WDF_BUSY ((NTSTATUS)0xC0200204u) /* WDK wdfstatus.h */
#include "../src/gpu_event_types.h"
typedef struct {
    SWFAN_GPU_EVT GpuEvt;
    bool IsLite, TempValid;
    ULONG TempSeq, LastTemp;
    ULONGLONG TempSampleTime;
    volatile LONG GpuDvfsPolicy;
    struct tg_emc_gpu_vote EmcGpuVote;
} SWFAN_DEVICE, *PSWFAN_DEVICE;
static const SWFAN_DEVICE *provider;
static _Thread_local int locked, outerHeld;
static int queued;
static void WdfWorkItemEnqueue(WDFWORKITEM w){assert(w && locked);queued=1;}
#define WdfWorkItemGetParentObject(w) (w)
static uint64_t now=123;
static ULONGLONG KeQueryInterruptTime(void) { return now; }
static void WdfSpinLockAcquire(WDFSPINLOCK lock) { assert(!locked); pthread_mutex_lock(lock); ++locked; }
static void WdfSpinLockRelease(WDFSPINLOCK lock) { assert(locked); --locked; pthread_mutex_unlock(lock); }
static LONG InterlockedCompareExchange(volatile LONG *p,LONG a,LONG b) { LONG v=*p; if(v==b)*p=a; return v; }
#define InterlockedIncrement(p) (++*(p))
#define InterlockedDecrement(p) (--*(p))
#define ReadULongNoFence(p) (*(p))
#define SwFanGetDevice(p) (p)
#define WdfIoQueueGetDevice(q) ((q)->device)
#define WdfRequestGetRequestorMode(r) ((r)->mode)
static int WdfRequestRetrieveInputBuffer(WDFREQUEST r,size_t n,PVOID *out,void *len)
{ (void)len; assert(n==48); *out=&r->p; return 0; }
#define WdfRequestRetrieveOutputBuffer WdfRequestRetrieveInputBuffer
static int WdfRequestForwardToIoQueue(WDFREQUEST r,WDFQUEUE q)
{
    assert(!locked && ((PSWFAN_DEVICE)q->device)->GpuEvt.Parked>0);
    if(q->before_insert) { q->before_insert(r,q); if(r->completions) return 0; }
    if(q->fail_forward) return q->fail_forward;
    int status=STATUS_WDF_BUSY;
    pthread_mutex_lock(&q->framework);
    for(unsigned i=0;i<4;++i) if(!q->requests[i]) { q->requests[i]=r; status=0; break; }
    pthread_mutex_unlock(&q->framework);
    if(!status && q->after_insert) q->after_insert(r,q);
    return status;
}
static int WdfIoQueueRetrieveNextRequest(WDFQUEUE q,WDFREQUEST *r)
{
    assert(locked);
    int status=STATUS_NO_MORE_ENTRIES;
    pthread_mutex_lock(&q->framework);
    for(unsigned i=0;i<4;++i) if(q->requests[i]) { *r=q->requests[i]; q->requests[i]=NULL; status=0; break; }
    pthread_mutex_unlock(&q->framework);
    return status;
}
static int WdfIoQueueFindRequest(WDFQUEUE q,WDFREQUEST prev,void *file,void *params,WDFREQUEST *tag)
{
    assert(locked && !file && !params); pthread_mutex_lock(&q->framework);
    unsigned i=0;
    if(prev) {
        while(i<4 && q->requests[i]!=prev) ++i;
        if(i==4) {pthread_mutex_unlock(&q->framework);return STATUS_NOT_FOUND;}
        ++i;
    }
    while(i<4 && !q->requests[i]) ++i;
    if(i<4){*tag=q->requests[i];++(*tag)->refs;}
    pthread_mutex_unlock(&q->framework);
    return i<4?0:STATUS_NO_MORE_ENTRIES;
}
static int WdfIoQueueRetrieveFoundRequest(WDFQUEUE q,WDFREQUEST tag,WDFREQUEST *out)
{
    assert(locked && tag->refs); int s=STATUS_NOT_FOUND;
    pthread_mutex_lock(&q->framework);
    for(unsigned i=0;i<4;++i) if(q->requests[i]==tag){*out=tag;q->requests[i]=NULL;s=0;break;}
    pthread_mutex_unlock(&q->framework);return s;
}
static void WdfObjectDereference(WDFREQUEST tag){assert(tag->refs>0);--tag->refs;}
static void (*completionHook)(WDFREQUEST);
static void WdfRequestCompleteWithInformation(WDFREQUEST r,int s,size_t n)
{
    assert(!locked && !outerHeld && r->completions++==0);
    if (s==STATUS_SUCCESS) {
        assert(n==sizeof(r->p));
        assert(((r->p.flags & TG_GPU_EVT_FLAG_PROVIDER_D0)!=0) == provider->GpuEvt.Accepting);
    }
    r->status=s;r->bytes=n;
    if(completionHook) completionHook(r);
}
#define WdfRequestComplete(r,s) WdfRequestCompleteWithInformation(r,s,0)
static void SwFanCheckGpuLiveness(PSWFAN_DEVICE d) { (void)d; assert(!locked); }
static void SwFanQueueEmc(PSWFAN_DEVICE d) { (void)d; assert(!locked); }
#include "../src/gpu_event.h"

static void sample(SWFAN_DEVICE *d,BOOLEAN valid,ULONG temp)
{
    ++d->TempSeq; d->TempValid=valid; d->LastTemp=temp; d->TempSampleTime=now;
    outerHeld=1;
    bool notify=SwFanGpuEvtTemperature(d);
    outerHeld=0;
    if(notify) SwFanGpuEvtThermalChanged(d);
    if(queued){queued=0;SwFanGpuEvtWorkItem(d);}
}
static struct mock_request request(const SWFAN_DEVICE *d)
{
    return (struct mock_request){ .p={.size=48,.abi=TG_GPU_EVENT_ABI,.epoch=d->GpuEvt.Epoch,
        .seq=d->GpuEvt.Seq,.temp_lo_c=INT32_MIN,.temp_hi_c=INT32_MAX} };
}
static SWFAN_DEVICE *callbackDevice;
static struct mock_request nested;
static void rearm_inline(WDFREQUEST delivered)
{
    assert(!locked && !outerHeld && delivered->bytes==48);
    completionHook=NULL;
    nested=request(callbackDevice);
    SwFanGpuEvtWait(callbackDevice,&nested,48,48);
    assert(!nested.completions && callbackDevice->GpuEvt.Parked==1);
}
static void *signal_thread(void *p) { SwFanGpuEvtSignal(p,TG_GPU_EVT_POLICY); return NULL; }
static void cancel_request(SWFAN_DEVICE *d,WDFREQUEST r)
{
    WDFQUEUE q=d->GpuEvt.Queue;
    bool owner=false;
    pthread_mutex_lock(&q->framework);
    for(unsigned i=0;i<4;++i) if(q->requests[i]==r) { q->requests[i]=NULL; owner=true; break; }
    pthread_mutex_unlock(&q->framework);
    if(owner) SwFanGpuEvtCanceled(q,r);

}
static void synchronous_cancel(WDFREQUEST r,WDFQUEUE q)
{
    assert(!locked);
    SwFanGpuEvtCanceled(q,r);
    q->fail_forward=0;
}
static void cancel_inserted(WDFREQUEST r,WDFQUEUE q){ cancel_request(q->device,r); }
static struct mock_request younger;
static void down_before_insert(WDFREQUEST r,WDFQUEUE q)
{
    (void)r; q->before_insert=NULL;
    SWFAN_DEVICE *d=q->device;
    SwFanGpuEvtSignal(d,TG_GPU_EVT_PROVIDER_DOWN);
    younger=request(d);SwFanGpuEvtWait(d,&younger,48,48);
    assert(!younger.completions && !d->GpuEvt.Accepting);
}
static void signal_before_insert(WDFREQUEST r,WDFQUEUE q)
{ (void)r;SwFanGpuEvtSignal(q->device,TG_GPU_EVT_RAIL); }
static void restart_before_insert(WDFREQUEST r,WDFQUEUE q)
{
    down_before_insert(r,q);
    SwFanGpuEvtSignal(q->device,TG_GPU_EVT_PROVIDER_UP);
    assert(younger.completions==1 && (younger.p.flags & TG_GPU_EVT_FLAG_PROVIDER_D0));
}
static void test_forward_ownership(SWFAN_DEVICE *d)
{
    WDFQUEUE q=d->GpuEvt.Queue;
    struct mock_request r=request(d);
    q->before_insert=synchronous_cancel; /* Irp->Cancel was set on entry to KMDF. */
    SwFanGpuEvtWait(d,&r,48,48);q->before_insert=NULL;
    assert(r.completions==1 && r.status==STATUS_CANCELLED && !d->GpuEvt.Parked);
    r=request(d);q->fail_forward=STATUS_CANCELLED;SwFanGpuEvtWait(d,&r,48,48);q->fail_forward=0;
    assert(r.completions==1 && r.status==STATUS_CANCELLED && !d->GpuEvt.Parked);
    r=request(d);q->fail_forward=STATUS_WDF_BUSY;SwFanGpuEvtWait(d,&r,48,48);q->fail_forward=0;
    assert(r.status==STATUS_WDF_BUSY && r.completions==1 && !r.bytes && !d->GpuEvt.Parked);
    r=request(d);q->after_insert=cancel_inserted;SwFanGpuEvtWait(d,&r,48,48);q->after_insert=NULL;
    assert(r.completions==1 && r.status==STATUS_CANCELLED && !d->GpuEvt.Parked);
    r=request(d);q->before_insert=signal_before_insert;SwFanGpuEvtWait(d,&r,48,48);q->before_insert=NULL;
    assert(r.completions==1 && r.bytes==48 && (r.p.reasons&TG_GPU_EVT_RAIL) && !d->GpuEvt.Parked);
    r=request(d);q->before_insert=down_before_insert;SwFanGpuEvtWait(d,&r,48,48);
    assert(r.bytes==48 && (r.p.reasons&TG_GPU_EVT_PROVIDER_DOWN) && !(r.p.flags&TG_GPU_EVT_FLAG_PROVIDER_D0));
    assert(!younger.completions && d->GpuEvt.Parked==1);
    SwFanGpuEvtSignal(d,TG_GPU_EVT_PROVIDER_UP);
    assert(younger.completions==1 && (younger.p.reasons&TG_GPU_EVT_PROVIDER_UP) && !d->GpuEvt.Parked);
    r=request(d);q->before_insert=restart_before_insert;SwFanGpuEvtWait(d,&r,48,48);
    assert(r.p.epoch==d->GpuEvt.Epoch && (r.p.reasons&TG_GPU_EVT_PROVIDER_UP) && (r.p.reasons&TG_GPU_EVT_RESYNC));
    assert(r.completions==1 && (r.p.flags&TG_GPU_EVT_FLAG_PROVIDER_D0) && !d->GpuEvt.Parked);
    for(unsigned i=0;i<4;i++) assert(!q->requests[i] && !d->GpuEvt.Slots[i].Request);
    assert(!r.refs && !younger.refs);
}
int main(void)
{
    pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
    struct mock_queue q={.framework=PTHREAD_MUTEX_INITIALIZER};
    SWFAN_DEVICE d={.IsLite=true,.GpuEvt={.Queue=&q,.Lock=&lock,.Enabled=true}};
    q.device=&d; d.GpuEvt.Work=&d; provider=&d;
    struct mock_request r=request(&d);
    r.mode=1; SwFanGpuEvtWait(&d,&r,0,0);
    assert(r.status==STATUS_ACCESS_DENIED && !d.GpuEvt.Parked && !d.GpuEvt.Seq && !d.GpuEvt.LastDeliverTime);
    r=request(&d); d.IsLite=false; SwFanGpuEvtWait(&d,&r,48,48); assert(r.status==STATUS_NOT_SUPPORTED);
    d.IsLite=true;
    r=request(&d); d.GpuEvt.Enabled=false; SwFanGpuEvtWait(&d,&r,48,48); assert(r.status==STATUS_NOT_SUPPORTED);
    r=request(&d); d.GpuEvt.Enabled=true; SwFanGpuEvtWait(&d,&r,47,48); assert(r.status==STATUS_INFO_LENGTH_MISMATCH);
    r=request(&d); d.GpuEvt.CpuPrepareStatus=STATUS_DEVICE_NOT_READY; SwFanGpuEvtWait(&d,&r,48,48);
    assert(r.status==STATUS_DEVICE_NOT_READY && !r.bytes && !d.GpuEvt.Parked);
    r=request(&d); d.GpuEvt.CpuPrepareStatus=STATUS_NOT_SUPPORTED; SwFanGpuEvtWait(&d,&r,48,48);
    assert(r.status==STATUS_NOT_SUPPORTED && !r.bytes && !d.GpuEvt.Parked);
    d.GpuEvt.CpuPrepareStatus=STATUS_SUCCESS;
    r=request(&d); ++r.p.size; SwFanGpuEvtWait(&d,&r,48,48); assert(r.status==STATUS_REVISION_MISMATCH);
    r=request(&d); r.p.abi+=65536; SwFanGpuEvtWait(&d,&r,48,48); assert(r.status==STATUS_REVISION_MISMATCH);
    r=request(&d); memset(r.extra,0xfb,sizeof(r.extra)); ++r.p.abi; /* compatible minor */
    SwFanGpuEvtWait(&d,&r,64,80);
    assert(d.GpuEvt.Parked==1 && !tg_emc_gpu_wait_live(d.GpuEvt.Accepting,1,0,now));
    SwFanGpuEvtSignal(&d,TG_GPU_EVT_PROVIDER_UP);
    for(unsigned i=0;i<sizeof(r.extra);++i) assert(r.extra[i]==0xfb);
    assert(r.p.abi==TG_GPU_EVENT_ABI && r.p.epoch);
    assert(r.bytes==48 && (r.p.reasons&TG_GPU_EVT_RESYNC) && (r.p.reasons&TG_GPU_EVT_PROVIDER_UP));
    test_forward_ownership(&d);
    struct mock_request slots[5];
    for(unsigned i=0;i<5;++i) { slots[i]=request(&d); if(i==0)slots[i].p.temp_hi_c=42;
        SwFanGpuEvtWait(&d,&slots[i],48,48); }
    assert(slots[4].status==STATUS_INSUFFICIENT_RESOURCES && d.GpuEvt.Parked==4);
    cancel_request(&d,&slots[0]);
    assert(d.GpuEvt.Parked==3 && slots[0].status==STATUS_CANCELLED);
    slots[4]=request(&d); SwFanGpuEvtWait(&d,&slots[4],48,48);
    assert(!slots[4].completions && d.GpuEvt.Parked==4);
    sample(&d,true,41);
    assert(slots[1].p.reasons==TG_GPU_EVT_THERMAL && !d.GpuEvt.Parked);
    assert(slots[4].completions==1 && (slots[4].p.flags&TG_GPU_EVT_FLAG_PROVIDER_D0));
    r=request(&d); r.p.temp_lo_c=42; SwFanGpuEvtWait(&d,&r,48,48);
    assert(r.bytes==48 && r.p.temp_c==41 && (r.p.reasons&TG_GPU_EVT_THERMAL));
    ULONG deliveredSeq=d.GpuEvt.Seq; uint64_t deliveredAt=d.GpuEvt.LastDeliverTime;
    r=request(&d); r.p.temp_lo_c=42; ++now; SwFanGpuEvtWait(&d,&r,48,48);
    assert(!r.completions && d.GpuEvt.Seq==deliveredSeq && d.GpuEvt.LastDeliverTime==deliveredAt);
    cancel_request(&d,&r);
    r=request(&d); q.fail_forward=STATUS_CANCELLED; SwFanGpuEvtWait(&d,&r,48,48); assert(!d.GpuEvt.Parked && r.status==STATUS_CANCELLED);
    q.fail_forward=0;
    r=request(&d); r.p.temp_hi_c=42; SwFanGpuEvtWait(&d,&r,48,48);
    sample(&d,true,42); assert(!r.completions);
    sample(&d,true,43); assert(r.p.reasons==TG_GPU_EVT_THERMAL && r.p.temp_c==43);
    ULONG same=d.GpuEvt.Seq;
    SwFanGpuEvtTemperature(&d); assert(d.GpuEvt.Seq==same);
    now+=50000000; r=request(&d); r.p.temp_hi_c=42; SwFanGpuEvtWait(&d,&r,48,48);
    assert(r.bytes==48 && r.p.temp_c==43 && (r.p.flags&TG_GPU_EVT_FLAG_TEMP_VALID));
    ++now; r=request(&d); r.p.temp_hi_c=42; SwFanGpuEvtWait(&d,&r,48,48);
    assert(!r.completions); SwFanGpuEvtSignal(&d,TG_GPU_EVT_RAIL);
    assert(r.bytes==48 && r.p.temp_c==INT32_MIN && !(r.p.flags&TG_GPU_EVT_FLAG_TEMP_VALID));
    d.EmcGpuVote.request=1234; SwFanGpuEvtSignal(&d,TG_GPU_EVT_EMC_VOTE); same=d.GpuEvt.Seq;
    r=request(&d); SwFanGpuEvtWait(&d,&r,48,48);
    SwFanGpuEvtSignal(&d,TG_GPU_EVT_EMC_VOTE); assert(d.GpuEvt.Seq==same && !r.completions);
    SwFanGpuEvtSignal(&d,TG_GPU_EVT_EMC_VOTE | TG_GPU_EVT_RESYNC);
    assert(r.bytes==48 && (r.p.reasons&TG_GPU_EVT_RESYNC));
    r=request(&d); SwFanGpuEvtWait(&d,&r,48,48); SwFanGpuEvtHud(&d,true); assert(r.p.telemetry_ms==1000);
    r=request(&d); SwFanGpuEvtWait(&d,&r,48,48); now+=50000000;
    SwFanGpuEvtHud(&d,false); assert(!r.completions); ++now; SwFanGpuEvtHud(&d,false);
    assert(r.bytes==48 && !r.p.telemetry_ms && r.p.reasons==TG_GPU_EVT_TELEMETRY);
    r=request(&d);SwFanGpuEvtWait(&d,&r,48,48);
    outerHeld=1; SwFanGpuEvtPost(&d,TG_GPU_EVT_POLICY);assert(queued && !r.completions);
    callbackDevice=&d;completionHook=rearm_inline;
    outerHeld=0;queued=0;SwFanGpuEvtWorkItem(&d);assert(r.completions==1 && (r.p.reasons&TG_GPU_EVT_POLICY));
    cancel_request(&d,&nested);assert(!d.GpuEvt.Parked);
    d.GpuEvt.Seq=UINT32_MAX;
    for(unsigned i=0;i<128;++i) {
        pthread_t t;
        r=request(&d);
        assert(pthread_create(&t,NULL,signal_thread,&d)==0);
        SwFanGpuEvtWait(&d,&r,48,48);
        assert(pthread_join(t,NULL)==0 && r.completions==1 && r.bytes==48);
        assert(r.p.seq && (r.p.reasons&TG_GPU_EVT_POLICY));
    }
    for(unsigned i=0;i<128;++i) {
        pthread_t t;
        r=request(&d); SwFanGpuEvtWait(&d,&r,48,48);
        assert(!r.completions && d.GpuEvt.Parked==1);
        assert(!pthread_create(&t,NULL,signal_thread,&d));
        cancel_request(&d,&r);
        assert(!pthread_join(t,NULL) && !d.GpuEvt.Parked && r.completions==1);
        assert((r.bytes==48 && r.status==0) || (!r.bytes && r.status==STATUS_CANCELLED));
    }
    /* A canceled waiter can leave a pending POLICY for the next delivery. */
    r=request(&d); SwFanGpuEvtWait(&d,&r,48,48); SwFanGpuEvtSignal(&d,TG_GPU_EVT_PROVIDER_DOWN);
    assert((r.p.reasons&TG_GPU_EVT_PROVIDER_DOWN) && !r.p.flags && !d.GpuEvt.LastDeliverTime);
    r=request(&d); SwFanGpuEvtWait(&d,&r,48,48); SwFanGpuEvtSignal(&d,TG_GPU_EVT_PROVIDER_DOWN);
    assert(!r.completions && d.GpuEvt.Parked==1); SwFanGpuEvtSignal(&d,TG_GPU_EVT_PROVIDER_UP);
    assert(r.bytes==48 && (r.p.reasons&TG_GPU_EVT_RESYNC) && !d.GpuEvt.Parked);
    puts("PASS WAIT startup vs unsupported prepare, retryable slot exhaustion, removal WDF_BUSY passthrough, D0 flags, forward/cancel races, thermal window, HUD and power");
}
