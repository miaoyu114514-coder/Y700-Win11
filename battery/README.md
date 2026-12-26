# Y700 四代 TB322FU · Windows 11 ARM64 电池测试包

用于当前项目的 SM8750、USB Host v6 启动链及 Windows 11 ARM64 26100 以上版本。仅供本机开发测试。包内只有电池驱动、独立测试引导、检查工具和配套文件。已有触摸、背光和 Wi-Fi 驱动无需卸载或重装。

## 先检查

在平板的完整 Windows 中，双击 `Y700BatteryCheck.exe`，允许管理员提示。它将中文结果和 `Y700-battery-*.txt` 保存在程序旁或临时目录。不依赖 PowerShell、PATH 或单独安装运行库。它只查询设备状态、驱动缓存和 Windows 电量。

- 显示未找到 `ACPI\YLEN7004` 时，先看下面的引导步骤。只安装 INF 无法生成电池设备。
- 已存在该节点时，跳过引导更换。若驱动未绑定，问题代码可能为 28。
- 已有读数时，观察 1 分钟，对比两次报告。不要对已有可用设备重复安装。

## 测试引导

`Boot\Y7Battery.efi` 是独立的未签名 WOA 测试入口，包含原有 `TP00`、`BL00`、`WF00`，增加 `BT00`。它仍调用同一 ESP 上的 `\EFI\Boot\UsbHostBoot.efi`，由后者加载 `bootmgfw_real.efi`。不要叠加运行另一份 `Y7Drivers.efi`。保留 UniXNU 的 `WoaBoot.efi` 和原 `boot_a`，不要从 macOS 固件直接运行。请先备份当前 ESP 并确保有可用的恢复路径。若已开启 BitLocker，先保管好恢复密钥。

1. 先在平板确认 `SanPolicy=4`，Disk 1–5 全部脱机且只读，测试签名已开启，固件允许该 EFI。条件不符先停下，不要为电量更改磁盘属性或启动安全设置。
2. 若第二套 WOA 固件可以单次选择文件，优先将独立入口放在同一 ESP 后单次启动。原入口保持原样。看到 `SSDT OK - TP00 + BL00 + WF00 + BT00` 后进入 Windows，重新运行检查程序。
3. 无文件选择器时，在电脑上从**当前实机**的 ESP 文件备份准备替换和还原副本。管理员权限不是离线准备的必要条件。备份目录应包含 EFI 子目录。在包目录的 PowerShell 中执行下列命令，把路径换成实际备份目录。

```powershell
.\Prepare-Boot.ps1 -EspCopy 'D:\Y700-current-ESP-backup'
```

脚本只生成本地 `BootCopies-时间\Test` 和 `Restore`，不挂载或写入 ESP。它要求两处入口相同且为已知的双节点或三节点版本，核对 USB Host v6 和真实 Windows 加载器的文件大小。若版本不符，停止并核对最新引导，不要拿旧 ESP 覆盖。确认能恢复后，实机测试只涉及 `EFI\Boot\bootaa64.efi` 和 `EFI\Microsoft\Boot\bootmgfw.efi` 两个同名入口。保留电脑上的 `Restore`。测试入口 SHA-256 为 `@EFI_HASH@`。

## 安装与核对

确认已见到 `ACPI\YLEN7004`。本版为测试签名，未通过 WHQL。只在确认来源可信、当前系统已允许测试签名后，在平板原生管理员 PowerShell 中进入包目录，核对证书后执行安装。

```powershell
Get-FileHash .\Y700-Battery-Test.cer -Algorithm SHA256
.\Install-Battery.ps1 -TrustBatteryTestCertificate
```

证书 SHA-256 为 `@CERT@`，指纹为 `@THUMB@`。显式开关将本包测试公钥证书导入本机 Root 和 TrustedPublisher。已导入时可省略此开关。脚本先检查设备、磁盘保护和包文件，再调用系统 PnPUtil 安装这一份 INF，不修改 EFI、BCD，不自动重启。记下发布名 `oemNN.inf` 便于回退。

驱动加载后自动读取。首次握手可能需要几秒。等待 15 秒后运行检查程序，查看 `valid=1`、`samples` 递增、`soc100` 和 Windows 电量。`soc100=7350` 代表 73.50%。可在电量充足时分别记录电池供电、接通外部电源后的报告。外部供电不一定意味着正在充电。若数据异常或系统不稳定，停止测试并保留报告。

| 检查结果 | 含义 |
| --- | --- |
| `NoTable`、`NoPartition`、`InvalidLayout` | 共享内存或分区信息缺失、布局不符合预期 |
| `WaitAdsp`、`NeedFifo`、`MutexBusy` | DSP 未就绪、消息队列缺失，或暂时不能安全建立队列 |
| `LinkBusy`、`LinkLost` | 存在未处理消息、其他所有者或链路失效。驱动停止本次通信，不强制重置 |
| `Negotiating`、`ChannelWait` | 分别在等 GLINK 握手或电池服务通道 |
| `Reading`、`Fresh` | 正在采样或已收到有效读数 |
| `InvalidSample`、`Stale` | 本轮回复无效或数据过期。以 `valid` 为准，失效的缓存值不能用作当前电量 |

## 回退

通过 `pnputil /enum-drivers` 找到原始名 `y700battery.inf` 和相应的 `oemNN.inf`，核实后在管理员终端执行 `pnputil /delete-driver oemNN.inf /uninstall`。只移除本包的驱动。若仅为这次测试信任过该公钥，再执行下面两条命令。

```cmd
certutil -delstore TrustedPublisher @THUMB@
certutil -delstore Root @THUMB@
```

单次启动时下一次走原入口。若临时替换过入口，按照 `Restore` 恢复两处原文件。保留其他设备和它们的测试证书。

## 实现与验证边界

电量来自 ADSP 的 `PMIC_RTR_ADSP_APPS`。驱动使用 Windows BattC，满量程为 10000 个相对单位，不虚构 mWh、续航时间、健康度或循环次数。约每 10 秒刷新一轮。超过 45 秒没有有效样本时撤销有效标记，恢复后重新发布。Windows 可能有自己的显示延迟。

仅发送电池与 USB 属性查询。通信需要更新共享内存队列、发送 IPCC 通知，必要时在硬件互斥锁下分配缺失的 APPS 队列。不直接写 PMIC，不设充电电压、电流、快充模式或电量上限，不重置 ADSP。该版本独占 APPS ↔ ADSP 通道，未来的音频等 ADSP 驱动需要共用同一传输层。

ARM64 WinPE 虚拟机使用单独的模拟 ADSP 和 USB 引导替身，验证了 Windows 电池接口的放电、充电、失联和恢复。尚未在本机真实硬件上确认 ADSP 的交接状态、消息布局、两处 USB-C 供电和休眠唤醒。实机首次测试请保存报告。
