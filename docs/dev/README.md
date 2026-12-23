# Developer documentation

How the driver works, for people who change it. User pages are in
[woa-rockchip](https://github.com/gahingwoo/woa-rockchip#use-it).

These files were in `docs/` until 2026-12-24. Comments in the source and in
the Mesa patches still say `docs/NAME.md`; it is the file of that name here.

| File | What it covers |
|---|---|
| [overview.md](overview.md) | Start here: the parts and how they talk to each other |
| [status.md](status.md) | What works on each chip, tested or not, with its setting; the hardware in short |
| [SETTINGS.md](SETTINGS.md) | Every registry switch, with its default and meaning |
| [M3.md](M3.md) | Mesa and Panfrost on Windows, `malikm`, the shim, GPU bring-up, tests without a board |
| [M5.2-PLAN.md](M5.2-PLAN.md) | `maliwddm`'s memory and submission model |
| [WDDM2.md](WDDM2.md) | WDDM 2.0: how it works, the fallback to 1.3, debugging a failed start |
| [D3D11-UMD.md](D3D11-UMD.md) | What the Direct3D UMD offers and how the KMD tells it |
| [D3D11-FL11.md](D3D11-FL11.md) | What feature level 11_0 still needs, in order, and the compute shaders behind `UmdCompute` |
| [GEOMETRY-TESSELLATION.md](GEOMETRY-TESSELLATION.md) | Geometry and tessellation shaders by compute: how, what it costs, what Direct3D needs besides |
| [OPENGL-4.md](OPENGL-4.md) | OpenGL 3.2 to 4.0: each extension and its state, the setting, test numbers; board test in [Chinese](OPENGL-4-TEST.zh.md) |
| [U-GEOM.md](U-GEOM.md) | The interface of those stages in Mesa, for a frontend or a driver |
| [D3D12.md](D3D12.md) | Whether the Mali can have Direct3D 12, what is missing, and shader model 5 through SPIR-V |
| [PERF.md](PERF.md) | The present path, the GPU clock, the thermal guard, TDRs |
| [BOARD-TEST.md](BOARD-TEST.md) | The unattended regression test for a board: running it, reading and comparing results |
| [PERFDATA.md](PERFDATA.md) | GPU temperature and clock in Task Manager, the "RK3576 GPU" counters |
| [HDMI-HPD.md](HDMI-HPD.md) | HDMI hot-plug, the driver's mode set, HDMI audio, trace values |
| [DISPLAY-MODES.md](DISPLAY-MODES.md) | Resolutions and refresh rates |
| [FOUR-DISPLAYS.md](FOUR-DISPLAYS.md) | Panel, two HDMI and USB-C at once on the RK3588 (`Displays4`) |
| [DUAL-DISPLAY.md](DUAL-DISPLAY.md) | Panel and HDMI at once (`HdmiExtend`); board test in [Chinese](DUAL-DISPLAY-TEST.zh.md) |
| [SCANOUT.md](SCANOUT.md) | Compressed scan-out (`AfbcScanOut`, RK3588, default off) and overlay planes: what each chip can do |
| [ESCAPES.md](ESCAPES.md) | Every request a program can send the kernel drivers: who, checks, effect; the fuzzers |
| [GPU-ISOLATION.md](GPU-ISOLATION.md) | Can one program reach another's GPU memory, by chip and setting; `isotest` |
| [RESTART-LEAK.md](RESTART-LEAK.md) | Does a restart of the adapter leave memory behind; `restart-leak.ps1` |
| [G610-M4.md](G610-M4.md) | The RK3588's Mali-G610 under `maliwddm` (M4): design, settings, board test |
| [GPU-PROCESS-AS.md](GPU-PROCESS-AS.md) | One GPU address space per process (`G610ProcessAs`): design, limits |
| [G610-FAULTS.md](G610-FAULTS.md) | GPU memory faults on the G610: the cause of 2026-12-24 (WDDM 1.3), the fault log (`CsfFaultLog`), `AllocListSize`; board sheet [G610-FAULTS-TEST.zh.md](G610-FAULTS-TEST.zh.md) |
| [G610-M6.md](G610-M6.md) | The RK3588's display (M6): scan-out through the VOP2's IOMMU, then mode set and hot-plug |
| [RK3588-OTHER-BOARDS.md](../RK3588-OTHER-BOARDS.md) | Running the driver on an RK3588 board other than the TaishanPi 4M: firmware, install, checks, reporting; also in [Chinese](../RK3588-OTHER-BOARDS.zh-CN.md) |
| [RK3566.md](RK3566.md) | The RK3566 (TaishanPi 1M): what runs there and what the firmware does (board-tested) |
| [USBC-DP.md](USBC-DP.md) | DisplayPort over USB-C as a second display (`UsbcDp`, default off) |
| [CURSOR-GAMMA.md](CURSOR-GAMMA.md) | The VOP2 hardware cursor and gamma LUT (`HwCursor`, `VopGamma`, default off) |
| [HDR10.md](HDR10.md) | 10-bit HDMI output (`Hdmi10Bit`, default off) and what HDR10 still needs |
| [EDGE-CREATEDEVICE.md](EDGE-CREATEDEVICE.md) | Edge and Chrome creating a D3D11 device on the Mali |
| [EDGE-PRESENT.md](EDGE-PRESENT.md) | Edge and Chrome presenting; the UMD log |
| [VIDEO-DECODE.md](VIDEO-DECODE.md) | D3D11 video decode on the RK3576 and the RK3588 |
| [VIDEO-PROCESSOR.md](VIDEO-PROCESSOR.md) | The D3D11 video processor: colours, scaling, rotation, blending (`UmdVideoProcessor`, default off); board test in [Chinese](VIDEO-PROCESSOR-TEST.zh.md) |
| [CHROMIUM-VIDEO.md](CHROMIUM-VIDEO.md) | What Chrome and Edge need for hardware decode |
| [VULKAN.md](VULKAN.md) | Vulkan through panvk: ICD registration, setting it up, board results on the G52, the Mali-G610 |
| [OPENCL.md](OPENCL.md) | OpenCL through rusticl on Panfrost: the ICD, board results |

## Static analysis

`static-analysis.yml` checks the drivers on pull requests and every Monday
with MSVC `/analyze`, InfVerif, ApiValidator and CodeQL. It fails on a finding
that [baseline.tsv](../../.github/analysis/baseline.tsv) does not have. Fix a real
defect. For anything else, copy its line from the run's `static-analysis-*`
artifact into `baseline.tsv` with a class (`annotation`, `noise` or
`accepted`) and a reason.
