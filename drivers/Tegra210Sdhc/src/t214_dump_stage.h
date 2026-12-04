/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef T214_DUMP_STAGE_H
#define T214_DUMP_STAGE_H

enum T214_DUMP_STAGE {
    T214StageSlot = 1, T214StageClock, T214StagePower, T214StageLdo2,
    T214StageResetAll, T214StageCmd0, T214StageCmd8, T214StageAcmd41,
    T214StageCmd2, T214StageCmd3, T214StageCmd7, T214StageValidate,
    T214StageFirstWrite, T214StageFirstComplete, T214StageWriteN, T214StageLost
};

enum T214_DUMP_LOSS {
    T214LossNone, T214LossCommandTimeout, T214LossDataTimeout,
    T214LossWriteAttempts, T214LossClock, T214LossPower, T214LossLdo2,
    T214LossIdentity, T214LossReset, T214LossCommandRetries
};

#define T214_STAGE_MAGIC 0xdu
#define T214_STAGE_VALID(w) (((w) >> 28) == T214_STAGE_MAGIC)
#define T214_STAGE_NUMBER(w) (((w) >> 20) & 0xffu)
#define T214_STAGE_CMD(w) (((w) >> 12) & 0xffu)
#define T214_STAGE_DETAIL(w) ((w) & 0xfffu)
#define T214_STAGE_NO_CMD 0xffu

static ULONG T214StageWord(ULONG stage, ULONG cmd, ULONG detail)
{
    return (T214_STAGE_MAGIC << 28) | ((stage & 0xffu) << 20) |
           ((cmd & 0xffu) << 12) | (detail & 0xfffu);
}

/* The macro takes a regular PMC_SCRATCH register NUMBER, never an MMIO
 * offset. The disjoint banks skip all power, secure and reserved registers.
 * The owner must confirm use of the chosen register across the boot chain. */
#ifdef NV_T214_DUMP_STAGE_SCRATCH
#if NV_T214_DUMP_STAGE_SCRATCH < 0 || NV_T214_DUMP_STAGE_SCRATCH > 299
#error "Expected a Tegra210 PMC_SCRATCH number in 0..299"
#elif NV_T214_DUMP_STAGE_SCRATCH <= 23
#define T214_SCRATCH_OFFSET (0x50u + 4u * NV_T214_DUMP_STAGE_SCRATCH)
#elif NV_T214_DUMP_STAGE_SCRATCH <= 42
#define T214_SCRATCH_OFFSET (0xfcu + 4u * (NV_T214_DUMP_STAGE_SCRATCH - 24))
#elif NV_T214_DUMP_STAGE_SCRATCH <= 55
#define T214_SCRATCH_OFFSET (0x22cu + 4u * (NV_T214_DUMP_STAGE_SCRATCH - 43))
#else
#define T214_SCRATCH_OFFSET (0x600u + 4u * (NV_T214_DUMP_STAGE_SCRATCH - 56))
#endif
static PUCHAR T214PreparedDumpPmc(VOID);
static VOID T214Write(PUCHAR base, ULONG offset, ULONG value);
#endif

/* Resident in the dump image. One slot, one writer during Dump_Open/Write.
 * Next is published after the entry. RAM is debugger evidence within a boot. */
static struct {
    volatile ULONG Next;
    volatile ULONG Words[64];
} g_T214DumpStageLog;

static VOID T214StageMark(PSDHC_EXTENSION s, ULONG stage, ULONG detail)
{
    if (!s->CrashdumpMode || (s->T214DumpLost && stage != T214StageLost)) return;
    ULONG word = T214StageWord(stage, s->T214DumpLastCmd, detail);
    ULONG next = g_T214DumpStageLog.Next;
    g_T214DumpStageLog.Words[next % 64] = word;
    KeMemoryBarrier();
    g_T214DumpStageLog.Next = next + 1;
#ifdef NV_T214_DUMP_STAGE_SCRATCH
    /* A PASSIVE dump-slot preparation can precede normal boot readback or
     * release its maps. Persist only in exclusive dump I/O. */
    if (stage != T214StageSlot || KeGetCurrentIrql() > DISPATCH_LEVEL) {
        PUCHAR pmc = T214PreparedDumpPmc();
        if (pmc) T214Write(pmc, T214_SCRATCH_OFFSET, word);
    }
#endif
}

static VOID T214StageCommand(PSDHC_EXTENSION s, PSDPORT_COMMAND cmd)
{
    s->T214DumpLastCmd = (UCHAR)cmd->Index;
    switch (cmd->Index) {
    case 0: T214StageMark(s, T214StageCmd0, 0); break;
    case 8: T214StageMark(s, T214StageCmd8, 0); break;
    case 41:
        if (cmd->Class == SdCommandClassApp) T214StageMark(s, T214StageAcmd41, 0);
        break;
    case 2: T214StageMark(s, T214StageCmd2, 0); break;
    case 3: T214StageMark(s, T214StageCmd3, 0); break;
    case 7: T214StageMark(s, T214StageCmd7, 0); break;
    case 24: case 25:
        if (!s->T214DumpWrites) T214StageMark(s, T214StageFirstWrite, 1);
        break;
    }
}

static VOID T214StageWriteComplete(PSDHC_EXTENSION s)
{
    if (s->T214DumpWrites < 0xfffu) ++s->T214DumpWrites;
    T214StageMark(s, s->T214DumpWrites == 1 ? T214StageFirstComplete : T214StageWriteN,
                  s->T214DumpWrites);
}

#endif
