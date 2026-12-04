"""Execute production FTM4 parsing, FIFO service, ISR and timer in simulated D0."""
from pathlib import Path
import os,re,subprocess,tempfile
src=(Path(__file__).resolve().parents[1]/'src/switchtouch.c').read_text()
def body(n):
    m=re.search(r'^(?:static )?(?:BOOLEAN|VOID|USHORT|NTSTATUS) '+n+r'\([^;]*?\)\n\{',src,re.M)
    return src[m.start():src.index('\n}',m.end())+2]
prefix=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef void VOID,*WDFINTERRUPT,*WDFDEVICE,*WDFTIMER;
typedef unsigned long ULONG;typedef long LONG;typedef int BOOLEAN,NTSTATUS,WDF_POWER_DEVICE_STATE;
typedef uint64_t ULONGLONG;typedef uint8_t UCHAR;typedef uint16_t USHORT;
#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS 0
#define NT_SUCCESS(x) ((x)>=0)
#define WDF_REL_TIMEOUT_IN_MS(x) (x)
#define UNREFERENCED_PARAMETER(x) (void)(x)
#define ABS_DIFF(a,b) ((a)>(b)?(a)-(b):(b)-(a))
typedef struct{int Active,Moving,Released;USHORT X,Y;}TOUCH_CONTACT;
typedef struct{void *Device,*Timer,*Lock,*Interrupt;ULONGLONG D0Time,TraceTime,WatchdogDue;
 LONG Irqs,IrqBase,Errors,SavedErrors,Events,SavedEvents,Reports,Polls,Held;
 ULONG LastLandscapeX,LastLandscapeY,IntReg,InvertX,InvertY;
 int Stopping,LevelIrq,SeenLevelIrq,ReportPending,VhfReady;
 TOUCH_CONTACT Contacts[10];}Device,*PSWTOUCH_DEVICE;
static void *SwTouchGetDevice(void *p){return p;}
static void *WdfInterruptGetDevice(void *p){return p;}
static Device *SwTouchGetTimer(void *p){return p;}
static int locked,countReads,eventReads,enables,reports,failEnable;static unsigned delay;
static uint64_t now=100;static UCHAR fifo[8];static int events;
static uint64_t KeQueryInterruptTime(void){return now;}
static void WdfWaitLockAcquire(void *p,void *v){(void)v;assert(p&&!locked);locked=1;}
static void WdfWaitLockRelease(void *p){assert(p&&locked);locked=0;}
static void WdfTimerStart(void *p,unsigned ms){assert(p&&locked&&ms);delay=ms;}
static long InterlockedIncrement(long *p){return ++*p;}
static void SwTouchTrace(const void *s,ULONG x){(void)s;(void)x;}
static int SwTouchSendReport(Device *d){assert(locked);++reports;d->ReportPending=0;
 for(int i=0;i<10;++i)d->Contacts[i].Released=0;return 1;}
static int SwTouchXfer(Device *d,UCHAR *cmd,unsigned cn,UCHAR *out,unsigned n){
 assert(locked);
 if(n==2){assert(cn==3 && cmd[0]==0xb6 && cmd[2]==0x23);++countReads;out[1]=events*2;return 0;}
 if(n==8){assert(cn==1 && cmd[0]==0x85 && events);++eventReads;--events;memcpy(out,fifo,8);return 0;}
 assert(!n && !out && cn==4 && cmd[0]==0xb6 && !cmd[1] && cmd[2]==d->IntReg && cmd[3]==0x41);
 ++enables;return failEnable?-1:0;}
static void packet(unsigned id){memset(fifo,0,sizeof(fifo));fifo[0]=id;events=1;}
'''
defs='\n'.join(re.findall(r'^#define (?:TOUCH_MAX_CONTACTS|TOUCH_WIDTH|TOUCH_HEIGHT|X_REAL_MAX|Y_REAL_MAX|EDGE_OFFSET|EV_ENTER|EV_MOTION|EV_LEAVE|CMD_READ_ONE_EVENT|INT_ENABLE_VALUE|POLL_FAST_MS|POLL_SLOW_MS|TOUCH_WATCHDOG_MS|JITTER_UNITS)\s+[^\n]+',src,re.M))
tests=r'''
int main(void){
 Device d={.VhfReady=1,.IntReg=0x2c};d.Device=d.Timer=d.Lock=&d;
 SwTouchD0Entry(&d,0);d.Stopping=0;now+=90000000;
 SwTouchEvtTimer(&d);assert(delay==12 && countReads==1); /* no IRQ */
 d.Interrupt=&d;SwTouchEvtIsr(&d,0);assert(!d.SeenLevelIrq&&delay==250);
 packet(EV_ENTER);SwTouchEvtIsr(&d,0);assert(d.Contacts[0].Active&&delay==12); /* edge with contact */
 packet(EV_LEAVE);SwTouchEvtIsr(&d,0);assert(!d.Contacts[0].Active&&delay==250);
 d.LevelIrq=1;SwTouchEvtIsr(&d,0);assert(d.SeenLevelIrq&&delay==1000);
 int c=countReads,ev=eventReads;now+=10000000;SwTouchEvtTimer(&d);
 assert(countReads==c+1&&eventReads==ev&&delay==1000); /* one count transfer */
 packet(EV_ENTER);SwTouchEvtIsr(&d,0);assert(delay==33);
 c=countReads;now+=330000;SwTouchEvtTimer(&d);assert(countReads==c&&delay==33);
 /* IRQ went silent. Watchdog consumes ready, re-enables INT and lifts stale contacts. */
 packet(0x10);now=d.WatchdogDue;int old=reports;SwTouchEvtTimer(&d);
 assert(!d.SeenLevelIrq && enables==1 && !d.Contacts[0].Active && reports==old+1 && delay==12);
 packet(EV_ENTER);SwTouchEvtIsr(&d,0);assert(d.SeenLevelIrq&&delay==33);
 /* Reset seen by ISR itself cannot confirm its newly reenabled generation. */
 failEnable=1;packet(0x10);SwTouchEvtIsr(&d,0);assert(!d.SeenLevelIrq && enables==2 && delay==12);
 failEnable=0;SwTouchEvtIsr(&d,0);assert(d.SeenLevelIrq);
 packet(EV_ENTER);now=d.WatchdogDue;SwTouchEvtTimer(&d);
 assert(!d.SeenLevelIrq && d.Contacts[0].Active && delay==12); /* missed normal IRQ */
 SwTouchD0Entry(&d,0);d.Stopping=0;assert(!d.SeenLevelIrq && d.IrqBase==d.Irqs);
 puts("PASS no-IRQ 12 ms, edge 250/12 ms, confirmed idle single-transfer watchdog, missed IRQ, FTM4 reset and failed INT reenable");
}
'''
with tempfile.TemporaryDirectory() as t:
    c=Path(t)/'touch.c';exe=c.with_suffix('')
    names=('SwTouchScale','SwTouchEnableIrq','SwTouchParse','SwTouchServiceLocked','SwTouchActive','SwTouchScheduleLocked','SwTouchEvtIsr','SwTouchEvtTimer','SwTouchD0Entry')
    c.write_text(prefix+defs+'\n'+'\n'.join(body(n) for n in names)+tests)
    subprocess.run([os.environ.get('CC','clang'),'-std=c11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined',str(c),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
