# Windows ARM64 drivers for Nintendo Switch Lite

This repository contains the Windows 11 ARM64 board drivers for **Nintendo Switch Lite (HDH-001, Tegra T214)**. They use the ACPI devices exposed by WinX. The `switchfan` driver also supplies the clocks used by the companion Mesa NVDEC driver. The tested system runs Windows 11 23H2 (22631.2861). [WinX firmware](https://github.com/ruje0504-2/winx) · [Mesa graphics and video](https://github.com/ruje0504-2/mesa-switch-woa)

## Drivers on hardware

Stage 1 v2 on December 4 deferred all nine device rebinds until one controlled cold boot (`156489`). The seven updated packages and the GPU and SD controls accounted for 11/11 started instances with Code 0. After the Stage 2 GPU rollback, boot `156847` had the same seven loaded SYS hashes and 11/11 Code 0. Other rows identify the version and workload used for their hardware checks. [Full SYS hashes and source revisions](docs/hdh001/README.md#stage-1-v2-platform-drivers)

| Driver | Result on Switch Lite |
| --- | --- |
| `nvtsdhc` **0.5.1.11** | Selected SD boot and runtime baseline. The Lite booted from the card with SD Code 0 before and after a manual restart. One controlled `0xE2` with the GPU at Code 43 produced no Minidump. Crash-dump capture remains open. [Storage evidence](drivers/Tegra210Sdhc/README.md#switch-lite-runtime-baseline) |
| `SwitchWifi` **0.5.9.0** | Reports the IEEE reason code in peer deauthentication and disassociation frame bodies and adjusts associated scanning. The 5 GHz 802.11ac link negotiated 585/585 Mb/s RX/TX at 98% signal. `maint_unsupported=0`, Code 0 and zero WLAN 8003 events across both report windows. SYS `ebd0edd510a8`. [Wi-Fi diagnostics](drivers/SwitchWifi/README.md) |
| `switchbt` 1.0.0.19 | The owner confirmed Bluetooth working after the combined SD 0.5.0.3 update. The driver retains strict firmware checks, bounded reset recovery and UART-D host preparation. Repeated startup and sleep/wake remain separate tests. |
| GPIO 1.0.0.4 | Installed package from the November board inventory. |
| `Tegra210I2c` **1.0.0.11** | SpbCx requests run at PASSIVE_LEVEL with a worker and high-resolution waits. All three instances started with Code 0 on the Stage 1 v2 cold boot after zero device hot restarts. SYS `7e839838e442`. [Controller diagnostics](drivers/Tegra210I2c/README.md) |
| `SwitchLiteTouch` **1.0.2.0** | Restores FTM4 scanning after a controller reset and drains touch events in batches on the interrupt path. Code 0, probe and VHF start succeeded, zero reported errors. SYS `77a0d75ac3bf`. [Touch diagnostics](drivers/SwitchLiteTouch/README.md) |
| `SwitchSio` **0.2.6.0** | Event-driven UART-C receive throttling. In 5 s ETW captures, SIO ISR rate fell from 3,261.0 to 1,574.6/s (−51.7%) and the Core 0 total (PDH) fell from 3,650.7 to 2,019.7/s (−44.7%). `RxLostBatches=0`, Code 0. SYS `b0f3a9738b22`. [Receive timing and controls](drivers/SwitchSensor/README.md) |
| `SwitchAudio` **1.0.0.12** | The ARM64 build uses kernel stack cookies (`/GS`) and the WDK cookie initializer. Code 0 with successful WaveRT, topology, connection and codec-read status. SYS `ca9b33520548`. [Audio build and diagnostics](drivers/SwitchAudio/README.md) |
| `switchrtc` 1.0.0.3 | Installed package reverified after the SD update. Earlier RTC/time restoration passed; this version inventory is not a new long-term clock-retention test. |
| `SwitchFan` **1.0.0.37** | Event-driven EMC leaves the steady-state timer disarmed when idle. The driver provides the GPU Pattern C notification channel and drains work on shutdown. Code 0, SYS `2e5b9e0087d7`. The owner observed a stale steady-state RAM frequency display in Pacecar. [Fan diagnostics and follow-up](drivers/SwitchFan/README.md) |
| Companion display and Vulkan drivers | Fixed 90° row-scan landscape passed on the panel. On the earlier fixed-landscape build, native Win32 `vkcube` ran on GM20B for 300.289 seconds and exited normally. Four-direction switching remains open. [Display baseline](https://github.com/ruje0504-2/mesa-switch-woa/blob/1cf6db16e13c34de39658641b68cdf71cabc292d/tegra-x1-wddm/docs/ROW_SCAN_BASELINE_20261116.md) · [Vulkan run](https://github.com/ruje0504-2/mesa-switch-woa/blob/1cf6db16e13c34de39658641b68cdf71cabc292d/tegra-x1-wddm/docs/VKCUBE_ACCEPTANCE_20261116.md) |
| Companion video and game support | D3D11VA/NVDEC passed paced six-frame H.264 window tests at 720p and 1080p. Sustained playback remains open. ARM64 DXVK v3.1.1 game rendering, input and normal exit on native NVK are under evaluation. [720p run](https://github.com/ruje0504-2/mesa-switch-woa/blob/1cf6db16e13c34de39658641b68cdf71cabc292d/tegra-x1-wddm/docs/NVDEC_720_COMPOSITOR_OPEN_20261117.json) · [1080p run](https://github.com/ruje0504-2/mesa-switch-woa/blob/1cf6db16e13c34de39658641b68cdf71cabc292d/tegra-x1-wddm/docs/NVDEC_1080_D3D11VA_20261117.json) |
| `switchpwrbtn` **1.0.0.7** | Current polling implementation with validated VDD_CORE vote handling. Earlier owner-confirmed S0 screen-off/wake applies to1.0.0.4; no new SC7/S4 acceptance. [Source](drivers/SwitchPowerButton) |
| `SwitchBattery` **1.0.0.16** | Rate-limits HUD gauge retries and preserves USB-C host power protection. Code 0 at 89% charge on external power. Gauge, charger, class initialization and charging-policy status were all zero. SYS `6f1ce9e12c43`. [Battery diagnostics](drivers/SwitchBattery/README.md) |

The earlier fan power tests verified ACTMON interrupts and EMC transitions at the trained 204, 1331.2, 1600 and 2500 MHz points. The separate 1080p NVDEC run recorded the clock provider with SYS prefix `0453418e`. [Power tests](docs/hdh001/dvfs-tray.md) · [NVDEC provider identity](https://github.com/ruje0504-2/mesa-switch-woa/blob/1cf6db16e13c34de39658641b68cdf71cabc292d/tegra-x1-wddm/docs/NVDEC_INTEGRATION_20261116.json) · [Hardware readback](https://github.com/ruje0504-2/mesa-switch-woa/blob/1cf6db16e13c34de39658641b68cdf71cabc292d/tegra-x1-wddm/docs/NVDEC_1080_D3D11VA_20261117.json)

Switch Power and Pacecar start in the desktop session. Power and fan selections are saved independently. Pacecar shows net battery power and uses a 50% transparent background. Switch Power uses the original Switchroot Joy-Con icon. The desktop command `打开硬件工具.cmd` reopens both tools. [Desktop tools and power tests](docs/hdh001/dvfs-tray.md)

The USB-C host package is on the Windows 23H2 card and awaits hardware testing. [USB-C host](drivers/TegraXusb/README.md)

Battery, RTC and power-lifecycle results are tracked in the [porting notes](https://github.com/ruje0504-2/winx/blob/hdh001-hekate-sd/docs/hdh001-home/PORTING.md).

SC7 development is paused; its experimental sleep/wake code is preserved on [`sc7-test`](https://github.com/ruje0504-2/Windows-for-Switch-Drivers/tree/sc7-test). The default branch excludes its PEP, wake-interrupt and input-idle experiments. S4 remains removed.

## Building and installing

- Start with the [HDH-001 build and install guide](docs/hdh001/README.md) for the ARM64 toolchain, test signing and device packages.
- Use the same card-specific header for both the Windows SD miniport and WinX BL33. The default exposes only `WINARM`. The `--expose-fat32` profile also mounts FAT32 and is currently selected by the owner. The latest comparison did not establish a clear performance difference; neither a confirmed regression cause nor a performance fix is claimed. [SD miniport build](drivers/Tegra210Sdhc/README.md#restricted-winarm-writes-on-hdh-001)
- For Wi-Fi installation, required board firmware and driver diagnostics, see the [SwitchWifi guide](drivers/SwitchWifi/README.md).

## Upstream

Shared driver implementations, SwitchCenter and SwitchPatcher come from [hayato41200/Windows-for-Switch-Drivers](https://github.com/hayato41200/Windows-for-Switch-Drivers). The upstream project documents the original T210/Erista packages and credits Claude for assistance with its repository and README. Some register sequences follow Hekate and Linux. See the [GPL-2.0 license](LICENSE) and individual source notices.
