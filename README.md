# Windows ARM64 drivers for Nintendo Switch Lite

Windows 11 ARM64 board drivers for **Nintendo Switch Lite** (HDH-001, Tegra T214).

[Setup](docs/hdh001/README.md) · [WinX firmware](https://github.com/ruje0504-2/winx) · [Mesa graphics](https://github.com/ruje0504-2/mesa-switch-woa)

## Drivers on hardware

Versions come from the Lite INF files. The last column summarizes hardware reports across builds.

| Driver | Source version | Switch Lite status |
| --- | --- | --- |
| [SwitchSio](drivers/SwitchSensor/README.md) | 0.2.9.0 | A/B/X/Y → Enter, Backspace, Esc, Alt+Tab. Capture toggles desktop controls. Earlier baseline 0.2.8.1. |
| [SwitchFan](drivers/SwitchFan/README.md) | 1.0.0.39 | CPU/GPU clock limits available. Sustained locking still needs testing. |
| [microSD](drivers/Tegra210Sdhc/README.md#switch-lite-runtime-baseline) | 0.5.1.12 | SDR104 boot and readback passed. The owner reports crash dumps stall at 0% with nvtsdhc but work with Microsoft’s driver. |
| [Wi-Fi](drivers/SwitchWifi/README.md) | 0.5.9.0 | 5 GHz 802.11ac tested. Long-term reconnect behavior remains open. |
| [Bluetooth](drivers/SwitchBluetooth) | 1.0.0.19 | Working in owner tests. Repeated sleep and wake remain untested. |
| [Touch](drivers/SwitchLiteTouch/README.md) | 1.0.2.0 | FTM4 and the virtual HID device started successfully. |
| [I²C](drivers/Tegra210I2c/README.md) | 1.0.0.12 | All three controllers started. I²C1 and I²C5 recorded timeouts. |
| [GPIO](drivers/Tegra210Gpio) | 1.0.0.5 | Earlier hardware inventory recorded 1.0.0.4. |
| [Audio](drivers/SwitchAudio/README.md) | 1.0.0.12 | Speaker output confirmed. Headphones still need testing. |
| [Battery](drivers/SwitchBattery/README.md) | 1.0.0.16 | Gauge and charger initialized. A full recharge cycle remains open. |
| [RTC](drivers/SwitchRtc) | 1.0.0.4 | Clock restoration tested on 1.0.0.3. |
| [Power button](drivers/SwitchPowerButton) | 1.0.0.8 | Earlier S0 wake test used 1.0.0.4. |
| [USB-C host](drivers/TegraXusb/README.md) | 0.1.0.0 | Package staged. Hardware test pending. |

<a id="switchpowertray-and-switchfan-10039"></a>

| Desktop tool | Revision | Function |
| --- | --- | --- |
| [SwitchPowerTray](docs/hdh001/dvfs-tray.md#login-restore-and-switchfan-recovery-on-lite) | `500b504` | Restores saved clock locks at login and offers manual recovery to Handheld. Thermal limits still apply. |
| [Pacecar](https://github.com/ruje0504-2/pacecar/blob/main/README.switch.md) | `7713c58` | Shows game FPS or desktop compositor activity, clocks and net battery power. |

[Board test results](docs/hdh001/README.md#wave2a-on-boot-158238) · [Owner-selected drivers](docs/hdh001/owner-baseline-20261204.json) · [Power and desktop tools](docs/hdh001/dvfs-tray.md)

SC7 work is paused on [sc7-test](https://github.com/ruje0504-2/Windows-for-Switch-Drivers/tree/sc7-test). S4 is unsupported.

## Building and installing

- Start with the [HDH-001 build and install guide](docs/hdh001/README.md) for the ARM64 toolchain, test signing and device packages.
- Build the Windows SD miniport and WinX BL33 with the same card-specific header. The default exposes only `WINARM`. Add `--expose-fat32` to mount FAT32 as well. [SD miniport build](drivers/Tegra210Sdhc/README.md#restricted-winarm-writes-on-hdh-001)
- For Wi-Fi installation, required board firmware and driver diagnostics, see the [SwitchWifi guide](drivers/SwitchWifi/README.md).

## Upstream

Shared driver implementations, SwitchCenter and SwitchPatcher come from [hayato41200/Windows-for-Switch-Drivers](https://github.com/hayato41200/Windows-for-Switch-Drivers). The upstream project documents the original T210/Erista packages and credits Claude for assistance with its repository and README. Some register sequences follow Hekate and Linux. See the [GPL-2.0 license](LICENSE) and individual source notices.
