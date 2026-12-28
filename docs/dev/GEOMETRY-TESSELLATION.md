# Geometry and tessellation shaders by compute

No Mali has the stages. `src/gallium/auxiliary/geom` (Mesa patch 0160, called
u_geom here) gives them to a Gallium driver, and so to OpenGL and Direct3D
together. What ran on a board: [OPENGL-4.md](OPENGL-4.md). What is not read
from a source or measured is marked *guess*.

- What OpenGL gets from it, the test numbers, the setting: [OPENGL-4.md](OPENGL-4.md)
- How to call it, from a frontend or a driver: [U-GEOM.md](U-GEOM.md)

It is worth it on the G610. On the G52 the same code works, for small amounts
of geometry.

## A draw

`src/poly` is Mesa's shared library for this, from Asahi. u_geom sits between
the frontend and the driver, and turns one draw into these steps. A draw that
uses none of the stages goes straight through.

| Step | Runs as | When |
|---|---|---|
| Vertex shader, attributes fetched in the shader, outputs to a buffer | compute, one thread a vertex | always |
| Control shader | compute, one group a patch | tessellation |
| Tessellator: count, sum, emit | compute | tessellation |
| Evaluation shader | the real vertex shader, or compute if a geometry shader or capture follows | tessellation |
| Geometry shader: count, sum, "pre" | compute | stream output or a query counts |
| Geometry shader: index buffer | compute | the number of vertices depends on the input |
| Geometry shader: stream output | compute | capture |
| Geometry shader: one output vertex a thread | the real vertex shader | always, once for each layer |

On Panfrost all grids of a draw go into the draw's own batch, with barriers
(v7) or scoreboard waits (v10), so the render pass is not cut.

Two assumptions of `src/poly` in 26.2 are wrong for Mali. `poly_prefix_sum`
expects warps of 32 (ours are 8 and 16): u_geom sums in one thread instead.
`poly_nir_lower_tcs` expects a patch to fit in one warp and weakens its
barriers to that: u_geom widens them to the group first. And libpoly looked
for a static output topology after it had branched on the input topology, and
so missed it: 0160 flattens the branches first.

## Long work

Windows resets a GPU after two seconds of one submission. Patch 0204 counts
the shader runs ahead of the rasterizer (a geometry shader's times 1 +
vertices / 8, a guess) and submits before there are more than `PAN_GEOM_BUDGET`,
4 million. By the G610's speeds in `gl40test` that is 20 ms of the shortest
vertex shaders and 110 ms of evaluation shaders. A grid or draw with more is cut:

| | How | The shader's IDs |
|---|---|---|
| Grids | rows of workgroups, or parts of one | a base from the uniform buffer is added |
| Lists of one instance, dynamic topologies | ranges of indices | as they are; not if the fragment shader reads the hardware's `gl_PrimitiveID` |
| Instances, G610 only | runs of instances | the hardware's first instance (`INSTANCE_OFFSET`) |

In one piece: strips, instanced draws on the G52, draws whose size only the
GPU knows. A shader that loops for long is not seen either.

## Work elsewhere

| | State |
|---|---|
| [!44118](https://gitlab.freedesktop.org/mesa/mesa/-/merge_requests/44118) panvk geometry shaders, CSF only | merged 2026-11-17, after 26.2; behind `panvk_enable_gs_xfb`, with known failures and a performance regression |
| [!47273](https://gitlab.freedesktop.org/mesa/mesa/-/merge_requests/47273) panvk transform feedback | open |
| [!46383](https://gitlab.freedesktop.org/mesa/mesa/-/merge_requests/46383) instance ID on the G610 | open; `LD_ATTR` wants one instance ID in each quad, so vertices are padded to four. We do the same |
| Tessellation in panvk; either stage in Gallium Panfrost | none found (searched merge request titles, 2026-12-23) |

**expej** (PowerVR BXM, Windows, Mesa 26.1). The PowerVR has a geometry
stage in hardware: its compiler emits `uvsw.emit` and `uvsw.cut`
(`pco_trans_nir.c`). It has no tessellator: `native_draw_patches` runs the
hull shader and the `src/poly` tessellator as compute and the domain shader
as a vertex shader, as we would. So:

| Part | For us |
|---|---|
| `DxbcNir.cpp`, `DxbcNir.h` and their `dxbc_nir_test.cpp` (MIT) | **take**: hull, domain, geometry and compute shaders from DXBC to NIR through [dxbc-spirv](https://github.com/doitsujin/dxbc-spirv) (MIT), with a host test |
| Hull and domain entry points in `D3D11Device.cpp`, `Shader.cpp` (MIT) | **take**, merged by hand into our patched frontend |
| `tgsi_to_nir` geometry shaders, `7c7783b` (MIT) | spare: only if a shader fails on the path above |
| `float64.glsl`, `sunxi_float64_spv.h` (BSD 3-clause, SoftFloat) | take for doubles in shader model 5; OpenGL has its own in Mesa |
| Geometry shader code | does not carry over |
| `native_draw_patches` | the order of the steps only: it waits for the GPU between them |

Its claims, checked in the code only: it reports GLSL 4.10 and 11_1, but its
geometry stage refuses extra vertex streams, buffers and images, and patches
with primitive restart are refused. OpenGL 4.0 wants the streams.

## Which layer first

| | Gallium Panfrost | panvk |
|---|---|---|
| Gives | OpenGL 3.2 and up, Direct3D geometry, hull and domain shaders in our own UMD | zink, native Vulkan programs |
| Chips | both | G610 (upstream has no G52 path) |
| Already written | nothing upstream | geometry shaders; about 800 lines to move back to 26.2 |
| Still missing for DXVK | | see below |

DXVK refuses a device without `geometryShader`, but also without
`fillModeNonSolid`, `multiViewport`, `shaderClipDistance` and
`shaderCullDistance`. panvk on Mesa main sets all four to false. Without
`tessellationShader` DXVK then stops at 10_1 (`GetMaxFeatureLevel`). So it is
a chain of five features plus tessellation, not one.

## What Direct3D needs besides

- Hull and domain shaders do not survive TGSI in a usable form. Use the DXBC
  to NIR path for those two and for geometry shaders; leave vertex and pixel
  shaders on TGSI until it has proved itself. Branch `d3d-sm5` brings
  dxbc-spirv in for compute shaders already (`UmdD3D11Fixes` 32): build on
  it, not beside it.
- Feature level 10_0 has required geometry shaders and stream output all
  along; our creates fail today.
- Stream output from any stage is in u_geom, if the shader comes with
  `xfb_info`.
- `SV_RenderTargetArrayIndex` and `SV_ViewportArrayIndex` work as outputs, by
  one draw for each layer and viewport, and as inputs of the pixel shader
  (0165).
- 11_0 wants more than these stages: [D3D11-FL11.md](D3D11-FL11.md).

## Cost

Memory of a draw, from the formulas in `poly/geometry.h`:

| Buffer | Size | Example |
|---|---|---|
| Vertex outputs | vertices x instances x outputs x 16 bytes | 100,000 triangles as a list, position and 3 varyings: 19 MB |
| Index buffer, dynamic topology only | 4 bytes x worst-case indices x primitives | 10,000 primitives, 12 vertices each: 640 KB |
| G52 only: varyings over the index *range*, both factors rounded up to a power of two | outputs x 16 bytes | the same draw: 262,144 vertices, 17 MB at 4 outputs, mostly never written |
| Tessellated patch at factor 64 | 8 bytes a point, 4 an index | triangle 100 KB, quad 130 KB |

maliwddm has one 1 GB segment for the whole desktop and no memory that grows
on a fault. panvk's heap for indirect draws is 128 MB, allocated whole on
CSF: too much here for every process.

Shading: the geometry shader runs once for each **output vertex** (and once
more for a dynamic topology), each time in full. Work grows with the square
of `max_vertices`: four vertices cost 4 runs, a hundred cost 100 runs of a
hundred.

Synchronisation: one barrier after each grid, all ahead of tiling, in the
same batch. The tiler sees an ordinary draw; the tile buffer is neither
stored nor loaded again. That holds only while nothing is read back on the
CPU: see the limits in [U-GEOM.md](U-GEOM.md). Vertex shading loses two
things: the index-driven reuse of shared vertices (every index is shaded) and
position-only shading before culling.

*Guess*, for the G52 (two or three cores): point sprites, wide lines and
wireframe over a few thousand primitives are fine. Too slow to be worth it:
shadow volumes and layered cube rendering over whole scenes, `max_vertices`
of dozens and more, and tessellation at high factors. Not offering
tessellation on the G52 loses little.

## What this will not give

- DXVK or VKD3D.
- Feature level 11_0 by itself: [D3D11-FL11.md](D3D11-FL11.md) has the rest.
- Vertex shader memory writes, so no full 11_1.
- The speed of a GPU with the stages.
