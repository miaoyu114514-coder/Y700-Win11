# Y700 Gen 4 · AuxiliaryOS DP · 面板时序试验 r4

适配本机 SM8750、Adreno 830 32.0.141.401 和 Piano 平台扩展。以 r3 作为安装前提和回退目标。此包只操作内屏的 Miniport\DISPLAY\Config\_ROM。它不更新显卡二进制、背光、侧键、PIL、TrEE 或 EFI。安装后仍需验证开机和睡眠唤醒。开机可能黑屏，建议保留电脑端原件和 AuxOS 离线救援能力。

## 两个改动

- DSILP11AtInit 显式使用整数 1。本机 PCFG 写的是 True，但 .401 把它列为四字节整数，建立每路控制器时存在与 1 精确比较的分支。无法仅凭类型断定旧字符串的实际解析结果。这里按 [高通显示配置说明第 8、12 章](https://manuals.plus/m/fddd06fc8dca274ec8c5dd4a8f4ddef2871e456eaacf4bb1539f479c3f5e87c0) 的低功耗线路时序意图显式请求，实际线路电平未测量。
- DSIInitMasterTime 设为 12 毫秒。该路径在每路控制器配置提交时取通道等待和 2 毫秒下限的较大值。选择 12 毫秒作为实验值，给两路进入可用状态留出时间。Android 本机设备树和 [NT36536 驱动](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/panel/panel-novatek-nt36536.c) 的复位末段有约 10 毫秒等待。两种等待的起点不同，r4 不生成复位脉冲。

完整 DSIInitSequence 与原 Windows 配置逐字节一致，527 字节，SHA-256 为 b09616141854bcecd50431488bcfa3d5871db1f76de5fa90a0e73be38bbc7623。原有 05 11、FF 69、05 29、FF 28 均未变。控制器参数作用于同一套建立流程，可能影响开机交接时序。保留 r3 的 05 28、FF 64，不发 05 10，待机功耗风险仍在。120 Hz、DSC、PHY 电气参数和双路映射保持不变。

## 供电、复位与双路时钟

本机 GPU0 的 RESI 只给 DISPLAY 声明 MDP_REGS 和 VSYNC_INTERRUPT。固件 PCFG 的 DisplayResetGpio 为 98，DisplayResetInfo 沿用旧值。这两个名称没有出现在 .401 驱动的属性表中。它支持的 Display1Reset1Info、Display1Power1Info 等需要具名资源，不能直接填 98。没有添加虚构资源或直接驱动 GPIO。

Piano 扩展的内部屏 COMPONENT 0 中，PSTATE_SET 0 复位和 7 面板电源列出状态但没有明列动作。FSTATE 1 的 EXIT 中有 LDO3_I、LDO3_G、LDO12_B 的请求，不能据此确认面板 VDDIO、VSP、VSN 实际上电。扫描 PSTATE_SET 2 里的 byte、byte_intf、pclk、esc 时钟按 0 → 1 开启，反序关闭。配置顺序和[同平台停副路在先的实现](https://github.com/h0cheung/tb322fc-linux/blob/4f0310aad9d349de3aebccfdc0d24612b795d7e9/patches/freedom/0014-dsi-elden-stop-slave-first.patch)一致，实际切换和[副路分频及选择器恢复](https://github.com/h0cheung/tb322fc-linux/blob/4f0310aad9d349de3aebccfdc0d24612b795d7e9/patches/freedom/0013-dsi-sm8750-restore-bonded-slave.patch)仍需核实。此包没有改写 PLL、PEP 或电压。

## 验证

Panel.ps1 默认为 Check。Stage 只在读取到精确 r3 且平台校验通过时更新，重复运行不重复写入。写入后手动正常重启再查实际显示模式、背光、ADSP 和内屏画面。待有可用的鼠标键盘和恢复手段，另行协调一次有跟踪的系统睡眠。侧键仅切换背光。未验证前请避免自动睡眠和长时间待机。

在电脑上用 python -B trace_resume.py 文件.etl 分析本项目对应的 .401 QCDX WPP 跟踪。要求仅覆盖一轮，64 KiB 缓冲、性能计数器时钟、19.2 MHz，需确认采集没有丢失。两路建立返回码取自 0x0D，0x0E 含 PHY +0x6b0、+0x24、+0x14、+0x140 和主机 +4、+0x120 的快照。原始值保留，参考 [Linux PHY 寄存器说明](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/msm/registers/display/dsi_phy_7nm.xml)。没有记录 PHY +0x10 的分频值，勿据此判断 PLL 锁定。

| WPP 完成标记之间的间隔 | r2 | r3 |
| --- | --- | --- |
| 开始到 0 路快照 | 7.12 ms | 7.07 ms |
| 开始到 1 路快照 | 11.50 ms | 11.43 ms |
| 两路快照间隔 | 4.38 ms | 4.35 ms |
| 1 路快照到该路首包 | 4.18 ms | 3.79 ms |

等待位于快照之前。优先检查前两行及两路快照间隔有无增加，硬件是否能在两路都读回有效 0x0A，以及内屏左右是否都有正常图像。旧版睡前均为 0x9C，唤醒后均为状态 6、数据无效。若间隔确实变长但仍双路无响应，下一步优先核实板级上电和实际复位波形。若间隔没有变化，先验证驱动实际采用的配置和调用路径。开机 NO IMAGE 和唤醒失败是否同源尚未验证。

## 仅回退本版

在平板管理员 ARM64 PowerShell 中用本目录的 .\Panel.ps1 -Action Restore 将精确匹配的 r4 换回 r3。无法开机时，先核对 AuxOS 导出的目标离线 Windows 卷并备份 SYSTEM 及事务日志。仅将平板离线 SYSTEM 挂至 HKLM\Y700DsiOffline，在电脑管理员 PowerShell 运行本目录下的 .\Panel.ps1 -Action RestoreOffline，确认后卸载配置单元并安全卸载卷。脚本不会自动重启。不要直接把平板导出的注册表文件导入电脑。
