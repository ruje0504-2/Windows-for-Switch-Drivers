/* SPDX-License-Identifier: GPL-2.0-only */
/* Included after SWFAN_DEVICE. GpuEvt.Lock is a leaf. The manual queue
 * owns forwarded requests; only dequeue or EvtIoCanceledOnQueue takes one
 * back. Save the validated buffered-I/O address before transferring ownership. */
#ifndef SWITCHFAN_GPU_EVENT_H
#define SWITCHFAN_GPU_EVENT_H

static VOID SwFanGpuEvtHud(PSWFAN_DEVICE d, BOOLEAN query);

static ULONG SwFanGpuEvtNext(ULONG n)
{
    return n == UINT32_MAX ? 1u : n + 1u;
}

static BOOLEAN SwFanGpuEvtFresh(const SWFAN_GPU_EVT *e, ULONGLONG now)
{
    /* Same 5 s bound and interrupt-time clock as SwFanGpuTempFreshLocked. */
    return e->TempValid && e->TempTime && now >= e->TempTime && now - e->TempTime <= 50000000ULL;
}

static BOOLEAN SwFanGpuEvtOutside(const SWFAN_GPU_EVT *e, int32_t lo, int32_t hi, ULONGLONG now)
{
    return SwFanGpuEvtFresh(e, now) && (e->TempC < lo || e->TempC > hi);
}

static VOID SwFanGpuEvtFillLocked(PSWFAN_DEVICE d, struct tg_gpu_platform_event *p, ULONGLONG now)
{
    SWFAN_GPU_EVT *e = &d->GpuEvt;
    const BOOLEAN resync = !p->seq || p->epoch != e->Epoch;
    p->abi = TG_GPU_EVENT_ABI;
    p->size = sizeof(*p);
    p->epoch = e->Epoch;
    p->seq = e->Seq;
    p->reasons = e->Reasons | (resync ? TG_GPU_EVT_RESYNC : 0) |
        (SwFanGpuEvtOutside(e, p->temp_lo_c, p->temp_hi_c, now) ? TG_GPU_EVT_THERMAL : 0);
    p->policy_word = (ULONG)InterlockedCompareExchange(&d->GpuDvfsPolicy, 0, 0);
    p->emc_vote_word = ReadULongNoFence((volatile ULONG *)&d->EmcGpuVote.request);
    BOOLEAN fresh = SwFanGpuEvtFresh(e,now);
    p->temp_c = fresh ? e->TempC : INT32_MIN;
    p->telemetry_ms = e->TelemetryMs;
    p->flags = (e->Accepting ? TG_GPU_EVT_FLAG_PROVIDER_D0 : 0) |
               (fresh ? TG_GPU_EVT_FLAG_TEMP_VALID : 0);
}

typedef struct {
    WDFREQUEST Requests[SWFAN_GPU_WAIT_LIMIT];
    ULONG Count;
} SWFAN_GPU_DELIVERY;

/* Slots remain registered across the lock-free forward. Only the current
 * request owner removes one, including cancellation before Forward returns. */
static VOID SwFanGpuEvtRemoveLocked(PSWFAN_DEVICE d, WDFREQUEST r, BOOLEAN deliver)
{
    SWFAN_GPU_EVT *e = &d->GpuEvt;
    for (ULONG i = 0; i < RTL_NUMBER_OF(e->Slots); ++i) {
        if (e->Slots[i].Request == r) {
            if (deliver) {
                const struct tg_gpu_platform_event *p = &e->Slots[i].Snapshot;
                NT_ASSERT(e->Slots[i].Ready);
                *e->Slots[i].Buffer = *p;
                if (p->seq == e->Seq && p->epoch == e->Epoch) e->Reasons = 0;
                if (e->Accepting && (p->flags & TG_GPU_EVT_FLAG_PROVIDER_D0))
                    e->LastDeliverTime = KeQueryInterruptTime();
            }
            e->Slots[i].Ready = FALSE;
            e->Slots[i].Request = NULL;
            e->Slots[i].Buffer = NULL;
            InterlockedDecrement(&e->Parked);
            return;
        }
    }
    NT_ASSERT(FALSE);
}

/* During forward catch-up a younger, current-generation (or Dx) waiter
 * may already be ahead of the late request. Select only marked slots.
 * FindRequest references its tag; RetrieveFoundRequest arbitrates against
 * cancellation. At most four tags can disappear while this lock is held. */
static NTSTATUS SwFanGpuEvtRetrieveLocked(SWFAN_GPU_EVT *e, WDFREQUEST *out)
{
    ULONG ready = 0;
    for (ULONG i = 0; i < RTL_NUMBER_OF(e->Slots); ++i)
        if (e->Slots[i].Ready) ++ready;
    if (!ready) return STATUS_NO_MORE_ENTRIES;
    if (ready == (ULONG)e->Parked) return WdfIoQueueRetrieveNextRequest(e->Queue,out);

    WDFREQUEST prev = NULL;
    for (;;) {
        WDFREQUEST tag = NULL;
        NTSTATUS s = WdfIoQueueFindRequest(e->Queue,prev,NULL,NULL,&tag);
        BOOLEAN hadTag = prev != NULL;
        if (prev) WdfObjectDereference(prev);
        prev = NULL;
        if (s == STATUS_NOT_FOUND && hadTag) continue; /* previous tag was canceled */
        if (!NT_SUCCESS(s)) return s;
        for (ULONG i = 0; i < RTL_NUMBER_OF(e->Slots); ++i) {
            if (e->Slots[i].Ready && e->Slots[i].Request == tag) {
                s = WdfIoQueueRetrieveFoundRequest(e->Queue,tag,out);
                WdfObjectDereference(tag);
                if (s != STATUS_NOT_FOUND) return s;
                tag = NULL;
                break;
            }
        }
        prev = tag;
    }
}

static VOID SwFanGpuEvtDrainLocked(PSWFAN_DEVICE d, SWFAN_GPU_DELIVERY *batch)
{
    while (batch->Count < RTL_NUMBER_OF(batch->Requests)) {
        WDFREQUEST request;
        if (!NT_SUCCESS(SwFanGpuEvtRetrieveLocked(&d->GpuEvt,&request))) break;
        SwFanGpuEvtRemoveLocked(d,request,TRUE);
        batch->Requests[batch->Count++] = request;
    }
}

static VOID SwFanGpuEvtComplete(PSWFAN_DEVICE d, const SWFAN_GPU_DELIVERY *batch)
{
    SwFanCheckGpuLiveness(d);
    for (ULONG i = 0; i < batch->Count; ++i)
        WdfRequestCompleteWithInformation(batch->Requests[i],STATUS_SUCCESS,sizeof(struct tg_gpu_platform_event));
}

static EVT_WDF_IO_QUEUE_IO_CANCELED_ON_QUEUE SwFanGpuEvtCanceled;
static VOID SwFanGpuEvtCanceled(WDFQUEUE q, WDFREQUEST r)
{
    PSWFAN_DEVICE d = SwFanGetDevice(WdfIoQueueGetDevice(q));
    WdfSpinLockAcquire(d->GpuEvt.Lock);
    SwFanGpuEvtRemoveLocked(d, r, FALSE);
    WdfSpinLockRelease(d->GpuEvt.Lock);
    SwFanCheckGpuLiveness(d);
    WdfRequestComplete(r, STATUS_CANCELLED);
}

static VOID SwFanGpuEvtSignal(PSWFAN_DEVICE d, ULONG reason)
{
    SWFAN_GPU_EVT *e = &d->GpuEvt;
    SWFAN_GPU_DELIVERY batch = {0};
    if (!e->Enabled || !d->IsLite) return;
    WdfSpinLockAcquire(e->Lock);
    reason |= e->DeferredReasons;
    e->DeferredReasons = 0;
    if (!reason) {
        WdfSpinLockRelease(e->Lock);
        return;
    }
    if (e->TelemetryMs && KeQueryInterruptTime() - e->HudLastQueryTime > 50000000ULL) {
        e->TelemetryMs = 0;
        reason |= TG_GPU_EVT_TELEMETRY;
    }
    if (reason & TG_GPU_EVT_EMC_VOTE) {
        ULONG word = ReadULongNoFence((volatile ULONG *)&d->EmcGpuVote.request);
        /* Timeout retries revisit the same transaction. A re-arm with the
         * delivered seq already consumed it; the KMD owns its retry clock. */
        if (reason == TG_GPU_EVT_EMC_VOTE && word == e->VoteWord) {
            WdfSpinLockRelease(e->Lock);
            return;
        }
        e->VoteWord = word;
    }
    if (reason & TG_GPU_EVT_PROVIDER_UP) {
        e->Epoch = SwFanGpuEvtNext(e->Epoch);
        e->LevelReported = FALSE;
        e->Accepting = TRUE;
    } else if (reason & TG_GPU_EVT_PROVIDER_DOWN) {
        if (!e->Accepting) {
            WdfSpinLockRelease(e->Lock);
            return; /* a repeated suspend must leave new Dx waiters parked */
        }
        e->Accepting = FALSE;
        e->LastDeliverTime = 0;
        e->TempValid = FALSE;
        e->TelemetryMs = 0;
    }
    e->Seq = SwFanGpuEvtNext(e->Seq);
    e->Reasons |= reason;
    if (e->Accepting || (reason & TG_GPU_EVT_PROVIDER_DOWN)) {
        /* Forward may still own the handoff across an entire Dx cycle.
         * A new power edge supersedes even a ready, unclaimed snapshot. */
        const BOOLEAN powerEdge = (reason & (TG_GPU_EVT_PROVIDER_UP | TG_GPU_EVT_PROVIDER_DOWN)) != 0;
        for (ULONG i = 0; i < RTL_NUMBER_OF(e->Slots); ++i) {
            if (e->Slots[i].Request && (!e->Slots[i].Ready || powerEdge)) {
                SwFanGpuEvtFillLocked(d,&e->Slots[i].Snapshot,KeQueryInterruptTime());
                e->Slots[i].Ready = TRUE;
            }
        }
        SwFanGpuEvtDrainLocked(d,&batch);
    }
    WdfSpinLockRelease(e->Lock);
    SwFanGpuEvtComplete(d,&batch);
}

/* The independent passive worker can deliver a floor while the EMC worker
 * holds EmcLock waiting for its ACK. Completion never calls the consumer
 * inline on a thread that owns SensorLock, CpuLock, PmicLock or EmcLock. */
static VOID SwFanGpuEvtWorkItem(WDFWORKITEM work)
{
    PSWFAN_DEVICE d = SwFanGetDevice((WDFDEVICE)WdfWorkItemGetParentObject(work));
    SwFanGpuEvtSignal(d,0);
}

static VOID SwFanGpuEvtPost(PSWFAN_DEVICE d, ULONG reason)
{
    SWFAN_GPU_EVT *e = &d->GpuEvt;
    if (!d->IsLite || !e->Enabled) return;
    WdfSpinLockAcquire(e->Lock);
    if (e->Accepting && !(reason == TG_GPU_EVT_EMC_VOTE &&
        e->VoteWord == ReadULongNoFence((volatile ULONG *)&d->EmcGpuVote.request))) {
        e->DeferredReasons |= reason;
        WdfWorkItemEnqueue(e->Work);
    }
    WdfSpinLockRelease(e->Lock);
}

static VOID SwFanGpuEvtWait(PSWFAN_DEVICE d, WDFREQUEST r, size_t inLen, size_t outLen)
{
    SWFAN_GPU_EVT *e = &d->GpuEvt;
    struct tg_gpu_platform_event *in, *out, input;
    NTSTATUS status;
    ULONG seq, epoch;
    BOOLEAN accepting;
    if (WdfRequestGetRequestorMode(r) != KernelMode) {
        WdfRequestComplete(r, STATUS_ACCESS_DENIED);
        return;
    }
    if (!d->IsLite || !e->Enabled) {
        WdfRequestComplete(r, STATUS_NOT_SUPPORTED);
        return;
    }
    if (!d->CpuConfigured) {
        WdfRequestComplete(r, STATUS_DEVICE_NOT_READY);
        return;
    }
    if (inLen < sizeof(input) || outLen < sizeof(input)) {
        WdfRequestComplete(r, STATUS_INFO_LENGTH_MISMATCH);
        return;
    }
    status = WdfRequestRetrieveInputBuffer(r, sizeof(input), (PVOID *)&in, NULL);
    if (NT_SUCCESS(status)) {
        input = *in;
        status = WdfRequestRetrieveOutputBuffer(r, sizeof(input), (PVOID *)&out, NULL);
    }
    if (NT_SUCCESS(status) && (input.size != sizeof(input) || input.abi >> 16 != TG_GPU_EVENT_ABI >> 16))
        status = STATUS_REVISION_MISMATCH;
    if (NT_SUCCESS(status) && input.temp_lo_c > input.temp_hi_c) status = STATUS_INVALID_PARAMETER;
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(r, status);
        return;
    }
    SwFanGpuEvtHud(d,FALSE);
    *out = input;
    WdfSpinLockAcquire(e->Lock);
    ULONGLONG now = KeQueryInterruptTime();
    BOOLEAN stale = input.seq != e->Seq || input.epoch != e->Epoch;
    BOOLEAN level = !e->LevelReported && SwFanGpuEvtOutside(e,input.temp_lo_c,input.temp_hi_c,now);
    if (e->Accepting && (stale || level)) {
        if (!stale && level) e->LevelReported = TRUE;
        SwFanGpuEvtFillLocked(d,out,now);
        e->Reasons = 0;
        e->LastDeliverTime = now;
        WdfSpinLockRelease(e->Lock);
        SwFanCheckGpuLiveness(d);
        WdfRequestCompleteWithInformation(r,STATUS_SUCCESS,sizeof(input));
        return;
    }
    ULONG i;
    for (i = 0; i < RTL_NUMBER_OF(e->Slots); ++i)
        if (!e->Slots[i].Request) break;
    if (i == RTL_NUMBER_OF(e->Slots)) {
        WdfSpinLockRelease(e->Lock);
        /* Temporary capacity pressure must permit a retry in this generation. */
        WdfRequestComplete(r,STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    seq = e->Seq;
    epoch = e->Epoch;
    accepting = e->Accepting;
    e->Slots[i].Request = r;
    e->Slots[i].Buffer = out;
    e->Slots[i].Lo = input.temp_lo_c;
    e->Slots[i].Hi = input.temp_hi_c;
    e->Slots[i].Snapshot = input;
    e->Slots[i].Ready = FALSE;
    InterlockedIncrement(&e->Parked);
    WdfSpinLockRelease(e->Lock);

    /* KMDF may synchronously invoke EvtIoCanceledOnQueue before returning. */
    status = WdfRequestForwardToIoQueue(r,e->Queue);
    if (!NT_SUCCESS(status)) {
        WdfSpinLockAcquire(e->Lock);
        SwFanGpuEvtRemoveLocked(d,r,FALSE);
        WdfSpinLockRelease(e->Lock);
        SwFanCheckGpuLiveness(d);
        WdfRequestComplete(r,status == STATUS_DEVICE_BUSY ? STATUS_INSUFFICIENT_RESOURCES : status);
        return;
    }
    /* Framework owns the old handle. Use only queue-retrieved requests. */
    SWFAN_GPU_DELIVERY batch = {0};
    WdfSpinLockAcquire(e->Lock);
    if (seq != e->Seq || epoch != e->Epoch || accepting != e->Accepting)
        SwFanGpuEvtDrainLocked(d,&batch);
    WdfSpinLockRelease(e->Lock);
    SwFanGpuEvtComplete(d,&batch);
}

/* Called by the temperature publisher under CpuLock. The event leaf
 * never acquires a sensor, CPU or PMIC lock. Re-evaluating the same sample
 * cannot advance Seq. Stale samples cannot satisfy a temperature window. */
static BOOLEAN SwFanGpuEvtTemperature(PSWFAN_DEVICE d)
{
    SWFAN_GPU_EVT *e = &d->GpuEvt;
    if (!d->IsLite) return FALSE;
    WdfSpinLockAcquire(e->Lock);
    BOOLEAN changed = e->TempValid != d->TempValid;
    if (e->TempSeq == d->TempSeq && !changed) {
        WdfSpinLockRelease(e->Lock);
        return FALSE;
    }
    e->LevelReported = FALSE;
    e->TempC = (int32_t)d->LastTemp;
    e->TempTime = d->TempSampleTime;
    e->TempSeq = d->TempSeq;
    e->TempValid = d->TempValid;
    BOOLEAN notify = changed;
    ULONGLONG now = KeQueryInterruptTime();
    for (ULONG i = 0; e->Accepting && !notify && i < RTL_NUMBER_OF(e->Slots); ++i) {
        if (e->Slots[i].Request) notify = SwFanGpuEvtOutside(e,e->Slots[i].Lo,e->Slots[i].Hi,now);
    }
    WdfSpinLockRelease(e->Lock);
    return notify;
}

/* Called after the CPU and sensor publications are unlocked. */
static VOID SwFanGpuEvtThermalChanged(PSWFAN_DEVICE d)
{
    SwFanQueueEmc(d);
    SwFanGpuEvtPost(d,TG_GPU_EVT_THERMAL);
}

static VOID SwFanGpuEvtHud(PSWFAN_DEVICE d, BOOLEAN query)
{
    SWFAN_GPU_EVT *e = &d->GpuEvt;
    ULONG old;
    if (!e->Enabled || !d->IsLite) return;
    WdfSpinLockAcquire(e->Lock);
    ULONGLONG now = KeQueryInterruptTime();
    old = e->TelemetryMs;
    if (query && e->Accepting) {
        e->HudLastQueryTime = now;
        e->TelemetryMs = 1000;
    } else if (now - e->HudLastQueryTime > 50000000ULL) {
        e->TelemetryMs = 0;
    }
    BOOLEAN changed = old != e->TelemetryMs;
    WdfSpinLockRelease(e->Lock);
    if (changed) SwFanGpuEvtSignal(d, TG_GPU_EVT_TELEMETRY);
}
#endif
