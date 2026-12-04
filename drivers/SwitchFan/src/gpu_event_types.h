/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SWITCHFAN_GPU_EVENT_TYPES_H
#define SWITCHFAN_GPU_EVENT_TYPES_H
#define SWFAN_GPU_WAIT_LIMIT 4
typedef struct {
    WDFQUEUE Queue;
    WDFSPINLOCK Lock;
    ULONG Seq, Reasons, Epoch, TelemetryMs;
    BOOLEAN Enabled, Accepting, TempValid, ConsumerLive;
    volatile LONG Parked;
    ULONGLONG LastDeliverTime, HudLastQueryTime, LiveDue;
    ULONG TempSeq, VoteWord;
    ULONGLONG TempTime;
    int32_t TempC;
    struct {
        WDFREQUEST Request;
        int32_t Lo, Hi;
        struct tg_gpu_platform_event *Buffer;
    } Slots[SWFAN_GPU_WAIT_LIMIT];
} SWFAN_GPU_EVT;
#endif
