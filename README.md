# wddm-mali

English | [简体中文](README.zh-CN.md)

A Windows graphics driver for Rockchip boards: the Mali-G52 of the RK3576 and
RK3566, and the Mali-G610 of the RK3588 (work in progress). It draws the
desktop, 3D and browsers on the GPU and drives the screens.

![RK3588, TaishanPi 4M: GpuTest FurMark at 1024x640, 1112 points in 60 s, next to Task Manager's GPU page](docs/imgs/tspi4m-2026-12-22-furmark.png)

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

## Known issue

With driver packages 0.8.0 and 0.8.1 the first setup of Windows can stop at a
white page, and the touch keyboard can stop answering. 0.8.2 fixes both.
[At the white page right now?](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/troubleshooting.md#white-page-in-the-first-setup)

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
