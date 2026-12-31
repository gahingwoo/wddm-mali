# wddm-mali: Windows GPU driver for RK3588, RK3576 and RK3566

English | [简体中文](README.zh-CN.md)

A generic Windows graphics driver for boards with a Rockchip RK3588, RK3576 or
RK3566. It is made for the chip, not for one board: if your board starts
Windows on Arm and its UEFI firmware offers the GPU to Windows, you can install
it. It supports the Mali-G610 of the RK3588 and the Mali-G52 of the RK3576 and
RK3566, draws the desktop, 3D and browsers on the GPU and drives the screens.

![RK3588, TaishanPi 4M: GpuTest FurMark at 1024x640, 1112 points in 60 s, next to Task Manager's GPU page](docs/imgs/tspi4m-2026-12-22-furmark.png)

## What runs on it

| | RK3588 (Mali-G610) | RK3576, RK3566 (Mali-G52) |
|---|---|---|
| Desktop, Edge, Chrome, WebGL | yes | yes |
| Direct3D 10 and 11, feature level 10_1 | yes | yes |
| OpenGL | 3.1 | 3.1 |
| **Vulkan** | [**1.4**](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/3d.md#vulkan-on-the-rk3588) | 1.0, for tests only |
| OpenCL, ARM64 programs | yes | yes; not tried on the TaishanPi 1M |

Vulkan has not passed a conformance test, and most Vulkan games and DXVK do not
run. Direct3D 11_0 and 12 do not run either. [All of it](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/3d.md).

## Another RK3588 board: two ways to use the drivers

**Try it first, flash later.** Begin without flashing anything and see whether the
graphics work for you. When you want it fast and stable, flash our firmware;
Windows stays as it is.

| You want | Take | You get |
|---|---|---|
| **A first look, nothing flashed** | [The no-flash way](https://github.com/gahingwoo/woa-rockchip/blob/main/tools/rk3576-drivers/README.md#a-firmware-without-the-gpu): keep your edk2-rk3588 firmware and install only in Windows | The GPU at 297 MHz (desktop at 60 frames a second, 3D at about half speed), the video decoder and USB 2.0. No NPU, no GPU temperature and no protection against overheating, so fit a heatsink |
| **To use it every day** | [Our firmware for your board](https://github.com/gahingwoo/edk2-rk3588/releases/latest) | The GPU at full speed and its temperature, protection against overheating, the video decoder, USB 2.0, and on 15 boards the NPU |

Both ways are three steps in a window:

1. On the board, install [Rockchip Tools](https://github.com/gahingwoo/rockchip-tools/releases/latest).
2. Open **Overview**. The card says what your firmware has. Choose **Install the
   drivers** (with our firmware) or **Set up** (nothing flashed). If the card asks
   for something else first, do that.
3. Choose **Restart Windows**.

Windows 11 24H2 or later has to run on the board; [our installer](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/install-rk3588.md) puts it there. We ran both ways on the
TaishanPi 4M only. [More about the card](https://github.com/gahingwoo/rockchip-tools/blob/main/docs/use.md#another-rk3588-board),
or [install by hand](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/other-boards.md#install-by-hand-on-another-rk3588-board).

## Which boards

| Support | Boards | What it means |
|---|---|---|
| **Supported** | ArmSoM CM5-IO, JLCLab (LCKFB) TaishanPi 3M, Radxa ROCK 4D (RK3576); [TaishanPi 1M](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/boards/tspi1m-windows.md) (RK3566); [TaishanPi 4M](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/boards/tspi4m-windows.md) (RK3588) | We have the board and repair what breaks |
| **Confirmed by a user** | Orange Pi 5 Pro (RK3588S) | We do not have it. A user runs Windows 11 25H2 with our graphics driver on it |
| **You can try** | Other RK3588 and RK3588S boards, such as ROCK 5B, Orange Pi 5 and NanoPC-T6 | Same chip, same drivers: GPU, video decoder, NPU and USB 2.0. Nobody has told us yet how it went. Download the [firmware for your board](https://github.com/gahingwoo/edk2-rk3588/releases/latest) first: [step by step](docs/RK3588-OTHER-BOARDS.md) |
| **Needs a port** | Other RK3576 boards, such as ArmSoM Sige5 and NanoPi M5 | The drivers fit the chip, but the board needs [firmware](https://github.com/gahingwoo/edk2-rk3576) of its own first |

You tried a board? Send a short
[board report](https://github.com/gahingwoo/wddm-mali/issues/new?template=board_report.yml),
whether it works or not. A board that works moves up in this table. On boards we do not have we help as far as we can, but cannot
promise a repair.

| Chip | Windows 11 | Worth knowing |
|---|---|---|
| RK3588 | 24H2 and later, tested on 26H2 | The NPU runs language models, no other AI programs |
| RK3576 | 23H2 at most | The same for the NPU |
| RK3566 | 23H2 | No NPU driver |

### Your RK3588 board is not a TaishanPi 4M? The drivers fit it too

They are made for the chip, not for one board. "Driver" below means: the part is
in the chip or on the board, and there is a driver for it. This is read from the
firmware and the drivers. We have run them on the TaishanPi 4M only, and a user
runs the graphics driver on an Orange Pi 5 Pro. Try it and
[tell us](https://github.com/gahingwoo/wddm-mali/issues/new?template=board_report.yml).

| Board | Chip | GPU, 3D | Video decoder | NPU | USB 2.0 | Ethernet |
|---|---|---|---|---|---|---|
| Radxa ROCK 5B | RK3588 | driver | driver | driver | driver | the network chip maker's driver |
| Radxa ROCK 5B+ | RK3588 | driver | driver | driver | driver | the network chip maker's driver |
| Radxa ROCK 5 ITX | RK3588 | driver | driver | driver | driver | the network chip maker's driver |
| Radxa ROCK 5A | RK3588S | driver | driver | driver | driver | worproject's driver |
| Orange Pi 5 | RK3588S | driver | driver | driver | driver | worproject's driver |
| Orange Pi 5 Plus | RK3588 | driver | driver | driver | driver | the network chip maker's driver |
| Orange Pi 5 Pro | RK3588S | driver | driver | driver | driver | the network chip maker's driver |
| FriendlyELEC NanoPC-T6 | RK3588 | driver | driver | driver | driver | the network chip maker's driver |
| FriendlyELEC NanoPi M6 | RK3588S | driver | driver | driver | driver | worproject's driver |
| FriendlyELEC NanoPi R6C | RK3588S | driver | driver | driver | driver | worproject's driver |
| FriendlyELEC NanoPi R6S | RK3588S | driver | driver | driver | driver | worproject's driver |
| FriendlyELEC CM3588 NAS | RK3588 | driver | driver | - | driver | the network chip maker's driver |
| Firefly ROC-RK3588S-PC | RK3588S | driver | driver | driver | driver | worproject's driver |
| Firefly AIO-3588Q | RK3588 | driver | driver | - | driver | worproject's driver |
| Firefly ITX-3588J | RK3588 | driver | driver | - | driver | worproject's driver |
| StationPC Station M3 | RK3588S | driver | driver | driver | driver | worproject's driver |
| ameriDroid Indiedroid Nova | RK3588S | driver | driver | driver | driver | the network chip maker's driver |
| Khadas Edge2 | RK3588S | driver | driver | - | driver | no port |
| Mixtile Blade 3 | RK3588 | driver | driver | - | driver | the network chip maker's driver |
| Fydetab Duo | RK3588S | driver | driver | - | driver | no port |
| Hinlink H88K | RK3588 | driver | driver | - | driver | worproject's driver |
| Mekotronics R58X | RK3588 | driver | driver | - | driver | worproject's driver |
| Mekotronics R58 Mini | RK3588 | driver | driver | - | driver | worproject's driver |
| BuzzTV PowerStation 6 | RK3588 | driver | driver | - | driver | worproject's driver |

- [Our firmware](https://github.com/gahingwoo/edk2-rk3588/releases/latest) has all
  of it switched on, one image for each board of this table. The USB 2.0 ports
  need Windows 11 24H2 or later: [step by step](docs/RK3588-OTHER-BOARDS.md).
- USB 3 uses the driver of Windows. So does NVMe, but on the RK3588 Windows can
  freeze with its own NVMe driver. SATA drives do not work on this chip: worproject
  lists that Windows hangs at the start with its own SATA driver. SD cards and the eMMC use
  [worproject's](https://github.com/worproject/Rockchip-Windows-Drivers).
- Not in the list, but with an RK3588? It needs a
  [firmware port](https://github.com/edk2-porting/edk2-rk3588) first, then the
  same drivers fit.

### Your board has an RK3576 too?

The same drivers fit every RK3576. What these boards miss is firmware: Windows
needs UEFI firmware made for the board, and today
[ours](https://github.com/gahingwoo/edk2-rk3576) is for the CM5-IO, the TaishanPi 3M and the ROCK 4D. Do not flash the
firmware of another board: its voltages and pins differ.

| Board | GPU, 3D | Video decoder and encoder | NPU | eMMC, SD card | Ethernet |
|---|---|---|---|---|---|
| 100ASK DshanPi A1 | driver | driver | driver | driver: eMMC, SD | driver |
| Anbernic RG Vita Pro | driver | driver | driver | driver: eMMC, SD | - |
| ArmSoM Sige5 | driver | driver | driver | driver: eMMC, SD | driver |
| Firefly ROC-RK3576-PC | driver | driver | driver | driver: eMMC, SD | driver |
| FriendlyELEC NanoPi M5 | driver | driver | driver | driver: SD | driver |
| FriendlyELEC NanoPi R76S | driver | driver | driver | driver: eMMC, SD | the network chip maker's driver |
| Khadas Edge-2L | driver | driver | driver | driver: eMMC | not checked |
| Luckfox Omni3576 | driver | driver | driver | driver: eMMC, SD | not checked |
| Vicharak Axon Lite | driver | driver | driver | driver: eMMC, SD | driver |

- What is on each board is read from its description in mainline Linux. As far as we know,
  none of these boards has run Windows with our drivers yet.
- Windows 11 23H2 at most. UFS storage has no driver here.
- You have such a board and can use a serial console? We help with the port:
  [tell us](https://github.com/gahingwoo/wddm-mali/issues/new?template=board_report.yml).

## Easy install

On a TaishanPi 1M, 3M or 4M, CM5-IO or ROCK 4D with Windows: run the setup of
[Rockchip Tools](https://github.com/gahingwoo/rockchip-tools/releases/latest) on
the board, open **Updates**, choose **Update all**, restart. No command line.
For another RK3588 board: [this page](docs/RK3588-OTHER-BOARDS.md).

## Use it

The driver comes with [woa-rockchip](https://github.com/gahingwoo/woa-rockchip),
in one package with all other drivers of your board. Its pages are for you:

- [What works on which board](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/status.md)
- [Install and update](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/update.md)
- [Display and screens](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/display.md)
- [Video playback](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/video.md)
- [3D and which programs run](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/3d.md)
- [Something is wrong](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/troubleshooting.md)

Here: [settings you may want to change](docs/user-settings.md), and
[another RK3588 board](docs/RK3588-OTHER-BOARDS.md) such as the Orange Pi 5
or ROCK 5B. We test only on the TaishanPi 4M; a contributor reports the
driver working on the Orange Pi 5 Pro with Windows 11 25H2.

![TaishanPi 4M: the WebGL Aquarium in Edge at 60 fps, 500 fish, next to Task Manager's GPU page](docs/imgs/tspi4m-2026-12-22-edge-webgl.png)

## Change it

[Developer documentation](docs/dev/README.md): how it works, status with
settings, tests. [CONTRIBUTING.md](CONTRIBUTING.md): pull requests are
welcome and are merged with you as the author.

The user-mode half is Mesa's Panfrost under Mesa's D3D10 frontend, with
[our patches](mesa-patches/). The kernel-mode half, `maliwddm`, is new.
CI's `wddm-mali-g52-driver-arm64` artifact is the newest untested build;
the steps are in
[INSTALL.txt](drivers/maliwddm/INSTALL.txt).

Everything is built in GitHub CI; there is no local Windows toolchain.
How to build, test and send a change, in one evening:
[CONTRIBUTING](CONTRIBUTING.md). How the parts fit together:
[overview](docs/dev/overview.md).

## Acknowledgements

Thanks to [JLC](https://jlc.com/) (嘉立创) for sponsoring the JLCLab (LCKFB)
TaishanPi 3M, its MIPI DSI screen, the fan and the EC20 4G module, and to
[ArmSoM](https://www.armsom.org/) for sponsoring the CM5 module and the
CM5-IO board.

## License

GPL-2.0, see [LICENSE](LICENSE); some files are GPL-2.0-or-later, as they say. Code taken from Mesa keeps its own
licence, mostly MIT. [THIRD_PARTY.md](THIRD_PARTY.md) lists the other code
in the driver package.
