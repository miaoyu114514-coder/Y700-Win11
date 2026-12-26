# Y700 四代 · AuxiliaryOS 内屏唤醒候选配置 r1

**待实机验证的配置。** 目标是修复系统已恢复、背光已亮、内屏没有图像的故障。当前请保留已经验证过的侧键背光开关。它不触发面板关机序列，不能用来证明 Windows 睡眠已经可用。

安装脚本同时识别原版 AuxiliaryOS 和本机 23:17 启动的 DP 版。两版内屏 PCFG 及 _ROM 方法逐字节一致，DP 版新增了外屏 ECFG、ROE1，并扩大了显示资源范围。此次适配只增加了允许的 DSDT 校验值，Wake-r1.xml 保持不变。已经 Stage 的机器无需再次写入。

## 问题和取舍

2026-12-25 20:02 的记录显示，第一次关屏只持续约 3 秒，退出后用户看到背光亮、无图像。之后还有一次约 333 秒的 Sleep。SSH、亮度读写、重新提交显示模式和单独重载显卡都无法证明面板恢复。上次只有系统重启后恢复图像。优先验证关屏到重新点亮这段过程。平台能否进入深度低功耗、待机耗电另行处理。

目标为 Lenovo Legion Y700 Gen 4，AuxiliaryOS，SM8750，Adreno 830 32.0.141.401，ACPI\QCOMF18F\0，内屏固定 120 Hz。固件标识 nt36523，联想 3K 引导 XML 描述为 Nt36536E，GitHub 对应驱动称 NT36536。匹配依据为 1904 × 3040、双路 C-PHY、DSC 1.2、每片 476 × 20，以及 37 条厂商寄存器写入的载荷全部相同。

[同款面板实现](https://github.com/xiaquwan1001/lenovo-legion-y700-gen4-tb322fc-elden-linux/blob/4a204d67306d48393297352efbd353aa7453577b/kernel/display/reference/upstream-pengyuluo/panel-novatek-nt36536.c)在复位后下发初始命令，接着设置 DSC PPS、压缩和背光。[同机型首包超时修复](https://github.com/xiaquwan1001/lenovo-legion-y700-gen4-tb322fc-elden-linux/blob/4a204d67306d48393297352efbd353aa7453577b/kernel/display/patches/kernel-history/elden_q28-vk86/0018-drm-panel-nt36536-retry-bonded-DSI-init-sequence-on-.patch)会复位面板再重试整段初始化。这里采用 .401 已有的单次传输重试机制，不移植 GPIO 复位循环。

[SM8750 副链路时钟保存与恢复](https://github.com/h0cheung/tb322fc-linux/blob/4f0310aad9d349de3aebccfdc0d24612b795d7e9/patches/freedom/0013-dsi-sm8750-restore-bonded-slave.patch)和[先停副链路再停主链路](https://github.com/h0cheung/tb322fc-linux/blob/4f0310aad9d349de3aebccfdc0d24612b795d7e9/patches/freedom/0014-dsi-elden-stop-slave-first.patch)属于 Linux 主机和 PHY 层的修复。本次没有修改 Windows 闭源驱动内部的时钟、电源域或 DSC PPS 流程。即使配置生效，若主机恢复时没有重新发包或时钟未恢复，仍可能黑屏。

## 改了什么

从这台平板读取的注册表覆盖片段是 Original.xml。它使用多段 XML 标签，保留原始 LF、无 BOM、无末尾换行。Wake-r1.xml 只变动三个字段。可直接审阅 [changes.diff](changes.diff)。

| 项目 | 原来的值 | r1 |
| --- | --- | --- |
| DSIInitSequence | 直接从 39 FF 20 开始，退出睡眠等待 105 ms，开显示后等待 40 ms | 加入 FD 03 显式选双路，退出睡眠后等待 120 ms，开显示后仍等待 40 ms |
| DSITermSequence | ACPI 有 05 28、05 10，无显式延时，注册表没有覆盖 | 关显示后等待 20 ms，再进入面板睡眠并等待 80 ms |
| DSITransferRetryCntr | 固件和覆盖片段均未指定，实际默认值未知 | 显式设为 2，单次传输失败最多再试两次 |

开关屏序列取自本机联想 3K 引导 XML。Android 和同款 Linux 参考用 105 ms，r1 采用联想引导配置的较长等待。ACPI 中已有 LP11 和 00 01 控制器映射，双路默认掩码也可能已是 3。FD 03 是显式指定，不能据此推断原来只有一侧工作。没有改刷新率、位时钟、DSC 参数、DSIFlags、DisplayResetInfo、背光、触摸或 EFI。没有安装筛选驱动、证书或开机任务。

## 后续验证与回退

以下操作留到允许正式测试时。脚本不会主动重载设备、关屏、睡眠或重启。Stage 是持久化注册表写入，可能影响显卡下次加载，存在开机黑屏风险。先保存工作并确认 SSH 和离线救援可用，避开其他显示驱动调试。保留完整解压目录和电脑上的原件。

- 在平板原生 ARM64 Windows PowerShell 中运行 `.\Panel.ps1`，默认 Check 仅读取。会核对机型、DSDT、GPU 驱动和平台扩展文件哈希、原配置与候选配置。匹配失败时重新采集分析，勿强制覆盖。
- 另获测试许可后才可在管理员终端使用 `.\Panel.ps1 -Action Stage`。只更新当前显卡的 `Miniport\DISPLAY\Config\_ROM` 并读回。再次执行 Stage 不重复写入。注册表读回仅说明已保存。何时重新加载及何时验证关屏需另行决定。
- 待允许后，优先做一次短时系统关屏与唤醒，人工确认左右两半均有完整图像、无闪屏或花屏、刷新率仍为 120 Hz、触摸和亮度正常。通过后再考虑真正的 S0 待机和多轮验证。出现黑屏立即停止重复尝试。只读日志和远程连接正常都不能代替看屏幕。
- 在线回退用管理员 PowerShell 运行 `.\Panel.ps1 -Action Restore`。只会把与 r1 完全一致的值换回原件。回退不强制刷新当前屏幕，也不保证立刻恢复显示。
- 若只能离线恢复，在救援电脑上确认目标是**平板的离线 Windows 分区**，将该分区的 `Windows\System32\config\SYSTEM` 单独挂到 `HKLM\Y700DsiOffline`，再运行 `.\Panel.ps1 -Action RestoreOffline`。脚本按 Select\Current 选择 ControlSet，只还原精确匹配 r1 的配置。完成后卸载该离线配置单元。不要把本机 SYSTEM 当成平板。脚本不自行挂载，也不假定旧盘符仍为 E 盘。

## 如何判别下一步

在电脑上对已复制的这版 QCDX 原始 WPP 文件执行 `python decode_dsi.py trace.etl --json`。只解析与本项目匹配的未压缩 .401 消息头。记录顺序使用原始 QPC，不把计数误当毫秒。每路写入的状态和命令只用于辅助定位。启动 ETL 曾到达 32 MiB 上限，正式测试前需确认采集时间覆盖关屏和唤醒，并检查是否丢事件。

- 若没有 0x05 类型的 28、10、11、29，先确认跟踪窗口、级别、格式和容量。只有模式事件时，无法判断是否执行了初始化。
- 若有写入错误或一条链路独有错误，先查出错时点、双路同步和复位条件。重试计数字段保留原始值，不用它推断实际重试次数。
- 若完整重新发包且返回成功但面板仍黑，优先排查双路 PHY 分频和时钟源、面板电源/复位、DSC 和扫描输出。不要盲目增加延时或直接写 GPIO98。

## 本地复现

在原工程根目录运行 `python -B display_dsi/build.py`、`python -B display_dsi/test_dsi.py` 和 `powershell.exe -NoProfile -File .\display_dsi\test_panel.ps1`。生成 ZIP 使用 `python -B display_dsi/build.py --pack`。构建器锁定本机安装包、DSDT 原始 AML、联想原厂面板文件和 Android DTSI。验证时直接拼接两页 ACPI Buffer，分页点落在 39 B3 40 中间。测试用 Capstone 只读核对 .401 的命令分派代码。没有改写 SYS 或 AML。PowerShell 测试在独立进程中模拟注册表。压缩包不含显卡二进制、SSH 凭据或第三方源码。
