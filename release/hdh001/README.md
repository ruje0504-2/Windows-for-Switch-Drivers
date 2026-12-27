# Switch Power for Switch Lite · ARM64

本包适用于 Nintendo Switch Lite HDH-001 的 Windows ARM64 环境，包含 SwitchPowerTray 和配套的 SwitchFan 1.0.0.39。驱动采用项目测试签名，需要与目标系统已有的信任配置匹配。此包仅包含这两个组件。

**[下载 ARM64 压缩包](SwitchPowerTray-SwitchFan-1.0.0.39-arm64.zip)** · [SHA-256](SHA256SUMS)

## 锁定当前档位最高频率

右键单击 Switch Power 托盘图标，先在 **Power Mode** 选择档位，再勾选其下方的 **锁定当前档位最高频率**。CPU 和 GPU 将请求该档位各自的上限。切换档位时上限随之变化，再次点击即可恢复动态调频。重启保留电源档位和风扇设置，锁频开关恢复关闭。

温度达到 75°C 时驱动暂停锁频，降到 70°C 及以下且其他条件正常后才允许恢复。息屏时也会暂停。内存仍由原有策略独立调频。菜单显示的是策略上限，实际频率还受硬件和温控限制。

## 验证范围

掌机重启后识别出 SwitchFan 1.0.0.39，设备状态为 Code 0，托盘程序已自动启动，驱动报告支持新开关。读回时处于 Handheld 档，锁频关闭，CPU 上限 1581 MHz，GPU 上限 537.6 MHz。本次未实测开启锁频、持续负载和热保护动作。

公开包中的托盘程序和 INF 与掌机安装版本一致。为移除两条本地编译路径，公开版 SYS 从同一提交重新构建并签名，同时重新生成并签署了 CAT。公开版 SYS 和 CAT 的哈希因而与掌机原安装包不同。公开版未在掌机上重新安装。

## Source and build inputs

- [SwitchPowerTray](https://github.com/ruje0504-2/Windows-for-Switch-Drivers/tree/2488258a7b785f87ab59a56f0f2520e084f47521/app/SwitchPowerTray) and [SwitchFan](https://github.com/ruje0504-2/Windows-for-Switch-Drivers/tree/2488258a7b785f87ab59a56f0f2520e084f47521/drivers/SwitchFan) come from commit 2488258a7b785f87ab59a56f0f2520e084f47521.
- The ARM64 SwitchFan build uses KMDF 1.15 and SWITCH_LITE_GPU=1. The matching [Mesa WOA integration headers](https://github.com/ruje0504-2/mesa-switch-woa/tree/6d35815e6445d70d760393ad2701aa7cf5fbbc4f/tegra-x1-wddm/integration/switch-lite/windows/SwitchFan/src/t214) are available with their [WDDM include root](https://github.com/ruje0504-2/mesa-switch-woa/tree/6d35815e6445d70d760393ad2701aa7cf5fbbc4f/tegra-x1-wddm).
- The [tray artwork notice](https://github.com/ruje0504-2/Windows-for-Switch-Drivers/tree/2488258a7b785f87ab59a56f0f2520e084f47521/app/SwitchPowerTray/assets/README.md) and individual source license notices apply. The repository license is included.

## Component SHA-256

    e0f6a3c5ddef0a3f62022488f433a4e901e219cbe818f87d7da209cec65f089a  SwitchPowerTray.exe
    9b123420884c01ec392c93cde670dafc74cf6f2f26f6ba97c986cb439c442d98  driver/switchfan.inf
    e0f2f44782aa77f7d8d8bd230b8be0a89f4d194ab5948b0f426dfa5902de7c64  driver/switchfan.sys
    e48c3fdc310109c0181f3be4deb5cd2164f857ecd3da94dbaf351c28d6e6541e  driver/switchfan.cat
