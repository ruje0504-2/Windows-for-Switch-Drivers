"""Exercise the gauge-only HUD refresh and role-dependent PD watchdog."""
import os,re,subprocess,tempfile
from pathlib import Path
root=Path(__file__).resolve().parents[1]/'src'
src=(root/'switchbattery.c').read_text()
def body(n):
    m=re.search(r'^static (?:VOID|ULONG) '+n+r'\([^;]*?\)\n\{',src,re.M)
    return src[m.start():src.index('\n}',m.end())+2]
regs='\n'.join(re.findall(r'^#define (?:BM_STATUS1|BM_STATUS2|BM_INSERT|BM_SRC_MODE|BM_VSAFE|BM_DR_SHIFT|BM_DR_DFP|BM_OTG_INSERT|GAUGE_VCELL|GAUGE_CURRENT|CHARGER_SYSSTAT|BQ_MODE_OTG|BQ_MODE_CHARGE|USBC_POLL_MS|TELEMETRY_RETRY_MS|USBC_STUCK_POLLS|USBC_STREAK)\s+[^\n]+',src,re.M))
prefix=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "gauge_telemetry.h"
#include "usb_pd.h"
typedef void VOID;typedef int NTSTATUS,BOOLEAN;typedef uint8_t UCHAR;typedef uint16_t USHORT;typedef uint32_t ULONG;typedef uint64_t ULONGLONG;
#define NT_SUCCESS(s) ((s)>=0)
#define STATUS_NOT_SUPPORTED -3
#define MAXULONG UINT32_MAX
#define MAXULONGLONG UINT64_MAX
#define SWBAT_CHARGE_LIMIT_OFF 0
typedef enum {UsbcIdle,UsbcHost,UsbcSink} USBC_STATE;
typedef struct {void *Gauge,*Pd,*Charger;USBC_STATE Usbc;int Stopping;
 ULONG PdBoard,HostStreak,SinkStreak,GoneStreak,StuckPolls,UsbcChanges,BoostBad,BoostRestartsInRow,BoostWait,ChargeLimit;
 SWBAT_TELEMETRY_STATUS Telemetry;ULONGLONG TelemetryTime,TelemetryAttemptTime;} Dev,*PSWBAT_DEVICE;
static uint64_t now=1;static unsigned gaugeReads,batteryKicks,boostChecks;static int failReg=-1,failMode;
static USHORT s1,s2,gaugeId=0xac;static UCHAR sysstat,mode;
static uint64_t KeQueryInterruptTime(void){return now;}
static int SwBatRead16(void *p,unsigned reg,USHORT *v){
 if(p==(void*)1)++gaugeReads;
 if((int)reg==failReg){if(p==(void*)1)now+=5000000;return -2;}
 if(p==(void*)1){switch(reg){case 9:*v=48000;break;case 0x21:*v=gaugeId;break;case 0x2e:*v=0x7fff;break;case 10:*v=64;break;default:assert(0);}return 0;}
 assert(p==(void*)2 && (reg==3||reg==4));*v=reg==3?s1:s2;return 0;}
static int SwBatReadRegs(void *p,unsigned reg,UCHAR *out,unsigned n){assert(p==(void*)3 && reg==8 && n==1);*out=sysstat;return 0;}
static int SwBatSetBqMode(Dev *d,UCHAR m){(void)d;mode=m;return failMode?-5:0;}
static void SwBatCheckBoost(Dev *d,UCHAR s){(void)d;(void)s;++boostChecks;}
static int SwBatConfigureSink(Dev *d){(void)d;return 0;}
static void SwBatDisableBqWatchdog(Dev *d){(void)d;}
static int SwBatRefreshChargeLimit(Dev *d){(void)d;return 0;}
static void SwBatSchedule(Dev *d,unsigned delay){(void)d;assert(delay==1);++batteryKicks;}
static void SwBatTrace(const void *name,ULONG value){(void)name;(void)value;}
'''
tests=r'''
int main(void){
 Dev d={.Gauge=(void*)1,.Pd=(void*)2,.Charger=(void*)3,.PdBoard=SwBatLite,.TelemetryAttemptTime=MAXULONGLONG};SWBAT_TELEMETRY_STATUS out;
 SwBatGetTelemetryLocked(&d,&out);assert(out.Flags==1 && !out.SampleAgeMs && gaugeReads==4 && !batteryKicks);
 now+=60000000;SwBatGetTelemetryLocked(&d,&out);assert(out.Flags==1 && out.SampleAgeMs==6000 && gaugeReads==4);
 ++now;SwBatGetTelemetryLocked(&d,&out);assert(out.Flags==1 && !out.SampleAgeMs && gaugeReads==8 && !batteryKicks);
 now+=300000000;failReg=9;SwBatGetTelemetryLocked(&d,&out);assert(!out.Flags && out.LastStatus==(ULONG)-2 && !batteryKicks);
 unsigned failedReads=gaugeReads;uint64_t finished=now;
 assert(d.TelemetryAttemptTime==finished);
 d.Usbc=UsbcHost;s1=BM_INSERT|BM_SRC_MODE;s2=BM_OTG_INSERT;
 for(unsigned i=0;i<1000;i++){now=finished+10000ULL*i;SwBatGetTelemetryLocked(&d,&out);
  assert(!out.Flags && out.LastStatus==(ULONG)-2 && gaugeReads==failedReads);
  if(i==500)assert(SwBatUsbcPoll(&d)==500 && d.Usbc==UsbcHost);}
 now=finished+9999999;SwBatGetTelemetryLocked(&d,&out);assert(gaugeReads==failedReads);
 ++now;failReg=0x2e;SwBatGetTelemetryLocked(&d,&out);assert(!out.Flags && gaugeReads==failedReads+3);
 failReg=-1;gaugeId=0xffff;now+=10000000;SwBatGetTelemetryLocked(&d,&out);
 assert(!out.Flags && out.LastStatus==(ULONG)STATUS_NOT_SUPPORTED);failedReads=gaugeReads;
 now+=9999999;SwBatGetTelemetryLocked(&d,&out);assert(gaugeReads==failedReads && !out.Flags);
 ++now;gaugeId=0xac;SwBatGetTelemetryLocked(&d,&out);assert(out.Flags==1 && !out.SampleAgeMs);
 d.Usbc=UsbcIdle;s1=s2=0;
 d.Stopping=1;unsigned before=gaugeReads;now+=300000000;SwBatGetTelemetryLocked(&d,&out);assert(!out.Flags && gaugeReads==before);
 d.Stopping=0;assert(SwBatUsbcPoll(&d)==2000);
 s1=BM_INSERT;for(unsigned i=0;i<14;i++)assert(SwBatUsbcPoll(&d)==500 && d.Usbc==UsbcIdle);
 s1=BM_INSERT|BM_SRC_MODE;s2=BM_OTG_INSERT;
 for(unsigned i=0;i<6;i++)assert(SwBatUsbcPoll(&d)==500);
 assert(d.Usbc==UsbcHost && mode==BQ_MODE_OTG && boostChecks);
 failReg=BM_STATUS1;assert(SwBatUsbcPoll(&d)==500 && d.Usbc==UsbcHost);failReg=-1;
 sysstat=1u<<6;failMode=1;assert(SwBatUsbcPoll(&d)==500 && mode==BQ_MODE_CHARGE && d.Usbc==UsbcHost);
 failMode=0;assert(SwBatUsbcPoll(&d)==500 && d.Usbc==UsbcIdle);
 s1=BM_INSERT|BM_VSAFE;s2=0;assert(SwBatUsbcPoll(&d)==500);assert(SwBatUsbcPoll(&d)==500);
 assert(SwBatUsbcPoll(&d)==2000 && d.Usbc==UsbcSink);s1=0;assert(SwBatUsbcPoll(&d)==500);
 assert(SwBatUsbcPoll(&d)==2000 && d.Usbc==UsbcIdle);
 puts("PASS exact 6 s refresh, 1000 failed HUD reads served from cache, 1 s retry after transfer completion or unsupported conversion, Host 500 ms, idle 30 s, Suspend");
}
'''
with tempfile.TemporaryDirectory() as t:
    c=Path(t)/'bat.c';exe=c.with_suffix('')
    c.write_text(prefix+regs+'\n'+'\n'.join(body(n) for n in ('SwBatFinishTelemetry','SwBatSampleTelemetry','SwBatGetTelemetryLocked','SwBatUsbcPoll'))+tests)
    subprocess.run([os.environ.get('CC','clang'),'-std=c11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-I'+str(root),str(c),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
