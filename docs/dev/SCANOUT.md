# Compressed scan-out (AFBC) and overlay planes (MPO)

Can the display engine show the GPU's compressed frame, and can it show a
video without the GPU? The state on 2026-12-23:

| | Possible | State |
|---|---|---|
| AFBC, RK3588 | yes, the overlap is certain | written, behind `AfbcScanOut` (off by default), board-tested on the TaishanPi 4M (2026-12-23) |
| AFBC, RK3576 | yes by its TRM, one layout only | not started; check the GPU first (below) |
| AFBC, RK3566 | yes by mainline Linux | not started, and pointless until its scan-out works |
| MPO, all three | the hardware can | not started; needs a real vertical blank first |

Lines marked **Guess** are not backed by a source or a board.

## AFBC: what each side can do

The GPU side is Mesa 26.2 ([pan_afbc.h], [pan_mod.c], [pan_format.h]). The
display side is mainline Linux ([rockchip_vop2_reg.c],
[rockchip_drm_vop2.c]) and, for the RK3576, its TRM V1.2 part 2, 11.4.1.
There was no RK3566 or RK3588 TRM to check against.

| | Panfrost, G52 (v7) | Panfrost, G610 (v10) |
|---|---|---|
| 16x16 blocks | yes | yes, its default |
| 32x8 blocks | 32 bpp only with split; 16 bpp only without | the same |
| YTR (colour transform) | RGB formats; preferred | the same |
| Sparse | needed to render without a repacking pass | the same |
| Tiled headers | yes | yes |
| Formats used here | BGRA8, RGB10A2 | the same, and 16 bits a channel |
| Alignment | headers 128 bytes, height 16 rows | the same |

| VOP2 | RK3566 | RK3576 | RK3588 |
|---|---|---|---|
| Windows that read AFBC | Cluster0, 1 | Cluster0, 1 | Cluster0 to 3 |
| Esmart, Smart windows | no | no | no |
| Block size | 16x16 | 32x8 | 16x16 |
| Split | optional (then sparse and YTR) | must be on | optional (then sparse and YTR) |
| YTR, sparse | either | either | either |
| Tiled headers | no | no | no |
| RGB formats | 8888, 888, 565, 2101010 | 8888, 888, 2101010 (Linux also 565) | as the RK3566 |
| Width | 4096, a multiple of 4 | 4096 | 4096 |
| Scaling (Linux) | 1/4 to 4 | 1/4 to 4 (TRM: 1/8 to 8) | 1/4 to 4 |
| Rotation | 90, 270, mirror | mirror only | 90, 270, mirror |
| Alpha | per pixel and global | the same | the same |
| Ports | any | VP0, VP1; not VP2 | any |
| Linear in the same window | no | yes | yes |

**What both can do, for a 32 bpp desktop:**

| Chip | Layout | DRM modifier flags |
|---|---|---|
| RK3588 | 16x16, YTR, sparse (what Mesa picks by itself) | `0x0800000000000051` |
| RK3566 | the same | the same |
| RK3576 | 32x8, YTR, sparse, split | `0x0800000000000072` |

Two things to know before the RK3576 or the RK3566:

- A comment in Mesa patch 0099 says the G52's Panfrost does not use
  AFBC here. By the code it would, if `GPU_AFBC_FEATURES` (0x4C) reads 0.
  Nobody has written the value down. If it is not 0, there is no AFBC. The
  driver's trace has it as `AfbcFeatures`.
- The RK3566 copies every frame by default (`Rk356xIommu` 0).

## What else touches a primary

| Who | Today | With a compressed primary |
|---|---|---|
| DWM's own drawing and copies | GPU | works, Panfrost reads and writes it |
| Mouse pointer | drawn by DWM, or an Esmart (`HwCursor`) | works, that window is above |
| Rotation | DWM draws turned, same size | works |
| Flip without scan-out | CPU copy | cannot be read: dropped |
| Blt present from a primary (**Guess:** Desktop Duplication, some screen recorders) | CPU copy | cannot be read: dropped |
| Duplicate, second display | CPU copy | not offered |
| Start, sleep, blue screen | firmware's frame buffer, linear | the driver goes back to the firmware's window |

The rule in the driver: the first time the CPU would have to read a
compressed primary, or the VOP2's IOMMU faults, compressed primaries are
over until the next start. The next flip of one is refused, and dwm.exe is
expected to make a new, linear swap chain. That it does so after a refused
flip was seen once, on the RK3576 (`command.c`, `MwPresent`).

## What it saves

32 bpp, 60 Hz, each way (GPU writes, VOP2 reads). The ratios are Arm's: a
[Vulkan sample][afbc-sample] measured 33% less written for a 3D scene, and
Arm's [product page][afbc-arm] says "up to 50%". Neither is a desktop.

| | Linear | 33% less | 50% less |
|---|---|---|---|
| 1920x1080 | 498 MB/s | saves 164 MB/s | saves 249 MB/s |
| 2560x1440 | 885 MB/s | saves 292 MB/s | saves 442 MB/s |
| 3840x2160 | 1991 MB/s | saves 657 MB/s | saves 995 MB/s |

An idle desktop saves the reading side only. The headers cost 1.6%.

Frame rate: expect little. FurMark here is limited by the GPU's clock, not
by memory (PERF.md). **Guess:** a few percent at most at 1080p, more at 4K
while something else (video, NPU) loads the memory. Memory use goes up by
about 2%: sparse AFBC saves bandwidth, not space.

## The RK3588 code

`drivers/maliwddm/afbc.c`, the values in `afbc_calc.h`
(`tests/afbc-host`), Mesa patch 0145.

- The firmware gives VP2 four layers, bottom first: Cluster2, Cluster3,
  Esmart2 (the desktop today), Esmart3. So a Cluster window is already
  there, under the desktop. The overlay is not rearranged.
- A compressed primary goes into Cluster2 with Esmart2 off; anything else
  goes into Esmart2 with Cluster2 off. Both change at the same frame start.
- The UMD asks before each primary (`MW_ESCAPE_AFBC`). Yes only for source
  0 on the firmware's window, a width of whole 16s up to 4096, no
  Duplicate.

### Trying it

```
reg add "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7410\0\Device Parameters" /v AfbcScanOut /t REG_DWORD /d 1 /f
```

Reboot. **1 is for one start**: the driver writes 0 back before it touches
the display. 2 keeps it on.

### Black screen

1. With `AfbcScanOut` 1: power off and on. It comes up as before.
2. With 2: over SSH, or in WinRE with the SYSTEM hive loaded, set the value
   to 0 and restart.
3. Safe mode: Windows shows Basic Display on the firmware's frame buffer,
   so the value can be changed there (not tried with this driver).
4. The firmware's screen does not use any of this.

### First board test

`m5test perf`, then read `Device Parameters\maliwddm`:

| Value | Good |
|---|---|
| `Afbc_Setting` | 1 or 2 |
| `Afbc_Why` | 0 (1 the window is on no port, 2 no Cluster under it, 3 its power is off) |
| `Afbc_Place` | 0x6242: Cluster2, its layer 4, Esmart2, its layer 6 |
| `T_AfbcFlips` | rises |
| `T_AfbcDenied` | 0 (1 IOMMU fault, 2 a CPU read, 3 a copy, 4 the overlay changed, 5 another source) |

Look for, in this order:

1. A picture at all, and the right colours. Red and blue exchanged:
   `RB_SWAP` in `AFBCD_CTRL`, bit 9.
2. The picture shifted sideways: the window delays. Mainline sets 4 for a
   Cluster window and 23 for an Esmart, but writes only Cluster0's and 1's.
   The driver writes none.
3. Blocks of old picture: the GPU's caches at a flip.
4. A screenshot, a screen recorder, sleep, HDMI unplugged and back,
   Duplicate: each must leave a linear desktop that works.

## Overlay planes (MPO)

### What Windows asks for

The driver reports WDDM 2.0. By Microsoft's pages ([support][mpo],
[hardware][mpo-hw], [presenting][mpo-vidpn]) and the 26100 headers:

- **Caps:** `SupportMultiPlaneOverlay`, `MaxOverlayPlanes` in
  `DXGK_DRIVERCAPS`. Immediate flips and queued overlay flips have caps
  from 2.1.
- **KMD:** `CheckMultiPlaneOverlaySupport` and
  `SetVidPnSourceAddressWithMultiPlaneOverlay` (1.3), their `2` forms
  (2.0), their `3` forms (2.1). `GetMultiPlaneOverlayCaps` is required from
  2.2. **Not known:** whether DWM on Windows 11 still uses the 2.0 forms;
  the one open driver found reports 3.2.
  From a reported 2.3 on, the `3` form of the flip is needed without any
  overlay cap too, and takes every flip ([WDDM2.md](WDDM2.md) section 3.3).
- **UMD:** `pfnGetMultiplaneOverlayCaps`,
  `pfnCheckMultiplaneOverlaySupport`, `pfnPresentMultiplaneOverlay`. Ours
  answer "none".
- **Per plane:** source, destination and clip rectangles, rotation and
  flips, blend (premultiplied alpha), colour space, stretch quality. Plane
  0 is the top one.
- **The hardware must:** switch each plane by itself, plane 0 too; take all
  of one present at one vertical blank; stretch at least one plane with
  more than bilinear filtering; do BT.601 and BT.709, limited and full
  range, on one YUV plane; show black where no plane is.
- **Back to Windows:** which planes were shown, at each vertical blank
  (`CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY`).

### What the VOP2 has

| | RK3566 | RK3576 | RK3588 |
|---|---|---|---|
| Windows | 2 Cluster, 2 Esmart, 2 Smart | 2 Cluster, 4 Esmart | 4 Cluster, 4 Esmart |
| Linear NV12 | Esmart | Cluster and Esmart | Esmart |
| 10 bit | NV15 (packed) | NV15 | NV15 |
| P010 | not in Linux | not in Linux or the TRM | not in Linux |
| Scaling (Linux) | Esmart 1/8 to 8 | Esmart 1/8 to 8, Cluster 1/4 to 4 | as the RK3576 |
| Up filter | bicubic across, bilinear down | the same | the same |
| Overlay | one for all ports | one per port | one for all ports |
| Which port | any window on any port | VP0: Cluster0, 1, Esmart0, 2. VP1: Cluster0, 1, Esmart1, 3. VP2: Esmart0 to 3 | any window on any port |
| z order | free | free | free, but moving a layer to another port moves the ports after it |
| YUV to RGB | 601 limited and full, 709 limited, 2020 | the same; the TRM adds 709 full on Cluster window 0 | as the RK3566 |

709 full range is missing on most windows, so the driver would have to
refuse it there.

### Meeting the video decoder

- 8 bit: H.264, HEVC and VP9 come out as linear NV12, zero copy
  ([VIDEO-DECODE.md](VIDEO-DECODE.md)). An Esmart window can read that.
- 10 bit: the decoder writes NV15, which the VOP2 reads, but Windows has
  no NV15 and is given P010, which the VOP2 does not. 10-bit video would
  stay with the GPU.
- Only primaries have addresses the VOP2 can read (`MwScanMap`). Video
  buffers would need them too.

### What it would save

Full-screen 1080p60 video: DWM reads 187 MB/s of NV12 and writes 498 MB/s,
the VOP2 reads 498 MB/s. With a plane of its own the VOP2 reads 187 MB/s
and the GPU sleeps: about 1 GB/s less. That is more than AFBC saves, but
only while a video plays.

### What goes wrong with MPO

Flicker, black windows and stutter with several monitors, mixed refresh
rates and Chromium's video are reported for years on all vendors'
drivers ([Neowin][mpo-neowin], [TechPowerUp][mpo-tpu]). Users turn MPO off:

```
reg add "HKLM\SOFTWARE\Microsoft\Windows\Dwm" /v OverlayTestMode /t REG_DWORD /d 5 /f
```

Microsoft does not document the value, and reports differ on whether it
still works on 24H2. Our own setting has to be the real switch.

Missing here before a first try:

1. A real vertical blank. Ours is a timer with no tie to the VOP2 (PERF.md),
   so the driver cannot say which planes a frame had. A VOP2 interrupt
   gave WHEA errors on the RK3576 in October 2026.
2. Addresses for video buffers.
3. The UMD's three calls, and the check in the KMD, refusing all it is not
   sure of.
4. `HwCursor` takes the window a video plane would want on both chips.

## windows-sunxi

The sunxi_gpu driver of [BigfootACA/windows-sunxi][sunxi], read at commit
`e75c6962`; the files read say GPL-2.0-or-later. Nothing was copied. What
its code shows, not its status table:

- Compression is a flag on the bound buffer, checked for width and
  alignment, with a registry switch. The same flow as here.
- On its second display a compressed frame is not shown directly, and as
  read, the code then goes on to a CPU copy of the pages with no check that
  they are linear (`wddm_mpo_display.cxx`). This driver refuses instead.
- MPO3 is really there: a check that refuses anything unusual with a
  reason code, rectangles clipped, up to three planes. It runs only with
  their WDDM 2.1 and GpuMmu mode. Its vertical blank for flips goes through
  a timer DPC as well. When a plane cannot be shown it is switched off and
  Windows is told all went well.
- Worth taking for MPO: the reason codes for a refused check.

## Recommendation

1. **AFBC on the RK3588 first.** One layout, the one Mesa uses anyway, and
   a free window in the right place. Test it once on the board; keep it off
   by default until 4K numbers show a gain.
2. **Then the vertical blank interrupt.** MPO needs it, and flips get
   better without MPO.
3. **MPO after that, on the RK3576 first:** each port has its own overlay
   and both kinds of window read linear NV12. 8-bit video, one display.
4. AFBC on the RK3576 when `GPU_AFBC_FEATURES` has been read. RK3566 last.

[pan_afbc.h]: https://gitlab.freedesktop.org/mesa/mesa/-/blob/mesa-26.2.0/src/panfrost/lib/pan_afbc.h
[pan_mod.c]: https://gitlab.freedesktop.org/mesa/mesa/-/blob/mesa-26.2.0/src/panfrost/lib/pan_mod.c
[pan_format.h]: https://gitlab.freedesktop.org/mesa/mesa/-/blob/mesa-26.2.0/src/panfrost/lib/pan_format.h
[rockchip_vop2_reg.c]: https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/gpu/drm/rockchip/rockchip_vop2_reg.c
[rockchip_drm_vop2.c]: https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/gpu/drm/rockchip/rockchip_drm_vop2.c
[afbc-sample]: https://docs.vulkan.org/samples/latest/samples/performance/afbc/README.html
[afbc-arm]: https://www.arm.com/technologies/graphics-technologies/arm-frame-buffer-compression
[mpo]: https://learn.microsoft.com/en-us/windows-hardware/drivers/display/multiplane-overlay-support
[mpo-hw]: https://learn.microsoft.com/en-us/windows-hardware/drivers/display/multiplane-overlay-hardware-requirements
[mpo-vidpn]: https://learn.microsoft.com/en-us/windows-hardware/drivers/display/multiplane-overlay-vidpn-presentation
[mpo-neowin]: https://www.neowin.net/news/microsoft-amd-nvidia-are-all-sleeping-on-windows-11-mpo-display-issues
[mpo-tpu]: https://www.techpowerup.com/forums/threads/disabling-mpo-multiplane-overlay-in-2025.331858/
[sunxi]: https://github.com/BigfootACA/windows-sunxi
