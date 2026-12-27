/* Host ASan/UBSan test of SwitchFan MAX77812 SPB serialization (PmicLock),
 * M1 voltage/enable safety bounds, and Switchroot mode transactions/readbacks. DFLL MMIO is a model, not hardware acceptance.
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include "../src/t214/performance.h"

typedef uint32_t ULONG;
typedef uint8_t UCHAR;
typedef uint8_t *PUCHAR;
typedef uintptr_t ULONG_PTR;
typedef int32_t LONG;
typedef int32_t NTSTATUS;
typedef uint64_t ULONGLONG;
typedef int64_t LONGLONG;
typedef bool BOOLEAN;
typedef unsigned KIRQL;
typedef void VOID;
typedef void *PVOID;
typedef ULONG *PULONG;
typedef void *WDFDEVICE;
typedef void *WDFIOTARGET;
typedef void *WDFINTERRUPT;
typedef void *WDFREQUEST;
typedef void *WDFWAITLOCK;
typedef union { int64_t QuadPart; struct { uint32_t LowPart; int32_t HighPart; }; } LARGE_INTEGER;
typedef struct { void *Buffer; size_t Size; } WDF_MEMORY_DESCRIPTOR;
typedef struct { int64_t Timeout; } WDF_REQUEST_SEND_OPTIONS;

#define TRUE true
#define FALSE false
#define NT_SUCCESS(s) ((s) >= 0)
#define STATUS_SUCCESS                    0
#define STATUS_ACCESS_DENIED             -1
#define STATUS_INVALID_PARAMETER         -2
#define STATUS_NOT_SUPPORTED             -3
#define STATUS_DEVICE_NOT_READY          -4
#define STATUS_DEVICE_CONFIGURATION_ERROR -5
#define STATUS_INVALID_DEVICE_STATE      -6
#define STATUS_DEVICE_DATA_ERROR         -7
#define STATUS_DEVICE_PROTOCOL_ERROR     -8
#define STATUS_IO_TIMEOUT                -9
#define STATUS_DEVICE_HARDWARE_ERROR     -10
#define RTL_NUMBER_OF(a) (sizeof(a) / sizeof((a)[0]))
#define WDF_REQUEST_SEND_OPTION_TIMEOUT 1
#define WDF_REL_TIMEOUT_IN_MS(n) (n)
#define WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(m, b, s) (*(m) = (WDF_MEMORY_DESCRIPTOR){ (b), (s) })
#define WDF_REQUEST_SEND_OPTIONS_INIT(o, f) ((void)(f), memset((o), 0, sizeof(*(o))))
#define RtlZeroMemory(p, n) memset((p), 0, (n))
#define KernelMode 0
#define UserMode   1
#define DISPATCH_LEVEL 2

static bool pmic_locked = false;
static bool bl_locked = false;
static bool sensor_locked = false;
static unsigned pmic_lock_acquires = 0;
static unsigned sensor_reads = 0;
static bool fail_sensor_read = false;
static UCHAR sensor_remote = 42, sensor_local = 36;
static int requestor_mode = KernelMode;
static bool fail_pmic_write = false;
static UCHAR pmic_regs[256];
static ULONG car_regs[64];
static char order_log[128];
static unsigned order_len = 0;
static pthread_mutex_t cpu_guard = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t step_guard = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t step_changed = PTHREAD_COND_INITIALIZER;
static bool pause_cpu_down, down_waiting, temperature_waiting, allow_down;
static _Thread_local bool cpu_locked, temperature_thread;

#include "../src/t214/dfll_windows_types.h"
#include "../src/t214/emc_windows_types.h"
#include "integration/switch-lite/windows/SwitchFan/src/t214/emc_gpu_vote.h"

typedef struct {
    UCHAR *Car;
    UCHAR *Pwm;
    LITE_PERFORMANCE Config;
    void *Pmic;
    void *Sensor;
    WDFWAITLOCK SensorLock;
    WDFWAITLOCK PmicLock;
    WDFWAITLOCK BacklightLock;
    LARGE_INTEGER PmicIds[2];
    ULONG ConnectionCount, BootPllx, BootCpuKhz;
    UCHAR BootVout;
    BOOLEAN IsLite, Stopping, TimerStopping, BacklightReady;
    BOOLEAN CpuConfigured, CpuApplied, CpuThrottled, CpuOverclockEnabled;
    BOOLEAN BaseCpuOverclockEnabled, GpuBridgeSeen, TempValid;
    ULONG DisplayState, Duty, LastTemp, TempSeq;
    ULONG PowerMode, PolicySeq;
    BOOLEAN ModeMaxRequested, ModeMaxActive, ModeMaxHot; /* CpuLock */
    volatile LONG GpuDvfsPolicy;
    ULONG GpuReportedKhz, GpuReportedUv, GpuStatusWord;
    SWFAN_DFLL Dfll;
    SWFAN_EMC Emc;
    struct tg_emc_gpu_vote EmcGpuVote;
    ULONGLONG EmcGpuAbiTime;
    ULONGLONG GpuSampleTime;
    ULONGLONG GpuAbiTime;
    ULONGLONG TempSampleTime;
    ULONG SocTempC, BoardTempC;
} SWFAN_DEVICE, *PSWFAN_DEVICE;

struct mock_request {
    void *in;
    size_t in_len;
    void *out;
    size_t out_len;
};

#define SWFAN_HAVE_PMIC_LOCK 1
#define SWFAN_HAVE_CPU_LOCK 1
#define SWFAN_HAVE_SENSOR_SAMPLE 1
#define TMP451_LOCAL  0
#define TMP451_REMOTE 1
static VOID SwFanCpuLock(PSWFAN_DEVICE Dev)
{
    (void)Dev;
    assert(!cpu_locked);
    if (temperature_thread) {
        pthread_mutex_lock(&step_guard);
        temperature_waiting = true;
        pthread_cond_broadcast(&step_changed);
        pthread_mutex_unlock(&step_guard);
    }
    pthread_mutex_lock(&cpu_guard);
    cpu_locked = true;
}
static VOID SwFanCpuUnlock(PSWFAN_DEVICE Dev)
{
    (void)Dev;
    assert(cpu_locked);
    cpu_locked = false;
    pthread_mutex_unlock(&cpu_guard);
}
static void WdfWaitLockAcquire(WDFWAITLOCK l, void *t)
{
    (void)t;
    if (l == (WDFWAITLOCK)1) {
        assert(!pmic_locked);
        pmic_locked = true;
        ++pmic_lock_acquires;
    } else if (l == (WDFWAITLOCK)2) {
        assert(!bl_locked);
        bl_locked = true;
    } else if (l == (WDFWAITLOCK)3) {
        assert(!sensor_locked && !cpu_locked && !pmic_locked && !bl_locked);
        sensor_locked = true;
    }
}
static void WdfWaitLockRelease(WDFWAITLOCK l)
{
    if (l == (WDFWAITLOCK)1) {
        assert(pmic_locked);
        pmic_locked = false;
    } else if (l == (WDFWAITLOCK)2) {
        assert(bl_locked);
        bl_locked = false;
    } else if (l == (WDFWAITLOCK)3) {
        assert(sensor_locked);
        sensor_locked = false;
    }
}
static VOID SwFanSensorLock(PSWFAN_DEVICE Dev)
{ if (Dev->SensorLock != NULL) WdfWaitLockAcquire(Dev->SensorLock, NULL); }
static VOID SwFanSensorUnlock(PSWFAN_DEVICE Dev)
{ if (Dev->SensorLock != NULL) WdfWaitLockRelease(Dev->SensorLock); }
static VOID SwFanPmicLock(PSWFAN_DEVICE Dev)
{ if (Dev->PmicLock != NULL) WdfWaitLockAcquire(Dev->PmicLock, NULL); }
static VOID SwFanPmicUnlock(PSWFAN_DEVICE Dev)
{ if (Dev->PmicLock != NULL) WdfWaitLockRelease(Dev->PmicLock); }

static PSWFAN_DEVICE SwFanGetDevice(void *d) { return d; }
static void SwFanTrace(const void *n, ULONG v) { (void)n; (void)v; }
static NTSTATUS SwFanOpenTarget(void *d, LARGE_INTEGER i, void **t)
{ (void)d; (void)i; *t = (void *)1; return STATUS_SUCCESS; }
static void WdfObjectDelete(void *p) { (void)p; }
static int WdfRequestGetRequestorMode(WDFREQUEST r) { (void)r; return requestor_mode; }
static NTSTATUS WdfRequestRetrieveInputBuffer(WDFREQUEST r, size_t min_len, PVOID *buf, size_t *len)
{
    struct mock_request *mr = r;
    if (mr->in_len < min_len) return STATUS_INVALID_PARAMETER;
    *buf = mr->in;
    if (len) *len = mr->in_len;
    return STATUS_SUCCESS;
}
static NTSTATUS WdfRequestRetrieveOutputBuffer(WDFREQUEST r, size_t min_len, PVOID *buf, size_t *len)
{
    struct mock_request *mr = r;
    if (mr->out_len < min_len) return STATUS_INVALID_PARAMETER;
    *buf = mr->out;
    if (len) *len = mr->out_len;
    return STATUS_SUCCESS;
}
static ULONGLONG interrupt_time = 10000000;
static ULONGLONG advance_on_pmic_read = 0;
static ULONGLONG KeQueryInterruptTime(void) { return interrupt_time; }
static NTSTATUS SwFanReadReg(void *t, UCHAR reg, UCHAR *v)
{
    if (t == (void *)2) {
        assert(sensor_locked && !cpu_locked && !pmic_locked && !bl_locked);
        assert(reg == TMP451_LOCAL || reg == TMP451_REMOTE);
        ++sensor_reads;
        if (fail_sensor_read) return STATUS_IO_TIMEOUT;
        *v = (reg == TMP451_REMOTE) ? sensor_remote : sensor_local;
        return STATUS_SUCCESS;
    }
    assert(t == (void *)1 && pmic_locked);
    if (advance_on_pmic_read) interrupt_time += advance_on_pmic_read;
    *v = pmic_regs[reg];
    return STATUS_SUCCESS;
}
static NTSTATUS SwFanSampleTemp(PSWFAN_DEVICE Dev, PULONG OutTemp)
{
    UCHAR Local = 0, Remote = 0;
    ULONG Temp;
    NTSTATUS Status;
    if (Dev->Stopping || Dev->Sensor == NULL) return STATUS_DEVICE_NOT_READY;
    SwFanSensorLock(Dev);
    if (Dev->Stopping || Dev->Sensor == NULL) { SwFanSensorUnlock(Dev); return STATUS_DEVICE_NOT_READY; }
    Status = SwFanReadReg(Dev->Sensor, TMP451_REMOTE, &Remote);
    if (NT_SUCCESS(Status)) Status = SwFanReadReg(Dev->Sensor, TMP451_LOCAL, &Local);
    if (NT_SUCCESS(Status)) {
        Temp = (Remote > Local) ? Remote : Local;
        SwFanCpuLock(Dev);
        if (!Dev->Stopping) {
            Dev->LastTemp = Temp;
            Dev->TempValid = TRUE;
            ++Dev->TempSeq;
            Dev->SocTempC = Remote;
            Dev->BoardTempC = Local;
            Dev->TempSampleTime = KeQueryInterruptTime();
        } else Status = STATUS_DEVICE_NOT_READY;
        SwFanCpuUnlock(Dev);
    }
    SwFanSensorUnlock(Dev);
    if (NT_SUCCESS(Status) && OutTemp != NULL) *OutTemp = Temp;
    return Status;
}
static NTSTATUS WdfIoTargetSendWriteSynchronously(void *t, void *r,
    WDF_MEMORY_DESCRIPTOR *m, void *o, WDF_REQUEST_SEND_OPTIONS *s, ULONG_PTR *n)
{
    UCHAR *b = m->Buffer;
    (void)r; (void)o; (void)s;
    assert(t != NULL && pmic_locked && m->Size == 2);
    if (fail_pmic_write) return STATUS_IO_TIMEOUT;
    if (b[0] == 0x26 && b[1] < 174u) {
        pthread_mutex_lock(&step_guard);
        if (pause_cpu_down) {
            assert(cpu_locked);
            down_waiting = true;
            pthread_cond_broadcast(&step_changed);
            while (!allow_down) pthread_cond_wait(&step_changed, &step_guard);
        }
        pthread_mutex_unlock(&step_guard);
    }
    pmic_regs[b[0]] = b[1];
    if (order_len < sizeof(order_log)) order_log[order_len++] = 'V';
    *n = 2;
    return STATUS_SUCCESS;
}
static void KeDelayExecutionThread(int m, bool a, LARGE_INTEGER *d) { (void)m; (void)a; (void)d; }
static void KeRaiseIrql(unsigned i, KIRQL *o) { (void)i; *o = 0; }
static void KeLowerIrql(KIRQL i) { (void)i; }
static void KeStallExecutionProcessor(unsigned n) { (void)n; }
#define KeMemoryBarrier() ((void)0)
static LONG InterlockedExchange(volatile LONG *dst, LONG val)
{ LONG old = *dst; *dst = val; return old; }
static LONG InterlockedCompareExchange(volatile LONG *dst, LONG exch, LONG comp)
{ LONG cur = *dst; if (cur == comp) *dst = exch; return cur; }

static ULONG dfll_regs[0x300 / 4], sources[2], reset_dvco, bank[3], resets[2], gates[2], i2c_source;
static bool dfll_bad_monitor;
static void dfll_settle(void)
{
    ULONG cfg = dfll_regs[SW_DFLL_OUTPUT_CFG / 4];
    ULONG force = dfll_regs[SW_DFLL_FORCE / 4];
    int idx;
    if (!(cfg & SW_DFLL_I2C_ENABLE)) return;
    if (force & 0x40u) idx = force & 63u;
    else if (dfll_regs[0] == 2) {
        int f = (dfll_regs[SW_DFLL_FREQ_REQ / 4] >> 16) & 4095;
        if (f & 2048) f -= 4096;
        idx = ((cfg >> 24) & 63) + f / 64;
        if (idx < (int)((cfg >> 8) & 63)) idx = (cfg >> 8) & 63;
        if (idx > (int)((cfg >> 16) & 63)) idx = (cfg >> 16) & 63;
    } else return;
    assert(idx >= 0 && idx < 33);
    pmic_regs[0x26] = (UCHAR)dfll_regs[SW_DFLL_LUT / 4 + idx];
    dfll_regs[SW_DFLL_I2C_STS / 4] = (ULONG)idx << 1;
}
static ULONG regread(ULONG *p)
{
    if (p == &dfll_regs[SW_DFLL_MON_DATA / 4])
        return (1u << 16) | (dfll_bad_monitor ? 1u : (dfll_regs[SW_DFLL_FREQ_REQ / 4] & 127u) * 2u);
    return *p;
}
#define READ_REGISTER_ULONG(p) regread(p)
static void regwrite(ULONG *p, ULONG v)
{
    assert(cpu_locked);
    if (order_len < sizeof(order_log)) order_log[order_len++] = 'C';
    *p = v;
    if (p == car_regs + 0xe0 / 4 && (v & (1u << 30))) *p |= 1u << 27;
    if (p == resets) { bank[0] |= v; memset(dfll_regs,0,sizeof(dfll_regs)); }
    if (p == resets + 1) bank[0] &= ~v;
    if (p == gates) bank[2] |= v;
    if (p == gates + 1) bank[2] &= ~v;
    dfll_settle();
}
#define WRITE_REGISTER_ULONG(p, v) regwrite((p), (v))
#define SWFAN_HAVE_DFLL 1
static ULONG SwFanDfllReadKhz(PSWFAN_DEVICE);
static NTSTATUS SwFanDfllStopLocked(PSWFAN_DEVICE);
static NTSTATUS SwFanDvfsUpdateLocked(PSWFAN_DEVICE, ULONG, BOOLEAN);
static VOID SwFanEmcCpuRateChanged(PSWFAN_DEVICE d, ULONG khz)
{
    assert(cpu_locked); /* callback only publishes a vote; no EMC/PMIC wait */
    d->Emc.CpuRateKhz=(LONG)khz;
}
static BOOLEAN eventWaitLive;
#define SWFAN_GPU_WAIT_LIVE(d,now) ((void)(d),(void)(now),eventWaitLive)
static ULONG reasons, acknowledgments, refreshes, thermalKicks;
static void SwFanKickThermal(PSWFAN_DEVICE d, BOOLEAN loadHint) { (void)loadHint; (void)d; ++thermalKicks; }
static void SwFanCheckGpuLiveness(PSWFAN_DEVICE d) { (void)d; }
static void SwFanQueueEmc(PSWFAN_DEVICE d) { (void)d; ++refreshes; }
static ULONG policySignals;
static void SwFanGpuEvtSignal(PSWFAN_DEVICE d, ULONG reason)
{ (void)d; assert(!pmic_locked); reasons |= reason; if (reason==TG_GPU_EVT_POLICY) ++policySignals; }
#define SwFanGpuEvtPost SwFanGpuEvtSignal
static void SwFanGpuEvtHud(PSWFAN_DEVICE d, BOOLEAN query) { (void)d; (void)query; }
#define SWFAN_GPU_ACK_NOTIFY(d) ((void)(d), ++acknowledgments)
#include "../src/t214/clock.h"
#include "../src/t214/dfll_windows.h"
#include "../src/t214/gpu_pmic.h"

static void wait_step(bool *flag)
{
    struct timespec until;
    assert(clock_gettime(CLOCK_REALTIME, &until) == 0);
    until.tv_sec += 5;
    while (!*flag) assert(pthread_cond_timedwait(&step_changed, &step_guard, &until) == 0);
}

static void *eco_thread(void *p)
{
    assert(SwCpuApply(p, FALSE) == STATUS_SUCCESS);
    return NULL;
}

static void *thermal_thread(void *p)
{
    temperature_thread = true;
    SwCpuTemperature(p, 40u, TRUE);
    return NULL;
}

static void test_concurrent_cpu_policy(PSWFAN_DEVICE d)
{
    pthread_t eco, thermal;
    assert(SwFanSetPowerMode(d, SwFanPowerModeDefaultFixed) == STATUS_SUCCESS);
    assert(d->CpuApplied && d->CpuOverclockEnabled);
    pause_cpu_down = true;
    down_waiting = temperature_waiting = allow_down = false;
    assert(pthread_create(&eco, NULL, eco_thread, d) == 0);
    pthread_mutex_lock(&step_guard);
    wait_step(&down_waiting);
    assert(pthread_create(&thermal, NULL, thermal_thread, d) == 0);
    wait_step(&temperature_waiting);
    /* Suspend is paused between F-down and V-down. The temperature callback must
     * not enter the CPU transaction until the complete voltage-down finishes. */
    assert(pthread_mutex_trylock(&cpu_guard) != 0);
    assert(SwCpuKhz(d) == d->BootCpuKhz);
    allow_down = true;
    pthread_cond_broadcast(&step_changed);
    pthread_mutex_unlock(&step_guard);
    assert(pthread_join(eco, NULL) == 0);
    assert(pthread_join(thermal, NULL) == 0);
    pause_cpu_down = false;
    assert(d->CpuApplied && d->CpuOverclockEnabled);
    assert(SwCpuKhz(d) == CPU_TARGET_KHZ && pmic_regs[CPU_M4_VOUT] == CPU_OC_VOUT);
}

static NTSTATUS send_gpu_pmic(PSWFAN_DEVICE d, struct tg_gpu_pmic_request *op)
{
    struct mock_request req = { op, sizeof(*op), op, sizeof(*op) };
    ULONG_PTR info = 0;
    NTSTATUS st = SwFanGpuDispatch(d, &req, &info);
    assert(!pmic_locked && !bl_locked);
    if (NT_SUCCESS(st)) assert(info == sizeof(*op));
    return st;
}

static void test_emc_gpu_vote(PSWFAN_DEVICE d)
{
    struct tg_gpu_pmic_request op;
    uint32_t word;
    assert(tg_emc_gpu_request(&d->EmcGpuVote, 740000u, false));
    word = d->EmcGpuVote.request;
    op = (struct tg_gpu_pmic_request){0,TG_GPU_PMIC_REPORT_EMC_ACK,1,word + 256u};
    assert(send_gpu_pmic(d,&op) == STATUS_INVALID_DEVICE_STATE);
    pmic_regs[0x06] = 0x55; pmic_regs[0x23] = 68;
    op.value = word;
    assert(send_gpu_pmic(d,&op) == STATUS_INVALID_DEVICE_STATE && !d->EmcGpuVote.guard_uv);
    /* The GPU already owns 'word'. Retrying after a busy wait must let its
     * delayed hardware ACK below complete, without changing the transaction. */
    assert(tg_emc_gpu_request(&d->EmcGpuVote, 740000u, false));
    pmic_regs[0x23] = 98; /* GPU owner has raised/calibrated to 740 mV */
    assert(send_gpu_pmic(d,&op) == STATUS_SUCCESS && d->EmcGpuVote.guard_uv == 740000u);
    op = (struct tg_gpu_pmic_request){0x33,0x23,1,68};
    assert(send_gpu_pmic(d,&op) == STATUS_INVALID_DEVICE_STATE && pmic_regs[0x23] == 98);
    op = (struct tg_gpu_pmic_request){0x33,0x06,1,0x54};
    assert(send_gpu_pmic(d,&op) == STATUS_INVALID_DEVICE_STATE && pmic_regs[0x06] == 0x55);
    assert(!tg_emc_gpu_request(&d->EmcGpuVote,590000u,false));
    assert(tg_emc_gpu_request(&d->EmcGpuVote,590000u,true));
    op = (struct tg_gpu_pmic_request){0x33,TG_GPU_PMIC_RELEASE_RAIL,1,0x5414};
    assert(send_gpu_pmic(d,&op) == STATUS_SUCCESS && d->EmcGpuVote.released);
    assert(pmic_regs[0x06] == 0x55 && pmic_regs[0x23] == 68);
    assert(d->EmcGpuVote.acknowledged == d->EmcGpuVote.request);
    assert(tg_emc_gpu_request(&d->EmcGpuVote,0,true));
    op.value = 0x556e; /* later adapter snapshot included an EMC rail vote */
    assert(send_gpu_pmic(d,&op) == STATUS_SUCCESS);
    assert(pmic_regs[0x06] == 0x54 && pmic_regs[0x23] == 20); /* first baseline retained */
    assert(tg_emc_gpu_request(&d->EmcGpuVote,760000u,false));
    SwFanPmicLock(d);
    assert(SwFanGpuApplyReleased(d) == STATUS_SUCCESS);
    SwFanPmicUnlock(d);
    assert(d->EmcGpuVote.guard_uv == 760000u && pmic_regs[0x23] == 102 && pmic_regs[0x06] == 0x55);
    op = (struct tg_gpu_pmic_request){0,TG_GPU_PMIC_CLAIM_RAIL,1,TG_GPU_EMC_VOTE_ABI};
    assert(send_gpu_pmic(d,&op) == STATUS_SUCCESS && !d->EmcGpuVote.released);
    fail_pmic_write = true;
    op = (struct tg_gpu_pmic_request){0x33,TG_GPU_PMIC_RELEASE_RAIL,1,0x5414};
    assert(!NT_SUCCESS(send_gpu_pmic(d,&op)) && !d->EmcGpuVote.released);
    assert(d->EmcGpuVote.guard_uv == 760000u);
    fail_pmic_write = false;
    assert(send_gpu_pmic(d,&op) == STATUS_SUCCESS && d->EmcGpuVote.released);
    assert(tg_emc_gpu_request(&d->EmcGpuVote,0,true));
    word = d->EmcGpuVote.request;
    op = (struct tg_gpu_pmic_request){0,TG_GPU_PMIC_REPORT_EMC_FAILURE,1,word};
    assert(send_gpu_pmic(d,&op) == STATUS_SUCCESS && d->EmcGpuVote.failed == word);
    assert(acknowledgments == 2 && (reasons & TG_GPU_EVT_RAIL));
    op = (struct tg_gpu_pmic_request){0,TG_GPU_PMIC_QUERY_EMC_VOTE,0,0};
    assert(send_gpu_pmic(d,&op) == STATUS_SUCCESS && op.value == d->EmcGpuVote.acknowledged && op.value != word);
    op = (struct tg_gpu_pmic_request){0,TG_GPU_PMIC_REPORT_EMC_ACK,1,word};
    assert(send_gpu_pmic(d,&op) == STATUS_INVALID_DEVICE_STATE);
    op = (struct tg_gpu_pmic_request){0x33,TG_GPU_PMIC_RELEASE_RAIL,1,0x5414};
    assert(send_gpu_pmic(d,&op) == STATUS_SUCCESS && pmic_regs[0x06] == 0x54 && pmic_regs[0x23] == 20);

    /* V7-01 + A05 SwitchFan claim_token & cross-reload handoff verification:
     * (1) Tokenized CLAIM_RAIL returns ACK | tok2 and sets claimed=true;
     * (2) Handoff REPORT_GPU_STATUS records & revokes (1->0) isolation across KMD reload;
     * (3) Newer CLAIM_RAIL advances claim_token to tok3 and rejects stale tok2 RELEASE_RAIL
     *     with STATUS_INVALID_DEVICE_STATE BEFORE touching PMIC registers! */
    op = (struct tg_gpu_pmic_request){2u,TG_GPU_PMIC_CLAIM_RAIL,1,TG_GPU_EMC_VOTE_ABI};
    assert(send_gpu_pmic(d,&op) == STATUS_SUCCESS && d->EmcGpuVote.claimed && !d->EmcGpuVote.released);
    uint32_t tok2 = op.address & 0xffffu;
    assert((op.address & TG_GPU_RAIL_STATE_ACK) && tok2 >= 2u && d->EmcGpuVote.claim_token == tok2);
    op = (struct tg_gpu_pmic_request){TG_GPU_RAIL_HANDOFF_MAGIC | 0x33u, TG_GPU_PMIC_REPORT_GPU_STATUS, 1,
        (tok2 << 16) | TG_GPU_RAIL_STATE_HANDOFF | TG_GPU_RAIL_STATE_ISOLATED};
    assert(send_gpu_pmic(d,&op) == STATUS_SUCCESS);
    op = (struct tg_gpu_pmic_request){TG_GPU_RAIL_QUERY_MAGIC, TG_GPU_PMIC_QUERY_ADDRESS, 0, 0};
    assert(send_gpu_pmic(d,&op) == STATUS_SUCCESS && op.value == 0x33u &&
           op.address == (TG_GPU_RAIL_STATE_ACK | TG_GPU_RAIL_STATE_CLAIMED |
                          TG_GPU_RAIL_STATE_HANDOFF | TG_GPU_RAIL_STATE_ISOLATED) &&
           (op.write & 0xffffu) == tok2);
    /* Sticky 1->0 revocation updates handoff_isolated to 0 immediately: */
    op = (struct tg_gpu_pmic_request){TG_GPU_RAIL_HANDOFF_MAGIC | 0x33u, TG_GPU_PMIC_REPORT_GPU_STATUS, 1,
        (tok2 << 16) | TG_GPU_RAIL_STATE_HANDOFF};
    assert(send_gpu_pmic(d,&op) == STATUS_SUCCESS);
    op = (struct tg_gpu_pmic_request){TG_GPU_RAIL_QUERY_MAGIC, TG_GPU_PMIC_QUERY_ADDRESS, 0, 0};
    assert(send_gpu_pmic(d,&op) == STATUS_SUCCESS &&
           !(op.address & TG_GPU_RAIL_STATE_ISOLATED) && (op.address & TG_GPU_RAIL_STATE_HANDOFF));
    /* New generation CLAIM_RAIL advances token and rejects stale tok2 RELEASE_RAIL: */
    op = (struct tg_gpu_pmic_request){tok2 + 1u, TG_GPU_PMIC_CLAIM_RAIL, 1, TG_GPU_EMC_VOTE_ABI};
    assert(send_gpu_pmic(d,&op) == STATUS_SUCCESS);
    uint32_t tok3 = op.address & 0xffffu;
    assert(tok3 > tok2 && d->EmcGpuVote.claimed && !d->EmcGpuVote.handoff_active);
    pmic_regs[0x23] = 110; pmic_regs[0x06] = 0x55;
    op = (struct tg_gpu_pmic_request){0x33, TG_GPU_PMIC_RELEASE_RAIL, 1, (tok2 << 16) | 0x5414u};
    assert(send_gpu_pmic(d,&op) == STATUS_INVALID_DEVICE_STATE &&
           d->EmcGpuVote.claimed && pmic_regs[0x06] == 0x55 && pmic_regs[0x23] == 110);
    /* Matching tok3 RELEASE_RAIL succeeds and clears claimed & claim_token: */
    op = (struct tg_gpu_pmic_request){0x33, TG_GPU_PMIC_RELEASE_RAIL, 1, (tok3 << 16) | 0x5414u};
    assert(send_gpu_pmic(d,&op) == STATUS_SUCCESS && !d->EmcGpuVote.claimed &&
           d->EmcGpuVote.released && d->EmcGpuVote.claim_token == 0u &&
           pmic_regs[0x06] == 0x54 && pmic_regs[0x23] == 20);
}

int main(void)
{
    SWFAN_DEVICE d = {0};
    SWFAN_POWER_STATUS st = {0};
    struct tg_gpu_pmic_request op;
    unsigned locks_before;

    memset(pmic_regs, 0, sizeof(pmic_regs));
    memset(car_regs, 0, sizeof(car_regs));
    pmic_regs[0x06] = 0x54; /* M3 DDR + M4 CPU enabled, M1 GPU initially off */
    pmic_regs[0x23] = 20;   /* pre-acquisition cold M1 code (<68 while off) */
    pmic_regs[0x26] = 110;  /* 800 mV boot CPU M4 */
    car_regs[0x20 / 4] = 0x20008888u;
    car_regs[0xe0 / 4] = (1u << 30) | (1u << 27) | (2u << 20) | (156u << 8) | 2u; /* 998.4 MHz */
    car_regs[0xa0 / 4] = (1u<<30) | (1u<<27); /* fixed PLLP: software M/N unused */

    d.Dfll.Map[SwDfllMmio] = (UCHAR *)dfll_regs;
    d.Dfll.Map[SwDfllSources] = (UCHAR *)sources;
    d.Dfll.Map[SwDfllReset] = (UCHAR *)&reset_dvco;
    d.Dfll.Map[SwDfllBankStatus] = (UCHAR *)bank;
    d.Dfll.Map[SwDfllBankReset] = (UCHAR *)resets;
    d.Dfll.Map[SwDfllBankEnable] = (UCHAR *)gates;
    d.Dfll.Map[SwDfllI2cSource] = (UCHAR *)&i2c_source;
    i2c_source = 6u << 29; /* Windows CLK_M, integer divider 1 */
    d.Dfll.Handoff = (LITE_DFLL_HANDOFF){LITE_DFLL_HANDOFF_MAGIC, LITE_DFLL_HANDOFF_VERSION,
        sizeof(LITE_DFLL_HANDOFF), 0x2120, 0x83, 1630, 0, 0x33, 19200};
    d.PowerMode = SwFanPowerModeDefaultFixed;
    d.IsLite = TRUE;
    d.BacklightReady = TRUE;
    d.DisplayState = 1;
    d.Car = (UCHAR *)car_regs;
    d.Pwm = (UCHAR *)&car_regs[60];
    d.PmicLock = (WDFWAITLOCK)1;
    d.BacklightLock = (WDFWAITLOCK)2;
    d.Config.CpuKhz = LITE_CPU_KHZ;
    d.Config.RamActualKhz = 1600000u;
    d.Config.Status = LitePerfReady;
    d.Config.PmicAddress = 0x33;
    d.ConnectionCount = 3;
    d.TempValid = TRUE;
    d.LastTemp = 41;
    d.TempSampleTime = interrupt_time;
    d.Duty = 51;
    d.CpuOverclockEnabled = TRUE;
    d.BaseCpuOverclockEnabled = TRUE;
    d.GpuDvfsPolicy = (LONG)TG_GPU_DVFS_POLICY_PACK(0, 460800u, 460800u, 0);

    SwCpuPrepare(&d);
    assert(d.CpuConfigured && d.BootCpuKhz == 998400u && !pmic_locked);
    SwCpuTemperature(&d, 41, TRUE);
    assert(d.CpuApplied && SwCpuKhz(&d) == 1497600u && pmic_regs[0x26] == 174);

    /* A firmware boot value must not masquerade as a fresh runtime EMC rate. */
    SwFanGetPowerStatus(&d, &st);
    assert(st.RamActualKhz == 0);
    d.Emc.SampleTime = interrupt_time;
    d.Emc.Active = TRUE;
    d.Emc.Published.Flags = SWFAN_EMC_RATE_VALID;
    d.Emc.Published.ActualKhz = 2133000u;
    SwFanGetPowerStatus(&d, &st);
    assert(st.RamActualKhz == 2133000u);
    interrupt_time += 60000001u;
    SwFanGetPowerStatus(&d, &st);
    assert(st.RamActualKhz == 2133000u && refreshes == 1);
    op = (struct tg_gpu_pmic_request){0,TG_GPU_PMIC_QUERY_EMC_KHZ,0,0};
    assert(send_gpu_pmic(&d,&op)==STATUS_SUCCESS && op.value==2133000u && refreshes==1);
    d.Emc.ResumeTime = interrupt_time;
    assert(send_gpu_pmic(&d,&op)==STATUS_DEVICE_NOT_READY);
    d.Emc.ResumeTime = 0;
    d.Emc.Published.Flags |= SWFAN_EMC_TRANSITION_FAULT;
    SwFanGetPowerStatus(&d, &st); assert(st.RamActualKhz == 0);
    d.Emc.Published.Flags = SWFAN_EMC_RATE_VALID;
    interrupt_time = 10000000;
    d.Emc.SampleTime = 0;

    /* 1. UserMode callers are blocked from TG_GPU_IOCTL_PMIC. */
    assert(!SwFanGpuConsumerLive(&d, interrupt_time, 30000000));
    requestor_mode = UserMode;
    op = (struct tg_gpu_pmic_request){ 0, TG_GPU_PMIC_QUERY_ADDRESS, 0, 0 };
    assert(send_gpu_pmic(&d, &op) == STATUS_ACCESS_DENIED);
    requestor_mode = KernelMode;

    /* 2. M1 enable requires valid M1_VOUT >= 590 mV (code >= 68); RMW preserves 0x54. */
    op = (struct tg_gpu_pmic_request){ 0x33, 0x06, 1, 1 };
    assert(send_gpu_pmic(&d, &op) == STATUS_INVALID_DEVICE_STATE);
    op = (struct tg_gpu_pmic_request){ 0x33, 0x23, 1, 110 }; /* 800 mV while off */
    assert(send_gpu_pmic(&d, &op) == STATUS_SUCCESS && pmic_regs[0x23] == 110);
    op = (struct tg_gpu_pmic_request){ 0x33, 0x06, 1, 1 };
    assert(send_gpu_pmic(&d, &op) == STATUS_SUCCESS && pmic_regs[0x06] == 0x55);

    /* 3. Live M1 bounds: 68..160 (590..1050 mV) allowed; <68 rejected while M1 on! */
    locks_before = pmic_lock_acquires;
    op = (struct tg_gpu_pmic_request){ 0x33, 0x23, 1, 68 };
    assert(send_gpu_pmic(&d, &op) == STATUS_SUCCESS && pmic_regs[0x23] == 68);
    assert(pmic_lock_acquires == locks_before + 1);
    op = (struct tg_gpu_pmic_request){ 0x33, 0x23, 1, 67 };
    assert(send_gpu_pmic(&d, &op) == STATUS_INVALID_PARAMETER && pmic_regs[0x23] == 68);
    op = (struct tg_gpu_pmic_request){ 0x33, 0x23, 1, 161 };
    assert(send_gpu_pmic(&d, &op) == STATUS_INVALID_PARAMETER && pmic_regs[0x23] == 68);
    /* CPU M4 (0x26) is read-only on GPU bridge; DDR M3 is completely rejected. */
    op = (struct tg_gpu_pmic_request){ 0x33, 0x26, 1, 110 };
    assert(send_gpu_pmic(&d, &op) == STATUS_INVALID_PARAMETER);
    op = (struct tg_gpu_pmic_request){ 0x33, 0x25, 0, 0 };
    assert(send_gpu_pmic(&d, &op) == STATUS_INVALID_PARAMETER);

    /* Disabling M1 allows restoring cold pre-acquisition voltage (<68), preserving 0x54! */
    op = (struct tg_gpu_pmic_request){ 0x33, 0x06, 1, 0 };
    assert(send_gpu_pmic(&d, &op) == STATUS_SUCCESS && pmic_regs[0x06] == 0x54);
    op = (struct tg_gpu_pmic_request){ 0x33, 0x23, 1, 20 };
    assert(send_gpu_pmic(&d, &op) == STATUS_SUCCESS && pmic_regs[0x23] == 20);
    /* Re-enable at 800 mV for runtime tests. */
    op = (struct tg_gpu_pmic_request){ 0x33, 0x23, 1, 110 };
    assert(send_gpu_pmic(&d, &op) == STATUS_SUCCESS);
    op = (struct tg_gpu_pmic_request){ 0x33, 0x06, 1, 1 };
    assert(send_gpu_pmic(&d, &op) == STATUS_SUCCESS);

    /* Profiles follow the captured nvpmodel requests, and use the DFLL
     * adapter/core, not the legacy two PLLX steps. */
    SwFanGetPowerStatus(&d, &st);
    assert(st.PowerMode == 7 && st.CpuActualKhz == 1497600u);
    assert(SwFanSetPowerMode(&d, SwFanPowerModeHandheld) == STATUS_NOT_SUPPORTED);
    op = (struct tg_gpu_pmic_request){0,TG_GPU_PMIC_QUERY_DVFS_POLICY,0,0};
    assert(send_gpu_pmic(&d,&op) == STATUS_SUCCESS);
    assert(SwFanSetPowerMode(&d, SwFanPowerModeHandheld) == STATUS_NOT_SUPPORTED);
    op=(struct tg_gpu_pmic_request){0,TG_GPU_PMIC_REPORT_GPU_KHZ,1,460800};
    assert(send_gpu_pmic(&d,&op)==STATUS_SUCCESS && !d.GpuSampleTime);
    op=(struct tg_gpu_pmic_request){0,TG_GPU_PMIC_REPORT_ABI,1,TG_GPU_LIVE_COUNTER_ABI};
    assert(send_gpu_pmic(&d,&op)==STATUS_SUCCESS);
    assert(SwFanDfllAvailable(&d));
    assert(LiteDfllClockMKhz(5u << 28, 1u << 2) == 19200u);
    assert(LiteDfllClockMKhz(4u << 28, 1u << 2) == 0u);
    /* Captured WinX idle handoff: gate on, module out of reset, DVCO in
     * reset, CTRL disabled, but the I2C master-enable bit is retained. */
    bank[0] = 0x110037ffu; bank[2] = 0x482880fcu; reset_dvco = 1u;
    dfll_regs[SW_DFLL_OUTPUT_CFG / 4] = 0x50200000u;
    dfll_regs[SW_DFLL_FORCE / 4] = 0x40u;
    assert(SwFanSetPowerMode(&d, 1) == STATUS_DEVICE_NOT_READY);
    assert(dfll_regs[SW_DFLL_OUTPUT_CFG / 4] == 0x50200000u);
    dfll_regs[SW_DFLL_FORCE / 4] = 0u;
    dfll_regs[SW_DFLL_CTRL / 4] = 2u;
    assert(SwFanSetPowerMode(&d, 1) == STATUS_DEVICE_NOT_READY);
    dfll_regs[SW_DFLL_CTRL / 4] = 0u;
    dfll_regs[SW_DFLL_I2C_STS / 4] = 1u;
    assert(SwFanSetPowerMode(&d, 1) == STATUS_DEVICE_NOT_READY);
    assert(!d.Dfll.ClocksOwned && reset_dvco == 1u && bank[0] == 0x110037ffu);
    assert(SwCpuKhz(&d) == 1497600u && pmic_regs[0x26] == 174u);
    dfll_regs[SW_DFLL_I2C_STS / 4] = 0u;
    dfll_regs[SW_DFLL_OUTPUT_CFG / 4] = 0x50200000u;
    assert(SwFanSetPowerMode(&d, 1) == STATUS_SUCCESS);
    assert(dfll_regs[SW_DFLL_I2C_DIV / 4] == 0x00050001u);
    assert(i2c_source == (6u << 29)); /* shared I2C5 parent was not changed */
    assert(SwFanSetPowerMode(&d, 7) == STATUS_SUCCESS);
    car_regs[0xa0 / 4] = (1u<<30) | (1u<<28) | (1u<<27) | (1u<<20) | (85u<<8) | 8u;
    /* Software override still uses the OUT0 VCO despite DIVP=1. */
    i2c_source = 4; /* Linux PLLP_OUT0 / 5 = 81.6 MHz */
    assert(SwFanSetPowerMode(&d, 1) == STATUS_SUCCESS);
    assert(dfll_regs[SW_DFLL_I2C_DIV / 4] == 0x00190001u);
    assert(SwFanSetPowerMode(&d, 7) == STATUS_SUCCESS);
    i2c_source = 6u << 29;

    for (ULONG mode=0; mode < SwNvpCount; ++mode) {
        assert(SwFanSetPowerMode(&d,mode) == STATUS_SUCCESS);
        SwFanGetPowerStatus(&d,&st);
        assert(st.PowerMode == mode && st.CpuDfllActive && !d.CpuApplied);
        assert(st.CpuRequestedMaxKhz == sw_nvpmodel_profiles[mode].cpu_max_khz);
        assert(st.CpuActualKhz == (sw_nvpmodel_profiles[mode].cpu_overclock ? 2397000u : mode==1 ? 1581000u : 1963500u));
        assert(st.GpuPolicyMaxKhz == (mode==1 ? 537600u : mode==3 || mode==4 || mode==6 ? 1228800u : 844800u));
        assert(st.GpuPolicyMinKhz == (mode>=5 ? 460800u : 76800u));
        assert(st.Flags & SWFAN_POWER_FLAG_MODE_MAX_SUPPORTED);
        assert(!(st.Flags & SWFAN_POWER_FLAG_MODE_MAX_REQUESTED));

        /* Only a current, explicit profile can be pinned. No fake load. */
        d.TempSampleTime = interrupt_time;
        assert(SwFanApplyMode(&d,mode,(mode+1)%SwNvpCount,TRUE)==STATUS_DEVICE_NOT_READY);
        assert(SwFanApplyMode(&d,mode,mode,TRUE)==STATUS_SUCCESS);
        SwFanGetPowerStatus(&d,&st);
        assert((st.Flags & SWFAN_POWER_FLAG_MODE_MAX_REQUESTED) &&
               (st.Flags & SWFAN_POWER_FLAG_MODE_MAX_ACTIVE));
        assert(st.CpuPolicyMinKhz==st.CpuPolicyMaxKhz);
        assert(st.GpuPolicyMinKhz==st.GpuPolicyMaxKhz);
        ULONG load=d.Dfll.LoadPermille;
        ULONGLONG time=d.Dfll.LoadTime;
        SwFanCpuLock(&d);
        d.Dfll.LoadTime=interrupt_time;
        d.Dfll.LoadPermille=0;
        assert(SwFanDfllChooseRate(&d)==st.CpuPolicyMaxKhz);
        d.LastTemp=75;
        SwFanModeMaxSampleLocked(&d);
        assert(!d.ModeMaxActive && d.ModeMaxRequested);
        assert(TG_GPU_DVFS_POLICY_MIN_KHZ(d.GpuDvfsPolicy)==(mode>=5 ? 460800u : 76800u));
        d.LastTemp=71;
        SwFanModeMaxSampleLocked(&d);
        assert(!SwFanModeMaxReadyLocked(&d));
        d.LastTemp=70;
        SwFanModeMaxSampleLocked(&d);
        assert(SwFanModeMaxReadyLocked(&d));
        d.DisplayState=0;
        assert(!SwFanModeMaxReadyLocked(&d));
        d.DisplayState=1;
        d.LastTemp=41;
        d.Dfll.LoadTime=time;
        d.Dfll.LoadPermille=load;
        SwFanCpuUnlock(&d);
        assert(SwFanApplyMode(&d,mode,mode,FALSE)==STATUS_SUCCESS);
        assert(!d.ModeMaxActive && !d.ModeMaxRequested);
    }
    assert(SwFanSetPowerMode(&d,7) == STATUS_SUCCESS);
    assert(!d.Dfll.Control.active && SwCpuKhz(&d)==1497600u && pmic_regs[0x26]==174);
    assert(!d.Dfll.ClocksOwned && bank[2] == 0x482880fcu &&
           bank[0] == 0x110037ffu && reset_dvco == 1u);

    /* A missing/unknown handoff cannot silently turn on the new clock path. */
    d.Dfll.Handoff.CpuSpeedo=0;
    assert(SwFanSetPowerMode(&d,0)==STATUS_NOT_SUPPORTED && d.PowerMode==7);
    d.Dfll.Handoff.CpuSpeedo=1630;
    /* A monitor failure recovers to boot PLLX, latches the policy failure,
     * and a later temperature poll cannot automatically re-enter DFLL. */
    dfll_bad_monitor=true;
    assert(SwFanSetPowerMode(&d,0)==STATUS_DEVICE_HARDWARE_ERROR);
    assert(d.Dfll.FaultLatched && SwCpuKhz(&d)==d.BootCpuKhz && d.PowerMode==7);
    dfll_bad_monitor=false;
    SwCpuTemperature(&d,40,TRUE);
    assert(!d.Dfll.Control.active && SwCpuKhz(&d)==d.BootCpuKhz);
    assert(SwFanSetPowerMode(&d,7)==STATUS_SUCCESS && !d.Dfll.FaultLatched);
    test_concurrent_cpu_policy(&d);

    op=(struct tg_gpu_pmic_request){0,TG_GPU_PMIC_REPORT_GPU_KHZ,1,844800};
    assert(send_gpu_pmic(&d,&op)==STATUS_SUCCESS);
    SwFanGetPowerStatus(&d,&st);
    assert(st.GpuReportedKhz==844800 && st.GpuSampleAgeMs==0);
    ULONGLONG savedTime=interrupt_time;
    interrupt_time+=70000000;
    SwFanGetPowerStatus(&d,&st);
    assert(st.GpuSampleAgeMs==7000 && !(st.Flags&SWFAN_POWER_FLAG_EVENT_GPU_SAMPLE));
    eventWaitLive=true; SwFanGetPowerStatus(&d,&st);
    assert(st.GpuSampleAgeMs==0 && (st.Flags&SWFAN_POWER_FLAG_EVENT_GPU_SAMPLE));
    assert(d.GpuSampleTime==savedTime);
    eventWaitLive=false; interrupt_time=savedTime;
    SwFanCpuLock(&d);
    (void)SwFanPublishGpuPolicy(&d,0,460800,460800);
    ULONG priorPolicy=policySignals, priorSeq=d.PolicySeq;
    assert(!SwFanPublishGpuPolicy(&d,0,460800,460800));
    assert(policySignals==priorPolicy && d.PolicySeq==priorSeq);
    SwFanCpuUnlock(&d);
    test_emc_gpu_vote(&d);

    /* D0Entry / wake window (TempValid=FALSE): QUERY_TEMP and M1 enable sample
     * TMP451 on demand under SensorLock -> CpuLock before PmicLock. */
    d.Sensor = (void *)2;
    d.SensorLock = (WDFWAITLOCK)3;
    d.TempValid = FALSE;
    d.LastTemp = 0;
    sensor_remote = 44;
    sensor_local = 37;
    sensor_reads = 0;
    op = (struct tg_gpu_pmic_request){ 0, TG_GPU_PMIC_QUERY_TEMP, 0, 0 };
    assert(send_gpu_pmic(&d, &op) == STATUS_SUCCESS && op.value == 44 && d.TempValid && d.LastTemp == 44 && sensor_reads == 2);

    /* On-demand sensor failure propagates its true NTSTATUS (e.g. STATUS_IO_TIMEOUT)
     * instead of masking it as STATUS_DEVICE_NOT_READY. */
    d.TempValid = FALSE;
    fail_sensor_read = true;
    op = (struct tg_gpu_pmic_request){ 0, TG_GPU_PMIC_QUERY_TEMP, 0, 0 };
    assert(send_gpu_pmic(&d, &op) == STATUS_IO_TIMEOUT && !d.TempValid);
    op = (struct tg_gpu_pmic_request){ 0x33, 0x06, 1, 1 };
    assert(send_gpu_pmic(&d, &op) == STATUS_IO_TIMEOUT && !pmic_locked && !sensor_locked && !cpu_locked);
    fail_sensor_read = false;

    /* Stale cached temperature (> 5 s old) triggers a fresh on-demand sample. */
    d.TempValid = TRUE;
    d.LastTemp = 40;
    d.TempSampleTime = interrupt_time;
    interrupt_time += SWFAN_TEMP_MAX_AGE_100NS + 10000ULL;
    sensor_remote = 47;
    sensor_reads = 0;
    op = (struct tg_gpu_pmic_request){ 0, TG_GPU_PMIC_QUERY_TEMP, 0, 0 };
    assert(send_gpu_pmic(&d, &op) == STATUS_SUCCESS && op.value == 47 && sensor_reads == 2);

    /* On-demand over-temperature (>=80 C) populates TempValid but blocks M1 enable. */
    d.TempValid = FALSE;
    sensor_remote = 82;
    op = (struct tg_gpu_pmic_request){ 0x33, 0x06, 1, 1 };
    assert(send_gpu_pmic(&d, &op) == STATUS_DEVICE_NOT_READY && d.TempValid && d.LastTemp == 82 && !cpu_locked);

    /* M2 regression: a newer 85 C sample published under SensorLock->CpuLock
     * must NEVER be overwritten back to 42 C by a delayed SwCpuTemperature call! */
    d.TempValid = FALSE;
    sensor_remote = 85;
    sensor_local = 45;
    op = (struct tg_gpu_pmic_request){ 0, TG_GPU_PMIC_QUERY_TEMP, 0, 0 };
    assert(send_gpu_pmic(&d, &op) == STATUS_SUCCESS && op.value == 85 && d.TempSeq > 0);
    SwCpuTemperature(&d, 42, TRUE);
    assert(d.LastTemp == 85 && d.TempValid);
    op = (struct tg_gpu_pmic_request){ 0, TG_GPU_PMIC_QUERY_TEMP, 0, 0 };
    assert(send_gpu_pmic(&d, &op) == STATUS_SUCCESS && op.value == 85);
    op = (struct tg_gpu_pmic_request){ 0x33, 0x06, 1, 1 };
    assert(send_gpu_pmic(&d, &op) == STATUS_DEVICE_NOT_READY && !cpu_locked && !pmic_locked);

    /* Zero timestamp with TempValid=TRUE is treated as unsampled (triggers fresh read). */
    d.TempValid = TRUE;
    d.LastTemp = 40;
    d.TempSampleTime = 0;
    sensor_remote = 46;
    sensor_reads = 0;
    op = (struct tg_gpu_pmic_request){ 0, TG_GPU_PMIC_QUERY_TEMP, 0, 0 };
    assert(send_gpu_pmic(&d, &op) == STATUS_SUCCESS && op.value == 46 && sensor_reads == 2 && d.TempSampleTime != 0);

    /* Cool on-demand sample allows M1 enable immediately after D0Entry. */
    d.TempValid = FALSE;
    sensor_remote = 43;
    sensor_local = 37;
    pmic_regs[0x23] = 110;
    pmic_regs[0x06] = 0x54;
    op = (struct tg_gpu_pmic_request){ 0x33, 0x06, 1, 1 };
    assert(send_gpu_pmic(&d, &op) == STATUS_SUCCESS && pmic_regs[0x06] == 0x55 && d.TempValid && d.LastTemp == 43 && !cpu_locked);

    /* A03 / T9 regression: sample age 4.99 s at dual-lock entry + 20 ms consumed
     * across M1_VOUT/ENABLE pre-reads reaches 5.01 s -> must reject M1 enable! */
    pmic_regs[0x06] = 0x54;
    d.TempValid = TRUE;
    d.LastTemp = 45;
    d.TempSampleTime = interrupt_time;
    interrupt_time += SWFAN_TEMP_MAX_AGE_100NS - 100000ULL; /* 4.99 s old */
    advance_on_pmic_read = 100000ULL; /* +10 ms per pre-read => +20 ms => 5.01 s */
    op = (struct tg_gpu_pmic_request){ 0x33, 0x06, 1, 1 };
    assert(send_gpu_pmic(&d, &op) == STATUS_DEVICE_NOT_READY && pmic_regs[0x06] == 0x54 && !cpu_locked && !pmic_locked);
    advance_on_pmic_read = 0;

    /* Unsupported / invalid inputs rejected cleanly. */
    assert(SwFanSetPowerMode(&d, 8) == STATUS_INVALID_PARAMETER);
    d.IsLite = FALSE;
    assert(SwFanSetPowerMode(&d, 0) == STATUS_NOT_SUPPORTED);

    puts("PASS: SwitchFan PmicLock serialization, M1 Vmin/Vmax bounds and Switchroot 0..6 modes, DFLL ownership and recovery (MMIO model)");
    return 0;
}
