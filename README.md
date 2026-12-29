# wddm-mali

English | [简体中文](README.zh-CN.md)

A generic Windows graphics driver for boards with a Rockchip RK3588, RK3576 or
RK3566. It is made for the chip, not for one board: if your board starts
Windows on Arm and its UEFI firmware offers the GPU to Windows, you can install
it. It supports the Mali-G610 of the RK3588 and the Mali-G52 of the RK3576 and
RK3566, draws the desktop, 3D and browsers on the GPU and drives the screens.

![RK3588, TaishanPi 4M: GpuTest FurMark at 1024x640, 1112 points in 60 s, next to Task Manager's GPU page](docs/imgs/tspi4m-2026-12-22-furmark.png)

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

GPL-2.0, see [LICENSE](LICENSE). Code taken from Mesa keeps its own
licence, mostly MIT. [THIRD_PARTY.md](THIRD_PARTY.md) lists the other code
in the driver package.
