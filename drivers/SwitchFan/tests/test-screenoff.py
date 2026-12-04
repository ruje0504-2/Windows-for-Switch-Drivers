#!/usr/bin/env python3
"""Exercise the actual fan timer and D0 callbacks with a simulated TMP451/CPU."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / 'src/switchfan.c').read_text()
names = ['SwFanKickThermal', 'SwFanSensorLock', 'SwFanSensorUnlock', 'SwFanSampleTemp',
         'SwFanSetDuty', 'SwFanDutyForTemp', 'SwFanEvtTimer',
         'SwFanEvtD0Entry', 'SwFanEvtD0Exit', 'SwFanEvtRestart',
         'SwFanApplyBacklight', 'SwFanDisplayStateCallback']

def function(name):
    match = re.search(r'^(?:static )?(?:VOID|ULONG|NTSTATUS) ' + name + r'\([^;]*?\)\n\{', source, re.M)
    assert match, name
    end = match.end()
    depth = 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[match.start():end]

prefix = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "fan_profile.h"
#include "fan_cadence.h"
typedef uint64_t ULONGLONG;typedef uint32_t ULONG; typedef uint8_t UCHAR; typedef int32_t LONG;
typedef int32_t NTSTATUS; typedef bool BOOLEAN; typedef void VOID;
typedef ULONG *PULONG; typedef void *WDFDEVICE; typedef void *WDFTIMER;
typedef unsigned WDF_POWER_DEVICE_STATE;
typedef unsigned KIRQL;
typedef void *PVOID; typedef const int *LPCGUID;
static const int SwFanDisplayStateGuid=1;
#define IsEqualGUID(a,b) ((a)==(b))
#define PWM_CSR_0 0
#define WdfPowerDeviceD3Final 5
typedef enum {PowerActionNone,PowerActionSleep,PowerActionHibernate,
              PowerActionShutdown,PowerActionShutdownReset} POWER_ACTION;
#define TRUE true
#define FALSE false
#define STATUS_SUCCESS 0
#define STATUS_DEVICE_NOT_READY -4
#define VOID void
#define NT_SUCCESS(s) ((s)>=0)
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define PWM_DUTY_MAX 236u
#define PWM_CSR_EN (1u<<31)
#define PWM_ABSOLUTE_OFF (0x100u<<16)
#define LITE_CPU_KHZ 1996800u
#define TMP451_REMOTE 1
#define TMP451_LOCAL 0
#define FAILSAFE_DUTY 153u
#define POLL_MS 2000
#define WDF_REL_TIMEOUT_IN_MS(n) (n)
typedef struct {
 UCHAR *Pwm,*Car,*BacklightPwm; ULONG FanOffset,Duty,DisplayState,LastTemp,BootCpuKhz,Brightness;
 void *Sensor,*SensorLock,*Timer,*BacklightLock,*FanLock,*Device;
 BOOLEAN IsLite,Stopping,TimerStopping,BacklightReady,CpuConfigured,CpuApplied,TempValid,CpuOverclockEnabled;
 BOOLEAN SuspendCompleted,SamplePending,InTimer; ULONGLONG LastThermalSample; NTSTATUS SuspendStatus,LastSensorError;
 struct sw_fan_cadence Cadence; UCHAR SensorRate;
 unsigned TimerLock;
 ULONG FanProfile,FanTargetPwm,FanProfileFlags;
 uint64_t FanSampleTime;
 struct sw_fan_filter FanFilter;
 struct {ULONG CpuKhz;} Config;
 ULONG Failures,TempSeq; LONG Runs;
} SWFAN_DEVICE,*PSWFAN_DEVICE;
static PSWFAN_DEVICE SwFanGetDevice(void *d){return d;}
static PSWFAN_DEVICE SwFanGetTimer(void *d){return d;}
static ULONG temp=32,sleep_off; static bool sensor_fail,clock_fail;
static POWER_ACTION action; static char order[64];static unsigned next;
static bool cpu_locked;
static void SwFanCpuLock(PSWFAN_DEVICE d){(void)d;assert(!cpu_locked);cpu_locked=true;}
static void SwFanCpuUnlock(PSWFAN_DEVICE d){(void)d;assert(cpu_locked);cpu_locked=false;}
static bool backlight_locked,fan_locked,timer_locked,sensor_locked,config_fail;static unsigned registry_writes,last_timer_ms;
static int backlight_id,fan_id,sensor_id;
static uint64_t ticks=20000000;
static uint64_t KeQueryInterruptTime(void){return ticks;}
static int rateFail,rateWrites,timerStarts,reads,injectReentry;static unsigned rateDelayMs;
static void SwFanEvtTimer(WDFTIMER t);
static void SwFanKickThermal(PSWFAN_DEVICE d, BOOLEAN loadHint);
static PSWFAN_DEVICE current;
static void KeAcquireSpinLock(unsigned *l,KIRQL *i){(void)l;*i=0;assert(!timer_locked);timer_locked=true;}
static void KeReleaseSpinLock(unsigned *l,KIRQL i){(void)l;(void)i;assert(timer_locked);timer_locked=false;}
static void event(char c){assert(next<sizeof(order));order[next++]=c;}
static void SwFanTrace(const wchar_t *n,ULONG v){assert(!backlight_locked);registry_writes++;if(!wcscmp(n,L"SleepFanOff"))sleep_off=v;}
static void WdfWaitLockAcquire(void *l,void *t){
 (void)t;
 if(l==&sensor_id){assert(!sensor_locked&&!cpu_locked&&!backlight_locked&&!fan_locked&&!timer_locked);sensor_locked=true;return;}
 bool *held=l==&backlight_id?&backlight_locked:&fan_locked;
 assert(l==&backlight_id||l==&fan_id);assert(!*held);*held=true;
}
static void WdfWaitLockRelease(void *l){
 if(l==&sensor_id){assert(sensor_locked);sensor_locked=false;return;}
 bool *held=l==&backlight_id?&backlight_locked:&fan_locked;
 assert(l==&backlight_id||l==&fan_id);assert(*held);*held=false;
}
static NTSTATUS SwFanReadReg(void *s,UCHAR reg,UCHAR *v){
 (void)s;assert(sensor_locked&&(reg==0||reg==1));++reads;
 if(injectReentry){injectReentry=0;int before=timerStarts;
  SwFanKickThermal(current,FALSE);SwFanEvtTimer(current);
  assert(current->InTimer && current->SamplePending && timerStarts==before);}
 if(sensor_fail)return -1;*v=(UCHAR)temp;return 0;
}
static NTSTATUS SwCpuApply(PSWFAN_DEVICE d,BOOLEAN oc){
 assert(!oc);event('c');if(clock_fail)return -1;d->CpuApplied=false;return 0;
}
static ULONG SwCpuKhz(PSWFAN_DEVICE d){return d->CpuApplied?LITE_CPU_KHZ:d->BootCpuKhz;}
static void SwCpuTemperature(PSWFAN_DEVICE d,ULONG t,BOOLEAN valid){
 if(d->CpuConfigured){d->CpuApplied=d->CpuOverclockEnabled&&valid&&t<80;event(d->CpuApplied?'O':'c');}
}
static void write_pwm(PULONG p,ULONG v){*p=v;event(v==(PWM_CSR_EN|PWM_ABSOLUTE_OFF)?'f':'F');}
#define WRITE_REGISTER_ULONG(p,v) write_pwm((p),(v))
#define READ_REGISTER_ULONG(p) (*(p))
static NTSTATUS SwFanWriteSensor(void *target,UCHAR reg,UCHAR rate){(void)target;assert(sensor_locked&&reg==0x0a&&rate>=2&&rate<=5);++rateWrites;ticks+=(uint64_t)rateDelayMs*10000;return rateFail?-3:0;}
static void WdfTimerStart(void *t,unsigned ms){(void)t;assert(ms>=1&&ms<=4000);++timerStarts;last_timer_ms=ms;}
static NTSTATUS SwFanConfigureSensor(void *s){(void)s;return config_fail?-1:0;}
static void SwFanStartBacklight(void *d){(void)d;}
static NTSTATUS SwCpuPrepare(void *d){(void)d;return STATUS_SUCCESS;}
static POWER_ACTION WdfDeviceGetSystemPowerAction(void *d){(void)d;return action;}
'''
tests = r'''
static ULONG pwm;
static void init(PSWFAN_DEVICE d){
 current=d;rateDelayMs=0;rateFail=rateWrites=timerStarts=reads=injectReentry=0;memset(d,0,sizeof(*d));d->Pwm=(UCHAR*)&pwm;d->Device=d;d->Timer=d;d->Cadence.band=SwFanNormal;d->Sensor=&sensor_id;d->SensorLock=&sensor_id;
 d->BacklightLock=&backlight_id;d->FanLock=&fan_id;d->FanProfile=SwFanProfileHandheld;
 assert(!backlight_locked&&!fan_locked&&!timer_locked&&!cpu_locked&&!sensor_locked);
 d->IsLite=d->BacklightReady=d->CpuConfigured=d->CpuOverclockEnabled=true;d->CpuApplied=true;
 d->Config.CpuKhz=LITE_CPU_KHZ;d->BootCpuKhz=998400;d->DisplayState=1;d->Duty=51;
 temp=32;sensor_fail=clock_fail=config_fail=false;action=PowerActionNone;sleep_off=0;next=0;last_timer_ms=0;
}
int main(void){
 SWFAN_DEVICE d;
 /* Earlier active cooling, reaching full PWM at 45 C. Exercise both
    threshold edges and hysteresis through the actual timer callback. */
 init(&d);d.IsLite=false;d.CpuOverclockEnabled=false;d.CpuApplied=false;d.Duty=0;
 temp=34;SwFanEvtTimer(&d);assert(d.Duty==0);
 next=0;temp=35;SwFanEvtTimer(&d);assert(d.Duty==76);
 next=0;temp=33;SwFanEvtTimer(&d);assert(d.Duty==76);
 next=0;temp=32;SwFanEvtTimer(&d);assert(d.Duty==0);
 const ULONG thresholds[]={35,38,40,43,45};
 const ULONG duties[]={76,118,177,212,236};
 for(unsigned i=0;i<5;i++){
  next=0;temp=thresholds[i];SwFanEvtTimer(&d);assert(d.Duty==duties[i]);
  assert(pwm==(PWM_CSR_EN|((PWM_DUTY_MAX-duties[i])<<16)));
  if(i){next=0;temp=thresholds[i]-1;SwFanEvtTimer(&d);assert(d.Duty==duties[i-1]);}
 }
 /* Lite uses the captured profiles, while the earlier Erista curve above
    stays independent. Use known table knots through the real timer callback. */
 const ULONG profile_temp[]={53,58,60},profile_duty[]={142,189,236};
 for(unsigned i=0;i<3;i++){
  init(&d);d.CpuOverclockEnabled=false;d.CpuApplied=false;temp=profile_temp[i];
  SwFanEvtTimer(&d);assert(d.Duty==profile_duty[i]);
  assert(d.FanProfileFlags==SWFAN_PROFILE_VALID&&!fan_locked);
 }
 init(&d);d.CpuOverclockEnabled=false;d.CpuApplied=false;temp=32;SwFanEvtTimer(&d);
 next=0;temp=80;SwFanEvtTimer(&d);assert(d.Duty==236&&(d.FanProfileFlags&SWFAN_PROFILE_FAILSAFE));
 init(&d);SwFanEvtTimer(&d);assert(d.Duty==51&&d.CpuApplied&&order[0]=='F'&&order[1]=='O');
 /* Drop CPU overclock before a cool screen-off session stops the fan. */
 init(&d);d.DisplayState=0;SwFanEvtTimer(&d);
 assert(!d.CpuApplied&&d.Duty==0&&d.TempValid&&order[0]=='c'&&order[1]=='f');
 /* Wake must start cooling before the CPU goes back to 2 GHz. */
 d.DisplayState=1;next=0;SwFanEvtTimer(&d);
 assert(d.Duty==51&&d.CpuApplied&&order[0]=='F'&&order[1]=='O');
 /* Screen off is not proof that heat production stopped. */
 init(&d);d.DisplayState=0;temp=60;SwFanEvtTimer(&d);assert(d.Duty==236&&!d.CpuApplied);
 init(&d);d.DisplayState=0;clock_fail=true;SwFanEvtTimer(&d);assert(d.Duty==51&&d.CpuApplied);
 init(&d);d.DisplayState=0;d.CpuConfigured=false;SwFanEvtTimer(&d);assert(d.Duty==51);
 init(&d);d.DisplayState=2;SwFanEvtTimer(&d);assert(d.Duty==51&&d.CpuApplied);
 /* Stock-clock diagnostics retain the ordinary thermal curve on both sides
    of display-off, without the optional overclock's cooling floor. */
 init(&d);d.CpuOverclockEnabled=false;d.CpuApplied=false;
 SwFanEvtTimer(&d);assert(!d.CpuApplied&&d.Duty==0&&d.TempValid);
 d.DisplayState=0;next=0;SwFanEvtTimer(&d);assert(!d.CpuApplied&&d.Duty==0);
 d.DisplayState=1;next=0;temp=80;SwFanEvtTimer(&d);assert(!d.CpuApplied&&d.Duty==236);
 init(&d);d.CpuOverclockEnabled=false;d.CpuApplied=false;d.CpuConfigured=false;
 SwFanEvtTimer(&d);assert(d.Duty==51); /* Unconfirmed clock retains cooling. */
 /* A failed sensor immediately restarts an already stopped fan. */
 init(&d);d.DisplayState=0;d.Duty=0;sensor_fail=true;SwFanEvtTimer(&d);
 assert(d.Duty==236&&!d.TempValid&&!d.CpuApplied&&d.Failures==1);
 assert(d.FanProfileFlags==SWFAN_PROFILE_FAILSAFE&&!d.FanFilter.initialized);
 /* Non-Lite retains the three-failure fan floor. A repeated error writes
    its registry diagnostic once; recovery clears it once. */
 init(&d);d.IsLite=false;d.Duty=76;sensor_fail=true;unsigned writes=registry_writes;
 SwFanEvtTimer(&d);SwFanEvtTimer(&d);assert(d.Duty==76 && registry_writes==writes+1);
 SwFanEvtTimer(&d);assert(d.Duty==FAILSAFE_DUTY && registry_writes==writes+1);
 sensor_fail=false;SwFanEvtTimer(&d);assert(registry_writes==writes+2 && !d.LastSensorError);
 /* All three non-Lite boards share the legacy PWM resource path, even on
    errors, temperature changes and power kicks. Only Lite owns rate writes. */
 for(int board=0;board<3;++board){init(&d);d.IsLite=false;d.CpuApplied=false;
  d.Stopping=d.TimerStopping=true;assert(!SwFanEvtRestart(&d)&&last_timer_ms==500);
  for(int i=0;i<4;++i){temp=i?80:30;sensor_fail=i==3;SwFanEvtTimer(&d);assert(last_timer_ms==2000 && !rateWrites);}
  int old=timerStarts;SwFanKickThermal(&d,FALSE);assert(timerStarts==old);}
 init(&d);temp=70;rateFail=1;d.SensorRate=2;
 SwFanEvtTimer(&d);assert(d.TempValid && d.LastTemp==70 && !d.Failures && !d.LastSensorError);
 assert(rateWrites==1 && d.SensorRate==2 && last_timer_ms==1000);
 rateFail=0;SwFanEvtTimer(&d);assert(rateWrites==2 && d.SensorRate==4);
 init(&d);d.CpuApplied=d.CpuOverclockEnabled=false;d.Duty=0;rateDelayMs=750;
 SwFanEvtTimer(&d);assert(d.TempValid && last_timer_ms==3250 && d.SensorRate==2);
 init(&d);injectReentry=1;SwFanEvtTimer(&d);assert(reads==2 && !d.InTimer && last_timer_ms==1 && timerStarts==1);
 SwFanEvtTimer(&d);assert(reads==4 && !d.SamplePending);
 int oldStarts=timerStarts;for(int i=0;i<100;++i)SwFanKickThermal(&d,TRUE);
 assert(timerStarts==oldStarts);ticks+=2499999;SwFanKickThermal(&d,TRUE);assert(timerStarts==oldStarts);
 ++ticks;SwFanKickThermal(&d,TRUE);SwFanKickThermal(&d,TRUE);assert(timerStarts==oldStarts+1 && last_timer_ms==1);
 /* Existing Erista behavior and shutdown/removal cooling stay intact. */
 init(&d);d.IsLite=false;d.DisplayState=0;SwFanEvtTimer(&d);assert(d.CpuApplied);
 for(action=PowerActionNone;action<=PowerActionShutdownReset;action++){
  POWER_ACTION saved=action;init(&d);action=saved;d.CpuApplied=false;
  d.TempValid=true;d.LastTemp=35;d.Duty=76;SwFanEvtD0Exit(&d,3);
  bool sleeping=action==PowerActionSleep||action==PowerActionHibernate;
  assert(d.Duty==(sleeping?0:76));assert(sleep_off==(unsigned)sleeping);
 }
 init(&d);action=PowerActionSleep;d.CpuApplied=false;d.TempValid=true;d.LastTemp=55;
 d.Duty=76;SwFanEvtD0Exit(&d,3);assert(d.Duty==76&&!sleep_off);
 d.LastTemp=35;d.TempValid=false;SwFanEvtD0Exit(&d,3);assert(d.Duty==76);
 d.TempValid=true;SwFanEvtD0Exit(&d,WdfPowerDeviceD3Final);assert(d.Duty==76);
 d.Duty=0;sleep_off=1;SwFanEvtD0Entry(&d,3);assert(d.Duty==76&&!d.TempValid&&!sleep_off);
 /* SwFanEvtRestart clears Stopping and immediately populates TempValid via
    SwFanSampleTemp before the immediate timer fires; transient read errors do
    not fail Restart, while sensor config failure engages failsafe cooling. */
 d.Stopping=d.TimerStopping=true;temp=41;
 assert(SwFanEvtRestart(&d)==0&&!d.Stopping&&!d.TimerStopping&&d.TempValid&&d.LastTemp==41&&last_timer_ms==1);
 SwFanEvtD0Entry(&d,3);assert(!d.TempValid);
 d.Stopping=true;sensor_fail=true;
 assert(SwFanEvtRestart(&d)==0&&!d.Stopping&&!d.TempValid&&last_timer_ms==1);
 sensor_fail=false;ULONG sampled=0;
 assert(SwFanSampleTemp(&d,&sampled)==0&&sampled==41&&d.TempValid&&d.LastTemp==41);
 d.Stopping=true;assert(SwFanSampleTemp(&d,&sampled)==STATUS_DEVICE_NOT_READY);
 config_fail=true;assert(SwFanEvtRestart(&d)==-1&&d.Duty==FAILSAFE_DUTY);config_fail=false;
 init(&d);d.Stopping=true;SwFanEvtTimer(&d);assert(next==0);
 /* The power callback never writes a registry hive while holding its lock. */
 init(&d);ULONG backlight=0x80000031;d.BacklightPwm=(UCHAR*)&backlight;d.Brightness=150;
 unsigned before=registry_writes;
 for(unsigned i=0;i<40;i++){
  ULONG state=i%2;next=0;
  assert(SwFanDisplayStateCallback(&SwFanDisplayStateGuid,&state,sizeof(state),&d)==0);
  assert(d.DisplayState==state&&((backlight>>16)&0x7fff)==(state?150u:0u));
  assert((backlight&0xffff)==0x31&&!backlight_locked&&registry_writes==before);
 }
 puts("PASS: screen-off cooling, CPU/fan ordering, thermal failures, D0 sleep/wake and shutdown isolation");
}
'''
with tempfile.TemporaryDirectory(prefix='switchfan-test-') as tmp:
    c = Path(tmp) / 'screenoff.c'
    exe = Path(tmp) / 'screenoff'
    backlight = (Path(__file__).resolve().parents[1] / 'src/backlight.h').read_text()
    c.write_text(prefix + backlight + '\n'.join(function(n) for n in names) + tests)
    subprocess.run([os.environ.get('CC', 'clang'), '-std=c11', '-Wall', '-Wextra', '-Werror',
                    '-I', str(Path(__file__).resolve().parents[1] / 'src'),
                    '-fsanitize=address,undefined', str(c), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
