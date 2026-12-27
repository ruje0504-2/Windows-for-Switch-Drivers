# Windows ARM64 drivers for Nintendo Switch Lite

This repository contains the Windows 11 ARM64 board drivers for **Nintendo Switch Lite (HDH-001, Tegra T214)**. They use the ACPI devices exposed by WinX. The `switchfan` driver also supplies the clocks used by the companion Mesa NVDEC driver. The tested system runs Windows 11 23H2 (22631.2861). [WinX firmware](https://github.com/ruje0504-2/winx) · [Mesa graphics and video](https://github.com/ruje0504-2/mesa-switch-woa)

## SwitchPowerTray and SwitchFan 1.0.0.39

[Download the ARM64 pair](release/hdh001/SwitchPowerTray-SwitchFan-1.0.0.39-arm64.zip) · [使用说明与校验值](release/hdh001/README.md) · [Power profiles](drivers/SwitchFan/README.md)

In Switch Power, select **锁定当前档位最高频率** below **Power Mode** to request the current profile's CPU and GPU ceilings. Changing profiles updates both limits. The option defaults to off after each reboot. Screen-off and temperature protection take priority.

On the December 27 restart, Windows reported Code 0 for SwitchFan 1.0.0.39. The updated tray started at login and the driver advertised the new control. The lock remained off. The download uses a separately signed rebuild from the same source with repository-relative build paths. The public package and sustained lock behavior have not been tested on hardware.

## Drivers on hardware

The owner subsequently confirmed acceptance of SIO 0.2.8.1 and I²C 1.0.0.12 and requested permanent baseline promotion without the remaining test suites. Final owner-restart boot `159477` retained all 11 monitored instances at Code 0 and the permanent GPU grant. The I²C timeout observation on `159040` is retained below. [Exact owner decision and identities](docs/hdh001/owner-baseline-20261204.json)

On December 4, 2026, Switch Lite boot `158238` passed with 11/11 monitored instances at Code 0. The owner retained the SD driver, fan driver and Pacecar builds listed below. The event window recorded zero bugchecks (including `0x116`, `0x133` and `0x7E`) and zero WLAN 8003 events. I²C5 timeouts, errors and NACKs were all zero. The earlier Stage 1 v2 packages were verified on boots `156489` and `156847`. [Wave2A identities](docs/hdh001/README.md#wave2a-on-boot-158238) · [Stage 1 v2 hardware results](docs/hdh001/README.md#stage-1-v2-platform-drivers)

| Driver | Result on Switch Lite |
| --- | --- |
| `nvtsdhc` Lite **0.5.1.12** | SD boot and runtime baseline, `oem30.inf`, SYS `0b2103caacf9`. SDR104 at 199.68 MHz completed 71,796 ADMA requests / 3,229,223 blocks with zero ADMA errors. The v2 deployment verifier and 128 MiB unbuffered write, flush and readback passed. The owner accepted this runtime baseline and waived further dump testing for this closeout; crash-dump capture remains unverified. [Storage evidence](drivers/Tegra210Sdhc/README.md#switch-lite-runtime-baseline) |
| `SwitchWifi` **0.5.9.0** | Reports the IEEE reason code in peer deauthentication and disassociation frame bodies and adjusts associated scanning. The 5 GHz 802.11ac link negotiated 585/585 Mb/s RX/TX at 98% signal. `maint_unsupported=0`, Code 0 and zero WLAN 8003 events across both report windows. SYS `ebd0edd510a8`. [Wi-Fi diagnostics](drivers/SwitchWifi/README.md) |
| `switchbt` 1.0.0.19 | The owner confirmed Bluetooth working after the combined SD 0.5.0.3 update. The driver retains strict firmware checks, bounded reset recovery and UART-D host preparation. Repeated startup and sleep/wake remain separate tests. |
| GPIO 1.0.0.4 | Installed package from the November board inventory. |
| `Tegra210I2c` **1.0.0.12** | Owner-confirmed baseline; all three instances Code 0 on boot `159040`, diagnostic version 12, SYS `02371800aa33`. PASSIVE wait limits are 25/50 ms. I²C5 still recorded one `0x3C` timeout and I²C1 one `0x4C` timeout; no elimination claim. [Controller diagnostics](drivers/Tegra210I2c/README.md) |
| `SwitchLiteTouch` **1.0.2.0** | Restores FTM4 scanning after a controller reset and drains touch events in batches on the interrupt path. Code 0, probe and VHF start succeeded, zero reported errors. SYS `77a0d75ac3bf`. [Touch diagnostics](drivers/SwitchLiteTouch/README.md) |
| `SwitchSio` **0.2.8.1** | Owner-confirmed baseline; Code 0 on boot `159040`, SYS `fd25bfedf313`. Idle receive uses IRQ/PIO without high-resolution RX slices. Remaining steady-idle/War3 per-core IRQ and loss measurements were waived, so no new hardware performance claim. The earlier `0.2.8.0` War3 restart remains open. [Timing and evidence](drivers/SwitchSensor/README.md) |
| `SwitchAudio` **1.0.0.12** | The ARM64 build uses kernel stack cookies (`/GS`) and the WDK cookie initializer. Code 0 with successful WaveRT, topology, connection and codec-read status. SYS `ca9b33520548`. [Audio build and diagnostics](drivers/SwitchAudio/README.md) |
| `switchrtc` 1.0.0.3 | Installed package reverified after the SD update. Earlier RTC/time restoration passed; this version inventory is not a new long-term clock-retention test. |
| `SwitchFan` **1.0.0.38** | Code 0, `oem29.inf`, SYS `12395373b694`. The event-driven EMC query returned 1600 MHz with `Flags=0x36F` and `SampleAgeMs=0` at steady clocks. The one-shot timer stays disarmed. [Fan diagnostics](drivers/SwitchFan/README.md) |
| Pacecar.Switch.exe (ARM64, `c79fbf1b`) | EXE `7ac79f696ef3`. The snapshot returned `valid=0xFF`, including RAM at 1600 MHz, age 0 ms. Paired 5-second windows measured 2,246.71 interrupts/s with Pacecar running and 2,036.71/s with it closed (+210/s). Pacecar makes no `timeBeginPeriod` call. [Desktop measurements](docs/hdh001/dvfs-tray.md#pacecar-on-boot-158238) |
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
