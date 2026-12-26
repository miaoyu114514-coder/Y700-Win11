# Lenovo Y700 四代 TB322FU 内置双扬声器

## AuxiliaryOS 开流时序更新 0.1.4.1

实测包 · 实机记录 · [使用说明](auxos/README.md)

0.1.4.1 已在平板上启用。改为由 GLINK 回包唤醒独立 PCM 线程。新旧版本各三次静音开流，旧版出现的长间隔和密集补包在新版对照中没有再出现。用户复试听感正常。首包事件 38、41 仍有记录，若再复现请按事件发生时间复查。

## AuxiliaryOS 双扬声器日常播放 0.1.4.0

签名包 · 实机验证 · [启用和关闭方法](auxos/README.md) · 本地回归

已在 Y700 四代启用普通 Windows 双声道播放。低音量持续播放 70 秒、12 次独立启停、系统音量和静音及 WASAPI 单侧输出均已验证。日常播放与一次性测试授权分开。仅使用当前 AuxiliaryOS 的原生 qcGLINK 和 qcsmmu，不混用旧 WOA 的电量或 Wi-Fi 驱动。

0.1.3.0 验证了静音 PCM 和左右实际方向，0.1.2.1 验证了控制通道。以下命令重建当前驱动，每次生成新测试证书，打包工具拒绝覆盖已有归档。

~~~powershell
.\audio\build.ps1 -Aux
wsl.exe -d AOSP -u root -- bash audio/tests/run.sh | Tee-Object out/audio-work/auxos/tests.log
powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File .\audio\tests\aux_results.ps1 | Set-Content out/audio-work/auxos/permit.log -Encoding ascii
python.exe -B audio/package_pair.py --aux
~~~

## 旧 WOA 引导的候选版 0.1.1.6（不适用 AuxiliaryOS）

[离线包说明](PAIR.md) · 旧版故障分析 · 本地测试

扬声器 0.1.1.6 和 Wi-Fi 0.3.1.1 配套，沿用现有电量驱动 0.2.1.0。只使用新版 Test-Stereo.ps1。当前仅限文件准备，尚未上机，保持平板 Y700Speaker 禁用。所有旧版脚本和压缩包均不得用于实机播放。

本地运行以下构建步骤。输出在 out/audio-work/stereo-0116，PDB 与旧版本分开保存。测试签名每次重建都会变化。打包工具拒绝覆盖已有归档。构建沿用下文列出的 WSL、WDK 和 Wi-Fi 对象文件，并使用 Python 的 cryptography 与 asn1crypto 做离线检查。

```powershell
.\audio\build.ps1 -Pair
wsl.exe -d AOSP -u root -- bash audio/tests/run.sh | Tee-Object out/audio-work/stereo-0116/tests.log
powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File .\audio\tests\permit.ps1 | Set-Content out/audio-work/stereo-0116/permit.log -Encoding ascii
python.exe -B audio/package_pair.py
```

## 此前的测试记录和原版流程（已暂停）

## 2026 年 12 月 24 日的实机进度

Windows 11 ARM64 已识别内置扬声器，静音测试通过。当前未验证 DSP 实际输出、两侧声音、左右物理方位、音量曲线、功放温升和睡眠恢复。`EnablePlayback=0` 时不会打开功放。请先完成配套驱动切换和重启，再做 DSP 测试。所有脚本均不修改 EFI、BCD、分区或充电策略，也不会主动重启系统。

| 设备 | 实机已完成 | 待验证 |
| --- | --- | --- |
| `ROOT\Y700AUDIO` | ACX 扬声器端点可见，WASAPI 48 kHz 双声道，2 × 1920 字节。试验版 0.1.1.3 通过静音测试 | 0.1.1.4 已选中，PnP 提示重启完成更新。旧驱动可能仍在内存 |
| `ROOT\Y700BATTERY` | 0.2.0.2 正常采样，0.2.1.0 已入驱动库 | 新版在同一个 GLINK 实例上收发电池和音频消息 |
| `ACPI\YLEN7003` | 0.3.0.2 正常联网，0.3.1.0 已入驱动库 | 新版由已有的 SMMU 资源所有者分配音频专用 64 KiB DMA 区 |

真实播放使用 `adsp_apps`，通过 APM 和 PRM 配置 AudioReach。Windows 输入是 16 位立体声，DSP 流按同机方案复制为 L/R/L/R，MFC 输出 2 × 32 位，secondary MI2S SD1，3.072 MHz。GPIO 4/5 是软件 I²C，121–124 是 MI2S。设备树和原厂 `sun_qrd_sku2` ACDB 指向 SD1。两个 AW88461 使用按通道区分的 ACF 配置。只有两侧 ID、寄存器、时钟和功放状态都符合要求才能解除静音。保留原版保护配置和额外硬件衰减，数字样本再限制到 1/8。当前只接受系统默认的 480 帧包，不支持其他低延迟周期、录音和硬件卸载。

## 平板上的工具

`C:\Y700Audio\stereo-0114` 已经部署本轮包，`C:\Y700Audio\backup-0111` 保存从该平板导出的原电量和无线驱动。该机限定的 `Tablet.ps1` 校验机型、版本、测试证书和部分哈希。它默认只查状态，切换和回退均未实机执行。测试驱动需要现有测试签名环境。请保留原版驱动和测试证书。

| `-Action` | 作用 |
| --- | --- |
| `Status` | 显示版本、设备、功放和 DSP 计数 |
| `Muted` | 验证静音功放配置与 Windows 回调。使用计时器模拟回执，不访问真实 DSP 音频通道 |
| `Switch` | 在平板本地切换电池、Wi-Fi 两个驱动。会断开 SSH，电量也可能暂时失效。保存工作并准备现场操作后再执行，完成后需重启 Windows 一次 |
| `CheckDSP` | 在切换后新启动的 Windows 上请求真实图和功放，向系统提交数字静音。完成后关闭测试开关。测试期间请停止其他音频应用，系统其他声音可能同时进入扬声器 |
| `Enable` | 仅本次开机通过 DSP 检查后才允许正常播放。先在低音量下用用户本地素材核对两侧 |
| `Off` | 关闭后续播放请求，正在播放的流还需停止 |
| `Restore` | 在平板本地按精确版本和哈希回退配套驱动，保留扬声器为关闭状态。完成后重启 Windows。若未切换则无需回退 |

两个测试模式在只有一个端点且没有运行中的依赖服务时刷新 Windows Audio，避免沿用失败会话。代码 52 表示 WASAPI 填入首个缓冲区后未达到最低提交进度。查看 `ResourceStep`、`BoardError`、`GraphError`、`StepFailed`、`DspStatus`、`PeriodsDone`、`SmmuFault` 和 `WindowPinned`。`WindowPinned=1` 时不要反复触发播放，记录现场再重启。Wi-Fi 或电量驱动曾另外升级时应重新核对源代码和兼容性。

## 可追溯的实现

- [Y700-macOS 的 TB322FU 功放代码](https://github.com/miaoyu114514-coder/Y700-macOS/blob/917f84359349d8ea928efa47267408c0a13eea2c/y700_av/amps.cpp) 和 [ACDB、ACF 与 SD1 适配](https://github.com/miaoyu114514-coder/Y700-macOS/blob/917f84359349d8ea928efa47267408c0a13eea2c/y700_av/build.py)。用 Git 远端 HEAD 对照本机同一提交，参考本机 `L:\Y700_MacOS\y700_av\stereo3_runtime.txt` 和 `device_info\live.dts`。沿用并适配该仓库的 GPR、AudioReach、AudioSequence、BitI2c 和 SMMU 模块，保留许可与来源。
- [微软 ACX AudioCodec 参考实现](https://github.com/microsoft/Windows-driver-samples/tree/bc620750290b6bd463a8168ade5e54255ab9cac7/audio/Acx/Samples) 用于核对端点、流、包、音量和静音回调。另核对了 [Project-SunUEFI](https://github.com/slwyts/Project-SunUEFI/tree/216a96351e8f22ed7a0e948fced6db9687151491/patches/linux/7.3) 的小米平板音频配置和 [nx789j-woa](https://github.com/devnotcc/nx789j-woa/tree/88cff07d949f2e22ee559b52350e5efbe1e26560) 的实现范围。未直接使用其他机型的功放配置。
- `battery/driver.c` 和 `battery/engine.*` 的共享通道由 `Y700_AUDIO_MUX` 宏控制，常规电池构建不启用。`wifi_variant.py` 只生成单独的 NDIS 源文件，沿用本机已验证的三个 Wi-Fi 对象文件。音频请求通过内核私有接口传递，用户态无法指定 DMA 地址或硬件寄存器。

## 在主机重建

在 `L:\Y700_Win11` 使用以下命令。构建依赖 WSL 的 `AOSP`、原厂 `stock.acf` 和 `stock.acdb`、WDK 26100、VS 链接器和 `out\wifi-work` 的原版对象文件。`profiles.py` 校验固件哈希，源文件无须复制到发布包。每次构建生成新的测试证书，签名后删除临时私钥。`Tablet.ps1` 仅匹配这次实机包，新构建需更新其中的证书、哈希与版本。已归档 ZIP 不会自动更新。

```powershell
wsl.exe -d AOSP -u root -- bash audio/tests/run.sh
.\audio\build.ps1
```
