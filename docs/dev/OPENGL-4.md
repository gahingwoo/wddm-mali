# OpenGL 3.2 to 4.0

The driver reports **OpenGL 3.1**, and that does not change until a board has
passed the test ([Chinese, 10 minutes](OPENGL-4-TEST.zh.md)). For one program
a variable in its environment asks for more:

```
set PAN_MESA_DEBUG=gl33
set PAN_MESA_DEBUG=gl40
```

`gl33`: geometry shaders and OpenGL 3.3. `gl40`: tessellation and OpenGL 4.0
as well. No setting of the driver and no reinstall is needed.

**In CI only so far, on no board.** The shader stages run through
compute shaders: [GEOMETRY-TESSELLATION.md](GEOMETRY-TESSELLATION.md).

## What each version asks for

From `compute_version` in Mesa 26.2.0 (`src/mesa/main/version.c`), plus what
the specification asks for and Mesa does **not** check, in *italics*.
States: **have**, there before this work; **new**, added here; **software**,
Mesa or the CPU does it; **missing**.

### 3.2

| | G52 | G610 |
|---|---|---|
| GLSL 1.50 | new | new |
| *Geometry shaders* | new, compute | new, compute |
| *Layered framebuffers* | new, one draw a layer | same |
| *`glPolygonMode` with lines and points* (older than 3.2, and missing in 3.1) | new, compute | new, compute |
| *Queries and stream output behind a geometry shader* | new, compute | new, compute |
| `ARB_depth_clamp`, `ARB_draw_elements_base_vertex`, `ARB_fragment_coord_conventions`, `EXT_provoking_vertex`, `ARB_seamless_cube_map`, `ARB_sync`, `ARB_texture_multisample`, `EXT_vertex_array_bgra` | have | have |

### 3.3

| | G52 | G610 |
|---|---|---|
| GLSL 3.30 | new | new |
| `ARB_blend_func_extended`, `ARB_explicit_attrib_location`, `ARB_instanced_arrays`, `ARB_shader_bit_encoding`, `ARB_texture_rgb10_a2ui`, `ARB_vertex_type_2_10_10_10_rev`, `EXT_texture_swizzle` | have | have |
| *`ARB_sampler_objects`, `ARB_occlusion_query2`* | have | have |
| `ARB_timer_query` | new, **software**: the driver has no GPU timestamps, so it waits for the GPU and takes the CPU's time | have |

### 4.0

| | G52 | G610 |
|---|---|---|
| GLSL 4.00 | new | new |
| `ARB_tessellation_shader` | new, compute | new, compute |
| `ARB_gpu_shader5` (comes with GLSL 4.00) | gather, bit operations, interpolation: have. Geometry shader instances and streams: new, compute | same |
| `ARB_gpu_shader_fp64` | new, **software** | new, **software** |
| `ARB_transform_feedback2` | have; new code with `gl40` | same |
| `ARB_transform_feedback3`, four streams | new, compute | new, compute |
| `ARB_draw_indirect` | have, **software**: the CPU reads the arguments | have; read by the CPU if a stage of ours is in use |
| `ARB_texture_query_lod` | new; the compiler had it, the driver did not say so | have |
| `ARB_sample_shading`, `ARB_draw_buffers_blend`, `ARB_texture_cube_map_array`, `ARB_texture_buffer_object_rgb32` | have | have |
| *`ARB_shader_subroutine`*, *`ARB_texture_gather`* | have, in Mesa's compiler | same |

From 4.1 there is `ARB_viewport_array` with 16 viewports (one draw for each).
4.1 itself is not reported: `ARB_vertex_attrib_64bit` is missing.

Not as the specification has it:

- Primitives of different layers or viewports that overlap are not drawn in
  their own order, but layer by layer.
- `glPolygonMode` with different modes for front and back takes that of the
  front. Quad strips and polygons show the lines between their triangles.
- Mesa's own list of tests that fail on a G610 and a G52
  (`src/panfrost/ci`) goes for the driver under this as well.

## Test numbers

@@NUMBERS@@

## What doubles cost

@@FP64@@
