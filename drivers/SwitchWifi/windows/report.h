/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SWIFI_REPORT_H
#define SWIFI_REPORT_H
#include <ntddk.h>
#include <wdf.h>
struct SWIFI_WIN_TRANSPORT;
struct SWIFI_LINK_EVENT;

typedef enum SWIFI_BOOT_STEP {
    SwifiDeviceAdd = 1, SwifiPrepare, SwifiEnterD0, SwifiRadioOnline, SwifiStationStart,
    SwifiRuntimeFailure, SwifiQuiesce, SwifiStationCreate, SwifiStationInitialize
} SWIFI_BOOT_STEP;

typedef enum SWIFI_HW_STEP {
    SwifiHwIsolation = 1, SwifiHwInterrupt, SwifiHwMemory, SwifiHwDma,
    SwifiHwEndpoint, SwifiHwIntx, SwifiHwFirmware, SwifiHwRings, SwifiHwControl
} SWIFI_HW_STEP;

typedef enum SWIFI_REPORT_COUNTER {
    SwifiRxEtherBeforeKey, SwifiRxEtherUncertain, SwifiRxNativeClear,
    SwifiRxNativeProtected, SwifiRxMetaSeen, SwifiRxRssiSeen, SwifiRxMetaInvalid,
    SwifiRxShort, SwifiLinkRefreshFailed, SwifiDownReadFailed, SwifiMicEvent, SwifiMicCountermeasure,
    SwifiReportCounters
} SWIFI_REPORT_COUNTER;

typedef struct SWIFI_JOIN_SELECTION {
    ULONG Policy, Auth, Names, Offered, Accepted, Rejected;
} SWIFI_JOIN_SELECTION;

typedef enum SWIFI_LEAVE_PHASE {
    SwifiLeaveNone, SwifiLeaveCommand, SwifiLeaveEvent,
    SwifiLeaveReadback, SwifiLeaveConfirmed
} SWIFI_LEAVE_PHASE;

typedef struct SWIFI_REPORT_DATA {
    ULONG Session, Step, FailedStep, HardwareStep;
    ULONG PacketPath, ReceiveCredits;
    SWIFI_JOIN_SELECTION Selection;
    NTSTATUS HardwareStatus;
    NTSTATUS StepStatus, FailureStatus, ScanStatus, JoinStatus;
    ULONG LeavePhase;
    NTSTATUS LeaveStatus;
    ULONG Scans, Attempts, KeyInstalls, KeyRemovals, KeyMask;
    ULONG FilterFlags, FilterCount, FilterMode, IrqSeen, RingSeen;
    ULONG ChainMax, Yields, NoCauseMax, RxFirmwareErrors, SharedFlags;
    ULONG DownType, DownStatus, DownReason, DownFlags, DownCount, TuningUnsupported;
    NTSTATUS FilterStatus;
    ULONG Count[SwifiReportCounters];
} SWIFI_REPORT_DATA;

typedef struct SWIFI_REPORT {
    KSPIN_LOCK Lock;
    WDFWORKITEM Worker;
    BOOLEAN Scheduled, Dirty, CountsChanged;
    SWIFI_REPORT_DATA Data;
} SWIFI_REPORT;

VOID SwifiReportOpen(WDFDEVICE Device, SWIFI_REPORT *Report);
VOID SwifiReportStep(SWIFI_REPORT *R, SWIFI_BOOT_STEP Step, NTSTATUS Status);
VOID SwifiReportIo(SWIFI_REPORT *R, const struct SWIFI_WIN_TRANSPORT *T, ULONG SharedFlags);
VOID SwifiReportHardware(SWIFI_REPORT *R, SWIFI_HW_STEP Step, NTSTATUS Status);
VOID SwifiReportScan(SWIFI_REPORT *R, NTSTATUS Status);
VOID SwifiReportPacketPath(SWIFI_REPORT *R, ULONG Mask, ULONG ReceiveCredits);
VOID SwifiReportSelection(SWIFI_REPORT *R, const SWIFI_JOIN_SELECTION *Selection);
VOID SwifiReportJoin(SWIFI_REPORT *R, NTSTATUS Status);
VOID SwifiReportLeave(SWIFI_REPORT *R, SWIFI_LEAVE_PHASE Phase, NTSTATUS Status);
VOID SwifiReportDown(SWIFI_REPORT *R, const struct SWIFI_LINK_EVENT *Event);
VOID SwifiReportTuning(SWIFI_REPORT *R, ULONG Unsupported);
VOID SwifiReportFilter(SWIFI_REPORT *R, ULONG Flags, ULONG Count, ULONG Mode, NTSTATUS Status);
VOID SwifiReportKeys(SWIFI_REPORT *R, ULONG Mask, ULONG Adds, ULONG Removes);
VOID SwifiReportCount(SWIFI_REPORT *R, SWIFI_REPORT_COUNTER Case);
VOID SwifiReportFlush(SWIFI_REPORT *R);

#endif
