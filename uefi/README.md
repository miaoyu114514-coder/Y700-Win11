# AuxiliaryOS DP 启动文件

本启动适配基于上游项目 [BigfootACA/AuxiliaryOS](https://github.com/BigfootACA/AuxiliaryOS)。Y700 四代的 UEFI 启动器、板级设备树和 Windows 自动启动配置见本目录。

目标环境是已能加载 ARM64 EFI 应用的 Y700 Gen 4。发布包里的 `EFI/AuxOS/` 对应 ESP 的同名目录。不要把任一 EFI 文件或 ZIP 写入 boot 分区。此包不提供分区工具、底层 UEFI 固件或 Windows 安装介质。

| 入口 | 行为 |
| --- | --- |
| `AuxLaunch.efi` | 加载 `ramdisk.cpio`，进入 AuxiliaryOS 菜单 |
| `AuxWin11.efi` | 加载 `ramdisk_win11.cpio`，调用 bootmgrd 请求 `windows:sda17` |

两个入口都读取同一目录的 `AuxiliaryOS.efi` 和 `y700_auxos.dtb`。前者是按原始 ARM64 映像加载的 DP 版本。两个应用负责放置文件、填入 initrd 地址并跳转。请先检查目标机的内存布局和分区标识。若 Windows 所在分区不对应 `sda17`，先使用菜单入口。公开的两份内存盘均已去除开发机 ADB 授权，原主机的调试连接不会随包授权。

[菜单样例](unixnu_win11menu.toml) 保留了原有多系统项目和 macOS 默认项。合并前备份现有配置，只选取与本机相符的条目。

```toml
[[entry]]
id = "windows"
title = "Win11"
type = "efi"
path = "/EFI/AuxOS/AuxWin11.efi"

[[entry]]
id = "auxos"
title = "AuxiliaryOS"
type = "efi"
path = "/EFI/AuxOS/AuxLaunch.efi"
```

## 编译

在 Linux 或 WSL 中安装 clang、lld、dtc，准备 Project Mu 的 MdePkg 头文件。从仓库根目录运行以下命令。

```bash
MDE_INCLUDE=/path/to/Mu_Basecore/MdePkg/Include bash uefi/build.sh
```

产物位于 `uefi/build/EFI/AuxOS/`。脚本仅构建两个启动器及设备树。AuxiliaryOS 内核和内存盘取自 Release。自动启动脚本和服务单元见 [ramdisk/etc](ramdisk/etc)。

本次用原构建环境编译的两个 EFI 与 ESP 原件逐字节一致。DTS 编译结果与原 DTB 的 `okay` 属性后有三个填充字节差异，两者反编译文本一致。Release 保留 ESP 中的 DTB。以上为离线核验，未在平板上重新启动公开包。
