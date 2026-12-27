# Y700PanelPulse · SM8750 内屏只读计时

实机结论 · 交互时间轴

## 工作范围

亮屏自检和手动睡眠对照使用同一个驱动。新驱动不替换 `Y700PanelSense`，不修改或挂接显卡，也不操作 DSI、I²C、GPIO 方向、输出或中断。仅限已核对的本机 Y700 Gen4、AuxiliaryOS DP、.401 和 r4。不要将其作为常驻服务。只读访问其他驱动拥有的 MMIO 仍有风险。

启动脚本核对启动号、机型、DSDT、显示配置、显卡、TLMM 驱动、缓存背光、签名及原始镜像摘要。服务需要手动启动，且只有在新的易失子键中存在 15 秒内的单次请求时才会工作。驱动在映射前消费请求。一个工作线程在 PASSIVE_LEVEL 等待可取消的高分辨率计时器。每组只读 98、161、72、73、88 对应的 CFG 与 IN_OUT。映射请求长度各 8 字节，保护为 `PAGE_READONLY | PAGE_NOCACHE`。不向调用方提供地址或寄存器选择。不设置系统电源请求，不触发睡眠或重启。高频计时可影响待机深度。

自检上限为 2 秒，正式记录最多 240 秒或 262,144 组，最多 512 组不同的连续状态。停止信号优先于计时器。工作线程先停止计时器、释放各页，再把结果分成 32 KiB 块提交到本服务的易失子键，释放内存并退出。停止服务时等待线程结束。读取溢出、记录饱和、文件哈希不符、混合启动或时间线错位均不得用作排除脉冲的证据。

## 离线复核

下列命令在本项目根目录执行，不会连接或改变平板。

```powershell
python.exe -B -X utf8 display_dsi/diag/pulse/check_image.py
python.exe -B -X utf8 display_dsi/diag/pulse/test_pulse.py
python.exe -B -X utf8 display_dsi/diag/pulse/replay.py
python.exe -B -X utf8 display_dsi/diag/pulse/timeline.py
```

- `capture.h` 和 `Y700PanelPulse.c` 提供固定引脚采集与 WDM 生命周期。`test.c` 在只读模拟页上运行真实采集逻辑，模拟注册表、计时、提前卸载、写报告失败、饱和及 11/1/3 ms 的输入。模拟环境不验证真实并发或板级电气安全。
- `compile.sh` 从 WSL AOSP 调用 Clang 和 GCC。`build.ps1` 在电脑上完成链接与项目测试签名。`verify.sh`、`check_image.py` 校验签名、代码段、内核导入、屏障与映射参数。不同编译器产生不同机器码时须重新核查。重新签名可能改变文件摘要，装机版本单独保存在 `out/dsi-work/pulse-12946/installed`。
- `replay.py` 读取 `out/dsi-work/pulse-12946/private` 下的原始数据和同目录上一级的日志。输出时间窗口、原始逐样本电平、采样空隙、WPP 事件及 JSON。样本以 QPC 打点，第一次读取以后的时间由各次起点差累加。每条变化仅从其出现的样本号起生效，没有实测值的时间段不插值。`timeline.py` 仅针对当前这轮 12946，HTML 可离线打开。
- 二进制小端头为 64 字节 `<IIqqq6I8B`。随后为预留的 512 个 44 字节状态变化项 `<11I`，每项含起始索引和五对 CFG、IN_OUT。偏移 22592 起每组为 `<II`，分别是开始时间增量、这一组读取宽度，均为 19.2 MHz 计数。低脉冲可排除的条件是窗口内所有完整观察的输入与锁存都为高、GPIO 输出启用、保守间隔上界严格小于目标脉宽，且窗口本身足够长。

## 当前安装

平板 `Y700PanelPulse` 已停止，Start 为 3，两个易失键在重启后已清除。已签名驱动 SHA-256 为 `5418743A1FD8531CBD1EE04FCD0628945F5C2E80EA6B6F0F4FB00F1F1B0D1085`。本轮已结束，不会自动再测。

脚本 `Pulse.ps1` 的 Check 和 Install 用于全新安装，Status 可查看既有服务。SelfTest、StartWake、StopWake 是分开的显式操作。正式启动前还需匹配自检报告摘要。每次新的验证都要先确认窗口及恢复方式。Remove 仅在本机、驱动已停、路径和签名哈希相符时删除此服务及系统驱动副本，保留采集文件。本轮没有执行移除。
