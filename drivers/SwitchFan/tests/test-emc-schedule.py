"""Exercise the EMC timer publication and public status readback together."""
import os,subprocess,tempfile
from pathlib import Path
root=Path(__file__).resolve().parents[1]/'src'
def function(source, signature):
    start = source.index(signature)
    return source[start:source.index('\n}', start) + 2]

emc = (root/'t214/emc_windows.h').read_text()
poll = function(emc, 'static VOID SwFanEmcPoll(')
tail = poll[poll.index('    if (!Dev->EmcPollMs) status.Flags'):]
cache = function((root/'t214/gpu_pmic.h').read_text(), 'static ULONG SwFanCachedEmcKhzLocked(')
reader = function(emc, 'static VOID SwFanGetEmcStatus(')
prefix=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "emc_ioctl.h"
#include "t214/emc_governor.h"
typedef uint32_t ULONG;typedef void VOID;typedef uint64_t ULONGLONG;typedef int64_t LONGLONG;typedef int BOOLEAN,KIRQL;
#define FALSE 0
#define MAXULONG UINT32_MAX
enum{SwNvpCount=7,SwActmonWaiting=1};
typedef struct {SWFAN_EMC_STATUS Published; ULONGLONG SampleTime,ResumeTime,StepDue,InitDue;
 int Active,RefreshRequested;
 int Interrupt,mapped,ActmonError,CpuFloorInitialized,FloorsInitialized;
 unsigned RetryStep,InitRetries;struct{int poisoned;}Mailbox;struct{int ready,fault;}Control;} SWFAN_EMC;
typedef struct {int Stopping,TimerStopping,TimerLock;unsigned PowerMode,EmcPollMs;
 struct {ULONG RamActualKhz;} Config;
 void *EmcTimer;struct {int FaultLatched;}Dfll;struct{ULONGLONG LiveDue;void *Lock;}GpuEvt;SWFAN_EMC Emc;}D;
typedef D *PSWFAN_DEVICE;
static ULONGLONG when=10000000;
static LONGLONG due; static int stopped,cpu,event,spin;
static ULONGLONG KeQueryInterruptTime(void){return when;}
static void SwFanCpuLock(D *d){assert(d&&!cpu&&!event&&!spin);cpu=1;}
static void SwFanCpuUnlock(D *d){assert(d&&cpu);cpu=0;}
static unsigned refreshes;
static int InterlockedExchange(int *p,int v){int old=*p;*p=v;return old;}
static void SwFanQueueEmc(D *d){assert(d&&cpu);++refreshes;}
static int SwActmonMapped(SWFAN_EMC *e){return e->mapped;}
static void WdfSpinLockAcquire(void *p){assert(p&&!event&&!cpu&&!spin);event=1;}
static void WdfSpinLockRelease(void *p){assert(p&&event);event=0;}
static void KeAcquireSpinLock(int *p,KIRQL *k){assert(p&&!event&&!cpu&&!spin);*k=0;spin=1;}
static void KeReleaseSpinLock(int *p,KIRQL k){assert(p&&!k&&spin);spin=0;}
static void WdfTimerStart(void *p,LONGLONG delta){assert(p&&spin&&delta<0);due=delta;stopped=0;}
static void WdfTimerStop(void *p,int wait){assert(p&&spin&&!wait);due=0;stopped=1;}
#define TG_GPU_EVT_RESYNC 0x80000000u
#define TG_GPU_EVT_EMC_VOTE 2u
static unsigned clockSignals;
static void SwFanGpuEvtPost(D *d,unsigned r){assert(d && !cpu && !event && !spin && r==(TG_GPU_EVT_RESYNC|2u));++clockSignals;}
static void publish(D *Dev, SWFAN_EMC_STATUS status,ULONGLONG sample,BOOLEAN initAllowed){
    SWFAN_EMC *e=&Dev->Emc;ULONGLONG now;
'''
tests=r'''
static const ULONG valid = SWFAN_EMC_RATE_VALID | SWFAN_EMC_ACTMON_VALID |
    SWFAN_EMC_DYNAMIC_ENABLED | SWFAN_EMC_WATERMARK_IRQ | SWFAN_EMC_QOS_READY;

static void check_unavailable(D *d, ULONG age)
{
    SWFAN_EMC_STATUS out;
    SwFanGetEmcStatus(d, &out);
    assert(out.SampleAgeMs == age && !(out.Flags & valid) && !out.ActualKhz);
    assert(!out.AverageActiveKhz && !out.RawActiveKhz && !out.TargetKhz);
    assert(out.BootKhz == d->Config.RamActualKhz);
}

static void test_status_age(void)
{
    D d = {0};
    d.Emc.Active = 1;
    d.EmcTimer = &d;
    d.Config.RamActualKhz = 204000;
    const ULONGLONG sampled = when;
    SWFAN_EMC_STATUS sample = {.Flags=valid, .ActualKhz=1600000,
        .AverageActiveKhz=500000, .RawActiveKhz=400000, .TargetKhz=1600000};
    SWFAN_EMC_STATUS out;
    publish(&d, sample, sampled, 1);
    assert(stopped && !due && !refreshes);
    when += 30000ULL * 10000;
    SwFanGetEmcStatus(&d, &out);
    assert(out.ActualKhz == sample.ActualKhz && (out.Flags & valid) == valid);
    assert((out.Flags & SWFAN_EMC_EVENT_DRIVEN) && out.SampleAgeMs == 0);
    SwFanGetEmcStatus(&d, &out);
    assert(d.Emc.SampleTime == sampled && stopped && !due && refreshes == 1);

    d.EmcPollMs = 100;
    publish(&d, sample, sampled, 1);
    SwFanGetEmcStatus(&d, &out);
    assert(out.ActualKhz == sample.ActualKhz && (out.Flags & SWFAN_EMC_RATE_VALID));
    assert(!(out.Flags & SWFAN_EMC_EVENT_DRIVEN) && out.SampleAgeMs == 30000);
    assert(due == -1000000 && d.Emc.SampleTime == sampled);

    d.EmcPollMs = 0;
    publish(&d, sample, sampled, 1);
    d.Stopping = 1;
    check_unavailable(&d, 30000);
    d.Stopping = 0;
    d.TimerStopping = 1;
    check_unavailable(&d, 30000);
    d.TimerStopping = 0;
    d.Emc.Published.Flags |= SWFAN_EMC_MAILBOX_FAULT;
    check_unavailable(&d, 30000);
    d.Emc.Published.Flags &= ~SWFAN_EMC_MAILBOX_FAULT;
    d.Emc.Published.Flags |= SWFAN_EMC_TRANSITION_FAULT;
    check_unavailable(&d, 30000);
    d.Emc.Published.Flags &= ~SWFAN_EMC_TRANSITION_FAULT;
    d.Emc.ResumeTime = when;
    check_unavailable(&d, 30000);
    d.Emc.SampleTime = 0;
    check_unavailable(&d, MAXULONG);
}

int main(void){
    D d={0};d.GpuEvt.Lock=d.EmcTimer=&d;
    SWFAN_EMC *e=&d.Emc;
    e->Control.ready=e->Interrupt=e->mapped=e->CpuFloorInitialized=e->FloorsInitialized=1;
    SWFAN_EMC_STATUS ok={.Flags=SWFAN_EMC_ACTMON_VALID};
    publish(&d,ok,when,1);assert(stopped && !due);
    e->StepDue=when+1000000;publish(&d,ok,when,1);assert(due==-1000000);
    when+=200000;publish(&d,ok,when,1);assert(due==-800000);
    d.GpuEvt.LiveDue=when+30;publish(&d,ok,when,1);assert(due==-30);
    d.PowerMode=SwNvpCount;publish(&d,ok,when,1);assert(stopped&&!e->StepDue);
    d.PowerMode=0;e->mapped=0;publish(&d,ok,when,1);assert(stopped);
    e->mapped=1;e->Control.fault=1;publish(&d,ok,when,1);assert(stopped);
    e->Control.fault=0;d.Dfll.FaultLatched=1;publish(&d,ok,when,1);assert(stopped);
    d.Dfll.FaultLatched=0;d.GpuEvt.LiveDue=0;ok.ActmonError=SwActmonWaiting;
    publish(&d,ok,when,1);assert(due==-5000000);
    ok.ActmonError=0;e->CpuFloorInitialized=0;e->InitRetries=0;
    for(unsigned i=1;i<=4;++i){publish(&d,ok,when,1);assert(due==-5000000 && e->InitRetries==i);when+=5000000;}
    publish(&d,ok,when,1);assert(stopped && !e->InitDue);
    d.EmcPollMs=125;d.PowerMode=SwNvpCount;publish(&d,ok,when,1);assert(due==-1250000);
    ok.Flags|=SWFAN_EMC_RATE_VALID;ok.ActualKhz=1600000;publish(&d,ok,when,1);
    assert(clockSignals==1);publish(&d,ok,when,1);assert(clockSignals==1);
    ok.ActualKhz=2500000;publish(&d,ok,when,1);assert(clockSignals==2);
    d.TimerStopping=1;due=-123;publish(&d,ok,when,1);assert(due==-123);
    test_status_age();
    puts("PASS EMC timer gates, 30 s event and polling status, real timestamp, coalesced refresh, fault/stop/resume/unmeasured");
}
'''
with tempfile.TemporaryDirectory() as t:
    c=Path(t)/'emc.c';exe=c.with_suffix('')
    c.write_text('\n'.join([prefix, tail, cache, reader, tests]))
    q=os.environ.get('SWFAN_Q35')
    cmd=[os.environ.get('CC','clang'),'-std=c11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-I'+str(root)]
    if q:cmd.append('-I'+q)
    subprocess.run([*cmd,str(c),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
