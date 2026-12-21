# 在其他 RK3588 板子上用 maliwddm

[English](RK3588-OTHER-BOARDS.md) | 简体中文

写给手上有 RK3588 或 RK3588S 板子（Orange Pi 5、ROCK 5B、NanoPC-T6 等）的人，不用改固件源码。RK3588 支持仍在开发中。我们只在 TaishanPi 4M（Windows 11 26H2）上测试；Orange Pi 5 Pro 的固件由一位贡献者加入，他反馈在 Windows 11 25H2 上能正常使用。动手前先备份，并确认自己能重新刷固件。

## 1. 固件要提供什么

| 用途 | 需要 | 没有的话 |
|---|---|---|
| GPU（必需） | 固件设置项 "GPU for Windows (experimental)"：开机时给 GPU 上电、打开时钟，并在 ACPI 里描述它（`\_SB.GPU0`，`_HID` 为 `RKCP7410`） | Windows 里没有可装驱动的设备 |
| 显示（必需） | 进 Windows 时固件已经在一个 HDMI 口上出图 | 如果画面在 USB-C DisplayPort 上，就没有 HDMI 热插拔和分辨率切换 |
| GPU 温度 | 固件启动 TSADC；GPU 选项还会设置 110 C 硬件复位 | GPU 过热时，驱动无法从 750 MHz 降频 |
| 视频解码（可选） | `\_SB.VDEC`（`RKCP0381`）和 `\_SB.AV1D`（`RKCP0981`），设置项 "Video decoder (experimental)" | 视频由 CPU 解码 |
| NPU（可选） | `\_SB.NPU0`（`RKCP3588`），设置项 "NPU (experimental)" | 没有 NPU。本驱动不用它，用它的是 [woa-rockchip-npu](https://github.com/gahingwoo/woa-rockchip-npu) |

[gahingwoo/edk2-rk3588](https://github.com/gahingwoo/edk2-rk3588) 的 `configs/` 里每块板子都有 GPU 选项：TaishanPi 4M 和 Orange Pi 5 Pro 默认打开，其他板子默认关闭，还没有人试过。视频解码和 NPU 只为 TaishanPi 4M 配置好了。上游的 PR [#306](https://github.com/edk2-porting/edk2-rk3588/pull/306)（GPU）和 [#305](https://github.com/edk2-porting/edk2-rk3588/pull/305)（NPU）到 2026-12-22 还没有合并，里面也没有这个选项、视频解码和 TSADC 的代码。固件没有 TSADC 代码时，请把 `GpuClkR88` 设为 0（第 3 步）。

## 2. 为你的板子打开

你的板子要在 edk2-rk3588 的 `configs/` 里有对应的文件。不要刷别的板子的镜像，电压可能不同。那里没有的板子要先自己移植。

用这个文件名编译，再按 edk2-rk3588 的 README 刷入 `RK3588_NOR_FLASH.img`：

```
git clone --recursive https://github.com/gahingwoo/edk2-rk3588.git
cd edk2-rk3588
./build.sh --device rock-5b --release Release
```

在固件设置的 *Device Manager* > *Rockchip Platform Configuration* > *ACPI / Device Tree* 里：

- "Config Table Mode"：选 "ACPI" 或 "Both"（默认）。
- "GPU for Windows (experimental)"（中文界面是"Windows 用 GPU（实验性）"）：选 "Enabled"。

保存并重启。"Duplicate Primary Display" 保持关闭：驱动只接管一个输出。

打开这个选项后，芯片上任何一个温度传感器到 110 C 时固件会让板子复位。驱动最高让 GPU 跑 750 MHz，请装散热片。如果固件没能设好这个复位，就不给 GPU 上电，Windows 也看不到它。打开后板子不正常，就把它改回 "Disabled"。

### 视频解码和 NPU（可选）

这两项仍然要改板子的文件，在 `edk2-rockchip/Platform/<vendor>/<board>/`。可以对照 `edk2-rockchip/Platform/LCKFB/TaishanPi4M/`，但不要照抄它的引脚、I2C 列表和屏幕代码。

**视频解码。** 在板子的 `.dsc` 的 `[PcdsFixedAtBuild.common]` 下：

```
gRK3588TokenSpaceGuid.PcdAcpiVdecSupported|TRUE
```

并在 `AcpiTables/AcpiTables.inf` 的 `[Sources]` 下加：

```
$(RK_COMMON_ACPI_DIR)/Vdec.asl
```

**NPU。** 只有板子的主线设备树里 `vdd_npu_s0` 是地址 0x42 的 RK8602 时才能这样做。总线因板而异：ROCK 5B 是 I2C1，Orange Pi 5 和 NanoPC-T6 是 I2C2。写错稳压器会改到别的电压，请先核对。

- 把这个稳压器加进板子的列表：`PcdI2cSlaveAddresses`、`PcdI2cSlaveBuses`、`PcdI2cSlaveBusesRuntimeSupport`（`FALSE`）、`PcdRk860xRegulatorAddresses`、`PcdRk860xRegulatorBuses`，以及 `PcdRk860xRegulatorTags`（填 `$(SCMI_CLK_NPU)`）。
- 确认 `RockchipPlatformLib.c` 的 `I2cIomux()` 设置了这条总线的引脚。
- 设置 `gRK3588TokenSpaceGuid.PcdAcpiNpuSupported|TRUE`，并把 `$(RK_COMMON_ACPI_DIR)/Npu.asl` 加进 `AcpiTables.inf`。

重新编译并刷入。它们的选项在同一个设置菜单里，默认关闭。

## 3. 安装驱动

需要 ARM64 的 Windows 11，关闭 Secure Boot。开始之前，确认自己能进 WinRE 或能用 WinPE U 盘启动（第 6 步）。

从 woa-rockchip 的 [`ci` 预发布版](https://github.com/gahingwoo/woa-rockchip/releases/tag/ci) 下载 `rk3576-drivers-arm64.zip`，它是 `main` 的未测试构建。0.8.0 正式版里也有 GPU 驱动，但没有 RK3588 的 HDMI 热插拔和视频解码。

不要运行 `install.cmd /online tspi4m`：那份列表是给 4M 自己的硬件用的。只装 GPU 驱动，在解压后的目录里打开管理员命令提示符：

```
bcdedit /set testsigning on
shutdown /r /t 0
```

重启后联网执行（脚本会下载 GPU 的固件 `mali_csffw.bin`）：

```
powershell -ExecutionPolicy Bypass -File install-gpu-firmware.ps1
certutil -addstore -f Root certs\wddm-mali-g52.cer
certutil -addstore -f TrustedPublisher certs\wddm-mali-g52.cer
pnputil /add-driver drivers\maliwddm\maliwddm.inf /install
```

如果固件没有 TSADC 代码，让 GPU 保持固件设的 300 MHz：

```
reg add "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7410\0\Device Parameters" /v GpuClkR88 /t REG_DWORD /d 0 /f
```

然后 `shutdown /r /t 0`。

视频解码：GPU 正常工作、固件选项也打开之后，用 `certs\woa-rk3576.cer` 再执行一遍那两行 `certutil`，然后运行 `pnputil /add-driver drivers\vdpu383\vdpu383.inf /install` 并重启。

## 4. 检查

- 设备管理器的"显示适配器"里有 "Rockchip RK3588 Mali-G610 (WDDM)"，状态正常。没有这个设备：检查固件设置里的 GPU 选项（第 2 步）。
- 驱动的跟踪值：

  ```
  reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7410\0\Device Parameters\maliwddm"
  ```

| 值 | 正常 | 不正常时 |
|---|---|---|
| `Started`、`GpuUp` | 1 | `GpuUp` 是错误码，请反馈（第 5 步） |
| `CsfFirmwareOpen`、`CsfStart` | 0 | 检查 `C:\Windows\System32\drivers` 里有没有 `mali_csffw.bin` |
| `CsfJobs` | 拖动窗口时增加 | 不是 Mali 在绘制 |
| `R88_Off` | 不存在 | HDMI 热插拔没有启用：3 表示固件的输出不是单个 HDMI 口，其余见 [HDMI-HPD.md](HDMI-HPD.md#rk3588-taishanpi-4m) |
| `TsadcMapped` | 1 | 驱动读不到 GPU 温度：把 `GpuClkR88` 设为 0 |

然后试试：拔插 HDMI、改分辨率、播放视频、运行游戏或 FurMark 几分钟。所有开关见 [SETTINGS.md](SETTINGS.md) 和 [G610-M4.md](G610-M4.md#settings-and-trace)。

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

重启后 Windows 会重新通过 Basic Display 使用固件的画面。不要靠反复重启碰运气：失败两三次后驱动会退到 WDDM 1.3，而 1.3 没有在 RK3588 上跑过。

要删除驱动，找到它的 `oemNN.inf` 再删：

```
pnputil /enum-drivers /class Display
pnputil /delete-driver oemNN.inf /uninstall
```

如果进 Windows 之前就没有画面，问题在固件：刷回原来的镜像。
