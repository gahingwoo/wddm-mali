# wddm-mali：RK3588、RK3576、RK3566 的 Windows 显卡驱动

[English](README.md) | 简体中文

瑞芯微 RK3588、RK3576、RK3566 的通用 Windows 显卡驱动。驱动按芯片写，不绑定某一块板子：只要板子能启动 Windows，并且 UEFI 固件把 GPU 提供给 Windows，就能安装。支持 RK3588 的 Mali-G610，以及 RK3576 和 RK3566 的 Mali-G52；桌面、3D 和浏览器都用 GPU 绘制，也负责驱动屏幕。

![RK3588，TaishanPi 4M：GpuTest FurMark 1024x640，60 秒 1112 分，旁边是任务管理器的 GPU 页](docs/imgs/tspi4m-2026-12-22-furmark.png)

## 能跑什么

| | RK3588（Mali-G610） | RK3576、RK3566（Mali-G52） |
|---|---|---|
| 桌面、Edge、Chrome、WebGL | 能 | 能 |
| Direct3D 10 和 11，功能级别 10_1 | 能 | 能 |
| OpenGL | 3.1 | 3.1 |
| **Vulkan** | [**1.4**](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/3d.zh-CN.md#rk3588-上的-vulkan) | 1.0，仅供测试 |
| OpenCL，ARM64 程序 | 能 | 能；TaishanPi 1M 上没试过 |

Vulkan 没有做过一致性测试，大多数 Vulkan 游戏和 DXVK 跑不了。Direct3D 11_0 和 12 也不能用。[完整说明](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/3d.zh-CN.md)。

## 其他 RK3588 板子：两种装法

**可以先试，再刷固件。**先不刷固件装上驱动，看看效果；想要更快、更稳定，再刷我们的固件，不用重装 Windows。

| 你想要 | 用哪种 | 有什么 |
|---|---|---|
| **先体验，不刷固件** | [免刷版](https://github.com/gahingwoo/woa-rockchip/blob/main/tools/rk3576-drivers/README.zh-CN.md#固件里没有-gpu)：保留现在的 edk2-rk3588 固件，只在 Windows 里装 | 显卡 297 MHz（桌面每秒 60 帧，3D 大约一半速度）、视频解码、USB 2.0。没有 NPU、显卡温度和过热保护，请装散热片 |
| **长期用，求稳定** | [刷你那块板的我们的固件](https://github.com/gahingwoo/edk2-rk3588/releases/latest) | 显卡全速、显卡温度、过热保护、视频解码、USB 2.0，15 块板还有 NPU |

两种装法都是在窗口里点三步：

1. 在板子上安装 [Rockchip Tools](https://github.com/gahingwoo/rockchip-tools/releases/latest)。
2. 打开**概览**，卡片会说明你的固件里有什么。刷了我们的固件就点**安装驱动**，没刷就点**开始设置**。如果卡片要你先做别的，照做就行。
3. 点**重启 Windows**。

板子上要已经有 Windows 11 24H2 或更新的版本；还没有的话，用[我们的安装程序](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/install-rk3588.zh-CN.md)。这两种装法我们都只在 TaishanPi 4M 上运行过。[卡片的详细说明](https://github.com/gahingwoo/rockchip-tools/blob/main/docs/use.zh-CN.md#其他-rk3588-板子)，或[手动安装](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/other-boards.zh-CN.md#在其他-rk3588-板子上手动安装)。

## 支持哪些板子

| 支持级别 | 板子 | 意思 |
|---|---|---|
| **正式支持** | ArmSoM CM5-IO、JLCLab (LCKFB) TaishanPi 3M、Radxa ROCK 4D（RK3576）；[TaishanPi 1M](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/boards/tspi1m-windows.zh-CN.md)（RK3566）；[TaishanPi 4M](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/boards/tspi4m-windows.zh-CN.md)（RK3588） | 板子在我们手上，出问题我们修 |
| **用户确认能用** | Orange Pi 5 Pro（RK3588S） | 我们没有这块板。有用户在上面用我们的显卡驱动运行 Windows 11 25H2 |
| **可以试** | 其他 RK3588 和 RK3588S 板子，例如 ROCK 5B、Orange Pi 5、NanoPC-T6 | 同样的芯片，同样的驱动：显卡、视频解码、NPU、USB 2.0。还没有人告诉我们结果。先下载[你那块板的固件](https://github.com/gahingwoo/edk2-rk3588/releases/latest)：[一步一步来](docs/RK3588-OTHER-BOARDS.zh-CN.md) |
| **需要移植** | 其他 RK3576 板子，例如 ArmSoM Sige5、NanoPi M5 | 驱动适合这种芯片，但板子要先有自己的[固件](https://github.com/gahingwoo/edk2-rk3576) |

试过哪块板？不管成不成功，请填一份简短的[板子报告](https://github.com/gahingwoo/wddm-mali/issues/new?template=board_report.yml)。能用的板子会在这张表里升级。我们没有的板子，我们尽力帮忙，但不保证能修好。

| 芯片 | Windows 11 | 说明 |
|---|---|---|
| RK3588 | 24H2 及以上，在 26H2 上测试 | NPU 能运行语言模型，其他 AI 程序用不了 |
| RK3576 | 最高 23H2 | NPU 同上 |
| RK3566 | 23H2 | 没有 NPU 驱动 |

### 你的 RK3588 板子不是 TaishanPi 4M？驱动也适用

驱动是按芯片写的，不绑定某一块板。表里的“有驱动”是指：板子上有这个功能，也有对应的驱动。这张表根据固件和驱动整理，我们只在 TaishanPi 4M 上实际运行过，另外有用户在 Orange Pi 5 Pro 上使用显卡驱动。欢迎试用，并[告诉我们结果](https://github.com/gahingwoo/wddm-mali/issues/new?template=board_report.yml)。

| 板子 | 芯片 | 显卡、3D | 视频解码 | NPU | USB 2.0 | 网口 |
|---|---|---|---|---|---|---|
| Radxa ROCK 5B | RK3588 | 有驱动 | 有驱动 | 有驱动 | 有驱动 | 网卡厂家的驱动 |
| Radxa ROCK 5B+ | RK3588 | 有驱动 | 有驱动 | 有驱动 | 有驱动 | 网卡厂家的驱动 |
| Radxa ROCK 5 ITX | RK3588 | 有驱动 | 有驱动 | 有驱动 | 有驱动 | 网卡厂家的驱动 |
| Radxa ROCK 5A | RK3588S | 有驱动 | 有驱动 | 有驱动 | 有驱动 | worproject 的驱动 |
| Orange Pi 5 | RK3588S | 有驱动 | 有驱动 | 有驱动 | 有驱动 | worproject 的驱动 |
| Orange Pi 5 Plus | RK3588 | 有驱动 | 有驱动 | 有驱动 | 有驱动 | 网卡厂家的驱动 |
| Orange Pi 5 Pro | RK3588S | 有驱动 | 有驱动 | 有驱动 | 有驱动 | 网卡厂家的驱动 |
| FriendlyELEC NanoPC-T6 | RK3588 | 有驱动 | 有驱动 | 有驱动 | 有驱动 | 网卡厂家的驱动 |
| FriendlyELEC NanoPi M6 | RK3588S | 有驱动 | 有驱动 | 有驱动 | 有驱动 | worproject 的驱动 |
| FriendlyELEC NanoPi R6C | RK3588S | 有驱动 | 有驱动 | 有驱动 | 有驱动 | worproject 的驱动 |
| FriendlyELEC NanoPi R6S | RK3588S | 有驱动 | 有驱动 | 有驱动 | 有驱动 | worproject 的驱动 |
| FriendlyELEC CM3588 NAS | RK3588 | 有驱动 | 有驱动 | - | 有驱动 | 网卡厂家的驱动 |
| Firefly ROC-RK3588S-PC | RK3588S | 有驱动 | 有驱动 | 有驱动 | 有驱动 | worproject 的驱动 |
| Firefly AIO-3588Q | RK3588 | 有驱动 | 有驱动 | - | 有驱动 | worproject 的驱动 |
| Firefly ITX-3588J | RK3588 | 有驱动 | 有驱动 | - | 有驱动 | worproject 的驱动 |
| StationPC Station M3 | RK3588S | 有驱动 | 有驱动 | 有驱动 | 有驱动 | worproject 的驱动 |
| ameriDroid Indiedroid Nova | RK3588S | 有驱动 | 有驱动 | 有驱动 | 有驱动 | 网卡厂家的驱动 |
| Khadas Edge2 | RK3588S | 有驱动 | 有驱动 | - | 有驱动 | 没有网口 |
| Mixtile Blade 3 | RK3588 | 有驱动 | 有驱动 | - | 有驱动 | 网卡厂家的驱动 |
| Fydetab Duo | RK3588S | 有驱动 | 有驱动 | - | 有驱动 | 没有网口 |
| Hinlink H88K | RK3588 | 有驱动 | 有驱动 | - | 有驱动 | worproject 的驱动 |
| Mekotronics R58X | RK3588 | 有驱动 | 有驱动 | - | 有驱动 | worproject 的驱动 |
| Mekotronics R58 Mini | RK3588 | 有驱动 | 有驱动 | - | 有驱动 | worproject 的驱动 |
| BuzzTV PowerStation 6 | RK3588 | 有驱动 | 有驱动 | - | 有驱动 | worproject 的驱动 |

- [我们的固件](https://github.com/gahingwoo/edk2-rk3588/releases/latest)已经打开了这些功能，表里每块板都有自己的镜像。USB 2.0 需要 Windows 11 24H2 及以上：[一步一步来](docs/RK3588-OTHER-BOARDS.zh-CN.md)。
- USB 3 用 Windows 自带的驱动。NVMe 也是，但在 RK3588 上，Windows 用自带的 NVMe 驱动可能会卡死。SATA 硬盘在这颗芯片上不能用：worproject 的说明是 Windows 用自带的 SATA 驱动会在启动时卡住。SD 卡和 eMMC 用 [worproject 的驱动](https://github.com/worproject/Rockchip-Windows-Drivers)。
- 表里没有，但也是 RK3588？先要有这块板子的[固件移植](https://github.com/edk2-porting/edk2-rk3588)，然后同样的驱动就能用。

### 你的板子也是 RK3576？

同样的驱动适合所有 RK3576。这些板子缺的是固件：Windows 需要专门为这块板子做的 UEFI 固件，[我们的固件](https://github.com/gahingwoo/edk2-rk3576)目前支持 CM5-IO、TaishanPi 3M 和 ROCK 4D。不要刷别的板子的固件，电压和引脚不一样。

| 板子 | 显卡、3D | 视频解码和编码 | NPU | eMMC、SD 卡 | 网口 |
|---|---|---|---|---|---|
| 100ASK DshanPi A1 | 有驱动 | 有驱动 | 有驱动 | 有驱动：eMMC、SD | 有驱动 |
| Anbernic RG Vita Pro | 有驱动 | 有驱动 | 有驱动 | 有驱动：eMMC、SD | - |
| ArmSoM Sige5 | 有驱动 | 有驱动 | 有驱动 | 有驱动：eMMC、SD | 有驱动 |
| Firefly ROC-RK3576-PC | 有驱动 | 有驱动 | 有驱动 | 有驱动：eMMC、SD | 有驱动 |
| FriendlyELEC NanoPi M5 | 有驱动 | 有驱动 | 有驱动 | 有驱动：SD | 有驱动 |
| FriendlyELEC NanoPi R76S | 有驱动 | 有驱动 | 有驱动 | 有驱动：eMMC、SD | 网卡厂家的驱动 |
| Khadas Edge-2L | 有驱动 | 有驱动 | 有驱动 | 有驱动：eMMC | 没查到 |
| Luckfox Omni3576 | 有驱动 | 有驱动 | 有驱动 | 有驱动：eMMC、SD | 没查到 |
| Vicharak Axon Lite | 有驱动 | 有驱动 | 有驱动 | 有驱动：eMMC、SD | 有驱动 |

- 每块板有什么硬件，是从主线 Linux 对它的描述里整理的。据我们所知，还没有人在这些板子上用我们的驱动跑过 Windows。
- Windows 11 最高 23H2。UFS 存储这里没有驱动。
- 有这样的板子，也会用串口？我们可以帮你移植：[告诉我们](https://github.com/gahingwoo/wddm-mali/issues/new?template=board_report.yml)。

## 轻松安装

TaishanPi 1M、3M、4M、CM5-IO 和 ROCK 4D 已经装好 Windows 的话：在板子上运行 [Rockchip Tools](https://github.com/gahingwoo/rockchip-tools/releases/latest) 的安装程序，打开**更新**，点**全部更新**，重启。不用命令行。其他 RK3588 板子看[这一页](docs/RK3588-OTHER-BOARDS.zh-CN.md)。

## 使用

驱动随 [woa-rockchip](https://github.com/gahingwoo/woa-rockchip/blob/main/README.zh-CN.md) 发布，和板子的其他驱动在同一个包里。给用户的页面在那边：

- [各板能用什么](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/status.zh-CN.md)
- [安装和更新](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/update.zh-CN.md)
- [显示和屏幕](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/display.zh-CN.md)
- [视频播放](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/video.zh-CN.md)
- [3D，以及哪些程序能跑](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/3d.zh-CN.md)
- [出问题了](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/troubleshooting.zh-CN.md)

本仓库里有：[值得改的设置](docs/user-settings.zh-CN.md)，以及[其他 RK3588 板子](docs/RK3588-OTHER-BOARDS.zh-CN.md)（如 Orange Pi 5、ROCK 5B）。我们只在 TaishanPi 4M 上测试；有贡献者报告驱动在 Orange Pi 5 Pro 的 Windows 11 25H2 上能用。

## 开发

[开发文档](docs/dev/README.md)和 [CONTRIBUTING.md](CONTRIBUTING.md)（都是英文）。欢迎提交 PR，合并时保留你的作者署名。

## 许可证

GPL-2.0，见 [LICENSE](LICENSE)；文件头写明 GPL-2.0-or-later 的按文件头。取自 Mesa 的代码保留它自己的许可证，大多是 MIT。
