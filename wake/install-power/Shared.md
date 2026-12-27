# TB322FU 实体按键 W1C 亮屏验证

2026-12-26，Windows 11 ARM64，AuxiliaryOS，仅按键版 DSDT 0x8751，启动记录 #14193。此包为实机留档，已安装，无需重复安装。归档不含 ACPI 表、私钥或自动安装脚本。

**日常使用**　音量加减控制 Windows 音量。短按电源键只切换背光，再按一次恢复。系统、音乐和 SSH 可继续运行。这不属于系统睡眠。未测试或启用现代待机硬件唤醒。

| 设备 | 实机版本 | 结果 |
|---|---|---|
| Y700Keys | 0.1.0.3，oem92.inf | 三键采样、音量 HID 和两次背光切换通过，已保存日常模式 |
| Y7Pon | 0.1.0.4，oem96.inf | 共享中断限时测试通过，已返回无许可空闲模式 |
| Y700AuxBright | 1.0.0.3，oem87.inf | 现有背光驱动保留，未包含在归档中 |

## 共享中断

- PMK8550 的电源键用位 7，音量减用位 6。两键共用 PPID 0x13、APID 581、IRQ 778。实机 Type、High、Low、Enable 均为 0xC0。音量加使用独立的 PM8550 GPIO6。
- 驱动先核对仲裁器 v7、唯一通道归属和高通接口读数。只对匹配的待处理位进行确认。仲裁器清除后的回读最多 16 次，随后通过 qcspmi 清对应的 0x1314 锁存位。不改变按键使能、极性、长按复位或其他外设。确认顺序参考 [Linux SPMI 驱动](https://github.com/torvalds/linux/blob/master/drivers/spmi/spmi-pmic-arb.c#L827-L839)。
- 旧版 0.1.0.3 在创建中断对象时返回 0xC0000184。0.1.0.4 遵循 [KMDF 对 PrepareHardware 的检查](https://github.com/microsoft/Windows-Driver-Frameworks/blob/main/src/framework/shared/irphandlers/pnp/fxinterruptapi.cpp#L275-L290)，保留默认共享设置，由资源描述符确定共享方式。使用[被动级中断和框架等待锁](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/wdfinterrupt/ns-wdfinterrupt-_wdf_interrupt_config)串行处理按键、超时和停用。
- 窗口上限 45 秒。接通前的旧 0xC0 已单独清除。音量减按下 13,501 ms、松开 13,723 ms，电源按下 14,842 ms、松开 14,993 ms。两键分别保持 222 ms 和 151 ms。记录到 4 个中断，0 次重复，0 次错误。第一次关闭即成功，关闭时 Gate、Pending、Latch 均为 0，四个配置字节仍为 0xC0。
- 检测程序没有发出任何唤醒请求或 HID 按键。日常按键驱动在亮屏时采样，负责音量和背光。共享测试结束后已让 Y7Pon 回到空闲状态，释放中断和映射。待机与显示恢复需要另外验证。

## 查询

同目录的 `Read-Buttons.ps1` 只读当前系统状态。原始设备记录不随公开包分发。空闲时 `WkSnapshotValid=0`，历史寄存器值不代表实时状态。后续日常操作可能在通路已关闭时再次产生按键锁存。

本次确认三键读数和实际效果后，解除已有的 `Starting=1` 启动保护，保留 `Daily=0x70010002` 和启动失败保护逻辑。没有执行整机重启，下次开机自动恢复日常模式仍待观察。没有修改 EFI、蓝牙、显示或睡眠策略。旧的 qcpmicgpio8750 曾出现在蓝屏调用栈中，不与本实验驱动并用。
