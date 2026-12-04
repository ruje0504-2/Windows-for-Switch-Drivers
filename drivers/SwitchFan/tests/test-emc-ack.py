"""Run the production EMC floor wait against a timed, auto-reset ACK event."""
import os, subprocess, tempfile
from pathlib import Path
src=Path(__file__).resolve().parents[1]/'src'
body=(src/'t214/emc_windows.h').read_text().split('static int SwEmcGpuFloor(',1)[1].split('\n}',1)[0]
harness=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "t214/emc_client_floor.h"
#include "integration/switch-lite/windows/SwitchFan/src/t214/emc_gpu_vote.h"
typedef int NTSTATUS,BOOLEAN;
typedef uint32_t ULONG;
typedef uint64_t ULONGLONG;
typedef int64_t LONGLONG;
typedef struct { LONGLONG QuadPart; } LARGE_INTEGER;
typedef struct { struct tg_emc_gpu_vote EmcGpuVote; int Stopping,EmcGpuAckEvent; } Device,*PSWFAN_DEVICE;
#define FALSE 0
#define STATUS_SUCCESS 0
#define STATUS_DEVICE_HARDWARE_ERROR -1
#define STATUS_TIMEOUT 1
#define NT_SUCCESS(s) ((s)>=0)
#define Executive 0
#define KernelMode 0
static Device d;
static uint64_t now,deadline;
static int lock,waits,signals,reply;
static ULONGLONG KeQueryInterruptTime(void){return now;}
static void SwFanPmicLock(Device *p){assert(p==&d&&!lock);lock=1;}
static void SwFanPmicUnlock(Device *p){assert(p==&d&&lock);lock=0;}
static int SwFanGpuConsumerLive(Device *p,ULONGLONG t,ULONGLONG w)
{ assert(p==&d&&lock&&t==now&&w==30000000);return 1; }
static void SwFanGpuEvtSignal(Device *p,unsigned why)
{ assert(p==&d&&!lock&&why==TG_GPU_EVT_EMC_VOTE);++signals;}
static NTSTATUS SwFanGpuApplyReleased(Device *p)
{ assert(lock);return tg_emc_gpu_ack(&p->EmcGpuVote,p->EmcGpuVote.request,740000,1)?0:-1; }
static int KeWaitForSingleObject(int *ev,int reason,int mode,int alert,LARGE_INTEGER *timeout)
{
    assert(ev==&d.EmcGpuAckEvent && !lock && !reason && !mode && !alert && timeout->QuadPart<0);
    ++waits;
    uint64_t end=now+(uint64_t)-timeout->QuadPart;
    if(reply && deadline<=end) {
        now=deadline;
        if(reply==1) assert(tg_emc_gpu_ack(&d.EmcGpuVote,d.EmcGpuVote.request,740000,1));
        if(reply==2) d.EmcGpuVote.failed=d.EmcGpuVote.request;
        if(reply==3) d.Stopping=1;
        reply=0; return 0;
    }
    now=end;return STATUS_TIMEOUT;
}
'''
tests=r'''
int main(void)
{
 for(int i=0;i<4;++i) {
   d=(Device){0};now=100;deadline=now+2500;reply=i;waits=signals=0;
   int result=SwEmcGpuFloor(&d,740000,0);
   assert(!lock && signals>=1);
   if(!i) assert(result==SwEmcNotReady && now==20000100 && waits==200 && signals==201);
   else { assert(waits==1 && now==2600 && signals==1);
          assert(result==(i==1?SwEmcOk:i==2?SwEmcIo:SwEmcNotReady)); }
 }
 puts("PASS immediate ACK, failure and stop; exact two-second missing-ACK budget");
}
'''
with tempfile.TemporaryDirectory() as tmp:
    c=Path(tmp)/'ack.c';exe=c.with_suffix('')
    c.write_text(harness+'static int SwEmcGpuFloor('+body+'\n}\n'+tests)
    cmd=[os.environ.get('CC','clang'),'-std=c11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-I'+str(src)]
    q=os.environ.get('SWFAN_Q35')
    if q:cmd+=['-I'+q]
    subprocess.run([*cmd,str(c),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
