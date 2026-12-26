# 构建与校验

## 验证 Release

将五个 ZIP 和 `SHA256SUMS.txt` 放在单独目录。在该目录使用 `sha256sum -c SHA256SUMS.txt`，或在 Windows PowerShell 中执行以下命令。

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
