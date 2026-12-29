/* SPDX-License-Identifier: MIT
 * clang -std=c11 -Wall -Wextra -Werror tests/power_restore.c -o power_restore
 * Host-only. The tray owns the restore logic, this file supplies its I/O.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "../../../drivers/SwitchFan/src/power_ioctl.h"

typedef unsigned int UINT;
typedef uint32_t DWORD;
typedef uint64_t ULONGLONG;
typedef int BOOL;
typedef const wchar_t *LPCWSTR;
enum { FALSE, TRUE };
enum {
    ERROR_SUCCESS = 0, ERROR_FILE_NOT_FOUND = 2, ERROR_ACCESS_DENIED = 5,
    ERROR_INVALID_DATA = 13, ERROR_NOT_READY = 21, ERROR_GEN_FAILURE = 31,
    ERROR_NOT_SUPPORTED = 50, ERROR_INVALID_PARAMETER = 87, ERROR_BUSY = 170,
    ERROR_DEVICE_HARDWARE_ERROR = 483, ERROR_DEVICE_NOT_CONNECTED = 1167,
    ERROR_RETRY = 1237, ERROR_TIMEOUT = 1460
};

#define REG_SETTINGS_KEY L"Test"
#define REG_POWER_MODE_VALUE L"LastPowerMode"
#define FAULT 0xc0000483u
#define FIXED SwFanPowerModeDefaultFixed
#define HAND SwFanPowerModeHandheld
#define OC SwFanPowerModeOcCpu
#define SUPPORT SWFAN_POWER_FLAG_MODE_MAX_SUPPORTED
#define REQUEST SWFAN_POWER_FLAG_MODE_MAX_REQUESTED
#define ACTIVE SWFAN_POWER_FLAG_MODE_MAX_ACTIVE
#define LIVE SWFAN_POWER_FLAG_LIVE_GPU_COUNTER
#define OFF SWFAN_POWER_FLAG_SCREEN_OFF

static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { \
    fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #x); exit(1); \
} } while (0)

static struct {
    BOOL HavePower;
    DWORD PowerError;
    SWFAN_POWER_STATUS Power;
} g_app;
static BOOL g_startupProfilePending;
static DWORD ReadRegDword(LPCWSTR, LPCWSTR, DWORD);
static DWORD WriteRegDword(LPCWSTR, LPCWSTR, DWORD);
static BOOL SendDeviceIoctl(LPCWSTR, DWORD, const void *, DWORD, void *, DWORD, DWORD *);
static void RefreshDriverStatuses(void);
static BOOL HasFreshGpu(const SWFAN_POWER_STATUS *p)
{
    return p->Version == SWFAN_POWER_STATUS_VERSION && p->GpuReportedKhz &&
           p->GpuSampleAgeMs <= 2000 && (p->Flags & LIVE);
}
#include "../power_restore.h"

struct call { DWORD code; UINT expected, mode, enabled; };
static struct {
    SWFAN_POWER_STATUS driver;
    struct call calls[16];
    unsigned sends, writes, fail_write, fail_send;
    DWORD profile, lock, send_error, read_error;
    void (*after_set)(void);
} sim;

static DWORD *reg(LPCWSTR path, LPCWSTR name)
{
    CHECK(!wcscmp(path, REG_SETTINGS_KEY));
    if (!wcscmp(name, REG_POWER_MODE_VALUE)) return &sim.profile;
    CHECK(!wcscmp(name, REG_LOCKED_MODE_VALUE));
    return &sim.lock;
}
static DWORD ReadRegDword(LPCWSTR path, LPCWSTR name, DWORD fallback)
{
    DWORD value = *reg(path, name);
    return value == UINT32_MAX ? fallback : value;
}
static DWORD WriteRegDword(LPCWSTR path, LPCWSTR name, DWORD value)
{
    DWORD *target = reg(path, name);
    if (++sim.writes == sim.fail_write) return ERROR_ACCESS_DENIED;
    *target = value;
    return ERROR_SUCCESS;
}
static void RefreshDriverStatuses(void)
{
    g_app.PowerError = sim.read_error;
    g_app.HavePower = !sim.read_error && sim.driver.Version == SWFAN_POWER_STATUS_VERSION;
    if (g_app.HavePower) g_app.Power = sim.driver;
}

/* Keep driver state separate from the cached tray snapshot. In particular,
 * a second client can switch profile after refresh but before ExpectedMode. */
static BOOL SendDeviceIoctl(LPCWSTR path, DWORD code, const void *in, DWORD size,
                            void *out, DWORD out_size, DWORD *error)
{
    CHECK(!wcscmp(path, L"\\\\.\\SwitchBacklight") && in && !out && !out_size && error);
    CHECK(sim.sends < sizeof(sim.calls) / sizeof(sim.calls[0]));
    struct call *call = &sim.calls[sim.sends++];
    call->code = code;
    if (code == IOCTL_SWFAN_SET_POWER_MODE) {
        const SWFAN_POWER_REQUEST *r = in;
        CHECK(size == 8 && r->Version == 2 && r->Mode <= FIXED);
        call->mode = r->Mode;
    } else {
        const SWFAN_MODE_MAX_REQUEST *r = in;
        CHECK(code == IOCTL_SWFAN_SET_MODE_MAX && size == 16 && r->Version == 2);
        CHECK(r->ExpectedMode < FIXED && r->Mode < FIXED && r->Enabled <= 1);
        call->mode = r->Mode;
        call->expected = r->ExpectedMode;
        call->enabled = r->Enabled;
        if (sim.driver.PowerMode != call->expected) {
            *error = ERROR_NOT_READY;
            return FALSE;
        }
    }
    if (sim.sends == sim.fail_send) {
        *error = sim.send_error;
        return FALSE;
    }
    CHECK(!sim.driver.CpuLastError || call->mode == FIXED);
    sim.driver.PowerMode = call->mode;
    sim.driver.CpuDfllActive = call->mode != FIXED && !(sim.driver.Flags & OFF);
    sim.driver.Flags &= ~(REQUEST | ACTIVE);
    if (call->mode == FIXED) sim.driver.CpuLastError = 0;
    if (call->enabled) {
        sim.driver.Flags |= REQUEST;
        if (sim.driver.TempC < 75) sim.driver.Flags |= ACTIVE;
    }
    if (sim.after_set) {
        void (*hook)(void) = sim.after_set;
        sim.after_set = NULL;
        hook();
    }
    *error = ERROR_SUCCESS;
    return TRUE;
}

static void fresh(UINT mode)
{
    memset(&sim, 0, sizeof(sim));
    sim.profile = sim.lock = OC;
    sim.driver.Version = SWFAN_POWER_STATUS_VERSION;
    sim.driver.PowerMode = mode;
    sim.driver.CpuDfllActive = mode != FIXED;
    sim.driver.IsLite = sim.driver.CpuConfigured = sim.driver.CpuDfllAvailable = TRUE;
    sim.driver.Flags = SUPPORT | LIVE;
    sim.driver.TempValid = TRUE;
    sim.driver.TempC = 45;
    sim.driver.GpuReportedKhz = 460800;
    g_startupProfilePending = TRUE;
    g_nextRestore = g_restoreFailures = 0;
    RefreshDriverStatuses();
}
static void tick(ULONGLONG now)
{
    RefreshDriverStatuses();
    RestorePowerOnLogin(now);
}
static void sleep_display(void) { sim.driver.Flags |= OFF; sim.driver.CpuDfllActive = FALSE; }
static void lose_gpu(void) { sim.driver.Flags &= ~LIVE; }
static void heat(void) { sim.driver.TempC = 71; }
static void pause_temperature(void) { sim.driver.TempC = 75; }
static void fault(void) { sim.driver.CpuLastError = FAULT; }
static void read_failed(void) { sim.read_error = ERROR_DEVICE_NOT_CONNECTED; }
static void switch_client(void) { sim.driver.PowerMode = SwFanPowerModeConsole; }
static void reject_lock(void) { sim.driver.Flags &= ~(REQUEST | ACTIVE); }

static void startup(void)
{
    fresh(FIXED);
    tick(0);
    CHECK(!g_startupProfilePending && sim.sends == 2 && !sim.writes);
    CHECK(sim.calls[0].code == IOCTL_SWFAN_SET_POWER_MODE && sim.calls[0].mode == OC);
    CHECK(sim.calls[1].code == IOCTL_SWFAN_SET_MODE_MAX && sim.calls[1].expected == OC &&
          sim.calls[1].mode == OC && sim.calls[1].enabled);
    CHECK(ModeMaxRequested(&g_app.Power) && (g_app.Power.Flags & ACTIVE));
    tick(90000);
    CHECK(sim.sends == 2);

    fresh(HAND);
    tick(0);
    CHECK(sim.sends == 1 && sim.calls[0].expected == HAND && sim.calls[0].mode == OC &&
          sim.calls[0].enabled);
    fresh(OC);
    sim.lock = UINT32_MAX; /* Upgrade of a live but thermally paused lock. */
    sim.driver.Flags |= REQUEST;
    sim.driver.TempC = 75;
    tick(0);
    CHECK(!g_startupProfilePending && !sim.sends && sim.lock == OC && sim.writes == 3);
    fresh(FIXED);
    sim.profile = sim.lock = UINT32_MAX;
    tick(0);
    CHECK(sim.sends == 1 && sim.driver.PowerMode == HAND && !ModeMaxRequested(&sim.driver));
    fresh(FIXED);
    sim.profile = FIXED;
    sim.lock = HAND;
    tick(0);
    CHECK(sim.driver.PowerMode == HAND && !ModeMaxRequested(&sim.driver));
    fresh(FIXED);
    sim.lock = HAND;
    tick(0);
    CHECK(sim.driver.PowerMode == OC && !ModeMaxRequested(&sim.driver));
    fresh(FIXED);
    sim.driver.Flags &= ~SUPPORT;
    tick(0);
    CHECK(sim.sends == 1 && sim.driver.PowerMode == OC && !ModeMaxRequested(&sim.driver));
    CHECK(SelectPower(OC, TRUE) == ERROR_NOT_SUPPORTED && sim.sends == 1);
}

static void readiness(void)
{
    fresh(FIXED);
    SWFAN_POWER_STATUS valid = sim.driver;
#define WAIT_FOR(field, value) do { \
    sim.driver = valid; sim.driver.field = (value); tick(0); \
    CHECK(g_startupProfilePending && !sim.sends && !g_restoreFailures); \
} while (0)
    WAIT_FOR(Version, 1);
    WAIT_FOR(IsLite, 0);
    WAIT_FOR(CpuConfigured, 0);
    WAIT_FOR(CpuDfllAvailable, 0);
    WAIT_FOR(TempValid, 0);
    WAIT_FOR(TempC, 96);
    WAIT_FOR(TempC, 75);
    WAIT_FOR(TempSampleAgeMs, 5001);
    WAIT_FOR(Flags, SUPPORT);
    WAIT_FOR(Flags, LIVE | SUPPORT | OFF);
    WAIT_FOR(GpuReportedKhz, 0);
    WAIT_FOR(GpuSampleAgeMs, 2001);
#undef WAIT_FOR
    sim.driver = valid;
    sim.driver.TempC = 74; /* Below the lock pause threshold. */
    sim.driver.TempSampleAgeMs = 5000;
    sim.driver.GpuSampleAgeMs = 2000;
    tick(0);
    CHECK(!g_startupProfilePending && sim.sends == 2);

    /* No lock preference: 96 C blocks the mode change itself. */
    fresh(HAND);
    sim.lock = FIXED;
    sim.driver.TempC = 96;
    tick(0);
    CHECK(!sim.sends && !g_restoreFailures && g_startupProfilePending);
    sim.driver.TempC = 65;
    tick(3000);
    CHECK(!g_startupProfilePending && sim.sends == 1 && !sim.calls[0].enabled);
    /* An existing lock may be cancelled while thermal protection is active. */
    fresh(OC);
    sim.driver.Flags |= REQUEST;
    sim.driver.TempC = 75;
    sim.lock = FIXED;
    tick(0);
    CHECK(!g_startupProfilePending && sim.sends == 1 && !ModeMaxRequested(&sim.driver));

    /* The lock needs a second write from 7. The first may have taken
     * long enough for the sensor to cross its 75 C threshold. */
    fresh(FIXED);
    sim.driver.TempC = 74;
    sim.after_set = pause_temperature;
    tick(0);
    CHECK(g_startupProfilePending && sim.sends == 1 && sim.driver.PowerMode == OC);
    CHECK(!ModeMaxRequested(&sim.driver));
    tick(3000);
    CHECK(g_startupProfilePending && sim.sends == 1);
    sim.driver.TempC = 70;
    tick(6000);
    CHECK(!g_startupProfilePending && sim.sends == 2 && sim.calls[1].enabled);

    fresh(FIXED);
    sim.after_set = lose_gpu;
    tick(0);
    CHECK(g_startupProfilePending && sim.sends == 1 && sim.driver.PowerMode == OC);
    tick(5000);
    CHECK(sim.sends == 1);
    sim.driver.Flags |= LIVE;
    tick(6000);
    CHECK(sim.sends == 2 && sim.calls[1].enabled && !g_startupProfilePending);

    fresh(OC);
    sim.driver.Flags |= REQUEST;
    sleep_display();
    lose_gpu();
    RefreshDriverStatuses();
    CHECK(SelectPower(OC, FALSE) == ERROR_SUCCESS && sim.sends == 1);
    CHECK(!ModeMaxRequested(&g_app.Power) && !g_app.Power.CpuDfllActive);
}

static void retries(void)
{
    const ULONGLONG start = UINT64_C(1) << 33;
    const DWORD transient[] = {ERROR_BUSY, ERROR_RETRY, ERROR_DEVICE_NOT_CONNECTED,
        ERROR_FILE_NOT_FOUND, ERROR_TIMEOUT, ERROR_NOT_READY, ERROR_NOT_SUPPORTED};
    for (unsigned i = 0; i < sizeof(transient)/sizeof(transient[0]); ++i) {
        fresh(FIXED);
        sim.fail_send = 2;
        sim.send_error = transient[i];
        tick(start);
        CHECK(sim.sends == 2 && g_startupProfilePending && g_nextRestore == start + 3000);
        tick(start + 2999);
        CHECK(sim.sends == 2);
        tick(start + 3000);
        CHECK(sim.sends == 3 && sim.calls[2].expected == OC && sim.calls[2].enabled);
        CHECK(!g_startupProfilePending && ModeMaxRequested(&sim.driver));
    }
    /* If the write succeeded but the follow-up GET was lost, the next
     * live snapshot confirms the request without repeating the write. */
    fresh(OC);
    sim.after_set = read_failed;
    tick(start);
    CHECK(!g_app.HavePower && sim.sends == 1 && g_startupProfilePending);
    tick(start + 3000);
    CHECK(sim.sends == 1 && g_startupProfilePending);
    sim.read_error = ERROR_SUCCESS;
    tick(start + 6000);
    CHECK(!g_startupProfilePending && sim.sends == 1 && ModeMaxRequested(&g_app.Power));
    fresh(FIXED);
    sim.send_error = ERROR_BUSY;
    ULONGLONG now = start;
    for (unsigned i = 0; i < RESTORE_ATTEMPTS; ++i) {
        sim.fail_send = i+1;
        tick(now);
        CHECK(sim.sends == i+1);
        if (i+1 < RESTORE_ATTEMPTS) {
            now += 3000ULL << i;
            CHECK(g_nextRestore == now && g_startupProfilePending);
            tick(now-1);
            CHECK(sim.sends == i+1);
        }
    }
    tick(now+60000);
    CHECK(!g_startupProfilePending && sim.sends == 5 && !sim.writes);
    fresh(FIXED);
    sim.fail_send = 1;
    sim.send_error = ERROR_ACCESS_DENIED;
    tick(0);
    CHECK(!g_startupProfilePending && sim.sends == 1);
    fresh(FIXED);
    sim.fail_send = 1;
    sim.send_error = ERROR_BUSY;
    tick(0);
    g_startupProfilePending = FALSE; /* Manual selection cancels a pending timer. */
    tick(50000);
    CHECK(sim.sends == 1);
}

static void recovery(void)
{
    fresh(FIXED);
    fault();
    tick(0);
    CHECK(!g_startupProfilePending && !sim.sends);
    CHECK(SelectPower(OC, TRUE) == ERROR_DEVICE_HARDWARE_ERROR && !sim.sends);
    sim.driver.TempC = 70;
    CHECK(RecoverHandheld() == ERROR_SUCCESS);
    CHECK(sim.sends == 2 && sim.calls[0].mode == FIXED && sim.calls[1].mode == HAND);
    CHECK(!sim.driver.CpuLastError && sim.driver.CpuDfllActive && !ModeMaxRequested(&sim.driver));
    CHECK(sim.profile == HAND && sim.lock == FIXED && !g_startupProfilePending);
    tick(60000);
    CHECK(sim.sends == 2);
    fresh(FIXED);
    fault();
    heat();
    CHECK(RecoverHandheld() == ERROR_NOT_READY && !sim.sends && !sim.writes);
    fresh(FIXED);
    fault();
    sim.fail_send = 1;
    sim.send_error = ERROR_DEVICE_HARDWARE_ERROR;
    CHECK(RecoverHandheld() == ERROR_DEVICE_HARDWARE_ERROR && sim.sends == 1 && !sim.writes);
    void (*const interrupted[])(void) = {fault, heat, lose_gpu, read_failed, sleep_display};
    for (unsigned i = 0; i < sizeof(interrupted)/sizeof(interrupted[0]); ++i) {
        fresh(FIXED);
        fault();
        sim.after_set = interrupted[i];
        CHECK(RecoverHandheld() != ERROR_SUCCESS && sim.sends == 1);
        CHECK(!g_startupProfilePending && !sim.writes && sim.profile == OC && sim.lock == OC);
    }
    fresh(FIXED);
    fault();
    sim.fail_send = 2;
    sim.send_error = ERROR_BUSY;
    CHECK(RecoverHandheld() == ERROR_BUSY && sim.sends == 2 && !sim.writes);
    fresh(OC);
    sim.driver.Flags |= REQUEST | ACTIVE;
    CHECK(!RecoverHandheld() && sim.sends == 1);
    CHECK(sim.calls[0].expected == OC && sim.calls[0].mode == HAND && !sim.calls[0].enabled);
}

static void persistence_and_races(void)
{
    for (unsigned i = 1; i <= 3; ++i) {
        fresh(FIXED);
        sim.fail_write = i;
        CHECK(SavePowerPreference(HAND, TRUE) == ERROR_ACCESS_DENIED);
        CHECK(sim.writes == i && sim.profile == (i == 3 ? HAND : OC));
        CHECK(sim.lock == (i == 1 ? OC : FIXED));
    }
    fresh(HAND);
    switch_client(); /* Another client won before the compare-and-set. */
    CHECK(SelectPower(OC, TRUE) != ERROR_SUCCESS && sim.sends == 1);
    CHECK(sim.calls[0].expected == HAND && sim.driver.PowerMode == SwFanPowerModeConsole && !sim.writes);
    /* The startup timer has a cached Handheld snapshot. Simulate the
     * owner changing mode after GET, while the login action is running. */
    fresh(HAND);
    switch_client();
    RestorePowerOnLogin(0);
    CHECK(!g_startupProfilePending && sim.sends == 1 && !sim.writes);
    CHECK(sim.calls[0].expected == HAND && sim.driver.PowerMode == SwFanPowerModeConsole);
    tick(60000);
    CHECK(sim.sends == 1 && sim.driver.PowerMode == SwFanPowerModeConsole);
    /* A different client can also win during backoff. Refreshing the
     * snapshot must not reauthorize the original login write. */
    fresh(HAND);
    sim.fail_send = 1;
    sim.send_error = ERROR_BUSY;
    tick(0);
    CHECK(g_startupProfilePending && sim.sends == 1);
    switch_client();
    tick(3000);
    tick(60000);
    CHECK(!g_startupProfilePending && sim.sends == 1 && !sim.writes);
    CHECK(sim.driver.PowerMode == SwFanPowerModeConsole);
    fresh(HAND);
    sim.after_set = switch_client; /* A later write won before confirmation. */
    tick(0);
    CHECK(!g_startupProfilePending && sim.sends == 1 && !sim.writes);
    fresh(HAND);
    sim.after_set = reject_lock;
    CHECK(SelectPower(OC, TRUE) == ERROR_INVALID_DATA && !sim.writes);
    fresh(FIXED);
    sim.after_set = fault;
    tick(0);
    CHECK(!g_startupProfilePending && sim.sends == 1 && !sim.writes);
    fresh(FIXED);
    CHECK(SelectPower(FIXED, TRUE) == ERROR_INVALID_PARAMETER && !sim.sends);
    CHECK(SetAndCheckPower(OC, TRUE, TRUE) == ERROR_INVALID_PARAMETER && !sim.sends);
}

int main(void)
{
    startup();
    readiness();
    retries();
    recovery();
    persistence_and_races();
    printf("PASS SwitchPowerTray restore, %u checks\n", checks);
    return 0;
}
