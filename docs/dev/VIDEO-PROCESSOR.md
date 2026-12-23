# The Direct3D 11 video processor

`ID3D11VideoProcessor` turns decoded pictures into what a program shows:
colour conversion, scaling, rotation, one field of an interlaced frame,
pictures over each other. Here it is drawn by the GPU's 3D engine with
fragment shaders. It exists where the video interface does: in the
processes `UmdVideo` names ([VIDEO-DECODE.md](VIDEO-DECODE.md)).

There are two. `UmdVideoProcessor` 0, the default, is the first one (Mesa
patch 0079). 1 is the one described here (Mesa patch 0174, `VideoBlit.cpp`).
Not run on a board; it is to be the default once it has passed there.

## Turning it on

```
reg add "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7410\0\Device Parameters" /v UmdVideoProcessor /t REG_DWORD /d 1 /f
```

(`RKCP7402` on the RK3576.) Programs started afterwards use it. Delete
the value to go back.
`UmdVideo` 3 adds the programs that use Media Foundation in their own
process, such as Media Player.

## What each one answers

| | 0 | 1 |
|---|---|---|
| In | NV12, P010, B8G8R8A8, B8G8R8X8, R8G8B8A8 | the same; P010 only with `UmdVideo10Bit` |
| Out | the RGB formats | the RGB formats, NV12, P010 |
| Matrix, range | BT.601, BT.709; studio, full | the same, and BT.2020 in studio range for P010 |
| 10-bit levels | taken for 8-bit ones: white 254, grey tinted by one code | exact |
| Chroma position | centred, half a luma texel off | left, as the DXGI colour spaces and the codecs' default say |
| At the edge of the source rectangle | mixes in what is outside | does not |
| Streams | 1 | 4, blended by stream and pixel alpha |
| Rotation | no | 90, 180, 270 degrees |
| Interlaced | says bob, shows both fields | bob: one field, interpolated |
| Past and future frames | 0 | 0 |
| Failure | says success | returns an error |

Scaling is bilinear in both.

## Not there

- HDR, and BT.2020 beyond the matrix; both are left for later. The driver's interface is Direct3D 11.1, which
  knows BT.601 and BT.709 only; the runtime hands every other DXGI colour
  space over as "undefined" (CI probe, Windows 11 26200). 1 takes that for
  BT.2020 in P010; 0 takes it for BT.601. The wider primaries and the PQ or
  HLG curve are not converted, so HDR video comes out flat, and
  `CheckVideoProcessorFormatConversion` says no to BT.2020. Naming them needs
  the WDDM 2.0 device interface.
- R10G10B10A2 and 16-bit float, YUY2 and AYUV.
- Output textures bound for a video encoder, as FFmpeg's `scale_d3d11` makes
  them.
- Deinterlacing with other frames (adaptive, motion compensated), inverse
  telecine.
- A better filter than bilinear: below half size it skips source pixels.
- Brightness, contrast, hue, saturation; pixel aspect ratio, luma key,
  palettes, stereo.
- Render target views of a plane of an NV12 texture.
- Overlap with the rest of the GPU's work: each blit waits for the device
  before it and for the GPU after it.

## What programs need

From their sources, December 2026:

| Program | Uses |
|---|---|
| Edge, Chrome, with DirectComposition | the display path of a video layer (`swap_chain_presenter.cc`): NV12 or P010 in, B8G8R8A8 out where there are no hardware overlays, as here; `ID3D11VideoContext1` colour spaces, source, destination and target rectangles, one progressive stream |
| Edge, Chrome, `--disable-direct-composition` | nothing: their own shaders read the planes |
| Chromium's decoder, when it copies pictures | the same size and format in and out: NV12 to NV12, P010 to P010, bound as render target and shader resource. Not when it binds the decoder's textures, as here |
| mpv | nothing by default; `--vf=d3d11vpp` scales, converts and deinterlaces: NV12 out from NV12, P010 out from P010; it takes rate conversion 0 when none is adaptive |
| FFmpeg `scale_d3d11` | NV12 or P010 out, bound as render target and video encoder input |
| Media Foundation (Media Player, Films & TV) | closed; the interface asks for NV12 in, B8G8R8A8 out, rectangles, background, frame format |

## Tests

| Test | What it runs | Bound |
|---|---|---|
| `make -C tests/vp-host run` | the matrices, `video/vpcolor.h`, against the H.273 equations and published coefficients | half a code and 0.01 |
| `make -C tests/vp-host run-blit MESA=...` | the drawing code and its shaders in Mesa's TGSI interpreter, 68 blits | half a code and 0.02 |
| `vdectest <umd> --vpnew` | the same blits through the D3D11 runtime (mesa.yml on softpipe) | 0.1 in CI; on a Mali each case's own limit |

WARP has no video processor (`D3D11CreateDevice` with video support fails
on it), so there is nothing of Microsoft's to compare with. The reference is
`tools/windows/vdectest/vpmodel.h`, in double precision
from the definitions. The pictures are random codes. Blended ones may be a
code further off, since each layer is rounded. Limits on a Mali, beyond the
rounding (`vp_mali_bound` in `vpcases.h` has the reasons): a copy into the
same space 0, unscaled 0.25 of a code (0.5 at 10 bits), scaled 1.25 (4.5 at
10 bits).

`tools/windows/vp-test.ps1` runs it all on a board in one command, over SSH,
with the speed of the old and the new processor, and puts the settings back.
[VIDEO-PROCESSOR-TEST.zh.md](VIDEO-PROCESSOR-TEST.zh.md) (Chinese) has that
and what a person has to look at.
