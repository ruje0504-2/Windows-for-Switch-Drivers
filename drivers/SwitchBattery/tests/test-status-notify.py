"""Exercise the actual battery class threshold registration and timer routines."""
from pathlib import Path
import os,re,subprocess,tempfile
src=(Path(__file__).resolve().parents[1]/'src/switchbattery.c').read_text()
def body(name):
    m=re.search(r'^(?:static )?(?:VOID|BOOLEAN|ULONG|NTSTATUS) '+name+r'\([^;]*?\)\n\{',src,re.M)
    return src[m.start():src.index('\n}',m.end())+2]
prefix=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
typedef void VOID,*PVOID,*WDFTIMER;typedef uint32_t ULONG;typedef uint64_t ULONGLONG;
typedef int BOOLEAN,NTSTATUS;
#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS 0
#define STATUS_INVALID_PARAMETER -1
#define STATUS_NO_SUCH_DEVICE -2
#define BATTERY_TAG 1
#define BATTERY_CHARGING 4
#define BATTERY_UNKNOWN_CAPACITY UINT32_MAX
#define POLL_MS 5000
#define IDLE_POLL_MS 30000
#define SWBAT_CHARGE_LIMIT_OFF 0
#define NT_SUCCESS(s) ((s)>=0)
#define WDF_REL_TIMEOUT_IN_MS(ms) (ms)
typedef struct {ULONG PowerState,Capacity;} BATTERY_STATUS;
typedef struct {ULONG PowerState,LowCapacity,HighCapacity;} BATTERY_NOTIFY,*PBATTERY_NOTIFY;
typedef struct {void *Lock,*Timer,*Device,*ClassHandle; BATTERY_NOTIFY Notify;BATTERY_STATUS Last;
 int Stopping,NotifyEnabled,NotifyOutside;ULONG ChargeLimit;ULONGLONG BatteryDue;} D,*PSWBAT_DEVICE;
static int lock,calls,notifications,error;
static ULONG delay;static ULONGLONG ticks=100;
static BATTERY_STATUS gauge;
static void WdfWaitLockAcquire(void *p,void *v){(void)v;assert(p&&!lock);lock=1;}
static void WdfWaitLockRelease(void *p){assert(p&&lock);lock=0;}
static ULONGLONG KeQueryInterruptTime(void){return ticks;}
static void WdfTimerStart(void *p,ULONG ms){assert(p&&lock);delay=ms;++calls;}
static void SwBatChargeLimitBands(ULONG n,ULONG *l,ULONG *h){assert(n);*l=70;*h=80;}
static D *SwBatGetDevice(void *p){return p;}
static D *SwBatGetTimer(void *p){return p;}
static int SwBatReadStatus(D *d,BATTERY_STATUS *s){(void)d;assert(lock);*s=gauge;return error;}
static int BatteryClassStatusNotify(void *p){assert(p&&!lock);++notifications;return 0;}
'''
tests=r'''
int main(void){
 D d={0}; d.Timer=d.Device=d.ClassHandle=d.Lock=&d;d.Last=(BATTERY_STATUS){2,50};
 BATTERY_NOTIFY n={2,30,80};
 assert(SwBatSetStatusNotify(&d,0,&n)==STATUS_NO_SUCH_DEVICE);
 assert(!SwBatSetStatusNotify(&d,1,&n)&&delay==30000);
 n.LowCapacity=49;assert(!SwBatSetStatusNotify(&d,1,&n)&&delay==5000);
 gauge=(BATTERY_STATUS){2,49};SwBatEvtTimer(&d);assert(!notifications&&delay==5000);
 gauge.Capacity=48;SwBatEvtTimer(&d);assert(notifications==1);
 SwBatEvtTimer(&d);assert(notifications==1);
 gauge.Capacity=51;SwBatEvtTimer(&d);gauge.PowerState=5;SwBatEvtTimer(&d);assert(notifications==2&&delay==5000);
 assert(!SwBatDisableStatusNotify(&d));gauge=(BATTERY_STATUS){2,65};SwBatEvtTimer(&d);assert(delay==30000);
 d.ChargeLimit=1;gauge.Capacity=79;SwBatEvtTimer(&d);assert(delay==5000);
 error=-1;SwBatEvtTimer(&d);assert(delay==5000);d.Stopping=1;int before=calls;
 SwBatEvtTimer(&d);assert(calls==before&&!lock);
 puts("PASS relative capacity windows, charging and near thresholds, idle, failure, suspend and unlocked callback");
}
'''
with tempfile.TemporaryDirectory() as t:
    c=Path(t)/'notify.c';exe=c.with_suffix('')
    c.write_text(prefix+'\n'.join(body(n) for n in ('SwBatSchedule','SwBatOutside','SwBatNear','SwBatInterval','SwBatSetStatusNotify','SwBatDisableStatusNotify','SwBatEvtTimer'))+tests)
    subprocess.run([os.environ.get('CC','clang'),'-std=c11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined',str(c),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
