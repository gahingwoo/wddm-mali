# Settings

Every switch. The few a user may want: [user-settings.md](../user-settings.md).

All are `REG_DWORD`. A value that is not
there means the default. Other docs link here instead of repeating this.

## Where they live

| Key | Path | Read |
|---|---|---|
| Device Parameters | `HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7402\0\Device Parameters` (`RKCP6402` on the RK3566, `RKCP7410` on the RK3588) | at adapter start, unless the table says otherwise |
| Parameters | `HKLM\SYSTEM\CurrentControlSet\Services\maliwddm\Parameters` | once, in DriverEntry: a change needs a full reboot |

The subkey `Device Parameters\maliwddm` holds the driver's trace values
(`Hpd_*`, `Tdr<n>_*`, `Fail_*`, `Probe2000\Wd_*` and so on). It is for
reading. A setting written there has no effect.

Example:

```
reg add "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7402\0\Device Parameters" /v HdmiHpd /t REG_DWORD /d 3 /f
```

To go back to the default, delete the value (`reg delete ... /v HdmiHpd /f`).

## Device Parameters

### User-mode driver

Read at each adapter query (new processes see a change, no reboot) unless
noted. Details in [D3D11-UMD.md](D3D11-UMD.md).

| Name | Default | Meaning |
|---|---|---|
| `UmdDdi` | 101 | 100: D3D10.0 DDI, feature level 10_0. 101: D3D10.1 DDI, 10_1. 110 and 111 are defined but not implemented (treated as 101). |
| `UmdFeatureLevel` | 0xa000 | Passed to the UMD; not used by it. |
| `UmdDxgi12` | 0 | Reserved for the DXGI 1.2 DDI; not used. |
| `UmdMsaa` | 1 | Multisample answers. 0: none. 1: only in msedge.exe, chrome.exe, msedgewebview2.exe, d3dprobe.exe. 2: every process. 4 and 5 act as 1 and 2. Reboot to change. |
| `UmdRedirect` | 3 at WDDM 2.x, 2 at 1.3 | DXGI redirection. 1: no process (at 2.x a D3D11 window then shows nothing). 2: the browsers above, by name. 3: every process. See [EDGE-PRESENT.md](EDGE-PRESENT.md). The files `C:\mali\noredirect` and `C:\mali\redirect` override it. |
| `UmdReportFL11` | 1 | 0: off. 1: feature level 11_0 and the D3D11.1 interface for Chromium's GPU process only (`--type=gpu-process`). See [CHROMIUM-VIDEO.md](CHROMIUM-VIDEO.md). |
| `UmdCompute` | not set: 1 on the RK3588 while `UmdD3D11Fixes` needs it, else 0 | 1: Direct3D 11 compute shaders in the processes that have feature level 11_0 (Chromium's GPU process), and 11_0 for the test program `cstest.exe`. Applies to processes started afterwards. See [D3D11-FL11.md](D3D11-FL11.md). |
| `UmdD3D11Fixes` | RK3588: 111. Else 0 | A mask of Direct3D 11 corrections. **0 goes back to how it was, `UmdCompute` included.** 1: queries. 2: format answers and `ClearView`. 4: shader instructions. 8: buffers and unordered access views in draws. 16: feature level 11_0 for applications, not in the default. 32: compute shaders through SPIR-V. 64: vertex and pixel shaders through SPIR-V and what else feature level 11_0 requires. 128: geometry, hull and domain shaders, in a build that has them, needs 64. 8 and up need `UmdCompute`. Applies to processes started afterwards; never to the desktop's own (dwm.exe, explorer.exe and others). See [D3D11-FL11.md](D3D11-FL11.md). |
| `UmdCopyOnGpu` | 1 | Texture copies on the GPU. 0: on the CPU. |
| `UmdReadbackOneCopy` | 1 | A read-back present copies the frame once. |
| `UmdMergeSubmit` | 1 | A batch's vertex/tiler and fragment chains go out as one render. |
| `UmdCopyBatch` | 1 | A GPU copy becomes a draw in the open batch, with no flush. |
| `UmdHoldBatches` | 8 | How many batches of a Direct3D device go to the kernel driver as one render, up to 16. 0 or 1: each on its own. [PERF.md](PERF.md#submits) |
| `UmdHoldRamp` | 1 | After a Flush 2 batches go together, then 4, then `UmdHoldBatches`, so that the GPU starts on a frame sooner. 0: always `UmdHoldBatches`. |
| `UmdHoldScope` | 1 | 1: `UmdHoldBatches` in dwm.exe only. 2: in every Direct3D process. |
| `UmdListNamed` | 1 | 1: dwm.exe's renders list the buffers their jobs name, not every live one. 2: in every process. 0: nowhere. WDDM 2.x only. [PERF.md](PERF.md#submits) |
| `UmdCheapBatches` | 1 | A blit or copy joins the batch it draws into, a clear of a whole target is no draw, and shared buffers get no sync files (Mesa patch 0273). 0: as before. |
| `UmdUploadBatch` | 1 | Uploads into one compressed texture are one batch, sent when something reads it. 0: each is submitted at once. |
| `UmdStreamLinear` | 1 | A texture of 1 MiB or more that the CPU overwrites whole becomes linear at the second time, from 16 MiB (not a render target) at the first. 0: at the eighth, as Mesa does. [PERF.md](PERF.md#frames-from-system-memory) |
| `UmdGlPresent` | 0 | 1: an OpenGL program's `SwapBuffers` does not wait for the GPU; a thread draws the frame into the window when it is done. On the G52 a question whether one buffer is in use then also no longer waits for the whole queue. Up to one frame more delay. Not run on a board. See [PERF.md](PERF.md#opengl). |

The last twelve reach running processes within about two seconds.

### Video decode

A change needs a full restart. Details in
[VIDEO-DECODE.md](VIDEO-DECODE.md).

| Name | Default | Meaning |
|---|---|---|
| `UmdVideo` | 2 | 0: off. 1: D3D11.1 interface and a video device with no profiles in mpv, ffmpeg, ffplay, ffprobe, vlc, vdectest, d3dprobe. 2: as 1, with the decoder's profiles when `\\.\VDPU383` opens. 3: as 2 in every process except dwm, logonui, consent. Above 3 counts as 0. |
| `UmdVideoCodecs` | 0 | Profiles offered, bit 0 H.264, 1 HEVC Main, 2 VP9 profile 0, 3 AV1 Main. 0: all four. 1: H.264 only. Read only with `UmdVideo` set. On the RK3588 AV1 (bit 3) only with `UmdVideoAv1` 1. |
| `UmdVideoAv1` | 1 | RK3588 only. 1: AV1 Main on the SoC's AV1 decoder (`ACPI\RKCP0981`, vdpu383.sys `\\.\VPU981`); the profile is listed only when that device answers. 0: no AV1 profile. |
| `UmdAv1Synth` | 0 | AV1 tile wrapping. 0: one OBU_TILE_GROUP. 1: an OBU_FRAME with a 16-byte zero frame header. |
| `UmdVp9Mpp` | 0 | VP9 frame contexts. 0: as the spec says. 1: reset all four on intra frames (as MPP). 2: write the adapted context (as MPP). 3: both. |
| `UmdVideoAsync` | 0 (RK3588: 1) | 1: H.264 and HEVC pictures decoded into the application's texture are queued to their decoder's worker thread instead of waited for one at a time (UMD `D3D10UMD_VDEC_ASYNC=1` does the same). |
| `UmdVideo10Bit` | 0 | RK3576 and RK3588. 1: HEVC Main 10 and VP9 profile 2 decoder profiles with P010 output, and AV1 Main with P010 too; each picture is decoded as NV15 and unpacked into the application's P010 texture on the CPU (no zero copy), but for AV1 on the RK3588, whose decoder writes P010 (copied). Needs the codec's bit of `UmdVideoCodecs`. Board-tested on the RK3588 with ffmpeg (HEVC Main 10 and AV1 10 bit, bit exact) and in Edge; not run on the RK3576. |
| `UmdVideoProcessor` | 0 | 1: the Direct3D 11 video processor also writes NV12 and P010, blends up to four pictures, turns by quarter turns and shows one field of an interlaced frame (bob); 10-bit levels and chroma positions exact. In the processes `UmdVideo` names, those started afterwards. Not run on a board; meant to become the default once it has passed there. See [VIDEO-PROCESSOR.md](VIDEO-PROCESSOR.md). |
| `UmdVideoZeroCopy` | 1 | The decoder writes into the application's texture. 0: copy every picture. |
| `UmdVideoAv1ZeroCopy` | 0 | RK3588 only. 1: its AV1 decoder writes 8 and 10-bit pictures into the application's texture when that has as many rows as the picture rounded up to 16 (720, 2160). 2: also with fewer (Chromium's 1080), only after `vdpu383test --out-rows` has shown that the decoder writes no row more ([VIDEO-DECODE.md](VIDEO-DECODE.md)). 0: every AV1 picture is copied by the CPU. |
| `UmdVideoLarge` | 0 | Pictures larger than 4096x2304. 1: what the chip is said to decode: H.264 on the RK3588, HEVC and VP9 on both, each side up to 8192 and up to 8192x4352 in all, and upright 4K (2160x3840) on both. 2: on the RK3576 also H.264 above 4096x2304, which its datasheet does not promise. AV1 stays at 4096x2304. With 1 or 2, `UmdVideo` 2 also reaches `WWAHost.exe`, which plays Windows Setup's 4500x3000 film. Too much memory beside a 4K desktop on a 4 GB board: Setup's screen stays black ([VIDEO-DECODE.md](VIDEO-DECODE.md), Large pictures). |
| `UmdVideoKmd` | 1 | The decoder's calls go through maliwddm ([CHROMIUM-VIDEO.md](CHROMIUM-VIDEO.md), C2): no process opens `\\.\VDPU383`. 0: the UMD opens it itself, which needs vdpu383.sys's `UserAccess`. |

The decoder driver `vdpu383.sys` (woa-rockchip) has its own key,
`HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP0383\0\Device Parameters`:
`UserAccess` 0 (leave it: players go through maliwddm; 1: desktop processes
may open `\\.\VDPU383`, 2: also low-integrity and app-container processes,
both test boards only, with `UmdVideoKmd` 0) and `Iommu` 1 (the maliwddm
path needs it).

### Display

Read at adapter start. Details in [HDMI-HPD.md](HDMI-HPD.md),
[DISPLAY-MODES.md](DISPLAY-MODES.md) and [DUAL-DISPLAY.md](DUAL-DISPLAY.md).

| Name | Default | Meaning |
|---|---|---|
| `ScanOut` | 1 | The VOP2 reads primaries directly. 0: every frame is copied into the firmware framebuffer. |
| `Rk356xDisplay` | 1 | RK3566 only: the driver drives the VOP2 and HDMI. 0: the desktop is copied into the firmware framebuffer ([RK3566.md](RK3566.md)). |
| `Rk356xIommu` | 0 | RK3566 only: 1, the VOP2 reads primaries directly on both displays. 0: every frame is copied. 2: as 1 without the guard below, for tests. Not board-tested. |
| `Rk356xIommuGuard` | 0 | Written by the driver with `Rk356xIommu` 1. 1: a start has not yet run two minutes without trouble; 2: scan-out failed. Not 0 at a start: frames are copied. Delete it to try again. |
| `Rk356xVopIrq` | 0 | RK3566 only: 1, vsync from the VOP2's interrupt when the firmware lists it as GPU0's fourth, else the timer. Not board-tested. |
| `ScaledModes` | 1 | Below `HdmiHpd` 3: smaller source modes, upscaled by the VOP2. 0: the firmware's size only. |
| `RotateFlips` | 0 | At 180 degrees, the driver also rotates flips of the screen's own size. |
| `HdmiHpd` | 3 on an HDMI boot, 0 on a DSI panel boot (RK3588: 3 on both) | 0: nothing. 1: poll HPD and read the EDID, trace only. 2: report plug, unplug and the EDID to Windows, no mode set. 3: the driver's own HDMI mode set and HDMI audio. A value set by hand wins over the boot default. |
| `HdmiHpdSource` | 0 | HPD bit. 0: `IOC_HDMI_HPD_STATUS` bit 3. 1: bit 6. 2: the GPIO4_PC1 pad. RK3588: 0 LEVEL_INT, 1 HPD_PORT_LEVEL, 2 IHPD_PORT (SOC_STATUS1). |
| `Rk3588HdmiPort` | unset | RK3588 with `HdmiHpd` 1 to 3: 0 HDMI0 only, 1 HDMI1 only. Unset: the firmware's port, then whichever has a monitor. |
| `Rk3588LateHdmi` | 1 | RK3588 with one HDMI output: take over whatever the firmware lit, and set a mode for a monitor plugged in after power on. 0: as before that, a single lit output only; hot plug itself stays on. |
| `HdmiHpdPollMs` | 200 | HPD poll period, 50 to 2000. |
| `HdmiHpdDebounceMs` | 1000 | A level counts after holding this long, 300 to 10000. |
| `HdmiAudio` | 1 | 0: no audio setup after a mode set. |
| `HdmiAudioJack` | 0 | 1: tells the HDMI audio driver (woa-rockchip csaudiork3x) whether a monitor is plugged in, whether it takes audio, and its name, through `\Callback\RkHdmiSink0`. Needs `HdmiHpd` 1 or more, and `HdmiJack` 1 in the audio driver. 0: nothing is sent and the audio endpoint always shows as connected, as before. See [HDMI-HPD.md](HDMI-HPD.md#hdmi-audio-jack-and-monitor-name). |
| `DdcCi` | 0 | 1: DDC/CI on the HDMI output, so the Windows monitor API (brightness, contrast) can reach the monitor. The DDC pins are switched to GPIO for each transfer. Read when Windows asks for the I2C interface (adapter start). See [HDMI-HPD.md](HDMI-HPD.md#ddcci-monitor-brightness). |
| `HdmiDiag` | 0 | 1: VP0 colour bars after the mode set. 2: eight bars and a white frame in the driver's framebuffer. |
| `HdmiExclusive` | 1 | Level 3 on a DSI boot: the panel is reported gone while HDMI is connected. 0: report both (HDMI stays black with one source). Ignored with `HdmiExtend` 1. |
| `HdmiDefault60` | 1 | Level 3: the preferred mode is the monitor's preferred size at the rate nearest 60 Hz. 0: its preferred timing, whatever the rate. |
| `HdmiExtend` | 0 (RK3566 and RK3588: 1) | 1, on a DSI boot with `HdmiHpd` 3: panel and HDMI as an extended desktop. RK3588: HDMI on VP0 next to the panel, board-tested ([DUAL-DISPLAY.md](DUAL-DISPLAY.md)). 0: exclusive. |
| `HdmiDuplicate` | 0; 1 on the TaishanPi 4M | With the panel: 1 allows Duplicate (Win+P), the second display showing the panel's desktop scaled and letterboxed ([DUAL-DISPLAY.md](DUAL-DISPLAY.md)). Board-tested on the RK3588, not run on the RK3576 (there with `HdmiExtend` 1 and `HdmiHpd` 3, HDMI only); leaving Duplicate parks the second display black. Known issue: an orientation change in Duplicate does not apply. With `Displays4` 1: any outputs, also without the panel ([FOUR-DISPLAYS.md](FOUR-DISPLAYS.md#duplicate)), not board-tested. |
| `PanelEdid` | 0 (RK3588, and with `HdmiDuplicate`: 1) | With the panel: gives the panel an EDID so Win+P "PC screen only" and "Second screen only" pick the panel and the external display. Side effect: Windows sees the panel as a new monitor once (scale may reset). |
| `HdmiMaxPixels` | 8294400 (3840x2160; RK3566: 1920x1080, 2560x1440 with `Rk356xIommu` 1) | Size of the level 3 framebuffer; larger modes are not offered. 1280x720 to 4096x2304. When that much contiguous memory is not there at start, 2560x1600 (`Hpd_ReserveFellBack`). |
| `DisplayOffSignal` | 0 | With `HdmiHpd` 3: 1 takes the HDMI and DisplayPort signal away while Windows has the display off, so the monitor sleeps ([HDMI-HPD.md](HDMI-HPD.md#display-off)). 0: the picture goes black, the signal stays. No effect with `Displays4` 1. Not run on a board. |
| `DisplayOffHoldMs` | 10000 | With `DisplayOffSignal` 1: a monitor that drops hot plug while it wakes is reported as unplugged only after this long, at most 60000. |
| `HdmiScrambling` | 1 | Level 3: modes above 340 MHz TMDS (up to 600) with HDMI 2.0 scrambling, for a sink whose EDID has SCDC. 0: nothing above 340 MHz. |
| `Displays4` | 0; 1 on the TaishanPi 4M | RK3588: 1 lets the panel, both HDMI outputs and USB-C be on at once, with the firmware option "Four Displays"; without it the panel and two more. Board-tested with the panel and both HDMI outputs. [FOUR-DISPLAYS.md](FOUR-DISPLAYS.md). |
| `Displays4MaxMHz` | 1260 | With `Displays4` 1: the pixel clocks of all displays together, 100 to 4000. For tests. |
| `UsbcDp` | 0; 2 with a USB-C DisplayPort that `rkusbcpd` runs (TaishanPi 4M; TaishanPi 3M and CM5-IO with the firmware option on, from the second start) | 1, on an HDMI boot with `HdmiHpd` 3: a monitor on USB-C (DisplayPort Alt Mode) as a second display. Needs the firmware option "USB-C DisplayPort (experimental)" too. Also as a third display next to the panel and HDMI (`HdmiExtend` 1). Board-tested on the RK3588; on the RK3576 with one monitor and one cable, plugged in before power-on. 2 adds hot-plug with woa-rockchip's `rkusbcpd` (board-tested on the RK3588 only). [USBC-DP.md](USBC-DP.md). |
| `DpTrace` | 0 | RK3576: 1 reads the DisplayPort hardware back into the trace once after each mode set (`DpRb2_*`), 2 also the VOP2's registers. For a monitor that says "no signal". [USBC-DP.md](USBC-DP.md). |
| `AfbcScanOut` | 0 | RK3588: the VOP2 reads the GPU's compressed (AFBC) frame. 1: for one start only, the driver writes 0 back. 2: every start. Board-tested on the TaishanPi 4M (2026-12-23). [SCANOUT.md](SCANOUT.md). |
| `HwCursor` | 0 | RK3576 and RK3588: 1 the VOP2 draws the mouse pointer ([CURSOR-GAMMA.md](CURSOR-GAMMA.md)); where it cannot, Windows draws it. Add 2: colour pointers are already premultiplied. Add 4: SetPointerPosition's X/Y is the hot spot. Add 8: pointer rows come bottom first. TaishanPi 4M: runs without errors, the look of the pointer not checked yet; not run on the RK3576. |
| `VopGamma` | 0 | RK3576 and RK3588: 1 gamma ramps (Night light, calibration, DXGI) go to the port's gamma LUT. 3: also on an RK3576 VP0 the firmware set up. TaishanPi 4M: ramps load and reset without errors, the colours not checked yet; not run on the RK3576. |
| `Hdmi10Bit` | 0 | RK3576 and RK3588 with `HdmiHpd` 3: 1 HDMI at 10 bits a component where the monitor and the rate allow it, 8 otherwise; on the RK3576 also 10-bit full-screen pictures. 2: the cable only. Not run on a board. [HDR10.md](HDR10.md). |

### GPU clock, temperature, scheduling

Read at adapter start. Details in [PERF.md](PERF.md) and
[PERFDATA.md](PERFDATA.md).

| Name | Default | Meaning |
|---|---|---|
| `GpuClkHigh` | not set: 1 if the firmware reports the GPU rail at 775 mV or more, else 0 | 0: never above 600 MHz. 1: mainline operating points (702 MHz allowed). 2: the vendor's voltages for each level. |
| `GpuRailUv` | 0 | The rail in microvolts, measured another way (550000 to 900000). With a firmware reading too, the lower wins. It never turns `GpuClkHigh` on. |
| `GpuClk` | 0 | The stored start clock, `(parent << 8) \| divider`, written by `m5test clk <p> <d> keep`. 0: 702 MHz with `GpuClkHigh` on, else 594 MHz. |
| `GpuClkRestoreHoldSec` | 0 (90 s) | Seconds below 75 C before the clock comes back after a thermal drop, at most 3600. |
| `GpuDvfs` | 0 | RK3576: 1 moves the G52's clock with the load (`GpuDvfsPreset`, the RK3588's governor) over 198/297/396/500/594 MHz, and 702 only where `GpuClkHigh` allows it. The driver never changes the voltage: only clocks the firmware's rail covers. The temperature guard and the fault policy cap it at 594. A stored `GpuClk` keeps it off. Not on the RK3566, whose clock is the firmware's. |
| `G52ProcessAs` | 0 | RK3576 and RK3566. 1: each process has GPU page tables of its own: it cannot reach another's GPU memory. The RK3588's is `G610ProcessAs`. Not run on a board ([GPU-PROCESS-AS.md](GPU-PROCESS-AS.md#job-manager-rk3566-rk3576-g52processas)). |
| `GpuSegmentMB` | 0 | How much memory all programs together may keep mapped for the GPU, in MB (512 to 3584, rounded down to 64). 0: half of the board's memory, at least 1024 and at most 2048. 1024 is what it was before. Read at a driver start; `m5test mem` and the trace value `SegmentMB` show it. |
| `GpuTimestamps` | 0 | RK3576 and RK3566. 1: the G52's timestamp counter runs and programs can read it: OpenGL timer queries (part of OpenGL 3.3), and Direct3D 11 timestamp queries that are not "disjoint" (with `UmdD3D11Fixes` 1). As on Linux the time is taken where vertices are shaded, so an elapsed time leaves out most of the pixel work. The RK3588 always has them. Not run on a board. |
| `PerfTemp` | 0 | 1: `m5test prof` reads the temperature sensors even when the guard has not mapped them. |
| `PerfData` | 1 | 0: do not answer Task Manager's temperature and clock queries (WDDM 2.x). |
| `TimeSlice` | 0 | Time slice in ms with soft-stop preemption, at most 1000. 0: preempt only between DMA buffers. |
| `PollMs` | 1 | Job status poll period while work is in flight, 1 to 50. |
| `VsyncTimer` | 1 | The emulated vsync keeps the mode's own refresh period on a high-resolution timer. 0: a 16 ms timer, as before 2026-11-28. |
| `HitchMs` | 0 | Not 0: record what goes on around every wait of dwm's of this many ms (5 to 5000) or more, in 768 KB of memory; read with `m5test hitch` ([PERF.md](PERF.md#hitches)). 0: off. |
| `TraceFlush` | 1 | How the driver's periodic trace values reach the disk. 0: Windows writes them out when it does. 1: one flush for each batch. 2: one flush for every value and one a second, as before 2026-12-22; only to compare, it makes the disk and the registry busy ([PERF.md](PERF.md#hitches)). |
| `PreemptAnswer` | 1 | 0: ignore node-0 preemption requests at `TimeSlice` 0. For A/B tests only; it causes TDRs. |

### Mali-G610 (RK3588, `ACPI\RKCP7410`)

Read at adapter start. Details in [G610-M4.md](G610-M4.md).

| Name | Default | Meaning |
|---|---|---|
| `CsfGpu` | 1 | 0: the GPU stays off. The desktop is still copied to the screen; nothing renders. |
| `CsfHangTest` | 0 | 1: allows `m5test csf hang`, the TDR test. Read at each request. |
| `CsfIsolate` | 1 | 1: a GPU fault or hang restarts only the contexts of the process whose job was running; other apps and DWM keep their work. The engine reset keeps the firmware and fails over to a full adapter reset if the group does not stop. Board-tested on the TaishanPi 4M: FurMark kept running through three GPU hangs caused by another program. 0: every program's contexts start again, as before 2026-12-23. |
| `G610Vulkan` | 1 | 1: a Vulkan program may have a CS group of its own with several queues, at most four at once ([VULKAN.md](VULKAN.md) section 11). 0: Vulkan is off, programs find no device. No Vulkan either with `G610Csg` 2. |
| `IgnorePmu` | 0 | 1: start the GPU even when the PMU says PD_GPU is off. |
| `G610Csg` | 1 | 0: one CS group for everyone, as before 2026-12-23. 1: dwm's work runs in a CS group of its own at a higher priority, everything else in the shared one (board-tested). 2: that, and preemption by suspending CS groups (set `EnablePreemption` 1 too): failed on the board, do not use. 3: 1, and that group behind a third (3D) node, so dwm's fences complete apart from other programs'; WDDM 2.x only, board-tested (no desktop hitches under FurMark, FurMark 6 % lower). |
| `CsfFaultLog` | 0 | 1: every GPU memory fault is looked up (which allocation, resident or not, whose job) and written to the trace as `CsfFl_*` ([G610-FAULTS.md](G610-FAULTS.md)). RK3588 only. |
| `AllocListSize` | 256 | How many buffers one render can name, 256 to 4096. For the test in [G610-FAULTS.md](G610-FAULTS.md). |
| `G610ProcessAs` | 0 | 1: each process has a GPU address space of its own: it cannot reach another's GPU memory, and its MMU fault ends only its own work. Turns `CsfIsolate` on; no effect with `G610Csg` 2. Not board-tested ([GPU-PROCESS-AS.md](GPU-PROCESS-AS.md)). |
| `CsfWorkerPrio` | 16 | The priority of the thread that hands work to the GPU and reports it done. 8: an ordinary program's, as before 2026-12-22, to compare. |
| `GpuClkR88` | 750 | The GPU clock in MHz set before the MCU boots, at most 750 (CPLL / 2); up to 600 a GPLL division. 0 leaves the firmware's clock (and `GpuDvfs` off). With `GpuDvfs` it is the top step. Not set and no GPU temperature readable (the firmware did not start the TSADC): the firmware's clock stays (`GpuClkR88NoTemp` 1). A value set here applies even then. If the temperature stops reading later, the clock drops to 198 MHz (`GpuClkR88SensorLost` 1). |
| `GpuDvfs` | 1 | 0: the clock stays at `GpuClkR88` (one drop to 594 MHz at 85 C). 1: load governor, steps 198/297/396/594/750 MHz up to `GpuClkR88`, under the temperature cap (one step down a second at 85 C, up below 83 C) and Windows' passive cooling. 2: the same caps, no load governor. Without a GPU temperature both stay off (`GpuDvfsOff` 10); a sensor that stops reading drops the clock to 198 MHz. [G610-M4.md](G610-M4.md#clock-at-run-time-gpudvfs) |
| `GpuDvfsPreset` | 0 (RK3588: 2) | With `GpuDvfs` 1, how the governor follows the load (RK3588 and RK3576). 0: simple_ondemand every 50 ms, the one board-tested. 1 performance: up within a frame, the top step at the start of a burst, down only after 300 ms. 2 balanced: up within two frames, at least 594 MHz at the start of a burst, down after 150 ms. 3 quiet: at most 594 MHz, up later. Compare them with `tools/windows/gpu-presets.ps1`. |

## Parameters (service key)

Read once per boot. Details in [WDDM2.md](WDDM2.md).

| Name | Default | Meaning |
|---|---|---|
| `WddmProbe` | not set (WDDM 2.0) | 0x1300: force WDDM 1.3. 0x2000 to 0x3100: a one-shot probe at that version (0x2400: Task Manager's GPU temperature on Windows 26100 and later, not confirmed on a board). The driver deletes it when a probe falls back; the next boot is 2.0, or 1.3 after an explicit 0x2000 (2.0 on the RK3588). |
| `WddmProbeKeep` | 0 | 1: no fallback for a probe. |
| `Wddm2Shape` | 0 | 0: physical mode with a copy paging node. 1: also GpuMmu caps and DDIs. |
| `Wddm2Budget` | 1 | 0: no segment budget group or application-target flags. |
| `Wddm2LocalBudget` | 1 | 0: the segment goes in the non-local budget group (bugcheck 0x7E). |
| `Wddm2PowerDdis` | 1 | 0: leave out CalibrateGpuClock and SetStablePowerState (dxgkrnl refuses the start). |
| `Wddm2RotOffset` | 1 | 0: leave out rotation Offset0 (bugcheck 0x113 or 0x1C). |
| `Wddm2AcquireHandle` | 1 | 0: use DxgkCbGetHandleData (black screen at 2.0). |
| `GpuMmuPtSegment` | 1 | Segment id for the page tables with `Wddm2Shape` 1. |
| `PagingMarker` | 1 | An 8-byte marker in paging DMA buffers at 2.x. 0: off. |
| `ProbeWatchdog` | 0 | 1: run the watchdog at 1.3 too (it always runs at 2.x). |
| `ProbeUart` | 0 | 1: one watchdog line a second on the UART, and on a bugcheck its code, parameters, registers, return addresses, and what the driver was doing. |
| `ProbeUartBase` | 0x2AD40000 | The UART's physical base. |
| `ProbeJournalMax` | not set | Lowers the journal limit (400 events, 1500 on a probe; never above 1500). |

The `Wddm2*`, `GpuMmuPtSegment` and `PagingMarker` switches exist to bisect
a failing start; leave them at their defaults.

After a crash with no dump, read these values under
`HKLM\SYSTEM\CurrentControlSet\Services\maliwddm\Parameters`. The driver
writes them; the numbers are in `drivers/maliwddm/stage.h`.

| Value | Meaning |
| --- | --- |
| `LastStep` | The step this load is at (4: running, 0x10 to 0x17: stopping, 0x31: unloaded). |
| `CrashStep` | The last step of the last load that ended while starting, stopping or unloading. Not set for a crash while running: use `ProbeUart` for that. |
| `CrashStepThreads0`, `CrashStepThreads1` | One byte per driver thread when that step began. |
| `CrashStepWddm` | The WDDM version of that load. |
| `CrashSteps` | How many loads ended that way. |

The driver writes these itself; do not set them: `WddmProbeArmed`,
`WddmProbeConfirmed`, `WddmProbeFellBack`, `WddmProbeFellBackBuild`,
`WddmProbeFellBackBoot`, `WddmProbeFellBackReason`,
`WddmProbeFellBackIgnored`, `WddmProbeStage`, `WddmProbeArmedBuild`,
`WddmProbeHardMisses`, `WddmProbeSoftMisses`, `WddmProbeLastMiss`,
`WddmProbeArmFailed`, `WddmProbeUnknown`, `ProbeBoots`, and the journal
under `Services\maliwddm\Probe\Boot<n>`.

## OpenCL

`HKLM\SOFTWARE\wddm-mali-g52`, read when a program loads OpenCL. Details in
[OPENCL.md](OPENCL.md).

| Name | Default | Meaning |
|---|---|---|
| `OpenCL` | 1 | 0: the platform has no Mali device. The environment variable `MALIKM_OPENCL=0` does it for one program. |
| `OpenCLSliceMs` | 50 | Mali-G610 only: a long kernel goes to the GPU in pieces of about this many ms (at most 1000), so that it does not hit Windows' GPU timeout. 0: never cut. `MALIKM_OPENCL_SLICE_MS` overrides it for one program. |

## Set by the INF

`HKLM\SYSTEM\CurrentControlSet\Control\GraphicsDrivers\Scheduler`,
`EnablePreemption` = 0. The INF also writes the UMD and OpenGL ICD names
(`UserModeDriverName`, `OpenGLDriverName` and their `Wow` forms) in the
adapter's key.

## Environment and files

For CI and debugging. When the kernel driver answers, the `D3D10UMD_UMD*`
variables are not read.

| Name | Meaning |
|---|---|
| `D3D10UMD_UMDDDI`, `D3D10UMD_UMDMSAA`, `D3D10UMD_UMDVIDEO`, `D3D10UMD_UMDFL11` | Stand-ins for the settings above when no kernel driver answers (CI). |
| `D3D10UMD_COPYBATCH` | Per-process override of `UmdCopyBatch`. |
| `MALI_HOLD_BATCHES`, `MALI_HOLD_RAMP`, `MALI_LIST_NAMED`, `MALI_CHEAP_BATCHES` | Per-process overrides of `UmdHoldBatches`, `UmdHoldRamp`, `UmdListNamed` and `UmdCheapBatches`. |
| `D3D10UMD_UPLOADBATCH` | Per-process override of `UmdUploadBatch`. |
| `D3D10UMD_STREAMLINEAR` | Per-process override of `UmdStreamLinear`. |
| `D3D10UMD_VDEC_FAKE=1` | Build the decoder's register file and write a known pattern instead of decoding. |
| `D3D10UMD_VDEC_REGLOG=<file>` | Log every register file built. |
| `D3D10UMD_VDEC_ZEROCOPY=0` | Force the video copy path. |
| `D3D10UMD_VDEC_PATH` | `direct`: open `\\.\VDPU383` and not maliwddm; `kmd`: maliwddm only. Unset: maliwddm, else the device. |
| `D3D10UMD_NV12_ALIAS=0` | NV12 plane views are copies of the texture, not aliases of it. |
| `C:\mali\vdec-shared-copy` | Shared decoder textures (Chromium's) are copied into, not decoded into. |
| `C:\mali\dealloc-one` | Closed allocations are freed one `pfnDeallocateCb` each instead of all in one call. Slow; to compare. |
| `C:\mali\present-readback` | A window's blt present reads the frame back on the CPU instead of copying it on the GPU ([EDGE-PRESENT.md](EDGE-PRESENT.md)). Slow; to compare. |
| `C:\mali\open-write` | Surfaces opened from another process are listed as written. Freezes the session at the first flip model present; to compare. |
| `C:\mali\csf-no-shared-list` | RK3588 at WDDM 1.3: window surfaces and primaries are left out of a render's allocation list, as before 2026-12-24. GPU memory faults on the desktop; to compare ([G610-FAULTS.md](G610-FAULTS.md)). |
| `MALI_WGL_PRESENT` | Per-process override of `UmdGlPresent`: `async` or `map` (the old way). |
| `C:\mali\glstats` | A directory: each OpenGL program writes a line of present times into it every 5 s ([PERF.md](PERF.md#opengl)). |
| `MALI_VK_PRESENT=flip` | A Vulkan program's frames go to the window through Direct3D 11 instead of GDI ([VULKAN.md](VULKAN.md), "Getting a frame to the window"). Off by default, not run on a board yet. |
| `MALIKM_FAKE=1` | No device: the shim answers every call itself ([M3.md](M3.md)). 2 also logs each call. |
| `MALIKM_FAKE_LOST=N` | With `MALIKM_FAKE`: the device is lost from the Nth request on; `N-`: it also refuses submissions. For tests. |
| `MALIKM_FAKE_FAIL=N` | With `MALIKM_FAKE`: the Nth request and all after it fail; `N-`: only the Nth. For tests. |
| `MALIKM_TRACE=1` | The shim logs every driver call. |
| `C:\mali\log` | The UMD log directory ([EDGE-PRESENT.md](EDGE-PRESENT.md#umd-log)); a file named `off` in it stops new logs. |
