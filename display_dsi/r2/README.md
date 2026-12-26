# Y700 四代 · AuxiliaryOS 内屏关屏时序 r2

适配 Lenovo Legion Y700 Gen 4 / SM8750，Adreno 830 32.0.141.401。此包只含面板配置和回退工具，不含显卡、PIL、TrEE 或固件更新。目标是避免面板还没完成关显示与进入睡眠的过程，链路就停止工作。实际黑屏原因和修复效果仍需实机验证。

## 唯一变化

以本机回退后稳定的 Original.xml 为基线，仅在 DSIInitSequence 后插入一段 DSITermSequence。保留现有 ACPI 的 05 28 和 05 10，沿用联想 3K 面板引导 XML 的等待时序。05 28 之后的 FF 14 表示等待 20 ms，05 10 之后的 FF 50 表示等待 80 ms。参见 [配置差异](changes.diff)。

开机初始化段连同首尾标签共 527 字节，SHA-256 为 b09616141854bcecd50431488bcfa3d5871db1f76de5fa90a0e73be38bbc7623。保持 05 11 / FF 69 / 05 29 / FF 28，未加 FD 03 或 DSITransferRetryCntr。没有改变 120 Hz、DSC、复位、背光和侧键策略。此改动不处理双路 PHY 时钟或供电恢复。

## 状态与回退

- 运行 `.\Panel.ps1 -Action Check` 只读检查当前显卡和注册表配置。Stage 只写入显卡的 Miniport\DISPLAY\Config\_ROM，并读回验证，不主动重新加载设备或改变电源状态。已写入的机器无需重复执行。
- 若需回退，在平板管理员原生 ARM64 PowerShell 中运行 `.\Panel.ps1 -Action Restore`。脚本仅对本版精确匹配的 _ROM 还原原件，不自动重启。
- 如无法开机，通过 AuxOS 导出平板的 Windows 分区，确认正确离线卷并另存故障日志、SYSTEM 及其事务日志。仅将平板的离线 SYSTEM 挂载为 HKLM\Y700DsiOffline，在电脑管理员 PowerShell 运行此目录的 `.\Panel.ps1 -Action RestoreOffline`，确认成功后卸载该配置单元，刷新并安全卸载分区。不要使用 r1 的回退脚本，不要直接双击导出的 .reg，也不要默认覆盖整套注册表。
- 必须在手动重启后另行核实显示和 ADSP 是否正常，再安排关屏与睡眠测试。只关背光的侧键不会走完整关屏流程，不能证明 r2 生效。即使开机正常也需分别确认唤醒后内屏两半都有图像。

此包不包含平板私有备份。备份在平板部署目录及电脑的本次部署记录目录中单独保存。
