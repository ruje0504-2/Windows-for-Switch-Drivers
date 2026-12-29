/* SPDX-License-Identifier: MIT
 * Included by SwitchPowerTray and the host controls. All calls run on the
 * tray thread. A timer can pump during a dialog: never show one here. */
#ifndef SWITCH_POWER_RESTORE_H
#define SWITCH_POWER_RESTORE_H

#define REG_LOCKED_MODE_VALUE L"LockedPowerMode"
#define RESTORE_ATTEMPTS 5u

static UINT g_restoreFailures, g_retryMode;
static ULONGLONG g_nextRestore;

static BOOL ModeMaxRequested(const SWFAN_POWER_STATUS *p)
{
    return (p->Flags & SWFAN_POWER_FLAG_MODE_MAX_REQUESTED) != 0;
}

static BOOL PowerReady(void)
{
    const SWFAN_POWER_STATUS *p = &g_app.Power;
    return g_app.HavePower && p->IsLite && p->CpuConfigured && p->CpuDfllAvailable &&
           p->TempValid && p->TempC < 96u && p->TempSampleAgeMs <= 5000u && HasFreshGpu(p) &&
           !(p->Flags & SWFAN_POWER_FLAG_SCREEN_OFF);
}

/* Store the profile ID with the lock. Invalidate the lock first so a torn
 * settings update can never apply a previous lock to a different profile. */
static DWORD SavePowerPreference(UINT mode, BOOL locked)
{
    DWORD error = WriteRegDword(REG_SETTINGS_KEY, REG_LOCKED_MODE_VALUE,
                                SwFanPowerModeDefaultFixed);
    if (!error) error = WriteRegDword(REG_SETTINGS_KEY, REG_POWER_MODE_VALUE, mode);
    if (!error && locked)
        error = WriteRegDword(REG_SETTINGS_KEY, REG_LOCKED_MODE_VALUE, mode);
    return error;
}

static DWORD ConfirmPower(UINT mode, BOOL locked, BOOL cancelling)
{
    const SWFAN_POWER_STATUS *p = &g_app.Power;
    if (!g_app.HavePower) return g_app.PowerError ? g_app.PowerError : ERROR_NOT_READY;
    if (p->CpuLastError) return ERROR_DEVICE_HARDWARE_ERROR;
    if (p->PowerMode != mode || ModeMaxRequested(p) != locked ||
        (locked && !(p->Flags & SWFAN_POWER_FLAG_MODE_MAX_SUPPORTED)))
        return ERROR_INVALID_DATA;
    /* Unlock also works while asleep. A paused lock is still a request. */
    if (mode == SwFanPowerModeDefaultFixed)
        return p->CpuDfllActive ? ERROR_INVALID_DATA : ERROR_SUCCESS;
    if (!p->CpuDfllActive && !cancelling) return ERROR_NOT_READY;
    return ERROR_SUCCESS;
}

static DWORD SetAndCheckPower(UINT mode, BOOL locked, BOOL useMax)
{
    DWORD error = ERROR_SUCCESS;
    BOOL ok;
    BOOL cancelling = useMax && !locked && mode == g_app.Power.PowerMode &&
                      ModeMaxRequested(&g_app.Power);
    if (useMax) {
        SWFAN_MODE_MAX_REQUEST r = { SWFAN_POWER_STATUS_VERSION,
                                     g_app.Power.PowerMode, mode, locked ? 1u : 0u };
        if (mode >= SwFanPowerModeDefaultFixed || r.ExpectedMode >= SwFanPowerModeDefaultFixed)
            return ERROR_INVALID_PARAMETER;
        ok = SendDeviceIoctl(L"\\\\.\\SwitchBacklight", IOCTL_SWFAN_SET_MODE_MAX,
                             &r, sizeof(r), NULL, 0, &error);
    } else {
        SWFAN_POWER_REQUEST r = { SWFAN_POWER_STATUS_VERSION, mode };
        if (locked) return ERROR_INVALID_PARAMETER;
        ok = SendDeviceIoctl(L"\\\\.\\SwitchBacklight", IOCTL_SWFAN_SET_POWER_MODE,
                             &r, sizeof(r), NULL, 0, &error);
    }
    RefreshDriverStatuses();
    if (!ok) return error ? error : ERROR_GEN_FAILURE;
    return ConfirmPower(mode, locked, cancelling);
}

static DWORD SelectPower(UINT mode, BOOL locked)
{
    const SWFAN_POWER_STATUS *p = &g_app.Power;
    if (mode >= SwFanPowerModeDefaultFixed) return ERROR_INVALID_PARAMETER;
    if (!g_app.HavePower) return ERROR_NOT_READY;
    if (p->CpuLastError) return ERROR_DEVICE_HARDWARE_ERROR;
    if (locked && !(p->Flags & SWFAN_POWER_FLAG_MODE_MAX_SUPPORTED))
        return ERROR_NOT_SUPPORTED;
    BOOL cancel = !locked && ModeMaxRequested(p) && p->PowerMode == mode;
    if (!cancel && !PowerReady()) return ERROR_NOT_READY;
    if (p->PowerMode == mode && ModeMaxRequested(p) == locked)
        return ConfirmPower(mode, locked, FALSE);

    /* ExpectedMode accepts 0..6 only. Boot starts in fixed 7. */
    if (p->PowerMode == SwFanPowerModeDefaultFixed) {
        DWORD error = SetAndCheckPower(mode, FALSE, FALSE);
        if (error || !locked) return error;
        if (!PowerReady() || p->TempC >= 75u) return ERROR_NOT_READY;
    }
    return SetAndCheckPower(mode, locked,
        (p->Flags & SWFAN_POWER_FLAG_MODE_MAX_SUPPORTED) != 0);
}

static void RestorePowerOnLogin(ULONGLONG now)
{
    if (!g_startupProfilePending || !g_app.HavePower) return;
    /* A latched fault requires an explicit recovery. Never clear it here. */
    if (g_app.Power.CpuLastError) {
        g_startupProfilePending = FALSE;
        return;
    }
    if (now < g_nextRestore || !PowerReady()) return;

    UINT mode = ReadRegDword(REG_SETTINGS_KEY, REG_POWER_MODE_VALUE, SwFanPowerModeHandheld);
    UINT lock = ReadRegDword(REG_SETTINGS_KEY, REG_LOCKED_MODE_VALUE, SwFanPowerModeCount);
    if (mode >= SwFanPowerModeDefaultFixed) {
        mode = SwFanPowerModeHandheld;
        lock = SwFanPowerModeDefaultFixed;
    }
    if (g_restoreFailures && g_app.Power.PowerMode != g_retryMode &&
        g_app.Power.PowerMode != mode) {
        g_startupProfilePending = FALSE;
        return;
    }
    /* Upgrade without a reboot: retain an already confirmed live request. */
    BOOL migrate = lock == SwFanPowerModeCount && mode == g_app.Power.PowerMode &&
                   ModeMaxRequested(&g_app.Power);
    BOOL locked = (lock == mode || migrate) &&
                  (g_app.Power.Flags & SWFAN_POWER_FLAG_MODE_MAX_SUPPORTED);
    /* The driver pauses Mode Max at 75 C. Do not start a saved lock
     * in that range. Unlock and already pending locks still work. */
    if (locked && !ModeMaxRequested(&g_app.Power) && g_app.Power.TempC >= 75u) return;
    UINT previous = g_app.Power.PowerMode;
    DWORD err = SelectPower(mode, locked);
    if (!err) {
        g_startupProfilePending = FALSE;
        if (migrate && locked) (void)SavePowerPreference(mode, TRUE);
        return;
    }
    /* A rejected ExpectedMode can mean a different owner selected a
     * profile. Do not chase that change with another write. */
    if ((g_app.HavePower && (g_app.Power.CpuLastError ||
            (g_app.Power.PowerMode != previous && g_app.Power.PowerMode != mode))) ||
        (err != ERROR_NOT_READY && err != ERROR_BUSY && err != ERROR_RETRY &&
         err != ERROR_DEVICE_NOT_CONNECTED && err != ERROR_FILE_NOT_FOUND &&
         err != ERROR_TIMEOUT && err != ERROR_NOT_SUPPORTED) ||
        ++g_restoreFailures >= RESTORE_ATTEMPTS) {
        g_startupProfilePending = FALSE;
        return;
    }
    g_retryMode = g_app.HavePower ? g_app.Power.PowerMode : previous;
    g_nextRestore = now + (3000ULL << (g_restoreFailures - 1u));
}

/* Explicit user action only. A driver fault is never followed by an
 * automatic OC request. Stop on the first failed readback. */
static DWORD RecoverHandheld(void)
{
    g_startupProfilePending = FALSE;
    RefreshDriverStatuses();
    if (!PowerReady() || g_app.Power.TempC > 70u) return ERROR_NOT_READY;
    if (g_app.Power.PowerMode == SwFanPowerModeDefaultFixed && g_app.Power.CpuLastError) {
        DWORD err = SetAndCheckPower(SwFanPowerModeDefaultFixed, FALSE, FALSE);
        if (err) return err;
        if (!PowerReady() || g_app.Power.TempC > 70u) return ERROR_NOT_READY;
    }
    DWORD err = SelectPower(SwFanPowerModeHandheld, FALSE);
    if (err) return err;
    err = ConfirmPower(SwFanPowerModeHandheld, FALSE, FALSE);
    return err ? err : SavePowerPreference(SwFanPowerModeHandheld, FALSE);
}
#endif
