# Y700 TrEE 联合启动诊断 5392.42.0.7

适用本机 Lenovo Legion Y700 Gen 4，ACPI 设备 QCOMF10D，Windows ARM64。基于项目 Y700TrEE 源码构建。只更新 TrEE 的诊断记录，保留 PIL 防蓝屏版、显示配置和现有测试证书。没有新增自动任务、硬件探测、强制重试或启动修复。日志增大可能影响启动时序。

## 采集与读取

沿用平板 C:\Y700AuxOS\tree_pre_smc.txt。每次驱动初始化后的前 96 个请求中，为下列目标在原 POST 同一次追加中写一条 PAS1 记录。写文件时已释放 SmcMutex。没有逐次轮询落盘，也不保存固件缓冲区。诊断累计到每个请求完成，若在返回或写盘前崩溃，记录可能不完整。

- ADSP、CDSP 及其 DTB，PAS 编号依次为 1、18、36、37。图形固件 PAS 为 13。覆盖元数据 0x02000201、重定位 0x02000202、认证及复位 0x02000205。
- GPU 初始化 0x02002801，参数为 11。保留 0x02002001 作为时序对照，这一查询返回 -1 在正常启动时也出现。
- 手动重启后的复查先比对 TrEE 的绑定 INF、服务运行文件哈希和启动记录，再检查 ADSP、CDSP、GPU 与屏幕。不要依靠设备描述判定实际版本。将日志取回电脑，运行 `python -B read_trace.py tree_pre_smc.txt`，可选 --json、--group 组号或 --require-new。最后一个选项要求正常启动的四个阶段都有新记录，失败启动应该先去掉该选项读取已有部分。组号按 PRE #01 分段，与系统启动号分开核对。

## 字段

原始 PAS1 行的数字均为十六进制。first_order 和 order 是持锁下的首次和末次次序。first100ns 是首次等待互斥锁前时间，start100ns 是末次持锁开始时间，elapsed100ns 为末次处理耗时，total100ns 包括排队、轮询和忙等待，不含这次日志文件写入。

- first_raw 保存首次主请求经过中断处理后的 X0。raw、x1、x2、x3 保存最后一次主请求或恢复调用的固件返回，delivered 为交给上层的 X0。记录保留第一次及末次状态和计数，未逐条保存中间尝试的寄存器值。
- tries 是外层实际尝试次数，retries 为首次以外的尝试次数，busy 为收到忙的次数。例子是持续忙可有 20 次尝试、19 次重试、20 次忙。irq 和 poll_irq 分开记录主请求与轮询的中断次数。
- sleeps 和 resumes 为进入等待及实际发起恢复的次数。wq、call 是末次等待目标和调用上下文。polls 与 poll_x0 分别为轮询次数及末次查询 X0。seen、flags、more 保留最近一次成功查询的三个字段，仅 match 加 miss 非零时有效。match、miss、poll_err、poll_limit 为匹配、不匹配、轮询错误、轮询中断达上限次数。
- 重点看 result。direct 和 resume 分别来自直接返回和恢复调用。interrupt-limit、wait-timeout、wait-round-limit、busy-limit 来自本地上限或超时。固件原始值和驱动的最终值需分开判断。

## 备份和回退

平板目录 C:\Y700AuxOS\TrEE-0007-12019 中的 backup.zip 为更新前快照，含原版 oem62.inf 导出包、SYSTEM 和 DriverDatabase 子树、设备和服务注册表等私有资料，另有电脑端备份。原版 INF 的实际 DriverVer 为 5392.042.0.5，原系统类键曾显示 5392.42.0.2，原 SYS 的 SHA-256 为 809B123F391AC971F46D1372265F5A7ADF6214E7E260DC8C1128492B4E22C902。

新包只通过 Windows 的 DiInstallDriverW 和 DIIRFLAG_INSTALL_AS_SET 延迟提交。不要在当前会话中热重载 TrEE。需恢复时先确认故障时的驱动仓库、绑定和影像，保留旧包。若无法启动，先备份离线卷的最新状态和日志，在已确认的平板 Windows 离线卷仅处理确认为本次 5392.42.0.7 的新增包，核对旧版仍保留。不要将平板注册表导入电脑、覆盖整个 SYSTEM，或删除其他高通设备驱动。
