# Geometry and tessellation shaders by compute

No Mali has the stages. This is how to give them to the Gallium driver, and
so to OpenGL and Direct3D together. Desk study, 2026-12-23: Mesa 26.2.0,
Mesa main of 2026-11-24, [expej](https://github.com/BigfootACA/mesa-expej-windows)
at `118b9f0`, DXVK of 2026-12-23. **Nothing here has run on a board.** What is
not read from a source is marked *guess*.

## Answer

- **Worth it on the G610**, in Gallium Panfrost. On the G52 the same code
  works, for small amounts of geometry; do not offer 11_0 there on the
  strength of it.
- **First**: geometry shaders for direct draws. The lowering is done and
  tested off-board ("Step 1" below); next is the draw path.
- **Not panvk first.** Upstream is doing that for the G610; take it when it
  lands. It does not give DXVK by itself: see below.
- **Cheap and separate**: OpenGL 3.3 without geometry shaders is one debug
  flag away (`PAN_MESA_DEBUG=gl3`), as Mesa does not look for them when it
  picks the version.

## How Mesa does it

`src/poly` is the shared library, from Asahi. In 26.2 Asahi (OpenGL and
Vulkan) uses all of it, KosmicKrisp the tessellation half; Panfrost only
borrows a primitive counting helper.

| Step | Function | Runs as |
|---|---|---|
| Vertex shader, outputs to a buffer | `poly_nir_lower_sw_vs`, `poly_nir_lower_vs_before_gs` | compute, one thread a vertex |
| Count, prefix sum, "pre-GS" | `poly_nir_lower_gs`, `poly_prefix_sum`, `poly_pre_gs` | compute; only for stream output and queries |
| Geometry shader, index buffer only | `poly_nir_lower_gs` | compute; skipped if the topology is static (`optimize_static_topology`) |
| Geometry shader again, one output vertex a thread | `create_gs_rast_shader` | the real vertex shader |
| Hull shader | `poly_nir_lower_tcs` | compute, one group a patch |
| Tessellator: count, prefix sum, emit | `poly_tess_tri_process` and the other two | compute |
| Domain shader | `poly_nir_lower_tes` | the real vertex shader, or compute before a geometry shader |

What it asks of a driver, and what we have:

| Needed | G52 (v7) | G610 (v10) |
|---|---|---|
| Compute with 64-bit global memory | yes | yes |
| Attribute fetch in compute | yes: Panfrost's transform feedback does it (`jm_launch_xfb`) | yes (`csf_launch_xfb`) |
| Several grids and a draw in one batch | yes: job chain with barriers. `panfrost_launch_grid` flushes, `panfrost_launch_grid_on_batch` does not | yes: scoreboard waits |
| Indirect dispatch | yes | yes |
| Indirect draw | not in Gallium (read back on the CPU); libpan has kernels that patch the jobs, used by panvk | yes |
| Index range of a GPU-made index buffer | must be given: varyings are allocated from it before the draw | not needed: the tiler allocates |
| GPU heap | none; direct draws need none, sizes are known on the CPU | same |
| Memory writes from the real vertex shader | no | no: so stream output from a geometry shader must run as compute as well |

Two assumptions of `src/poly` in 26.2 are wrong for Mali. `poly_prefix_sum`
expects warps of 32 (ours are 8 and 16); fixed in
[!47273](https://gitlab.freedesktop.org/mesa/mesa/-/merge_requests/47273),
still open. `poly_nir_lower_tcs` expects a patch to fit in one warp and
weakens its barriers to that; hull shaders with more than 8 (G52) or 16
(G610) control points need group barriers. I found no fix for the second.

A third thing cost time, not correctness: libpoly branched on the input
topology before it looked for a static output topology, so every shader with
lines or triangles as input got the index buffer pass. 0160 flattens the
branches first. Mesa main of 2026-11-24 has the same loop.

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
- Stream output: from a vertex shader Panfrost has it, not indexed; from a
  geometry shader it needs count, prefix sum and the last step as compute.
- `SV_ViewportArrayIndex` and `SV_RenderTargetArrayIndex`: Gallium Panfrost
  draws to one layer and one viewport. Layers need a tiler context for each
  (v7) or each group of eight (v10), as panvk does.
- 11_0 wants more than these stages: [D3D11-FL11.md](D3D11-FL11.md).

## OpenGL 3.2, 3.3 and 4.0

"Reported" is `panfrost_init_screen_caps` in 26.2; the version rule is
`compute_version` in Mesa's `version.c`. We report 3.1.

| Version | Feature | G52 | G610 |
|---|---|---|---|
| 3.2 | Geometry shaders | missing: this document | missing |
| 3.2 | Layered framebuffers | missing | missing |
| 3.2 | Multisample textures, seamless cube maps, depth clamp, provoking vertex, base vertex, fences | present | present |
| 3.2 | Wireframe (`glPolygonMode`, older than 3.2) | missing in the driver; a geometry shader can emulate it | same |
| 3.3 | Dual source blending, sampler objects, instanced arrays, 10-bit formats, swizzle | present | present |
| 3.3 | Timer queries | with `GpuTimestamps` 1, not run on a board | present in the shim |
| 4.0 | Tessellation | missing: this document | missing |
| 4.0 | Doubles | emulated by Mesa (`nir_lower_fp64_full_software`), to be switched on; large, slow shaders | same |
| 4.0 | Sample shading, interpolation at a sample | present | present |
| 4.0 | `textureGather`, four components and offsets | present | present |
| 4.0 | `textureQueryLod` | not reported; the Bifrost compiler has it (`bi_lower_lod`) | present |
| 4.0 | Indirect draws | present, arguments read on the CPU | present |
| 4.0 | Transform feedback 2 and 3 | present but for vertex streams | same |
| 4.0 | Four vertex streams | missing: with stream output from geometry shaders | same |
| 4.0 | Cube map arrays, RGB32 buffer textures, blending for each target | present | present |
| 4.0 | Subroutines, `precise`, dynamic indexing of samplers and buffers | in Mesa's GLSL compiler; indexing not tested | same |

Mesa computes 3.3 and 4.0 from extensions and the GLSL level, not from
geometry shaders or layers. A version number is therefore no proof that they
work.

## Cost

Memory of a draw, from the formulas in `poly/geometry.h`:

| Buffer | Size | Example |
|---|---|---|
| Vertex outputs | vertices x instances x outputs x 16 bytes | 100,000 triangles as a list, position and 3 varyings: 19 MB |
| Index buffer, dynamic topology only | 4 bytes x worst-case indices x primitives | 10,000 primitives, 12 vertices each: 640 KB |
| G52 only: varyings over the index *range*, both factors rounded up to a power of two | outputs x 16 bytes | the same draw: 262,144 vertices, 17 MB at 4 outputs, mostly never written |
| Tessellated patch at factor 64 | 8 bytes a point, 4 an index | triangle 100 KB, quad 130 KB |

maliwddm has one segment of 1 to 2 GB for the whole desktop and no memory that grows
on a fault. panvk's heap for indirect draws is 128 MB, allocated whole on
CSF: too much here for every process.

Shading: the geometry shader runs once for each **output vertex** (and once
more for a dynamic topology), each time in full. Work grows with the square
of `max_vertices`: four vertices cost 4 runs, a hundred cost 100 runs of a
hundred.

Synchronisation: one barrier after each grid, all ahead of tiling, in the
same batch. The tiler sees an ordinary draw; the tile buffer is neither
stored nor loaded again. That holds only while nothing is read back on the
CPU. Vertex shading loses two things: the index-driven reuse of shared
vertices (step 1 shades every index) and position-only shading before
culling.

*Guess*, for the G52 (two or three cores): point sprites, wide lines and
wireframe over a few thousand primitives are fine. Too slow to be worth it:
shadow volumes and layered cube rendering over whole scenes, `max_vertices`
of dozens and more, and tessellation at high factors. Not offering
tessellation on the G52 loses little.

## Steps

Each goes behind a setting that is off, and is tested alone.

| | Step | Test | CI without a board |
|---|---|---|---|
| 1 | **Done**: lowering and sizes (Mesa patch 0160, `pan_geom.c`) | `tests/geom-host` | images on llvmpipe, compiled for both GPUs |
| 2 | Draw path: `create_gs_state`, the three steps in one batch, resources of the geometry stage; not indexed, then indexed, instanced; index range on v7 | piglit `spec/glsl-1.50/execution/geometry`, `gsso` 1, 4 | jobs built on the emulated driver (`MALIKM_FAKE`), no pixels |
| 3 | Direct3D geometry shaders through dxbc-spirv, on top of `d3d-sm5` | `gsso`, new `d3d11gaps` cases against WARP | softpipe against WARP; expej's host test |
| 4 | Primitive restart, indirect draws, adjacency | piglit `arb_draw_indirect`, dEQP-GLES31 `geometry_shading` | lowering only |
| 5 | Stream output and its queries, four streams; warp size in the prefix sum | `gsso` 2, 3, 5, 6; piglit `ext_transform_feedback`, `arb_transform_feedback3` | prefix sum on llvmpipe |
| 6 | Layers and viewports | piglit `arb_fragment_layer_viewport`, `d3d11gaps` | no |
| 7 | OpenGL: `textureQueryLod` and timestamps on the G52, doubles; report 3.3 | piglit of each extension | shader compile |
| 8 | Hull and domain shaders with a CPU-known upper bound, G610 first | dEQP-GLES31 `tessellation`, WARP comparison | lowering on llvmpipe, as step 1 |
| 9 | Report OpenGL 4.0; 11_0 with the rest of its table | CTS `KHR-GL40`, `d3d11diff` | no |

In parallel, when it is released: a Mesa with !44118 and !47273 for the
Vulkan driver on the G610.

## Step 1

Mesa patch 0160 adds `pan_geom.c`: the vertex and geometry shader in, the
three shaders and the sizes of a direct draw out. It is built only with
`-Dpanfrost-geometry=true`, off by default and off in every shipped build,
and the driver does not call it. Refused so far: stream output, more than one
stream, memory writes.

`tests/geom-host` draws eleven geometry shaders twice on llvmpipe, with its
own geometry stage and with ours, over the list, strip, fan, loop and
adjacency types, with and without indices, one and three instances. CI,
2026-12-23: not one pixel differs in any of them, and leaving out the vertex
step changes every one, as it must. All compile for the G52 and the G610
without spilling.

What it does not show: that Mali runs the result, that Panfrost's attribute
fetch and barriers behave, or any speed.

## What this will not give

- DXVK or VKD3D.
- Feature level 11_0 or OpenGL 4.0 by itself: the tables above and
  [D3D11-FL11.md](D3D11-FL11.md) have the rest.
- Vertex shader memory writes, so no full 11_1.
- The speed of a GPU with the stages.
