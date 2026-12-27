# Y700 Gen 4 内屏诊断 · SM8750 / AuxiliaryOS DP / Adreno 830 .401

最新的唤醒瞬间复位与读回实测 · [限时记录器](pulse/README.md) · 交互时间轴


启动 12734 的一次额外唤醒采样使用了 `sense/AfterWake.ps1`，它绑定此前基线的哈希、启动号、唯一的 506/507 事件对和易失标记。检查时只读，明确选择睡醒后采样时才保存基线、采一轮并立即停止。它不触发睡眠或重启，已随启动号变化失效。原脚本 Baseline 的同一启动重复采样限制保持不变。离线复核可运行以下命令。

```powershell
python.exe -B -X utf8 display_dsi/diag/compare_wake.py
python.exe -B -X utf8 display_dsi/diag/test_wake_pair.py
```

本轮结论与实机读数 · 基线 CSV · 三次睡眠跟踪对照

## 电脑端复核

从 `项目根目录` 执行。下列命令只读取本地留档和生成分析文件，不会连接平板。需要项目里的 ARM64 驱动、ETL 和原厂设备树。当前环境使用 Python 3.12、Capstone 5.0.7 以及项目已有的 pefile。

```powershell
$work = 'out\dsi-work\wake-analysis'
python.exe -B -X utf8 display_dsi/diag/board.py
python.exe -B -X utf8 display_dsi/diag/kmd_401.py
python.exe -B -X utf8 display_dsi/diag/trace_401.py --archive $work
python.exe -B -X utf8 display_dsi/diag/sense/decode.py $work
python.exe -B -X utf8 display_dsi/diag/test_diag.py
python.exe -B -X utf8 display_dsi/diag/sense/check_image.py
```

- `board.py` 默认从同级项目 `L:\Y700_MacOS\device_info` 读取这台机器的 `live.dtb` 和 `dmesg.txt`。它按原厂主屏 phandle 找面板和管脚组，校验 ACPI、GPU0、实际选用的八项 PEP 数据。Android 和 Windows 各自使用自己的资源基址。AuxiliaryOS 设备树还包含 Xiaomi Piano 参考平台节点，不能直接拿这些节点推断联想的偏压接线。
- `trace_401.py --etl 某文件.etl` 仅用于本项目 .401 记录格式的一次完整关屏和恢复。按 64 KiB 缓冲区的有效范围逐记录解析，按 19.2 MHz QPC 排序，校验读写事件、线程、PPS、时钟和时序配置的完整性。另查采集工具的丢失计数。重复、多轮、不同记录格式或缺失证据会被拒绝，不能把缺失当成成功。
- `kmd_401.py` 固定 KMD 哈希，核对 ARM64 指令、调用目标、控制分支、GPIO 名称匹配、WPP GUID 和时钟表。它不对驱动做二进制修改。
- `sense/decode.py` 校验这次采集与随后缓存回读一致，分开显示输出使能、引脚输入和输出锁存。复用为其他功能、输出未使能、输入输出不一致均记作 `unconfirmed`。即使两位同时为 1，也无法用数字引脚代替模拟电压测量。

## 只读亮屏采样器

`sense/Y700PanelSense.c` 和 `sense/capture.h` 构成独立的按需启动 WDM 驱动。它没有设备对象、可传入物理地址的接口、过滤器、驻留线程、睡眠回调或中断处理程序。仅允许本机的 GPIO 98、161、72、73、88，各取 TLMM CFG 与 IN_OUT 两个 32 位字。映射保护为 `PAGE_READONLY | PAGE_NOCACHE`，申请长度 8 字节，内存管理器按页建立映射。驱动不写控制器，不读写 GPU 和 DSI，不发 I²C，不改引脚复用。对其他驱动管理的 MMIO 进行只读访问仍有平台风险，这个程序只供本机亮屏诊断。

Windows 管理脚本 `sense/Probe.ps1` 默认只做 Check。Install 要求此前无同名驱动和服务。Baseline 仅在机型、启动号、签名、哈希、DSDT、r4、当前显示模式、背光驱动缓存全部符合时，才会创建易失的 `OneShot` 子键。驱动要求服务启动类型为 3，先消费时效 15 秒的 Arm，最多读三组，以 QPC 记下实际时间。报告只在全部映射已经释放后写入本服务的易失子键，脚本随后停止服务。同一次启动中已有 OneShot 时拒绝再采。Status 只核对已停止的服务和缓存，不触发采样。脚本使用背光驱动的 `Y_STATUS`，不会写亮度。正常验证后留有停止的按需服务和已签名文件。该服务不会在下次开机自动采集。

[主机模拟测试](sense/test.c)对真实入口函数注入只读模拟页和假注册表，覆盖失败与清理。`sense/build.ps1` 仅在本机使用现有工具链和项目测试证书构建，产物在 `out\dsi-work\wake-analysis\probe`。重新签名会改变文件哈希，勿用重建件替代实测记录。`sense/check_image.py` 校验已审核版本的代码段、导入表和五组映射参数。新编译器或修改后的机器码需要重新检查。模拟版头文件禁止用于 Windows 构建。

## 在需要时移除本次采样器

本轮未执行移除。需要移除时，管理员在平板使用同目录脚本的 Remove，它会核对停用状态、镜像路径及原始哈希，并只删除这项内核服务与系统驱动副本。执行前将 `$bootId` 设为当时已确认的系统 Kernel-General 事件 12 的记录号。这个操作不触发采样，保留采集工作目录和电脑上的报告。

```powershell
$script = 'C:\Y700AuxOS\PanelSense-12734\Probe.ps1'
$imageHash = '369F7B9CE54260B8301E489DCAFFB3FB787852DA5DEDBF375A29E67D11315B56'
powershell.exe -NoProfile -NonInteractive -ExecutionPolicy RemoteSigned -File $script -Action Remove -ExpectedBoot $bootId -ExpectedHash $imageHash
```

当前版本只能记录亮屏下三个离散时点。不要把它当作跨睡眠记录器。下一轮若需查毫秒级复位和负压建立，优先用独立仪器或平台所有者提供的同步跟踪。
