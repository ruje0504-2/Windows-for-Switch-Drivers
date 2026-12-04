/* The generated includes contain the unchanged production types and functions.
 * Only KMDF, kernel synchronization, and the transaction body are substituted. */
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "transaction_stats.h"

typedef void VOID, *PVOID, *HANDLE, *WDFCMRESLIST;
typedef uint8_t UCHAR, KIRQL;
typedef uint16_t USHORT;
typedef uint32_t ULONG;
typedef int32_t LONG, NTSTATUS;
typedef size_t SIZE_T;
typedef bool BOOLEAN;
typedef int WDF_POWER_DEVICE_STATE;
typedef struct { int64_t QuadPart; } LARGE_INTEGER;
typedef pthread_mutex_t KSPIN_LOCK;
typedef struct { pthread_mutex_t lock; pthread_cond_t changed; bool set, initialized; } KEVENT, *PKEVENT;
typedef struct node { struct node *Flink, *Blink; } LIST_ENTRY, *PLIST_ENTRY;
typedef void *PEX_TIMER;
typedef struct worker *WDFWORKITEM;
typedef struct request *SPBREQUEST, *WDFREQUEST;

#define TRUE true
#define FALSE false
#define STATUS_SUCCESS 0
#define STATUS_CANCELLED (-1)
#define STATUS_DEVICE_NOT_READY (-2)
#define STATUS_IO_DEVICE_ERROR (-3)
#define STATUS_IO_TIMEOUT (-4)
#define WaitAny 1
#define NotificationEvent 0
#define STATUS_WAIT_0 0
#define STATUS_WAIT_1 1
#define NT_SUCCESS(s) ((s) >= 0)
#define PASSIVE_LEVEL 0
#define APC_LEVEL 1
#define DISPATCH_LEVEL 2
#define Executive 0
#define KernelMode 0
#define IO_NO_INCREMENT 0
#define I2C_MAX_TRANSFER 4096
#define WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(type, getter)
#define _IRQL_requires_(level)
#define NT_ASSERT assert
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define CONTAINING_RECORD(p,type,field) ((type *)((char *)(p) - offsetof(type,field)))

#include "driver-types.inc"
typedef TEGRA_I2C_DEVICE *WDFDEVICE;
typedef TEGRA_I2C_TARGET *SPBTARGET;
typedef void (*cancel_fn)(WDFREQUEST);

enum { MAX_REQUESTS = 512 };
struct worker {
    WDFDEVICE dev;
    pthread_t thread;
    pthread_mutex_t lock;
    pthread_cond_t changed;
    bool enabled, queued, running, finish, hold_return, flushing;
    int flushes;
};
struct request {
    TEGRA_I2C_REQUEST context;
    WDFDEVICE dev;
    unsigned id;
    bool pre_cancelled, claimed;
    cancel_fn cancel;
    SIZE_T info;
};
static struct {
    pthread_mutex_t lock;
    pthread_cond_t changed;
    unsigned admit[MAX_REQUESTS], hardware[MAX_REQUESTS], retire[MAX_REQUESTS];
    unsigned admissions, transfers, completions, allocations, active;
    unsigned blocked_id, reenter_id, idle_signals, stop_waiters;
    bool hold_idle_signal;
    KIRQL last_signal_irql;
    bool entered, release, gate_waiting, on_worker[MAX_REQUESTS];
    NTSTATUS status[MAX_REQUESTS];
    SIZE_T bytes[MAX_REQUESTS];
} record = {.lock = PTHREAD_MUTEX_INITIALIZER, .changed = PTHREAD_COND_INITIALIZER};
static _Thread_local KIRQL irql;
static _Thread_local bool locked, worker_thread;
static TEGRA_I2C_DEVICE dev;
static struct worker worker;
static TEGRA_I2C_TARGET target = {0x33, 400000};
static unsigned closed, unmapped;

#define KeGetCurrentIrql() (irql)
#define TegraI2cGetDevice(d) (d)
#define TegraI2cGetTarget(t) (t)
#define TegraI2cGetRequest(r) (&(r)->context)
#define SpbRequestGetController(r) ((r)->dev)
#define WdfWorkItemGetParentObject(w) ((w)->dev)

static void KeAcquireSpinLock(KSPIN_LOCK *l, KIRQL *old) {
    assert(!locked && irql <= DISPATCH_LEVEL);
    pthread_mutex_lock(l);
    *old = irql; irql = DISPATCH_LEVEL; locked = true;
}
static void KeReleaseSpinLock(KSPIN_LOCK *l, KIRQL old) {
    assert(locked); irql = old; locked = false;
    pthread_mutex_unlock(l);
}
static bool IsListEmpty(PLIST_ENTRY head) { return head->Flink == head; }
static void InsertTailList(PLIST_ENTRY head, PLIST_ENTRY entry) {
    assert(locked); entry->Flink = head; entry->Blink = head->Blink;
    head->Blink->Flink = entry; head->Blink = entry;
}
static PLIST_ENTRY RemoveHeadList(PLIST_ENTRY head) {
    assert(locked && !IsListEmpty(head)); PLIST_ENTRY e = head->Flink;
    head->Flink = e->Flink; e->Flink->Blink = head; return e;
}
static void KeInitializeEvent(PKEVENT e, int type, bool state) {
    assert(type == NotificationEvent && !e->initialized);
    assert(!pthread_mutex_init(&e->lock, NULL) && !pthread_cond_init(&e->changed, NULL));
    e->initialized = true; e->set = state;
}
static bool KeReadStateEvent(PKEVENT e) {
    pthread_mutex_lock(&e->lock); bool state = e->set;
    pthread_mutex_unlock(&e->lock); return state;
}
static void KeClearEvent(PKEVENT e) {
    pthread_mutex_lock(&e->lock); e->set = false; pthread_mutex_unlock(&e->lock);
}
static void KeSetEvent(PKEVENT e, int increment, bool wait) {
    assert(!increment && !wait);
    if (e == &dev.Idle) {
        assert(!locked);
        pthread_mutex_lock(&record.lock);
        record.last_signal_irql = irql;
        ++record.idle_signals; pthread_cond_broadcast(&record.changed);
        while (record.hold_idle_signal) pthread_cond_wait(&record.changed, &record.lock);
        pthread_mutex_unlock(&record.lock);
    }
    pthread_mutex_lock(&e->lock); e->set = true;
    pthread_cond_broadcast(&e->changed); pthread_mutex_unlock(&e->lock);
}
static void KeWaitForSingleObject(PKEVENT e, int reason, int mode, bool alert, void *timeout) {
    assert(!locked && irql == PASSIVE_LEVEL && !reason && !mode && !alert && !timeout && e == &dev.Idle);
    pthread_mutex_lock(&record.lock); ++record.stop_waiters;
    pthread_cond_broadcast(&record.changed); pthread_mutex_unlock(&record.lock);
    pthread_mutex_lock(&e->lock);
    while (!e->set) pthread_cond_wait(&e->changed, &e->lock);
    pthread_mutex_unlock(&e->lock);
}
/* A contended shared LDO2 gate. The request's real cancel event wakes
 * this worker while the other driver still owns the gate. */
static NTSTATUS KeWaitForMultipleObjects(ULONG count, PVOID *objects, int type, int reason, int mode,
                                         bool alert, LARGE_INTEGER *timeout, void *blocks) {
    assert(irql == PASSIVE_LEVEL && !locked && count == 2 && type == WaitAny);
    assert(reason == Executive && mode == KernelMode && !alert && !blocks && timeout->QuadPart == -10000000);
    assert(objects[1] == dev.SdGate);
    pthread_mutex_lock(&record.lock); record.gate_waiting = true;
    pthread_cond_broadcast(&record.changed); pthread_mutex_unlock(&record.lock);
    PKEVENT cancel = objects[0];
    pthread_mutex_lock(&cancel->lock);
    while (!cancel->set) pthread_cond_wait(&cancel->changed, &cancel->lock);
    pthread_mutex_unlock(&cancel->lock);
    return STATUS_WAIT_0;
}
static void WdfWorkItemEnqueue(WDFWORKITEM w) {
    pthread_mutex_lock(&w->lock); assert(!w->queued); w->queued = true;
    pthread_cond_broadcast(&w->changed); pthread_mutex_unlock(&w->lock);
}
static void WdfWorkItemFlush(WDFWORKITEM w) {
    assert(irql == PASSIVE_LEVEL && !locked && !worker_thread);
    pthread_mutex_lock(&w->lock); w->flushing = true;
    pthread_cond_broadcast(&w->changed);
    while (w->queued || w->running) pthread_cond_wait(&w->changed, &w->lock);
    ++w->flushes; w->flushing = false; pthread_mutex_unlock(&w->lock);
}
static NTSTATUS WdfRequestMarkCancelableEx(WDFREQUEST r, cancel_fn cancel) {
    assert(locked); pthread_mutex_lock(&record.lock);
    assert(record.admissions < MAX_REQUESTS);
    record.admit[record.admissions++] = r->id;
    NTSTATUS status = r->pre_cancelled ? STATUS_CANCELLED : STATUS_SUCCESS;
    if (NT_SUCCESS(status)) r->cancel = cancel;
    pthread_mutex_unlock(&record.lock); return status;
}
static NTSTATUS WdfRequestUnmarkCancelable(WDFREQUEST r) {
    pthread_mutex_lock(&record.lock); assert(r->cancel);
    NTSTATUS status = r->claimed ? STATUS_CANCELLED : STATUS_SUCCESS;
    if (!r->claimed) r->cancel = NULL;
    pthread_mutex_unlock(&record.lock); return status;
}
static void WdfRequestSetInformation(WDFREQUEST r, SIZE_T bytes) { r->info = bytes; }
static void submit(unsigned id, KIRQL level);
static void SpbRequestComplete(SPBREQUEST r, NTSTATUS status) {
    assert(!locked); pthread_mutex_lock(&record.lock);
    unsigned id = r->id; assert(id < MAX_REQUESTS && record.completions < MAX_REQUESTS);
    record.retire[record.completions++] = id;
    record.status[id] = status; record.bytes[id] = r->info;
    bool reenter = record.reenter_id == id && id != 0;
    pthread_cond_broadcast(&record.changed); pthread_mutex_unlock(&record.lock);
    if (r->context.CancelEvent.initialized) {
        assert(!pthread_cond_destroy(&r->context.CancelEvent.changed));
        assert(!pthread_mutex_destroy(&r->context.CancelEvent.lock));
    }
    free(r); /* Make all post-completion request/context touches visible to ASan. */
    if (reenter) submit(id + 1, PASSIVE_LEVEL);
}
static NTSTATUS TegraI2cAcquireRequestGate(PTEGRA_I2C_DEVICE, SPBREQUEST);
static NTSTATUS TegraI2cExecuteRequest(PTEGRA_I2C_DEVICE d, const TEGRA_I2C_TARGET *t,
                                       SPBREQUEST r, ULONG count, SIZE_T *total) {
    assert(irql == PASSIVE_LEVEL && !locked && d == &dev);
    assert(t->Address == 0x33 && t->Speed == 400000 && count == (r->id % 3 == 2 ? 2u : 1u));
    NTSTATUS gate = TegraI2cAcquireRequestGate(d, r);
    if (!NT_SUCCESS(gate)) return gate;
    pthread_mutex_lock(&record.lock);
    assert(++record.active == 1); record.hardware[record.transfers++] = r->id;
    record.on_worker[r->id] = worker_thread;
    if (r->id == record.blocked_id) {
        record.entered = true; pthread_cond_broadcast(&record.changed);
        while (!record.release) pthread_cond_wait(&record.changed, &record.lock);
    }
    --record.active; pthread_mutex_unlock(&record.lock);
    if (r->id == 263 || r->id == 266) {
        *total = 1; return STATUS_IO_DEVICE_ERROR; /* Second leg failed after first committed. */
    }
    *total = count; return STATUS_SUCCESS;
}
static BOOLEAN ExDeleteTimer(PEX_TIMER t, bool cancel, bool wait, void *args) {
    assert(t && cancel && wait && !args && worker.flushes && !dev.Busy && !dev.Online);
    assert(irql == PASSIVE_LEVEL && !locked);
    free(t);
    return false;
}
static void ZwClose(HANDLE h) {
    assert(h && !dev.Online && !dev.Busy && worker.flushes && !record.active); ++closed;
}
static void MmUnmapIoSpace(PVOID p, ULONG length) {
    assert(p && length && closed && !dev.Online && !dev.Busy && worker.flushes); ++unmapped;
}
#include "driver-queue.inc"

static void *work_loop(void *arg) {
    WDFWORKITEM w = arg; worker_thread = true;
    pthread_mutex_lock(&w->lock);
    while (!w->finish) {
        while (!w->finish && (!w->queued || !w->enabled)) pthread_cond_wait(&w->changed, &w->lock);
        if (w->finish) break;
        w->queued = false; w->running = true; pthread_mutex_unlock(&w->lock);
        TegraI2cEvtWorker(w);
        pthread_mutex_lock(&w->lock);
        while (w->hold_return) pthread_cond_wait(&w->changed, &w->lock);
        w->running = false; pthread_cond_broadcast(&w->changed);
    }
    pthread_mutex_unlock(&w->lock); return NULL;
}
static void enable_work(bool enabled) {
    pthread_mutex_lock(&worker.lock); worker.enabled = enabled;
    pthread_cond_broadcast(&worker.changed); pthread_mutex_unlock(&worker.lock);
}
static SPBREQUEST new_request(unsigned id) {
    SPBREQUEST r = calloc(1, sizeof(*r)); assert(r);
    r->dev = &dev; r->id = id; r->info = 999;
    pthread_mutex_lock(&record.lock); ++record.allocations; pthread_mutex_unlock(&record.lock);
    return r;
}
static void deliver(SPBREQUEST r, KIRQL level) {
    KIRQL old = irql; irql = level;
    switch (r->id % 3) {
    case 0: TegraI2cEvtRead(&dev, &target, r, 1); break;
    case 1: TegraI2cEvtWrite(&dev, &target, r, 1); break;
    default: TegraI2cEvtSequence(&dev, &target, r, 2); break;
    }
    assert(irql == level && !locked); irql = old;
}
static void submit(unsigned id, KIRQL level) { deliver(new_request(id), level); }
static void dispatch_cancel(SPBREQUEST r, cancel_fn callback) {
    irql = DISPATCH_LEVEL; callback(r); irql = PASSIVE_LEVEL;
}
static cancel_fn claim_cancel(SPBREQUEST r) {
    pthread_mutex_lock(&record.lock); assert(r->cancel && !r->claimed);
    r->claimed = true; cancel_fn callback = r->cancel;
    pthread_mutex_unlock(&record.lock); return callback;
}
static void wait_queue_empty(void) {
    for (;;) {
        KIRQL old;
        KeAcquireSpinLock(&dev.QueueLock, &old);
        bool busy = dev.Busy;
        KeReleaseSpinLock(&dev.QueueLock, old);
        if (!busy) return;
        sched_yield();
    }
}
static void idle(void) {
    wait_queue_empty();
    WdfWorkItemFlush(&worker);
}
static void *producer(void *arg) {
    unsigned first = *(unsigned *)arg;
    for (unsigned i = first; i < first + 48; ++i) submit(i, (KIRQL)(i % 3));
    return NULL;
}
static void *exit_d0(void *arg) {
    (void)arg; assert(TegraI2cEvtD0Exit(&dev, 0) == STATUS_SUCCESS); return NULL;
}
static void *inline_head(void *arg) { deliver(arg, PASSIVE_LEVEL); return NULL; }
static void wait_for_head(void) {
    pthread_mutex_lock(&record.lock);
    while (!record.entered) pthread_cond_wait(&record.changed, &record.lock);
    pthread_mutex_unlock(&record.lock);
}
static void unblock_head(void) {
    pthread_mutex_lock(&record.lock); record.release = true;
    pthread_cond_broadcast(&record.changed); pthread_mutex_unlock(&record.lock);
}
static void start_block(unsigned id) {
    pthread_mutex_lock(&record.lock); record.blocked_id = id;
    record.entered = record.release = false; pthread_mutex_unlock(&record.lock);
}
static void check_order(unsigned start, unsigned end) {
    assert(end == record.admissions && end == record.completions);
    for (unsigned i = start; i < end; ++i) assert(record.admit[i] == record.retire[i]);
}

int main(void) {
    assert(!pthread_mutex_init(&dev.QueueLock, NULL));
    assert(!pthread_mutex_init(&dev.Idle.lock, NULL) && !pthread_cond_init(&dev.Idle.changed, NULL));
    dev.Idle.set = true; dev.Pending.Flink = dev.Pending.Blink = &dev.Pending;
    dev.Worker = &worker; worker.dev = &dev;
    assert(!pthread_mutex_init(&worker.lock, NULL) && !pthread_cond_init(&worker.changed, NULL));
    assert(!pthread_create(&worker.thread, NULL, work_loop, &worker));
    TegraI2cSetOnline(&dev, TRUE);

    /* The worker is physically blocked: elevated submissions and the PASSIVE
     * follower must return before any can touch the mock controller. */
    submit(1, PASSIVE_LEVEL);
    assert(record.completions == 1 && !record.on_worker[1]);
    submit(2, DISPATCH_LEVEL); submit(3, PASSIVE_LEVEL); submit(4, APC_LEVEL);
    assert(record.transfers == 1 && record.completions == 1);
    record.reenter_id = 4; enable_work(true); idle();
    check_order(0, 5);
    for (unsigned i = 2; i <= 5; ++i) assert(record.on_worker[i]);
    puts("PASS idle PASSIVE, deferred DISPATCH/APC, mixed FIFO and reentrant completion");

    /* Pin an inline head in hardware while four simultaneous callers append. */
    start_block(6); pthread_t head;
    assert(!pthread_create(&head, NULL, inline_head, new_request(6)));
    wait_for_head();
    unsigned first[] = {10, 70, 130, 190}; pthread_t producers[4];
    for (unsigned i = 0; i < 4; ++i) assert(!pthread_create(&producers[i], NULL, producer, &first[i]));
    for (unsigned i = 0; i < 4; ++i) assert(!pthread_join(producers[i], NULL));
    assert(record.transfers == 6 && record.completions == 5);
    unblock_head(); assert(!pthread_join(head, NULL)); idle();
    check_order(5, 198);
    assert(!memcmp(record.hardware, record.admit, record.admissions * sizeof(unsigned)));
    puts("PASS four simultaneous producers, 192 mixed submissions behind a PASSIVE owner");

    /* A pre-cancelled head, a queued cancellation, then a live APC request. */
    enable_work(false);
    SPBREQUEST pre = new_request(250); pre->pre_cancelled = true; deliver(pre, DISPATCH_LEVEL);
    SPBREQUEST queued = new_request(251); deliver(queued, PASSIVE_LEVEL);
    dispatch_cancel(queued, claim_cancel(queued)); submit(252, APC_LEVEL);
    enable_work(true); idle(); check_order(198, 201);
    assert(record.status[250] == STATUS_CANCELLED && record.status[251] == STATUS_CANCELLED);
    assert(!record.bytes[250] && !record.bytes[251] && record.status[252] == STATUS_SUCCESS);
    assert(record.transfers == 199 && record.hardware[198] == 252);
    start_block(253); SPBREQUEST active = new_request(253); deliver(active, DISPATCH_LEVEL);
    wait_for_head(); dispatch_cancel(active, claim_cancel(active));
    unblock_head(); idle(); assert(record.status[253] == STATUS_SUCCESS && record.bytes[253] == 1);
    puts("PASS pre-cancelled, queued and in-flight cancel-before-unmark with immediate request free");

    /* KMDF claims cancellation, but holds its callback past unmark. D0Exit
     * must stay blocked even after the inline owner has already returned. */
    start_block(255); SPBREQUEST late = new_request(255);
    assert(!pthread_create(&head, NULL, inline_head, late)); wait_for_head();
    cancel_fn late_cb = claim_cancel(late);
    submit(256, DISPATCH_LEVEL); submit(257, PASSIVE_LEVEL);
    SPBREQUEST both = new_request(258); deliver(both, APC_LEVEL);
    dispatch_cancel(both, claim_cancel(both));
    pthread_t stop; assert(!pthread_create(&stop, NULL, exit_d0, NULL));
    while (TegraI2cRequestStatus(&dev, late) == STATUS_SUCCESS) sched_yield();
    unsigned admitted = record.admissions;
    submit(259, DISPATCH_LEVEL); assert(record.status[259] == STATUS_DEVICE_NOT_READY);
    assert(record.admissions == admitted);
    unblock_head(); assert(!pthread_join(head, NULL));
    assert(record.completions == 203 && dev.Busy && !dev.Online);
    /* Retire the handed-off head while its followers are still parked. */
    enable_work(false); dispatch_cancel(late, late_cb);
    assert(record.status[255] == STATUS_SUCCESS && record.bytes[255] == 1);
    enable_work(true);
    assert(!pthread_join(stop, NULL));
    assert(record.status[256] == STATUS_DEVICE_NOT_READY && !record.bytes[256]);
    assert(record.status[257] == STATUS_DEVICE_NOT_READY && !record.bytes[257]);
    assert(record.status[258] == STATUS_CANCELLED && !record.bytes[258]);
    assert(record.transfers == 201 && !dev.Busy && IsListEmpty(&dev.Pending));
    for (unsigned i = 0; i < 4; ++i) assert(record.retire[203+i] == 255+i);
    puts("PASS D0Exit, late cancel ownership, closed admission and ordered backlog drain");

    TegraI2cSetOnline(&dev, TRUE);
    /* Both unmark races preserve a real error and its transferred prefix. */
    start_block(263); SPBREQUEST error = new_request(263); deliver(error, DISPATCH_LEVEL);
    wait_for_head(); dispatch_cancel(error, claim_cancel(error)); unblock_head(); idle();
    assert(record.status[263] == STATUS_IO_DEVICE_ERROR && record.bytes[263] == 1);
    start_block(266); error = new_request(266);
    assert(!pthread_create(&head, NULL, inline_head, error)); wait_for_head();
    cancel_fn error_cb = claim_cancel(error); unblock_head(); assert(!pthread_join(head, NULL));
    dispatch_cancel(error, error_cb); idle();
    assert(record.status[266] == STATUS_IO_DEVICE_ERROR && record.bytes[266] == 1);
    puts("PASS both cancel/unmark orders preserve committed writes and true partial errors");

    KEVENT held_gate = {0}; dev.SdGate = &held_gate;
    SPBREQUEST waiting = new_request(267); deliver(waiting, DISPATCH_LEVEL);
    pthread_mutex_lock(&record.lock);
    while (!record.gate_waiting) pthread_cond_wait(&record.changed, &record.lock);
    pthread_mutex_unlock(&record.lock);
    dispatch_cancel(waiting, claim_cancel(waiting)); idle();
    assert(record.status[267] == STATUS_CANCELLED && record.bytes[267] == 0);
    dev.SdGate = NULL;
    puts("PASS real cancel callback wakes PASSIVE gate waiter while shared gate stays held");

    /* Gate the last inline owner's out-of-lock notification. Two Stop
     * callers must both wait, and another admission cannot steal the wake. */
    start_block(269); SPBREQUEST last = new_request(269);
    assert(!pthread_create(&head, NULL, inline_head, last)); wait_for_head();
    pthread_mutex_lock(&record.lock); record.hold_idle_signal = true;
    unsigned signals = record.idle_signals, waiters = record.stop_waiters;
    pthread_mutex_unlock(&record.lock);
    assert(!pthread_create(&stop, NULL, exit_d0, NULL));
    while (TegraI2cRequestStatus(&dev, last) == STATUS_SUCCESS) sched_yield();
    unblock_head();
    pthread_mutex_lock(&record.lock);
    while (record.idle_signals == signals) pthread_cond_wait(&record.changed, &record.lock);
    pthread_mutex_unlock(&record.lock);
    pthread_t other_stop; assert(!pthread_create(&other_stop, NULL, exit_d0, NULL));
    pthread_mutex_lock(&record.lock);
    while (record.stop_waiters != waiters+2) pthread_cond_wait(&record.changed, &record.lock);
    pthread_mutex_unlock(&record.lock);
    assert(!KeReadStateEvent(&dev.Idle));
    submit(270, DISPATCH_LEVEL); assert(record.status[270] == STATUS_DEVICE_NOT_READY);
    pthread_mutex_lock(&record.lock); record.hold_idle_signal = false;
    pthread_cond_broadcast(&record.changed); pthread_mutex_unlock(&record.lock);
    assert(!pthread_join(head, NULL) && !pthread_join(stop, NULL) && !pthread_join(other_stop, NULL));
    assert(record.idle_signals == signals+1 && KeReadStateEvent(&dev.Idle));
    TegraI2cSetOnline(&dev, TRUE);
    /* The configured SpbCx queue issues the next request after the prior
     * completion. Exercise that normal pattern at all three IRQLs as well. */
    for (unsigned id = 271; id < 280; ++id) {
        submit(id, (KIRQL)(id % 3)); idle();
        assert(record.status[id] == STATUS_SUCCESS && record.retire[record.completions-1] == id);
    }
    assert(record.idle_signals == signals+1);
    puts("PASS one drain notification after unlock, two simultaneous Stop waiters, sequential SpbCx delivery");

    start_block(280); last = new_request(280);
    assert(!pthread_create(&head, NULL, inline_head, last)); wait_for_head();
    cancel_fn final_cancel = claim_cancel(last);
    assert(!pthread_create(&stop, NULL, exit_d0, NULL));
    while (TegraI2cRequestStatus(&dev, last) == STATUS_SUCCESS) sched_yield();
    unblock_head(); assert(!pthread_join(head, NULL));
    assert(!KeReadStateEvent(&dev.Idle));
    dispatch_cancel(last, final_cancel); assert(!pthread_join(stop, NULL));
    assert(record.status[280] == STATUS_SUCCESS && record.bytes[280] == 1);
    assert(record.last_signal_irql == DISPATCH_LEVEL && record.idle_signals == signals+2);
    TegraI2cSetOnline(&dev, TRUE);
    puts("PASS DISPATCH cancel retires the last committed request and signals drain outside QueueLock");

    pthread_mutex_lock(&worker.lock); worker.hold_return = true; pthread_mutex_unlock(&worker.lock);
    submit(260, APC_LEVEL);
    wait_queue_empty();
    assert(record.status[260] == STATUS_SUCCESS && record.on_worker[260]);
    assert(!pthread_create(&stop, NULL, exit_d0, NULL));
    pthread_mutex_lock(&worker.lock);
    while (!worker.flushing) pthread_cond_wait(&worker.changed, &worker.lock);
    assert(worker.running && !dev.Busy);
    worker.hold_return = false; pthread_cond_broadcast(&worker.changed); pthread_mutex_unlock(&worker.lock);
    assert(!pthread_join(stop, NULL));
    dev.PollTimer = calloc(1, 1); assert(dev.PollTimer);
    dev.Base = (UCHAR *)&dev; dev.Length = 256; dev.SdGateHandle = &dev;
    assert(TegraI2cEvtReleaseHardware(&dev, NULL) == STATUS_SUCCESS);
    TegraI2cEvtIoCleanup(&dev);
    assert(closed == 1 && unmapped == 1 && !dev.Base && !dev.SdGateHandle && !dev.PollTimer);
    assert(record.allocations == record.completions && !dev.Busy && IsListEmpty(&dev.Pending));
    pthread_mutex_lock(&worker.lock); worker.finish = true; pthread_cond_signal(&worker.changed);
    pthread_mutex_unlock(&worker.lock); assert(!pthread_join(worker.thread, NULL));
    printf("PASS restart, work-item flush before release/cleanup, %u allocated and completed exactly once\n",
           record.completions);
}
