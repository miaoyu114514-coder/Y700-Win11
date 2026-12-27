# Y700 四代 W1 硬件唤醒开发记录

> **实机进展**　启动 #14193 的按键驱动已更新至 Y7Pon 0.1.0.4 和 Y700Keys 0.1.0.3。亮屏共享中断验证通过，日常按键已恢复，实验通路已关闭。详见[实测记录](install-power/Shared.md)、按键归档和部署历史。没有启用现代待机唤醒。下文是较早的 W1 设计与组合实验包说明，不能用来判断当前平板状态。

2026-12-26　TB322FU / SM8750　AuxiliaryOS　Windows 11 ARM64

**原启动 #14000 的本地实现和模拟验证。** 本轮 SSH 只读，未触发睡眠、重启、驱动重载、证书导入或 ACPI/EFI 写入。21:52 复查仍为原启动 #14000，蓝牙、按键与鼠标设备状态正常。没有证据证明实机已能从深度待机唤醒，也没有验证 r5A 复位及内屏显示恢复。

W1 组合实验包 · 单独的蓝牙收包修复 · 原驱动回退包 · [各阶段使用边界](README.md) · 离线测试日志 · 签名和包内哈希

## 建议的验证顺序

1. 先单独验证原 ROOT 蓝牙的 0.1.0.4 收包修复。它不需要引入新 ACPI 表，也不提供新的硬件唤醒来源。保留原固件和原配对地址，避免同时更换串口所有者。
2. 确认有独立于蓝牙的控制方式和可用的 AuxOS 离线恢复。单独验证 PMK8550 的只读状态与 15 秒亮屏中断计数。实机未证实前不要开启待机，更不要将旧 PMIC GPIO 与实验驱动并用。
3. 确认亮屏可靠后，再单独验证 UART14 的接收中断、HCI 和鼠标输入。只有完成受控的亮屏检验，才能对同一次启动签发一次性唤醒测试许可。这是代码中实现的测试保护。
4. 后续如单独安排睡眠测试，一次验证一个唤醒源。鼠标优先用按键。观察中断、Windows 507、设备 D0、背光、左右画面这五个结果。显示器恢复与系统退出待机是两个判据。[微软的唤醒输入说明](https://learn.microsoft.com/en-gb/windows-hardware/design/device-experiences/modern-standby-wake-sources)

## 用到的参考与实际适用范围

| 证据 | 对 Y700 的意义 |
|---|---|
| [小米 Pad 8 Pro 的 WOA 仓库](https://github.com/xiaomi-pad-8-pro-development/WOA-Driver-Piano/tree/392b21d13288ff492a41e5c6c393c037ddb08029)及项目中的 Piano 蓝牙 INF | 仓库该提交没有提供对应 Windows 蓝牙唤醒源码。另行核对了本地蓝牙二进制 1.0.8750.22。它绑定 QCOMF18C，沿用 Windows BthMini 兼容 ID，单纯照搬 INF 无法为当前 ROOT 设备分配中断。 |
| [AuxiliaryOS 的 WCN 蓝牙节点生成代码](https://github.com/BigfootACA/AuxiliaryOS/blob/35a221b0f3b32ae9df321b4ef7fe03a67bcbee4c/kernel/drivers/radio/bluetooth/qcom-wcn-acpi.c) | 必须先有父串口。实机仅在电源策略中出现 BTH0 路径字符串，DSDT 没有该设备，项目 DT 中对应 UART14 被禁用。 |
| [小米项目沿用的串口参考](https://github.com/lenzhang/UniXNU-xiaomipad8pro/blob/3365412ecd7bfe63fd7a7c83e309a25c8bec6119/docs/drivers/bluetooth.md)和 [Linux GENI UART](https://github.com/torvalds/linux/blob/master/drivers/tty/serial/qcom_geni_serial.c) | 核对引脚、时钟、硬件流控、收包与第二唤醒中断。保留现有 3.2 Mbit/s、固件和 IBS 关闭的配置。 |
| [微软串口蓝牙总线示例](https://github.com/microsoft/Windows-driver-samples/blob/main/bluetooth/serialhcibus/pdo.c)和[串口总线接口说明](https://learn.microsoft.com/en-us/windows-hardware/drivers/bluetooth/serial-bus-driver-layer) | 参考静态 PDO、非电源管理的能力查询队列、D2 及总线唤醒回调。硬件处理由项目代码补上。 |
| [AuxiliaryOS 的 PM01 和 BTNS](https://github.com/BigfootACA/AuxiliaryOS/blob/35a221b0f3b32ae9df321b4ef7fe03a67bcbee4c/kernel/drivers/soc/spmi/qcom-spmi-pmic-arb/acpi.c)及 [Linux PMIC 仲裁器](https://github.com/torvalds/linux/blob/master/drivers/spmi/spmi-pmic-arb.c) | 实机为 PON 第 7 位，PM01 逻辑引脚 0x14F。对照触发、使能、挂起和清除语义。现场接口属于私有实现，实际中断所有权仍需现场只读确认。 |

本地静态核对结果来自 [audit.py](board/audit.py)。在匹配版本的 Piano 蓝牙映像里，静态识别出 227 处直接 KMDF 分发表调用。其中有 PDO 和 S0 空闲设置，未识别到直接的 WdfInterruptCreate 或 WdfDeviceIndicateWakeStatus 调用。静态覆盖有限，不能据此推断小米实机的唤醒能力。小米包和本项目旧包的 qcpmicgpio8750.sys 哈希相同，旧版出现在 0x7E 崩溃栈。W1 不用该文件，也没有改写小米二进制。

## 蓝牙实现

**发现并复现一个收包缺陷。** [串口发送](../bt/core/BtBringup.h#L306)在等待发送完成时可能提前取走回包，而原始接收函数会把已有缓冲长度清零。用旧代码模拟，发送期间已经读到 16 字节，最终交付的 HCI 事件数和 ACL 包数都是 0。现在 [传输核心](../bt/bt_core.cpp)在发送完成或超时后先处理已有数据，再接收新的 FIFO 数据。34 组切分和超时组合均按序交付一次。这能产生与间歇性超时相似的现象，仍不能确认当时的根因。

[新总线](bus/bus.c)通过 [子设备](bus/child.h)将数据交给 BthMini。UART14 是 QUP2 SE6，地址 0x00898000，SPI 461，GIC INTID 493。只开放 GENI 接收端中断，未引入 DMA。接收水位和尾包触发后，先保存并解码有效的 HCI 帧，D2 已布置等待时才调用 [WdfDeviceIndicateWakeStatus](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/wdfdevice/nf-wdfdevice-wdfdeviceindicatewakestatus)。系统恢复后由 Windows 处理真实鼠标数据，驱动不伪造光标移动。

- 按微软串口示例区分 S0 空闲与 Sx。仅在 Wake 模式下提供 IsDeviceIdleCapable、PDO WakeFromD2 和总线唤醒回调。没有宣称支持 S3、S4 或关机唤醒。
- 使用 [KMDF 被动级唤醒中断](https://learn.microsoft.com/en-us/windows-hardware/drivers/wdf/using-an-interrupt-to-wake-a-device)。恢复时检查 GCC 的五路分支和接收器状态。保留收到首包的 FIFO，避免重新下载固件。共享电源轨未确认时 W1 测试总线停止启动，不接管 DRV-2。
- 数据、布置唤醒和进入 D2 可能按不同顺序到达。软件队列复查、每次布置的序号和有界重试用于保护首包并避免重复唤醒。空中断、损坏帧、上轮延迟完成都不能单独触发唤醒。
- **保留时钟是本版的边界。** [SM8750 引脚表](https://github.com/torvalds/linux/blob/master/drivers/pinctrl/qcom/pinctrl-sm8750.c)将 GPIO 27 映射到 PDC 84，板上范围换算得到候选 INTID 592。当前 ACPI 没有提供已验证的第二唤醒线路。直接把高速数据脚配置成常开边沿中断可能导致中断风暴或破坏串口，所以 W1 没有启用这条候选路线。若 UART 断钟，不能保证鼠标能唤醒。

## 实体电源键实现

[电源键中断驱动](pon/pon.c)检查 PMK8550 SID 0、外设 0x13、位 7，经 SPMI 父中断 PDC 1、INTID 778。它与原 PM01 资源共享父向量。PM01 必须保持未绑定，且不能有其他正在使用该外设中断的客户端。原生 BTNS 和旧 PM01 的错误不会因为安装本实验包而自动消失。

- [固定接口](pon/provider.h)检查 SPMI v1 结构和八个入口位置。只读阶段不连接中断或写 PMIC。主动阶段[只更改电源键位](pon/sequence.h)，对实际挂起和锁存状态进行双重检查。遇到冲突停止。异常时尝试清除本端使能，回读并恢复原触发设置。不能保证底层总线永久失效后的恢复。
- 系统亮屏时不发送系统电源按钮事件。真正关屏后，只有合格的按下中断才能产生一次 HID System Wake Up 0x83 和一次非持久活动通知。Windows 对该通知的实际处理待测。没有触碰长按重置逻辑。
- [按键保护版](../keys/keys.c)在系统关屏后暂停 14 ms 轮询，丢弃跨越睡眠的半次按键，恢复后要求连续五次松开。保持平时短按切换背光的行为，不依赖蓝牙唤醒。

## 可核验结果

测试日志包含原有按键、亮度测试，新加的寄存器模拟、2,000 对电源键事件、10,000 轮关屏通知、4,000 次串口中断恢复、10,000 轮 D2 切换以及事件和 ACL 的 12 种时序。使用地址和未定义行为检查器运行。硬件总线、电源固件和 Windows 设备栈本身未由这些单元测试覆盖。

ACPI 对照以实机 DSDT 的 SHA-256 为条件，生成蓝牙单独、按键单独和合并三种配置。原 AML 正文未动，仅更新头部长度、校验、OEM 版本并追加设备。编译器零错误零警告，解释器能读取新增 HID、S0W、CRS。ACPICA 退出时原表和三个版本同样报告 63 项缓存分配，未增加诊断项。原机没有可供直接替换的 SSDT，请勿把编译片段作为整表使用。[微软 ACPI 测试覆盖的限制](https://learn.microsoft.com/en-us/windows-hardware/drivers/bringup/microsoft-asl-compiler)

仅限本机的实验表目录与原始 DSDT独立保存，未放入驱动 ZIP。不要对未核对的启动环境覆盖整表。原驱动回退包取自本机原构建目录，两份 SYS 的哈希与本次 SSH 读取的在用文件匹配，原目录签名也已复核。它不等同于完整系统备份。

[构建入口](build.ps1)只生成本地文件。4 个 SYS 已检查 ARM64、PE 校验和、控制流保护和签名。5 份 INF 通过 WDK 检查，并核对目录内文件摘要。使用独立测试证书验证了 W1 和 RootRx，未向 Windows 导入测试证书。一次性许可脚本在 PowerShell 7 中通过内存自检，Windows PowerShell 5.1 解析通过，本机执行策略不允许直接运行未签名的 PS1 文件。未更改执行策略。
