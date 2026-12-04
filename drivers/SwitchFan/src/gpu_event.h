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

/* Every slot retains its own window, including when another waiter cancels. */
static VOID SwFanGpuEvtRemoveLocked(PSWFAN_DEVICE d, WDFREQUEST r, BOOLEAN deliver)
{
    SWFAN_GPU_EVT *e = &d->GpuEvt;
    for (ULONG i = 0; i < RTL_NUMBER_OF(e->Slots); ++i) {
        if (e->Slots[i].Request == r) {
            if (deliver) SwFanGpuEvtFillLocked(d, e->Slots[i].Buffer, KeQueryInterruptTime());
            e->Slots[i].Request = NULL;
            e->Slots[i].Buffer = NULL;
            InterlockedDecrement(&e->Parked);
            return;
        }
    }
    NT_ASSERT(FALSE);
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
    WDFREQUEST requests[SWFAN_GPU_WAIT_LIMIT];
    ULONG count = 0;
    if (!e->Enabled || !d->IsLite) return;
    WdfSpinLockAcquire(e->Lock);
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
        while (count < RTL_NUMBER_OF(requests) &&
               NT_SUCCESS(WdfIoQueueRetrieveNextRequest(e->Queue, &requests[count]))) {
            SwFanGpuEvtRemoveLocked(d, requests[count], TRUE);
            ++count;
        }
        if (count) {
            e->Reasons = 0;
            if (e->Accepting) e->LastDeliverTime = KeQueryInterruptTime();
        }
    }
    WdfSpinLockRelease(e->Lock);
    SwFanCheckGpuLiveness(d);
    for (ULONG i = 0; i < count; ++i)
        WdfRequestCompleteWithInformation(requests[i], STATUS_SUCCESS, sizeof(struct tg_gpu_platform_event));
}

static VOID SwFanGpuEvtWait(PSWFAN_DEVICE d, WDFREQUEST r, size_t inLen, size_t outLen)
{
    SWFAN_GPU_EVT *e = &d->GpuEvt;
    struct tg_gpu_platform_event *in, *out, input;
    NTSTATUS status;
    ULONG_PTR info = 0;
    if (WdfRequestGetRequestorMode(r) != KernelMode) {
        WdfRequestComplete(r, STATUS_ACCESS_DENIED);
        return;
    }
    if (!d->IsLite || !d->CpuConfigured || !e->Enabled) {
        WdfRequestComplete(r, STATUS_NOT_SUPPORTED);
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
    if (e->Accepting && (input.seq != e->Seq || input.epoch != e->Epoch ||
                          SwFanGpuEvtOutside(e, input.temp_lo_c, input.temp_hi_c, now))) {
        SwFanGpuEvtFillLocked(d, out, now);
        e->Reasons = 0;
        e->LastDeliverTime = KeQueryInterruptTime();
        info = sizeof(input);
    } else {
        status = STATUS_DEVICE_BUSY;
        for (ULONG i = 0; i < RTL_NUMBER_OF(e->Slots); ++i) {
            if (e->Slots[i].Request) continue;
            status = WdfRequestForwardToIoQueue(r, e->Queue);
            if (NT_SUCCESS(status)) {
                e->Slots[i].Request = r;
                e->Slots[i].Buffer = out;
                e->Slots[i].Lo = input.temp_lo_c;
                e->Slots[i].Hi = input.temp_hi_c;
                InterlockedIncrement(&e->Parked);
            }
            break;
        }
    }
    WdfSpinLockRelease(e->Lock);
    SwFanCheckGpuLiveness(d);
    if (info || !NT_SUCCESS(status)) WdfRequestCompleteWithInformation(r, status, info);
}

/* Called by the temperature publisher under CpuLock. The event leaf
 * never acquires a sensor, CPU or PMIC lock. Re-evaluating the same sample
 * cannot advance Seq. Stale samples cannot satisfy a temperature window. */
static VOID SwFanGpuEvtTemperature(PSWFAN_DEVICE d)
{
    SWFAN_GPU_EVT *e = &d->GpuEvt;
    if (!d->IsLite) return;
    WdfSpinLockAcquire(e->Lock);
    BOOLEAN changed = e->TempValid != d->TempValid;
    if (e->TempSeq == d->TempSeq && !changed) {
        WdfSpinLockRelease(e->Lock);
        return;
    }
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
    if (changed) SwFanQueueEmc(d);
    if (notify) SwFanGpuEvtSignal(d,TG_GPU_EVT_THERMAL);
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
