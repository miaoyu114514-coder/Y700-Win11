# 来源及许可

本仓库中项目自有的 Y700 适配代码沿用 [BSD-2-Clause-Patent](LICENSE)。每个文件的原始版权声明和 SPDX 标记优先。第三方源码、配置、固件和驱动保留各自的权利与许可。

- 触控和背光的来源与署名见 [drivers/NOTICE.txt](drivers/NOTICE.txt)，包括 UniXNU、NativeGeniSpi、macOS-DroidVM 和 piano-thp 相关工作。
- 音频与电源代码见 [audio/LICENSE](audio/LICENSE)、[音频引用](audio/vendor/UPSTREAM)、[Wi-Fi 引用](audio/vendor/UPSTREAM-Wifi)、[Microsoft 许可](audio/vendor/LICENSE-Microsoft) 和 [电池引用](battery/vendor/UPSTREAM)。
- 显示示例以 [Microsoft Windows driver samples](https://github.com/microsoft/Windows-driver-samples) 为基础，保留 Microsoft 版权声明。早期图形实验参考 [WOA-Driver-Piano](https://github.com/xiaomi-pad-8-pro-development/WOA-Driver-Piano) 与 Mesa。
- AuxiliaryOS 的上游项目是 [BigfootACA/AuxiliaryOS](https://github.com/BigfootACA/AuxiliaryOS)。Y700 启动适配使用 Piano DP 映像、[Project Mu](https://github.com/microsoft/mu_basecore) 的头文件及 UniXNU 菜单环境。`uefi/` 包含 Y700 的入口代码、板级设备树和自动启动配置。内核使用 `AuxiliaryOS-piano-win26200-28000-dp-altmode.img` 对应的本地 DP 适配版。
- 平台及图形文件来自项目采用的 `Piano-28000-Base-Repair-20261210`、`Piano-CSOT-P81-Adreno830-401-Daily-20261211`、Y700 显示扩展及本机固件。保留各自包中的权利声明、VulkanRT 许可和内存盘许可文件。

项目的开源许可不扩展至 Release 中的第三方二进制。该项目为独立适配工作，与相关设备、芯片和操作系统厂商无隶属关系。
