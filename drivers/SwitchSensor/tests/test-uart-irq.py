"""Run the UART ISR and D0/Dx VHF ownership paths, including inline credits."""
import os,re,subprocess,tempfile
from pathlib import Path
root=Path(__file__).resolve().parents[1]/'src'
src=(root/'switchsio.c').read_text()
def body(n):
    m=re.search(r'^static (?:VOID|BOOLEAN|NTSTATUS) '+n+r'\([^;]*?\)\n\{',src,re.M)
    return src[m.start():src.index('\n}',m.end())+2]
prefix=r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include "sio_protocol.h"
typedef unsigned ULONG;typedef int BOOLEAN,NTSTATUS,LONG;typedef unsigned char UCHAR,*PUCHAR;
typedef uint64_t ULONGLONG;typedef void VOID,*WDFINTERRUPT,*PVOID,*WDFDEVICE;typedef int KIRQL,WDF_POWER_DEVICE_STATE;
#define TRUE 1
#define FALSE 0
#define IO_NO_INCREMENT 0
#define NT_SUCCESS(s) ((s)>=0)
#define STATUS_SUCCESS 0
#define STATUS_DEVICE_BUSY -1
#define STATUS_INVALID_BUFFER_SIZE -2
#define UNREFERENCED_PARAMETER(x) (void)(x)
#define WDF_REL_TIMEOUT_IN_MS(x) (x)
#define RtlCopyMemory memcpy
#define RtlEqualMemory(a,b,n) (!memcmp(a,b,n))
enum {Data,Ier,Fifo,Lcr,Mcr,Lsr,RxCapacity=32,HidDepth=4};
typedef struct {UCHAR *reportBuffer;unsigned reportBufferLen,reportId;} HID_XFER_PACKET;
typedef struct __attribute__((packed)) {UCHAR Id;uint16_t Buttons;UCHAR Hat;int16_t Axis[4];} PAD_REPORT;
typedef struct {int RxLost,Powered,IdleArmed,Running,IrqCount,RxLosses,ReadCredit,TimerLock;
 int HidClosing,HidDraining,HidQuiet,InPoll,PollAgain,Delivered,HomeDown,HaveInput,MouseButtons; uint64_t LastReadReady,LastMouseTime;
 void *Timer,*Vhf,*SnapshotLock;SIO_POINTER_STATE Pointer;PAD_REPORT LastPad;struct {unsigned Flags;} Sensor;
 unsigned RxCount,RxHead,HidCount,HidHead;unsigned char Rx[RxCapacity],HidSubmit[12];struct{UCHAR data[12],size;}HidReports[HidDepth];} SIO_DEVICE;
#define WdfInterruptGetDevice(i) (i)
#define SioDevice(i) ((SIO_DEVICE*)(i))
static int bytes,line_error,dpcs,submitted,fail,locked,delay,starts,inline_credit;static unsigned order[40];
static uint8_t delivered[40][12];static uint64_t now=100;
static uint64_t KeQueryInterruptTime(void){return now;}
static unsigned ReadReg(SIO_DEVICE *d,unsigned r){(void)d;
 if(r==Fifo)return bytes?4:1;
 if(r==Lsr)return (bytes?1u:0u)|(line_error?2u:0u);
 assert(r==Data && bytes);return bytes--;}
static int WdfInterruptQueueDpcForIsr(void *i){assert(i);++dpcs;return 1;}
static int InterlockedExchange(int *p,int v){int old=*p;*p=v;return old;}
#define InterlockedIncrement(p) (++*(p))
static void KeAcquireSpinLock(int *l,int *i){(void)l;*i=0;assert(!locked);locked=1;}
static void KeReleaseSpinLock(int *l,int i){(void)l;(void)i;assert(locked);locked=0;}
static void KeClearEvent(int *e){assert(locked);*e=0;}
static void KeSetEvent(int *e,int inc,int wait){assert(locked&&!inc&&!wait);*e=1;}
static void WdfTimerStart(void *p,int ms){assert(p&&locked);delay=ms;++starts;}
static void WdfTimerStop(void *p,int wait){assert(p&&!locked&&wait);delay=0;}
static void WdfSpinLockAcquire(void *p){(void)p;assert(!locked);locked=1;}
static void WdfSpinLockRelease(void *p){(void)p;assert(locked);locked=0;}
static void ReadReady(void *p);
static int VhfReadReportSubmit(void *p,HID_XFER_PACKET *x){assert(p&&!locked);
 if(fail)return -1;
 assert(submitted<40);order[submitted]=x->reportId;memcpy(delivered[submitted++],x->reportBuffer,x->reportBufferLen);
 if(inline_credit)ReadReady(p);
 return 0;}
'''
tests=r'''
int main(void){
 SIO_DEVICE d={.Powered=1,.IdleArmed=1,.Running=1};d.Timer=d.Vhf=&d;
 for(int i=0;i<4;++i){bytes=8;assert(Receive(&d,0)&&d.RxCount==(unsigned)(i+1)*8&&!d.RxLost);}
 assert(dpcs==1);bytes=2;assert(Receive(&d,0)&&d.RxCount==32&&d.RxLost&&d.RxLosses==1);
 d.RxLost=0;d.RxCount=0;line_error=1;bytes=2;assert(Receive(&d,0)&&d.RxLosses==2);
 assert(!Receive(&d,0)&&d.IrqCount==6);
 UCHAR data[]={1,0};HID_XFER_PACKET x={data,2,1};assert(!QueueHid(&d,&x));data[0]=2;x.reportId=2;assert(!QueueHid(&d,&x));
 d.IdleArmed=1;ReadReady(&d);assert(d.ReadCredit&&delay==1&&!d.IdleArmed&&d.LastReadReady==now);
 ++now;ReadReady(&d);assert(starts==1 && d.LastReadReady==now-1);
 DrainHid(&d);assert(submitted==1&&order[0]==1&&d.HidCount==1&&!d.ReadCredit);
 fail=1;ReadReady(&d);DrainHid(&d);assert(!d.ReadCredit&&d.HidCount==1);
 fail=0;ReadReady(&d);DrainHid(&d);assert(submitted==2&&order[1]==2&&!d.HidCount);
 for(unsigned i=0;i<HidDepth;++i)assert(!QueueHid(&d,&x));assert(QueueHid(&d,&x)==STATUS_DEVICE_BUSY);
 d.MouseButtons=1;d.Pointer.sentArrows=1;d.Pointer.osk=SioOskRelease;d.Delivered=1;
 assert(!Stop(&d,0)&&!d.Running&&d.HidCount==3&&!delay);
 int prior=submitted;inline_credit=1;ReadReady(&d);
 assert(!d.HidCount&&!d.HidDraining&&d.HidQuiet&&submitted==prior+3&&!delay);
 assert(order[prior]==2 && order[prior+1]==3 && order[prior+2]==1);
 for(unsigned i=1;i<6;++i)assert(!delivered[prior][i]);
 for(unsigned i=1;i<9;++i)assert(!delivered[prior+1][i]);
 assert(!delivered[prior+2][1]&&!delivered[prior+2][2]&&delivered[prior+2][3]==SioNeutralHat);
 puts("PASS UART eight-byte bursts and RxLost, one-shot read wake, saturated FIFO to three Dx releases with inline VHF reentry");
}
'''
with tempfile.TemporaryDirectory() as t:
    c=Path(t)/'sio.c';exe=c.with_suffix('')
    names=('MarkRxLost','Receive','DrainHid','WakePollLocked','ReadReady','AppendHidLocked','QueueHid','Stop')
    c.write_text(prefix+'\n'.join(body(n) for n in names)+tests)
    subprocess.run([os.environ.get('CC','clang'),'-std=c11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-I'+str(root),str(c),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
