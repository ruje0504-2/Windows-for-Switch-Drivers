/* SPDX-License-Identifier: GPL-2.0-only
 * Compile against the same stage encoder and single-slot log as the miniport. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

typedef uint32_t ULONG;
typedef uint8_t UCHAR, *PUCHAR;
typedef void VOID;
typedef struct {
    int CrashdumpMode;
    UCHAR T214DumpLastCmd;
    unsigned short T214DumpWrites;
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
#include "t214_dump_stage.h"

int main(void)
{
    SDHC_EXTENSION s = {1, T214_STAGE_NO_CMD, 0};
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
    assert(writes == 1 && lastOffset == T214_SCRATCH_OFFSET);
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
    unsigned before = g_T214DumpStageLog.Next;
    T214StageMark(&s, T214StagePower, 1);
    assert(g_T214DumpStageLog.Next == before);
    puts("PASS stage word fields, slot/command/writes/loss, saturation, ring wrap, runtime isolation");
}
