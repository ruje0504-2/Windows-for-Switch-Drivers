"""Run the UART ISR, ring overflow and VHF credit handling with WDK shims."""
import os,re,subprocess,tempfile
from pathlib import Path
src=(Path(__file__).resolve().parents[1]/'src/switchsio.c').read_text()
def body(n):
    m=re.search(r'^static (?:VOID|BOOLEAN|NTSTATUS) '+n+r'\([^;]*?\)\n\{',src,re.M)
    return src[m.start():src.index('\n}',m.end())+2]
prefix=r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
typedef unsigned ULONG;typedef int BOOLEAN,NTSTATUS,LONG;typedef unsigned char UCHAR;
typedef void VOID,*WDFINTERRUPT,*PVOID;typedef int KIRQL;
#define TRUE 1
#define FALSE 0
#define NT_SUCCESS(s) ((s)>=0)
#define STATUS_SUCCESS 0
#define STATUS_DEVICE_BUSY -1
#define STATUS_INVALID_BUFFER_SIZE -2
#define UNREFERENCED_PARAMETER(x) (void)(x)
#define WDF_REL_TIMEOUT_IN_MS(x) (x)
#define RtlCopyMemory memcpy
enum {Data,Ier,Fifo,Lcr,Mcr,Lsr,RxCapacity=32,SioHeaderBytes=8,HidDepth=4};
typedef struct {UCHAR *reportBuffer;unsigned reportBufferLen,reportId;} HID_XFER_PACKET;
typedef struct {int RxLost,Powered,IdleArmed,Running,IrqCount,RxLosses,ReadCredit,TimerLock; void *Timer,*Vhf;
 unsigned RxCount,RxHead,HidCount,HidHead;unsigned char Rx[RxCapacity];struct{UCHAR data[12],size;}HidReports[HidDepth];} SIO_DEVICE;
#define WdfInterruptGetDevice(i) (i)
#define SioDevice(i) ((SIO_DEVICE*)(i))
static int bytes,line_error,dpcs,submitted,fail,locked,delay;static unsigned order[10];
static unsigned ReadReg(SIO_DEVICE *d,unsigned r){(void)d;
 if(r==Fifo)return bytes?4:1;
 if(r==Lsr)return (bytes?1u:0u)|(line_error?2u:0u);
 assert(r==Data && bytes);return bytes--;}
static int WdfInterruptQueueDpcForIsr(void *i){assert(i);++dpcs;return 1;}
static int InterlockedExchange(int *p,int v){int old=*p;*p=v;return old;}
static int InterlockedCompareExchange(int *p,int v,int c){int old=*p;if(old==c)*p=v;return old;}
#define InterlockedIncrement(p) (++*(p))
static void KeAcquireSpinLock(int *l,int *i){(void)l;*i=0;assert(!locked);locked=1;}
static void KeReleaseSpinLock(int *l,int i){(void)l;(void)i;assert(locked);locked=0;}
static void WdfTimerStart(void *p,int ms){assert(p&&locked);delay=ms;}
static int VhfReadReportSubmit(void *p,HID_XFER_PACKET *x){assert(p&&!locked);
 if(fail)return -1;order[submitted++]=x->reportBuffer[0];return 0;}
'''
tests=r'''
int main(void){
 SIO_DEVICE d={.Powered=1,.IdleArmed=1,.Running=1}; d.Timer=d.Vhf=&d;
 bytes=16;assert(Receive(&d,0)&&d.RxCount==16&&!d.RxLost&&dpcs==1);
 bytes=16;assert(Receive(&d,0)&&d.RxCount==32&&!d.RxLosses&&dpcs==1);
 bytes=2;assert(Receive(&d,0)&&d.RxCount==32&&d.RxLost&&d.RxLosses==1);
 d.RxLost=0;d.RxCount=0;line_error=1;bytes=2;assert(Receive(&d,0)&&d.RxLosses==2);
 assert(!Receive(&d,0)&&d.IrqCount==4);
 UCHAR data[]={1,0};HID_XFER_PACKET x={data,2,1};
 assert(QueueHid(&d,&x)==0);data[0]=2;assert(QueueHid(&d,&x)==0);assert(!submitted);
 d.IdleArmed=1;ReadReady(&d);assert(d.ReadCredit==1&&delay==1);DrainHid(&d);
 assert(submitted==1&&order[0]==1&&d.HidCount==1&&!d.ReadCredit);
 fail=1;ReadReady(&d);DrainHid(&d);assert(!d.ReadCredit&&d.HidCount==1);
 fail=0;ReadReady(&d);DrainHid(&d);assert(submitted==2&&order[1]==2&&!d.HidCount);
 for(unsigned i=0;i<HidDepth;++i)assert(!QueueHid(&d,&x));
 assert(QueueHid(&d,&x)==STATUS_DEVICE_BUSY);
 puts("PASS 16-byte bursts, UART error/overflow counting, idle DPC wake and ordered VHF read credits");
}
'''
with tempfile.TemporaryDirectory() as t:
    c=Path(t)/'sio.c'; exe=c.with_suffix('')
    c.write_text(prefix+'\n'.join(body(n) for n in ('MarkRxLost','Receive','ReadReady','DrainHid','QueueHid'))+tests)
    subprocess.run([os.environ.get('CC','clang'),'-std=c11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined',str(c),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
