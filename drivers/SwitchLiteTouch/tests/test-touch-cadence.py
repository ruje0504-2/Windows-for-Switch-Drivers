"""Execute the real ISR/timer with a simulated D0 clock and touch FIFO."""
from pathlib import Path
import os, re, subprocess, tempfile
source=(Path(__file__).resolve().parents[1]/'src/switchtouch.c').read_text()
def body(name):
    match=re.search(r'^(?:static )?(?:BOOLEAN|VOID|NTSTATUS) '+name+r'\([^;]*?\)\n\{',source,re.M)
    return source[match.start():source.index('\n}',match.end())+2]
prefix=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
typedef void VOID,*WDFINTERRUPT,*WDFDEVICE,*WDFTIMER;
typedef unsigned long ULONG; typedef long LONG; typedef int BOOLEAN,NTSTATUS,WDF_POWER_DEVICE_STATE;
typedef uint64_t ULONGLONG;
#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS 0
#define TOUCH_MAX_CONTACTS 10
#define POLL_FAST_MS 12
#define POLL_SLOW_MS 250
#define WDF_REL_TIMEOUT_IN_MS(x) (x)
#define UNREFERENCED_PARAMETER(x) (void)(x)
typedef struct {void *Device,*Timer,*Lock; ULONGLONG D0Time,TraceTime;
 LONG Irqs,Errors,SavedErrors,Events,SavedEvents,Reports,Polls,Held; ULONG LastLandscapeX,LastLandscapeY;
 BOOLEAN Stopping,LevelIrq,SeenLevelIrq,ReportPending;
 struct { BOOLEAN Active; } Contacts[TOUCH_MAX_CONTACTS]; } Device,*PSWTOUCH_DEVICE;
static void *SwTouchGetDevice(void *p){return p;}
static void *WdfInterruptGetDevice(void *p){return p;}
static Device *SwTouchGetTimer(void *p){return p;}
static int locked,reads,reports,fifo;static unsigned delay;static uint64_t now=100;
static uint64_t KeQueryInterruptTime(void){return now;}
static void WdfWaitLockAcquire(void *p,void *v){(void)v;assert(p&&!locked);locked=1;}
static void WdfWaitLockRelease(void *p){assert(p&&locked);locked=0;}
static void WdfTimerStart(void *p,unsigned ms){assert(p&&locked);delay=ms;}
static void WdfTimerStop(void *p,int wait){assert(p&&locked&&!wait);delay=0;}
static int SwTouchServiceLocked(Device *d){assert(locked);if(d->Stopping)return 0;++reads;return fifo;}
static int SwTouchSendReport(Device *d){assert(locked);++reports;d->ReportPending=0;return 1;}
static long InterlockedIncrement(long *p){return ++*p;}
static void SwTouchTrace(const void *s, ULONG x){(void)s;(void)x;}
'''
tests=r'''
int main(void){
 Device d={.LevelIrq=1};d.Device=d.Timer=d.Lock=&d;
 assert(SwTouchD0Entry(&d,0)==0 && d.Stopping);d.Stopping=0;
 SwTouchEvtTimer(&d);assert(reads==1 && delay==12);
 now+=20000000;SwTouchEvtTimer(&d);assert(delay==250);
 fifo=1;SwTouchEvtIsr(&d,0);assert(d.SeenLevelIrq && !delay);
 int prior=reads;SwTouchEvtTimer(&d);assert(reads==prior && !delay);
 d.Contacts[0].Active=1;SwTouchEvtIsr(&d,0);assert(delay==33);prior=reads;
 SwTouchEvtTimer(&d);assert(reports==1 && reads==prior && delay==33);
 d.Contacts[0].Active=0;d.ReportPending=1;SwTouchEvtTimer(&d);assert(reports==2 && !delay);
 SwTouchD0Entry(&d,0);assert(!d.SeenLevelIrq);d.LevelIrq=0;d.Stopping=0;
 SwTouchEvtIsr(&d,0);assert(!d.SeenLevelIrq && delay==12);
 now+=20000001;SwTouchEvtTimer(&d);assert(delay==250);
 puts("PASS touch IRQ takeover, no idle FIFO reads, bounded startup, held contacts and fallback");
}
'''
with tempfile.TemporaryDirectory() as t:
    c=Path(t)/'touch.c'; exe=c.with_suffix('')
    c.write_text(prefix+'\n'.join(body(n) for n in ('SwTouchActive','SwTouchScheduleLocked','SwTouchEvtIsr','SwTouchEvtTimer','SwTouchD0Entry'))+tests)
    subprocess.run([os.environ.get('CC','clang'),'-std=c11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined',str(c),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
