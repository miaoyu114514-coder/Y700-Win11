# 构建与校验

## 验证 Release

分别使用各 Release 随附的 `SHA256SUMS.txt`。12 月 27 日的校验清单只覆盖本次更新的五个 ZIP，[12 月 26 日清单](https://github.com/miaoyu114514-coder/Y700-Win11/releases/download/auxos-dp-20261226/SHA256SUMS.txt) 对应旧驱动及未更换的启动和基础依赖。将同一版本的五个 ZIP 和校验清单放在单独目录。在该目录使用 `sha256sum -c SHA256SUMS.txt`，或在 Windows PowerShell 中执行以下命令。

```powershell
Get-Content .\SHA256SUMS.txt | ForEach-Object {
    $hash, $name = $_ -split '  ', 2
    if ((Get-FileHash -LiteralPath $name -Algorithm SHA256).Hash -ne $hash) {
        throw "SHA-256 mismatch for $name"
    }
    Write-Output "OK $name"
}
```

## 开发环境

[UEFI 启动器](uefi/README.md) 可独立构建。Windows 驱动脚本按本项目开发环境整理，使用 Windows、WSL 发行版 `AOSP`、Clang、Python 3.12、Visual Studio ARM64 链接库、WDK/SDK 26100 和 KMDF 1.33。构建入口分散在各模块，部分诊断与打包脚本依赖本机留存的旧版本、跟踪数据或硬件。请先核对各脚本的路径和输入。

- 原环境为 `%USERPROFILE%\.nuget\y700-wdk-26100`，其下 `arm/c` 存放 ARM64 工具包，`host/c` 存放主机工具。WSL 可通过 `Y700_WDK` 指定前者。默认 MSVC 路径使用 Community 18 和 14.52.36418 工具集。
- 需要持久测试签名的模块使用自己的 `out/wifi-work/Y700Wifi-Test.pfx` 和同名公钥证书，通过本地环境变量 `Y700_SIGN_PASSWORD` 传入密码。部分验证脚本锁定原始证书指纹及文件散列。自建签名需匹配自己的校验配置，不能用发布包中的公钥签名。
- 从 Firmware 包将 `Touch/novatek_ts_csot_3k_fw.bin` 放入 `drivers_prep/firmware/`。触控构建脚本先运行固件校验，再生成 `firmware.inc`。音频默认使用已提取的 `audio/auxos/profile.inc`，也可以通过 `Y700_ACF` 和 `Y700_ACDB` 指定匹配的源文件。
- TrEE 生成器依赖原始输入的精确字节，克隆后请保留换行符。可在项目根目录运行 `python -B adsp/tree8/generate.py`，将结果与 `adsp/tree8/snapshot/` 对比。

| 目标 | 入口 |
| --- | --- |
| 当前触控 | `.\out\y700-touch-auxos\build_touch_aux.ps1` |
| 电池与控制工具 | `.\out\y700-batt-auxos\build.ps1` |
| 蓝牙 | `.\bt\build.ps1` |
| 侧键 | `.\keys\build.ps1` |
| 当前背光 | `.\display_dsi\r3\build.ps1` |
| 当前音频 | `.\audio\build.ps1 -Aux` |
| 当前 TrEE | `.\adsp\tree8\build.ps1` |

`drivers/` 中的公共头文件和触控协议仍被引用。`wifi/`、`cpu/`、`gpu/`、`display_kmdod/`、`backlight_bridge/` 和 `battery/` 保留早期实验路径，个别模块需要单独的上游工程及固件。当前 AuxOS 使用 Release 中的 Qualcomm 显示和 WLAN 组件。USB 和面板探针只供开发分析。

## 12 月 27 日新增模块

蓝牙 ROOT 0.1.0.4 和侧键 0.1.0.3 的 INF 已与发布包版本对齐。`keys/compile.sh` 启用 `Y700_WAKE_GUARD`。单独编译侧键时自带的早期背光与当前版本不同，当前背光请使用上表 r3 路径。`wake/build.ps1` 仍是历史 W1 组合构建入口，不能用于生成 W1C 或 W2。

| 目标 | 入口 |
| --- | --- |
| 侧键、蓝牙与中断模拟 | `bash wake/test.sh --host-only` |
| W1 侧键和两种蓝牙传输的 ARM64 目标文件 | `bash wake/compile.sh compile-only` |
| 亮屏共享中断 W1C | `bash wake/compile.sh shared-only` 或 `.\wake\install-power\Build-Shared.ps1` |
| S0 待机实验 W2 | `bash wake/compile.sh standby-only` 或 `.\wake\install-power\Build-Standby.ps1` |
| 显示驱动及监听服务 | `.\display_dsi\r5\build.ps1`、`.\display_dsi\r5a\build-epoch2.ps1` |

主机测试使用 GCC、G++、Python 3 和 iasl。ARM64 目标文件还需要 Clang 和 WDK。W1C 和 W2 的 PowerShell 脚本分别生成独立的新测试签名，需要 `cryptography`、`pefile` 和 WSL 中的 `osslsigncode`。原始 DSDT 验证可通过 `Y700_BOARD_INPUT` 指定含匹配 `DSDT.aml` 的目录，安装 acpiexec 后运行 `bash wake/test.sh`。完整历史审计脚本还依赖未公开的硬件记录和参考文件。

r5A 验证使用 `capstone`、`pefile`、`unicorn` 及精确匹配的 .401。将原版显卡包的两个驱动目录置于 `out/y700-adreno830-401/`。设备部署、备份和本地测试私钥不随仓库提供。部分音频、面板诊断脚本仍限定原验证设备，公开副本改用摘要比对机名，并保留机型、签名和文件校验。

## 可在主机运行的测试

以下命令仅运行模拟测试，不安装驱动。请在 Linux 或 WSL 的仓库根目录执行。

```bash
mkdir -p out/tests-work
gcc -std=c17 -Wall -Wextra -Werror keys/tests.c -o out/tests-work/keys
gcc -std=c17 -Wall -Wextra -Werror keys/bright/test.c -o out/tests-work/lamp
gcc -std=c17 -Wall -Wextra -Werror display_dsi/r3/bright/test_power.c -o out/tests-work/power
out/tests-work/keys
out/tests-work/lamp
out/tests-work/power
```
