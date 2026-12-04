/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef T214_DUMP_WAIT_H
#define T214_DUMP_WAIT_H

#if NV_T214_CRASHDUMP

#define T214_DUMP_COMMAND_WAIT_US 2000000u
#define T214_DUMP_DATA_WAIT_US   10000000u
#define T214_DUMP_POLL_US              50u
#define T214_DUMP_WRITE_ATTEMPTS        3u
#define T214_DUMP_COMMAND_ATTEMPTS      3u

static VOID T214DumpStall(PSDHC_EXTENSION s, ULONG us)
{
    KeStallExecutionProcessor(us);
    s->T214DumpWaitedUs += us;
}

static VOID T214Stall(PSDHC_EXTENSION s, ULONG us)
{
    if (s->CrashdumpMode) T214DumpStall(s, us);
    else KeStallExecutionProcessor(us);
}

static VOID T214PortWait(PSDHC_EXTENSION s, ULONG us)
{
    if (s->CrashdumpMode) T214DumpStall(s, us);
    else SdPortWait(us);
}

static VOID T214ArmDumpWait(PSDHC_EXTENSION s, ULONG required)
{
    ULONGLONG counter;
    ULONG us = (required & SDHC_IS_CMD_COMPLETE) ? T214_DUMP_COMMAND_WAIT_US : T214_DUMP_DATA_WAIT_US;
    s->T214DumpWaitLimitUs = us;
    s->T214DumpLastProgressUs = s->T214DumpWaitedUs;
    s->T214DumpDeadline = KeQueryInterruptTimePrecise(&counter) + 10ull * us;
}

static VOID T214LatchDumpLoss(PSDHC_EXTENSION s, ULONG reason)
{
    if (s->CrashdumpMode && !s->T214DumpLost) {
        s->T214DumpLost = (UCHAR)reason;
        T214StageMark(s, T214StageLost, reason);
    }
}

static NTSTATUS T214DumpResult(PSDHC_EXTENSION s, ULONG reason, NTSTATUS status)
{
    if (s->CrashdumpMode && !NT_SUCCESS(status)) {
        T214LatchDumpLoss(s, reason);
        if (status == STATUS_DEVICE_BUSY) return STATUS_IO_DEVICE_ERROR;
    }
    return status;
}

static USHORT T214DumpLossError(PSDHC_EXTENSION s)
{
    switch (s->T214DumpLost) {
    case T214LossNone: return 0;
    case T214LossCommandTimeout: case T214LossCommandRetries: return SDHC_ES_CMD_TIMEOUT;
    case T214LossDataTimeout: return SDHC_ES_DATA_TIMEOUT;
    case T214LossPower: case T214LossLdo2: return SDHC_ES_BUS_POWER_ERROR;
    default: return SDHC_ES_BAD_DATA_SPACE_ACCESS;
    }
}

/* Both clocks stop at real progress. Never grant more time for a retry of
 * an untouched PIO block. Charge only processor stalls we actually execute. */
static USHORT T214CheckDumpWait(PSDHC_EXTENSION s)
{
    ULONGLONG counter;
    if (!s->T214DumpLost && s->T214DumpWaitLimitUs &&
        (s->T214DumpWaitedUs - s->T214DumpLastProgressUs >= s->T214DumpWaitLimitUs ||
         KeQueryInterruptTimePrecise(&counter) >= s->T214DumpDeadline)) {
        T214LatchDumpLoss(s, s->T214DumpWaitLimitUs == T214_DUMP_COMMAND_WAIT_US ?
                          T214LossCommandTimeout : T214LossDataTimeout);
    }
    return T214DumpLossError(s);
}

/* A short poll also advances the software clock on SDPORT re-entry when
 * interrupt time and every externally observed status bit are stationary. */
static USHORT T214ChargeDumpPoll(PSDHC_EXTENSION s)
{
    USHORT error = T214CheckDumpWait(s);
    if (error || !s->T214DumpWaitLimitUs) return error;
    ULONG left = s->T214DumpWaitLimitUs - (ULONG)(s->T214DumpWaitedUs - s->T214DumpLastProgressUs);
    T214DumpStall(s, left < T214_DUMP_POLL_US ? left : T214_DUMP_POLL_US);
    return 0; /* Re-sample the hardware before declaring a boundary timeout. */
}

/* Account one completed command, never each observation in peek/ISR/DPC. */
static VOID T214DumpCommandResult(PSDHC_EXTENSION s, ULONG nonDataTimeout)
{
    if (!nonDataTimeout) {
        s->T214DumpCommandTimeouts = 0;
    } else if (++s->T214DumpCommandTimeouts == T214_DUMP_COMMAND_ATTEMPTS) {
        T214LatchDumpLoss(s, T214LossCommandRetries);
    }
}

static VOID T214DumpWriteFailed(PSDHC_EXTENSION s)
{
    if (s->T214DumpWriteFailures < T214_DUMP_WRITE_ATTEMPTS) ++s->T214DumpWriteFailures;
    if (s->T214DumpWriteFailures == T214_DUMP_WRITE_ATTEMPTS)
        T214LatchDumpLoss(s, T214LossWriteAttempts);
}

#else
#define T214Stall(s, us) KeStallExecutionProcessor(us)
#define T214PortWait(s, us) SdPortWait(us)
#define T214DumpResult(s, reason, status) (status)
#endif
#endif
