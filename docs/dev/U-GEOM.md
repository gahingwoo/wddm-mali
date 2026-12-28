# u_geom: the interface

`src/gallium/auxiliary/geom` in the patched Mesa (patch 0160) gives a Gallium
context geometry shaders, tessellation, stream output, four vertex streams and
layered rendering on a driver that has vertex, fragment and compute shaders
only. It knows nothing of OpenGL: a frontend uses the ordinary Gallium calls.

## For a frontend (OpenGL, Direct3D)

Nothing to include. If the driver installed it, the context has:

| Call | Takes |
|---|---|
| `create_gs_state`, `create_tcs_state`, `create_tes_state` | `pipe_shader_state` with `type = PIPE_SHADER_IR_NIR`. Takes the shader over, as every driver does |
| `create_vs_state`, `create_fs_state` | as before, NIR or TGSI |
| Stream output | `nir_shader::xfb_info` of the last stage before the rasterizer. `pipe_shader_state::stream_output` is **not** read |
| `set_patch_vertices`, `set_tess_state` | control points of a patch; levels when there is no control shader |
| `draw_vbo` with `MESA_PRIM_PATCHES` or adjacency | direct, indirect, indexed, instanced |
| `create_stream_output_target`, `set_stream_output_targets` | offsets of ~0 append |
| Queries | `PRIMITIVES_GENERATED`, `PRIMITIVES_EMITTED`, `SO_STATISTICS`, `SO_OVERFLOW_*`, by stream |

What the NIR must be:

- I/O as variables or as lowered intrinsics, `info` gathered. Locations are
  `VARYING_SLOT_*`; stages match by location, so a signature has to be mapped
  the same way on both sides.
- Control shader: `info.tess.tcs_vertices_out`. Levels in
  `VARYING_SLOT_TESS_LEVEL_OUTER` and `_INNER`. A Direct3D hull shader is one
  such shader: control point phase, `barrier()`, patch constant phase in
  invocation 0.
- Evaluation shader: `info.tess._primitive_mode`, `.spacing`, `.ccw`,
  `.point_mode`. All that Direct3D puts in the hull shader has to be copied
  here.
- Geometry shader: `info.gs.*`; streams through `emit_vertex` with a stream
  index.
- Uniform buffers 0 to 14. Slot 15 is u_geom's.

Limits:

| | |
|---|---|
| Viewports | 16, one draw for each that is not empty when the geometry shader writes `gl_ViewportIndex`. Primitives of different viewports that overlap are not drawn in their own order |
| `gl_Layer`, `gl_ViewportIndex` as *inputs* of the fragment shader | from the geometry shader; 0 without one. They take the slots of `gl_TexCoord[6]` and `[5]`, as `gl_PrimitiveID` does of `[7]` |
| Buffer writes, images and atomics in VS, TCS, TES, GS | not offered |
| Primitive restart, indirect arguments | read on the CPU: waits for the GPU if the GPU wrote them |
| Tessellation | waits for the GPU when the worst case is over 4 MB a draw, or when a geometry shader, capture or a counting query follows |
| Layers | one draw for each layer |
| `fill_front`, `fill_back` | lines and points for triangles, also after the program's own geometry and tessellation shaders, with culling, depth offset and edge flags |

For feature level 11_0 the buffer writes are not asked for: that is 11_1.

## For a driver

`u_geom.h`, four calls, the rest callbacks and a limit:

| | When |
|---|---|
| `u_geom_init_caps(screen, tessellation)` | after the driver's own caps |
| `u_geom_install(ctx, &driver)` | the context's functions are set, the blitter not yet created |
| `u_geom_blitter_save(ctx, blitter)` | after the driver's `util_blitter_save_*` |
| `u_geom_destroy(ctx)` | after the blitter is destroyed |
| `driver.address` | the GPU address of a buffer |
| `driver.launch_grid` | a grid between the draws, in the same render pass |
| `driver.draw` | the driver's draw, with buffers used by address, and a weight for the budget |
| `driver.draws_indirect` | whether an indirect draw's arguments would be read by the GPU just now |
| `driver.budget`, `driver.spend` | the most shader runs in one submission, and the announcement of a grid's, before which the driver may submit |

Panfrost does it in `panfrost_install_geometry` (patch 0161), for both GPU
kinds. It is built with `-Dpanfrost-geometry=true` and switched on by
`UmdGlVersion` or `PAN_MESA_DEBUG`, 33 (no tessellation) or 40; a frontend that wants it
without OpenGL's version change needs a third switch in
`panfrost_init_geometry`.

The Windows builds take the OpenCL C parts from the `libpan-generated`
artifact, which holds `libpoly.*` and `geom_cl.*` besides `libpan_v*`.
