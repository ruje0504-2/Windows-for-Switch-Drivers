/* SPDX-License-Identifier: MIT
 * Exercise the actual hint worker with real Win32 threads/events and fake
 * processor samples/IOCTL transport. No hardware, registry or cursor access.
 * Run for either sampling interval; no assertion mirrors its literal value.
 */
#define UNICODE 1
#define _UNICODE 1
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "../../../drivers/SwitchFan/src/power_ioctl.h"

enum test_mode { NORMAL, BAD_SIZE, QUERY_ERROR, BAD_TIMES, SEND_ERROR,
                 DISABLE_IN_QUERY, STOP_IN_SEND };
static enum test_mode mode;
static volatile LONG g_loadEnabled, queries, sends;
static HANDLE g_loadStop, entered, release_gate;
static SWFAN_CPU_LOAD last_hint;

static LONG WINAPI fake_query(ULONG klass,PVOID buffer,ULONG bytes,PULONG returned);
static HMODULE WINAPI fake_module(LPCWSTR name)
{ assert(!wcscmp(name,L"ntdll.dll"));return (HMODULE)(uintptr_t)1; }
static FARPROC WINAPI fake_symbol(HMODULE module,LPCSTR name)
{ assert(module && !strcmp(name,"NtQuerySystemInformation"));return (FARPROC)(void *)fake_query; }
static void gate(void)
{
    assert(SetEvent(entered));
    assert(WaitForSingleObject(release_gate,5000)==WAIT_OBJECT_0);
}
static BOOL SendDeviceIoctl(LPCWSTR path,DWORD code,const void *in,DWORD in_bytes,
                           void *out,DWORD out_bytes,DWORD *error)
{
    assert(!wcscmp(path,L"\\\\.\\SwitchBacklight") && code==IOCTL_SWFAN_CPU_LOAD);
    assert(in && in_bytes==sizeof(SWFAN_CPU_LOAD) && !out && !out_bytes && error);
    memcpy(&last_hint,in,sizeof(last_hint));InterlockedIncrement(&sends);
    if (mode==STOP_IN_SEND) gate();
    *error=mode==SEND_ERROR?ERROR_NOT_READY:0;
    return mode!=SEND_ERROR;
}

#define GetModuleHandleW fake_module
#define GetProcAddress fake_symbol
#include "../cpu_load.h"
#undef GetModuleHandleW
#undef GetProcAddress

static LONG WINAPI fake_query(ULONG klass,PVOID buffer,ULONG bytes,PULONG returned)
{
    assert(klass==8 && bytes>=4*sizeof(SW_CPU_TIMES));
    LONG n=InterlockedIncrement(&queries);
    if (mode==DISABLE_IN_QUERY && n==3) gate();
    if (mode!=STOP_IN_SEND && n==(mode==NORMAL?3:5)) {
        gate();return -1; /* caller stops while this query is outstanding */
    }
    if (n==2 && mode==QUERY_ERROR) return -1;
    if (n==2 && mode==BAD_SIZE) { *returned=bytes+sizeof(SW_CPU_TIMES);return 0; }
    memset(buffer,0,bytes);
    SW_CPU_TIMES *times=buffer;
    for (unsigned i=0;i<4;++i) {
        times[i].KernelTime.QuadPart=n*1000;
        times[i].IdleTime.QuadPart=i?n*1000:0;
    }
    if (n==2 && mode==BAD_TIMES) times[0].IdleTime.QuadPart=100000;
    *returned=4*sizeof(*times);
    return 0;
}

static void reset(enum test_mode next)
{
    mode=next;InterlockedExchange(&g_loadEnabled,1);
    InterlockedExchange(&queries,0);InterlockedExchange(&sends,0);
    memset(&last_hint,0,sizeof(last_hint));
    g_loadStop=CreateEventW(NULL,TRUE,FALSE,NULL);
    entered=CreateEventW(NULL,FALSE,FALSE,NULL);
    release_gate=CreateEventW(NULL,FALSE,FALSE,NULL);
    assert(g_loadStop && entered && release_gate);
}
static void finish(HANDLE thread)
{
    DWORD exit_code=~0u;
    assert(WaitForSingleObject(thread,5000)==WAIT_OBJECT_0);
    assert(GetExitCodeThread(thread,&exit_code) && exit_code==0);
    CloseHandle(thread);CloseHandle(release_gate);CloseHandle(entered);CloseHandle(g_loadStop);
}
static void run(enum test_mode next)
{
    reset(next);
    HANDLE thread=CreateThread(NULL,0,CpuLoadWorker,NULL,0,NULL);assert(thread);
    assert(WaitForSingleObject(entered,5000)==WAIT_OBJECT_0);
    if (next==DISABLE_IN_QUERY) {
        InterlockedExchange(&g_loadEnabled,0);
        assert(SetEvent(release_gate));
        assert(WaitForSingleObject(entered,5000)==WAIT_OBJECT_0);
    }
    assert(SetEvent(g_loadStop));assert(SetEvent(release_gate));finish(thread);
    assert(queries==(next==STOP_IN_SEND?2:next==NORMAL?3:5));
    assert(sends==1 && last_hint.Version==SWFAN_POWER_STATUS_VERSION && last_hint.BusyPermille==1000);
    if (next==SEND_ERROR || next==DISABLE_IN_QUERY) assert(!g_loadEnabled);
}

int wmain(void)
{
    reset(NORMAL);assert(SetEvent(g_loadStop));
    HANDLE thread=CreateThread(NULL,0,CpuLoadWorker,NULL,0,NULL);assert(thread);finish(thread);
    assert(!queries && !sends);
    run(NORMAL);run(BAD_SIZE);run(QUERY_ERROR);run(BAD_TIMES);
    run(SEND_ERROR);run(DISABLE_IN_QUERY);run(STOP_IN_SEND);
    puts("PASS: pre-stop, busiest-core hint, malformed query, query failure, invalid times, failed IOCTL disable, concurrent disable and in-flight stop; no hardware IOCTLs.");
    return 0;
}
