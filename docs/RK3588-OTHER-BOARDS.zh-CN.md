# 在其他 RK3588 板子上用 maliwddm

[English](RK3588-OTHER-BOARDS.md) | 简体中文

写给手上有 RK3588 或 RK3588S 板子（Orange Pi 5、ROCK 5B、NanoPC-T6 等）的人。需要我们的固件（第 2 步）和 Windows 11。驱动已支持 RK3588 的 GPU，我们只在 TaishanPi 4M（Windows 11 26H2）上测试；Orange Pi 5 Pro 的固件由一位贡献者加入，他反馈在 Windows 11 25H2 上能正常使用。动手前先备份，并确认自己能把原来的固件写回去。

## 你的板子上大概能用什么

这些是从固件源码和驱动推出来的，没有实测：只有 TaishanPi 4M 完整跑过。如果你在别的板子上试了，不管能不能用，都请填一份简短的[板子报告](https://github.com/gahingwoo/wddm-mali/issues/new?template=board_report.yml)。

edk2-rk3588 能编译的板子都一样的部分：

| 部件 | 驱动 |
|---|---|
| USB 3 | Windows 自带 |
| SATA | 没有。worproject 的说明是：在这颗芯片上，Windows 用自带的 SATA 驱动会在启动时卡住 |
| NVMe | Windows 自带，但这个驱动在 RK3588 上可能卡死，第 3 步也不会装别的驱动。Windows 卡死时，把固件设置里的 "NVMe in Windows" 设为 "Disabled"，Windows 就会在没有这块盘的情况下启动 |
| USB 2.0 口 | 第 3 步，Windows 11 24H2 起；更早的版本用 worproject 的 |
| SD、eMMC、GPIO、I2C | [worproject 的驱动](https://github.com/worproject/Rockchip-Windows-Drivers) |
| GPU | 第 3 步 |
| 视频解码 | 第 3 步 |
| NPU | 第 3 步，只在第 2 步列出的板子上有。只能运行语言模型 |
| HDMI 声音 | 固件只在 Orange Pi 5 Pro 和 TaishanPi 4M 上提供 |
| Wi-Fi、蓝牙 | 网卡厂商的 ARM64 驱动（如果有） |
| 风扇、按键、LED | 没有驱动：固件没有描述它们 |

不一样的部分。"worproject" 表示用它的驱动；"PCIe 芯片" 在 Windows 没有自带驱动时要装芯片厂商的 ARM64 驱动：

| 板子 | 以太网 | 模拟音频 |
|---|---|---|
| AIO-3588Q、H88K、Orange Pi 5、R58X、ROC-RK3588S-PC、Station M3 | worproject | worproject |
| ITX-3588J、NanoPi M6、R6C 和 R6S、PowerStation 6、R58 Mini | worproject | 无 |
| ROCK 5A | worproject | 没有驱动（ES8316） |
| ROCK 5B、5B+、5 ITX | PCIe 芯片 | 没有驱动（ES8316） |
| Orange Pi 5 Plus、Indiedroid Nova | PCIe 芯片 | worproject |
| Orange Pi 5 Pro、NanoPC-T6、CM3588 NAS、Blade 3 | PCIe 芯片 | 无 |
| Edge2 | 无 | 没有驱动（ES8316） |
| Fydetab Duo | 无 | worproject |

Fydetab Duo 的屏幕是压缩（DSC）屏，这个驱动从没在这种屏上跑过。在它上面安装之前，先准备好退路（第 6 步）。

## 1. 固件要提供什么

第 2 步的固件都已具备。这一节是给用其他固件的人看的。

| 用途 | 需要 | 没有的话 |
|---|---|---|
| GPU（必需） | ACPI 设备 `GPU0`，`_HID` 为 `RKCP7410`；开机时给 GPU 上电并打开时钟；设置项 "Windows graphics driver" | Windows 里没有可装驱动的设备，或者 GPU 起不来 |
| 显示（必需） | 进 Windows 时固件已经在一个 HDMI 口上出图 | 如果画面在 USB-C DisplayPort 上，就没有 HDMI 热插拔和分辨率切换 |
| GPU 温度 | 固件启动 TSADC | GPU 停在固件设的 300 MHz |
| 视频解码（可选） | `\_SB.VDEC`（`RKCP0381`）和 `\_SB.AV1D`（`RKCP0981`），设置项 "Video decoder (experimental)" | 视频由 CPU 解码 |
| NPU（可选） | `\_SB.NPU0`（`RKCP3588`），设置项 "NPU (experimental)" | 没有 NPU。本驱动不用它，用它的是 [woa-rockchip-npu](https://github.com/gahingwoo/woa-rockchip-npu) |

上游的 PR [#306](https://github.com/edk2-porting/edk2-rk3588/pull/306)（GPU）和 [#305](https://github.com/edk2-porting/edk2-rk3588/pull/305)（NPU）到 2026-12-22 还没有合并，里面也没有视频解码和 TSADC 的代码。固件没有 TSADC 代码时，驱动会保持固件设的 GPU 频率（300 MHz）；0.8.0 和 0.8.1 的驱动不会，要把 `GpuClkR88` 设为 0。

## 2. 下载你的板子的固件

[可以直接用于 Windows 的固件](https://github.com/gahingwoo/edk2-rk3588/blob/master/docs/boards.zh-CN.md)这一页列出了支持的板子、每个固件有什么、在哪里下载、怎样刷写。不用自己编译，也不用另外打开什么。

- 只能用自己板子的固件，不同板子的电压可能不同。列表里没有的板子要先自己移植。
- 除了 TaishanPi 4M，其他板子的固件我们没有在板子上运行过。刷写之前，请先确认自己能把原来的固件写回去。
- 只有主线 Linux 设备树写明了 NPU 供电芯片的板子才打开 NPU。其他板子没有打开的原因，表格里都有说明。

在固件设置的 *Device Manager* > *Rockchip Platform Configuration* > *ACPI / Device Tree* 里，"Config Table Mode" 要是 "ACPI" 或 "Both"，显卡驱动、视频解码和 NPU 的选项要打开。默认就是这样；以前保存过的设置会保留，关掉的也保持关闭。"Duplicate Primary Display" 保持关闭：驱动只接管一个输出。

### 也可以自己编译

```
git clone --recursive https://github.com/gahingwoo/edk2-rk3588.git
cd edk2-rk3588
./build.sh --device rock-5b --release Release
```

`--device` 后面是 `configs/` 里你的板子的文件名。按 edk2-rk3588 的 README 刷入 `RK3588_NOR_FLASH.img`。

要给没有 NPU 的板子加上 NPU，必须先弄清它的稳压器 `vdd_npu_s0`：写错会改到别的电压。[config.toml](https://github.com/gahingwoo/edk2-rk3588/blob/master/tests/fwcheck/config.toml) 的末尾写着每块板子还缺什么，[测试](https://github.com/gahingwoo/edk2-rk3588/blob/master/tests/README.md)会检查你加的内容。

## 3. 安装驱动

需要 ARM64 的 Windows 11，关闭 Secure Boot。开始之前，确认自己能进 WinRE 或能用 WinPE U 盘启动（第 6 步）。

从 [woa-rockchip 的最新正式版](https://github.com/gahingwoo/woa-rockchip/releases/latest)下载驱动包（0.9.0 或更新）。解压后让板子联网（要下载 GPU 的固件），在该目录里打开管理员命令提示符：

```
install.cmd /online rk3588
shutdown /r /t 0
```

它先检查 Windows 和固件。缺什么（例如测试签名）就告诉你怎么做，并且不做任何改动；照做后再运行一次。它安装 GPU、视频解码、NPU 和 USB 2.0 口的驱动（USB 2.0 口从 24H2 起；更早的版本上这些口只能接 USB 1.1 设备），不动 worproject 的驱动。固件选项没打开的驱动会先等着，打开后自动装上。

不要用 `tspi4m` 这个板子 ID：那份列表是给 4M 自己的硬件用的。[装了什么、为什么](https://github.com/gahingwoo/woa-rockchip/blob/main/tools/rk3576-drivers/README.zh-CN.md)。

## 4. 检查

- 设备管理器的"显示适配器"里有 "Rockchip RK3588 Mali-G610 (WDDM)"，状态正常。
- 驱动的跟踪值：

  ```
  reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7410\0\Device Parameters\maliwddm"
  ```

| 值 | 正常 | 不正常时 |
|---|---|---|
| `Started`、`GpuUp` | 1 | `GpuUp` 是错误码。检查固件设置里的 "Windows graphics driver" |
| `CsfFirmwareOpen`、`CsfStart` | 0 | 检查 `C:\Windows\System32\drivers` 里有没有 `mali_csffw.bin` |
| `CsfJobs` | 拖动窗口时增加 | 不是 Mali 在绘制 |
| `R88_Off` | 0 | HDMI 热插拔没有启用：3 表示固件点亮的既不是 HDMI 也不是 DSI 屏，其余见 [HDMI-HPD.md](dev/HDMI-HPD.md#rk3588-taishanpi-4m) |
| `TsadcMapped` | 1 | 没有 GPU 温度：驱动会自己保持固件设的 GPU 频率 |

然后试试：拔插 HDMI、改分辨率、播放视频、运行游戏或 FurMark 几分钟。所有开关见 [SETTINGS.md](dev/SETTINGS.md) 和 [G610-M4.md](dev/G610-M4.md#settings-and-trace)。

## 5. 反馈

能用，或者大部分能用：填一份简短的[板子报告](https://github.com/gahingwoo/wddm-mali/issues/new?template=board_report.yml)，不用附日志。

出了问题：提[问题报告](https://github.com/gahingwoo/wddm-mali/issues/new?template=bug_report.yml)，附上出问题那次启动的跟踪值，下次启动会清掉它：

```
reg export "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7410\0\Device Parameters\maliwddm" "%USERPROFILE%\Desktop\maliwddm-trace.txt" /y
```

提交修改见 [CONTRIBUTING.md](../CONTRIBUTING.md)。固件的修改请提到 edk2-rk3588，不要提到这里。

## 6. 一直黑屏怎么办

等两分钟，然后强制断电。几次启动失败后 Windows 会进入自动修复：疑难解答 > 高级选项 > 命令提示符。用 WinPE U 盘也可以。先找到 Windows 所在的盘符（不一定是 `C:`），保存跟踪值，再停用驱动：

```
reg load HKLM\S C:\Windows\System32\config\SYSTEM
reg export "HKLM\S\ControlSet001\Enum\ACPI\RKCP7410\0\Device Parameters\maliwddm" C:\maliwddm-trace.txt /y
reg add HKLM\S\ControlSet001\Services\maliwddm /v Start /t REG_DWORD /d 4 /f
reg unload HKLM\S
```

重启后 Windows 会重新通过 Basic Display 使用固件的画面。不要靠反复重启碰运气：在 RK3588 上，启动失败多少次驱动都不会自己换别的模式。

要删除第 3 步装的全部东西，用同一个包运行下面的命令，然后重启：

```
install.cmd /uninstall rk3588
```

先保存好工作，卸载后马上重启。驱动是在桌面运行时卸掉的，这次关机可能卡住：如果“正在重新启动”超过十分钟，就按 RESET 或断电再上电。

如果进 Windows 之前就没有画面，问题在固件：刷回原来的镜像。
