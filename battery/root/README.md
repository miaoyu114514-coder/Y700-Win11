# Y700 TB322FU 电池驱动 · 免改引导版

这份包在联想 Y700 四代 SM8750P 的 Windows 11 ARM64 环境使用。驱动由 Windows 枚举为 `ROOT\Y700BATTERY`，功能驱动向即插即用管理器申请固定的三个地址范围，核验成功才连接固件。没有 EFI 文件。不要再叠加旧版电池 EFI 或 ACPI 电池驱动，不需要重装触控、背光、蓝牙和 Wi-Fi。

## 查看电量

双击 `Y700BatteryCheck.exe` 查看固件电量、Windows 电量、电压和供电状态。命令行使用 `.\Y700BatteryCheck.exe /quiet` 只写诊断文件。文件名为 `Y700-battery-时间-进程号.txt`。几秒内重复检查可能看到同一轮采样，约 10 秒刷新一次。`valid=1` 和递增的 `samples` 表示持续采样。`soc100=8000` 表示 80%。`online` 表示外部电源接入，`status` 的 1、2、3、4 依次为充电、放电、未充电、已满。

本版只读取电量和供电信息，不调充电功率或设置充电上限。没有估算实际 mWh、健康度或剩余运行时间。`ignored` 计数包含与当前查询无关的异步报文。单独增加不代表电量数据出错。出现 `LinkBusy` 或 `LinkLost` 时保留日志，避免反复重装或重启驱动来抢占共享队列。

## 初次部署记录

已正常工作的平板无需重复执行。以下供本机将来恢复时参考。只适用于已开启测试签名、有 `YLEN7001` 和 `YLEN7002` 且没有 `YLEN7004` 的 TB322FU。请先核对 `SanPolicy=4` 且 Disk 1–5 仍脱机只读。电池驱动为本地测试签名，未通过 WHQL。确认包可信后再考虑导入证书。仅在平板原生管理员 PowerShell 中使用。

本包公钥证书 SHA-256 为 `@CERT@`，指纹为 `@THUMB@`。先检查文件并确认匹配。

```powershell
Get-FileHash .\Y700-Test.cer -Algorithm SHA256
```

首次安装需要在本机 Root 及 TrustedPublisher 里信任这张测试证书。以下命令分步运行，任一步出错均停止。记录安装时分配的 oem 编号。注册程序只创建一个目标设备，已有节点时不再创建。

```powershell
Import-Certificate -FilePath .\Y700-Test.cer -CertStoreLocation Cert:\LocalMachine\Root
Import-Certificate -FilePath .\Y700-Test.cer -CertStoreLocation Cert:\LocalMachine\TrustedPublisher
pnputil /add-driver .\Battery\Y700Battery.inf
.\RegisterBattery.exe
pnputil /add-driver .\Battery\Y700Battery.inf /install
pnputil /enum-devices /deviceid ROOT\Y700BATTERY /resources
.\Y700BatteryCheck.exe
```

确认设备已启动，`ResourceStep` 为 700，检查程序显示 `Off`、`items=0xF`，且没有其他 ADSP 消息通道占用者后才启用。当前平板已启用。设置保留在本驱动专用注册表项，未改启动项。

```powershell
$key='HKLM:\SYSTEM\CurrentControlSet\Services\Y700BatteryRoot\Parameters'
Get-ItemProperty $key | Format-List ResourceStep,EnableMeter
New-ItemProperty $key -Name EnableMeter -Value 1 -PropertyType DWord -Force
Start-Sleep -Seconds 15
.\Y700BatteryCheck.exe
```

## 回退

先将同一项的 `EnableMeter` 设为 0 以阻止下次启动时自动采样，当前运行中的会话在设备移除时退出。核实设备实例和驱动发布名。先移除 `ROOT\Y700BATTERY\0000`，再删除对应的 `y700battery.inf` 驱动包。不要删除系统 `battery.inf` 或 `battc.sys`。

```powershell
pnputil /enum-devices /deviceid ROOT\Y700BATTERY /drivers
pnputil /remove-device 'ROOT\Y700BATTERY\0000'
pnputil /delete-driver oemNN.inf
```

将 `oemNN.inf` 替换为实际发布名。若仅为此测试导入了证书，移除它的两处信任。

```powershell
certutil -delstore TrustedPublisher @THUMB@
certutil -delstore Root @THUMB@
```
