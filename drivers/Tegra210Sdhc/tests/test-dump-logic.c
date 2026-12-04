/* SPDX-License-Identifier: GPL-2.0-only
 * Compile against the same stage encoder and single-slot log as the miniport. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

typedef uint32_t ULONG;
typedef uint8_t UCHAR, *PUCHAR;
typedef uint16_t USHORT;
typedef uint64_t ULONGLONG;
typedef int NTSTATUS;
#define C_ASSERT(x) _Static_assert(x, #x)
#define NT_SUCCESS(st) ((st) >= 0)
enum { STATUS_DEVICE_BUSY = -1, STATUS_IO_DEVICE_ERROR = -2 };
enum { SDHC_IS_CMD_COMPLETE = 1, SDHC_ES_CMD_TIMEOUT = 1, SDHC_ES_DATA_TIMEOUT = 16,
       SDHC_ES_BUS_POWER_ERROR = 128, SDHC_ES_BAD_DATA_SPACE_ACCESS = 0x2000 };
#if NV_T214_CRASHDUMP
static ULONGLONG clock100ns;
#endif
static unsigned stallUs, portUs;
static void KeStallExecutionProcessor(ULONG us) { stallUs += us; }
static void SdPortWait(ULONG us) { portUs += us; }
#if NV_T214_CRASHDUMP
static ULONGLONG KeQueryInterruptTimePrecise(ULONGLONG *counter)
{
    *counter = clock100ns;
    return clock100ns;
}
#endif
typedef void VOID;
typedef struct {
    int CrashdumpMode;
    UCHAR T214DumpLastCmd, T214DumpLost;
    unsigned short T214DumpWrites;
    UCHAR T214DumpWriteFailures, T214DumpCommandTimeouts;
    ULONG T214DumpWaitLimitUs;
    ULONGLONG T214DumpWaitedUs, T214DumpLastProgressUs, T214DumpDeadline;
} SDHC_EXTENSION, *PSDHC_EXTENSION;
typedef struct { unsigned Index, Class; } SDPORT_COMMAND, *PSDPORT_COMMAND;
enum { SdCommandClassApp = 2, DISPATCH_LEVEL = 2 };
#define KeMemoryBarrier() ((void)0)
#ifdef NV_T214_DUMP_STAGE_SCRATCH
static UCHAR pmc[4096];
static unsigned irql, writes, lastOffset, lastWord;
static PUCHAR T214PreparedDumpPmc(void) { return pmc; }
static unsigned KeGetCurrentIrql(void) { return irql; }
static void T214Write(PUCHAR base, ULONG offset, ULONG value)
{
    assert(base == pmc && offset + 4 <= sizeof(pmc));
    ++writes;
    lastOffset = offset;
    lastWord = value;
}
#endif
#if NV_T214_CRASHDUMP
#include "t214_dump_stage.h"
#endif
#include "t214_dump_wait.h"

int main(void)
{
#if NV_T214_CRASHDUMP
    C_ASSERT(T214_PMC_SCRATCH_REG(0) == 0x450);
    C_ASSERT(T214_PMC_SCRATCH_REG(24) == 0x4fc);
    C_ASSERT(T214_PMC_SCRATCH_REG(43) == 0x62c);
    C_ASSERT(T214_PMC_SCRATCH_REG(56) == 0xa00);
    C_ASSERT(T214_PMC_SCRATCH_REG(299) == 0xdcc);
    C_ASSERT(T214_PMC_NO_IOPOWER == 0x444 && T214_PMC_PWR_DET_VAL == 0x4e4);
    SDHC_EXTENSION s = {.CrashdumpMode = 1, .T214DumpLastCmd = T214_STAGE_NO_CMD};
    T214ArmDumpWait(&s, SDHC_IS_CMD_COMPLETE);
    while (!T214ChargeDumpPoll(&s)) {}
    assert(clock100ns == 0 && stallUs == 2000000 && s.T214DumpLost == T214LossCommandTimeout);
    assert(T214DumpResult(&s, T214LossIdentity, STATUS_DEVICE_BUSY) == STATUS_IO_DEVICE_ERROR);
    assert(s.T214DumpLost == T214LossCommandTimeout); /* first terminal reason wins */
    s.T214DumpLost = 0;
    for (int block = 0; block < 3; ++block) {
        T214ArmDumpWait(&s, 0);
        T214PortWait(&s, 9000000);
        assert(!T214CheckDumpWait(&s));
    }
    assert(!portUs && s.T214DumpWaitedUs == 29000000);
    T214ArmDumpWait(&s, 0);
    clock100ns = s.T214DumpDeadline; /* interrupt time expires first */
    assert(T214CheckDumpWait(&s) == SDHC_ES_DATA_TIMEOUT);
    s.T214DumpLost = 0;
    for (unsigned i=1; i<=T214_DUMP_COMMAND_ATTEMPTS; ++i) {
        T214DumpCommandResult(&s, 1);
        assert(s.T214DumpLost == (i == T214_DUMP_COMMAND_ATTEMPTS ? T214LossCommandRetries : T214LossNone));
    }
    s.T214DumpLost = 0;
    for (unsigned i = 0; i < T214_DUMP_WRITE_ATTEMPTS; ++i) T214DumpWriteFailed(&s);
    assert(s.T214DumpLost == T214LossWriteAttempts);
    s.T214DumpLost = 0;
    g_T214DumpStageLog.Next = 0;
#ifdef NV_T214_DUMP_STAGE_SCRATCH
    writes = 0;
#endif
    SDPORT_COMMAND cmd = {41, SdCommandClassApp};
    for (unsigned stage = 0; stage <= 255; ++stage) {
        unsigned word = T214StageWord(stage, 0xab, 0x1fed);
        assert(T214_STAGE_VALID(word) && T214_STAGE_NUMBER(word) == stage);
        assert(T214_STAGE_CMD(word) == 0xab && T214_STAGE_DETAIL(word) == 0xfed);
    }
    assert(!T214_STAGE_VALID(0));
    T214StageMark(&s, T214StageSlot, 0);
    assert(g_T214DumpStageLog.Words[0] == T214StageWord(T214StageSlot, 255, 0));
#ifdef NV_T214_DUMP_STAGE_SCRATCH
    assert(writes == 0);
    irql = 15;
    T214StageMark(&s, T214StageSlot, 0);
    assert(writes == 1 && lastOffset == 0xc3c); /* simulated SCRATCH199 in the RTC mapping */
#endif
    T214StageCommand(&s, &cmd);
    assert(g_T214DumpStageLog.Words[g_T214DumpStageLog.Next - 1] == T214StageWord(T214StageAcmd41, 41, 0));
    cmd.Index = 25;
    T214StageCommand(&s, &cmd);
    T214StageWriteComplete(&s);
    assert(g_T214DumpStageLog.Words[g_T214DumpStageLog.Next - 1] == T214StageWord(T214StageFirstComplete, 25, 1));
    for (int i = 0; i < 4200; ++i) T214StageWriteComplete(&s);
    assert(s.T214DumpWrites == 4095);
    assert(g_T214DumpStageLog.Words[(g_T214DumpStageLog.Next - 1) % 64] == T214StageWord(T214StageWriteN, 25, 4095));
    T214StageMark(&s, T214StageLost, T214LossDataTimeout);
#ifdef NV_T214_DUMP_STAGE_SCRATCH
    assert(lastWord == T214StageWord(T214StageLost, 25, T214LossDataTimeout));
#endif
    s.CrashdumpMode = 0;
    ULONGLONG counted = s.T214DumpWaitedUs;
    T214Stall(&s, 13);
    T214PortWait(&s, 7);
    assert(s.T214DumpWaitedUs == counted && portUs == 7);
    unsigned before = g_T214DumpStageLog.Next;
    T214StageMark(&s, T214StagePower, 1);
    assert(g_T214DumpStageLog.Next == before);
    puts("PASS frozen stall budget, real-progress rearm, independent deadline, loss latch and stage ring");
#else
    /* The non-dump macro must not evaluate or require a slot argument. */
    T214PortWait(unused_slot, 7);
    T214Stall(unused_slot, 11);
    assert(portUs == 7 && stallUs == 11);
    assert(T214DumpResult(unused_slot, unused_reason, STATUS_DEVICE_BUSY) == STATUS_DEVICE_BUSY);
    puts("PASS non-dump build keeps original wait primitives and status");
#endif
}
