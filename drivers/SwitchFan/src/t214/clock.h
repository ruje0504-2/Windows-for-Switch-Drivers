/* SPDX-License-Identifier: GPL-2.0-only
 * Mariko CPU clock helper, owned by the Lite fan driver's passive timer.
 * The runtime CPU target is 1497.6 MHz. Retain the previously verified
 * 1120 mV rail setting; this update changes frequency, not the voltage curve.
 * MAX77812 M4 is CPU. M1 (GPU), M3 (DRAM) and their registers are untouched.
 */
#define CPU_CCLK_POLICY 0x020
#define CPU_PLLX_BASE   0x0E0
#define CPU_PLLX_MISC   0x0E4
#define CPU_PLL_ENABLE (1u << 30)
#define CPU_PLL_BYPASS (1u << 31)
#define CPU_PLL_LOCK   (1u << 27)
#define CPU_PLL_DIVS   (0xFFu | (0xFFu << 8) | (0x1Fu << 20))
#define CPU_ON_PLLX    0x20008888u
#define CPU_ON_CLKM    0x20000000u
#define CPU_M4_VOUT    0x26
#define CPU_OC_VOUT    174u /* 250 + 174*5 = 1120 mV */
#define CPU_TARGET_N   78u
#define CPU_TARGET_KHZ (38400u * CPU_TARGET_N / 2u)

#ifndef SWFAN_HAVE_PMIC_LOCK
static VOID SwFanPmicLock(PSWFAN_DEVICE Dev) { (VOID)Dev; }
static VOID SwFanPmicUnlock(PSWFAN_DEVICE Dev) { (VOID)Dev; }
#endif

#ifndef SWFAN_HAVE_CPU_LOCK
static VOID SwFanCpuLock(PSWFAN_DEVICE Dev) { (VOID)Dev; }
static VOID SwFanCpuUnlock(PSWFAN_DEVICE Dev) { (VOID)Dev; }
#endif

static ULONG SwCpuRead(PSWFAN_DEVICE Dev, ULONG Offset)
{
    return READ_REGISTER_ULONG((PULONG)(Dev->Car + Offset));
}

static VOID SwCpuWrite(PSWFAN_DEVICE Dev, ULONG Offset, ULONG Value)
{
    WRITE_REGISTER_ULONG((PULONG)(Dev->Car + Offset), Value);
}

static ULONG SwCpuKhz(PSWFAN_DEVICE Dev)
{
    static const ULONG Pdiv[] = {1,2,3,4,5,6,8,10,12,16,12,16,20,24,32,32};
    ULONG Base, M, N, P, Policy;
    if (Dev->Car == NULL) return 0;
    Policy = SwCpuRead(Dev, CPU_CCLK_POLICY);
#ifdef SWFAN_HAVE_DFLL
    if (Policy == 0x2000ffffu) return SwFanDfllReadKhz(Dev);
#endif
    if (Policy == CPU_ON_CLKM) return 19200;
    if (Policy != CPU_ON_PLLX) return 0;
    Base = SwCpuRead(Dev, CPU_PLLX_BASE);
    M = Base & 0xFF; N = (Base >> 8) & 0xFF; P = (Base >> 20) & 0x1F;
    if (M == 0 || P >= RTL_NUMBER_OF(Pdiv)) return 0;
    return (38400 * N) / (M * Pdiv[P]);
}

static NTSTATUS SwCpuVoltage(PSWFAN_DEVICE Dev, UCHAR Code)
{
    UCHAR Buffer[2] = {CPU_M4_VOUT, Code}, Readback;
    WDF_MEMORY_DESCRIPTOR Memory;
    WDF_REQUEST_SEND_OPTIONS Options;
    LARGE_INTEGER Delay;
    ULONG_PTR Bytes = 0;
    NTSTATUS Status;
#ifdef SWFAN_HAVE_DFLL
    if (Dev->Dfll.EmcFloorUv > 250000u + (ULONG)Code * 5000u) {
        Code = (UCHAR)((Dev->Dfll.EmcFloorUv - 250000u + 4999u) / 5000u);
        Buffer[1] = Code;
    }
#endif
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&Memory, Buffer, sizeof(Buffer));
    WDF_REQUEST_SEND_OPTIONS_INIT(&Options, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    Options.Timeout = WDF_REL_TIMEOUT_IN_MS(200);
    SwFanPmicLock(Dev);
    Status = WdfIoTargetSendWriteSynchronously(Dev->Pmic, NULL, &Memory, NULL, &Options, &Bytes);
    if (!NT_SUCCESS(Status)) { SwFanPmicUnlock(Dev); return Status; }
    if (Bytes != sizeof(Buffer)) { SwFanPmicUnlock(Dev); return STATUS_DEVICE_PROTOCOL_ERROR; }
    Delay.QuadPart = -20000; /* 2 ms; Hekate allows 1 ms for this regulator. */
    KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    Status = SwFanReadReg(Dev->Pmic, CPU_M4_VOUT, &Readback);
    SwFanPmicUnlock(Dev);
    if (NT_SUCCESS(Status) && Readback != Code) Status = STATUS_DEVICE_DATA_ERROR;
    if (NT_SUCCESS(Status)) SwFanTrace(L"CpuMv", 250 + Code * 5);
    return Status;
}

static NTSTATUS SwCpuRelock(PSWFAN_DEVICE Dev, ULONG Dividers)
{
    ULONG Old = SwCpuRead(Dev, CPU_PLLX_BASE), New, Spin;
    KIRQL Irql;
    BOOLEAN Locked = FALSE;
    if ((Old & (CPU_PLL_ENABLE | CPU_PLL_BYPASS)) != CPU_PLL_ENABLE ||
        SwCpuRead(Dev, CPU_CCLK_POLICY) != CPU_ON_PLLX) return STATUS_INVALID_DEVICE_STATE;
    New = (Old & ~(CPU_PLL_DIVS | CPU_PLL_LOCK)) | (Dividers & CPU_PLL_DIVS);
    if ((Old & CPU_PLL_DIVS) == (New & CPU_PLL_DIVS)) return STATUS_SUCCESS;
    KeRaiseIrql(DISPATCH_LEVEL, &Irql);
    SwCpuWrite(Dev, CPU_CCLK_POLICY, CPU_ON_CLKM);
    KeStallExecutionProcessor(10);
    SwCpuWrite(Dev, CPU_PLLX_MISC, SwCpuRead(Dev, CPU_PLLX_MISC) | (1u << 18));
    SwCpuWrite(Dev, CPU_PLLX_BASE, New & ~CPU_PLL_ENABLE);
    KeStallExecutionProcessor(10);
    SwCpuWrite(Dev, CPU_PLLX_BASE, New | CPU_PLL_ENABLE);
    for (Spin = 0; Spin < 1000; ++Spin) {
        if ((SwCpuRead(Dev, CPU_PLLX_BASE) & CPU_PLL_LOCK) != 0) { Locked = TRUE; break; }
        KeStallExecutionProcessor(10);
    }
    if (!Locked) {
        SwCpuWrite(Dev, CPU_PLLX_BASE, Old & ~(CPU_PLL_ENABLE | CPU_PLL_LOCK));
        KeStallExecutionProcessor(10);
        SwCpuWrite(Dev, CPU_PLLX_BASE, (Old & ~CPU_PLL_LOCK) | CPU_PLL_ENABLE);
        for (Spin = 0; Spin < 1000; ++Spin) {
            if ((SwCpuRead(Dev, CPU_PLLX_BASE) & CPU_PLL_LOCK) != 0) break;
            KeStallExecutionProcessor(10);
        }
    }
    if ((SwCpuRead(Dev, CPU_PLLX_BASE) & CPU_PLL_LOCK) != 0)
        SwCpuWrite(Dev, CPU_CCLK_POLICY, CPU_ON_PLLX);
    KeLowerIrql(Irql);
    return Locked ? STATUS_SUCCESS : STATUS_IO_TIMEOUT;
}

/* Caller holds CpuLock across the complete voltage/PLL/state transaction. */
static NTSTATUS SwCpuApplyLocked(PSWFAN_DEVICE Dev, BOOLEAN Overclock)
{
    NTSTATUS Status;
#ifdef SWFAN_HAVE_DFLL
    if (Dev->Dfll.ClocksOwned || Dev->Dfll.Control.prepared || Dev->Dfll.Control.active) {
        Status = SwFanDfllStopLocked(Dev);
        if (!NT_SUCCESS(Status)) return Status;
    }
#endif
    if (!Dev->CpuConfigured || Dev->CpuApplied == Overclock) return STATUS_SUCCESS;
    if (Dev->Car == NULL || Dev->Pmic == NULL) return STATUS_DEVICE_NOT_READY;
    if (Overclock) {
        Status = SwCpuVoltage(Dev, CPU_OC_VOUT);
        if (!NT_SUCCESS(Status)) return Status;
        Status = SwCpuRelock(Dev, 2u | (CPU_TARGET_N << 8)); /* 38.4/2*78 = 1497.6 MHz */
        if (!NT_SUCCESS(Status)) {
            if (SwCpuKhz(Dev) <= Dev->BootCpuKhz) (VOID)SwCpuVoltage(Dev, Dev->BootVout);
            return Status;
        }
        Dev->CpuApplied = TRUE;
        SwFanKickThermal(Dev,FALSE);
    } else {
        Status = SwCpuRelock(Dev, Dev->BootPllx);
        if (!NT_SUCCESS(Status)) return Status;
        Dev->CpuApplied = FALSE;
        Status = SwCpuVoltage(Dev, Dev->BootVout); /* frequency down before voltage down */
    }
    SwFanTrace(L"CpuActualKhz", SwCpuKhz(Dev));
    SwFanTrace(L"CpuOverclockActive", Dev->CpuApplied);
#ifdef SWFAN_HAVE_DFLL
    SwFanEmcCpuRateChanged(Dev, SwCpuKhz(Dev));
#endif
    return Status;
}

static NTSTATUS SwCpuApply(PSWFAN_DEVICE Dev, BOOLEAN Overclock)
{
    NTSTATUS Status;
    SwFanCpuLock(Dev);
    Status = SwCpuApplyLocked(Dev, Overclock);
    SwFanCpuUnlock(Dev);
    return Status;
}

static NTSTATUS SwCpuPrepare(WDFDEVICE Device)
{
    PSWFAN_DEVICE Dev = SwFanGetDevice(Device);
    LARGE_INTEGER Id;
    NTSTATUS Status;
    // CPU M4/PLLX control is independent of the firmware's EMC result.
    // Keep the voltage/readback and thermal checks even when RAM stays stock.
    if (Dev->CpuConfigured) return STATUS_SUCCESS;
    if (Dev->Car == NULL || Dev->Config.CpuKhz != LITE_CPU_KHZ ||
        Dev->Config.Status == LitePerfDisabled || Dev->Config.Status == LitePerfBadConfig)
        return STATUS_NOT_SUPPORTED;
    if (Dev->Config.PmicAddress == 0x31 && Dev->ConnectionCount >= 2) Id = Dev->PmicIds[0];
    else if (Dev->Config.PmicAddress == 0x33 && Dev->ConnectionCount >= 3) Id = Dev->PmicIds[1];
    else { SwFanTrace(L"CpuLastError", STATUS_DEVICE_CONFIGURATION_ERROR); return STATUS_NOT_SUPPORTED; }
    Status = SwFanOpenTarget(Device, Id, &Dev->Pmic);
    if (NT_SUCCESS(Status)) {
        SwFanPmicLock(Dev);
        Status = SwFanReadReg(Dev->Pmic, CPU_M4_VOUT, &Dev->BootVout);
        SwFanPmicUnlock(Dev);
    }
    /* Transport failures can recover. After a successful read only the
     * characterized voltage, clock and mux configuration can reject setup. */
    NTSTATUS waitFailure = NT_SUCCESS(Status) ? STATUS_NOT_SUPPORTED : STATUS_DEVICE_NOT_READY;
    if (NT_SUCCESS(Status) && (Dev->BootVout < 70 || Dev->BootVout > CPU_OC_VOUT))
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
    if (NT_SUCCESS(Status)) {
        Dev->BootPllx = SwCpuRead(Dev, CPU_PLLX_BASE);
        Dev->BootCpuKhz = SwCpuKhz(Dev);
        if (Dev->BootCpuKhz == 0 || Dev->BootCpuKhz >= CPU_TARGET_KHZ ||
            SwCpuRead(Dev, CPU_CCLK_POLICY) != CPU_ON_PLLX) Status = STATUS_INVALID_DEVICE_STATE;
    }
    Dev->CpuConfigured = NT_SUCCESS(Status);
    if (!Dev->CpuConfigured && Dev->Pmic != NULL) { WdfObjectDelete(Dev->Pmic); Dev->Pmic = NULL; }
    SwFanTrace(L"CpuLastError", (ULONG)Status);
    SwFanTrace(L"CpuActualKhz", SwCpuKhz(Dev));
    SwFanTrace(L"CpuBootKhz", Dev->BootCpuKhz);
    return Dev->CpuConfigured ? STATUS_SUCCESS : waitFailure;
}

static VOID SwCpuTemperature(PSWFAN_DEVICE Dev, ULONG Temp, BOOLEAN Valid)
{
    SwFanCpuLock(Dev);
    if (!Dev->CpuConfigured) { SwFanCpuUnlock(Dev); return; }
    /* Consume the latest SensorLock->CpuLock published sample if one exists so
     * a delayed timer callback can never downgrade a newer hot/invalid sample. */
    if (Dev->TempSeq != 0u) {
        Temp = Dev->LastTemp;
        Valid = Dev->TempValid;
    }
#ifdef SWFAN_HAVE_DFLL
    if (Dev->PowerMode < SwNvpCount || Dev->Dfll.FaultLatched) {
        (VOID)SwFanDvfsUpdateLocked(Dev, Temp, Valid);
        SwFanCpuUnlock(Dev);
        return;
    }
#endif
    if (!Valid || Temp >= 80) Dev->CpuThrottled = TRUE;
    else if (Temp <= 70) Dev->CpuThrottled = FALSE;
    (VOID)SwCpuApplyLocked(Dev, Dev->CpuOverclockEnabled && !Dev->CpuThrottled);
    SwFanCpuUnlock(Dev);
}
