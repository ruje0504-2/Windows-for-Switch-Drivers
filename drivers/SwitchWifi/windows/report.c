/* SPDX-License-Identifier: GPL-2.0-only */
#include "report.h"
#include "transport.h"
#include "firmware_events.h"
#include <ntstrsafe.h>

typedef struct REPORT_WORK { WDFDEVICE Device; SWIFI_REPORT *Report; } REPORT_WORK;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(REPORT_WORK, ReportWork);

static VOID WriteReport(WDFWORKITEM Work)
{
    REPORT_WORK *Context = ReportWork(Work);
    SWIFI_REPORT *R = Context->Report;
    WDFKEY Key;
    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(Context->Device, PLUGPLAY_REGKEY_DEVICE,
        KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &Key))) {
        /* Prepare or the next explicit flush retries after an early open. */
        KIRQL Irql;
        KeAcquireSpinLock(&R->Lock, &Irql);
        R->Scheduled = FALSE;
        KeReleaseSpinLock(&R->Lock, Irql);
        return;
    }
    UNICODE_STRING Name;
    RtlInitUnicodeString(&Name, L"SwitchWifiReport");
    for (;;) {
        KIRQL Irql;
        KeAcquireSpinLock(&R->Lock,&Irql);
        if (!R->Dirty) {
            R->Scheduled = FALSE;
            KeReleaseSpinLock(&R->Lock,Irql);
            WdfRegistryClose(Key);
            return;
        }
        R->Dirty = FALSE;
        R->CountsChanged = FALSE;
        SWIFI_REPORT_DATA D = R->Data;
        KeReleaseSpinLock(&R->Lock,Irql);
        WCHAR Text[1024];
        NTSTATUS Status = RtlStringCchPrintfW(Text, RTL_NUMBER_OF(Text),
            L"v=5 session=%u step=%u/%08X failure=%u/%08X scan=%u/%08X join=%u/%08X "
            L"keys=%u add=%u del=%u eth_pre=%u eth_unknown=%u native_clear=%u "
            L"native_protected=%u meta=%u rssi=%u malformed=%u filter=%X/%u/%u/%08X hw=%u/%08X irq=%u ring=%u select=%X/%X/%u/%u/%u/%X path=%X credits=%u leave=%u/%08X "
            L"dpc_chain_max=%u dpc_yields=%u isr_nocause_max=%u rx_fw_err=%u SharedFlags=%08X "
            L"down=%u/%u/%u/%u down_flags=%04X rx_short=%u link_refresh_err=%u down_read_err=%u "
            L"mic_events=%u mic_leaves=%u maint_unsupported=%X",
            D.Session,D.Step,(ULONG)D.StepStatus,D.FailedStep,(ULONG)D.FailureStatus,
            D.Scans,(ULONG)D.ScanStatus,D.Attempts,(ULONG)D.JoinStatus,D.KeyMask,
            D.KeyInstalls,D.KeyRemovals,D.Count[SwifiRxEtherBeforeKey],D.Count[SwifiRxEtherUncertain],
            D.Count[SwifiRxNativeClear],D.Count[SwifiRxNativeProtected],D.Count[SwifiRxMetaSeen],
            D.Count[SwifiRxRssiSeen],D.Count[SwifiRxMetaInvalid],
            D.FilterFlags,D.FilterCount,D.FilterMode,(ULONG)D.FilterStatus,D.HardwareStep,(ULONG)D.HardwareStatus,
            D.IrqSeen,D.RingSeen,D.Selection.Policy,D.Selection.Auth,D.Selection.Names,
            D.Selection.Offered,D.Selection.Accepted,D.Selection.Rejected,D.PacketPath,D.ReceiveCredits,
            D.LeavePhase,(ULONG)D.LeaveStatus,D.ChainMax,D.Yields,D.NoCauseMax,D.RxFirmwareErrors,D.SharedFlags,
            D.DownType,D.DownStatus,D.DownReason,D.DownCount,D.DownFlags,D.Count[SwifiRxShort],
            D.Count[SwifiLinkRefreshFailed],D.Count[SwifiDownReadFailed],D.Count[SwifiMicEvent],
            D.Count[SwifiMicCountermeasure],D.TuningUnsupported);
        if (NT_SUCCESS(Status)) {
            UNICODE_STRING Value;
            RtlInitUnicodeString(&Value, Text);
            Status = WdfRegistryAssignUnicodeString(Key, &Name, &Value);
            if (!NT_SUCCESS(Status))
                Status = WdfRegistryAssignUnicodeString(Key, &Name, &Value);
        }
        if (!NT_SUCCESS(Status)) {
            /* Keep the latest in-memory snapshot for the next update or flush. */
            KeAcquireSpinLock(&R->Lock, &Irql);
            R->Dirty = TRUE;
            R->Scheduled = FALSE;
            KeReleaseSpinLock(&R->Lock, Irql);
            WdfRegistryClose(Key);
            return;
        }
    }
}

VOID SwifiReportOpen(WDFDEVICE Device, SWIFI_REPORT *R)
{
    WDF_OBJECT_ATTRIBUTES A;
    WDF_WORKITEM_CONFIG Config;
    KeInitializeSpinLock(&R->Lock);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&A, REPORT_WORK);
    A.ParentObject = Device;
    WDF_WORKITEM_CONFIG_INIT(&Config, WriteReport);
    Config.AutomaticSerialization = FALSE;
    if (NT_SUCCESS(WdfWorkItemCreate(&Config, &A, &R->Worker))) {
        ReportWork(R->Worker)->Device = Device;
        ReportWork(R->Worker)->Report = R;
    }
}

static VOID ScheduleLocked(SWIFI_REPORT *R)
{
    R->Dirty = TRUE;
    if (R->Worker && !R->Scheduled) {
        R->Scheduled = TRUE;
        WdfWorkItemEnqueue(R->Worker);
    }
}

VOID SwifiReportStep(SWIFI_REPORT *R, SWIFI_BOOT_STEP Step, NTSTATUS Status)
{
    KIRQL Irql;
    KeAcquireSpinLock(&R->Lock,&Irql);
    if (Step == SwifiPrepare && Status == STATUS_PENDING) {
        ULONG Session = R->Data.Session+1;
        RtlZeroMemory(&R->Data,sizeof(R->Data));
        R->Data.Session = Session;
    }
    R->Data.Step = Step;
    R->Data.StepStatus = Status;
    if (!NT_SUCCESS(Status) && !R->Data.FailedStep) {
        R->Data.FailedStep = Step;
        R->Data.FailureStatus = Status;
    }
    ScheduleLocked(R);
    KeReleaseSpinLock(&R->Lock,Irql);
}

VOID SwifiReportIo(SWIFI_REPORT *R, const SWIFI_WIN_TRANSPORT *T, ULONG SharedFlags)
{
    KIRQL Irql;
    KeAcquireSpinLock(&R->Lock, &Irql);
    SWIFI_REPORT_DATA *D = &R->Data;
    if (R->CountsChanged || (R->Dirty && !R->Scheduled) ||
        D->IrqSeen != (ULONG)T->SawInterrupt || D->RingSeen != (ULONG)T->SawRing ||
        D->ChainMax != T->ChainMax || D->Yields != T->Yields || D->NoCauseMax != T->NoCauseMax ||
        D->RxFirmwareErrors != T->RxFirmwareErrors || D->SharedFlags != SharedFlags) {
        D->IrqSeen = (ULONG)T->SawInterrupt;
        D->RingSeen = (ULONG)T->SawRing;
        D->ChainMax = T->ChainMax;
        D->Yields = T->Yields;
        D->NoCauseMax = T->NoCauseMax;
        D->RxFirmwareErrors = T->RxFirmwareErrors;
        D->SharedFlags = SharedFlags;
        ScheduleLocked(R);
    }
    KeReleaseSpinLock(&R->Lock, Irql);
}

VOID SwifiReportHardware(SWIFI_REPORT *R, SWIFI_HW_STEP Step, NTSTATUS Status)
{
    KIRQL Irql;
    KeAcquireSpinLock(&R->Lock, &Irql);
    R->Data.HardwareStep = Step;
    R->Data.HardwareStatus = Status;
    ScheduleLocked(R);
    KeReleaseSpinLock(&R->Lock, Irql);
}

VOID SwifiReportScan(SWIFI_REPORT *R, NTSTATUS Status)
{
    KIRQL Irql;
    KeAcquireSpinLock(&R->Lock,&Irql);
    ++R->Data.Scans;
    R->Data.ScanStatus = Status;
    ScheduleLocked(R);
    KeReleaseSpinLock(&R->Lock,Irql);
}

VOID SwifiReportPacketPath(SWIFI_REPORT *R, ULONG Mask, ULONG ReceiveCredits)
{
    KIRQL Irql;
    KeAcquireSpinLock(&R->Lock, &Irql);
    R->Data.PacketPath |= Mask;
    R->Data.ReceiveCredits = ReceiveCredits;
    ScheduleLocked(R);
    KeReleaseSpinLock(&R->Lock, Irql);
}

VOID SwifiReportSelection(SWIFI_REPORT *R, const SWIFI_JOIN_SELECTION *Selection)
{
    KIRQL Irql;
    KeAcquireSpinLock(&R->Lock, &Irql);
    R->Data.Selection = *Selection;
    R->Data.LeavePhase = SwifiLeaveNone;
    R->Data.LeaveStatus = STATUS_SUCCESS;
    ScheduleLocked(R);
    KeReleaseSpinLock(&R->Lock, Irql);
}

VOID SwifiReportJoin(SWIFI_REPORT *R, NTSTATUS Status)
{
    KIRQL Irql;
    KeAcquireSpinLock(&R->Lock,&Irql);
    ++R->Data.Attempts;
    R->Data.JoinStatus = Status;
    ScheduleLocked(R);
    KeReleaseSpinLock(&R->Lock,Irql);
}

VOID SwifiReportLeave(SWIFI_REPORT *R, SWIFI_LEAVE_PHASE Phase, NTSTATUS Status)
{
    KIRQL Irql;
    KeAcquireSpinLock(&R->Lock, &Irql);
    R->Data.LeavePhase = Phase;
    R->Data.LeaveStatus = Status;
    ScheduleLocked(R);
    KeReleaseSpinLock(&R->Lock, Irql);
}

VOID SwifiReportFilter(SWIFI_REPORT *R, ULONG Flags, ULONG Count, ULONG Mode, NTSTATUS Status)
{
    KIRQL Irql;
    KeAcquireSpinLock(&R->Lock,&Irql);
    R->Data.FilterFlags = Flags;
    R->Data.FilterCount = Count;
    R->Data.FilterMode = Mode;
    R->Data.FilterStatus = Status;
    ScheduleLocked(R);
    KeReleaseSpinLock(&R->Lock,Irql);
}

VOID SwifiReportDown(SWIFI_REPORT *R, const SWIFI_LINK_EVENT *E)
{
    KIRQL Irql;
    KeAcquireSpinLock(&R->Lock, &Irql);
    R->Data.DownType = E->Type;
    R->Data.DownStatus = E->Status;
    R->Data.DownReason = E->Reason;
    R->Data.DownFlags = E->Flags;
    ++R->Data.DownCount;
    ScheduleLocked(R);
    KeReleaseSpinLock(&R->Lock, Irql);
}

VOID SwifiReportTuning(SWIFI_REPORT *R, ULONG Unsupported)
{
    KIRQL Irql;
    KeAcquireSpinLock(&R->Lock, &Irql);
    if (R->Data.TuningUnsupported != Unsupported) {
        R->Data.TuningUnsupported = Unsupported;
        ScheduleLocked(R);
    }
    KeReleaseSpinLock(&R->Lock, Irql);
}

VOID SwifiReportKeys(SWIFI_REPORT *R, ULONG Mask, ULONG Adds, ULONG Removes)
{
    KIRQL Irql;
    KeAcquireSpinLock(&R->Lock,&Irql);
    if (R->Data.KeyMask != Mask || Adds || Removes) {
        R->Data.KeyMask = Mask;
        R->Data.KeyInstalls += Adds;
        R->Data.KeyRemovals += Removes;
        ScheduleLocked(R);
    }
    KeReleaseSpinLock(&R->Lock,Irql);
}

VOID SwifiReportCount(SWIFI_REPORT *R, SWIFI_REPORT_COUNTER Case)
{
    KIRQL Irql;
    KeAcquireSpinLock(&R->Lock,&Irql);
    /* Save the first observation immediately. Exact later counts are
     * included on the next transition/flush, without a disk write per RX. */
    R->CountsChanged = TRUE;
    if (++R->Data.Count[Case] == 1) ScheduleLocked(R);
    KeReleaseSpinLock(&R->Lock,Irql);
}

VOID SwifiReportFlush(SWIFI_REPORT *R)
{
    if (!R->Worker) return;
    KIRQL Irql;
    KeAcquireSpinLock(&R->Lock,&Irql);
    ScheduleLocked(R);
    KeReleaseSpinLock(&R->Lock,Irql);
    WdfWorkItemFlush(R->Worker);
}
