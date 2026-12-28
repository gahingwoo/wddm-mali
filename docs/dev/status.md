# Status, with settings and documents

"board-tested" means seen working on the board named above the table. Every
switch and its default: [SETTINGS.md](SETTINGS.md). The table for users is
woa-rockchip's [what works](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/status.md).

## RK3588 (Mali-G610)

JLCLab (LCKFB) TaishanPi 4M, Windows 11 26H2, ACPI `RKCP7410`. For other
boards see [RK3588-OTHER-BOARDS.md](../RK3588-OTHER-BOARDS.md).

| Feature | Status | Doc |
|---|---|---|
| Desktop, Direct3D 10_1 and OpenGL 3.1 on the GPU, 750 MHz | board-tested | [G610-M4.md](G610-M4.md), [G610-M6.md](G610-M6.md) |
| OpenGL 3.3 and 4.0 (`UmdGlVersion` 33, 40) | off by default; `gl40test` passed on the board, Godot, FurMark 2 and GiMark did not, their fixes have not run there | [OPENGL.md](../OPENGL.md), [OPENGL-4.md](OPENGL-4.md) |
| HDMI hot-plug, both ports | board-tested | [HDMI-HPD.md](HDMI-HPD.md) |
| GPU clock by load, 198 to 750 MHz (`GpuDvfs`) | on by default; board-tested with `GpuDvfsPreset` 0, the default preset not yet | [G610-M4.md](G610-M4.md) |
| DSI screen and HDMI as an extended desktop, touch on the screen | board-tested | [DUAL-DISPLAY.md](DUAL-DISPLAY.md) |
| Both HDMI outputs with the DSI screen (`Displays4`), extended | board-tested, on by default on the TaishanPi 4M; with USB-C too and without the screen not yet | [FOUR-DISPLAYS.md](FOUR-DISPLAYS.md) |
| Screen rotation, also with a second display on | board-tested | [DUAL-DISPLAY.md](DUAL-DISPLAY.md) |
| Duplicate with the screen (`HdmiDuplicate` 1) | board-tested without `Displays4`; on by default on the TaishanPi 4M, there with it and not board-tested | [DUAL-DISPLAY.md](DUAL-DISPLAY.md) |
| DisplayPort over USB-C (`UsbcDp`), hot-plug with woa-rockchip's `rkusbcpd` | board-tested, on by default; also as a third display | [USBC-DP.md](USBC-DP.md) |
| Video decode in Edge, Chrome and ffmpeg: H.264, HEVC, VP9, AV1 | board-tested; needs the firmware option "Video decoder (experimental)", and for AV1 firmware newer than v1.1-tspi4m.1 | [VIDEO-DECODE.md](VIDEO-DECODE.md) |
| 10-bit video: HEVC Main 10, VP9 profile 2, AV1 (`UmdVideo10Bit` 1) | board-tested, off by default | [VIDEO-DECODE.md](VIDEO-DECODE.md) |
| A GPU hang or fault resets only the program that caused it (`CsfIsolate`) | board-tested, on by default | [G610-M4.md](G610-M4.md) |
| OpenCL (rusticl): 15.2 GFLOP/s in SGEMM 1024, 14.4 GB/s in vecadd | board-tested, ARM64 programs only | [OPENCL.md](OPENCL.md) |
| Desktop at a higher GPU priority than programs (`G610Csg`) | board-tested, on by default | [G610-M4.md](G610-M4.md) |
| Vulkan 1.4 (panvk, not conformant, `G610Vulkan`) | work in progress, off by default; first board tests pass for ARM64 programs; x64 and x86 programs in CI only | [VULKAN.md](VULKAN.md) |
| GPU temperature in Task Manager | not yet | |

## RK3576 (Mali-G52)

JLCLab (LCKFB) TaishanPi 3M and Radxa ROCK 4D, Windows 11 23H2; the early
milestones ran on the ArmSoM CM5-IO. ACPI `RKCP7402`.

| Feature | Status | Doc |
|---|---|---|
| Desktop composed on the GPU (DWM), VOP2 scan-out | board-tested | [PERF.md](PERF.md) |
| WDDM 2.0 (falls back to 1.3 on a failed boot) | board-tested | [WDDM2.md](WDDM2.md) |
| Direct3D feature level 10_1 | board-tested | [D3D11-UMD.md](D3D11-UMD.md) |
| OpenGL 3.1 | board-tested | [OPENGL.md](../OPENGL.md) |
| OpenGL 3.3 and 4.0 (`UmdGlVersion` 33, 40) | off by default; one of 24 tests failed on the RK3576, its fix has not run there | [OPENGL-4.md](OPENGL-4.md) |
| ARM64, x64 and x86 programs | board-tested | |
| HDMI hot-plug, EDID modes and refresh rates, HDMI audio | board-tested | [HDMI-HPD.md](HDMI-HPD.md), [DISPLAY-MODES.md](DISPLAY-MODES.md) |
| Smaller modes scaled by the VOP2 | board-tested | [DISPLAY-MODES.md](DISPLAY-MODES.md) |
| Panel and HDMI as an extended desktop (`HdmiExtend`) | off by default | [DUAL-DISPLAY.md](DUAL-DISPLAY.md) |
| 702 MHz GPU clock on a 775 mV rail, thermal guard | board-tested | [PERF.md](PERF.md) |
| GPU temperature and counters in Task Manager | board-tested | [PERFDATA.md](PERFDATA.md) |
| Edge and Chrome page rendering on the GPU, Direct3D 11 windows (blt and flip model) | board-tested | [EDGE-PRESENT.md](EDGE-PRESENT.md) |
| Video decode, H.264, HEVC, VP9, AV1, zero copy (`UmdVideo`), in Edge, Chrome and mpv | board-tested, on by default | [VIDEO-DECODE.md](VIDEO-DECODE.md), [CHROMIUM-VIDEO.md](CHROMIUM-VIDEO.md) |
| Feature level 11_0 for Chromium's video decoder (`UmdReportFL11`) | board-tested, on by default | [CHROMIUM-VIDEO.md](CHROMIUM-VIDEO.md) |
| Direct3D 11 corrections and compute shaders (`UmdD3D11Fixes`) | board-tested on the G610 with the test programs, on by default on the RK3588; off on the others. Applications stay at 10_1 | [D3D11-FL11.md](D3D11-FL11.md) |
| OpenCL (rusticl) | board-tested | [OPENCL.md](OPENCL.md) |
| Vulkan 1.0 (panvk, not conformant, opt-in) | board-tested, windows at about 6 frames a second | [VULKAN.md](VULKAN.md) |
| DisplayPort over USB-C as a second display (`UsbcDp`) | on by default where `rkusbcpd` runs the port (firmware option); board-tested on the TaishanPi 3M with one monitor, one cable and one plug orientation, plugged in before power-on; hot-plug (2) not yet | [USBC-DP.md](USBC-DP.md) |

## RK3566 (Mali-G52 2EE)

JLCLab (LCKFB) TaishanPi 1M, Windows 11 23H2 (22631), ACPI `RKCP6402`.

| Feature | Status | Doc |
|---|---|---|
| Desktop on the GPU | board-tested | [RK3566.md](RK3566.md) |
| DSI screen and HDMI (up to 1080p, hot-plug) as two displays | board-tested; the CPU copies each frame | [RK3566.md](RK3566.md) |

Known limit: a heavy program makes the whole desktop wait.
After a board test, update these tables, and woa-rockchip's
[status.toml](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/dev/status.toml),
which the table for users is made from.

## Hardware

| | |
|---|---|
| GPU | Mali-G52 (Bifrost, job manager), `rockchip,rk3576-mali` |
| Registers | `0x27800000`, 128 KiB |
| Interrupts | job SPI 347, MMU SPI 348, GPU SPI 349 (ACPI GSIV 379, 380, 381) |
| Power | domain `PD_GPU`; supply `vdd_gpu_s0`, RK806 BUCK5, 750 mV at power-on |
| Clock | `CLK_GPU`; the driver sets it, at most 600 MHz unless `GpuClkHigh` allows 702 |

The RK3566 (Mali-G52 2EE, `0xFDE60000`, GSIV 72, 73, 71) gets its clock from
the firmware; the RK3566 column of [RK3566.md](RK3566.md) has the rest.

## History

Development started on the RK3576 Mali-G52 in October 2026. Mali-G610
(RK3588) support has been developed in this repository since December
2026: the first G610 code reached main on 2026-12-15 and the driver ran
on the G610 from 2026-12-16.

## Oldest firmware and driver package

| | Windows on ARM64 | Firmware | Driver package |
|---|---|---|---|
| RK3588 (TaishanPi 4M) | Windows 11 23H2 or later, tested on 26H2 | [edk2-rk3588 v1.1-tspi4m.1](https://github.com/gahingwoo/edk2-rk3588/releases/tag/v1.1-tspi4m.1) or later | 0.8.0 or later |
| RK3576 | Windows 11 23H2 at most | [edk2-rk3576 0.5.0](https://github.com/gahingwoo/edk2-rk3576/releases/tag/0.5.0) or later | 0.5.0 or later |
| RK3566 (TaishanPi 1M) | Windows 11 23H2 or later | [quartz64_uefi v2.3-tspi1m.2](https://github.com/gahingwoo/quartz64_uefi/releases) or later | 0.7.0 or later |

On the RK3588, packages 0.8.0 and 0.8.1 have no HDMI hot-plug, second display
or video decode; they come with 0.9.0. 0.7.0 and 0.8.0 have security problems
in this driver, fixed in 0.8.1.

## Milestones

2026-12-22: the Mali-G610 on the TaishanPi 4M

![TaishanPi 4M: the WebGL Aquarium in Edge at 60 fps, 500 fish, next to Task Manager's GPU page](../imgs/tspi4m-2026-12-22-edge-webgl.png)

2026-11-27: Microsoft Edge hardware accelerated on the Mali-G52 (WDDM 2.0), TaishanPi 3M

![edge://gpu on the TaishanPi 3M: compositing, WebGL and video decode hardware accelerated, ANGLE on the Mali-G52](../imgs/tspi3m-2026-11-27-edge-gpu.webp)

![Edge rendering a page on the Mali-G52 at 2560x1440](../imgs/tspi3m-2026-11-27-edge-page.webp)

2026-11-24: FurMark through the OpenGL driver on the Mali-G52, TaishanPi 3M

![FurMark through the OpenGL driver, the WDDM adapter's properties, and dxdiag](../imgs/tspi3m-2026-11-24-furmark-adapter.webp)

2026-12-12: the Mali-G52 2EE on the TaishanPi 1M

![Task Manager on the TaishanPi 1M: Rockchip RK3566 Mali-G52 2EE (WDDM), DirectX 11, feature level 10.1](../imgs/tspi1m-2026-12-12-taskmgr-gpu.png)

![TaishanPi 1M: HDMI at 1920x1080 and the 480x800 DSI screen as an extended desktop](../imgs/tspi1m-2026-12-13-dual-display.png)
