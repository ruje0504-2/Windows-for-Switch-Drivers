/* SPDX-License-Identifier: ISC */
/* Real passive command execution and msgbuf ownership, simulated time/DMA. */
#include "../core/msgbuf_control.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void VOID;
typedef uint8_t UCHAR, BOOLEAN, *PUCHAR;
typedef uint16_t USHORT, *PUSHORT;
typedef int16_t *PSHORT;
typedef uint32_t ULONG;
typedef uint64_t ULONGLONG;
typedef int NTSTATUS, KIRQL;
#define NT_SUCCESS(x) ((x) >= 0)
#define STATUS_SUCCESS 0
#define STATUS_WAIT_0 0
#define STATUS_TIMEOUT 258
#define STATUS_CANCELLED (-1)
#define STATUS_INVALID_PARAMETER (-2)
#define STATUS_INSUFFICIENT_RESOURCES (-3)
#define STATUS_BUFFER_OVERFLOW (-4)
#define STATUS_UNSUCCESSFUL (-5)
#define STATUS_IO_TIMEOUT (-6)
#define SWIFI_COMMAND_TIMEOUT_100NS 20000000
#define ExAllocatePool2(f,n,t) malloc(n)
#define ExFreePoolWithTag(p,t) free(p)
#define RtlCopyMemory memcpy
#define RtlSecureZeroMemory(p,n) memset(p,0,n)
#define KeQueryInterruptTime() 0ull
typedef struct {
    struct { int *DataLock; } *Transport;
    int *CommandLock;
    int Running, Bound, RingProgress, ReplyReady;
    swifi_control Core;
    swifi_command_completion Reply;
    UCHAR ReplyData[SWIFI_CONTROL_BUFFER_SIZE];
} SWIFI_WIN_CONTROL;
static NTSTATUS WdfWaitLockAcquire(int *l, void *v) { assert(!*l && !v); ++*l; return 0; }
static void WdfWaitLockRelease(int *l) { assert(*l == 1); --*l; }
static void KeAcquireSpinLock(int *l, KIRQL *k) { assert(!*l); ++*l; *k=0; }
static void KeReleaseSpinLock(int *l, KIRQL k) { assert(*l == 1 && !k); --*l; }
static void KeClearEvent(int *v) { *v=0; }
static NTSTATUS ProtocolStatus(swifi_result result) { (void)result; return -9; }
static unsigned faults, publishes, busy, complete_on_wait;
static void ReportFault(SWIFI_WIN_CONTROL *c, NTSTATUS status)
{ assert(status == STATUS_IO_TIMEOUT && !*c->CommandLock); ++faults; c->Running = 0; }
static swifi_result submit(void *ctx, const uint8_t *items, uint16_t n)
{
    (void)ctx; assert(items && n == 2); if (busy) return SWIFI_RETRY; ++publishes; return SWIFI_OK;
}
static void completed(void *ctx, const swifi_command_completion *reply)
{
    SWIFI_WIN_CONTROL *c=ctx; c->Reply=*reply; c->ReplyReady=1;
    if (reply->length) memcpy(c->ReplyData,reply->response,reply->length);
}
static void event(void *ctx, const swifi_event_completion *e) { (void)ctx; (void)e; assert(0); }
static swifi_result reply(SWIFI_WIN_CONTROL *c, uint32_t id, uint16_t transaction, uint32_t command)
{
    uint8_t wire[24]={0x0c};
    for (unsigned n=0; n<4; ++n) {
        wire[4+n]=(uint8_t)(id>>(8*n)); wire[16+n]=(uint8_t)(command>>(8*n));
    }
    wire[12]=1; wire[14]=(uint8_t)transaction; wire[15]=(uint8_t)(transaction>>8);
    return swifi_control_complete(&c->Core,wire,sizeof(wire));
}
static NTSTATUS WaitFor(SWIFI_WIN_CONTROL *c, int *e, ULONGLONG deadline)
{
    assert(deadline && *c->CommandLock == 1 && !*c->Transport->DataLock);
    if (complete_on_wait && e == &c->ReplyReady) {
        c->Core.response.memory[0]=42;
        assert(reply(c,c->Core.request_id,c->Core.transaction,c->Core.command)==SWIFI_OK);
        return complete_on_wait == 2 ? STATUS_TIMEOUT : STATUS_WAIT_0 + 1;
    }
    return STATUS_TIMEOUT;
}
#include "link-io-under-test.inc"
int main(void)
{
    static UCHAR storage[2+SWIFI_EVENT_COUNT][SWIFI_CONTROL_BUFFER_SIZE];
    swifi_control_buffer b[2+SWIFI_EVENT_COUNT];
    for (unsigned i=0;i<2+SWIFI_EVENT_COUNT;++i)
        b[i]=(swifi_control_buffer){storage[i],0x80000000u+i*SWIFI_CONTROL_BUFFER_SIZE};
    static const swifi_control_ops ops={submit,completed,event};
    int spin=0, mutex=0;
    SWIFI_WIN_CONTROL c={.Running=1,.Bound=1,.CommandLock=&mutex};
    c.Transport=calloc(1,sizeof(*c.Transport)); assert(c.Transport); c.Transport->DataLock=&spin;
    assert(swifi_control_init(&c.Core,&ops,&c,b[0],b[1],b+2,0)==SWIFI_OK);
    UCHAR input=1, out=0xaa; USHORT count=0;
    busy=1; assert(SwifiControlExecute(&c,0,12,&input,1,&out,1,&count,NULL,1)==STATUS_IO_TIMEOUT);
    assert(!publishes && !faults && !c.Core.pending);
    busy=0; assert(SwifiControlExecute(&c,0,12,&input,1,&out,1,&count,NULL,1)==STATUS_IO_TIMEOUT);
    assert(c.Core.pending && !c.Core.stopped && c.Running && !faults && !count && out==0xaa);
    uint32_t held=c.Core.request_id; uint16_t tx=c.Core.transaction;
    input=9; assert(SwifiControlExecute(&c,0,127,&input,1,&out,1,&count,NULL,1)==STATUS_IO_TIMEOUT);
    assert(c.Core.input.memory[0]==1 && publishes==1 && c.Core.request_id==held);
    assert(reply(&c,held+1,tx,12)==SWIFI_PROTOCOL_ERROR && c.Core.pending);
    assert(reply(&c,held,tx,12)==SWIFI_OK && !c.Core.pending && out==0xaa);
    for (unsigned mode=1; mode<=2; ++mode) {
        complete_on_wait=mode; out=0;
        assert(SwifiControlExecute(&c,0,127,&input,1,&out,1,&count,NULL,1)==0);
        assert(out==42 && count==1 && !faults && !c.Core.pending && !c.Core.stopped);
    }
    complete_on_wait=0;
    assert(SwifiControlExecute(&c,0,52,&input,1,&out,1,&count,NULL,0)==STATUS_IO_TIMEOUT);
    assert(faults==1 && !c.Running && c.Core.stopped && !mutex && !spin);
    free(c.Transport);
    puts("PASS: abandoned observer retains tagged DMA, late reply/race recovers, required command still faults");
}
