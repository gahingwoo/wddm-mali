# 值得改的设置

[English](user-settings.md) | 简体中文

默认值适合大多数人。下面是有理由去改的几项。

| 设置 | 值 | 板子的 `<id>` | 作用 |
|---|---|---|---|
| `HdmiHpd` | 3 | `RKCP7402` | TaishanPi 3M 接着 DSI 屏时：插上 HDMI 显示器，桌面就转到它上面，也有声音 |
| `HdmiDuplicate` | 1 | `RKCP7402`、`RKCP7410` | DSI 屏可以用 Win+P 的“复制”。TaishanPi 3M 还要设 `HdmiHpd` 3 和 `HdmiExtend` 1，那块板子上还没测过。TaishanPi 4M 默认已打开 |
| `Displays4` | 0 | `RKCP7410` | TaishanPi 4M：多屏出问题时用它，退回到同时只用一个 HDMI 口 |
| `UsbcDp` | 1 或 2 | `RKCP7410` | TaishanPi 4M：USB-C 接显示器；1 要在上电前插好，2 可以随时插（固件要比 v1.1-tspi4m.1 新） |
| `UmdVideo10Bit` | 1 | `RKCP7402`、`RKCP7410` | 用芯片解码 10 bit 的 HEVC、VP9、AV1 视频。TaishanPi 4M 测过，RK3576 的板子还没有 |
| `UmdVideoProcessor` | 1 | `RKCP7402`、`RKCP7410` | 浏览器或播放器让驱动转换视频颜色时更准确，mpv 的 `d3d11vpp` 滤镜也能用。没有上板测试过 |
| `UmdGlVersion` | 31 | `RKCP7410` | TaishanPi 4M：所有程序退回 OpenGL 3.1，给在 4.0 下有问题的程序用（[OpenGL](OPENGL.zh-CN.md)） |
| `GpuDvfsPreset` | 3 | `RKCP7410` | TaishanPi 4M：GPU 更凉、更慢（最高 594 MHz）。没有上板测试过 |

以管理员身份打开命令提示符来设置，然后重启：

    reg add "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\<id>\0\Device Parameters" /v <设置> /t REG_DWORD /d <值> /f

恢复默认，然后重启：

    reg delete "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\<id>\0\Device Parameters" /v <设置> /f

TaishanPi 4M 的几项需要 0.9.0 或更新的驱动包。其余用于测试和开发：[全部设置](dev/SETTINGS.md)（英文）。
