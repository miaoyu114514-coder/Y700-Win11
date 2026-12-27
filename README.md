# Lenovo Legion Y700 Gen 4 · Windows 11 ARM64

联想拯救者 Y700 四代 **TB322FU / elden / SM8750** 的 Windows 驱动和 AuxiliaryOS UEFI 启动适配。当前快照使用 DP 版 AuxiliaryOS、Adreno 830 32.0.141.401 和 1904 × 3040 内屏。

**AuxiliaryOS 上游项目** · [BigfootACA/AuxiliaryOS](https://github.com/BigfootACA/AuxiliaryOS)。本仓库提供适用于 Y700 四代的启动器、设备树和 Windows 驱动。

**[2026-12-27 驱动下载](https://github.com/miaoyu114514-coder/Y700-Win11/releases/tag/drivers-20261227)** · [启动包、基础依赖和旧版驱动](https://github.com/miaoyu114514-coder/Y700-Win11/releases/tag/auxos-dp-20261226) · [SHA-256 校验值](SHA256SUMS.txt) · [启动文件与构建](uefi/README.md) · [源码构建说明](BUILD.md)

> [!WARNING]
> 开发快照，系统睡眠仍可能黑屏或无法唤醒。短按侧键仅切换背光，触摸可能仍然生效。请保留独立的启动与离线恢复路径。包内含测试签名驱动，勿直接批量安装所有 INF 或导入全部证书。

## 12 月 27 日驱动更新

[**下载 Drivers 主包**](https://github.com/miaoyu114514-coder/Y700-Win11/releases/download/drivers-20261227/Y700-Gen4-Drivers.zip) 可获得下表中的适配驱动。已更新电池和 USB 处理、侧键关屏保护、蓝牙收包逻辑及音频工具校验清单。蓝牙 0.1.0.4 仅通过离线模拟，原 0.1.0.3 仍可从[上一版](https://github.com/miaoyu114514-coder/Y700-Win11/releases/download/auxos-dp-20261226/Y700-Gen4-Drivers.zip)获取。

以下附件用于独立实验。日常音量和背光切换无需安装 Y7Pon。**两个 Y7Pon 版本互斥，W1 蓝牙总线与主包的 ROOT 蓝牙驱动也互斥。**

| 单独下载 | 适用范围 |
| --- | --- |
| [Pon-W1C-0104](https://github.com/miaoyu114514-coder/Y700-Win11/releases/download/drivers-20261227/Y700-Gen4-Pon-W1C-0104.zip) | 0.1.0.4，开发机已完成[亮屏共享中断验证](wake/install-power/Shared.md) |
| [Pon-W2-0201-Lab](https://github.com/miaoyu114514-coder/Y700-Win11/releases/download/drivers-20261227/Y700-Gen4-Pon-W2-0201-Lab.zip) | 0.2.0.1，[S0 电源键实验](wake/W2.md)，尚未确认完整睡眠唤醒 |
| [Bluetooth-W1-Lab](https://github.com/miaoyu114514-coder/Y700-Win11/releases/download/drivers-20261227/Y700-Gen4-Bluetooth-W1-Lab.zip) | UART14 总线与 BthMini 子设备，需要匹配的 ACPI 节点 |
| [Display-r5A-Lab](https://github.com/miaoyu114514-coder/Y700-Win11/releases/download/drivers-20261227/Y700-Gen4-Display-r5A-Lab.zip) | [r5A 双目录运行文件与监听服务 v2](display_dsi/r5a/README.md)，不含自动安装程序 |

## 启动和基础依赖

以下四个包沿用 12 月 26 日版。本次未更换 DP 启动包。

| Release 文件 | 内容 |
| --- | --- |
| [AuxOS-UEFI-DP](https://github.com/miaoyu114514-coder/Y700-Win11/releases/download/auxos-dp-20261226/Y700-Gen4-AuxOS-UEFI-DP.zip) | 两个 UEFI 启动器、AuxiliaryOS.efi、设备树、两份内存盘和 UniXNU 菜单示例 |
| [SM8750-Base](https://github.com/miaoyu114514-coder/Y700-Win11/releases/download/auxos-dp-20261226/Y700-Gen4-SM8750-Base.zip) | 39 个基础 INF 及依赖，供逐项比对。部分包与 Y700 适配版本冲突 |
| [Adreno830-401](https://github.com/miaoyu114514-coder/Y700-Win11/releases/download/auxos-dp-20261226/Y700-Gen4-Adreno830-401.zip) | QCDX .401 与 Y700 显示扩展 1.0.8750.20 |
| [Firmware](https://github.com/miaoyu114514-coder/Y700-Win11/releases/download/auxos-dp-20261226/Y700-Gen4-Firmware.zip) | 触控、蓝牙、WLAN、ADSP 固件 |

GitHub 的 **Source code** 下载只包含代码和配置。预编译文件位于 Release 附件中。每个包都附有独立的 `SHA256SUMS.txt`。

## 适配版本

| 组件 | 快照版本 | 实现与注意事项 |
| --- | --- | --- |
| [触控](out/y700-touch-auxos) | 0.2.0.2 | Novatek NT36536，依赖 3K CSOT 固件 |
| [电池](out/y700-batt-auxos) | 1.0.0.17 | 依赖 ADSP 与 GLINK，含 USB 主机、PTN3222 和 PHY 处理 |
| [背光](display_dsi/r3/bright) | 1.0.0.3 | AW99706A，使用 r3 版驱动 |
| [侧键](keys) | 0.1.0.3 | 关屏防误触，配合背光 1.0.0.3 |
| [蓝牙](bt) | 0.1.0.4 | [ROOT 串口收包修复](wake/RootRx.md)，固件见 Firmware 包 |
| [双声道扬声器](audio/auxos) | 0.1.4.1 | 保留启动保护与分阶段验证 |
| [TrEE](adsp/tree8/snapshot) | 5392.42.0.8 | 诊断版，含 PAS 跟踪 |
| [PIL Guard](adsp) | 5392.9000.0.7 | 依赖对应版本的 Qualcomm PIL 文件 |
| Wi-Fi / SoC Partition | 685.13804.40.8754 / 5401.915.0.2 | 使用 Drivers 包里配套的 WLAN 和 SoC Partition |
| [内屏唤醒配置](display_dsi/r4) | r4 | 仅用于已有 r3 的显示配置，仍有睡眠黑屏记录 |

基础包中原版 TrEE、PIL、SoC Partition 与上表存在重叠。请先核实设备当前绑定，避免降级。原版 `qcpmicgpio8750` 在此平台有蓝屏记录。GPU、音频、背光与电源存在依赖关系，设备管理器显示正常也不能证明唤醒后屏幕有图像。

## 项目范围

本仓库保留当前适配源码、前期驱动试验、测试和必要的构建输入。上表链接指向当前路径。模块目录中的记录描述各自开发阶段，部分引用的本机日志、旧包和硬件采集结果未随仓库公开。此版本没有 Windows 系统镜像、完整 ESP、刷写包或任何开发者私钥。

本项目自有代码沿用 [BSD-2-Clause-Patent](LICENSE)，各文件和上游组件保留原许可，见 [NOTICE](NOTICE.md)。Release 中的第三方固件与预编译驱动按其各自条款分发。
