# Switch Lite fan, CPU and memory control

## SwitchFan 1.0.0.39 and SwitchPowerTray

In Switch Power, select **锁定当前档位最高频率** under **Power Mode** to request the profile limits. Select it again for dynamic scaling. The driver clears the lock on reset.

| Tray | Login behavior |
| --- | --- |
| Earlier tray | Restores the profile with the lock off. |
| [Current source](../../docs/hdh001/dvfs-tray.md#login-restore-and-switchfan-recovery-on-lite) | Reapplies a saved lock after checking the profile and sensor state. |

### Profile limits

| Profile | CPU ceiling (MHz) | GPU ceiling (MHz) |
| --- | ---: | ---: |
| Console, Perf_All | 1963.5 | 844.8 |
| Handheld | 1581 | 537.6 |
| OC_CPU | 2397 | 844.8 |
| OC_GPU | 1963.5 | 1228.8 |
| OC_All, Perf_OC_All | 2397 | 1228.8 |

The DFLL governor keeps receiving real utilization. While pinned it requests the resolved CPU cap. The existing HighOPT bridge raises the GPU policy floor to its capped maximum. Silicon, rail and thermal limits still apply. EMC keeps its independent governor. A menu cap describes policy, and the existing live counters report achieved clocks.

At 75 °C the driver releases both overrides before the display driver's thermal throttle uses its normal minimum. A new valid sample at 70 °C or lower allows resumption. A blanked display, a lost sensor or a suspended bridge pauses the policy. A latched DFLL failure selects the existing recovery profile and clears the request.

The v2 status layout stays unchanged. New flag bits report support, request and active policy. The write-only buffered IOCTL accepts the expected mode, target mode and enable bit. All frequencies come from the driver's seven existing profiles. An older driver leaves the new menu item disabled.

## SwitchFan 1.0.0.38 on Switch Lite

On December 4, 2026, Windows bound `oem29.inf` and the fan controller
started with Code 0 on boot `158238`. The owner retained 1.0.0.38.
The loaded SYS, DriverStore copy and System32 copy
matched SHA-256 `12395373b694b984d6fdd48a8e6768132e583ed7fb6cdc2f86005a402a772763`.
The read-only EMC query returned flags `0x36F` and a valid 1600 MHz reading.
The registry diagnostic `RamActualKhz` also recorded 2500000 (2500 MHz).
Pacecar's snapshot read 1600 MHz with `ramSampleAgeMs = 0`. [Desktop measurements](../../docs/hdh001/dvfs-tray.md#pacecar-on-boot-158238)

`IOCTL_SWFAN_GET_EMC_STATUS` reports `SampleAgeMs = 0` for a valid
event-driven EMC rate so older HUDs can display RAM during steady clocks.
Explicit `EmcPollMs` polling reports the time since the last clock readback.
An invalid cache clears the runtime rate and its validity flags. The driver
keeps the hardware timestamp and the existing on-demand refresh cadence.
The steady-state one-shot timer stays disarmed. The change adds no polling.

The driver provides GPU Pattern C notifications and drains outstanding work on shutdown. Thermal sampling remains active.

| Function | Current behavior |
|---|---|
| CPU/GPU modes | Seven captured Noble profiles; real DFLL/GPCCLK readbacks, thermal bounds and failed-transition handling |
| RAM | ACTMON demand and CPU/display floors select among the trained 204/1331.2/1600/2500 MHz points. The EMC IOCTL reports age 0 ms while the event-driven rate is valid. |
| Fan | Independent Console / Handheld / Cool; first-use default Handheld; app restores last confirmed selection |
| Thermal input | Maximum TMP451 SoC/board temperature; continuous smoothing; retained CPU cooling floor and full PWM on sensor loss / raw80°C emergency |
| Persistence | Power and fan selections are independently saved after confirmation; normal reboot/logon restores them |

## Earlier hardware results

**SwitchFan 1.0.0.37** loaded with Code 0 on Stage 1 v2 boot `156489`. The reported EMC target and actual rate matched at 2500 MHz around the capture and 1600 MHz at handoff. Handheld mode was active, with no reported EMC or ACTMON errors. The owner later observed that Pacecar's RAM readout could go stale at steady clocks. Stage 2A ended before the paired GPU WAIT and idle-poll measurements. [Stage 1 hardware identity](../../docs/hdh001/README.md#stage-1-v2-platform-drivers)

The November 15 owner test used Fan33/Core7/Battery14.
Fan33 adds Noble ACTMON watermark interrupts and the actual Lite CPU→EMC
bandwidth-floor table. Native readiness confirmed handled IRQs, completed EMC
transitions and zero EMC/ACTMON/QoS errors. Workload duration and exhaustive
frequency coverage were not reported; no such stress acceptance is claimed.
[Current profiles, tool behavior and acceptance table](../../docs/hdh001/dvfs-tray.md).

The new curve data is from the same-machine Noble DT, with Linux continuous
thermal-governor math adapted under its original GPL notices. Linux's skin
estimator is not ported; Windows temperature input and protection floors differ.
PWM is not measured fan RPM. Existing version13 evidence below is historical.

## Historical version13 evidence

Historical version **1.0.0.13** lowers the Lite runtime CPU target to **1497600 kHz**
(**1497.6 MHz**), as requested by the owner. `CpuRequestedKhz` reports
that target; the new `CpuHandoffKhz` retains the firmware's original 1996800-kHz
request. The firmware handoff format and RAM settings are unchanged. The driver
keeps the previously verified 1120-mV CPU rail setting, the fan curve below,
and the existing stock-clock restoration and thermal hysteresis. Host tests
cover the new target, rail/clock ordering, thermal fallback and screen-off
behavior.

After the 2026-11-12 17:48 PST restart (2026-11-13 01:48 UTC), the physical
Lite selected `oem91.inf`, runtime `DriverVersion=13`, and `switchfan.sys`
SHA-256 `d91005928482b97a99e4f950e55b6822203e9735d313bd0464823d96935f69ed`.
Both `CpuRequestedKhz` and the PLL readback `CpuActualKhz` were **1497600**;
`CpuLastError=0`, `CpuMv=1120`, and `CpuHandoffKhz=1996800`. At 37 C the
fan requested 76/236 PWM. Display state was on with brightness/backlight duty
100. RAM requests, the other fan settings and `powercfg` settings matched
the saved baseline. These are controller readbacks, not a physical RPM or
display-image measurement.

Previous verified version: **1.0.0.12**. On 2026-11-12, SSH confirmed the physical Lite
selected `oem86.inf`, runtime `DriverVersion=12`, and `switchfan.sys` SHA-256
`6a1c51a93ef0521482cff45bdb74442dd4aa22711f525adbede603dfc8e896ca`.

| SoC temperature | Requested PWM |
| --- | --- |
| 35 C | 32% (76/236) |
| 38 C | 50% (118/236) |
| 40 C | 75% (177/236) |
| 43 C | 90% (212/236) |
| 45 C and above | 100% (236/236) |

At 33–34 C the previous duty is retained, capped at 76/236; at 32 C or below
the thermal curve requests zero. The existing CPU-overclock cooling floor can
keep the fan on below those thresholds. Failed sensor readings retain fail-safe
cooling. These are PWM requests; fan RPM has not been measured.

On that earlier build, `CpuOverclockEnabled=1` was restored on the device and
the driver read back **1996800 kHz** after its device restart. Thermal throttling,
the screen-off clock restoration policy and system sleep settings were retained.
Host controls covering actual fan callbacks and T214 clock ordering pass; a
physical temperature sweep across every threshold has not been performed.

The optional GPU PMIC bridge is maintained only in
[mesa-switch-woa](https://github.com/ruje0504-2/mesa-switch-woa/tree/tgd3d-vulkan/tegra-x1-wddm/integration/switch-lite/windows/SwitchFan).
The local `src/t214/gpu_pmic.h` adds event delivery around the shared implementation.
Use `mesa-switch-woa/tegra-x1-wddm` as the include root for GPU-enabled builds
and host tests. The 1.0.0.37 and 1.0.0.38 cross-builds and host tests used the Pattern C
headers from paired revision `b1560299665f21cc030f2d9a96ef441d8462d659`.
