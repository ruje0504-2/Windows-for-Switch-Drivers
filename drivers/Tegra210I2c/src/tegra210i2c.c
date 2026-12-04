/*
 * Tegra210 I2C controller driver for Windows on the Nintendo Switch.
 * SpbCx (simple peripheral bus) controller, KMDF.
 *
 * Version 1 transfers by polling in packet mode, the same sequence the UEFI
 * UsbPowerAudit driver uses for BM92T/BQ24193/MAX17050 (R288 helpers) and
 * Linux i2c-tegra uses per message:
 *   header 0: PROTOCOL_I2C (1 << 4) | PACKET_ID 1 (1 << 16)
 *   header 1: payload size - 1
 *   header 2: (addr << 1) | READ (bit 19) | REPEAT_START (bit 16, not last)
 *   then payload words through TX_FIFO / RX_FIFO, wait PACKET_XFER_COMPLETE.
 * The bus clock divisor is the one the firmware programmed; the controller
 * clock/reset are expected to be on (UEFI uses I2C1 and I2C5).
 */
#include <ntddk.h>
#include <ntstrsafe.h>
#include <wdf.h>
#include <spbcx.h>
#include "transaction_stats.h"

#include "../../common/tegra_i2c5_gate.h"

#define I2C_CNFG            0x000
#define I2C_STATUS          0x01C
#define I2C_TX_FIFO         0x050
#define I2C_RX_FIFO         0x054
#define I2C_FIFO_CONTROL    0x05C
#define I2C_FIFO_STATUS     0x060
#define I2C_INT_MASK        0x064
#define I2C_INT_STATUS      0x068
#define I2C_CLK_DIVISOR     0x06C
#define I2C_BUS_CLEAR_CONFIG 0x084
#define I2C_BUS_CLEAR_STATUS 0x088
#define I2C_CONFIG_LOAD     0x08C
#define I2C_MMIO_SIZE       0x100

#define CNFG_PACKET_MODE    (1u << 10)
#define FIFO_FLUSH_TX_RX    0x3u
#define INT_ARB_LOST        (1u << 2)
#define INT_NO_ACK          (1u << 3)
#define INT_ERR_MASK        0x3Cu
#define INT_ALL_PACKETS     (1u << 6)
#define INT_PACKET_DONE     (1u << 7)
#define INT_BUS_CLEAR_DONE  (1u << 11)
#define HDR0_I2C_PACKET1    0x10010u
#define HDR_REPEAT_START    (1u << 16)
#define HDR_READ            (1u << 19)
#define CONFIG_LOAD_ALL     0x25u
#define I2C_MAX_TRANSFER    4096
#define I2C5_PHYS_BASE      0x7000D000u
#define I2C5_ARB_MAX_RETRIES 4u
#define I2C5_ARB_BACKOFF_US 50u

#include <pshpack1.h>
typedef struct _PNP_SERIAL_BUS_DESCRIPTOR {
    UCHAR Tag;
    USHORT Length;
    UCHAR RevisionId;
    UCHAR ResourceSourceIndex;
    UCHAR SerialBusType;
    UCHAR GeneralFlags;
    USHORT TypeSpecificFlags;
    UCHAR TypeSpecificRevisionId;
    USHORT TypeDataLength;
} PNP_SERIAL_BUS_DESCRIPTOR, *PPNP_SERIAL_BUS_DESCRIPTOR;

typedef struct _PNP_I2C_SERIAL_BUS_DESCRIPTOR {
    PNP_SERIAL_BUS_DESCRIPTOR SerialBusDescriptor;
    ULONG ConnectionSpeed;
    USHORT SlaveAddress;
} PNP_I2C_SERIAL_BUS_DESCRIPTOR, *PPNP_I2C_SERIAL_BUS_DESCRIPTOR;
#include <poppack.h>

typedef struct _RH_QUERY_CONNECTION_PROPERTIES_OUTPUT_BUFFER {
    ULONG PropertiesLength;
    UCHAR ConnectionProperties[ANYSIZE_ARRAY];
} RH_QUERY_CONNECTION_PROPERTIES_OUTPUT_BUFFER, *PRH_QUERY_CONNECTION_PROPERTIES_OUTPUT_BUFFER;

#define I2C_SERIAL_BUS_TYPE 0x01
#define I2C_10BIT_ADDRESS_FLAG 0x0001

typedef struct _TEGRA_I2C_DEVICE {
    volatile UCHAR *Base;
    ULONG Length;
    KSPIN_LOCK QueueLock;
    LIST_ENTRY Pending;
    WDFWORKITEM Worker;
    PEX_TIMER PollTimer;        /* One waiter: PnP setup/self-test or the current FIFO head. */
    KEVENT Idle;                /* Cleared only when Stop closes a busy controller. */
    BOOLEAN Online, Busy;
    /* Only the current executor uses Bounce. */
    UCHAR Bounce[I2C_MAX_TRANSFER];
    TEGRA_I2C_STATS Stats;
    PKEVENT SdGate;
    HANDLE SdGateHandle;
    ULONG PhysLow;              /* low 32 bits of the MMIO base, for logging */
    ULONG Hidrev;               /* Used only for the optional I2C5 CPU regulator probe. */
    volatile LONG Errors, Nacks, Timeouts, ArbLostRetries, LastError, LastAddress;
} TEGRA_I2C_DEVICE, *PTEGRA_I2C_DEVICE;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(TEGRA_I2C_DEVICE, TegraI2cGetDevice)

typedef struct _TEGRA_I2C_TARGET {
    USHORT Address;
    ULONG Speed;
} TEGRA_I2C_TARGET, *PTEGRA_I2C_TARGET;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(TEGRA_I2C_TARGET, TegraI2cGetTarget)

typedef struct _TEGRA_I2C_REQUEST {
    LIST_ENTRY Link;
    SPBREQUEST Request;
    TEGRA_I2C_TARGET Target;    /* Copy connection parameters before the callback returns. */
    ULONG Count;
    NTSTATUS MarkStatus, FinalStatus;
    SIZE_T FinalInformation;
    KEVENT CancelEvent;
    BOOLEAN CompleteInCancel;
} TEGRA_I2C_REQUEST, *PTEGRA_I2C_REQUEST;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(TEGRA_I2C_REQUEST, TegraI2cGetRequest)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD TegraI2cEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE TegraI2cEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE TegraI2cEvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY TegraI2cEvtD0Entry;
EVT_WDF_DEVICE_D0_EXIT TegraI2cEvtD0Exit;
EVT_WDF_DEVICE_SELF_MANAGED_IO_CLEANUP TegraI2cEvtIoCleanup;
static EVT_WDF_WORKITEM TegraI2cEvtWorker;
static EVT_WDF_REQUEST_CANCEL TegraI2cEvtCancel;
EVT_SPB_TARGET_CONNECT TegraI2cEvtTargetConnect;
EVT_SPB_CONTROLLER_READ TegraI2cEvtRead;
EVT_SPB_CONTROLLER_WRITE TegraI2cEvtWrite;
EVT_SPB_CONTROLLER_SEQUENCE TegraI2cEvtSequence;

/* ------------------------------------------------------------ diagnostics */

static WCHAR TegraI2cParamsPath[256];

/* DWORD "I2C_<base>_<Name>" under Services\tegra210i2c\Parameters (PASSIVE only). */
static VOID TegraI2cTrace(PTEGRA_I2C_DEVICE Dev, PCWSTR Name, ULONG Value)
{
    WCHAR Full[64];
    UNICODE_STRING Str;
    if (TegraI2cParamsPath[0] == L'\0' || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }
    RtlInitEmptyUnicodeString(&Str, Full, sizeof(Full));
    if (NT_SUCCESS(RtlUnicodeStringPrintf(&Str, L"I2C_%04X_%s", (Dev != NULL) ? (Dev->PhysLow & 0xFFFF) : 0, Name))) {
        Full[Str.Length / sizeof(WCHAR)] = L'\0';
        (VOID)RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, TegraI2cParamsPath, Full, REG_DWORD, &Value, sizeof(Value));
    }
}

/* Error counters, written when an error happens (errors are rare; PASSIVE only). */
static VOID TegraI2cTraceErrors(PTEGRA_I2C_DEVICE Dev)
{
    TegraI2cTrace(Dev, L"Errors", (ULONG)Dev->Errors);
    TegraI2cTrace(Dev, L"Nacks", (ULONG)Dev->Nacks);
    TegraI2cTrace(Dev, L"Timeouts", (ULONG)Dev->Timeouts);
    TegraI2cTrace(Dev, L"ArbLostRetries", (ULONG)Dev->ArbLostRetries);
    TegraI2cTrace(Dev, L"LastErrorStatus", (ULONG)Dev->LastError);
    TegraI2cTrace(Dev, L"LastErrorAddr", (ULONG)Dev->LastAddress);
}

/* -------------------------------------------------------------- hardware */

static ULONG TegraI2cReadHidrev(VOID)
{
    PHYSICAL_ADDRESS address;
    address.QuadPart = 0x70000804; /* APB_MISC_GP_HIDREV on both Tegra210 revisions */
    PULONG reg = (PULONG)MmMapIoSpaceEx(address, sizeof(ULONG), PAGE_READONLY | PAGE_NOCACHE);
    if (reg == NULL) return 0;
    ULONG value = READ_REGISTER_ULONG(reg);
    MmUnmapIoSpace(reg, sizeof(ULONG));
    return value;
}


static ULONG RdReg(PTEGRA_I2C_DEVICE Dev, ULONG Off)
{
    return READ_REGISTER_ULONG((PULONG)(Dev->Base + Off));
}

static VOID WrReg(PTEGRA_I2C_DEVICE Dev, ULONG Off, ULONG Value)
{
    WRITE_REGISTER_ULONG((PULONG)(Dev->Base + Off), Value);
}

/* Interrupt time is in 100 ns units. Only FIFO progress restarts the packet watchdog. */
typedef struct {
    ULONGLONG SpinUntil, Deadline;
} TEGRA_I2C_POLL;

static ULONGLONG TegraI2cNow(VOID)
{
    ULONGLONG Counter;
    return KeQueryInterruptTimePrecise(&Counter);
}

static TEGRA_I2C_POLL TegraI2cStartPoll(ULONG Microseconds)
{
    ULONGLONG Start = TegraI2cNow();
    TEGRA_I2C_POLL Poll = {Start + 200u * 10u, Start + (ULONGLONG)Microseconds * 10u};
    return Poll;
}

static VOID TegraI2cStallBefore(ULONGLONG Now, ULONGLONG Limit, ULONG Microseconds)
{
    if (Now < Limit) {
        ULONGLONG Remaining = (Limit - Now) / 10u;
        ULONG Us = (ULONG)min(Remaining, Microseconds);
        if (Us != 0) KeStallExecutionProcessor(Us);
    }
}

_IRQL_requires_(PASSIVE_LEVEL)
static VOID TegraI2cSleep(PTEGRA_I2C_DEVICE Dev, LONGLONG Ticks)
{
    NT_ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL && Ticks > 0);
    (VOID)ExSetTimer(Dev->PollTimer, -Ticks, 0, NULL);
    (VOID)KeWaitForSingleObject(Dev->PollTimer, Executive, KernelMode, FALSE, NULL);
}

/* SPB pre-transfer delay and DFLL backoff, both in microseconds. */
static VOID TegraI2cDelay(PTEGRA_I2C_DEVICE Dev, ULONG Us)
{
    if (Us > 50u) TegraI2cSleep(Dev, (LONGLONG)Us * 10);
    else if (Us != 0) KeStallExecutionProcessor(Us);
}

/* SampleTime precedes the unsuccessful MMIO sample. If preempted after
 * sampling, skip the delay and sample again before declaring a timeout. */
static BOOLEAN TegraI2cPollDelay(PTEGRA_I2C_DEVICE Dev, const TEGRA_I2C_POLL *Poll,
                                 ULONGLONG SampleTime, ULONG ShortUs)
{
    if (SampleTime >= Poll->Deadline) return FALSE;
    ULONGLONG Now = TegraI2cNow();
    if (Now < Poll->SpinUntil) {
        TegraI2cStallBefore(Now, min(Poll->SpinUntil, Poll->Deadline), ShortUs);
    } else if (Now < Poll->Deadline) {
        TegraI2cSleep(Dev, (LONGLONG)min(Poll->Deadline - Now, 100u * 10u));
    }
    return TRUE;
}

static BOOLEAN TegraI2cWaitRegister(PTEGRA_I2C_DEVICE Dev, ULONG Off, ULONG Mask, ULONG Expected)
{
    TEGRA_I2C_POLL Poll = TegraI2cStartPoll(10000);
    ULONGLONG SampleTime;
    do {
        SampleTime = TegraI2cNow();
        if ((RdReg(Dev, Off) & Mask) == Expected) return TRUE;
    } while (TegraI2cPollDelay(Dev, &Poll, SampleTime, 5));
    return FALSE;
}

static BOOLEAN TegraI2cLoadConfig(PTEGRA_I2C_DEVICE Dev)
{
    WrReg(Dev, I2C_CONFIG_LOAD, CONFIG_LOAD_ALL);
    return TegraI2cWaitRegister(Dev, I2C_CONFIG_LOAD, 1, 0);
}

static BOOLEAN TegraI2cResetFifos(PTEGRA_I2C_DEVICE Dev)
{
    WrReg(Dev, I2C_INT_STATUS, 0xFFFFFFFF);
    WrReg(Dev, I2C_FIFO_CONTROL, RdReg(Dev, I2C_FIFO_CONTROL) | FIFO_FLUSH_TX_RX);
    return TegraI2cWaitRegister(Dev, I2C_FIFO_CONTROL, FIFO_FLUSH_TX_RX, 0);
}

/* After an arbitration loss or timeout: 9 clock pulses to free a stuck slave. */
static VOID TegraI2cBusClear(PTEGRA_I2C_DEVICE Dev)
{
    WrReg(Dev, I2C_BUS_CLEAR_CONFIG, (9u << 16) | (1u << 2) | 1u);  /* threshold 9, STOP, enable */
    if (TegraI2cLoadConfig(Dev)) {
        (VOID)TegraI2cWaitRegister(Dev, I2C_INT_STATUS, INT_BUS_CLEAR_DONE, INT_BUS_CLEAR_DONE);
    }
    WrReg(Dev, I2C_INT_STATUS, 0xFFFFFFFF);
}

/* Approximate 80% of nine SCL clocks per byte. Limit stalls to 50 us so a
 * FIFO can be serviced and errors sampled promptly even at low bus speeds. */
static ULONG TegraI2cInitialDelay(ULONG bytes, ULONG speed)
{
    if (!speed) return 0;
    ULONGLONG us = (ULONGLONG)bytes * 7200000u / speed;
    return us < 50u ? (ULONG)us : 50u;
}

/* One I2C message as one packet. Buffer is a kernel buffer of Length bytes.
 * On I2C5 (0x7000d000), the hardware CL-DVFS DFLL master shares PWR_I2C for
 * autonomous CPU rail updates. Pure INT_ARB_LOST there means DFLL won the bus:
 * flush local FIFOs and let the caller back off and replay from message 0
 * instead of injecting 9 SCL BusClear clocks onto DFLL's live transfer. */
static NTSTATUS TegraI2cTransfer(PTEGRA_I2C_DEVICE Dev, USHORT Address, BOOLEAN Read, PUCHAR Buffer,
                                 ULONG Length, ULONG Speed, BOOLEAN RepeatStart, BOOLEAN AllowArbRetry,
                                 BOOLEAN *ArbLostRetry)
{
    ULONG Done = 0, Status, Word, Index;
    TEGRA_I2C_POLL Poll;
    ULONG pause = 5;
    if (ArbLostRetry != NULL) {
        *ArbLostRetry = FALSE;
    }
    if (Length == 0 || Length > I2C_MAX_TRANSFER) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!TegraI2cResetFifos(Dev)) {
        goto RecoverBusTimeout;
    }

    ULONG NoProgressUs = 20000 + Length * 200;
    Poll = TegraI2cStartPoll(NoProgressUs);
    ++Dev->Stats.Packets;
    WrReg(Dev, I2C_TX_FIFO, HDR0_I2C_PACKET1);
    WrReg(Dev, I2C_TX_FIFO, Length - 1);
    WrReg(Dev, I2C_TX_FIFO, ((ULONG)(Address & 0x7F) << 1) | (Read ? HDR_READ : 0) | (RepeatStart ? HDR_REPEAT_START : 0));

    if (Read) {
        TegraI2cStallBefore(TegraI2cNow(), Poll.Deadline, TegraI2cInitialDelay(min(Length, 4u), Speed));
    }
    while (Done < Length) {
        ULONGLONG SampleTime = TegraI2cNow();
        Status = RdReg(Dev, I2C_INT_STATUS);
        if ((Status & INT_ERR_MASK) != 0) {
            goto Error;
        }
        ULONG Fifo = RdReg(Dev, I2C_FIFO_STATUS);
        ULONG Slots = Read ? (Fifo & 0x0F) : ((Fifo >> 4) & 0x0F);
        if (Slots != 0) {
            if (Read) {
                Word = RdReg(Dev, I2C_RX_FIFO);
                for (Index = 0; Index < 4 && Done < Length; ++Index) {
                    Buffer[Done++] = (UCHAR)(Word >> (8 * Index));
                }
            } else {
                Word = 0;
                for (Index = 0; Index < 4 && Done < Length; ++Index) {
                    Word |= (ULONG)Buffer[Done++] << (8 * Index);
                }
                WrReg(Dev, I2C_TX_FIFO, Word);
            }
            Poll = TegraI2cStartPoll(NoProgressUs);
            pause = 5;
            continue;
        }
        if (!TegraI2cPollDelay(Dev, &Poll, SampleTime, pause)) goto Timeout;
        if (pause < 20) pause *= 2;
    }

    if (!Read) {
        TegraI2cStallBefore(TegraI2cNow(), Poll.Deadline, TegraI2cInitialDelay(Length, Speed));
    }
    for (;;) {
        ULONGLONG SampleTime = TegraI2cNow();
        Status = RdReg(Dev, I2C_INT_STATUS);
        if ((Status & INT_ERR_MASK) != 0) {
            goto Error;
        }
        if ((Status & (INT_PACKET_DONE | INT_ALL_PACKETS)) != 0) {
            WrReg(Dev, I2C_INT_STATUS, Status);
            if (Read) Dev->Stats.ReadBytes += Length;
            else Dev->Stats.WriteBytes += Length;
            return STATUS_SUCCESS;
        }
        if (!TegraI2cPollDelay(Dev, &Poll, SampleTime, pause)) goto Timeout;
        if (pause < 20) pause *= 2;
    }

Error:
    if (Dev->PhysLow == I2C5_PHYS_BASE) {
        if ((Status & INT_ERR_MASK) == INT_ARB_LOST) {
            if (!TegraI2cResetFifos(Dev)) {
                goto RecoverBusTimeout;
            }
            if (AllowArbRetry && ArbLostRetry != NULL) {
                InterlockedIncrement(&Dev->ArbLostRetries);
                *ArbLostRetry = TRUE;
                return STATUS_IO_DEVICE_ERROR;
            }
            InterlockedIncrement(&Dev->Errors);
            InterlockedExchange(&Dev->LastError, (LONG)Status);
            InterlockedExchange(&Dev->LastAddress, Address);
            TegraI2cTraceErrors(Dev);
            return STATUS_IO_DEVICE_ERROR;
        }
        InterlockedIncrement(&Dev->Errors);
        InterlockedExchange(&Dev->LastError, (LONG)Status);
        InterlockedExchange(&Dev->LastAddress, Address);
        if ((Status & INT_NO_ACK) != 0) {
            InterlockedIncrement(&Dev->Nacks);
            TegraI2cResetFifos(Dev);
            TegraI2cTraceErrors(Dev);
            return STATUS_NO_SUCH_DEVICE;
        }
        /* I2C5 is shared with the autonomous CL-DVFS DFLL hardware master:
         * never inject 9 BusClear SCL pulses onto the live CPU rail bus. */
        TegraI2cResetFifos(Dev);
        WrReg(Dev, I2C_INT_STATUS, 0xFFFFFFFF);
        TegraI2cTraceErrors(Dev);
        return STATUS_IO_DEVICE_ERROR;
    }
    InterlockedIncrement(&Dev->Errors);
    InterlockedExchange(&Dev->LastError, (LONG)Status);
    InterlockedExchange(&Dev->LastAddress, Address);
    if ((Status & INT_NO_ACK) != 0) {
        InterlockedIncrement(&Dev->Nacks);
        TegraI2cResetFifos(Dev);
        TegraI2cTraceErrors(Dev);
        return STATUS_NO_SUCH_DEVICE;
    }
    TegraI2cResetFifos(Dev);
    TegraI2cBusClear(Dev);
    TegraI2cTraceErrors(Dev);
    return STATUS_IO_DEVICE_ERROR;

Timeout:
    TegraI2cResetFifos(Dev);
RecoverBusTimeout:
    InterlockedIncrement(&Dev->Timeouts);
    InterlockedExchange(&Dev->LastAddress, Address);
    if (Dev->PhysLow != I2C5_PHYS_BASE) {
        TegraI2cBusClear(Dev);
    } else {
        WrReg(Dev, I2C_INT_STATUS, 0xFFFFFFFF);
    }
    TegraI2cTraceErrors(Dev);
    return STATUS_IO_TIMEOUT;
}

/* Copy between an MDL chain and a flat buffer. */
static NTSTATUS TegraI2cMdlCopy(PMDL Mdl, PUCHAR Flat, SIZE_T Length, BOOLEAN ToFlat)
{
    SIZE_T Offset = 0;
    while (Mdl != NULL && Offset < Length) {
        PUCHAR Va = (PUCHAR)MmGetSystemAddressForMdlSafe(Mdl, NormalPagePriority | MdlMappingNoExecute);
        SIZE_T Chunk = MmGetMdlByteCount(Mdl);
        if (Va == NULL) {
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        if (Chunk > Length - Offset) {
            Chunk = Length - Offset;
        }
        if (ToFlat) {
            RtlCopyMemory(Flat + Offset, Va, Chunk);
        } else {
            RtlCopyMemory(Va, Flat + Offset, Chunk);
        }
        Offset += Chunk;
        Mdl = Mdl->Next;
    }
    return (Offset == Length) ? STATUS_SUCCESS : STATUS_BUFFER_TOO_SMALL;
}

/* Known board-level PMIC addresses on I2C5 (PWR_I2C, shared with DFLL).
 * Use a strict explicit per-device/register/direction whitelist of proven
 * side-effect-free/idempotent registers. Every unlisted register (including
 * MAX77812 0x33:0x20 BUCK_INT R/C, MAX77620 0x3C:0x05..0x0C R/C IRQs, and
 * arbitrary writes) returns FALSE so INT_ARB_LOST is returned directly to the
 * caller with 0 auto-retries and 0 BusClear clocks. */
static BOOLEAN TegraI2cIsSafeI2c5Retry(PTEGRA_I2C_DEVICE Dev, USHORT Address,
                                       SPBREQUEST Request, ULONG Count)
{
    SPB_TRANSFER_DESCRIPTOR First;
    PMDL Mdl0 = NULL;
    UCHAR Prefix[2] = {0, 0};

    if (Dev->PhysLow != I2C5_PHYS_BASE) {
        return FALSE;
    }
    if (Count == 2) {
        SPB_TRANSFER_DESCRIPTOR Second;
        PMDL Mdl1 = NULL;
        SPB_TRANSFER_DESCRIPTOR_INIT(&First);
        SPB_TRANSFER_DESCRIPTOR_INIT(&Second);
        SpbRequestGetTransferParameters(Request, 0, &First, &Mdl0);
        SpbRequestGetTransferParameters(Request, 1, &Second, &Mdl1);
        if (First.Direction != SpbTransferDirectionToDevice || First.TransferLength != 1 ||
            Mdl0 == NULL || Second.Direction != SpbTransferDirectionFromDevice ||
            Second.TransferLength != 1) {
            return FALSE;
        }
        if (!NT_SUCCESS(TegraI2cMdlCopy(Mdl0, Prefix, 1, TRUE))) {
            return FALSE;
        }
        if (Address == 0x33u) {
            /* MAX77812: static ID/config/voltage registers only (excludes 0x20 BUCK_INT R/C). */
            return (BOOLEAN)(Prefix[0] == 0x00u || Prefix[0] == 0x06u ||
                             (Prefix[0] >= 0x23u && Prefix[0] <= 0x26u));
        }
        if (Address == 0x3Cu) {
            /* MAX77620: level ONOFFSTAT (0x15), SD/LDO config (0x16..0x34), CID (0x58..0x5D). */
            return (BOOLEAN)(Prefix[0] == 0x15u ||
                             (Prefix[0] >= 0x16u && Prefix[0] <= 0x1Fu) ||
                             (Prefix[0] >= 0x23u && Prefix[0] <= 0x34u) ||
                             (Prefix[0] >= 0x58u && Prefix[0] <= 0x5Du));
        }
        if (Address == 0x1Bu) {
            /* MAX77621: VOUT/VOUT_DVC/CONTROL1/CONTROL2 only. */
            return (BOOLEAN)(Prefix[0] <= 0x03u);
        }
        return FALSE;
    }
    if (Count == 1 && Address == 0x33u) {
        SPB_TRANSFER_DESCRIPTOR_INIT(&First);
        SpbRequestGetTransferParameters(Request, 0, &First, &Mdl0);
        if (First.Direction == SpbTransferDirectionToDevice && First.TransferLength == 2 &&
            Mdl0 != NULL && NT_SUCCESS(TegraI2cMdlCopy(Mdl0, Prefix, 2, TRUE))) {
            return (BOOLEAN)(Prefix[0] == 0x06u || Prefix[0] == 0x23u || Prefix[0] == 0x26u);
        }
    }
    return FALSE;
}

/* Called at a boundary where no packet or repeated-start chain is in flight. */
static NTSTATUS TegraI2cRequestStatus(PTEGRA_I2C_DEVICE Dev, SPBREQUEST Request)
{
    KIRQL Irql;
    NTSTATUS Status = STATUS_SUCCESS;
    KeAcquireSpinLock(&Dev->QueueLock, &Irql);
    if (KeReadStateEvent(&TegraI2cGetRequest(Request)->CancelEvent)) Status = STATUS_CANCELLED;
    else if (!Dev->Online) Status = STATUS_DEVICE_NOT_READY;
    KeReleaseSpinLock(&Dev->QueueLock, Irql);
    return Status;
}

/* The shared synchronization event still grants exclusive access for the
 * whole transaction. A cancelled waiter can leave without consuming it. */
_IRQL_requires_(PASSIVE_LEVEL)
static NTSTATUS TegraI2cAcquireRequestGate(PTEGRA_I2C_DEVICE Dev, SPBREQUEST Request)
{
    if (Dev->SdGate == NULL) return STATUS_SUCCESS;
    PVOID Objects[2] = {&TegraI2cGetRequest(Request)->CancelEvent, Dev->SdGate};
    LARGE_INTEGER Limit;
    Limit.QuadPart = -10000000LL; /* Same one-second LDO2 limit as TegraI2c5Acquire. */
    NTSTATUS Status = KeWaitForMultipleObjects(2, Objects, WaitAny, Executive, KernelMode,
                                               FALSE, &Limit, NULL);
    if (Status == STATUS_WAIT_0) return STATUS_CANCELLED;
    if (Status == STATUS_WAIT_1) return STATUS_SUCCESS;
    return STATUS_IO_TIMEOUT;
}

/* Run SPB transfers [0, Count) of Request; repeated start between them.
 * On I2C5 arbitration loss to DFLL, only requests proven idempotent by
 * TegraI2cIsSafeI2c5Retry may retry; all other transfers fail cleanly with
 * 0 BusClear clocks so upper layers own device-semantic recovery. */
_IRQL_requires_(PASSIVE_LEVEL)
static NTSTATUS TegraI2cExecuteRequest(PTEGRA_I2C_DEVICE Dev, const TEGRA_I2C_TARGET *Tgt,
                                       SPBREQUEST Request, ULONG Count, SIZE_T *Information)
{
    NTSTATUS Status = STATUS_SUCCESS;
    SIZE_T Total = 0;
    ULONG Attempt, Index;
    BOOLEAN AllowSequenceRetry = TegraI2cIsSafeI2c5Retry(Dev, Tgt->Address, Request, Count);
    ++Dev->Stats.Requests;
    Status = TegraI2cAcquireRequestGate(Dev, Request);
    if (!NT_SUCCESS(Status)) return Status;
    for (Attempt = 0; Attempt <= I2C5_ARB_MAX_RETRIES; ++Attempt) {
        BOOLEAN ArbRetry = FALSE;
        Total = 0;
        NTSTATUS Ready = TegraI2cRequestStatus(Dev, Request);
        if (!NT_SUCCESS(Ready)) {
            /* A replay that never started has zero bytes. If cancellation
             * follows an issued attempt, retain its real arbitration error. */
            if (Attempt == 0 || Ready != STATUS_CANCELLED) Status = Ready;
            break;
        }
        Status = STATUS_SUCCESS;
        for (Index = 0; Index < Count && NT_SUCCESS(Status); ++Index) {
            SPB_TRANSFER_DESCRIPTOR Desc;
            PMDL Mdl = NULL;
            PUCHAR Bounce = Dev->Bounce;
            BOOLEAN Read;
            BOOLEAN AllowRetry;

            SPB_TRANSFER_DESCRIPTOR_INIT(&Desc);
            SpbRequestGetTransferParameters(Request, Index, &Desc, &Mdl);
            Read = (Desc.Direction == SpbTransferDirectionFromDevice);
            if (Desc.TransferLength == 0 || Desc.TransferLength > I2C_MAX_TRANSFER || Mdl == NULL) {
                Status = STATUS_INVALID_PARAMETER;
                break;
            }
            if (Desc.DelayInUs != 0) {
                TegraI2cDelay(Dev, min(Desc.DelayInUs, 1000u));
            }
            if (!Read) {
                Status = TegraI2cMdlCopy(Mdl, Bounce, Desc.TransferLength, TRUE);
            }
            AllowRetry = (BOOLEAN)(AllowSequenceRetry && Attempt < I2C5_ARB_MAX_RETRIES);
            if (NT_SUCCESS(Status)) {
                Status = TegraI2cTransfer(Dev, Tgt->Address, Read, Bounce, (ULONG)Desc.TransferLength, Tgt->Speed,
                                          (BOOLEAN)(Index + 1 < Count), AllowRetry, &ArbRetry);
            }
            if (NT_SUCCESS(Status) && Read) {
                Status = TegraI2cMdlCopy(Mdl, Bounce, Desc.TransferLength, FALSE);
            }
            if (NT_SUCCESS(Status)) {
                Total += Desc.TransferLength;
            }
            if (ArbRetry) {
                break;
            }
        }
        if (!ArbRetry) {
            if (Attempt > 0 && NT_SUCCESS(Status)) {
                TegraI2cTrace(Dev, L"ArbLostRetries", (ULONG)Dev->ArbLostRetries);
            }
            break;
        }
        ULONG backoff = I2C5_ARB_BACKOFF_US * (Attempt + 1u);
        TegraI2cDelay(Dev, min(backoff, 200u));
    }
    TegraI2c5Release(Dev->SdGate);
    *Information = Total;
    return Status;
}

/* Busy belongs to one FIFO head, including its completion callback. SpbCx
 * can submit the next request reentrantly from SpbRequestComplete. */
static VOID TegraI2cCompleteActive(PTEGRA_I2C_DEVICE Dev, PTEGRA_I2C_REQUEST Entry)
{
    KIRQL Irql;
    BOOLEAN NotifyIdle = FALSE;
    WdfRequestSetInformation((WDFREQUEST)Entry->Request, Entry->FinalInformation);
    SpbRequestComplete(Entry->Request, Entry->FinalStatus);
    /* Request and its context can already be gone here. */
    KeAcquireSpinLock(&Dev->QueueLock, &Irql);
    if (IsListEmpty(&Dev->Pending)) {
        Dev->Busy = FALSE;
        NotifyIdle = !Dev->Online;
    } else {
        WdfWorkItemEnqueue(Dev->Worker);
    }
    KeReleaseSpinLock(&Dev->QueueLock, Irql);
    /* Admission is already closed. This is the retiring owner's last device
     * access, including when the owner is an inline caller or EvtCancel. */
    if (NotifyIdle) KeSetEvent(&Dev->Idle, IO_NO_INCREMENT, FALSE);
}

static VOID TegraI2cEvtCancel(WDFREQUEST Request)
{
    SPBREQUEST Spb = (SPBREQUEST)Request;
    PTEGRA_I2C_DEVICE Dev = TegraI2cGetDevice(SpbRequestGetController(Spb));
    PTEGRA_I2C_REQUEST Entry = TegraI2cGetRequest(Spb);
    BOOLEAN Complete;
    KIRQL Irql;
    KeAcquireSpinLock(&Dev->QueueLock, &Irql);
    KeSetEvent(&Entry->CancelEvent, IO_NO_INCREMENT, FALSE);
    Complete = Entry->CompleteInCancel;
    KeReleaseSpinLock(&Dev->QueueLock, Irql);
    if (Complete) TegraI2cCompleteActive(Dev, Entry);
}

_IRQL_requires_(PASSIVE_LEVEL)
static VOID TegraI2cProcessNext(PTEGRA_I2C_DEVICE Dev)
{
    PTEGRA_I2C_REQUEST Entry;
    SPBREQUEST Request;
    SIZE_T Total = 0;
    NTSTATUS Status;
    KIRQL Irql;
    NT_ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    KeAcquireSpinLock(&Dev->QueueLock, &Irql);
    NT_ASSERT(Dev->Busy && !IsListEmpty(&Dev->Pending));
    PLIST_ENTRY Head = RemoveHeadList(&Dev->Pending);
    Entry = CONTAINING_RECORD(Head, TEGRA_I2C_REQUEST, Link);
    KeReleaseSpinLock(&Dev->QueueLock, Irql);

    Request = Entry->Request;
    Status = Entry->MarkStatus;
    if (NT_SUCCESS(Status)) {
        Status = TegraI2cRequestStatus(Dev, Request);
        if (NT_SUCCESS(Status)) {
            Status = TegraI2cExecuteRequest(Dev, &Entry->Target, Request, Entry->Count, &Total);
        }
    }
    /* Publish the outcome before handing completion to EvtCancel. Once a
     * packet was issued, its result and completed prefix belong to the caller. */
    Entry->FinalStatus = Status;
    Entry->FinalInformation = Total;
    if (NT_SUCCESS(Entry->MarkStatus) &&
        WdfRequestUnmarkCancelable((WDFREQUEST)Request) == STATUS_CANCELLED) {
        /* KMDF has committed to calling EvtCancel. Whichever side arrives
         * second completes this head. Never wait for a possibly serialized
         * callback, and never advance the FIFO before that hand-off. */
        KeAcquireSpinLock(&Dev->QueueLock, &Irql);
        if (!KeReadStateEvent(&Entry->CancelEvent)) {
            Entry->CompleteInCancel = TRUE;
            KeReleaseSpinLock(&Dev->QueueLock, Irql);
            return;
        }
        KeReleaseSpinLock(&Dev->QueueLock, Irql);
    }
    TegraI2cCompleteActive(Dev, Entry);
}

static VOID TegraI2cEvtWorker(WDFWORKITEM Item)
{
    TegraI2cProcessNext(TegraI2cGetDevice((WDFDEVICE)WdfWorkItemGetParentObject(Item)));
}

static VOID TegraI2cRunRequest(WDFDEVICE Controller, SPBTARGET Target, SPBREQUEST Request, ULONG Count)
{
    BOOLEAN Defer = KeGetCurrentIrql() > PASSIVE_LEVEL;
    PTEGRA_I2C_DEVICE Dev = TegraI2cGetDevice(Controller);
    PTEGRA_I2C_REQUEST Entry = TegraI2cGetRequest(Request);
    BOOLEAN RunInline = FALSE;
    KIRQL Irql;
    KeAcquireSpinLock(&Dev->QueueLock, &Irql);
    if (!Dev->Online) {
        KeReleaseSpinLock(&Dev->QueueLock, Irql);
        WdfRequestSetInformation((WDFREQUEST)Request, 0);
        SpbRequestComplete(Request, STATUS_DEVICE_NOT_READY);
        return;
    }
    Entry->Request = Request;
    Entry->Target = *TegraI2cGetTarget(Target);
    Entry->Count = Count;
    KeInitializeEvent(&Entry->CancelEvent, NotificationEvent, FALSE);
    Entry->CompleteInCancel = FALSE;
    /* Ex never calls EvtCancel inline. Even a pre-cancelled request retires
     * in admission order, without touching its MDLs or the controller. */
    Entry->MarkStatus = WdfRequestMarkCancelableEx((WDFREQUEST)Request, TegraI2cEvtCancel);
    InsertTailList(&Dev->Pending, &Entry->Link);
    if (!Dev->Busy) {
        Dev->Busy = TRUE;
        if (Defer) WdfWorkItemEnqueue(Dev->Worker);
        else RunInline = TRUE;
    }
    KeReleaseSpinLock(&Dev->QueueLock, Irql);
    if (RunInline) TegraI2cProcessNext(Dev);
}

static VOID TegraI2cSetOnline(PTEGRA_I2C_DEVICE Dev, BOOLEAN Online)
{
    KIRQL Irql;
    KeAcquireSpinLock(&Dev->QueueLock, &Irql);
    /* Arm the drain event exactly once, with admission still locked. A
     * completion on a live controller never signals a later drain. */
    if (Dev->Online && !Online && Dev->Busy) KeClearEvent(&Dev->Idle);
    Dev->Online = Online;
    KeReleaseSpinLock(&Dev->QueueLock, Irql);
}

_IRQL_requires_(PASSIVE_LEVEL)
static VOID TegraI2cStop(PTEGRA_I2C_DEVICE Dev)
{
    TegraI2cSetOnline(Dev, FALSE);
    /* An inline owner or late cancel callback can still enqueue the next
     * head. Wait for all completions first, then retire the worker callback. */
    KeWaitForSingleObject(&Dev->Idle, Executive, KernelMode, FALSE, NULL);
    WdfWorkItemFlush(Dev->Worker);
}

/* -------------------------------------------------------------------- SPB */

NTSTATUS TegraI2cEvtTargetConnect(WDFDEVICE Controller, SPBTARGET Target)
{
    SPB_CONNECTION_PARAMETERS Params;
    PRH_QUERY_CONNECTION_PROPERTIES_OUTPUT_BUFFER Conn;
    PPNP_I2C_SERIAL_BUS_DESCRIPTOR I2c;
    PTEGRA_I2C_TARGET Tgt = TegraI2cGetTarget(Target);
    PTEGRA_I2C_DEVICE Dev = TegraI2cGetDevice(Controller);

    SPB_CONNECTION_PARAMETERS_INIT(&Params);
    SpbTargetGetConnectionParameters(Target, &Params);
    Conn = (PRH_QUERY_CONNECTION_PROPERTIES_OUTPUT_BUFFER)Params.ConnectionParameters;
    if (Conn == NULL) {
        TegraI2cTrace(Dev, L"ConnectNoParams", 1);
        return STATUS_INVALID_PARAMETER;
    }
    {
        /* PropertiesLength reads 1 on this Windows build, so the buffer layout
         * is not the documented length + descriptor: find the ACPI
         * GenericSerialBus descriptor (large item tag 0x8E, SerialBusType 1 =
         * I2C) in the first bytes instead of trusting the length field. */
        PUCHAR Raw = (PUCHAR)Conn;
        ULONG Offset;
        I2c = NULL;
        for (Offset = 0; Offset <= 16; ++Offset) {
            PPNP_I2C_SERIAL_BUS_DESCRIPTOR Candidate = (PPNP_I2C_SERIAL_BUS_DESCRIPTOR)(Raw + Offset);
            if (Candidate->SerialBusDescriptor.Tag == 0x8E &&
                Candidate->SerialBusDescriptor.SerialBusType == I2C_SERIAL_BUS_TYPE &&
                Candidate->SerialBusDescriptor.Length >= sizeof(PNP_I2C_SERIAL_BUS_DESCRIPTOR) - 3) {
                I2c = Candidate;
                break;
            }
        }
        if (I2c == NULL) {
            TegraI2cTrace(Dev, L"ConnectDescriptorOffset", 0xFFFF);
            return STATUS_INVALID_PARAMETER;
        }
    }
    if ((I2c->SerialBusDescriptor.TypeSpecificFlags & I2C_10BIT_ADDRESS_FLAG) != 0 || I2c->SlaveAddress > 0x7F) {
        return STATUS_NOT_SUPPORTED;
    }
    Tgt->Address = I2c->SlaveAddress;
    Tgt->Speed = I2c->ConnectionSpeed;
    return STATUS_SUCCESS;
}

VOID TegraI2cEvtRead(WDFDEVICE Controller, SPBTARGET Target, SPBREQUEST Request, size_t Length)
{
    UNREFERENCED_PARAMETER(Length);
    TegraI2cRunRequest(Controller, Target, Request, 1);
}

VOID TegraI2cEvtWrite(WDFDEVICE Controller, SPBTARGET Target, SPBREQUEST Request, size_t Length)
{
    UNREFERENCED_PARAMETER(Length);
    TegraI2cRunRequest(Controller, Target, Request, 1);
}

VOID TegraI2cEvtSequence(WDFDEVICE Controller, SPBTARGET Target, SPBREQUEST Request, ULONG TransferCount)
{
    TegraI2cRunRequest(Controller, Target, Request, TransferCount);
}

static EVT_SPB_CONTROLLER_OTHER TegraI2cIoOther;
static VOID TegraI2cIoOther(WDFDEVICE controller, SPBTARGET target, SPBREQUEST request,
                            size_t outLength, size_t inLength, ULONG code)
{
    PTEGRA_I2C_DEVICE dev = TegraI2cGetDevice(controller);
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    UNREFERENCED_PARAMETER(target);
    UNREFERENCED_PARAMETER(outLength);
    if (code == IOCTL_TEGRA_I2C_GET_STATS && !inLength) {
        TEGRA_I2C_STATS *out;
        status = WdfRequestRetrieveOutputBuffer((WDFREQUEST)request,sizeof(*out),(PVOID *)&out,NULL);
        if (NT_SUCCESS(status)) {
            *out = dev->Stats;
            out->Version = 1;
            out->Size = sizeof(*out);
            out->ControllerBase = dev->PhysLow;
            WdfRequestSetInformation((WDFREQUEST)request,sizeof(*out));
        }
    }
    SpbRequestComplete(request,status);
}

/* ------------------------------------------------------------------- PnP */

_IRQL_requires_(PASSIVE_LEVEL)
static VOID TegraI2cDeleteTimer(PTEGRA_I2C_DEVICE Dev)
{
    if (Dev->PollTimer != NULL) {
        (VOID)ExDeleteTimer(Dev->PollTimer, TRUE, TRUE, NULL);
        Dev->PollTimer = NULL;
    }
}

static NTSTATUS TegraI2cConfigureController(PTEGRA_I2C_DEVICE Dev, ULONG Count)
{
    NTSTATUS GateStatus = TegraI2c5Acquire(Dev->SdGate);
    if (!NT_SUCCESS(GateStatus)) return GateStatus;
    Dev->PollTimer = ExAllocateTimer(NULL, NULL, EX_TIMER_HIGH_RESOLUTION);
    if (Dev->PollTimer == NULL) {
        TegraI2c5Release(Dev->SdGate);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    TegraI2cTrace(Dev, L"ResourceCount", Count);
    TegraI2cTrace(Dev, L"CnfgBefore", RdReg(Dev, I2C_CNFG));
    TegraI2cTrace(Dev, L"ClkDivisor", RdReg(Dev, I2C_CLK_DIVISOR));

    /* Packet mode, interrupts masked (version 1 polls). */
    WrReg(Dev, I2C_INT_MASK, 0);
    WrReg(Dev, I2C_CNFG, RdReg(Dev, I2C_CNFG) | CNFG_PACKET_MODE);
    if (!TegraI2cLoadConfig(Dev) || !TegraI2cResetFifos(Dev)) {
        GateStatus = STATUS_IO_TIMEOUT;
    }
    TegraI2cTrace(Dev, L"CnfgAfter", RdReg(Dev, I2C_CNFG));
    TegraI2c5Release(Dev->SdGate);

    if (!NT_SUCCESS(GateStatus)) TegraI2cDeleteTimer(Dev);
    return GateStatus;
}

NTSTATUS TegraI2cEvtPrepareHardware(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
    PTEGRA_I2C_DEVICE Dev = TegraI2cGetDevice(Device);
    ULONG Count = WdfCmResourceListGetCount(Translated), Index;
    UNREFERENCED_PARAMETER(Raw);

    for (Index = 0; Index < Count; ++Index) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR Desc = WdfCmResourceListGetDescriptor(Translated, Index);
        if (Desc != NULL && Desc->Type == CmResourceTypeMemory && Dev->Base == NULL) {
            if (Desc->u.Memory.Length < I2C_MMIO_SIZE) {
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            }
            Dev->Base = (volatile UCHAR *)MmMapIoSpaceEx(Desc->u.Memory.Start, Desc->u.Memory.Length,
                                                         PAGE_READWRITE | PAGE_NOCACHE);
            if (Dev->Base == NULL) {
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            Dev->Length = Desc->u.Memory.Length;
            Dev->PhysLow = Desc->u.Memory.Start.LowPart;
        }
    }
    if (Dev->Base == NULL) {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    if (Dev->PhysLow == 0x7000d000 && Dev->SdGate == NULL) {
        Dev->SdGate = TegraI2c5OpenGate(&Dev->SdGateHandle);
        if (Dev->SdGate == NULL) return STATUS_INSUFFICIENT_RESOURCES;
        Dev->Hidrev = TegraI2cReadHidrev();
        TegraI2cTrace(Dev, L"Hidrev", Dev->Hidrev);
        /* Publish the current counters before this device's first I2C5 probe. */
        TegraI2cTraceErrors(Dev);
    }
    return TegraI2cConfigureController(Dev, Count);
}

NTSTATUS TegraI2cEvtReleaseHardware(WDFDEVICE Device, WDFCMRESLIST Translated)
{
    PTEGRA_I2C_DEVICE Dev = TegraI2cGetDevice(Device);
    UNREFERENCED_PARAMETER(Translated);
    TegraI2cStop(Dev);
    TegraI2cDeleteTimer(Dev);
    if (Dev->SdGateHandle != NULL) {
        ZwClose(Dev->SdGateHandle); Dev->SdGateHandle = NULL; Dev->SdGate = NULL;
    }
    if (Dev->Base != NULL) {
        MmUnmapIoSpace((PVOID)Dev->Base, Dev->Length);
        Dev->Base = NULL;
    }
    return STATUS_SUCCESS;
}

/* Self-test: read one register from a known chip on this bus (read-only). */
static VOID TegraI2cSelfTest(PTEGRA_I2C_DEVICE Dev, USHORT Address, UCHAR Register, PCWSTR Name)
{
    UCHAR Value = 0;
    ULONG Attempt;
    NTSTATUS Status = STATUS_IO_DEVICE_ERROR;

    for (Attempt = 0; Attempt <= I2C5_ARB_MAX_RETRIES; ++Attempt) {
        BOOLEAN ArbRetry = FALSE;
        UCHAR RegByte = Register;
        Status = TegraI2cTransfer(Dev, Address, FALSE, &RegByte, 1, 0, TRUE,
                                  (BOOLEAN)(Attempt < I2C5_ARB_MAX_RETRIES), &ArbRetry);
        if (NT_SUCCESS(Status)) {
            Status = TegraI2cTransfer(Dev, Address, TRUE, &Value, 1, 0, FALSE,
                                      (BOOLEAN)(Attempt < I2C5_ARB_MAX_RETRIES), &ArbRetry);
        }
        if (!ArbRetry) {
            if (Attempt > 0 && NT_SUCCESS(Status)) {
                TegraI2cTrace(Dev, L"ArbLostRetries", (ULONG)Dev->ArbLostRetries);
            }
            break;
        }
        ULONG backoff = I2C5_ARB_BACKOFF_US * (Attempt + 1u);
        TegraI2cDelay(Dev, min(backoff, 200u));
    }
    TegraI2cTrace(Dev, Name, NT_SUCCESS(Status) ? (0x100u | Value) : (ULONG)Status);
}

NTSTATUS TegraI2cEvtD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState)
{
    PTEGRA_I2C_DEVICE Dev = TegraI2cGetDevice(Device);
    UNREFERENCED_PARAMETER(PreviousState);
    NTSTATUS GateStatus = TegraI2c5Acquire(Dev->SdGate);
    if (!NT_SUCCESS(GateStatus)) return GateStatus;
    /* Value 0x1XX = success with register value XX, otherwise the NTSTATUS. */
    if (Dev->PhysLow == 0x7000C000) {
        TegraI2cSelfTest(Dev, 0x4C, 0x00, L"SelfTest_TMP451_Local");    /* board temperature, C */
        TegraI2cSelfTest(Dev, 0x4C, 0x01, L"SelfTest_TMP451_Remote");   /* SoC temperature, C */
        TegraI2cSelfTest(Dev, 0x6B, 0x0A, L"SelfTest_BQ24193_Rev");     /* expect 0x2F */
    } else if (Dev->PhysLow == 0x7000D000) {
        TegraI2cSelfTest(Dev, 0x3C, 0x15, L"SelfTest_MAX77620_OnOffStat");
        /* The original Tegra210 uses MAX77621. Tegra210B01 uses MAX77812. */
        if ((Dev->Hidrev & 0xFFF0u) == 0x2110u) {
            TegraI2cSelfTest(Dev, 0x1B, 0x00, L"SelfTest_MAX77621_Vout");
        } else {
            TegraI2cTrace(Dev, L"SelfTest_MAX77621_Vout", (ULONG)STATUS_NOT_SUPPORTED);
        }
    }
    TegraI2c5Release(Dev->SdGate);
    TegraI2cTrace(Dev, L"D0EntryDone", 1);
    TegraI2cSetOnline(Dev, TRUE);
    return STATUS_SUCCESS;
}

NTSTATUS TegraI2cEvtD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState)
{
    UNREFERENCED_PARAMETER(TargetState);
    TegraI2cStop(TegraI2cGetDevice(Device));
    return STATUS_SUCCESS;
}

/* PnP cleanup runs before destruction of the device's child work item. */
VOID TegraI2cEvtIoCleanup(WDFDEVICE Device)
{
    PTEGRA_I2C_DEVICE Dev = TegraI2cGetDevice(Device);
    TegraI2cStop(Dev);
    TegraI2cDeleteTimer(Dev);
}

NTSTATUS TegraI2cEvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS Pnp;
    WDF_OBJECT_ATTRIBUTES Attributes;
    SPB_CONTROLLER_CONFIG SpbConfig;
    WDFDEVICE Device;
    PTEGRA_I2C_DEVICE Dev;
    WDF_WORKITEM_CONFIG WorkConfig;
    NTSTATUS Status;
    UNREFERENCED_PARAMETER(Driver);

    Status = SpbDeviceInitConfig(DeviceInit);
    if (!NT_SUCCESS(Status)) {
        return Status;
    }
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&Pnp);
    Pnp.EvtDevicePrepareHardware = TegraI2cEvtPrepareHardware;
    Pnp.EvtDeviceReleaseHardware = TegraI2cEvtReleaseHardware;
    Pnp.EvtDeviceD0Entry = TegraI2cEvtD0Entry;
    Pnp.EvtDeviceD0Exit = TegraI2cEvtD0Exit;
    Pnp.EvtDeviceSelfManagedIoCleanup = TegraI2cEvtIoCleanup;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &Pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attributes, TEGRA_I2C_DEVICE);
    Status = WdfDeviceCreate(&DeviceInit, &Attributes, &Device);
    if (!NT_SUCCESS(Status)) {
        return Status;
    }

    Dev = TegraI2cGetDevice(Device);
    KeInitializeSpinLock(&Dev->QueueLock);
    InitializeListHead(&Dev->Pending);
    KeInitializeEvent(&Dev->Idle, NotificationEvent, TRUE);
    WDF_WORKITEM_CONFIG_INIT(&WorkConfig, TegraI2cEvtWorker);
    WorkConfig.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&Attributes);
    Attributes.ParentObject = Device;
    Status = WdfWorkItemCreate(&WorkConfig, &Attributes, &Dev->Worker);
    if (!NT_SUCCESS(Status)) return Status;

    SPB_CONTROLLER_CONFIG_INIT(&SpbConfig);
    SpbConfig.ControllerDispatchType = WdfIoQueueDispatchSequential;
    SpbConfig.PowerManaged = WdfTrue;
    SpbConfig.EvtSpbTargetConnect = TegraI2cEvtTargetConnect;
    SpbConfig.EvtSpbIoRead = TegraI2cEvtRead;
    SpbConfig.EvtSpbIoWrite = TegraI2cEvtWrite;
    SpbConfig.EvtSpbIoSequence = TegraI2cEvtSequence;
    Status = SpbDeviceInitialize(Device, &SpbConfig);
    if (!NT_SUCCESS(Status)) {
        return Status;
    }

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attributes, TEGRA_I2C_TARGET);
    SpbControllerSetTargetAttributes(Device, &Attributes);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attributes, TEGRA_I2C_REQUEST);
    SpbControllerSetRequestAttributes(Device, &Attributes);
    SpbControllerSetIoOtherCallback(Device, TegraI2cIoOther, NULL);
    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG Config;

    if (RegistryPath->Length / sizeof(WCHAR) + 12 < RTL_NUMBER_OF(TegraI2cParamsPath)) {
        RtlCopyMemory(TegraI2cParamsPath, RegistryPath->Buffer, RegistryPath->Length);
        RtlCopyMemory(&TegraI2cParamsPath[RegistryPath->Length / sizeof(WCHAR)], L"\\Parameters", sizeof(L"\\Parameters"));
        (VOID)RtlCreateRegistryKey(RTL_REGISTRY_ABSOLUTE, TegraI2cParamsPath);
    }
    TegraI2cTrace(NULL, L"DriverVersion", 11);

    WDF_DRIVER_CONFIG_INIT(&Config, TegraI2cEvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &Config, WDF_NO_HANDLE);
}
