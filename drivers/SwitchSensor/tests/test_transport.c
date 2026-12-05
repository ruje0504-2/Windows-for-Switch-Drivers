/* Host-only WDK shim. device.inc and driver.inc come directly from switchsio.c. */
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sio_protocol.h"

typedef void VOID, *PVOID, *WDFDEVICE, *WDFINTERRUPT, *WDFOBJECT, *WDFIOTARGET;
typedef void *VHFHANDLE, *WDFSPINLOCK, *HANDLE;
typedef uint8_t UCHAR, *PUCHAR, BOOLEAN;
typedef short SHORT;
typedef unsigned short USHORT;
typedef uint32_t ULONG;
typedef uintptr_t ULONG_PTR;
typedef int32_t LONG, NTSTATUS;
typedef int64_t LONGLONG;
typedef uint64_t ULONGLONG;
typedef int WDF_POWER_DEVICE_STATE, KIRQL, OBJECT_ATTRIBUTES;
typedef pthread_mutex_t KSPIN_LOCK;
typedef int KWAIT_BLOCK;
typedef atomic_int KEVENT;
typedef KEVENT *PKEVENT;
typedef struct { int64_t QuadPart; } LARGE_INTEGER;
typedef struct { uint64_t due; int armed; } KTIMER;
typedef struct EX_TIMER_MODEL *PEX_TIMER;
typedef void (*TIMER_CALLBACK)(PEX_TIMER,void *);
struct EX_TIMER_MODEL { uint64_t due; int armed; TIMER_CALLBACK cb; void *context; };
typedef void *WDFQUEUE;
typedef struct { ULONG data[32]; size_t capacity, bytes; NTSTATUS status; } TEST_REQUEST, *WDFREQUEST;
typedef struct { UCHAR *reportBuffer; unsigned reportBufferLen, reportId; } HID_XFER_PACKET;
enum { FALSE, TRUE, STATUS_SUCCESS=0, STATUS_WAIT_0=0, STATUS_WAIT_1, STATUS_WAIT_2, STATUS_WAIT_3,
       STATUS_DEVICE_BUSY=-1, STATUS_INSUFFICIENT_RESOURCES=-2, STATUS_INVALID_BUFFER_SIZE=-3,
       WaitAny=0, KernelMode=0, Executive=0, IO_NO_INCREMENT=0, STATUS_INVALID_DEVICE_REQUEST=-4,
       SynchronizationTimer=1, SynchronizationEvent=1, OBJ_KERNEL_HANDLE=1, SYNCHRONIZE=2, EX_TIMER_HIGH_RESOLUTION=4 };
#define max(a,b) ((a)>(b)?(a):(b))
#define min(a,b) ((a)<(b)?(a):(b))
#define C_ASSERT(c) _Static_assert(c,#c)
#define UNREFERENCED_PARAMETER(x) (void)(x)
#define RtlCopyMemory memcpy
#define RtlEqualMemory(a,b,n) (!memcmp(a,b,n))
#define NT_SUCCESS(status) ((status)>=0)
#define SioDevice(ptr) ((SIO_DEVICE *)(ptr))
#define WdfInterruptGetDevice(ptr) (ptr)
#define InterlockedIncrement(p) __atomic_add_fetch(p,1,__ATOMIC_SEQ_CST)
#define InterlockedExchange(p,v) __atomic_exchange_n(p,v,__ATOMIC_SEQ_CST)
#define InitializeObjectAttributes(a,n,flags,root,sd) ((void)(*(a)=(flags)))
#define CTL_CODE(t,n,m,a) (((t)<<16)|((a)<<14)|((n)<<2)|(m))
enum { FILE_DEVICE_UNKNOWN=0x22, METHOD_BUFFERED=0, FILE_READ_ACCESS=1 };
#define WdfIoQueueGetDevice(p) (p)
#define InterlockedCompareExchange(p,v,c) __sync_val_compare_and_swap(p,c,v)
static void WdfSpinLockAcquire(void *p);
static void WdfSpinLockRelease(void *p);
static NTSTATUS WdfRequestRetrieveOutputBuffer(WDFREQUEST r,size_t bytes,PVOID *out,PVOID size)
{
    assert(!size); if (bytes>r->capacity) return STATUS_INVALID_BUFFER_SIZE;
    *out=r->data; return STATUS_SUCCESS;
}
static void WdfRequestCompleteWithInformation(WDFREQUEST r,NTSTATUS status,size_t bytes)
{
    r->status=status; r->bytes=bytes;
}
#include "sensor_status.h"
#include "device.inc"

enum { WireBytes=201, MaxTx=640, CharTicks=100 }; /* 100 ns units, 1 Mbaud 8N1 */
typedef struct {
    SIO_DEVICE d;
    pthread_mutex_t irq, gate;
    pthread_cond_t changed;
    pthread_t thread;
    uint64_t now, stopAt, nextChar, lastChar, late, timerFloor, activityAt, releaseAt;
    uint64_t inputAt[MaxTx], initAt[MaxTx], firstValidAt, lastReplyAtTx[MaxTx];
    unsigned inputs, inits, versions, irqCount, dpcs, waits, expiries, blocked, maxFifo;
    unsigned txUsed, length, offset, fifoDepth, fifoCount, head, rtsAt, mtu;
    unsigned measurePeriod, sampleThisRequest, measured, irqBefore, restRaw;
    unsigned changeAtInput, newRaw;
    uint64_t firstMeasured, lastMeasured;
    unsigned pendingDpc, overruns, complete, liveTimer, failTimer, failThread;
    unsigned replyDelay, stopInWait, atWait, joined;
    unsigned silentTail, noRxTimeout, badRequest, truncateTo, flipHeaderAt, flipPayloadAt, latePeer, busyPeerRequests, holdDrag;
    uint64_t noiseUntil, nextNoise;
    unsigned noiseError, noiseAttempts, noiseBytes, noiseWaits;
    unsigned shortInputs, shortAccepted, zeroCrc, wrongCrc, partialCrcAfter;
    unsigned readOnlyHome, failSubmit, inlineCredit, count, txBusy, maxReplies;
    int ignoreRts, corrupt, sendReplies, passive, power, ier, lcr, fcr, mcr, error;
    uint64_t normalQuantum, longestSlice, creditAt, submitAt, workerReadyAt;
    unsigned gathers, timerInitializations, eventInitializations, postJoinCancels;
    unsigned cadenceArms, cadenceCallbacks, cadenceCancels, staleCadence, staleFired, queuedCadence;
    unsigned priority, normalArms, sliceArms, callbacks, canceledSlices, callbackAtDelete;
    unsigned cadenceAtTx[MaxTx], slicesAtTx[MaxTx];
    uint8_t passiveAtTx[MaxTx];
    uint8_t tx[8], wire[216], fifo[32], reports[128][12];
} MODEL;
static MODEL m;
static _Thread_local int irql;
static BOOLEAN Receive(WDFINTERRUPT, ULONG);
static VOID NotifyRx(WDFINTERRUPT, WDFOBJECT);
static VOID ReadReady(PVOID);
static void dispatch(void);
static void advance(void);

static void KeAcquireSpinLock(KSPIN_LOCK *lock,KIRQL *old)
{
    assert(irql<=2); *old=irql; pthread_mutex_lock(lock); irql=2;
}
static void KeReleaseSpinLock(KSPIN_LOCK *lock,KIRQL old)
{
    irql=old; pthread_mutex_unlock(lock);
}
static void WdfInterruptAcquireLock(void *p)
{
    assert(p==&m.d && !irql); pthread_mutex_lock(&m.irq); irql=3;
}
static void WdfInterruptReleaseLock(void *p)
{
    assert(p==&m.d && irql==3); irql=0; pthread_mutex_unlock(&m.irq);
}
static void WdfSpinLockAcquire(void *p) { assert(p && !irql); irql=2; }
static void WdfSpinLockRelease(void *p) { assert(p && irql==2); irql=0; }
static int KeReadStateEvent(KEVENT *e) { assert(irql<=2); return atomic_load(e); }
static void KeClearEvent(KEVENT *e) { assert(irql<=2); atomic_store(e,0); }
static void KeSetEvent(KEVENT *e,int inc,int wait)
{
    assert(irql<=2 && !inc && !wait);
    pthread_mutex_lock(&m.gate); atomic_store(e,1); pthread_cond_broadcast(&m.changed);
    pthread_mutex_unlock(&m.gate);
}
static int WdfInterruptQueueDpcForIsr(void *p)
{
    assert(p && irql==3); m.pendingDpc=1; return 1;
}
static uint64_t KeQueryInterruptTimePrecise(uint64_t *counter)
{
    assert(!irql); *counter=m.now; return m.now;
}
static void KeInitializeEvent(KEVENT *event,int type,int state)
{
    assert(!irql && type==SynchronizationEvent); ++m.eventInitializations; atomic_init(event,state);
}
static void KeInitializeTimerEx(KTIMER *timer,int type)
{
    assert(!irql && type==SynchronizationTimer && !m.timerInitializations++); *timer=(KTIMER){0};
}
static int KeSetTimer(KTIMER *timer,LARGE_INTEGER delay,void *dpc)
{
    assert(!irql && timer==&m.d.DeadlineTimer && delay.QuadPart<0 && !dpc);
    assert(!timer->armed && !m.d.SliceTimer->armed);
    if (m.d.CadenceTimer->armed) assert((uint64_t)-delay.QuadPart<=GatherUs*10 && m.d.NotifyCount);
    if (m.now<m.noiseUntil) ++m.noiseWaits;
    timer->due=m.now+(uint64_t)-delay.QuadPart;
    if ((uint64_t)-delay.QuadPart==GatherUs*10) ++m.gathers;
    if (m.normalQuantum) {
        uint64_t rem=timer->due%m.normalQuantum;
        if (rem) timer->due+=m.normalQuantum-rem;
    }
    timer->armed=1; ++m.normalArms; ++m.waits; return 0;
}
static int KeCancelTimer(KTIMER *timer)
{
    assert(!irql && timer==&m.d.DeadlineTimer);
    if (m.joined) ++m.postJoinCancels;
    int old=timer->armed; timer->armed=0; return old;
}
static PEX_TIMER ExAllocateTimer(TIMER_CALLBACK cb,void *ctx,unsigned flags)
{
    assert(!irql && cb && (ctx==&m.d.SliceElapsed || ctx==&m.d.CadenceElapsed) && flags==EX_TIMER_HIGH_RESOLUTION);
    if (m.failTimer==m.liveTimer+1) return NULL;
    ++m.liveTimer; PEX_TIMER timer=calloc(1,sizeof(*timer));
    assert(timer); timer->cb=cb; timer->context=ctx; return timer;
}
static void ExSetTimer(PEX_TIMER timer,int64_t due,int period,void *params)
{
    assert(!irql && due<0 && !period && !params && m.d.Command==SioInput);
    uint64_t delay=(uint64_t)-due;
    assert(!m.d.SliceTimer->armed && !m.d.CadenceTimer->armed && !m.d.DeadlineTimer.armed);
    if (timer==m.d.CadenceTimer) {
        assert(m.ier && m.d.NextSend==m.d.SentAt+MS_TO_100NS(SioFastMs));
        assert(m.d.NextSend==m.now+delay && SioPeriodMs(&m.d.Cadence,m.now)==SioFastMs);
        ++m.cadenceArms;
    } else {
        assert(timer==m.d.SliceTimer && !m.ier && m.d.Awaiting && delay<=RxSliceUs*10);
        assert(!m.d.FirstBurst && m.fifoCount==0);
        if (delay>m.longestSlice) m.longestSlice=delay;
        ++m.sliceArms;
    }
    timer->armed=1; timer->due=m.now+max(delay,m.timerFloor);
    if (timer==m.d.SliceTimer && m.late) { timer->due+=m.late; m.late=0; }
    if (timer==m.d.SliceTimer && m.silentTail && m.inputs==1 &&
        m.d.Stream.used==WireBytes-m.silentTail) timer->due=m.d.SentAt+RxWindowUs*10;
    ++m.waits;
}
static int ExCancelTimer(PEX_TIMER timer,void *params)
{
    assert(!irql && timer==m.d.CadenceTimer && !params);
    int pending=timer->armed; timer->armed=0;
    if (pending) ++m.cadenceCancels;
    return pending;
}
static void fire_timer(PEX_TIMER timer)
{
    irql=2; timer->armed=0;
    if (timer==m.d.SliceTimer) ++m.callbacks; else ++m.cadenceCallbacks;
    timer->cb(timer,timer->context); irql=0;
}
static void ExDeleteTimer(PEX_TIMER timer,int cancel,int wait,void *params)
{
    assert(!irql && m.liveTimer && cancel && wait && !params && !m.d.DeadlineTimer.armed);
    assert(m.joined || m.failThread || m.failTimer==2);
    if (timer->armed || (timer==m.d.CadenceTimer && m.queuedCadence)) {
        if (timer==m.d.SliceTimer) ++m.canceledSlices;
        if (m.callbackAtDelete) fire_timer(timer);
        m.queuedCadence=0;
    }
    --m.liveTimer; free(timer);
}
static int KeWaitForMultipleObjects(unsigned count,void **objects,int type,int reason,int mode,
                                    int alert,void *timeout,void *blocks)
{
    assert(!irql && count>=2 && count<=4 && !type && !reason && !mode && !alert && !timeout);
    assert(count==4 ? blocks==m.d.GatherWaitBlocks && objects[3]==&m.d.DeadlineTimer : !blocks);
    assert(objects[0]==&m.d.StopEvent);
    int slice=objects[1]==&m.d.SliceElapsed, cadence=objects[1]==&m.d.CadenceElapsed;
    assert(slice ? count==2 : (cadence || objects[1]==&m.d.DeadlineTimer));
    assert(count<3 || objects[2]==&m.d.WorkReady);
    PEX_TIMER high=slice?m.d.SliceTimer:(cadence?m.d.CadenceTimer:NULL);
    uint64_t due=high?high->due:m.d.DeadlineTimer.due;
    if (count==4) due=min(due,m.d.DeadlineTimer.due);
    if (cadence && m.staleCadence && !m.staleFired) {
        m.staleFired=1; /* a callback from an expired, earlier arm */
        irql=2; high->cb(high,high->context); irql=0;
    }
    if ((m.stopInWait==1 && !m.ier) ||
        (m.stopInWait==2 && m.d.FirstBurst) ||
        (m.stopInWait==3 && !m.d.PassiveEnabled && m.d.Awaiting) ||
        (m.stopInWait==4 && cadence) || (m.stopInWait==5 && count==4)) {
        if (cadence) { high->armed=0; m.queuedCadence=1; }
        pthread_mutex_lock(&m.gate);
        m.atWait=1; pthread_cond_broadcast(&m.changed);
        while (!atomic_load(&m.d.StopEvent)) pthread_cond_wait(&m.changed,&m.gate);
        pthread_mutex_unlock(&m.gate);
        return STATUS_WAIT_0;
    }
    for (;;) {
        advance();
        if (atomic_load(&m.d.StopEvent)) return STATUS_WAIT_0;
        if (high) {
            if (m.now>=high->due) { assert(high->armed); fire_timer(high); ++m.expiries; }
            if (atomic_exchange((KEVENT *)objects[1],0)) return STATUS_WAIT_1;
        } else if (m.now>=due) {
            assert(m.d.DeadlineTimer.armed); m.d.DeadlineTimer.armed=0; ++m.expiries; return STATUS_WAIT_1;
        }
        if (count>=3 && m.now>=m.workerReadyAt && atomic_exchange(&m.d.WorkReady,0)) return STATUS_WAIT_2;
        if (count==4 && m.now>=m.d.DeadlineTimer.due) {
            assert(m.d.DeadlineTimer.armed); m.d.DeadlineTimer.armed=0; ++m.expiries; return STATUS_WAIT_3;
        }
        m.now=min(m.now+CharTicks,due);
    }
}
static void *KeGetCurrentThread(void) { return &m.thread; }
static int KeSetPriorityThread(void *thread, int pri)
{
    assert(!irql && thread==&m.thread && pri==8); m.priority=(unsigned)pri; return 8;
}
static void PsTerminateSystemThread(int status) { assert(!irql && !status); }
typedef void (*START)(void *);
static START entry;
static void *start_thread(void *p) { entry(p); return NULL; }
static int PsCreateSystemThread(HANDLE *h,unsigned access,OBJECT_ATTRIBUTES *attr,void *process,
                                void *client,START run,void *p)
{
    assert(!irql && access==SYNCHRONIZE && *attr==OBJ_KERNEL_HANDLE && !process && !client);
    if (m.failThread) return STATUS_INSUFFICIENT_RESOURCES;
    entry=run; *h=&m.thread;
    assert(!pthread_create(&m.thread,NULL,start_thread,p)); return 0;
}
static int ZwWaitForSingleObject(HANDLE h,int alert,void *limit)
{
    assert(!irql && h==&m.thread && !alert && !limit);
    assert(!pthread_join(m.thread,NULL)); m.joined=1; return 0;
}
static void ZwClose(HANDLE h) { assert(h==&m.thread && m.joined); }

static void packet(unsigned cmd,int active)
{
    assert(m.offset==m.length);
    memset(m.wire,0,sizeof(m.wire)); m.offset=0;
    m.length=cmd==SioInput?WireBytes:8;
    m.wire[0]=0x92; m.wire[1]=(uint8_t)(cmd|SioAck); m.wire[2]=(uint8_t)(m.length-8);
    if (cmd==SioInput) {
        uint8_t *p=m.wire+8;
        p[0]=(uint8_t)m.inputs; p[3]=active?(m.holdDrag?0x84:4):0;
        p[7]=p[10]=8; p[8]=p[11]=0x80; p[12]=0x1f;
        if (m.restRaw) {
            for (unsigned i=6;i<=9;i+=3) {
                p[i]=(UCHAR)m.restRaw;
                p[i+1]=(UCHAR)((m.restRaw>>8)|((m.restRaw&15)<<4));
                p[i+2]=(UCHAR)(m.restRaw>>4);
            }
        }
        for (unsigned i=13;i<193;++i) p[i]=(uint8_t)(i*7+p[0]);
        m.wire[6]=m.zeroCrc ? 0 : SioCrc8(p,193);
        if (m.partialCrcAfter && m.inputs>m.partialCrcAfter) {
            p[12]=0x13; /* three IMU samples, still 193 bytes on the wire */
            m.wire[6]=SioCrc8(p,13+3*12);
            if (SioCrc8(p,193)==m.wire[6]) p[192]^=1; /* vary unused padding */
        }
        if (m.wrongCrc) m.wire[6]^=0xff;
    }
    if (cmd==SioInput && m.shortInputs) {
        m.length=SioHeaderBytes+12;
        m.wire[2]=12; m.wire[6]=SioCrc8(m.wire+8,12)^0xff;
    }
    m.wire[7]=SioCrc8(m.wire,7);
    if (cmd==SioInput && m.flipPayloadAt && m.inputs==m.flipPayloadAt)
        m.wire[SioHeaderBytes+3]^=0x80; /* phantom trigger press with a valid header */
    if (cmd==SioInput && (m.corrupt || (m.flipHeaderAt && m.inputs==m.flipHeaderAt))) m.wire[7]^=0x80;
    if (cmd==SioInput && m.inputs==m.badRequest && m.truncateTo) m.length=m.truncateTo;
    if (cmd==SioInput && m.mtu && m.length>m.mtu) m.length=m.mtu;
    m.nextChar=m.now+(8*CharTicks)+m.replyDelay+CharTicks;
}
static void on_command(void)
{
    unsigned cmd=m.tx[1]; uint8_t expect[8]; SioCommand((UCHAR)cmd,expect);
    assert(!memcmp(expect,m.tx,8));
    if (cmd==SioInput) {
        assert(m.inputs<MaxTx);
        m.cadenceAtTx[m.inputs]=m.cadenceArms; m.slicesAtTx[m.inputs]=m.sliceArms;
        m.passiveAtTx[m.inputs]=(UCHAR)m.d.FirstBurst;
        m.lastReplyAtTx[m.inputs]=m.d.LastReply;
        m.inputAt[m.inputs++]=m.now;
        if (m.inputs==m.changeAtInput) m.restRaw=m.newRaw;
        m.sampleThisRequest=m.measurePeriod==SioPeriodMs(&m.d.Cadence,m.now);
        if (m.sampleThisRequest && !m.measured) m.irqBefore=m.irqCount;
        if (m.offset<m.length && m.latePeer) { ++m.busyPeerRequests; return; }
        if (m.inputs==m.badRequest && !m.truncateTo) return;
        if (!m.sendReplies || (m.maxReplies && m.inputs>m.maxReplies)) return;
    } else if (cmd==SioInit) {
        assert(m.inits<MaxTx); m.initAt[m.inits++]=m.now;
    } else { assert(cmd==SioVersion); ++m.versions; }
    packet(cmd,m.activityAt && m.now>=m.activityAt && m.now<m.releaseAt && !m.readOnlyHome);
}
static unsigned ReadReg(SIO_DEVICE *d,unsigned reg)
{
    assert(d==&m.d && m.power);
    if (reg==Mcr) { assert(!irql && !m.ier); return (unsigned)m.mcr; }
    if (reg==Ier) { assert(irql==3); return (unsigned)m.ier; }
    if (reg==Fifo) { assert(irql==3 && m.ier); return m.fifoCount||m.error?4:1; }
    if (reg==Lsr) {
        assert(irql==3 || (!irql && !m.ier));
        unsigned status=(m.txBusy?0:0x20)|(m.fifoCount?1:0)|(unsigned)m.error;
        m.error=0; return status;
    }
    assert(reg==Data && m.fifoCount && ((irql==3 && m.ier) || (!irql && !m.ier)));
    uint8_t b=m.fifo[m.head]; m.head=(m.head+1)%m.fifoDepth; --m.fifoCount; return b;
}
static void WriteReg(SIO_DEVICE *d,unsigned reg,unsigned value)
{
    assert(d==&m.d && m.power);
    if (reg==Lcr) {m.lcr=(int)value; return;}
    if (m.lcr&0x80) { assert(reg==Data || reg==Ier); return; }
    if (reg==Ier) {m.ier=(int)value; return;}
    if (reg==Fifo) {m.fcr=(int)value; m.fifoCount=m.head=0; return;}
    if (reg==Mcr) {m.mcr=(int)value; return;}
    if (reg==Irda) return;
    assert(reg==Data && !irql); m.tx[m.txUsed++]=(UCHAR)value;
    if (m.txUsed==8) {m.txUsed=0; on_command();}
}
static void dispatch(void)
{
    if (m.ier && (m.error || m.fifoCount>=8 ||
                  (!m.noRxTimeout && m.fifoCount && m.now>=m.lastChar+4*CharTicks))) {
        WdfInterruptAcquireLock(&m.d);
        assert(Receive(&m.d,0)); ++m.irqCount;
        WdfInterruptReleaseLock(&m.d);
    }
    if (m.pendingDpc) {
        m.pendingDpc=0; ++m.dpcs; irql=2; NotifyRx(&m.d,&m.d); irql=0;
    }
}
static void noise_byte(void)
{
    ++m.noiseBytes;
    if (m.fifoCount<m.fifoDepth) m.fifo[(m.head+m.fifoCount++)%m.fifoDepth]=0x33;
    m.error|=(int)m.noiseError;
    m.lastChar=m.now;
}
static void advance(void)
{
    if (m.now<m.noiseUntil && m.now>=m.nextNoise) {
        noise_byte(); m.nextNoise=m.now+CharTicks;
    }
    if (m.offset<m.length && m.now>=m.nextChar) {
        if (!m.ignoreRts && m.mcr==0x62 && m.fifoCount>=m.rtsAt) {
            ++m.blocked; /* peer stops at selected threshold incl. in-flight bytes */
        } else {
            uint8_t b=m.wire[m.offset++];
            if (m.fifoCount==m.fifoDepth) {m.error=2; ++m.overruns;}
            else {
                m.fifo[(m.head+m.fifoCount)%m.fifoDepth]=b; ++m.fifoCount;
                if (m.fifoCount>m.maxFifo) m.maxFifo=m.fifoCount;
            }
            m.nextChar=m.now+CharTicks; m.lastChar=m.now;
            if (m.silentTail && m.inputs==1 && m.offset==WireBytes-m.silentTail) {
                m.nextChar=m.d.SentAt+RxWindowUs*10-(m.silentTail+5)*CharTicks;
            }
        }
    }
    dispatch();
    if (m.creditAt && m.now>=m.creditAt) {
        m.creditAt=0; irql=2; ReadReady(&m.d); irql=0;
    }
    if (m.stopAt && m.now>=m.stopAt) {
        /* The real Stop sets these under the IRQ lock before signaling. */
        WdfInterruptAcquireLock(&m.d);
        m.d.Stopping=1; m.d.FirstBurst=m.d.IrqOn=0; m.ier=0;
        WdfInterruptReleaseLock(&m.d);
        atomic_store(&m.d.StopEvent,1);
    }
}
static BOOLEAN PassiveConfigured(WDFDEVICE device) { assert(device==&m.d); return (BOOLEAN)m.passive; }
static int BoardPower(WDFDEVICE device,unsigned on) { assert(device==&m.d && !irql); m.power=(int)on; return 0; }
static int StartHid(SIO_DEVICE *d) { d->Vhf=d; return 0; }
static void TraceState(SIO_DEVICE *d,unsigned state) { (void)d; (void)state; assert(!irql); }
static void SampleHome(SIO_DEVICE *d)
{
    assert(!irql && d->IrqOn && d->Stream.total==(m.shortInputs?20:WireBytes));
    assert(!memcmp(d->Stream.bytes,m.wire,d->Stream.total));
    if (m.shortInputs) {
        assert(d->Stream.bytes[6]!=SioCrc8(d->Stream.bytes+8,12)); ++m.shortAccepted;
    } else if (d->Crc.State==SioCrcEnforced) assert(d->Stream.bytes[6]==SioCrc8(d->Stream.bytes+8,WireBytes-8));
    if (!m.complete) m.firstValidAt=m.now;
    ++m.complete;
    if (m.sampleThisRequest) {
        if (!m.measured) m.firstMeasured=m.now;
        m.lastMeasured=m.now;
        if (++m.measured==500) atomic_store(&d->StopEvent,1);
    }
    d->HomeDown=m.readOnlyHome && m.now>=m.activityAt && m.now<m.releaseAt;
}
static int VhfReadReportSubmit(void *p,HID_XFER_PACKET *x)
{
    assert(p==&m.d && irql<=2);
    if (m.failSubmit) return -1;
    if (!m.count) m.submitAt=m.now;
    if (m.count<128) memcpy(m.reports[m.count],x->reportBuffer,x->reportBufferLen);
    ++m.count;
    if (m.inlineCredit) ReadReady(p);
    return 0;
}
/* SioCommand is the first operation in the production Transmit. Count entry
 * attempts, including preflights which consume errors and send no bytes. */
static void count_command(UCHAR command,UCHAR out[SioHeaderBytes])
{
    if (m.now<m.noiseUntil) {
        ++m.noiseAttempts; m.now+=CharTicks; noise_byte();
    }
    SioCommand(command,out);
}
#define SioCommand count_command
#include "driver.inc"
#undef SioCommand

static void setup(int passive)
{
    memset(&m,0,sizeof(m)); irql=0;
    assert(!pthread_mutex_init(&m.irq,NULL) && !pthread_mutex_init(&m.gate,NULL));
    assert(!pthread_cond_init(&m.changed,NULL) && !pthread_mutex_init(&m.d.HidLock,NULL));
    KeInitializeTimerEx(&m.d.DeadlineTimer,SynchronizationTimer);
    KeInitializeEvent(&m.d.SliceElapsed,SynchronizationEvent,FALSE);
    KeInitializeEvent(&m.d.CadenceElapsed,SynchronizationEvent,FALSE);
    atomic_init(&m.d.StopEvent,0); atomic_init(&m.d.WorkReady,0); atomic_init(&m.d.HidQuiet,1);
    m.d.Device=m.d.Interrupt=m.d.SnapshotLock=&m.d;
    m.passive=passive; m.sendReplies=1; m.fifoDepth=32; m.rtsAt=30;
    m.replyDelay=10000; m.now=100000; m.inlineCredit=1; m.d.ReadCredit=1;
    assert(!EnterD0(&m.d,0)); assert(m.fcr==0x87 && m.mcr==0x62);
    WdfInterruptAcquireLock(&m.d); assert(!Enable(&m.d,&m.d)); WdfInterruptReleaseLock(&m.d);
}
static void finish(void)
{
    WdfInterruptAcquireLock(&m.d); assert(!Disable(&m.d,&m.d)); WdfInterruptReleaseLock(&m.d);
    assert(!ExitD0(&m.d,0) && !m.power && !m.liveTimer);
    irql=2; NotifyRx(&m.d,&m.d); irql=0; /* a stale DPC only sets a device-lifetime event */
    WdfInterruptAcquireLock(&m.d); assert(!Receive(&m.d,0)); WdfInterruptReleaseLock(&m.d);
    assert(!pthread_mutex_destroy(&m.d.HidLock) && !pthread_cond_destroy(&m.changed));
    assert(!pthread_mutex_destroy(&m.gate) && !pthread_mutex_destroy(&m.irq));
}
static void simulate(unsigned durationMs)
{
    /* Tests that begin directly in input mode assume a preceding Version ACK. */
    if (m.d.Command==SioInput && !m.d.LastReply) m.d.LastReply=m.now;
    m.stopAt=m.now+MS_TO_100NS(durationMs);
    assert(!Start(&m.d,0)); assert(!pthread_join(m.thread,NULL)); m.joined=1;
    /* The time-limited simulation has already joined this handle. */
    m.d.Thread=NULL; DeleteTimers(&m.d);
}
static void stop_sim(void) { assert(!Stop(&m.d,0)); finish(); }

static void cadence(unsigned readerMode)
{
    setup(1);
    m.activityAt=m.now+MS_TO_100NS(615); m.releaseAt=m.activityAt+MS_TO_100NS(128);
    m.readOnlyHome=readerMode;
    simulate(1500);
    unsigned settled=0,active=0,settledAgain=0;
    for (unsigned i=1;i<m.inputs;++i) {
        uint64_t t=m.inputAt[i-1], gap=m.inputAt[i]-t;
        assert(gap==MS_TO_100NS(8) || gap==MS_TO_100NS(20));
        if (t>=m.activityAt-MS_TO_100NS(75) && t<m.activityAt) {
            assert(gap==MS_TO_100NS(20)); ++settled;
        }
        if (t>=m.activityAt && t<m.releaseAt-MS_TO_100NS(8)) {
            assert(gap==MS_TO_100NS(8)); ++active;
        }
        if (t>=m.releaseAt+MS_TO_100NS(530)) {
            assert(gap==MS_TO_100NS(20)); ++settledAgain;
        }
    }
    assert(settled>=3 && active>=12 && settledAgain>=8);
    assert(m.inits==1 && m.versions==1 && m.d.PassiveEnabled && !m.d.WindowTimeouts);
    assert((unsigned)m.d.InputFrames==m.complete && m.inputs-m.complete<=1);
    assert(m.d.RxLosses==0 && m.irqCount==(unsigned)m.d.PassiveWindows+
           26u*(m.inputs-(unsigned)m.d.PassiveWindows)+2 &&
           m.dpcs==(unsigned)m.d.PassiveWindows+2u*(m.inputs-(unsigned)m.d.PassiveWindows)+2); /* two handshake acks */
    printf("PASS %s activity, single flight, neutral replies and VHF credits preserve TX deadlines; %u complete frames\n",
           readerMode?"GPIO Home":"button",m.complete);
    stop_sim();
}

static void rates(int passive,int active)
{
    setup(passive);
    const uint64_t origin=m.now;
    if (active) { m.activityAt=1; m.releaseAt=UINT64_MAX; }
    /* A settled, one-second window, starting exactly on a send deadline. */
    m.d.Command=SioInput; m.d.Cadence.neutral=!active;
    m.now+=MS_TO_100NS(600);
    m.d.Cadence.neutralSince=origin;
    simulate(1000);
    assert(m.inputs==(active?125u:50u) && m.complete==m.inputs && !m.d.RxLosses);
    assert(m.irqCount==m.inputs*((passive && active)?1u:26u));
    assert((unsigned)(active?m.d.FastRequests:m.d.IdleRequests)==m.inputs);
    assert(m.d.Sensor.Samples==15*m.inputs && m.d.PassiveEnabled==passive);
    printf("MODEL %s %s frames/s=%u UART_ISR/s=%u DPC/s=%u timer-arms/s=%u expiries/s=%u\n",
           passive?"PASSIVE":"IRQ-8B",active?"active":"idle",m.inputs,m.irqCount,m.dpcs,m.waits,m.expiries);
    stop_sim();
}

static void desktop_cadence(void)
{
    const unsigned centers[]={1850,2250};
    for (unsigned c=0;c<2;++c) for (unsigned mouse=0;mouse<=1;++mouse) {
        setup(1); m.d.Command=SioInput; m.restRaw=centers[c]; m.d.Pointer.disabled=(UCHAR)!mouse;
        simulate(1000);
        assert(m.inputs==m.complete && m.d.LastPad.Axis[0]==SioAxis((int)m.restRaw));
        assert(m.count<=sizeof(m.reports)/sizeof(m.reports[0]));
        unsigned moving=0;
        for (unsigned r=0;r<m.count;++r)
            if (m.reports[r][0]==2 && (m.reports[r][2] || m.reports[r][3])) ++moving;
        if (mouse) assert(moving>60 && m.d.FastRequests==125 && !m.d.IdleRequests);
        else assert(!moving && m.d.IdleRequests>0);
        for (unsigned n=1;n<m.inputs;++n) {
            int settled=!mouse && m.inputAt[n-1]-m.inputAt[0]>=MS_TO_100NS(500);
            assert(m.inputAt[n]-m.inputAt[n-1]==MS_TO_100NS(settled?20:8));
        }
        stop_sim();
    }
    /* Both positions fit the same anchor band. The first 20 ms of small
     * deflection accumulates a fraction, the second emits a mouse count. */
    setup(1); m.d.Command=SioInput; m.restRaw=2157; m.newRaw=2200; m.changeAtInput=70;
    simulate(900);
    assert(m.inputs>=72 && m.inputAt[69]-m.inputAt[68]==MS_TO_100NS(20));
    assert(m.inputAt[70]-m.inputAt[69]==MS_TO_100NS(20));
    assert(m.inputAt[71]-m.inputAt[70]==MS_TO_100NS(8));
    stop_sim();

    /* Exercise each component independently. Test the report before any
     * change suppression in the HID queue, including an already-held button. */
    const unsigned byteForAxis[]={2,3,5,4}; /* dx, dy, pan, wheel */
    setup(1); m.d.Vhf=&m.d;
    SIO_PAD pad={.hat=SioNeutralHat};
    (void)SubmitDesktop(&m.d,&pad,m.now);
    for (unsigned axis=0;axis<4;++axis) {
        pad.axis[axis]=8000;
        unsigned n;
        for (n=0;n<150;++n) {
            unsigned before=m.count;
            m.now+=MS_TO_100NS(8);
            if (SubmitDesktop(&m.d,&pad,m.now)) {
                assert(m.count==before+1 && m.reports[before][0]==2 && m.reports[before][byteForAxis[axis]]);
                break;
            }
            assert(m.count==before);
        }
        assert(n<150);
        pad.axis[axis]=0;
    }
    pad.buttons=SioPadZr;
    assert(SubmitDesktop(&m.d,&pad,m.now) && m.d.MouseButtons==1);
    unsigned held=m.count;
    assert(SubmitDesktop(&m.d,&pad,m.now) && m.count==held);
    pad.buttons=0;
    assert(!SubmitDesktop(&m.d,&pad,m.now) && !m.d.MouseButtons);
    stop_sim();
    puts("PASS P1-1 raw 1850/2250: gamepad-only settles at 500 ms; moving desktop stays at 8 ms for 1 s; dx/dy/wheel/pan/held button");
}

static unsigned hardware_matrix(void)
{
    unsigned missed=0;
    for (unsigned floorUs=1000;floorUs<=1500;floorUs+=500) {
        for (unsigned watermark=16;watermark<=32;watermark+=8) {
            for (unsigned idle=0;idle<=1;++idle) {
                setup(1); m.d.Command=SioInput;
                m.rtsAt=watermark; m.replyDelay=15000; m.timerFloor=floorUs*10u;
                m.normalQuantum=156250; m.restRaw=idle?1850:2250;
                /* This physical offset moves an enabled desktop pointer. */
                m.d.Pointer.disabled=(UCHAR)idle;
                m.measurePeriod=idle?SioIdleMs:SioFastMs;
                if (!idle) { m.activityAt=1; m.releaseAt=UINT64_MAX; }
                simulate(20000);
                unsigned windows=0;
                for(unsigned n=0;n<m.inputs;++n) windows+=m.passiveAtTx[n]!=0;
                assert(m.measured==500 && m.inputs==m.complete && m.d.PassiveWindows==(LONG)windows);
                assert(m.d.PassiveEnabled && !m.d.WindowTimeouts && !m.d.RxLosses && !m.overruns);
                assert(!m.inits && !m.versions && m.irqCount==windows+26u*(m.inputs-windows));
                assert(m.irqCount-m.irqBefore==500u*(idle?26u:1u));
                if(idle) {
                    unsigned first=m.inputs-500;
                    for(unsigned n=first;n<m.inputs;++n)
                        assert(!m.passiveAtTx[n] && m.slicesAtTx[n]==m.slicesAtTx[first]);
                    assert(m.sliceArms==m.slicesAtTx[first]);
                }
                assert(m.d.Sensor.Samples==15*m.inputs && m.d.Crc.State==SioCrcEnforced && !m.d.Crc.Mismatches);
                assert(m.d.LastPad.Axis[0]==SioAxis((int)m.restRaw) && m.d.LastPad.Axis[2]==-SioAxis((int)m.restRaw));
                assert((idle?m.d.IdleRequests:m.d.FastRequests)==500 && m.maxFifo==watermark && m.priority==8);
                TEST_REQUEST timing={.capacity=32}; ReadSensor(&m.d,&timing,32,0,IOCTL_SWSIO_GET_TIMING_STATS);
                assert(!timing.status && timing.bytes==32 && timing.data[0]==1 && timing.data[7]==0);
                /* First IRQ at 8 RX bytes after an 8-byte TX. MMIO and DPC
                 * cost zero model time. Each later wake can drain at most RTS. */
                unsigned sleeps=(WireBytes-8+watermark-1)/watermark;
                uint64_t exchange=16*CharTicks+m.replyDelay+sleeps*m.timerFloor;
                uint64_t expected=499*(idle?MS_TO_100NS(SioIdleMs):max(exchange,MS_TO_100NS(m.measurePeriod)));
                uint64_t span=m.lastMeasured-m.firstMeasured;
                if (idle) assert(span+m.normalQuantum>=expected && span<=expected+m.normalQuantum);
                else assert(span==expected);
                double hz=499.0*10000000.0/(double)span;
                int met=idle ? hz>=49.5 && hz<=50.5 : hz>=100.0 && hz<=125.0;
                if (!met) ++missed;
                printf("MATRIX %s RTS=%u floor_us=%u turnaround_us=1500 frames=%u irq=%u timeouts=%d lost=%d passive=%d first=%llu last=%llu Hz=%.3f target=%s\n",
                       idle?"idle":"active",watermark,floorUs,m.measured,m.irqCount-m.irqBefore,
                       m.d.WindowTimeouts,m.d.RxLosses,m.d.PassiveEnabled,
                       (unsigned long long)m.firstMeasured,(unsigned long long)m.lastMeasured,hz,met?"PASS":"FAIL");
                stop_sim();
            }
        }
    }
    return missed;
}

static void adverse(void)
{
    setup(1); m.d.Command=SioInput; m.workerReadyAt=m.now+MS_TO_100NS(8);
    simulate(45);
    assert(m.firstValidAt>m.workerReadyAt && m.firstValidAt<m.inputAt[0]+RxWindowUs*10);
    assert(!m.d.WindowTimeouts && m.d.PassiveEnabled && !m.d.RxLosses && m.irqCount==m.inputs);
    stop_sim();

    setup(1); m.d.Command=SioInput; m.d.Cadence.neutral=1;
    m.now+=MS_TO_100NS(601); m.timerFloor=MS_TO_100NS(1); m.replyDelay=MS_TO_100NS(2);
    simulate(1000); assert(m.inputs==50 && m.complete==50 && m.irqCount==1300 && !m.sliceArms);
    assert(!m.overruns && !m.d.RxLosses && m.d.PassiveEnabled);
    printf("MODEL idle 2 ms turnaround, 1 ms timer floor: 50 frames, 1300 UART IRQs, %u ordinary timer expiries, zero RX slices\n",m.expiries);
    stop_sim();

    setup(1);
    m.d.Command=SioInput; m.timerFloor=MS_TO_100NS(1); m.rtsAt=30;
    simulate(100);
    assert(m.blocked && m.maxFifo==30 && !m.overruns && !m.d.RxLosses && m.complete);
    assert(m.d.PassiveEnabled && m.irqCount==m.inputs && !m.d.WindowTimeouts);
    for (unsigned i=1;i<m.inputs;++i) assert(m.inputAt[i]-m.inputAt[i-1]>=MS_TO_100NS(8));
    stop_sim();

    setup(1); m.d.Command=SioInput; m.late=MS_TO_100NS(26);
    simulate(100); assert(m.blocked && m.maxFifo<=32 && !m.d.RxLosses && !m.overruns);
    assert(m.d.PassiveWindows==1 && m.d.WindowTimeouts==1 && !m.d.PassiveEnabled && m.complete>=8);
    stop_sim();

    setup(1); m.d.Command=SioInput; m.late=MS_TO_100NS(3); m.ignoreRts=1;
    simulate(380); assert(m.overruns && m.d.RxLosses==1 && !m.d.PassiveEnabled);
    assert(!m.inits && !m.versions && m.complete && m.complete<m.inputs);
    stop_sim();

    setup(1); m.d.Command=SioInput; m.sendReplies=0;
    simulate(350);
    assert(m.inputs>=38 && m.inits==1 && m.versions==1 && !m.complete && !m.d.PassiveEnabled);
    assert(m.initAt[0]-m.inputAt[0]==MS_TO_100NS(ResponseMs) && m.d.WindowTimeouts==1 && !m.d.RxLosses);
    stop_sim();

    /* A held button is released after 300 ms without any valid reply. */
    setup(1); m.d.Command=SioInput; m.maxReplies=1; m.activityAt=1; m.releaseAt=UINT64_MAX;
    simulate(350); assert(m.complete==1 && m.inits==1 && !m.d.LastPad.Buttons && !m.d.Sensor.Flags);
    assert(m.d.LastPad.Hat==SioNeutralHat && !m.d.MouseButtons);
    assert(m.initAt[0]==m.firstValidAt+MS_TO_100NS(ResponseMs));
    stop_sim();

    setup(1); m.d.Command=SioInput; m.mtu=29;
    simulate(360); assert(!m.complete && m.inits==1 && !m.d.RxLosses);
    assert(m.inputs>=38 && m.inputAt[1]-m.inputAt[0]==MS_TO_100NS(8));
    stop_sim();

    setup(1); m.d.Command=SioInput; m.corrupt=1;
    simulate(350); assert(!m.complete && m.inits==1 && !m.d.RxLosses);
    stop_sim();

    setup(1); m.d.Command=SioInput; m.replyDelay=MS_TO_100NS(10); m.latePeer=1;
    simulate(100); assert(!m.d.PassiveEnabled && m.d.WindowTimeouts==1 && !m.d.RxLosses && m.complete);
    assert(!m.inits && m.busyPeerRequests && m.inputs-m.complete-m.busyPeerRequests<=1);
    stop_sim();

    setup(1); m.d.Command=SioInput;
    m.d.SentInput=1; m.d.Cadence.neutral=1; m.now+=MS_TO_100NS(600);
    m.d.SentAt=m.now; m.d.NextSend=m.now+MS_TO_100NS(20);
    uint64_t expected=m.now+MS_TO_100NS(8);
    packet(SioInput,1); /* unsolicited input arrives during an idle listen interval */
    simulate(55); assert(m.complete>=3 && m.inputAt[0]==expected && !m.d.RxLosses);
    stop_sim();
    setup(1); m.d.Command=SioInput; m.d.SentInput=1; m.d.Cadence.neutral=1;
    m.now+=MS_TO_100NS(600); m.d.SentAt=m.now; m.d.NextSend=m.now+MS_TO_100NS(20);
    expected=m.d.NextSend; packet(SioInput,0);
    atomic_store(&m.d.WorkReady,1); /* stale IRQ/read-ready hint */
    simulate(45); assert(m.complete==3 && m.inputs==2 && m.inputAt[0]==expected);
    assert(m.inputAt[1]-m.inputAt[0]==MS_TO_100NS(20));
    stop_sim();

    setup(1); m.d.Command=SioInput; m.fifoDepth=16; m.rtsAt=8; m.timerFloor=MS_TO_100NS(1);
    simulate(120); assert(m.blocked && !m.overruns && !m.d.RxLosses && m.complete);
    assert(!m.d.PassiveEnabled && m.d.WindowTimeouts==1 && m.irqCount>m.inputs);
    stop_sim();

    setup(1); m.d.Command=SioInput; m.txBusy=1; simulate(610);
    assert(!m.inputs && !m.inits && m.d.Command==SioInit && m.waits<50);
    stop_sim();
    puts("PASS RTS backpressure, delayed scheduling, peer ignoring RTS, timeout recovery, partial/invalid/late and unsolicited frames");
}

static void hid_wake(void)
{
    for (int alongsideRx=0;alongsideRx<=1;++alongsideRx) {
        setup(0); m.d.Command=SioInput; m.d.NextSend=m.now+MS_TO_100NS(20);
        m.d.Vhf=&m.d; m.d.ReadCredit=0; m.inlineCredit=0;
        UCHAR data[]={1,0}; HID_XFER_PACKET x={data,2,1};
        assert(!QueueHid(&m.d,&x));
        if (alongsideRx) packet(SioInput,0);
        uint64_t credit=m.now+MS_TO_100NS(2);
        m.creditAt=credit;
        simulate(7);
        assert(m.submitAt==credit && !m.inputs && m.complete==(unsigned)alongsideRx);
        assert(m.gathers==(unsigned)alongsideRx);
        stop_sim();
    }

    setup(0); m.d.Command=SioInput; m.d.NextSend=m.now+MS_TO_100NS(20);
    packet(SioInput,0);
    for (unsigned n=0;n<WireBytes-7;++n) assert(!SioPush(&m.d.Stream,m.wire[n]));
    m.offset=WireBytes-7;
    simulate(7);
    assert(!m.gathers && m.complete==1 && m.firstValidAt==m.lastChar+4*CharTicks);
    stop_sim();
    puts("PASS P2-3 HID-only and mid-gather credits submit on wake; seven-byte PIO suffix parses at timeout IRQ with zero gather");
}

static void timer_scope(void)
{
    for (int passive=0;passive<=1;++passive) {
        setup(passive); m.d.Command=SioInput; m.now+=MS_TO_100NS(600); m.d.Cadence.neutral=1;
        simulate(1000);
        assert(m.inputs==50 && m.complete==50 && m.normalArms && !m.d.DeadlineTimer.armed);
        assert(!m.cadenceArms && !m.sliceArms && !m.callbacks && !m.d.WindowTimeouts);
        printf("PASS P2-2 idle %s: %u ordinary arms, %u RX slices, max %llu us, zero high-res arms throughout RX and cadence\n",
               passive?"PASSIVE":"PIO",m.normalArms,m.sliceArms,(unsigned long long)(m.longestSlice/10));
        stop_sim();
    }
    for (int passive=0;passive<=1;++passive) for (int active=0;active<=1;++active) {
        setup(passive); m.d.Command=SioInput; m.now+=MS_TO_100NS(600); m.d.Cadence.neutral=!active;
        if (active) { m.activityAt=1; m.releaseAt=UINT64_MAX; m.staleCadence=1; }
        m.normalQuantum=156250; simulate(1000);
        if (active) {
            assert(m.inputs==125 && m.complete==125 && m.cadenceArms>=125 && m.cadenceArms<=251 && m.staleFired);
        } else {
            assert(m.complete>=49 && m.complete<=51 && !m.cadenceArms && !m.sliceArms && !m.d.WindowTimeouts);
        }
        assert(!m.d.RxLosses && m.inputs-m.complete<=1);
        for (unsigned n=1;n<m.inputs;++n)
            assert(m.inputAt[n]-m.inputAt[n-1]>=MS_TO_100NS(8));
        printf("PASS N2 15.625 ms %s/%s: %u TX %u valid %u UART ISR %u cadence arms %u slice arms\n",
               passive?"auto":"PIO",active?"active":"idle",m.inputs,m.complete,m.irqCount,m.cadenceArms,m.sliceArms);
        stop_sim();
    }
    setup(1); m.d.Command=SioInput; m.activityAt=1; m.releaseAt=UINT64_MAX;
    m.normalQuantum=156250; m.timerFloor=MS_TO_100NS(1); m.replyDelay=MS_TO_100NS(2);
    simulate(1000);
    assert(m.complete>=108 && m.complete<=110 && m.inputs-m.complete<=1 && m.irqCount>=m.complete && m.irqCount<=m.inputs && !m.d.RxLosses && m.d.PassiveEnabled);
    printf("PASS N2 combined 15.625 ms ordinary tick, 1 ms high-timer floor, 2 ms MCU: %u active frames/s and %u UART ISR/s\n",
           m.complete,m.irqCount);
    stop_sim();
    setup(1); m.d.Command=SioInput; m.sendReplies=0; simulate(305);
    assert(!m.sliceArms && m.normalArms && m.inits==1);
    stop_sim();
}

static void coarse_transition(void)
{
    setup(1); m.d.Command=SioInput; m.now+=MS_TO_100NS(600); m.d.Cadence.neutral=1;
    m.normalQuantum=156250; m.activityAt=m.now+MS_TO_100NS(240);
    m.releaseAt=m.activityAt+MS_TO_100NS(720);
    simulate(1800);
    unsigned idle=0, active=0;
    for (unsigned n=1;n<m.inputs;++n) {
        uint64_t before=m.inputAt[n-1], after=m.inputAt[n];
        if (after<m.activityAt || before>m.releaseAt+MS_TO_100NS(560)) {
            assert(m.cadenceAtTx[n]==m.cadenceAtTx[n-1] && m.slicesAtTx[n]==m.slicesAtTx[n-1] && !m.passiveAtTx[n-1]);
            assert(after-before>=MS_TO_100NS(8)); ++idle;
        }
        if (before>m.activityAt+MS_TO_100NS(55) && after<m.releaseAt) {
            assert(after-before==MS_TO_100NS(8)); ++active;
        }
    }
    assert(idle>=12 && active>=75 && !m.d.RxLosses);
    stop_sim();
    puts("PASS N2 coarse idle->game->idle: ordinary idle cadence with zero RX slices, continuous 8 ms requests during game");
}

static void recover_passive(void)
{
    setup(1); m.d.Command=SioInput; m.now+=MS_TO_100NS(600); m.d.Cadence.neutral=1;
    m.activityAt=m.now+MS_TO_100NS(1000); m.releaseAt=UINT64_MAX;
    m.late=MS_TO_100NS(26); /* Idle PIO must not pre-qualify the first active timeout. */
    simulate(2000);
    unsigned first=0;
    while(first<m.inputs && !m.passiveAtTx[first]) ++first;
    assert(first>=49 && first<=51 && m.inputs>first+65 && m.d.WindowTimeouts==1);
    for(unsigned n=first+1;n<=first+64;++n) assert(!m.passiveAtTx[n]);
    assert(m.passiveAtTx[first+65] && m.d.PassiveEnabled && !m.d.RxLosses);
    stop_sim();
    puts("PASS idle PIO frames do not shorten the 64-frame recovery after the first active timeout");
    for (unsigned damaged=0;damaged<=1;++damaged) {
        setup(1); m.d.Command=SioInput; m.late=MS_TO_100NS(26);
        m.activityAt=1; m.releaseAt=UINT64_MAX;
        if (damaged) m.flipPayloadAt=30;
        simulate(1000);
        unsigned firstRetry=damaged ? 95 : 66; /* request numbers start at one */
        assert(m.passiveAtTx[0] && m.inputs>firstRetry && m.d.PassiveEnabled);
        for (unsigned n=2;n<firstRetry;++n) assert(!m.passiveAtTx[n-1]);
        for (unsigned n=firstRetry;n<=m.inputs;++n) assert(m.passiveAtTx[n-1]);
        assert(m.d.WindowTimeouts==1 && !m.d.RxLosses && m.priority==8);
        stop_sim();
    }
    setup(0); m.d.Command=SioInput; m.activityAt=1; m.releaseAt=UINT64_MAX;
    simulate(1200);
    assert(m.complete>2*RecoverPioFrames && !m.d.PassiveWindows && !m.d.PassiveEnabled && !m.d.CleanPio);
    stop_sim();
    puts("PASS P2-2 retry after exactly 64 clean PIO transactions, CRC restarts qualification, registry-forced PIO stays selected");
}

static void short_pio_recovery(void)
{
    setup(1); m.d.Command=SioInput; m.late=MS_TO_100NS(26); m.shortInputs=1;
    m.activityAt=1; m.releaseAt=UINT64_MAX;
    simulate(800);
    assert(m.shortAccepted>65 && m.shortAccepted==m.complete && !m.inits && !m.d.RxLosses);
    assert(m.passiveAtTx[0] && !m.passiveAtTx[64] && m.passiveAtTx[65]);
    stop_sim();
    puts("PASS nit-2 accepted 12-byte payloads with a nonmatching optional CRC qualify the probe after 64 clean PIO requests");
}

static SWSIO_CRC_STATS read_crc(void)
{
    TEST_REQUEST r={.capacity=28};
    ReadSensor(&m.d,&r,r.capacity,0,IOCTL_SWSIO_GET_CRC_STATS);
    assert(r.status==0 && r.bytes==28 && IOCTL_SWSIO_GET_CRC_STATS==0x22608c);
    SWSIO_CRC_STATS crc; memcpy(&crc,r.data,sizeof(crc)); assert(crc.Version==1);
    return crc;
}

static void one_crc_frame(int match)
{
    m.offset=m.length;
    packet(SioInput,1);
    if (!match) { m.wire[6]^=0xff; m.wire[7]=SioCrc8(m.wire,7); }
    for (unsigned n=0;n<WireBytes;++n)
        if (SioPush(&m.d.Stream,m.wire[n])) Frame(&m.d,m.now);
}

static void payload_crc(void)
{
    for (int passive=0;passive<=1;++passive) {
        setup(passive); m.d.Command=SioInput; m.d.Cadence.neutral=1;
        m.now+=MS_TO_100NS(600); m.flipPayloadAt=9;
        simulate(220);
        assert(m.inputs==11 && m.complete==10 && m.d.InputFrames==10 && m.d.Sensor.Samples==150);
        assert(m.lastReplyAtTx[9]==m.lastReplyAtTx[8]);
        assert(m.d.Crc.State==SioCrcEnforced && m.d.Crc.Rejected==1);
        for (unsigned n=1;n<m.inputs;++n) assert(m.inputAt[n]-m.inputAt[n-1]==MS_TO_100NS(20));
        for (unsigned n=0;n<m.count;++n) assert(m.reports[n][1]==0);
        assert(!m.d.RxLosses && !m.inits && !m.d.LastPad.Buttons);
        stop_sim();
    }
    setup(1); m.d.Command=SioInput;
    for (unsigned n=1;n<=8;++n) {
        one_crc_frame(1);
        assert(read_crc().State==(n<8?SioCrcLearning:SioCrcEnforced) && m.d.InputFrames==(LONG)n);
    }
    for (unsigned pos=8;pos<WireBytes;++pos) {
        for (unsigned bit=0;bit<8;++bit) {
            LONG accepted=m.d.InputFrames;
            uint64_t lastReply=m.d.LastReply;
            m.d.Awaiting=1;
            m.d.Stream.bytes[pos]^=(UCHAR)(1u<<bit);
            m.now+=MS_TO_100NS(8);
            Frame(&m.d,m.now);
            assert(m.d.InputFrames==accepted && m.d.LastReply==lastReply && m.d.Awaiting);
            m.d.Stream.bytes[pos]^=(UCHAR)(1u<<bit);
            m.now+=MS_TO_100NS(8);
            Frame(&m.d,m.now);
            assert(m.d.InputFrames==accepted+1 && !m.d.Awaiting);
        }
    }
    SWSIO_CRC_STATS crc=read_crc();
    assert(crc.State==SioCrcEnforced && crc.Rejected==1544 && crc.Mismatches==1544 && crc.LearningFrames==8);
    stop_sim();
    puts("PASS N1 / P2-4 8 matches lock, all 1544 payload flips rejected and counted, both paths preserve HID/heartbeat");
}

static void crc_fuse(void)
{
    /* All replies have valid headers. After the eighth, the MCU covers only
     * its three samples. Exercise both receive paths and both cadences. */
    for (int passive=0;passive<=1;++passive) for (int idle=0;idle<=1;++idle) {
        setup(passive); m.d.Command=SioInput; m.partialCrcAfter=8;
        m.now+=MS_TO_100NS(600); m.d.Cadence.neutral=(BOOLEAN)idle;
        if (idle) m.normalQuantum=156250;
        else { m.activityAt=m.now+MS_TO_100NS(6); m.releaseAt=UINT64_MAX; m.holdDrag=1; }
        simulate(idle?900:240);
        SWSIO_CRC_STATS crc=read_crc();
        assert(crc.State==SioCrcDisabled && crc.Rejected==15 && crc.LearningFrames==8);
        assert(crc.FullFrames>=25 && crc.Mismatches==crc.FullFrames-8 && m.complete==crc.FullFrames-15);
        for (unsigned n=9;n<24;++n) assert(m.lastReplyAtTx[n]==m.lastReplyAtTx[8]);
        assert(m.lastReplyAtTx[24]>m.inputAt[23] && !m.inits && !m.versions && !m.d.RxLosses);
        assert(m.d.Sensor.Samples==8*15+(m.complete-8)*3);
        if (idle) assert(m.inputAt[23]-m.inputAt[7]>MS_TO_100NS(ResponseMs) && !m.cadenceArms && !m.sliceArms);
        else {
            unsigned held[3]={0};
            assert(m.d.LastPad.Buttons && m.d.MouseButtons && m.count<=128);
            for (unsigned n=0;n<m.count;++n) {
                unsigned id=m.reports[n][0];
                if (id==1 || id==2) {
                    assert(!held[id] || m.reports[n][1]);
                    held[id]|=m.reports[n][1];
                }
            }
            assert(held[1] && held[2]);
        }
        stop_sim();
    }
    /* A real outage partway through qualification must still release held inputs. */
    setup(1); m.d.Command=SioInput; m.activityAt=m.now+MS_TO_100NS(6); m.releaseAt=UINT64_MAX; m.holdDrag=1;
    m.partialCrcAfter=8; m.maxReplies=12;
    simulate(430);
    assert(m.d.Crc.State==SioCrcEnforced && m.d.Crc.Rejected==4 && m.inits==1 && m.versions==1);
    assert(m.initAt[0]>=m.inputAt[11]+MS_TO_100NS(ResponseMs) &&
           m.initAt[0]<m.inputAt[11]+MS_TO_100NS(ResponseMs+SioFastMs));
    assert(!m.d.LastPad.Buttons && !m.d.MouseButtons);
    stop_sim();
    puts("PASS R3-1 n=15 to n=3: 15 rejects, mismatch 16 delivered, held HID retained, coarse idle survives 300 ms, silence releases");
}

static void crc_learning(void)
{
    for (int zero=0;zero<=1;++zero) {
        setup(1); m.d.Command=SioInput; m.zeroCrc=(unsigned)zero; m.wrongCrc=(unsigned)!zero;
        m.activityAt=m.now+MS_TO_100NS(6); m.releaseAt=UINT64_MAX; m.holdDrag=1;
        simulate(800);
        SWSIO_CRC_STATS crc=read_crc();
        assert(crc.State==SioCrcDisabled && crc.LearningFrames<=32 && !crc.Rejected);
        assert(m.inputs==100 && m.complete==100 && crc.FullFrames==100 && crc.Mismatches>=90);
        assert(!m.inits && !m.versions && m.d.MouseButtons && m.d.LastPad.Buttons && m.d.Sensor.Samples==1500);
        unsigned held=0;
        for (unsigned n=0;n<m.count;++n) if (m.reports[n][0]==1) {
            assert(!held || m.reports[n][1]); held|=m.reports[n][1];
        }
        assert(held);
        ResetLink(&m.d); assert(read_crc().State==SioCrcDisabled);
        stop_sim();
    }
    setup(1); m.d.Command=SioInput;
    for (unsigned n=1;n<=13;++n) {
        one_crc_frame(n!=5);
        assert(m.d.InputFrames==(LONG)n && !m.d.Crc.Rejected && m.d.Crc.State==(n<13?SioCrcLearning:SioCrcEnforced));
    }
    assert(m.d.Crc.Mismatches==1 && m.d.Crc.LearningFrames==13);
    for (unsigned n=0;n<15;++n) one_crc_frame(0);
    one_crc_frame(1);
    for (unsigned n=0;n<15;++n) one_crc_frame(0);
    assert(m.d.Crc.State==SioCrcEnforced && m.d.Crc.Rejected==30);
    /* Same device instance, new D0 starts a fresh, coherent diagnostic epoch. */
    assert(!Stop(&m.d,0)); WdfInterruptAcquireLock(&m.d); Disable(&m.d,&m.d); WdfInterruptReleaseLock(&m.d); ExitD0(&m.d,0);
    assert(!EnterD0(&m.d,0)); WdfInterruptAcquireLock(&m.d); Enable(&m.d,&m.d); WdfInterruptReleaseLock(&m.d);
    SWSIO_CRC_STATS epoch=read_crc();
    assert(epoch.State==SioCrcLearning && !epoch.FullFrames && !epoch.Mismatches && !epoch.Rejected);
    assert(!m.d.CrcRejectRun && !m.d.LastCrcReject);
    m.d.Command=SioInput;
    for (unsigned n=1;n<=40;++n) one_crc_frame(n%6!=0);
    assert(m.d.Crc.State==SioCrcDisabled && m.d.Crc.LearningFrames==32 && m.d.Crc.FullFrames==40 && !m.d.Crc.Rejected);
    TEST_REQUEST v1={.capacity=32}; ReadSensor(&m.d,&v1,32,0,IOCTL_SWSIO_GET_TIMING_STATS);
    assert(v1.status==0 && v1.bytes==32 && v1.data[0]==1 && IOCTL_SWSIO_GET_TIMING_STATS==0x226088);
    TEST_REQUEST small={.capacity=27}; ReadSensor(&m.d,&small,27,0,IOCTL_SWSIO_GET_CRC_STATS);
    assert(small.status==STATUS_INVALID_BUFFER_SIZE && !small.bytes);
    stop_sim();
    setup(1); m.d.Command=SioInput;
    for (unsigned n=1;n<=32;++n) one_crc_frame(n!=6 && n!=12 && n!=18 && n!=24);
    assert(m.d.Crc.State==SioCrcEnforced && m.d.Crc.LearningFrames==32 && m.d.Crc.MatchRun==8);
    stop_sim();
    puts("PASS N1 zero/incorrect CRC 100/100 each, drag retained; 4+miss+8 locks at 13, 32-frame limit, D0 reset, legacy and CRC IOCTLs");
}

static void noise_backoff(void)
{
    const unsigned errors[]={0x08,0x10,0};
    for (unsigned i=0;i<3;++i) {
        setup(0); m.d.Command=SioInput; m.noiseError=errors[i];
        m.noiseUntil=m.now+MS_TO_100NS(50);
        simulate(80);
        assert(m.noiseBytes>=4900 && m.noiseAttempts<=25 && m.noiseWaits<=80);
        assert(m.complete>=2 && !m.inits && m.inputAt[0]>=m.noiseUntil);
        if (errors[i]) assert(m.d.RxLosses);
        printf("PASS N3 50 ms noise LSR=0x%x: %u bytes, %u Transmit attempts, %u ordinary arms, input recovered\n",
               errors[i],m.noiseBytes,m.noiseAttempts,m.noiseWaits);
        stop_sim();
    }
    setup(0); m.d.Command=SioInput; m.d.RxLost=1;
    ParseRing(&m.d); assert(!m.d.Awaiting && !m.d.Stream.used && m.d.LastRxProgress==m.now);
    assert(RequestDue(&m.d)==m.now+MS_TO_100NS(2));
    m.now+=MS_TO_100NS(5); m.fifoCount=1; m.fifo[0]=0x42;
    Transmit(&m.d); assert(m.d.LastRxProgress==m.now && RequestDue(&m.d)==m.now+MS_TO_100NS(2));
    stop_sim();
}

static void single_lost_input(void)
{
    const unsigned lengths[] = {0,1,29,194,WireBytes};
    for (int passive=0;passive<=1;++passive) {
        for (unsigned i=0;i<sizeof(lengths)/sizeof(*lengths);++i) {
            setup(passive);
            m.d.Command=SioInput;
            m.activityAt=m.now+MS_TO_100NS(6); m.releaseAt=UINT64_MAX; m.holdDrag=1;
            if (lengths[i]==WireBytes) m.flipHeaderAt=3;
            else { m.badRequest=3; m.truncateTo=lengths[i]; }
            simulate(48);
            assert(m.inputs==6 && m.complete==5 && !m.inits && !m.versions);
            assert(m.inputAt[3]-m.inputAt[2]==MS_TO_100NS(SioFastMs));
            assert(m.d.LastPad.Buttons && m.d.MouseButtons && m.d.Sensor.Samples==5*15);
            unsigned padHeld=0, mouseHeld=0;
            for (unsigned r=0;r<m.count;++r) {
                if (m.reports[r][0]==1) {
                    assert(!padHeld || m.reports[r][1]); padHeld|=m.reports[r][1];
                } else if (m.reports[r][0]==2) {
                    assert(!mouseHeld || m.reports[r][1]); mouseHeld|=m.reports[r][1];
                }
            }
            assert(padHeld && mouseHeld);
            stop_sim();
        }
    }
    setup(1); m.d.Command=SioInput; m.replyDelay=65000;
    simulate(60); assert(m.complete>=5 && !m.inits && !m.versions && !m.busyPeerRequests);
    assert(m.inputAt[1]>=m.firstValidAt && m.firstValidAt>m.inputAt[0]+MS_TO_100NS(8));
    stop_sim();
    puts("PASS P1-2 drop, bad header, stalled 1/29/194 B, and progressing over-deadline reply; held pad/drag survive one miss in both modes");

}

/* A UART may not replay an RX timeout that elapsed while IER was masked. */
static void silent_fifo_tail(void)
{
    for (unsigned tail=1;tail<8;++tail) {
        setup(1);
        m.d.Command=SioInput; m.silentTail=tail; m.noRxTimeout=1;
        simulate(24);
        assert(m.inputs>=2 && m.complete>=1 && !m.d.RxLosses && m.inits==0);
        assert(m.firstValidAt==m.inputAt[0]+RxWindowUs*10);
        assert(m.inputAt[1]==m.firstValidAt);
        stop_sim();

        setup(0);
        m.d.Command=SioInput; m.noRxTimeout=1; packet(SioInput,1);
        for (unsigned i=0;i<WireBytes-tail;++i) assert(!SioPush(&m.d.Stream,m.wire[i]));
        m.offset=m.length; m.fifoCount=tail;
        memcpy(m.fifo,m.wire+WireBytes-tail,tail);
        dispatch(); assert(!m.irqCount);
        Transmit(&m.d);
        assert(m.d.RxCount==tail && !m.fifoCount && !m.inputs);
        ParseRing(&m.d); assert(m.complete==1 && !m.d.Stream.used);
        Transmit(&m.d); assert(m.inputs==1 && !m.d.RxLosses);
        stop_sim();
    }
    puts("PASS P1-1 all 1..7 stranded tail lengths at unmask and pre-TX, no retrigger, full frame and next send");
}

static void threaded_stop(void)
{
    for (unsigned i=0;i<65;++i) {
        unsigned phase=1+i%5;
        int passive=phase!=3 && phase!=5;
        setup(passive); m.d.Command=SioInput; m.stopInWait=phase; m.callbackAtDelete=1;
        assert(!Start(&m.d,0));
        pthread_mutex_lock(&m.gate);
        while (!m.atWait) pthread_cond_wait(&m.changed,&m.gate);
        pthread_mutex_unlock(&m.gate);
        /* Stop while masked, waiting for the first IRQ, or waiting in legacy PIO. */
        assert(!Stop(&m.d,0));
        assert(m.postJoinCancels==1 && m.timerInitializations==1 && m.eventInitializations==2);
        assert(m.joined && !m.d.Thread && !m.d.SliceTimer && !m.d.CadenceTimer && !m.ier && !m.d.IrqOn);
        assert(!m.d.Stream.used && !m.d.RxCount && !m.d.Awaiting && m.inputs==1);
        assert(m.mcr==0x20 && m.fcr==0x83 && !m.fifoCount);
        if (phase>=4) assert(!m.queuedCadence && atomic_load(&m.d.CadenceElapsed));
        if (phase==1) assert(m.canceledSlices==1 && atomic_load(&m.d.SliceElapsed));
        WdfInterruptAcquireLock(&m.d); Disable(&m.d,&m.d); WdfInterruptReleaseLock(&m.d);
        assert(!ExitD0(&m.d,0) && !m.power);
        assert(!EnterD0(&m.d,0) && m.d.PassiveEnabled==passive);
        WdfInterruptAcquireLock(&m.d); Enable(&m.d,&m.d); WdfInterruptReleaseLock(&m.d);
        m.stopInWait=0; m.joined=0; m.length=m.offset=0;
        simulate(65); assert(m.complete && !m.d.RxLosses); stop_sim();
    }
    setup(1); m.failTimer=1;
    assert(Start(&m.d,0)==STATUS_INSUFFICIENT_RESOURCES && !m.d.Thread && !m.liveTimer);
    m.failTimer=2;
    assert(Start(&m.d,0)==STATUS_INSUFFICIENT_RESOURCES && !m.d.SliceTimer && !m.d.CadenceTimer && !m.liveTimer);
    m.failTimer=0; m.failThread=1;
    assert(Start(&m.d,0)==STATUS_INSUFFICIENT_RESOURCES && !m.d.Thread && !m.liveTimer && !m.d.Running);
    stop_sim();
    puts("PASS 65 concurrent Stop/join/D0 cycles at five wait sites, both high callbacks and three startup failure paths");
}

static void hid(void)
{
    setup(0); m.d.Vhf=&m.d; m.d.Running=1; m.d.ReadCredit=0; m.inlineCredit=0;
    UCHAR data[]={1,0}; HID_XFER_PACKET x={data,2,1};
    assert(!QueueHid(&m.d,&x)); data[0]=2; x.reportId=2; assert(!QueueHid(&m.d,&x));
    irql=2; ReadReady(&m.d); irql=0;
    assert(m.d.ReadCredit && atomic_load(&m.d.WorkReady) && !m.count && !m.inputs);
    DrainHid(&m.d); assert(m.count==1 && m.reports[0][0]==1 && m.d.HidCount==1);
    m.failSubmit=1; ReadReady(&m.d); DrainHid(&m.d); assert(!m.d.ReadCredit && m.d.HidCount==1);
    m.failSubmit=0; ReadReady(&m.d); DrainHid(&m.d); assert(m.count==2 && m.reports[1][0]==2);
    for (unsigned i=0;i<HidDepth;++i) assert(!QueueHid(&m.d,&x));
    assert(QueueHid(&m.d,&x)==STATUS_DEVICE_BUSY);
    m.d.RxCount=RxCapacity; m.error=2; m.fifoCount=1; dispatch();
    assert(m.d.RxLosses==1 && m.d.RxLost); ParseRing(&m.d);
    assert(!m.d.Stream.used && !m.d.RxCount && !m.d.RxLost);
    m.fifoCount=5; /* unreported physical tail at suspension */
    assert(!Stop(&m.d,0) && m.d.HidCount==3 && !m.d.Running && !m.fifoCount);
    m.inlineCredit=1; irql=2; ReadReady(&m.d); irql=0;
    assert(m.count==5 && !m.d.HidCount && !m.d.HidDraining);
    assert(m.reports[2][0]==2 && m.reports[3][0]==3 && m.reports[4][0]==1);
    for (unsigned i=1;i<6;++i) assert(!m.reports[2][i]);
    for (unsigned i=1;i<9;++i) assert(!m.reports[3][i]);
    assert(m.reports[4][3]==SioNeutralHat);
    for (unsigned i=1;i<sizeof(PAD_REPORT);++i) if (i!=3) assert(!m.reports[4][i]);
    finish(); puts("PASS full IRQ ring and line error counted once; HID queue, credits, inline reentry and three all-up D0 releases");
}

int main(int argc,char **argv)
{
    assert(argc==2);
    if (!strcmp(argv[1],"rates")) {
        unsigned missed=hardware_matrix();
        printf("158053 performance gate: %u of 12 cells outside target\n",missed);
        return missed?EXIT_FAILURE:EXIT_SUCCESS;
    }
    if (!strcmp(argv[1],"hid")) { hid(); return 0; }
    assert(!strcmp(argv[1],"transport"));
    cadence(0); cadence(1);
    desktop_cadence();
    for (int p=0;p<=1;++p) for (int a=0;a<=1;++a) rates(p,a);
    hardware_matrix(); adverse(); hid_wake(); timer_scope(); coarse_transition(); recover_passive(); short_pio_recovery(); payload_crc(); crc_learning(); crc_fuse(); noise_backoff(); single_lost_input(); silent_fifo_tail(); threaded_stop(); return 0;
}
