# Y700 四代内屏唤醒实验 r5A

适用于 TB322FU、AuxiliaryOS DP、Adreno 830 32.0.141.401 与 r4 面板配置。[下载 r5A 开发包](https://github.com/miaoyu114514-coder/Y700-Win11/releases/download/drivers-20261227/Y700-Gen4-Display-r5A-Lab.zip)

> [!WARNING]
> **系统睡眠后仍可能无法唤醒。** 普通显示驱动请使用[原版 .401 与 Y700 扩展](https://github.com/miaoyu114514-coder/Y700-Win11/releases/download/auxos-dp-20261226/Y700-Gen4-Adreno830-401.zip)。r5A 是单独的实验运行文件集，不含自动安装程序。不要用测试 SYS 覆盖 DriverStore 或原有驱动包。

## 文件布局

早期 r5 的内核驱动找不到同级目录的面板扩展，开机出现 Code 31 和黑屏。r5A 保留同一份签名 SYS，修正了运行目录。基础配置与内核驱动同目录，扩展位于旁边的独立目录。32 个配套文件、1 个内核驱动和 1 个扩展构成 r5A 的 34 个文件。监听服务单独放置。

```text
Y700DsiR5A/
├─ qcdx8750.inf_arm64_942a22ee4fb54de2/
│  ├─ qcdxkm8750.sys
│  ├─ qcdxkmbase8750.bin
│  └─ 其余 31 个运行文件
└─ qcom_qcdxext.inf_arm64_c1939533930603f4/
   └─ qcdxkmext8750_piano.bin
Y700DsiR5-13151/
└─ Y700R5Epoch.exe
```

## 验证范围

[监听服务 v2](Epoch2.c) 订阅内核电源事件 506。[面板逻辑](../r5/PanelR5.c) 要求本轮关屏记录和待机事件一致，才会在两路 DSI 初始化前尝试复位。开发机曾正常启动到 1904 × 3040、120 Hz。待机复测收到进入事件，未确认退出事件、双路 DSI 恢复或 GPIO 98 的实际脉宽。短按侧键熄灭背光与系统待机是两个不同的操作。

[路径回放](../r5/verify_layout.py) 验证原版、早期错误布局和 r5A 的文件查找结果。[监听服务测试](test_epoch2.py) 以 13 组模拟事件核对有效、过期、错误和超时等情况。驱动和服务以测试证书签名。实机部署脚本、注册表备份以及跟踪数据未公开。
