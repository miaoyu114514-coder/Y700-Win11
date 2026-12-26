# Y700 Windows ARM64 驱动开发记录

本目录仅针对 TB322FU。更新包在 `out/Y700-P0-P1-v0.1.1` 和同名 ZIP。实机步骤以包内 `README-先读.md` 为准。`TEST-GUIDE.md` 是模板，只有打包后才写入当前公钥指纹。

## v0.1.1 诊断更新

保留 v0.1 两份驱动包、证书、`Y700Ctl.exe` 和测试 EFI，未重新签名。单独复制 `Y700Check.exe` 即可运行诊断。该 ARM64 GUI 程序未签名，清单要求管理员权限，`00-Check.cmd` 仅为可选入口。仅使用本机系统 DLL，未调用其他进程。使用 `SetupGetInfPublishedNameW` 区分有文件和已发布，枚举当前在线的设备节点，检查服务、状态码及 HID。校验控制接口时只发送 `Y_STATUS`。系统分区路径仅接受 `\Device\HarddiskVolume` 加纯数字，仅读取固定的四个 EFI 文件，未知时保留错误。所有磁盘属性查询均为只读。

只重建检查工具时，在项目根目录执行 `wsl.exe -d AOSP -- bash drivers/build/diagnostic.sh` 和 `wsl.exe -d AOSP -- bash drivers/tests/check.sh`。这需要保留上次签名后的暂存目录。若暂存目录已变，需核对证书、EFI、SYS、CAT、INF 和控制程序的哈希，避免混用版本。`python -B drivers/build/package.py 新包名` 会拒绝覆盖已有包。

同一份驱动在两台隔离的 ARM64 WinPE 虚拟机中验证。`out/drivers-work/pe-original.log` 中两份 INF 都返回成功并生成 oem 名，但没有对应 ACPI 节点，摘要为 `NO_ACPI`。`pe.log` 中经测试入口后、装驱动前，两个 ACPI 节点的问题代码均为 28，摘要为 `CHECK_DRIVER`。安装后两个接口可读、触摸 HID 可用，摘要为 `INTERFACES_OK`。两轮安装后均在清空 PATH 的进程内通过 `00-Check.cmd /quiet` 运行。QEMU 只有测试盘，磁盘保护结果不可套用到实机。

## 构建

在项目根目录运行 `.\drivers\build.ps1`。默认创建带时间的新输出目录。每次完整构建会重新生成一次性测试密钥，旧证书不适用于新包。脚本只在临时文件夹内使用私钥，不向宿主机导入信任，不调用部署工具。`out/drivers-work/stage` 是中间产物，请勿直接用于安装。

- 本机的 `%USERPROFILE%\.nuget\y700-wdk-26100` 中使用已验证签名的 Microsoft.Windows.SDK.CPP、Microsoft.Windows.SDK.CPP.arm64、Microsoft.Windows.WDK.arm64 和 Microsoft.Windows.WDK.x64 四个 NuGet 包，版本均为 10.0.26100.6584。ARM64 头文件和内核库在 `arm/c` 下，SDK 的用户态导入库在 `arm/c/um/arm64`，x64 InfVerif 在 `host/c/tools/10.0.26100.0/x64`。
- WSL AOSP 使用 clang 18 生成 ARM64 COFF，Windows 上使用 VS 18 的 `Hostx64/x64/link.exe /machine:arm64` 链接内核文件，KMDF 1.33，开启栈保护、CFG、ASLR 和 NX。最初使用 lld-link 直接链接内核映像时虚拟机报 0xC0000018。保留当前微软链接步骤和独立 WDF 上下文节。lld-link 仍用于应用和 EFI。
- `build/efi.sh` 使用本机 `/root/y700-fw-build/Mu_Basecore/MdePkg/Include`、iasl 和 acpiexec。`tests/core.sh` 使用 GCC 的 ASan 和 UBSan。QEMU、AAVMF、hivex 和 osslsigncode 位于 WSL `/root/.cache/y700-tools/usr`。签名使用本机 Python 的 cryptography 和 WDK Signtool。可选参数、目录变量见脚本。
- `build/firmware.py` 只接受本机 `drivers_prep/firmware/novatek_ts_csot_3k_fw.bin`，SHA-256 为 `413216d0e8738078414fa681262439ab6d1c181f02974215e0394f102fcc08dc`。该联想固件仅供本机使用，分发前需自行核实授权。参考 Y700 适配及 Erhai 的触摸和背光代码，保留了 `NOTICE.txt`。没有修改 macOS 工程。

## 离线验证

`build.ps1` 默认验证协议逻辑、固件拒绝路径、ACPI 合表和 EFI 发布、INF、签名、目标架构及导入。Windows 加载测试还需提供本机 WinPE 虚拟机素材。使用 `.\drivers\build.ps1 -PeSource '/tmp/y700-winpe-tools.6bDnXI/vm'` 可在这些临时素材仍在时重跑。它只复制 `PE_TEST` 的 `disk.img` 及 `original.wim`，无设备透传。测试脚本只在副本中开启测试签名和导入证书，测试证书助手仅在 RAM 盘 WinPE 下运行。

WinPE 26100 已有 `mshidkmdf.sys`，但缺失供 `hidvhf.inf` 引用的 INF 及 DriverDatabase 项。虚拟机补充了本机 ARM64 安装镜像 `install.wim` 索引 1 里的 `Windows/INF/mshidkmdf.inf` 和 `Windows/System32/config/SYSTEM` 中对应的三项元数据。素材分别保存在 `out/drivers-work/mshidkmdf.inf` 和 `full-SYSTEM`。只改了临时的 VM 副本。未将微软系统文件、证书助手、测试磁盘或调试符号打入实机包。

首轮测试日志位于 `out/drivers-work/pe.log`、`pe-setup.log`、`acpi.log`、`qemu.log`、`*.verify.log`，符号文件在 `symbols/`。`hid=0` 表示真实的 Windows HID API 成功读到 Usage Page 13、Usage 4、64 字节输入报告、2 字节功能报告及最大 10 个触点。此处只调用两个驱动的缓存状态接口，未声称验证了真实总线或触摸事件。`bounds=2` 是工具按预期拒绝设置 0 亮度。

## 设计边界

SSDT 只申请七个独占 TLMM 页。Windows 驱动校验翻译后地址和长度，不提供通用 MMIO 接口。触摸使用 GPIO 48–51、162，保留 GPIO98。背光在 GPIO 8/9 上使用开漏 I²C。GPIO 不属于 APPS 时直接退出，请先看 `ctl` 日志。P2 SDCC2 涉及供电、时钟和存储，本轮没有声明它，也没有调整任何磁盘保护策略。先用当前测试包采集 P0/P1 数据。
