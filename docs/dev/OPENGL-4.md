# OpenGL 3.2 to 4.0

OpenGL is 3.1 by default. What a program gets with 4.0, for users:
[OPENGL.md](../OPENGL.md). How the version is decided, in order
(`panfrost_gl_version`, `mesa-patches/0200-panfrost-OpenGL-3.3-and-4.0-by-UmdGlVersion.patch`):

1. `PAN_MESA_DEBUG=gl31`, `gl33` or `gl40`, for one process.
2. `UmdGlVersion` 31, 33 or 40 in maliwddm's settings, read when a process
   makes its first context.
3. 3.1.

`gl40test --contexts 40` checks every way to ask.

## The board runs of 25 December, and since

**On the G610** (TaishanPi 4M, 25 December, f73dca2): `gl40test` passes 11 of 11
for 3.3 and 24 of 24 for 4.0, twice, and all 91 steps of `--dump-tess` agree with
the software renderer. The G52 passed 11 and 23. The shader stages run through
compute shaders: [GEOMETRY-TESSELLATION.md](GEOMETRY-TESSELLATION.md).

What failed there, and the fixes, none of which has run on a board:

| Failed | Cause | Fix | Checked in CI by |
|---|---|---|---|
| Godot 4.8: "Failed to create native OpenGL window" | It sets the pixel format of its window twice; Mesa refused the second time | 0201 | `gl40test --godot` |
| FurMark 2: "OpenGL 3.2 required" | It asks for no version and got 3.1 | 0200 | `--contexts` |
| GiMark reset the G610 once, a job of 2.2 s | Not proved. A frame took 0.4 s, and nothing kept a submission short | 0204, 0202 | `--long`, and `gl40test` and piglit in tiny pieces |
| G52, `equal_spacing` | A small tessellated draw is an indirect one. The G52 reads those on the CPU, before the GPU had written it. The G610 does so inside an occlusion query | 0203 | `GEOM_TEST_CPU_INDIRECT` |

GiMark is a test of instancing. It is not known to use a stage of ours, so 0204
counts plain draws too. Its score of that day, 1835 frames in 20 s, is no
speed: it ran at 3 a second before the reset, and most likely drew nothing after.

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
| `ARB_timer_query` | new. With `GpuTimestamps` 1 the GPU's own clock; without it **software**: it waits for the GPU and takes the CPU's time | have |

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
4.1 itself is not reported: GLSL 4.10 and `ARB_shader_precision` are missing.

Not as the specification has it:

- Primitives of different layers or viewports that overlap are not drawn in
  their own order, but layer by layer.
- `glPolygonMode` with lines: quad strips and polygons show the lines between
  their triangles.
- Mesa's own list of tests that fail on a G610 and a G52
  (`src/panfrost/ci`) goes for the driver under this as well.

## Test numbers

CI, no board. The same code sits in Mesa's software renderer there, and each
list runs twice: with the renderer's own stages, then with ours.

| | Pass with its own | Pass with ours | Fail with ours only |
|---|---|---|---|
| `gl40test` (`tools/windows/gl40test.cpp`) | 24 | 24 | 0 |
| piglit for 3.2 and 3.3 | 2456 | 2421, 36 need 4.0 | 0 |
| piglit for 4.0 | 4363 | 4352, 12 need more than 4.0 | 0 |
| piglit for doubles, in software | 1632 | 1632 | 0 |
| all of piglit's programs | 6552 | 6505, 42 need more than 4.0 | 6, `known-40.txt` |
| all of piglit's shader tests, less doubles | 18308 | 14486, 3823 need more than 4.0 | 0 |
| Khronos' tests for 3.2 | 5658 | 5644, 13 not offered | 1, below |
| Khronos' tests for 3.3 | 9603 | 9579, 22 not offered | 2, below |
| Khronos' tests for 4.0 | 10499 | 10401, 23 not offered | 75, below |

What passes with its own and not with ours, and why, is in `tests/gl/known-*.txt`.
The 78 of Khronos have `#version 420` in a shader, which a 4.0 context refuses;
with 4.20 allowed all 78 pass. `[wide]` in a commit message runs the last five
lists, `[cts]` those of Khronos, `[cts known]` the 78.

With every grid and draw in pieces of 200 shader runs (`[pieces]` in a commit
message) the lists of 3.3, 4.0 and doubles give the same as in one piece.

On the emulated G52 and G610 the driver builds every shader and every job of
3600 of these tests, one known crash apart (`known-noop.txt`), and reports the limits that the version
asks for. Nothing executes them there, one step apart:

`tests/gl/run-valhall.py` runs the tessellator's machine code for the G610,
instruction by instruction, on patches of many levels, and checks that the
triangles cover each patch once. It is there because of the first board run:
the tessellator is the only step that spills registers, and Mesa 26.2.0 then
copied 32 of the 64 bits of its index buffer's address
(`mesa-patches/0165-panfrost-vector-phis-from-spilling.patch`,
upstream d00b719c). Every tessellated triangle was lost.
The software renderer could not show it: LLVM compiles the shaders there.

The second fault of that run, all tessellated positions wrong, was before the
first shader. Panfrost did not list patches among the primitives it takes, so
Mesa's `u_vbuf` gave each such draw an index buffer, from a table that has no
entry for patches: 32-bit indices, read as 16-bit ones (0 0 1 0 for 0 1 2 3).
llvmpipe lists all primitives; `GEOM_TEST_MALI_PRIMS=1` gives it a Mali's list,
and CI runs `gl40test` that way too. `gl40test --dump-tess` found it: it
compares every step of the tessellation on a board with the renderer's.

## What doubles cost

The hardware has none. The same pixel shader, 16 steps of `z = z * z + c`:

| | `float` | `double` |
|---|---|---|
| G52 | 71 instructions, 2.2 cycles | 2647 instructions, 81.8 cycles, half the threads |
| G610 | 73 instructions, 1.1 cycles | 2619 instructions, 52 cycles, half the threads |

So 75 to 95 times slower. Shaders that use matrices of doubles also take
seconds to minutes to compile.
