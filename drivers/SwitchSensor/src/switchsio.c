/* Switch Lite SIO gamepad and accelerometer on UART-C, ACPI\SWOA0902. */
#include <ntifs.h>
#include <ntstrsafe.h>
#include <wdf.h>
#include <acpiioct.h>
#include <gpio.h>
#include <vhf.h>
#include "sensor_status.h"
#include "sio_protocol.h"

enum { Data = 0, Ier, Fifo, Lcr, Mcr, Lsr, Msr, Scratch, Irda };
enum { RxCapacity = 1024, ResponseMs = 300, RxStallMs = 2, HidDepth = 64, RxIer = 0x15,
       IrqDrainBytes = 32, RxSliceUs = 500, RxWindowUs = 15000, IdleWindowUs = 18000,
       RxHardWindowUs = 24000, GatherUs = 2010, RecoverPioFrames = 64, PollPriority = 8,
       CrcLockRun = 8, CrcMissLimit = 8, CrcLearnLimit = 32, CrcRejectLimit = 16 };
#define MS_TO_100NS(ms) ((ULONGLONG)(ms) * 10000)

static UCHAR InputDescriptor[] = {
    0x05,0x01, 0x09,0x05, 0xA1,0x01, 0x85,0x01, /* Game Pad, report 1 */
    0x05,0x09, 0x19,0x01, 0x29,0x0E, 0x15,0x00, 0x25,0x01,
    0x75,0x01, 0x95,0x0E, 0x81,0x02, 0x95,0x02, 0x81,0x03,
    0x05,0x01, 0x09,0x39, 0x15,0x00, 0x25,0x07,
    0x75,0x04, 0x95,0x01, 0x81,0x42, 0x81,0x03, /* hat with null */
    0x09,0x30, 0x09,0x31, 0x09,0x33, 0x09,0x34,
    0x16,0x01,0x80, 0x26,0xFF,0x7F, 0x75,0x10, 0x95,0x04, 0x81,0x02, 0xC0,

    /* A separate mouse collection lets mouhid consume relative reports. */
    0x05,0x01, 0x09,0x02, 0xA1,0x01, 0x85,0x02, /* Mouse, report 2 */
    0x09,0x01, 0xA1,0x00,                        /* Pointer */
    0x05,0x09, 0x19,0x01, 0x29,0x03, 0x15,0x00, 0x25,0x01,
    0x75,0x01, 0x95,0x03, 0x81,0x02,             /* left, right and middle buttons */
    0x75,0x05, 0x95,0x01, 0x81,0x03,
    0x05,0x01, 0x09,0x30, 0x09,0x31, 0x09,0x38, 0x15,0x81, 0x25,0x7F,
    0x75,0x08, 0x95,0x03, 0x81,0x06,             /* signed relative X, Y and wheel */
    0x05,0x0C, 0x0A,0x38,0x02, 0x95,0x01, 0x81,0x06, 0xC0,0xC0,  /* AC Pan */

    /* Keyboard report 3 carries desktop keys and shortcuts. */
    0x05,0x01, 0x09,0x06, 0xA1,0x01, 0x85,0x03,
    0x05,0x07, 0x19,0xE0, 0x29,0xE7, 0x15,0x00, 0x25,0x01,
    0x75,0x01, 0x95,0x08, 0x81,0x02,             /* modifier bitmap */
    0x75,0x08, 0x95,0x01, 0x81,0x03,             /* reserved byte */
    0x19,0x00, 0x29,0x65, 0x15,0x00, 0x25,0x65,
    0x75,0x08, 0x95,0x06, 0x81,0x00, 0xC0        /* key usage array */
};
#pragma pack(push, 1)
typedef struct { UCHAR Id; USHORT Buttons; UCHAR Hat; SHORT Axis[4]; } PAD_REPORT;
#pragma pack(pop)
C_ASSERT(sizeof(PAD_REPORT) == 12);
C_ASSERT(sizeof(SIO_MOUSE_REPORT) == 6);
C_ASSERT(sizeof(SIO_KEYBOARD_REPORT) == 9);
C_ASSERT(sizeof(SWSIO_TIMING_STATS) == 32);
C_ASSERT(sizeof(SWSIO_CRC_STATS) == 28);

typedef struct {
    WDFDEVICE Device;
    WDFINTERRUPT Interrupt;
    HANDLE Thread;
    KWAIT_BLOCK GatherWaitBlocks[4]; /* worker-owned, nonpaged KMDF context */
    KTIMER DeadlineTimer;   /* ordinary cadence, handshake, watchdog and IRQ waits */
    PEX_TIMER SliceTimer, CadenceTimer; /* owned RX burst and active TX deadline */
    KEVENT StopEvent, WorkReady, SliceElapsed, CadenceElapsed;
    WDFIOTARGET Home;
    WDFSPINLOCK SnapshotLock;
    KSPIN_LOCK HidLock;
    volatile ULONG *Uart;
    VHFHANDLE Vhf;
    SWSENS_STATUS Sensor;
    SWSIO_CRC_STATS Crc;     /* SnapshotLock, reset once per D0 */
    UCHAR CrcRejectRun;      /* consecutive enforced mismatches, same lock as Crc */
    UCHAR Rx[RxCapacity];
    ULONG RxHead, RxCount, NotifyCount;  /* interrupt lock; NotifyCount is a ring watermark */
    BOOLEAN RxLost, IrqOn, FirstBurst, Stopping;  /* interrupt lock; IrqOn is also FIFO ownership */
    BOOLEAN Awaiting, SentInput, PassiveAllowed, PioRequest;
    ULONG CleanPio;         /* interrupt lock; consecutive clean solicited PIO replies */
    SIO_STREAM Stream;      /* single PASSIVE owner, joined before D0 exit */
    UCHAR Command;
    ULONGLONG SentAt, NextSend, NextVhf, LastReply, LastRxProgress;
    ULONGLONG IdleSlot; /* nominal idle deadline before ordinary timer rounding */
    ULONGLONG LastCrcReject; /* worker only, a complete input with a valid header */
    BOOLEAN HomeDown, Delivered;
    PAD_REPORT LastPad;
    ULONGLONG LastMouseTime;
    SIO_POINTER_STATE Pointer;
    UCHAR MouseButtons;  /* last state accepted by VHF */
    ULONG ReportedState;
    volatile LONG RxLosses, IrqCount;
    volatile LONG FastRequests, IdleRequests, InputFrames, PassiveWindows, WindowTimeouts;
    volatile LONG PassiveEnabled;  /* active-cadence RX eligibility, visible via timing IOCTL */
    BOOLEAN Running, ReadCredit, HidDraining, HidClosing;
    KEVENT HidQuiet;
    /* HidLock protects the FIFO, read credit and single VHF submit owner. */
    struct { UCHAR size, data[sizeof(PAD_REPORT)]; } HidReports[HidDepth];
    UCHAR HidSubmit[sizeof(PAD_REPORT)]; /* stable until the next VHF credit */
    ULONG HidHead, HidCount;
    SIO_CADENCE Cadence;
} SIO_DEVICE;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(SIO_DEVICE, SioDevice)

DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD Add;
static EVT_WDF_DEVICE_PREPARE_HARDWARE Prepare;
static EVT_WDF_DEVICE_RELEASE_HARDWARE Release;
static EVT_WDF_DEVICE_D0_ENTRY EnterD0;
static EVT_WDF_DEVICE_D0_ENTRY_POST_INTERRUPTS_ENABLED Start;
static EVT_WDF_DEVICE_D0_EXIT_PRE_INTERRUPTS_DISABLED Stop;
static EVT_WDF_DEVICE_D0_EXIT ExitD0;
static EVT_WDF_INTERRUPT_ISR Receive;
static EVT_WDF_INTERRUPT_ENABLE Enable;
static EVT_WDF_INTERRUPT_DISABLE Disable;
static KSTART_ROUTINE Poll;
static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL ReadSensor;

static ULONG ReadReg(SIO_DEVICE *D, ULONG Reg) { return READ_REGISTER_ULONG(D->Uart + Reg); }
static VOID WriteReg(SIO_DEVICE *D, ULONG Reg, ULONG Value) { WRITE_REGISTER_ULONG(D->Uart + Reg, Value); }

static VOID TraceState(SIO_DEVICE *D, ULONG State)
{
    WDFKEY Key;
    DECLARE_CONST_UNICODE_STRING(Name, L"SioState");
    if (State == D->ReportedState) return;
    D->ReportedState = State;
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(D->Device, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE,
                                           WDF_NO_OBJECT_ATTRIBUTES, &Key))) {
        (VOID)WdfRegistryAssignULong(Key, &Name, State);
        WdfRegistryClose(Key);
    }
}

static NTSTATUS BoardPower(WDFDEVICE Device, ULONG On)
{
    ACPI_EVAL_INPUT_BUFFER_SIMPLE_INTEGER Input = {0};
    ACPI_EVAL_OUTPUT_BUFFER Reply = {0};
    WDF_MEMORY_DESCRIPTOR In, Out;
    WDF_REQUEST_SEND_OPTIONS Options;
    ULONG_PTR Bytes = 0;
    Input.Signature = ACPI_EVAL_INPUT_BUFFER_SIMPLE_INTEGER_SIGNATURE;
    RtlCopyMemory(Input.MethodName, "SPWR", 4);
    Input.IntegerArgument = On;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&In, &Input, sizeof(Input));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&Out, &Reply, sizeof(Reply));
    WDF_REQUEST_SEND_OPTIONS_INIT(&Options, WDF_REQUEST_SEND_OPTION_TIMEOUT | WDF_REQUEST_SEND_OPTION_IGNORE_TARGET_STATE);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&Options, WDF_REL_TIMEOUT_IN_MS(1500));
    NTSTATUS Status = WdfIoTargetSendIoctlSynchronously(WdfDeviceGetIoTarget(Device), NULL,
        IOCTL_ACPI_EVAL_METHOD, &In, &Out, &Options, &Bytes);
    if (!NT_SUCCESS(Status)) return Status;
    if (Bytes < sizeof(Reply) || Reply.Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE ||
        Reply.Count != 1 || Reply.Argument[0].Type != ACPI_METHOD_ARGUMENT_INTEGER ||
        Reply.Argument[0].DataLength != sizeof(ULONG) || Reply.Argument[0].Argument != 1)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    return STATUS_SUCCESS;
}

static NTSTATUS OpenHome(SIO_DEVICE *D, LARGE_INTEGER Id)
{
    WCHAR Text[64];
    UNICODE_STRING Path;
    WDF_IO_TARGET_OPEN_PARAMS Open;
    RtlInitEmptyUnicodeString(&Path, Text, sizeof(Text));
    NTSTATUS Status = RtlUnicodeStringPrintf(&Path, L"\\Device\\RESOURCE_HUB\\%016I64x", (ULONG64)Id.QuadPart);
    if (!NT_SUCCESS(Status)) return Status;
    Status = WdfIoTargetCreate(D->Device, WDF_NO_OBJECT_ATTRIBUTES, &D->Home);
    if (!NT_SUCCESS(Status)) return Status;
    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&Open, &Path, GENERIC_READ);
    return WdfIoTargetOpen(D->Home, &Open);
}

static VOID SampleHome(SIO_DEVICE *D)
{
    UCHAR Pins = 0;
    ULONG_PTR Bytes = 0;
    WDF_MEMORY_DESCRIPTOR Out;
    WDF_REQUEST_SEND_OPTIONS Options;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&Out, &Pins, sizeof(Pins));
    WDF_REQUEST_SEND_OPTIONS_INIT(&Options, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&Options, WDF_REL_TIMEOUT_IN_MS(30));
    if (NT_SUCCESS(WdfIoTargetSendIoctlSynchronously(D->Home, NULL, IOCTL_GPIO_READ_PINS,
        NULL, &Out, &Options, &Bytes)) && Bytes == sizeof(Pins))
        D->HomeDown = !(Pins & 1);
}

/* HidLock is never held through VHF: submission can synchronously grant
 * the next credit. While HidDraining is set the head belongs to this submitter. */
static VOID DrainHid(SIO_DEVICE *d)
{
    KIRQL irql;
    KeAcquireSpinLock(&d->HidLock,&irql);
    if (d->HidDraining || d->HidClosing || !d->Vhf || !d->HidCount || !d->ReadCredit) {
        KeReleaseSpinLock(&d->HidLock,irql);
        return;
    }
    d->HidDraining = TRUE;
    KeClearEvent(&d->HidQuiet);
    do {
        ULONG head = d->HidHead;
        HID_XFER_PACKET x = {0};
        x.reportBufferLen = d->HidReports[head].size;
        RtlCopyMemory(d->HidSubmit,d->HidReports[head].data,x.reportBufferLen);
        x.reportBuffer = d->HidSubmit;
        x.reportId = x.reportBuffer[0];
        d->ReadCredit = FALSE;
        KeReleaseSpinLock(&d->HidLock,irql);
        NTSTATUS status = VhfReadReportSubmit(d->Vhf,&x);
        KeAcquireSpinLock(&d->HidLock,&irql);
        if (!NT_SUCCESS(status)) break;
        d->HidHead = (head + 1) % HidDepth;
        --d->HidCount;
    } while (!d->HidClosing && d->ReadCredit && d->HidCount);
    d->HidDraining = FALSE;
    KeSetEvent(&d->HidQuiet,IO_NO_INCREMENT,FALSE);
    KeReleaseSpinLock(&d->HidLock,irql);
}

/* A read credit is for the queued HID reports. It never schedules UART traffic. */
static EVT_VHF_READY_FOR_NEXT_READ_REPORT ReadReady;
static VOID ReadReady(PVOID context)
{
    SIO_DEVICE *d = context;
    KIRQL irql;
    KeAcquireSpinLock(&d->HidLock, &irql);
    d->ReadCredit = !d->HidClosing;
    BOOLEAN stopped = !d->Running;
    if (!stopped && d->ReadCredit && d->HidCount && !d->HidDraining)
        KeSetEvent(&d->WorkReady, IO_NO_INCREMENT, FALSE);
    KeReleaseSpinLock(&d->HidLock, irql);
    if (stopped) DrainHid(d);
}

static VOID AppendHidLocked(SIO_DEVICE *d, const VOID *report, UCHAR size)
{
    ULONG tail = (d->HidHead + d->HidCount) % HidDepth;
    d->HidReports[tail].size = size;
    RtlCopyMemory(d->HidReports[tail].data,report,size);
    ++d->HidCount;
}

static NTSTATUS QueueHid(SIO_DEVICE *d, const HID_XFER_PACKET *x)
{
    if (x->reportBufferLen > sizeof(d->HidReports[0].data)) return STATUS_INVALID_BUFFER_SIZE;
    DrainHid(d);
    KIRQL irql;
    KeAcquireSpinLock(&d->HidLock,&irql);
    if (d->HidClosing || d->HidCount == HidDepth) {
        KeReleaseSpinLock(&d->HidLock,irql);
        return STATUS_DEVICE_BUSY;
    }
    AppendHidLocked(d,x->reportBuffer,(UCHAR)x->reportBufferLen);
    KeReleaseSpinLock(&d->HidLock,irql);
    DrainHid(d);
    return STATUS_SUCCESS;
}

static NTSTATUS StartHid(SIO_DEVICE *D)
{
    VHF_CONFIG C;
    VHF_CONFIG_INIT(&C, WdfDeviceWdmGetDeviceObject(D->Device), sizeof(InputDescriptor), InputDescriptor);
    C.VhfClientContext = D;
    C.EvtVhfReadyForNextReadReport = ReadReady;
    NTSTATUS Status = VhfCreate(&C, &D->Vhf);
    if (NT_SUCCESS(Status)) {
        Status = VhfStart(D->Vhf);
        if (!NT_SUCCESS(Status)) {
            VhfDelete(D->Vhf, TRUE);
            D->Vhf = NULL;
        }
    } else D->Vhf = NULL;
    return Status;
}

static VOID SubmitPad(SIO_DEVICE *D, const SIO_PAD *Pad)
{
    PAD_REPORT Report;
    HID_XFER_PACKET Xfer;
    if (!D->Vhf) return;
    Report.Id = 1;
    Report.Buttons = Pad->buttons | (D->HomeDown ? (1u << 12) : 0);
    Report.Hat = Pad->hat;
    RtlCopyMemory(Report.Axis, Pad->axis, sizeof(Report.Axis));
    if (D->Delivered && RtlEqualMemory(&D->LastPad, &Report, sizeof(Report))) return;
    Xfer.reportId = Report.Id;
    Xfer.reportBuffer = (PUCHAR)&Report;
    Xfer.reportBufferLen = sizeof(Report);
    if (NT_SUCCESS(QueueHid(D, &Xfer))) {
        D->LastPad = Report;
        D->Delivered = TRUE;
    }
}

static VOID SendMouseReport(SIO_DEVICE *D, SIO_MOUSE_REPORT *Report)
{
    HID_XFER_PACKET xfer;
    if (!D->Vhf || (!Report->dx && !Report->dy && !Report->wheel && !Report->pan &&
                    Report->buttons == D->MouseButtons)) return;
    xfer.reportId = Report->id;
    xfer.reportBuffer = (PUCHAR)Report;
    xfer.reportBufferLen = sizeof(*Report);
    if (NT_SUCCESS(QueueHid(D, &xfer)))
        D->MouseButtons = Report->buttons;
}

static VOID SubmitKeyboard(SIO_DEVICE *D)
{
    SIO_KEYBOARD_REPORT report;
    while (D->Vhf && SioNextKeyboardReport(&D->Pointer, &report)) {
        HID_XFER_PACKET xfer;
        xfer.reportId = report.id;
        xfer.reportBuffer = (PUCHAR)&report;
        xfer.reportBufferLen = sizeof(report);
        if (!NT_SUCCESS(QueueHid(D, &xfer))) return;
        SioKeyboardReportAccepted(&D->Pointer);
    }
}

static BOOLEAN SubmitDesktop(SIO_DEVICE *D, const SIO_PAD *Pad, ULONGLONG Now)
{
    ULONGLONG delta = D->LastMouseTime ? Now - D->LastMouseTime : 0;
    unsigned ms = (unsigned)(min(delta, MS_TO_100NS(32)) / 10000);
    SIO_MOUSE_REPORT report = SioPointerReport(&D->Pointer, Pad, ms);
    BOOLEAN active = report.dx || report.dy || report.wheel || report.pan || report.buttons;
    D->LastMouseTime = Now;
    /* MOUSE_INPUT_DATA has one ButtonData field for wheel deltas. Give a
     * diagonal scroll a packet per axis and include pointer motion only once. */
    if (report.wheel && report.pan) {
        SIO_MOUSE_REPORT vertical = report;
        vertical.pan = 0;
        SendMouseReport(D, &vertical);
        report.dx = report.dy = report.wheel = 0;
    }
    SendMouseReport(D, &report);
    SubmitKeyboard(D);
    return active;
}

static VOID Neutral(SIO_DEVICE *D)
{
    const SIO_PAD Pad = {0, SioNeutralHat, 0, {0,0,0,0}};
    D->Cadence.neutral = FALSE;
    D->HomeDown = FALSE;
    SIO_MOUSE_REPORT mouse = {2, 0, 0, 0, 0, 0};
    D->LastMouseTime = 0;
    SioPointerResync(&D->Pointer);
    SendMouseReport(D, &mouse);
    SubmitKeyboard(D);
    SubmitPad(D, &Pad);
    WdfSpinLockAcquire(D->SnapshotLock);
    D->Sensor.Flags = 0;
    WdfSpinLockRelease(D->SnapshotLock);
}

/* PioRequest belongs to the worker. An IRQ loss also breaks the streak
 * under the same lock that decides when the next PASSIVE probe is allowed. */
static VOID FinishPioInput(SIO_DEVICE *d, BOOLEAN clean)
{
    if (!d->PioRequest) return;
    d->PioRequest = FALSE;
    WdfInterruptAcquireLock(d->Interrupt);
    if (!clean || d->RxLost || d->Stopping) d->CleanPio = 0;
    else if (++d->CleanPio == RecoverPioFrames) {
        d->CleanPio = 0;
        InterlockedExchange(&d->PassiveEnabled, TRUE);
    }
    WdfInterruptReleaseLock(d->Interrupt);
}

/* Only well-formed full input reports participate. Compute the CRC at PASSIVE
 * before taking the snapshot lock. The lock publishes one coherent IOCTL sample. */
static BOOLEAN AcceptPayloadCrc(SIO_DEVICE *d, BOOLEAN match)
{
    BOOLEAN accept = TRUE;
    WdfSpinLockAcquire(d->SnapshotLock);
    SWSIO_CRC_STATS *crc = &d->Crc;
    ++crc->FullFrames;
    if (!match) ++crc->Mismatches;
    if (crc->State == SioCrcLearning) {
        ++crc->LearningFrames;
        crc->MatchRun = match ? crc->MatchRun + 1 : 0;
        if (crc->MatchRun == CrcLockRun) crc->State = SioCrcEnforced;
        else if (crc->Mismatches >= CrcMissLimit || crc->LearningFrames == CrcLearnLimit)
            crc->State = SioCrcDisabled;
    } else if (crc->State == SioCrcEnforced) {
        if (match) d->CrcRejectRun = 0;
        else if (++d->CrcRejectRun == CrcRejectLimit) crc->State = SioCrcDisabled;
        else {
            ++crc->Rejected;
            accept = FALSE;
        }
    }
    WdfSpinLockRelease(d->SnapshotLock);
    return accept;
}

static VOID Frame(SIO_DEVICE *D, ULONGLONG Now)
{
    const UCHAR *P = D->Stream.bytes;
    if (P[1] != (D->Command | SioAck)) return;
    if (P[4] != 0) {
        FinishPioInput(D, FALSE);
        return;
    }
    if (D->Command != SioInput) {
        if (!D->Awaiting) return;
        D->LastReply = Now;
        D->LastRxProgress = 0; /* accepted packet closes this RX burst */
        D->Awaiting = FALSE;
        D->Command = D->Command == SioInit ? SioVersion : SioInput;
        D->NextSend = 0;
        TraceState(D, D->Command);
        return;
    }
    SIO_PAD Pad;
    SIO_MOTION Motion;
    ULONG length = D->Stream.total - SioHeaderBytes;
    const UCHAR *payload = P + SioHeaderBytes;
    BOOLEAN valid = (BOOLEAN)SioInputReport(payload, length, &Pad, &Motion);
    if (valid && length == SioFullInputPayload) {
        valid = AcceptPayloadCrc(D, SioCrc8(payload, length) == P[6]);
        if (!valid) D->LastCrcReject = Now;
    }
    FinishPioInput(D, valid);
    if (!valid) return;
    D->LastReply = Now;
    D->LastRxProgress = 0;
    D->Awaiting = FALSE;
    InterlockedIncrement(&D->InputFrames);
    SampleHome(D);
    if (!D->Vhf && Now >= D->NextVhf) {
        NTSTATUS Status = StartHid(D);
        if (!NT_SUCCESS(Status)) TraceState(D, (ULONG)Status);
        D->NextVhf = Now + MS_TO_100NS(1000);
    }
    BOOLEAN mouseActive = FALSE;
    if (D->Vhf) {
        TraceState(D, SioInput | SioAck);
        mouseActive = SubmitDesktop(D, &Pad, Now);
        SubmitPad(D, &Pad);
    }
    SioObserve(&D->Cadence, &Pad, D->HomeDown || mouseActive, Now);
    if (D->SentInput && SioPeriodMs(&D->Cadence, Now) == SioFastMs) {
        D->IdleSlot = 0;
        D->NextSend = D->SentAt + MS_TO_100NS(SioFastMs);
    } else if (D->SentInput && !D->IdleSlot) {
        D->IdleSlot = D->NextSend = D->SentAt + MS_TO_100NS(SioIdleMs);
    }
    if (Motion.count) {
        WdfSpinLockAcquire(D->SnapshotLock);
        D->Sensor.Flags = SENS_IMU_VALID;
        D->Sensor.AccelX = Motion.accelMg[0];
        D->Sensor.AccelY = Motion.accelMg[1];
        D->Sensor.AccelZ = Motion.accelMg[2];
        D->Sensor.Samples += Motion.count;
        WdfSpinLockRelease(D->SnapshotLock);
    } else if (D->Stream.total >= SioHeaderBytes + 13 && (P[SioHeaderBytes + 12] >> 4) == 15) {
        WdfSpinLockAcquire(D->SnapshotLock);
        D->Sensor.Flags = 0;
        WdfSpinLockRelease(D->SnapshotLock);
    }
}

/* Called with the interrupt lock held. One count per discarded batch. */
static VOID MarkRxLost(SIO_DEVICE *d)
{
    if (!d->RxLost) {
        d->CleanPio = 0;
        InterlockedExchange(&d->PassiveEnabled, 0);
        d->RxLost = TRUE;
        InterlockedIncrement(&d->RxLosses);
    }
}

/* IER and the receive owner change together under the framework interrupt lock.
 * An ISR already in flight finishes before PASSIVE code gets the FIFO. */
static VOID SetRxIrq(SIO_DEVICE *d, BOOLEAN on)
{
    WriteReg(d, Ier, on ? RxIer : 0);
    (VOID)ReadReg(d, Ier); /* complete the APB write before transferring ownership */
    d->IrqOn = on;
}

/* LSR reads acknowledge line errors. Consume the caller's first status and
 * keep the same 32-byte DIRQL limit at the ISR and both ownership handoffs. */
static VOID DrainFifoLocked(SIO_DEVICE *d, ULONG status)
{
    for (ULONG i = 0; i < IrqDrainBytes; ++i) {
        if (i) status = ReadReg(d, Lsr);
        if (status & 0x1e) MarkRxLost(d);
        if (!(status & 1)) break;
        UCHAR byte = (UCHAR)ReadReg(d, Data);
        if (d->RxCount < RxCapacity) {
            d->Rx[(d->RxHead + d->RxCount) % RxCapacity] = byte;
            ++d->RxCount;
        } else MarkRxLost(d);
    }
}

static BOOLEAN Receive(WDFINTERRUPT interrupt, ULONG message)
{
    SIO_DEVICE *d = SioDevice(WdfInterruptGetDevice(interrupt));
    UNREFERENCED_PARAMETER(message);
    if (!d->IrqOn || (ReadReg(d, Fifo) & 1)) return FALSE;
    InterlockedIncrement(&d->IrqCount);
    if (d->FirstBurst) {
        d->FirstBurst = FALSE;
        SetRxIrq(d, FALSE);
        (VOID)WdfInterruptQueueDpcForIsr(interrupt);
        return TRUE;
    }
    BOOLEAN empty = !d->RxCount && !d->RxLost;
    DrainFifoLocked(d, ReadReg(d, Lsr));
    BOOLEAN reached = d->NotifyCount && (d->RxCount >= d->NotifyCount || d->RxLost);
    if (reached) d->NotifyCount = 0;
    if (reached || (empty && (d->RxCount || d->RxLost)))
        (VOID)WdfInterruptQueueDpcForIsr(interrupt);
    return TRUE;
}

static EVT_WDF_INTERRUPT_DPC NotifyRx;
static VOID NotifyRx(WDFINTERRUPT interrupt, WDFOBJECT device)
{
    UNREFERENCED_PARAMETER(interrupt);
    KeSetEvent(&SioDevice((WDFDEVICE)device)->WorkReady, IO_NO_INCREMENT, FALSE);
}

static NTSTATUS Enable(WDFINTERRUPT interrupt, WDFDEVICE device)
{
    UNREFERENCED_PARAMETER(interrupt);
    SetRxIrq(SioDevice(device), TRUE);
    return STATUS_SUCCESS;
}

static NTSTATUS Disable(WDFINTERRUPT interrupt, WDFDEVICE device)
{
    UNREFERENCED_PARAMETER(interrupt);
    SetRxIrq(SioDevice(device), FALSE);
    return STATUS_SUCCESS;
}

static ULONGLONG Now100ns(VOID)
{
    ULONGLONG counter;
    return KeQueryInterruptTimePrecise(&counter);
}

/* Only documented dispatcher types enter the wait array. The ordinary timer
 * has no DPC, and a work/stop wake disarms it before returning to the caller. */
static NTSTATUS WaitUntil(SIO_DEVICE *d, ULONGLONG due)
{
    PVOID objects[] = {&d->StopEvent, &d->DeadlineTimer, &d->WorkReady};
    ULONGLONG now = Now100ns();
    if (KeReadStateEvent(&d->StopEvent)) return STATUS_WAIT_0;
    if (now >= due) return STATUS_WAIT_1;
    LARGE_INTEGER delay;
    delay.QuadPart = -(LONGLONG)(due - now);
    KeSetTimer(&d->DeadlineTimer, delay, NULL);
    NTSTATUS status = KeWaitForMultipleObjects(3, objects, WaitAny, Executive,
                                               KernelMode, FALSE, NULL, NULL);
    if (status != STATUS_WAIT_1) KeCancelTimer(&d->DeadlineTimer);
    return status;
}

static EXT_CALLBACK TimerExpired;
static VOID TimerExpired(PEX_TIMER timer, PVOID context)
{
    UNREFERENCED_PARAMETER(timer);
    KeSetEvent((PKEVENT)context, IO_NO_INCREMENT, FALSE);
}

/* An early exit is possible only on Stop. In that case the worker exits and
 * ExDeleteTimer waits for the final callback before this event is reused. */
static VOID WaitSlice(SIO_DEVICE *d, ULONGLONG deadline)
{
    PVOID objects[] = {&d->StopEvent, &d->SliceElapsed};
    ULONGLONG now = Now100ns();
    if (now >= deadline || KeReadStateEvent(&d->StopEvent)) return;
    ULONGLONG ticks = min(deadline - now, RxSliceUs * 10ULL);
    KeClearEvent(&d->SliceElapsed);
    ExSetTimer(d->SliceTimer, -(LONGLONG)ticks, 0, NULL);
    (VOID)KeWaitForMultipleObjects(2, objects, WaitAny, Executive, KernelMode, FALSE, NULL, NULL);
}

static VOID ParseRing(SIO_DEVICE *d)
{
    UCHAR bytes[128];
    for (ULONG copied = 0; copied < RxCapacity; copied += sizeof(bytes)) {
        WdfInterruptAcquireLock(d->Interrupt);
        d->NotifyCount = 0;
        BOOLEAN lost = d->RxLost;
        if (lost) {
            d->RxHead = d->RxCount = 0;
            d->RxLost = FALSE;
            d->PioRequest = FALSE;
            d->Stream.used = 0;
        }
        ULONG count = min(d->RxCount, (ULONG)sizeof(bytes));
        ULONG first = min(count, RxCapacity - d->RxHead);
        RtlCopyMemory(bytes, d->Rx + d->RxHead, first);
        RtlCopyMemory(bytes + first, d->Rx, count - first);
        d->RxHead = (d->RxHead + count) % RxCapacity;
        d->RxCount -= count;
        WdfInterruptReleaseLock(d->Interrupt);
        ULONGLONG received = (lost || count) ? Now100ns() : 0;
        if (lost) d->LastRxProgress = received;
        for (ULONG i = 0; i < count; ++i) {
            /* A valid frame clears progress. Subsequent bytes in the same
             * batch begin a new quiet interval, even if they are just noise. */
            d->LastRxProgress = received;
            if (SioPush(&d->Stream, bytes[i])) {
                if (KeReadStateEvent(&d->StopEvent)) return;
                Frame(d, Now100ns());
            }
        }
        if (count < sizeof(bytes) || KeReadStateEvent(&d->StopEvent)) break;
    }
}

/* Keep RX enabled during MCU turnaround. Only the first owned interrupt masks
 * it. A stale DPC or HID credit can wake the thread, but cannot grant the FIFO. */
static BOOLEAN WaitForBurst(SIO_DEVICE *d, ULONGLONG deadline)
{
    while (!KeReadStateEvent(&d->StopEvent)) {
        WdfInterruptAcquireLock(d->Interrupt);
        BOOLEAN owned = !d->IrqOn && !d->Stopping;
        WdfInterruptReleaseLock(d->Interrupt);
        if (owned) return TRUE;
        if (Now100ns() >= deadline) break;
        (VOID)WaitUntil(d, deadline);
    }
    return FALSE;
}

/* Sixteen idle replies span at least 320 ms. A complete CRC-rejected input
 * proves the link is answering while the fuse qualifies, without delivering it. */
static ULONGLONG LinkDeadline(SIO_DEVICE *d)
{
    return max(d->LastReply, d->LastCrcReject) + MS_TO_100NS(ResponseMs);
}

static VOID ReceiveWindow(SIO_DEVICE *d, ULONG period)
{
    ULONG windowUs = period == SioFastMs ? RxWindowUs : IdleWindowUs;
    ULONGLONG hardEnd = min(d->SentAt + RxHardWindowUs * 10ULL, LinkDeadline(d));
    ULONGLONG nominalEnd = min(d->SentAt + windowUs * 10ULL, hardEnd);
    ULONGLONG deadline = nominalEnd;
    unsigned budget = sizeof(d->Stream.bytes);
    BOOLEAN complete = FALSE, damaged = FALSE;
    InterlockedIncrement(&d->PassiveWindows);
    BOOLEAN owned = WaitForBurst(d, min(deadline, d->SentAt + MS_TO_100NS(period)));
    while (owned && budget && Now100ns() < deadline && !KeReadStateEvent(&d->StopEvent)) {
        unsigned before = budget;
        while (budget) {
            ULONG status = ReadReg(d, Lsr);
            damaged = (status & 0x1e) != 0;
            if (damaged || !(status & 1)) break;
            --budget;
            complete = (BOOLEAN)SioPush(&d->Stream, (UCHAR)ReadReg(d, Data));
            if (complete) break;
        }
        ULONGLONG now = Now100ns();
        if (budget != before) {
            d->LastRxProgress = now;
            /* At a 16-byte RTS watermark a 1.5 ms dispatch floor can take
             * 13 sleeps. Extend only a progressing, header-checked frame. */
            if (d->Stream.used >= SioHeaderBytes)
                deadline = min(hardEnd, max(nominalEnd, now + MS_TO_100NS(RxStallMs)));
        }
        if (complete || damaged || !budget) break;
        ULONGLONG wakeBy = deadline;
        if (budget == before) {
            ULONGLONG retry = max(d->NextSend, d->LastRxProgress + MS_TO_100NS(RxStallMs));
            if (now >= retry) break;
            wakeBy = min(deadline, retry);
        }
        WaitSlice(d, wakeBy);
    }
    WdfInterruptAcquireLock(d->Interrupt);
    BOOLEAN stop = d->Stopping;
    d->FirstBurst = FALSE;
    if (damaged) MarkRxLost(d);
    if (!stop && !d->IrqOn) {
        SetRxIrq(d, TRUE);
        DrainFifoLocked(d, ReadReg(d, Lsr));
    }
    WdfInterruptReleaseLock(d->Interrupt);
    if (stop) return;
    if (complete) Frame(d, Now100ns()); /* GPIO, VHF and registry I/O only after unmask */
    else {
        if (!damaged) InterlockedIncrement(&d->WindowTimeouts);
        InterlockedExchange(&d->PassiveEnabled, 0);
        /* Keep a clean partial frame. The IRQ receiver can finish it before
         * the outstanding request expires; a timeout never starts a new input. */
    }
}

static VOID ResetLink(SIO_DEVICE *d)
{
    if (d->Command != SioInit) Neutral(d);
    WdfInterruptAcquireLock(d->Interrupt);
    d->CleanPio = 0;
    WdfInterruptReleaseLock(d->Interrupt);
    d->Command = SioInit;
    d->PioRequest = d->SentInput = d->Awaiting = FALSE;
    d->Stream.used = 0;
    d->IdleSlot = d->NextSend = 0;
    TraceState(d, SioInit);
}

static VOID Transmit(SIO_DEVICE *d)
{
    UCHAR command[SioHeaderBytes];
    ULONG period = SioPeriodMs(&d->Cadence, Now100ns());
    SioCommand(d->Command, command);
    WdfInterruptAcquireLock(d->Interrupt);
    ULONG status = ReadReg(d, Lsr); /* reading LSR can acknowledge a line error */
    if (!d->Stopping && !d->RxCount) DrainFifoLocked(d, status);
    else if (status & 0x1e) MarkRxLost(d);
    BOOLEAN pending = d->RxCount || d->RxLost;
    /* Poll has waited for the request deadline and for any partial reply to
     * go quiet. Check both FIFO and ring before retiring that transaction. */
    if (!pending && !d->Stopping) {
        if (d->Awaiting) d->CleanPio = 0; /* previous request expired */
        d->PioRequest = d->Awaiting = FALSE;
        d->Stream.used = 0;
    }
    BOOLEAN ready = (status & 0x20) != 0 && !(status & 0x1f) && !d->Stopping && !pending;
    /* Idle replies use the existing IRQ receiver. Repeated 500 us RX slices
     * would otherwise keep the high-resolution clock busy between idle TXs. */
    BOOLEAN window = ready && d->Command == SioInput && d->PassiveEnabled && period == SioFastMs;
    BOOLEAN qualifyPio = d->PassiveAllowed && !d->PassiveEnabled;
    d->FirstBurst = window;
    WdfInterruptReleaseLock(d->Interrupt);
    if (pending) {
        d->LastRxProgress = Now100ns();
        return; /* parse before retry; errors and stray bytes also require quiet */
    }
    if (!ready) {
        d->NextSend = Now100ns() + MS_TO_100NS(d->Command == SioInit ? 100 : SioFastMs);
        return;
    }
    for (unsigned i = 0; i < sizeof(command); ++i) WriteReg(d, Data, command[i]);
    d->SentAt = Now100ns();
    d->Awaiting = TRUE;
    if (d->Command == SioInput) {
        d->PioRequest = qualifyPio && !window;
        d->SentInput = TRUE;
        d->NextSend = d->SentAt + MS_TO_100NS(SioFastMs);
        if (period == SioFastMs) {
            d->IdleSlot = 0;
            InterlockedIncrement(&d->FastRequests);
        } else {
            /* Keep the 20 ms phase across ordinary tick rounding. After a
             * missed slot start afresh, with at least 8 ms between requests. */
            ULONGLONG step = MS_TO_100NS(SioIdleMs);
            if (!d->IdleSlot || d->IdleSlot > d->SentAt || d->SentAt >= d->IdleSlot + step)
                d->IdleSlot = d->SentAt;
            d->IdleSlot += step;
            d->NextSend = max(d->NextSend, d->IdleSlot);
            InterlockedIncrement(&d->IdleRequests);
        }
        if (window) ReceiveWindow(d, period);
    } else d->NextSend = d->SentAt + MS_TO_100NS(100);
}

static ULONGLONG RequestDue(SIO_DEVICE *d)
{
    ULONGLONG quiet = d->LastRxProgress + MS_TO_100NS(RxStallMs);
    return max(quiet, d->NextSend);
}

/* Only a new, incomplete input frame benefits from the short gather delay.
 * The tail of a frame the worker has already started is ready to parse. */
static BOOLEAN NeedsRxGather(SIO_DEVICE *d)
{
    if (d->Command != SioInput || d->Stream.used) return FALSE;
    WdfInterruptAcquireLock(d->Interrupt);
    ULONG head = d->RxHead, count = d->RxCount;
    ULONG expected = SioHeaderBytes;
    if (count >= SioHeaderBytes)
        expected += d->Rx[(head + 2) % RxCapacity] | ((ULONG)d->Rx[(head + 3) % RxCapacity] << 8);
    BOOLEAN gather = !d->RxLost && count && d->Rx[head] == 0x92 &&
                     expected <= sizeof(d->Stream.bytes) && count < expected;
    if (gather) d->NotifyCount = expected;
    WdfInterruptReleaseLock(d->Interrupt);
    return gather;
}

/* WorkReady can supersede this one-shot (for example, a newly idle report).
 * Cancel on every exit. A late callback can only signal the event; Poll
 * always rechecks the precise deadline before transmitting. */
static VOID WaitFastSend(SIO_DEVICE *d, ULONGLONG due)
{
    PVOID objects[] = {&d->StopEvent, &d->CadenceElapsed, &d->WorkReady, &d->DeadlineTimer};
    ULONGLONG now = Now100ns();
    if (now >= due || KeReadStateEvent(&d->StopEvent)) return;
    KeClearEvent(&d->CadenceElapsed);
    ExSetTimer(d->CadenceTimer, -(LONGLONG)(due - now), 0, NULL);
    NTSTATUS status = KeWaitForMultipleObjects(3, objects, WaitAny, Executive, KernelMode, FALSE, NULL, NULL);
    if (status == STATUS_WAIT_2) {
        DrainHid(d);
        now = Now100ns();
        if (now < due && NeedsRxGather(d)) {
            /* The gather uses the ordinary timer. A complete frame, HID
             * credit or the original active TX deadline can end it sooner. */
            LARGE_INTEGER delay;
            delay.QuadPart = -(LONGLONG)min(due - now, GatherUs * 10ULL);
            KeSetTimer(&d->DeadlineTimer, delay, NULL);
            status = KeWaitForMultipleObjects(4, objects, WaitAny, Executive, KernelMode, FALSE,
                                              NULL, d->GatherWaitBlocks);
            if (status != STATUS_WAIT_3) KeCancelTimer(&d->DeadlineTimer);
            if (status == STATUS_WAIT_2) DrainHid(d);
        }
    }
    ExCancelTimer(d->CadenceTimer, NULL);
}

static VOID WaitForWork(SIO_DEVICE *d, ULONGLONG due)
{
    BOOLEAN fast = d->Command == SioInput && d->SentInput && due == d->NextSend &&
                   due == d->SentAt + MS_TO_100NS(SioFastMs) &&
                   SioPeriodMs(&d->Cadence, Now100ns()) == SioFastMs;
    if (fast) {
        WaitFastSend(d, due);
        return;
    }
    if (WaitUntil(d, due) != STATUS_WAIT_2) return;
    DrainHid(d);
    if (NeedsRxGather(d)) {
        ULONGLONG gather = Now100ns() + GatherUs * 10ULL;
        /* A credit arriving during the gather gets serviced immediately too. */
        if (WaitUntil(d, min(due, gather)) == STATUS_WAIT_2) DrainHid(d);
    }
}

static VOID Poll(PVOID context)
{
    SIO_DEVICE *d = context;
    (VOID)KeSetPriorityThread(KeGetCurrentThread(), PollPriority);
    while (!KeReadStateEvent(&d->StopEvent)) {
        ParseRing(d);
        ULONGLONG now = Now100ns();
        if (d->Command != SioInit && now >= LinkDeadline(d)) {
            /* A final sub-trigger suffix can complete a valid reply at the
             * watchdog boundary, even on a UART that never repeats timeout. */
            WdfInterruptAcquireLock(d->Interrupt);
            if (d->IrqOn && !d->Stopping) DrainFifoLocked(d, ReadReg(d, Lsr));
            WdfInterruptReleaseLock(d->Interrupt);
            ParseRing(d);
            now = Now100ns();
            if (now >= LinkDeadline(d)) ResetLink(d);
        } else if (d->Command != SioInput && d->Vhf &&
                   (d->MouseButtons || d->Pointer.sentKeys || d->Pointer.shortcut == SioShortcutRelease)) {
            Neutral(d);
        }
        DrainHid(d);
        ULONGLONG due = RequestDue(d);
        if (now >= due && !KeReadStateEvent(&d->StopEvent)) {
            Transmit(d);
            continue;
        }
        if (d->Command != SioInit) due = min(due, LinkDeadline(d));
        ULONGLONG quiet = d->LastRxProgress + MS_TO_100NS(RxStallMs);
        if (d->LastRxProgress && !d->Stream.used && now < quiet) {
            /* Leave new noise in the IRQ ring until the backoff expires.
             * The empty-to-nonempty DPC coalesces, HID credits still drain. */
            ULONGLONG retry = min(due, quiet);
            while (WaitUntil(d, retry) == STATUS_WAIT_2) DrainHid(d);
        } else WaitForWork(d, due);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static BOOLEAN PassiveConfigured(WDFDEVICE device)
{
    WDFKEY key;
    ULONG mode = 0;
    DECLARE_CONST_UNICODE_STRING(name, L"PassiveRx");
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(device, PLUGPLAY_REGKEY_DEVICE, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        (VOID)WdfRegistryQueryULong(key, &name, &mode);
        WdfRegistryClose(key);
    }
    return mode == 1;
}

static NTSTATUS EnterD0(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Previous)
{
    SIO_DEVICE *D = SioDevice(Device);
    UNREFERENCED_PARAMETER(Previous);
    NTSTATUS Status = BoardPower(Device, 1);
    if (!NT_SUCCESS(Status)) {
        (VOID)BoardPower(Device, 0);
        return Status;
    }
    WriteReg(D, Lcr, 3);
    WriteReg(D, Ier, 0);
    WriteReg(D, Lcr, 0x83);
    WriteReg(D, Data, 1);
    WriteReg(D, Ier, 0);
    WriteReg(D, Lcr, 3); /* 16 MHz / 16, 8N1 */
    WriteReg(D, Irda, 0);
    /* Keep the Stage 1 interrupt threshold for unsolicited traffic and fallback. */
    WriteReg(D, Fifo, SioRxFcr);
    WriteReg(D, Mcr, 0x62); /* RTS, hardware CTS/RTS */
    D->Stopping = D->FirstBurst = FALSE;
    D->Stream.used = 0;
    D->NotifyCount = D->RxHead = D->RxCount = 0;
    D->Cadence.neutral = FALSE;
    D->RxLost = D->Delivered = D->HomeDown = FALSE;
    D->Command = SioInit;
    WdfSpinLockAcquire(D->SnapshotLock);
    D->Crc = (SWSIO_CRC_STATS){.Version = 1, .State = SioCrcLearning};
    D->CrcRejectRun = 0;
    WdfSpinLockRelease(D->SnapshotLock);
    D->LastCrcReject = 0;
    D->IdleSlot = 0;
    D->LastReply = D->LastRxProgress = D->SentAt = D->NextSend = D->NextVhf = D->LastMouseTime = 0;
    D->PioRequest = D->SentInput = D->Awaiting = FALSE;
    D->CleanPio = 0;
    D->PassiveAllowed = PassiveConfigured(Device);
    InterlockedExchange(&D->PassiveEnabled, D->PassiveAllowed);
    SioPointerResync(&D->Pointer);
    D->MouseButtons = 0xff; /* Submit the first button state even after a resume. */
    TraceState(D, SioInit);
    return STATUS_SUCCESS;
}

static VOID DeleteTimers(SIO_DEVICE *d)
{
    if (d->CadenceTimer) {
        ExDeleteTimer(d->CadenceTimer, TRUE, TRUE, NULL);
        d->CadenceTimer = NULL;
    }
    if (d->SliceTimer) {
        ExDeleteTimer(d->SliceTimer, TRUE, TRUE, NULL);
        d->SliceTimer = NULL;
    }
}

static NTSTATUS Start(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Previous)
{
    SIO_DEVICE *D = SioDevice(Device);
    OBJECT_ATTRIBUTES attributes;
    UNREFERENCED_PARAMETER(Previous);
    KeClearEvent(&D->StopEvent);
    D->SliceTimer = ExAllocateTimer(TimerExpired, &D->SliceElapsed, EX_TIMER_HIGH_RESOLUTION);
    if (!D->SliceTimer) return STATUS_INSUFFICIENT_RESOURCES;
    D->CadenceTimer = ExAllocateTimer(TimerExpired, &D->CadenceElapsed, EX_TIMER_HIGH_RESOLUTION);
    if (!D->CadenceTimer) {
        DeleteTimers(D);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    KIRQL irql;
    KeAcquireSpinLock(&D->HidLock, &irql);
    D->Running = TRUE;
    KeReleaseSpinLock(&D->HidLock, irql);
    InitializeObjectAttributes(&attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS status = PsCreateSystemThread(&D->Thread, SYNCHRONIZE, &attributes, NULL, NULL, Poll, D);
    if (!NT_SUCCESS(status)) {
        KeAcquireSpinLock(&D->HidLock, &irql);
        D->Running = FALSE;
        KeReleaseSpinLock(&D->HidLock, irql);
        DeleteTimers(D);
        D->Thread = NULL;
        return status;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS Stop(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Target)
{
    SIO_DEVICE *D = SioDevice(Device);
    KIRQL Irql;
    UNREFERENCED_PARAMETER(Target);
    WdfInterruptAcquireLock(D->Interrupt);
    D->Stopping = TRUE;
    D->FirstBurst = FALSE;
    SetRxIrq(D, FALSE);
    WdfInterruptReleaseLock(D->Interrupt);
    KeSetEvent(&D->StopEvent, IO_NO_INCREMENT, FALSE);
    if (D->Thread) {
        (VOID)ZwWaitForSingleObject(D->Thread, FALSE, NULL);
        ZwClose(D->Thread);
        D->Thread = NULL;
        KeCancelTimer(&D->DeadlineTimer);
        DeleteTimers(D);
    }
    /* Both readers are quiescent. Drop automatic RTS, deassert manual RTS
     * and flush the receive FIFO before powering the peer down. */
    WriteReg(D, Mcr, 0x20);
    WriteReg(D, Fifo, SioRxFcr & ~0x04u); /* clear RX only */
    (VOID)ReadReg(D, Mcr);
    D->NotifyCount = D->RxHead = D->RxCount = 0;
    D->RxLost = FALSE;
    D->Stream.used = 0;
    D->Awaiting = FALSE;
    /* The poll producer is joined. Supersede any undelivered gameplay with
     * an all-up state for each collection. Keep a head currently inside VHF. */
    const PAD_REPORT pad = {.Id=1,.Hat=SioNeutralHat};
    const SIO_MOUSE_REPORT mouse = {.id=2};
    const SIO_KEYBOARD_REPORT keys = {.id=3};
    KeAcquireSpinLock(&D->HidLock,&Irql);
    D->Running = FALSE;
    D->HidCount = D->HidDraining ? 1u : 0u;
    if (D->Vhf && !D->HidClosing) {
        AppendHidLocked(D,&mouse,sizeof(mouse));
        AppendHidLocked(D,&keys,sizeof(keys));
        AppendHidLocked(D,&pad,sizeof(pad));
    }
    KeReleaseSpinLock(&D->HidLock,Irql);
    D->Cadence.neutral = D->HomeDown = FALSE;
    D->LastMouseTime = 0;
    D->MouseButtons = 0;
    D->Pointer.sentKeys = 0;
    D->Pointer.shortcut = SioShortcutIdle;
    SioPointerResync(&D->Pointer);
    DrainHid(D);
    WdfSpinLockAcquire(D->SnapshotLock);
    D->Sensor.Flags = 0;
    WdfSpinLockRelease(D->SnapshotLock);
    return STATUS_SUCCESS;
}

static NTSTATUS ExitD0(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Target)
{
    UNREFERENCED_PARAMETER(Target);
    return BoardPower(Device, 0);
}

static NTSTATUS Release(WDFDEVICE Device, WDFCMRESLIST Translated)
{
    SIO_DEVICE *D = SioDevice(Device);
    UNREFERENCED_PARAMETER(Translated);
    KIRQL irql;
    KeAcquireSpinLock(&D->HidLock,&irql);
    D->HidClosing = TRUE;
    KeReleaseSpinLock(&D->HidLock,irql);
    (VOID)KeWaitForSingleObject(&D->HidQuiet,Executive,KernelMode,FALSE,NULL);
    if (D->Vhf) { VhfDelete(D->Vhf, TRUE); D->Vhf = NULL; }
    D->HidHead = D->HidCount = 0;
    D->ReadCredit = FALSE;
    if (D->Home) { WdfObjectDelete(D->Home); D->Home = NULL; }
    if (D->Uart) { MmUnmapIoSpace((PVOID)D->Uart, 0x40); D->Uart = NULL; }
    return STATUS_SUCCESS;
}

static NTSTATUS Prepare(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
    SIO_DEVICE *D = SioDevice(Device);
    KIRQL irql;
    KeAcquireSpinLock(&D->HidLock,&irql);
    D->HidClosing = FALSE;
    KeReleaseSpinLock(&D->HidLock,irql);
    LARGE_INTEGER Uart = {0}, Home = {0};
    BOOLEAN HaveUart = FALSE, HaveHome = FALSE;
    for (ULONG i = 0; i < WdfCmResourceListGetCount(Translated); ++i) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR T = WdfCmResourceListGetDescriptor(Translated, i);
        PCM_PARTIAL_RESOURCE_DESCRIPTOR R = WdfCmResourceListGetDescriptor(Raw, i);
        if (!T || !R) continue;
        if (R->Type == CmResourceTypeMemory && T->Type == CmResourceTypeMemory &&
            R->u.Memory.Start.QuadPart == 0x70006200 && T->u.Memory.Length >= 0x40) {
            Uart = T->u.Memory.Start;
            HaveUart = TRUE;
        } else if (T->Type == CmResourceTypeConnection &&
            T->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_GPIO &&
            T->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_GPIO_IO) {
            Home.LowPart = T->u.Connection.IdLowPart;
            Home.HighPart = (LONG)T->u.Connection.IdHighPart;
            HaveHome = TRUE;
        }
    }
    if (!HaveUart || !HaveHome) return STATUS_DEVICE_CONFIGURATION_ERROR;
    D->Uart = MmMapIoSpaceEx(Uart, 0x40, PAGE_READWRITE | PAGE_NOCACHE);
    if (!D->Uart) return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS Status = OpenHome(D, Home);
    if (!NT_SUCCESS(Status)) Release(Device, Translated);
    return Status;
}

static VOID ReadSensor(WDFQUEUE Queue, WDFREQUEST Request, size_t OutLength, size_t InLength, ULONG Code)
{
    SIO_DEVICE *D = SioDevice(WdfIoQueueGetDevice(Queue));
    UNREFERENCED_PARAMETER(OutLength);
    UNREFERENCED_PARAMETER(InLength);
    if (Code == IOCTL_SWSIO_GET_RX_STATS) {
        /* Version, handled UART IRQs, discarded RX batches. Read-only, no UART I/O. */
        SWSIO_RX_STATS *out;
        NTSTATUS status = WdfRequestRetrieveOutputBuffer(Request,sizeof(*out),(PVOID *)&out,NULL);
        if (NT_SUCCESS(status)) {
            out->Version = 1;
            out->HandledInterrupts = (ULONG)InterlockedCompareExchange(&D->IrqCount,0,0);
            out->RxLostBatches = (ULONG)InterlockedCompareExchange(&D->RxLosses,0,0);
        }
        WdfRequestCompleteWithInformation(Request,status,NT_SUCCESS(status) ? sizeof(*out) : 0);
        return;
    }
    if (Code == IOCTL_SWSIO_GET_TIMING_STATS) {
        SWSIO_TIMING_STATS *out;
        NTSTATUS status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*out), (PVOID *)&out, NULL);
        if (NT_SUCCESS(status)) {
            out->Version = 1;
            out->PassiveEnabled = (ULONG)InterlockedCompareExchange(&D->PassiveEnabled, 0, 0);
            out->FastRequests = (ULONG)InterlockedCompareExchange(&D->FastRequests, 0, 0);
            out->IdleRequests = (ULONG)InterlockedCompareExchange(&D->IdleRequests, 0, 0);
            out->InputFrames = (ULONG)InterlockedCompareExchange(&D->InputFrames, 0, 0);
            out->PassiveWindows = (ULONG)InterlockedCompareExchange(&D->PassiveWindows, 0, 0);
            out->WindowTimeouts = (ULONG)InterlockedCompareExchange(&D->WindowTimeouts, 0, 0);
            out->CoarseFills = 0; /* timing v1 ABI, busy fills retired in 0.2.8 */
        }
        WdfRequestCompleteWithInformation(Request, status, NT_SUCCESS(status) ? sizeof(*out) : 0);
        return;
    }
    if (Code == IOCTL_SWSIO_GET_CRC_STATS) {
        SWSIO_CRC_STATS *out;
        NTSTATUS status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*out), (PVOID *)&out, NULL);
        if (NT_SUCCESS(status)) {
            WdfSpinLockAcquire(D->SnapshotLock);
            *out = D->Crc;
            WdfSpinLockRelease(D->SnapshotLock);
        }
        WdfRequestCompleteWithInformation(Request, status, NT_SUCCESS(status) ? sizeof(*out) : 0);
        return;
    }
    SwSensReturnStatus(Request, Code, D->SnapshotLock, &D->Sensor);
}

static NTSTATUS Add(WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS Pnp;
    WDF_INTERRUPT_CONFIG Irq;
    WDF_IO_QUEUE_CONFIG Queue;
    WDF_OBJECT_ATTRIBUTES A;
    WDFDEVICE Device;
    DECLARE_CONST_UNICODE_STRING(Name, L"\\Device\\SwitchSensor");
    DECLARE_CONST_UNICODE_STRING(Link, L"\\DosDevices\\SwitchSensor");
    UNREFERENCED_PARAMETER(Driver);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&Pnp);
    Pnp.EvtDevicePrepareHardware = Prepare;
    Pnp.EvtDeviceReleaseHardware = Release;
    Pnp.EvtDeviceD0Entry = EnterD0;
    Pnp.EvtDeviceD0EntryPostInterruptsEnabled = Start;
    Pnp.EvtDeviceD0ExitPreInterruptsDisabled = Stop;
    Pnp.EvtDeviceD0Exit = ExitD0;
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &Pnp);
    NTSTATUS Status = WdfDeviceInitAssignName(Init, &Name);
    if (!NT_SUCCESS(Status)) return Status;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&A, SIO_DEVICE);
    Status = WdfDeviceCreate(&Init, &A, &Device);
    if (!NT_SUCCESS(Status)) return Status;
    SIO_DEVICE *D = SioDevice(Device);
    D->Device = Device;
    KeInitializeSpinLock(&D->HidLock);
    KeInitializeEvent(&D->HidQuiet,NotificationEvent,TRUE);
    KeInitializeEvent(&D->StopEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&D->WorkReady, SynchronizationEvent, FALSE);
    KeInitializeTimerEx(&D->DeadlineTimer, SynchronizationTimer);
    KeInitializeEvent(&D->SliceElapsed, SynchronizationEvent, FALSE);
    KeInitializeEvent(&D->CadenceElapsed, SynchronizationEvent, FALSE);
    WDF_OBJECT_ATTRIBUTES_INIT(&A);
    A.ParentObject = Device;
    Status = WdfSpinLockCreate(&A, &D->SnapshotLock);
    if (!NT_SUCCESS(Status)) return Status;
    WDF_INTERRUPT_CONFIG_INIT(&Irq, Receive, NotifyRx);
    Irq.EvtInterruptEnable = Enable;
    Irq.EvtInterruptDisable = Disable;
    Status = WdfInterruptCreate(Device, &Irq, WDF_NO_OBJECT_ATTRIBUTES, &D->Interrupt);
    if (!NT_SUCCESS(Status)) return Status;
    Status = WdfDeviceCreateSymbolicLink(Device, &Link);
    if (!NT_SUCCESS(Status)) return Status;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&Queue, WdfIoQueueDispatchParallel);
    Queue.EvtIoDeviceControl = ReadSensor;
    return WdfIoQueueCreate(Device, &Queue, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT Object, PUNICODE_STRING Path)
{
    WDF_DRIVER_CONFIG C;
    WDF_DRIVER_CONFIG_INIT(&C, Add);
    return WdfDriverCreate(Object, Path, WDF_NO_OBJECT_ATTRIBUTES, &C, WDF_NO_HANDLE);
}
