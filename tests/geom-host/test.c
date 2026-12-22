// SPDX-License-Identifier: GPL-2.0
//
// geom-host: the lowering of geometry shaders to compute (mesa-patches/0160,
// pan_geom.c) without a Mali.
//
//   geom-host [name]     all shaders, or those whose name contains it
//
// run       each shader is drawn twice by llvmpipe: with llvmpipe's own
//           geometry stage, and as the three steps of pan_geom.h (two compute
//           grids and a draw without a geometry shader). The images must be
//           the same: coverage exactly, colours to 1/2000.
// control   the same with step 1 left out has to differ, else the comparison
//           could not have failed.
// compile   the three lowered shaders go through Panfrost's compiler for the
//           Mali-G52 and the Mali-G610. Nothing runs the result.
// layout    sizes at the edges: empty draws and those over 32 bits.
//
// Exit code: 1 if anything failed.

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/nir/nir_builder.h"
#include "compiler/spirv/nir_spirv.h"
#include "gallium/drivers/llvmpipe/lp_public.h"
#include "gallium/winsys/sw/null/null_sw_winsys.h"
#include "pipe/p_context.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"
#include "util/os_time.h"
#include "util/u_dynarray.h"
#include "util/u_inlines.h"

#include "gallium/drivers/panfrost/pan_geom.h"
#include "panfrost/compiler/bifrost/bifrost_compile.h"
#include "panfrost/compiler/pan_compiler.h"
#include "panfrost/compiler/pan_nir.h"
#include "panfrost/model/pan_model.h"

#include "draw.vert.h"
#include "draw.frag.h"
#include "tri.geom.h"
#include "invocations.geom.h"
#include "quad.geom.h"
#include "twostrips.geom.h"
#include "dynamic.geom.h"
#include "cull.geom.h"
#include "points.geom.h"
#include "widelines.geom.h"
#include "wireframe.geom.h"
#include "linesadj.geom.h"
#include "triadj.geom.h"

bool panfrost_nir_lower_res_indices(nir_shader *shader, uint64_t gpu_id);

#define W 128
#define H 128
#define VERTS 40

#define SH(x) x, sizeof(x) / 4

#define LIST POLY_GS_SHAPE_STATIC_PER_INSTANCE
#define STRIP POLY_GS_SHAPE_STATIC_PER_PRIM
#define CONST_INDEX POLY_GS_SHAPE_STATIC_INDEXED
#define GPU_INDEX POLY_GS_SHAPE_DYNAMIC_INDEXED

static const char *const shape_names[] = {
    [GPU_INDEX] = "indices from the GPU",
    [CONST_INDEX] = "constant indices",
    [STRIP] = "strip an instance",
    [LIST] = "list",
};

static const struct shader {
    const char *name;
    const uint32_t *spirv;
    size_t words;
    enum poly_gs_shape shape;
    enum mesa_prim prims[4]; // ended by POINTS after the first
} shaders[] = {
    {"tri", SH(tri_geom), LIST, {MESA_PRIM_TRIANGLES, MESA_PRIM_TRIANGLE_STRIP, MESA_PRIM_TRIANGLE_FAN}},
    {"invocations", SH(invocations_geom), LIST, {MESA_PRIM_TRIANGLES, MESA_PRIM_TRIANGLE_STRIP}},
    {"quad", SH(quad_geom), STRIP, {MESA_PRIM_POINTS}},
    {"twostrips", SH(twostrips_geom), CONST_INDEX, {MESA_PRIM_POINTS}},
    {"dynamic", SH(dynamic_geom), GPU_INDEX, {MESA_PRIM_POINTS}},
    {"cull", SH(cull_geom), GPU_INDEX, {MESA_PRIM_TRIANGLES, MESA_PRIM_TRIANGLE_STRIP, MESA_PRIM_TRIANGLE_FAN}},
    // libpoly's match_list_topology() never takes points for a list: an
    // instance for each triangle, the same picture
    {"points", SH(points_geom), STRIP, {MESA_PRIM_TRIANGLES}},
    {"widelines", SH(widelines_geom), STRIP, {MESA_PRIM_LINES, MESA_PRIM_LINE_STRIP, MESA_PRIM_LINE_LOOP}},
    {"wireframe", SH(wireframe_geom), STRIP, {MESA_PRIM_TRIANGLES}},
    {"linesadj", SH(linesadj_geom), STRIP, {MESA_PRIM_LINES_ADJACENCY, MESA_PRIM_LINE_STRIP_ADJACENCY}},
    {"triadj", SH(triadj_geom), LIST, {MESA_PRIM_TRIANGLES_ADJACENCY, MESA_PRIM_TRIANGLE_STRIP_ADJACENCY}},
};

static int failed, passed;

// What the lowered shaders read through constant addresses.
static struct poly_vertex_params g_vp;
static struct poly_geometry_params g_gp;
static uint32_t g_first_vertex;
static const uint32_t g_zero[4];
static float g_verts[VERTS + 8][2][4];

static unsigned slots(const struct glsl_type *type, bool bindless)
{
    return glsl_count_attribute_slots(type, false);
}

static void optimize(nir_shader *nir)
{
    bool progress;
    do {
        progress = false;
        NIR_PASS(progress, nir, nir_split_var_copies);
        NIR_PASS(progress, nir, nir_lower_var_copies);
        NIR_PASS(progress, nir, nir_lower_vars_to_ssa);
        NIR_PASS(progress, nir, nir_opt_copy_prop);
        NIR_PASS(progress, nir, nir_opt_remove_phis);
        NIR_PASS(progress, nir, nir_opt_dce);
        NIR_PASS(progress, nir, nir_opt_dead_cf);
        NIR_PASS(progress, nir, nir_opt_cse);
        NIR_PASS(progress, nir, nir_opt_algebraic);
        NIR_PASS(progress, nir, nir_opt_constant_folding);
        NIR_PASS(progress, nir, nir_opt_loop);
        NIR_PASS(progress, nir, nir_opt_loop_unroll);
    } while (progress);
}

// SPIR-V to NIR with inputs and outputs as variables, one store to each
// output for each vertex.
static nir_shader *load(const uint32_t *spirv, size_t words, mesa_shader_stage stage,
                        const nir_shader_compiler_options *options)
{
    const struct spirv_to_nir_options spirv_options = {
        .environment = NIR_SPIRV_VULKAN,
        .ubo_addr_format = nir_address_format_32bit_index_offset,
        .ssbo_addr_format = nir_address_format_32bit_index_offset,
        .phys_ssbo_addr_format = nir_address_format_64bit_global,
        .push_const_addr_format = nir_address_format_logical,
        .shared_addr_format = nir_address_format_32bit_offset,
    };
    nir_shader *nir = spirv_to_nir(spirv, words, NULL, stage, "main", &spirv_options, options);
    if (!nir) {
        fprintf(stderr, "spirv_to_nir failed\n");
        exit(1);
    }

    NIR_PASS(_, nir, nir_lower_variable_initializers, nir_var_function_temp);
    NIR_PASS(_, nir, nir_lower_returns);
    NIR_PASS(_, nir, nir_inline_functions);
    NIR_PASS(_, nir, nir_opt_copy_prop);
    NIR_PASS(_, nir, nir_opt_deref);
    nir_remove_non_entrypoints(nir);
    NIR_PASS(_, nir, nir_lower_variable_initializers, ~0);
    NIR_PASS(_, nir, nir_split_var_copies);
    NIR_PASS(_, nir, nir_split_per_member_structs);
    NIR_PASS(_, nir, nir_remove_dead_variables,
             nir_var_shader_in | nir_var_shader_out | nir_var_system_value, NULL);
    NIR_PASS(_, nir, nir_lower_io_vars_to_temporaries, nir_shader_get_entrypoint(nir), nir_var_shader_out);
    NIR_PASS(_, nir, nir_lower_global_vars_to_local);
    NIR_PASS(_, nir, nir_split_var_copies);
    NIR_PASS(_, nir, nir_lower_var_copies);
    NIR_PASS(_, nir, nir_lower_system_values);
    optimize(nir);
    NIR_PASS(_, nir, nir_remove_dead_variables,
             nir_var_shader_in | nir_var_shader_out | nir_var_function_temp, NULL);

    nir_assign_io_var_locations(nir, nir_var_shader_in);
    nir_assign_io_var_locations(nir, nir_var_shader_out);
    nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
    return nir;
}

// To the input and output intrinsics a Gallium driver works on.
static void lower_io(nir_shader *nir)
{
    NIR_PASS(_, nir, nir_lower_io, nir_var_shader_in | nir_var_shader_out, slots,
             nir_lower_io_use_interpolated_input_intrinsics);
    NIR_PASS(_, nir, nir_opt_constant_folding);
    NIR_PASS(_, nir, nir_opt_dce);
    NIR_PASS(_, nir, nir_remove_dead_variables, nir_var_shader_in | nir_var_shader_out, NULL);
    nir->info.io_lowered = true;
    nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
}

// ---------------------------------------------------------------- llvmpipe

static nir_def *address(nir_builder *b, const void *p)
{
    return nir_imm_int64(b, (uint64_t)(uintptr_t)p);
}

// The system values of pan_geom.h, and the attribute fetch of the hardware.
static bool host_sysvals(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
    b->cursor = nir_before_instr(&intr->instr);
    nir_def *val;

    switch (intr->intrinsic) {
    case nir_intrinsic_load_vertex_param_buffer_poly:
        val = address(b, &g_vp);
        break;
    case nir_intrinsic_load_geometry_param_buffer_poly:
        val = address(b, &g_gp);
        break;
    case nir_intrinsic_load_ro_sink_address_poly:
        val = address(b, g_zero);
        break;
    case nir_intrinsic_load_first_vertex:
        val = nir_load_global_constant(b, 1, 32, address(b, &g_first_vertex));
        break;
    case nir_intrinsic_load_provoking_last:
    case nir_intrinsic_load_base_instance:
        val = nir_imm_int(b, 0);
        break;
    case nir_intrinsic_load_attribute_pan: {
        unsigned attrib = nir_intrinsic_base(intr) + nir_src_as_uint(intr->src[2]);
        nir_def *offset = nir_iadd_imm(b, nir_imul_imm(b, intr->src[0].ssa, sizeof(g_verts[0])),
                                       attrib * 16 + nir_intrinsic_component(intr) * 4);
        val = nir_load_global_constant(b, intr->def.num_components, 32,
                                       nir_iadd(b, address(b, g_verts), nir_u2u64(b, offset)),
                                       .align_mul = 4);
        break;
    }
    default:
        return false;
    }
    nir_def_replace(&intr->def, val);
    return true;
}

static struct pipe_screen *screen;
static struct pipe_context *ctx;
static struct pipe_resource *target;
static void *velems;

static void *create(nir_shader *nir)
{
    NIR_PASS(_, nir, nir_shader_intrinsics_pass, host_sysvals, nir_metadata_control_flow, NULL);

    if (nir->info.stage == MESA_SHADER_COMPUTE) {
        struct pipe_compute_state cs = {.ir_type = PIPE_SHADER_IR_NIR, .prog = nir};
        optimize(nir);
        nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
        return ctx->create_compute_state(ctx, &cs);
    }

    if (nir->info.io_lowered) {
        NIR_PASS(_, nir, nir_opt_dce);
        NIR_PASS(_, nir, nir_unlower_io_to_vars, false);
    }
    optimize(nir);
    nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
    if (screen->finalize_nir)
        screen->finalize_nir(screen, nir, false);

    struct pipe_shader_state state = {.type = PIPE_SHADER_IR_NIR, .ir.nir = nir};
    switch (nir->info.stage) {
    case MESA_SHADER_VERTEX: return ctx->create_vs_state(ctx, &state);
    case MESA_SHADER_GEOMETRY: return ctx->create_gs_state(ctx, &state);
    default: return ctx->create_fs_state(ctx, &state);
    }
}

static void init_llvmpipe(void)
{
    screen = llvmpipe_create_screen(null_sw_create());
    ctx = screen ? screen->context_create(screen, NULL, 0) : NULL;
    if (!ctx) {
        fprintf(stderr, "no llvmpipe\n");
        exit(1);
    }

    const struct pipe_resource templ = {
        .target = PIPE_TEXTURE_2D, .format = PIPE_FORMAT_R32G32B32A32_FLOAT,
        .width0 = W, .height0 = H, .depth0 = 1, .array_size = 1,
        .bind = PIPE_BIND_RENDER_TARGET,
    };
    target = screen->resource_create(screen, &templ);

    struct pipe_framebuffer_state fb = {.width = W, .height = H, .nr_cbufs = 1};
    fb.cbufs[0].texture = target;
    fb.cbufs[0].format = templ.format;
    ctx->set_framebuffer_state(ctx, &fb);

    const struct pipe_viewport_state vp = {
        .scale = {W / 2, H / 2, 0.5f}, .translate = {W / 2, H / 2, 0.5f},
        .swizzle_x = PIPE_VIEWPORT_SWIZZLE_POSITIVE_X,
        .swizzle_y = PIPE_VIEWPORT_SWIZZLE_POSITIVE_Y,
        .swizzle_z = PIPE_VIEWPORT_SWIZZLE_POSITIVE_Z,
        .swizzle_w = PIPE_VIEWPORT_SWIZZLE_POSITIVE_W,
    };
    ctx->set_viewport_states(ctx, 0, 1, &vp);
    ctx->set_sample_mask(ctx, ~0);

    const struct pipe_rasterizer_state rast = {
        .flatshade_first = 1, .half_pixel_center = 1,
        .depth_clip_near = 1, .depth_clip_far = 1,
        .point_size_per_vertex = 1, .point_size = 1, .line_width = 1,
    };
    ctx->bind_rasterizer_state(ctx, ctx->create_rasterizer_state(ctx, &rast));

    struct pipe_blend_state blend = {0};
    blend.rt[0].colormask = PIPE_MASK_RGBA;
    ctx->bind_blend_state(ctx, ctx->create_blend_state(ctx, &blend));

    const struct pipe_depth_stencil_alpha_state dsa = {0};
    ctx->bind_depth_stencil_alpha_state(ctx, ctx->create_depth_stencil_alpha_state(ctx, &dsa));

    struct pipe_vertex_element elems[2] = {0};
    for (unsigned i = 0; i < 2; i++) {
        elems[i].src_offset = i * 16;
        elems[i].src_format = PIPE_FORMAT_R32G32B32A32_FLOAT;
        elems[i].src_stride = sizeof(g_verts[0]);
    }
    velems = ctx->create_vertex_elements_state(ctx, 2, elems);
}

static void finish(void)
{
    struct pipe_fence_handle *fence = NULL;
    ctx->flush(ctx, &fence, 0);
    if (fence) {
        screen->fence_finish(screen, NULL, fence, OS_TIMEOUT_INFINITE);
        screen->fence_reference(screen, &fence, NULL);
    }
}

static void clear(void)
{
    const union pipe_color_union zero = {0};
    ctx->clear(ctx, PIPE_CLEAR_COLOR0, ~0, 0xff, NULL, &zero, 0, 0);
}

static void read_target(float *image)
{
    finish();
    struct pipe_transfer *t;
    const uint8_t *map = pipe_texture_map(ctx, target, 0, 0, PIPE_MAP_READ, 0, 0, W, H, &t);
    for (unsigned y = 0; y < H; y++)
        memcpy(image + y * W * 4, map + y * t->stride, W * 16);
    pipe_texture_unmap(ctx, t);
}

static void dispatch(void *cs, const uint32_t grid[2])
{
    const struct pipe_grid_info info = {
        .work_dim = 2, .block = {1, 1, 1}, .grid = {grid[0], grid[1], 1},
    };
    ctx->bind_compute_state(ctx, cs);
    ctx->launch_grid(ctx, &info);
    finish();
}

// Pixels that differ; covered: pixels drawn in a.
static unsigned compare(const float *a, const float *b, unsigned *covered)
{
    unsigned bad = 0;
    *covered = 0;
    for (unsigned i = 0; i < W * H; i++, a += 4, b += 4) {
        *covered += a[3] != 0;
        bool same = a[3] == b[3]; // the flat ID: exact, and 0 is no coverage
        for (unsigned c = 0; c < 3; c++)
            same &= fabsf(a[c] - b[c]) <= 1.0f / 2000;
        bad += !same;
    }
    return bad;
}

static void run_shader(const struct shader *s)
{
    const nir_shader_compiler_options *vo = screen->nir_options[MESA_SHADER_VERTEX];
    const nir_shader_compiler_options *go = screen->nir_options[MESA_SHADER_GEOMETRY];

    nir_shader *vs = load(SH(draw_vert), MESA_SHADER_VERTEX, vo);
    nir_shader *gs = load(s->spirv, s->words, MESA_SHADER_GEOMETRY, go);
    nir_shader *fs = load(SH(draw_frag), MESA_SHADER_FRAGMENT, screen->nir_options[MESA_SHADER_FRAGMENT]);
    nir_shader *step1 = nir_shader_clone(NULL, vs);
    nir_shader *low = nir_shader_clone(NULL, gs);
    lower_io(step1);
    lower_io(low);

    struct pan_geom_shaders geom;
    const char *why = NULL;
    const uint64_t outputs = pan_geom_lower_vs(step1);
    if (!pan_geom_lower_gs(low, 0, &geom, &why)) {
        printf("FAIL run %s: refused, %s\n", s->name, why);
        failed++;
        return;
    }
    if (geom.info.shape != s->shape || (geom.main != NULL) != (s->shape == GPU_INDEX)) {
        printf("FAIL run %s: %s, expected %s\n", s->name, shape_names[geom.info.shape], shape_names[s->shape]);
        failed++;
        if (geom.main)
            nir_print_shader(geom.main, stdout);
    }

    void *native_vs = create(vs), *native_gs = create(gs), *frag = create(fs);
    void *cs_vs = create(step1), *cs_gs = geom.main ? create(geom.main) : NULL;
    void *rast = create(geom.rast);

    static uint16_t idx16[VERTS];
    static uint32_t idx32[VERTS];
    for (unsigned i = 0; i < VERTS; i++)
        idx16[i] = idx32[i] = (i * 7 + 3) % (VERTS - 8);

    static float a[W * H * 4], b[W * H * 4];
    bool control_done = false;

    for (unsigned p = 0; p < 4 && (p == 0 || s->prims[p] != MESA_PRIM_POINTS); p++) {
        for (unsigned v = 0; v < 6; v++) {
            const unsigned index_size = (unsigned[]){0, 2, 4}[v % 3];
            const unsigned instances = v < 3 ? 1 : 3;
            const unsigned count = 23, start = 3, bias = index_size ? 2 : 0;
            char name[96];
            snprintf(name, sizeof(name), "%s, prim %u, %u-byte indices, %u instances", s->name, s->prims[p],
                     index_size, instances);

            // As the application asks for it
            struct pipe_draw_info info = {.mode = s->prims[p], .index_size = index_size,
                                          .instance_count = instances, .max_index = ~0u};
            struct pipe_draw_start_count_bias range = {.start = start, .count = count, .index_bias = bias};
            const void *indices = index_size == 2 ? (const void *)idx16 : idx32;
            if (index_size) {
                info.has_user_indices = true;
                info.index.user = indices;
            }
            const struct pipe_vertex_buffer vb = {.is_user_buffer = true, .buffer.user = g_verts};
            ctx->bind_fs_state(ctx, frag);
            ctx->bind_vs_state(ctx, native_vs);
            ctx->bind_gs_state(ctx, native_gs);
            ctx->bind_vertex_elements_state(ctx, velems);
            ctx->set_vertex_buffers(ctx, 1, &vb);
            clear();
            ctx->draw_vbo(ctx, &info, 0, NULL, &range, 1);
            read_target(a);

            // In three steps
            const struct pan_geom_draw draw = {
                .prim = s->prims[p], .count = count, .instance_count = instances,
                .index_size_B = index_size,
                .index_buffer = index_size ? (uintptr_t)indices + start * index_size : 0,
                .index_range_el = index_size ? VERTS - start : 0,
            };
            struct pan_geom_layout l;
            if (!pan_geom_layout_draw(&geom, outputs, &draw, &l)) {
                printf("FAIL run %s: no layout\n", name);
                failed++;
                continue;
            }
            uint8_t *vs_out = calloc(1, l.vs_outputs_B + 16);
            uint8_t *out_indices = calloc(1, l.indices_B + 16);
            memset(vs_out + l.vs_outputs_B, 0xA5, 16);
            memset(out_indices + l.indices_B, 0xA5, 16);
            if (s->shape == CONST_INDEX)
                memcpy(out_indices, geom.info.topology, l.indices_B);
            pan_geom_fill_params(&geom, outputs, &draw, &l, (uintptr_t)vs_out, (uintptr_t)out_indices, &g_vp,
                                 &g_gp);
            g_first_vertex = index_size ? bias : start;

            struct pipe_draw_info out_info = {.mode = l.prim, .index_size = l.index_size_B,
                                              .instance_count = l.instance_count, .max_index = ~0u};
            const struct pipe_draw_start_count_bias out_range = {.count = l.count};
            if (l.index_size_B) {
                out_info.has_user_indices = true;
                out_info.index.user = out_indices;
                out_info.primitive_restart = true;
                out_info.restart_index = l.restart_index;
            }

            for (unsigned control = !control_done ? 1 : 0;; control--) {
                memset(vs_out, 0, l.vs_outputs_B);
                if (!control)
                    dispatch(cs_vs, l.vs_grid);
                if (cs_gs)
                    dispatch(cs_gs, l.gs_grid);

                ctx->bind_vs_state(ctx, rast);
                ctx->bind_gs_state(ctx, NULL);
                clear();
                ctx->draw_vbo(ctx, &out_info, 0, NULL, &out_range, 1);
                read_target(b);

                unsigned covered, bad = compare(a, b, &covered);
                bool ok = control ? bad != 0 : bad == 0 && covered > 50;
                control_done = true;
                if (!control) {
                    for (unsigned i = 0; i < 16; i++) {
                        if (vs_out[l.vs_outputs_B + i] != 0xA5 || out_indices[l.indices_B + i] != 0xA5) {
                            printf("     written past the end of a buffer\n");
                            ok = false;
                            break;
                        }
                    }
                }
                printf("%s %s %s: %u of %u pixels differ\n", ok ? "PASS" : "FAIL", control ? "control" : "run",
                       name, bad, covered);
                ok ? passed++ : failed++;
                if (!control)
                    break;
            }
            free(vs_out);
            free(out_indices);
        }
    }
}

// ---------------------------------------------------------------- Panfrost

// Constants at the start of uniform buffer 0, which the driver pushes.
static bool mali_sysvals(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
    unsigned offset, bits = 32;
    switch (intr->intrinsic) {
    case nir_intrinsic_load_vertex_param_buffer_poly: offset = 0; bits = 64; break;
    case nir_intrinsic_load_geometry_param_buffer_poly: offset = 8; bits = 64; break;
    case nir_intrinsic_load_ro_sink_address_poly:
        b->cursor = nir_before_instr(&intr->instr);
        nir_def_replace(&intr->def, nir_imm_int64(b, 0x8ull << 60));
        return true;
    case nir_intrinsic_load_first_vertex: offset = 16; break;
    case nir_intrinsic_load_provoking_last: offset = 20; break;
    case nir_intrinsic_load_base_instance: offset = 24; break;
    case nir_intrinsic_load_raw_vertex_offset_pan: offset = 28; break;
    case nir_intrinsic_load_viewport_scale: offset = 32; break;
    case nir_intrinsic_load_viewport_offset: offset = 48; break;
    default: return false;
    }
    b->cursor = nir_before_instr(&intr->instr);
    nir_def_replace(&intr->def,
                    nir_load_ubo(b, intr->def.num_components, bits, nir_imm_int(b, 0), nir_imm_int(b, offset),
                                 .align_mul = 16, .align_offset = offset % 16, .range_base = 0, .range = 64));
    return true;
}

static void compile_mali(const char *name, const char *step, const char *gpu, uint64_t gpu_id, nir_shader *nir)
{
    struct pan_compile_inputs inputs = {.gpu_id = gpu_id};
    struct pan_shader_info info;
    struct pan_varying_layout varyings = {0};
    struct util_dynarray binary = UTIL_DYNARRAY_INIT;

    if (nir->info.stage == MESA_SHADER_VERTEX) {
        pan_varying_collect_formats(&varyings, nir, gpu_id, false, false);
        pan_build_varying_layout_compact(&varyings, nir, gpu_id);
        inputs.varying_layout = &varyings;
    }
    nir->info.num_ubos = 1;
    nir->info.first_ubo_is_default_ubo = true;
    inputs.fau.pushable_ubos = 1;
    inputs.fau.promote_immediates = true;

    NIR_PASS(_, nir, nir_shader_intrinsics_pass, mali_sysvals, nir_metadata_control_flow, NULL);
    NIR_PASS(_, nir, panfrost_nir_lower_res_indices, gpu_id);
    pan_postprocess_nir(nir, &inputs, &info);
    if (nir->info.stage == MESA_SHADER_VERTEX)
        NIR_PASS(_, nir, nir_inline_sysval, nir_intrinsic_load_noperspective_varyings_pan, 0);
    // The viewport's are made there
    NIR_PASS(_, nir, nir_shader_intrinsics_pass, mali_sysvals, nir_metadata_control_flow, NULL);
    const bool merge = nir->info.stage == MESA_SHADER_COMPUTE && pan_arch(gpu_id) >= 9 &&
                       valhall_can_merge_workgroups(nir);
    pan_shader_compile(nir, &inputs, &binary, &info);

    const bool compute = info.stage == MESA_SHADER_COMPUTE;
    bool ok = binary.size > 0 && (!compute || pan_arch(gpu_id) < 9 || merge) &&
              (compute || !info.writes_global);
    printf("%s compile %s, %s, %s: %u bytes, %u registers, %u bytes of stack\n", ok ? "PASS" : "FAIL", name, step,
           gpu, (unsigned)binary.size, info.work_reg_count, info.tls_size);
    ok ? passed++ : failed++;
    util_dynarray_fini(&binary);
    ralloc_free(nir);
}

static void compile_shader(const struct shader *s)
{
    static const struct {
        const char *name;
        uint64_t id;
    } gpus[] = {{"G52", 0x74020000}, {"G610", 0xa8070000}};

    for (unsigned g = 0; g < 2; g++) {
        const unsigned arch = pan_arch(gpus[g].id);
        nir_shader *vs = load(SH(draw_vert), MESA_SHADER_VERTEX,
                              pan_get_nir_shader_compiler_options(arch, MESA_SHADER_VERTEX, false));
        nir_shader *gs = load(s->spirv, s->words, MESA_SHADER_GEOMETRY,
                              pan_get_nir_shader_compiler_options(arch, MESA_SHADER_VERTEX, false));

        // The order of panfrost_create_shader_state()
        pan_preprocess_nir(vs, gpus[g].id);
        pan_preprocess_nir(gs, gpus[g].id);
        lower_io(vs);
        lower_io(gs);

        struct pan_geom_shaders geom;
        const char *why = NULL;
        pan_geom_lower_vs(vs);
        if (!pan_geom_lower_gs(gs, arch, &geom, &why)) {
            printf("FAIL compile %s: refused, %s\n", s->name, why);
            failed++;
            continue;
        }
        if (s == shaders)
            compile_mali("draw.vert", "vertex shader as compute", gpus[g].name, gpus[g].id, vs);
        else
            ralloc_free(vs);
        if (geom.main)
            compile_mali(s->name, "index buffer", gpus[g].name, gpus[g].id, geom.main);
        compile_mali(s->name, "draw", gpus[g].name, gpus[g].id, geom.rast);
    }
}

// ------------------------------------------------------------------ layout

static void check(bool ok, const char *what)
{
    printf("%s layout %s\n", ok ? "PASS" : "FAIL", what);
    ok ? passed++ : failed++;
}

static void test_layout(void)
{
    struct pan_geom_shaders gs = {
        .info = {.mode = MESA_PRIM_TRIANGLE_STRIP, .max_indices = 16, .shape = GPU_INDEX}, .max_vertices = 12};
    struct pan_geom_draw d = {.prim = MESA_PRIM_TRIANGLES, .count = 30, .instance_count = 2};
    struct pan_geom_layout l;

    check(pan_geom_layout_draw(&gs, 0x7, &d, &l) && l.vs_grid[0] == 32 && l.vs_grid[1] == 2 &&
              l.vs_outputs_B == 32 * 2 * 3 * 16 && l.gs_grid[0] == 10 && l.count == 16 * 10 * 2 &&
              l.indices_B == l.count * 4 && l.restart_index == ~0u,
          "two instances: vertices padded to four, primitives not");
    d.instance_count = 1;
    check(pan_geom_layout_draw(&gs, 0x7, &d, &l) && l.vs_grid[0] == 30, "one instance: not padded");
    d.count = 2;
    check(!pan_geom_layout_draw(&gs, 0x7, &d, &l), "no whole primitive");
    d.count = 30;
    d.instance_count = 0;
    check(!pan_geom_layout_draw(&gs, 0x7, &d, &l), "no instance");
    d.instance_count = 1;
    d.count = 3u << 28;
    check(!pan_geom_layout_draw(&gs, 0x7, &d, &l), "indices over 32 bits");
    d.count = 0x80000000u;
    check(!pan_geom_layout_draw(&gs, 0x7, &d, &l), "2^31 vertices");
    d.count = 3 << 20;
    d.instance_count = 1 << 12;
    check(!pan_geom_layout_draw(&gs, 0x7, &d, &l), "too many instances");
}

int main(int argc, char **argv)
{
    glsl_type_singleton_init_or_ref();
    setvbuf(stdout, NULL, _IOLBF, 0);

    srand(1);
    for (unsigned i = 0; i < ARRAY_SIZE(g_verts); i++) {
        for (unsigned c = 0; c < 4; c++) {
            g_verts[i][0][c] = c < 2 ? (rand() % 1600) / 1000.0f - 0.8f : 0.0f;
            g_verts[i][1][c] = (rand() % 1000) / 1000.0f;
        }
    }

    test_layout();
    init_llvmpipe();
    for (unsigned i = 0; i < ARRAY_SIZE(shaders); i++) {
        if (argc > 1 && !strstr(shaders[i].name, argv[1]))
            continue;
        run_shader(&shaders[i]);
        compile_shader(&shaders[i]);
    }

    printf("done, %d passed, %d failed\n", passed, failed);
    return failed != 0;
}
