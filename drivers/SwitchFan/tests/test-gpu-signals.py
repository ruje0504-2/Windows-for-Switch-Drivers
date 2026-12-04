"""Audit the production vote and policy paths, including suspend ordering."""
from pathlib import Path
import re
src = Path(__file__).resolve().parents[1] / 'src'
texts = {p.name: p.read_text() for p in src.rglob('*') if p.is_file()}
vote = re.compile(r'\btg_emc_gpu_request\s*\(')
count = 0
for name, body in texts.items():
    for match in vote.finditer(body):
        delivery = re.search(r'SwFanGpuEvt(?:Signal|Post)\(',body[match.end():])
        assert delivery, name
        end = match.end() + delivery.start()
        between = body[match.end():end]
        assert '\n}' not in between and 'SwFanPmicUnlock(' in between, name
        assert 'TG_GPU_EVT_EMC_VOTE' in body[end:end+80], name
        count += 1
assert count == 4
policy = texts['gpu_pmic.h'].split('static BOOLEAN SwFanPublishGpuPolicy')[1].split('\n}')[0]
assert policy.index('InterlockedExchange') < policy.index('TG_GPU_EVT_POLICY')
for name in ('SwFanDvfsFailureLocked','SwFanSetPowerMode'):
    assert 'SwFanPublishGpuPolicy(' in texts['gpu_pmic.h'].split('static NTSTATUS '+name)[1].split('\n}')[0]
suspend = texts['switchfan.c'].split('NTSTATUS SwFanEvtSuspend(')[1].split('\n}')[0]
ordered = ['SuspendCompleted','TimerStopping = TRUE','SwEmcIrqMask','WdfTimerStop','WdfDpcCancel',
           'WdfWorkItemFlush','SwFanEmcStopLoad','TG_GPU_EVT_PROVIDER_DOWN','Stopping = TRUE;\n    KeReleaseSpinLock']
positions = [suspend.rindex(x) if x == ordered[-1] else suspend.index(x) for x in ordered]
assert sorted(positions) == positions
print(f'PASS {count} vote sites, both policy publishers and ordered suspend drain')

# The event spin lock can be taken beneath passive locks, never vice versa.
assert not re.search(r'SwFan(?:Cpu|Sensor|Pmic)Lock|WdfWaitLockAcquire|KeAcquireSpinLock', texts['gpu_event.h'])
irq = texts['emc_windows.h'].split('static VOID SwEmcIrqRun(')[1].split('static BOOLEAN SwEmcSynchronize')[0]
assert 'SwFanGpuEvt' not in irq
restart = texts['switchfan.c'].split('NTSTATUS SwFanEvtRestart(')[1].split('\n}')[0]
assert restart.index('Dev->GpuAbiTime,0') < restart.index('TG_GPU_EVT_PROVIDER_UP')
assert restart.index('Dev->EmcGpuAbiTime = 0') < restart.index('TG_GPU_EVT_PROVIDER_UP')
assert restart.index('Status = SwCpuPrepare(Device)') < restart.index('InterlockedExchange(&Dev->GpuEvt.CpuPrepareStatus,Status)') < restart.index('TG_GPU_EVT_PROVIDER_UP')
for callback in ('SwFanEvtPrepareHardware','SwFanEvtSelfManagedIoCleanup'):
    block = texts['switchfan.c'].split(' '+callback+'(')[1].split('\n}')[0]
    assert 'InterlockedExchange(&Dev->GpuEvt.CpuPrepareStatus,STATUS_DEVICE_NOT_READY)' in block
assert 'dev->GpuEvt.CpuPrepareStatus = STATUS_DEVICE_NOT_READY;' in texts['switchfan.c']
assert 'idle.Enabled = WdfFalse' in texts['switchfan.c'] and 'IdleDoNotAllowUserControl' in texts['switchfan.c']
assert 'SwFanGpuInstanceEpoch()' in texts['switchfan.c'] and 'ExUuidCreate' in texts['switchfan.c']
assert re.search(r'SwFanCpuUnlock\(Dev\);[^}]*oldKhz != newKhz[^;]*TG_GPU_EVT_RESYNC',texts['emc_windows.h'],re.S)
print('PASS leaf lock, S0 policy, prepare status publication/reset, instance epoch, ABI reset before UP and changed EMC rate publication')

assert 'SwFanGpuEvtSignal(' not in texts['emc_windows.h']
assert 'SwFanGpuEvtSignal(' not in policy
thermal = texts['gpu_event.h'].split('static BOOLEAN SwFanGpuEvtTemperature(')[1].split('\n}')[0]
assert 'SwFanGpuEvtSignal(' not in thermal and 'return notify;' in thermal
