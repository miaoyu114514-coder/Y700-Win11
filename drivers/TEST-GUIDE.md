# Y700 四代 TB322FU · Windows 11 ARM64 触控与背光测试

适用于本项目的 SM8750、CSOT 3K、3040 × 1904 横屏系统，Windows 11 ARM64 26100 及以上。此包是开发测试签名版，未通过 WHQL。保留 USB 键鼠，先保存工作并确保有已验证的原引导恢复途径。不要在其他机型上加载。

## 1　先做只读检查

**如果之前只装了两份 INF，先别重装。** 把 `Y700Check.exe` 单独拷到平板完整 Windows 的可写文件夹，双击并同意管理员提示。检查程序为本地编译的未签名 ARM64 应用，发布者可能显示为未知。新版 `00-Check.cmd` 也可启动同一程序，同目录中需有 EXE。无需 PowerShell、环境变量 PATH 或单独安装运行库。

弹窗显示触控、背光各自的入库和启动情况。请把新生成的 `Y700-report-*.txt` 发回。默认保存在程序旁，写入失败时尝试临时目录，实际路径见弹窗。程序只新建报告，不安装驱动，不修改启动、磁盘属性或证书，不发送探测、调光或上传固件命令。报告中的 `cached_status` 只读缓存，刚启动时 ID 和亮度全零属正常现象。

| 报告摘要 | 含义和下一步 |
| --- | --- |
| `NO_ACPI` | 本次启动没有发现两个设备。INF 已入库也无法绑定。先核对本次引导和第 2 节的前提，别反复安装。 |
| `PARTIAL_ACPI` / `ENUM_ERROR` | 只发现一个设备或无法完成枚举。先检查报告，不要重复加载 SSDT。 |
| `CHECK_DRIVER` | 设备存在，核对 `service`、`problem`、签名与证书记录。问题代码 28 常见于尚未绑定驱动。 |
| `CHECK_HID` | 两个控制接口可读，尚未确认系统的触摸 HID 子设备启动。 |
| `INTERFACES_OK` | 两个控制接口和触摸 HID 均已启动。还需分别测试触摸和背光，不能据此认定硬件已经工作。 |
| `LAST_ERROR` | 查看缓存的 `result`、触控 ID、背光 ID 等记录，暂停重复探测。 |

当能直接读取系统分区时，报告列出四个引导文件的长度和 SHA-256。`match=UsbHost-v6`、`match=Y7Drivers` 表示文件内容与本项目版本相同。文件存在无法证明它被执行过。分区无法访问时会记录错误，不会挂载分区。`testsigning` 表示本次运行的系统状态。证书查询仅比对本包的公钥证书指纹。

- 确认 `SanPolicy` 仍为 `0x4`，本项目 Disk 1–5 仍脱机且只读。若不符，先停止测试，不要联机或初始化它们。
- 记录当前 `testsigning` 状态。驱动要求设备已允许测试签名，EFI 也要求当前固件允许加载该测试程序。未确认时先停在检查阶段。此包不改变启动安全策略。若使用 BitLocker，先确保另有可用的恢复密钥。
- 当前未加测试 SSDT 的启动路径通常看不到 `ACPI\YLEN7001` 和 `ACPI\YLEN7002`。两个节点已存在时跳过第 2 节，不要重复注入。
- 检查 `vhf.sys`、`mshidkmdf.sys`、`hidvhf.inf`、`mshidkmdf.inf` 是否存在。精简 PE 可能缺少驱动仓库元数据，优先在完整 Windows 中测试。

## 2　让 Windows 识别两个设备

`Boot\Y7Drivers.efi` 仅在本次启动中通过 EFI ACPI Table Protocol 安装 SSDT，然后调用同一 ESP 的 `\EFI\Boot\UsbHostBoot.efi`，由它加载 `\EFI\Boot\bootmgfw_real.efi`。EFI 不探测 GPIO，不写分区、NVRAM 或 DSDT。项目的 `WoaBoot.efi` 负责切换到第二套固件，必须保留。不要从 macOS 那套固件直接运行测试入口。

**优先单次启动。** 若 WOA 第二套固件提供文件启动选择器，将 `Y7Drivers.efi` 作为单独文件放在已有 USB 引导和真实 Windows 引导管理器的同一 ESP，单次选择它。看到 `SSDT OK - TP00 + BL00` 后再进 Windows。`SSDT unavailable` 表示退回原路径，本次不要安装。没有单次选择器时按下段准备离线副本。

**双入口机型可选的离线准备。** 先取当前实机 ESP 的文件备份至电脑，保持目录结构。在电脑解压目录的 PowerShell 中运行以下命令，参数换成包含 `EFI` 子目录的备份目录。

```powershell
.\Prepare-Boot.ps1 -EspCopy 'D:\Y700-current-ESP-backup'
```

脚本核对项目中 USB 引导 v6 的哈希、两个启动入口以及 `bootmgfw_real.efi` 是否存在，只在解压目录内生成 `BootCopies-时间\Test` 与 `Restore`，不修改传入的备份。任一入口版本不同或缺失时停止，先核实实机引导链。不要用历史 WinPE 镜像覆盖现在的 ESP。

仅在准备实机测试并确认能恢复时，才按 `Test` 的相对路径临时替换 WOA 使用的 `EFI\Boot\bootaa64.efi` 和 `EFI\Microsoft\Boot\bootmgfw.efi`，把 `Restore` 单独保留在电脑上。不要替换 `UsbHostBoot.efi`、`bootmgfw_real.efi`、`WoaBoot.efi`，不要刷 `boot_a`。再次进入 Windows 后运行 `Y700Check.exe`，必须先看到两个 ACPI 设备，缺失时不要强制添加根设备。若驱动已自动绑定、控制接口已响应且 HID 正常，可跳过第 3 节。

## 3　安装测试驱动

以下命令仅供实机测试时在平板的管理员 CMD 中使用。先进入解压目录。安装会改变该 Windows 的证书信任和驱动仓库。只信任自己保管的本地构建，确认已启用测试签名且证书 SHA-256 与下方一致后才继续。

```cmd
certutil -hashfile Y700-Test.cer SHA256
```

本包公钥证书的 SHA-256 为 `@CERT_HASH@`。证书指纹为 `@CERT_ID@`。只随包提供公钥。确认后再执行以下命令，每一步都应成功。可只安装准备测试的那份 INF，记录各自分配的 `oemNN.inf` 以备卸载。

```cmd
certutil -addstore Root Y700-Test.cer
certutil -addstore TrustedPublisher Y700-Test.cer
pnputil /add-driver Touch\Y700Touch.inf /install
pnputil /add-driver Backlight\Y700Backlight.inf /install
00-Check.cmd
```

预期两个 ACPI 设备已启动，设备管理器出现 HID 兼容触摸屏，`touch status` 的 `running=0`。驱动启动不自动上传固件，不设置亮度。若有代码 39、52、10 或接口缺失，保存报告和 `%SystemRoot%\INF\setupapi.dev.log`，先不要探测。

## 4　P0 触摸

管理员 CMD 中分步执行。`probe` 会临时配置 SPI 引脚、软复位触控 IC 并读取 trim，随后恢复 GPIO。它不会拉低与面板共享的 GPIO98，也不会加载固件。不要在触摸正在工作时重复探测。

```cmd
Y700Ctl.exe touch probe
```

仅在 `result=ok`、`trim=15-0E-xx-23-65-03`、`cascade` 最低位为 0 时继续。`xx` 不参与校验。`6097` 是设备树校准参数名的一部分，不能替代这六个字节。

```cmd
Y700Ctl.exe touch start
Y700Ctl.exe touch watch
```

`start` 再次检查身份后，将内置的本机原厂固件四段共 218860 字节送入易失性 SRAM，不写闪存。传输期间保持唤醒。预期 `running=1`、`boot=A0..AF`、`good` 逐渐增加。依次试单指点四角、拖动、两指缩放和抬手，观察 `contacts`、`last`、`reports` 和 `bad`。抬手后 `contacts` 应回到 0。按 Ctrl+C 只结束观察，以下命令分别用于切换为相反横屏方向和停止触摸。

```cmd
Y700Ctl.exe touch flip 1
Y700Ctl.exe touch stop
```

`flip 0` 恢复默认方向。连续五个校验错误或收到恢复帧时会尝试上报抬手并停用总线。异常时先保存 `touch status`，执行 `touch stop`。休眠或设备掉电后按需重新执行 `touch start`。本版采用 GPIO 模拟 SPI、轮询和两种横屏方向，尚未加入 GENI 硬件 SPI、自动旋转、手写笔或自动唤醒恢复。

## 5　P1 背光

先读取当前亮度，`light probe` 会临时接管 GPIO8/9 做 I²C 通信，仅向芯片发送寻址和读取所需的命令，不修改亮度寄存器。

```cmd
Y700Ctl.exe light probe
```

只在 `result=ok id=07`、`level` 为 10–4095 时，在管理员 PowerShell 中运行 `.\Test-Light.ps1`。脚本会记录原值，小幅改变亮度，3 秒后在 `finally` 里恢复并读回验证。保持窗口打开，断电或强制关闭进程可能中断恢复。可手动用 `Y700Ctl.exe light set 1234` 设置亮度，把示例数字换成记录的原值即可还原。驱动只修改 0x04 低四位与 0x05，拒绝设为 0，未接入 Windows 系统亮度滑块。

`readback-failed-restored` 表示已还原，`restore-unconfirmed` 表示无法确认，请停止重复写入。`gpio-owner`、`bus-busy`、`gpio-mux`、`unexpected-id`、`i2c-nack-or-timeout` 都需要保留输出，不要强制切换引脚归属。

## 6　撤回测试

1. 用上次记录的亮度还原背光，运行 `Y700Ctl.exe touch stop`。再次运行 `00-Check.cmd` 保存报告。
2. 通过 `pnputil /enum-drivers` 核对原始文件名 `y700touch.inf`、`y700backlight.inf` 及其各自的已发布名。对两者分别执行 `pnputil /delete-driver oemNN.inf /uninstall`，将 `oemNN.inf` 换成核实过的名称，不要卸载微软的 HID 驱动。
3. 若仅为本次测试导入过证书，执行以下两条命令移除这一张证书。

```cmd
certutil -delstore TrustedPublisher @CERT_ID@
certutil -delstore Root @CERT_ID@
```

4. 单次启动时下次直接走原路径。若替换过两处入口，按 `Restore` 中的相对路径恢复原文件。若无法进 Windows，在独立恢复环境中使用电脑保存的原文件。不要更改 SanPolicy 或其他 LUN 的只读状态。

## 验证范围

QEMU ARM64 WinPE 对照测试中，原入口安装两个 INF 后显示已入库，检查程序返回 `NO_ACPI`。经测试 EFI 启动后，安装前显示 `CHECK_DRIVER`，安装后显示 `INTERFACES_OK`。两轮均在清空 PATH 的测试进程中通过新版 `00-Check.cmd` 生成了报告。虚拟机中的测试磁盘与平板不同。

本项目的首轮离线验证覆盖固件哈希、分区和 CRC 参数、触摸解码和抬手、背光亮度编码与失败恢复、INF、签名和 EFI 注入。QEMU ARM64 中通过补齐微软 KMDF HID 元数据的 WinPE 26100 验证了 Windows 启动两份驱动、读取两个控制接口、枚举 HID 兼容触摸屏及读取 10 点上限。虚拟机没有本机的触控 IC 和背光芯片。设备身份、固件运行、触摸定位、实际延迟和调光效果仍需要实机验证。
