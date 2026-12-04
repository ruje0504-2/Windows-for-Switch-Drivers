"""Run overlapping production Poll callbacks and verify idle wake timing."""
import os,re,subprocess,tempfile
from pathlib import Path
root=Path(__file__).resolve().parents[1]/'src'
src=(root/'switchsio.c').read_text()
def body(n):
    m=re.search(r'^static (?:VOID|BOOLEAN|ULONG) '+n+r'\([^;]*?\)\n\{',src,re.M)
    return src[m.start():src.index('\n}',m.end())+2]
prefix=r'''
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "sio_protocol.h"
typedef unsigned ULONG;typedef uint64_t ULONGLONG;typedef int BOOLEAN,KIRQL;
typedef unsigned char UCHAR;typedef void VOID,*WDFDEVICE,*WDFTIMER,*WDFOBJECT,*WDFINTERRUPT;
#define TRUE 1
#define FALSE 0
#define MS_TO_100NS(ms) ((uint64_t)(ms)*10000)
#define WDF_REL_TIMEOUT_IN_MS(x) (x)
#define WdfTimerGetParentObject(p) (p)
#define SioDevice(p) ((SIO_DEVICE*)(p))
#define RtlCopyMemory memcpy
#define UNREFERENCED_PARAMETER(x) (void)(x)
#define min(a,b) ((a)<(b)?(a):(b))
enum {Data,Lsr,RxCapacity=1024,ResponseMs=300};
typedef struct {int Running,InPoll,PollAgain,IdleArmed,HaveInput,HomeDown,RxLost,ReadCredit,MouseButtons;
 ULONG RxCount,RxHead,Command;void *Interrupt,*Timer,*Vhf;pthread_mutex_t TimerLock;
 ULONGLONG LastReadReady,LastInputChange,LastReply,NextSend;SIO_PAD Observed; SIO_POINTER_STATE Pointer;
 UCHAR Rx[RxCapacity]; SIO_STREAM Stream;} SIO_DEVICE;
static uint64_t now=9000000;static unsigned delay,starts,writes,frames;
static pthread_mutex_t gate=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond=PTHREAD_COND_INITIALIZER;
static int hold,entered,releaseOwner;
static UCHAR tx[SioHeaderBytes];
static int InterlockedExchange(int *p,int v){return __atomic_exchange_n(p,v,__ATOMIC_SEQ_CST);}
static void KeAcquireSpinLock(pthread_mutex_t *p,int *i){*i=0;pthread_mutex_lock(p);}
static void KeReleaseSpinLock(pthread_mutex_t *p,int i){(void)i;pthread_mutex_unlock(p);}
static uint64_t KeQueryInterruptTime(void){return now;}
static void WdfTimerStart(void *t,unsigned ms){assert(t);++starts;delay=ms;}
static void WdfInterruptAcquireLock(void *p){(void)p;pthread_mutex_lock(&gate);
 if(hold){entered=1;pthread_cond_broadcast(&cond);while(!releaseOwner)pthread_cond_wait(&cond,&gate);hold=0;}}
static void WdfInterruptReleaseLock(void *p){(void)p;pthread_mutex_unlock(&gate);}
static unsigned ReadReg(SIO_DEVICE *d,unsigned reg){(void)d;assert(reg==Lsr);return 0x20;}
static void WriteReg(SIO_DEVICE *d,unsigned reg,unsigned b){(void)d;assert(reg==Data);tx[writes++%SioHeaderBytes]=(UCHAR)b;}
static void DrainHid(SIO_DEVICE *d){(void)d;}
static void Neutral(SIO_DEVICE *d){(void)d;assert(0);}
static void TraceState(SIO_DEVICE *d,unsigned n){(void)d;(void)n;assert(0);}
static void Frame(SIO_DEVICE *d,uint64_t t){++frames;d->HaveInput=1;d->Observed.buttons=1;d->LastInputChange=t;d->LastReply=t;}
'''
tests=r'''
static void *run(void *p){Poll(p);return NULL;}
int main(void){
 SIO_DEVICE d={.Running=1,.HaveInput=1,.Command=SioInput,.ReadCredit=1,.TimerLock=PTHREAD_MUTEX_INITIALIZER};
 d.Timer=&d;d.Observed.hat=SioNeutralHat;d.LastReply=now;d.LastReadReady=now-MS_TO_100NS(101);
 for(unsigned n=0;n<64;++n) {
  d.NextSend=0;hold=1;entered=releaseOwner=0;unsigned before=writes,arms=starts;
  pthread_t owner;assert(!pthread_create(&owner,NULL,run,&d));
  pthread_mutex_lock(&gate);while(!entered)pthread_cond_wait(&cond,&gate);pthread_mutex_unlock(&gate);
  Poll(&d);assert(d.InPoll && d.PollAgain && writes==before && starts==arms);
  pthread_mutex_lock(&gate);releaseOwner=1;pthread_cond_broadcast(&cond);pthread_mutex_unlock(&gate);
  assert(!pthread_join(owner,NULL)&&!d.InPoll&&!d.PollAgain&&writes==before+8&&delay==1);
  UCHAR cmd[8];SioCommand(SioInput,cmd);assert(!memcmp(tx,cmd,8));
 }
 Poll(&d);assert(delay==40 && d.IdleArmed && d.ReadCredit); /* persistent credit */
 assert(InterlockedExchange(&d.IdleArmed,0));WakePoll(NULL,&d);assert(delay==1);
 d.Rx[0]=0x92;d.Rx[1]=SioInput|SioAck;d.Rx[7]=SioCrc8(d.Rx,7);d.RxCount=8;
 d.NextSend=now+MS_TO_100NS(39);unsigned before=writes;now+=MS_TO_100NS(1);
 Poll(&d);assert(frames==1&&delay==8&&writes==before+8 && d.NextSend==now+MS_TO_100NS(8));
 d.Observed.buttons=0;d.LastInputChange=0;d.LastReadReady=now;
 Poll(&d);assert(delay==8);now+=MS_TO_100NS(101);Poll(&d);assert(delay==40);
 puts("PASS 64 overlapping polls, single UART command, persistent-credit idle 40 ms, observed IRQ wake 1 ms and active 8 ms");
}
'''
with tempfile.TemporaryDirectory() as t:
    c=Path(t)/'poll.c';exe=c.with_suffix('')
    c.write_text(prefix+'\n'.join(body(n) for n in ('WakePollLocked','WakePoll','BeginPoll','PollInterval','EndPoll','Poll'))+tests)
    subprocess.run([os.environ.get('CC','clang'),'-std=c11','-Wall','-Wextra','-Werror','-pthread','-fsanitize=address,undefined','-I'+str(root),str(c),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True,timeout=30)
