/*
 * vp-blit - the video processor's drawing (Mesa patch 0174, VideoBlit.cpp
 * and VideoBlitShaders.c) on the host, without Direct3D and without a GPU:
 * the gallium calls it makes go to the few functions below, which run its
 * fragment shaders in Mesa's TGSI interpreter for every pixel. The same
 * cases as vdectest --vpnew, against the same model (vpcases.h).
 *
 * With --mali the sampler's weights have 8 fraction bits, as a Mali's, and
 * each case its own limit (vp_mali_bound): one too tight for that shows.
 *
 * What it does not show: anything of a real driver or of the D3D11 runtime.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include <stdarg.h>

#include "VideoBlit.cpp"

#include "util/u_cpu_detect.h"

extern "C" {
#include "tgsi/tgsi_exec.h"
#include "tgsi/tgsi_parse.h"

/* The interpreter asks for the processor's features on x86: none. */
struct _util_cpu_caps_state_t _util_cpu_caps_state;
void _util_cpu_detect_once(void) { _util_cpu_caps_state.detect_done = 1; }
}

#include "../../tools/windows/vdectest/vpcases.h"

void
DebugPrintf(const char *format, ...)
{
   va_list ap;
   va_start(ap, format);
   vprintf(format, ap);
   va_end(ap);
}

/* ------------------------------------------------ textures and buffers */

struct Texture {
   struct pipe_resource b;
   uint8_t *data;
   size_t pitch;
};

static struct pipe_resource *
resource_create(struct pipe_screen *screen, const struct pipe_resource *t)
{
   Texture *x = (Texture *)calloc(1, sizeof *x);
   x->b = *t;
   x->b.screen = screen;
   pipe_reference_init(&x->b.reference, 1);
   x->data = (uint8_t *)calloc(1, t->width0);   /* buffers only */
   return &x->b;
}

static void
resource_destroy(struct pipe_screen *, struct pipe_resource *r)
{
   free(((Texture *)r)->data);
   free(r);
}

static void
buffer_subdata(struct pipe_context *, struct pipe_resource *r, unsigned, unsigned offset, unsigned size,
               const void *data)
{
   memcpy(((Texture *)r)->data + offset, data, size);
}

/* What is bound. */
static struct {
   struct pipe_framebuffer_state fb;
   struct pipe_blend_state blend;
   struct pipe_scissor_state scissor;
   struct pipe_constant_buffer cb;
   struct pipe_sampler_view *view;
   const struct tgsi_token *fs;
   unsigned draws;
} g;

static unsigned
texel_bytes(enum pipe_format f)
{
   return f == PIPE_FORMAT_R8_UNORM ? 1 : f == PIPE_FORMAT_R16_UNORM ? 2 : 4;
}

static void
read_texel(const Texture *t, int x, int y, float c[4])
{
   c[1] = c[2] = 0.0f;
   c[3] = 1.0f;
   if (x < 0 || y < 0 || x >= (int)t->b.width0 || y >= (int)t->b.height0) {
      printf("FAIL a texel outside the texture: %d,%d of %ux%u\n", x, y, t->b.width0, t->b.height0);
      exit(1);
   }
   const uint8_t *p = t->data + y * t->pitch + x * texel_bytes(t->b.format);
   if (t->b.format == PIPE_FORMAT_R8_UNORM) {
      c[0] = p[0] / 255.0f;
   } else if (t->b.format == PIPE_FORMAT_R16_UNORM) {
      c[0] = (p[0] | p[1] << 8) / 65535.0f;
   } else {
      c[0] = p[2] / 255.0f;
      c[1] = p[1] / 255.0f;
      c[2] = p[0] / 255.0f;
      c[3] = p[3] / 255.0f;
   }
}

static bool g_mali;

static void
get_samples(struct tgsi_sampler *, const unsigned, const unsigned, const float s[4], const float t[4],
            const float[4], const float[4], const float[4], float[3][2][4], const int8_t[3],
            enum tgsi_sampler_control, float rgba[4][4])
{
   const Texture *x = (const Texture *)g.view->texture;
   for (int i = 0; i < 4; i++) {
      float u = s[i] * x->b.width0 - 0.5f, v = t[i] * x->b.height0 - 0.5f, c[4][4];
      int x0 = (int)floorf(u), y0 = (int)floorf(v);
      float ax = u - x0, ay = v - y0;
      if (g_mali) {
         ax = floorf(ax * 256.0f + 0.5f) / 256.0f;
         ay = floorf(ay * 256.0f + 0.5f) / 256.0f;
      }
      for (int k = 0; k < 4; k++)
         read_texel(x, CLAMP(x0 + (k & 1), 0, (int)x->b.width0 - 1), CLAMP(y0 + (k >> 1), 0, (int)x->b.height0 - 1), c[k]);
      for (int k = 0; k < 4; k++)
         rgba[k][i] = (c[0][k] * (1 - ax) + c[1][k] * ax) * (1 - ay) + (c[2][k] * (1 - ax) + c[3][k] * ax) * ay;
   }
}

static void
get_texel(struct tgsi_sampler *, const unsigned, const int i[4], const int j[4], const int k[4], const int lod[4],
          const int8_t[3], float rgba[4][4])
{
   for (int q = 0; q < 4; q++) {
      float c[4];
      /* k is not set for a 2D view */
      if ((g.view->target == PIPE_TEXTURE_2D_ARRAY && k[q]) || lod[q]) {
         printf("FAIL a fetch from layer %d, level %d of the view\n", k[q], lod[q]);
         exit(1);
      }
      read_texel((const Texture *)g.view->texture, i[q], j[q], c);
      for (int n = 0; n < 4; n++)
         rgba[n][q] = c[n];
   }
}

/* ------------------------------------------------------- drawing */

static void
write_pixel(int x, int y, const float src[4])
{
   Texture *t = (Texture *)g.fb.cbufs[0].texture;
   const struct pipe_rt_blend_state *b = &g.blend.rt[0];
   float d[4], o[4];

   read_texel(t, x, y, d);
   for (int i = 0; i < 4; i++) {
      float s = CLAMP(src[i], 0.0f, 1.0f), a = CLAMP(src[3], 0.0f, 1.0f);
      o[i] = !b->blend_enable || i == 3 ? s : s * a + d[i] * (1 - a);
      if (!(b->colormask & 1 << i))
         o[i] = d[i];
   }
   uint8_t *p = t->data + y * t->pitch + x * texel_bytes(t->b.format);
   if (t->b.format == PIPE_FORMAT_R8_UNORM) {
      p[0] = (uint8_t)(o[0] * 255.0f + 0.5f);
   } else if (t->b.format == PIPE_FORMAT_R16_UNORM) {
      unsigned v = (unsigned)(o[0] * 65535.0f + 0.5f);
      p[0] = (uint8_t)v;
      p[1] = (uint8_t)(v >> 8);
   } else {
      const int at[4] = { 2, 1, 0, 3 };
      for (int i = 0; i < 4; i++)
         p[at[i]] = (uint8_t)(o[i] * 255.0f + 0.5f);
   }
}

void
util_draw_vertex_buffer(struct pipe_context *, struct cso_context *, struct pipe_resource *vbuf, unsigned offset,
                        enum mesa_prim, unsigned verts, unsigned attribs)
{
   const float *v = (const float *)(((Texture *)vbuf)->data + offset);
   const float w = g.fb.width, h = g.fb.height;
   /* the strip's corners in pixels, and the position it carries there */
   const float x0 = (v[0] + 1) * w / 2, y0 = (v[1] + 1) * h / 2;
   const float x1 = (v[24] + 1) * w / 2, y1 = (v[25] + 1) * h / 2;
   struct tgsi_sampler sampler = {};
   struct tgsi_exec_machine *m = tgsi_exec_machine_create(MESA_SHADER_FRAGMENT);
   struct tgsi_interp_coef coef[4] = {};
   const Texture *cb = (const Texture *)g.cb.buffer;
   struct tgsi_exec_consts_info consts[16] = {};

   (void)verts;
   (void)attribs;
   g.draws++;
   sampler.get_samples = get_samples;
   sampler.get_texel = get_texel;
   consts[0].ptr = cb->data + g.cb.buffer_offset;
   consts[0].size = g.cb.buffer_size;
   tgsi_exec_machine_bind_shader(m, g.fs, &sampler, NULL, NULL);
   tgsi_exec_set_constant_buffers(m, 16, consts);
   coef[0].dadx[0] = (v[28] - v[4]) / (x1 - x0);
   coef[0].dady[1] = (v[29] - v[5]) / (y1 - y0);
   coef[0].a0[0] = v[4] - x0 * coef[0].dadx[0];
   coef[0].a0[1] = v[5] - y0 * coef[0].dady[1];
   m->InterpCoefs = coef;
   const RECT sc = { (LONG)g.scissor.minx, (LONG)g.scissor.miny, (LONG)g.scissor.maxx, (LONG)g.scissor.maxy };
   for (int y = sc.top & ~1; y < sc.bottom; y += 2)
      for (int x = sc.left & ~1; x < sc.right; x += 2) {
         for (int q = 0; q < 4; q++) {
            m->QuadPos.xyzw[0].f[q] = x + (q & 1) + 0.5f;
            m->QuadPos.xyzw[1].f[q] = y + (q >> 1) + 0.5f;
            m->QuadPos.xyzw[2].f[q] = 0.0f;
            m->QuadPos.xyzw[3].f[q] = 1.0f;
         }
         m->NonHelperMask = 0xf;
         tgsi_exec_machine_run(m, 0);
         for (int q = 0; q < 4; q++) {
            const int px = x + (q & 1), py = y + (q >> 1);
            float c[4];
            if (px < sc.left || px >= sc.right || py < sc.top || py >= sc.bottom ||
                px + 0.5f < x0 || px + 0.5f >= x1 || py + 0.5f < y0 || py + 0.5f >= y1)
               continue;
            for (int i = 0; i < 4; i++)
               c[i] = m->Outputs[0].xyzw[i].f[q];
            write_pixel(px, py, c);
         }
      }
   tgsi_exec_machine_bind_shader(m, NULL, NULL, NULL, NULL);
   tgsi_exec_machine_destroy(m);
}

/* ------------------------------------------- the calls it makes */

static void *
create_fs_state(struct pipe_context *, const struct pipe_shader_state *s)
{
   return tgsi_dup_tokens(s->tokens);
}

static void delete_state(struct pipe_context *, void *s) { free(s); }

static struct pipe_sampler_view *
create_sampler_view(struct pipe_context *, struct pipe_resource *t, const struct pipe_sampler_view *templ)
{
   struct pipe_sampler_view *v = (struct pipe_sampler_view *)calloc(1, sizeof *v);
   *v = *templ;
   v->texture = t;
   return v;
}

static void sampler_view_release(struct pipe_context *, struct pipe_sampler_view *v) { free(v); }

static void
set_sampler_views(struct pipe_context *, mesa_shader_stage, unsigned, unsigned num, unsigned,
                  struct pipe_sampler_view **views)
{
   g.view = num ? views[0] : NULL;
}

static void
set_constant_buffer(struct pipe_context *, mesa_shader_stage, uint, const struct pipe_constant_buffer *cb)
{
   g.cb = *cb;
}

static void
set_scissor_states(struct pipe_context *, unsigned, unsigned, const struct pipe_scissor_state *s)
{
   g.scissor = *s;
}

static void flush(struct pipe_context *, struct pipe_fence_handle **, unsigned) {}
static void context_destroy(struct pipe_context *) {}

static struct pipe_context the_context;
static struct pipe_context *
context_create(struct pipe_screen *screen, void *, unsigned)
{
   struct pipe_context *p = &the_context;
   p->screen = screen;
   p->create_fs_state = create_fs_state;
   p->delete_fs_state = delete_state;
   p->delete_vs_state = delete_state;
   p->create_sampler_view = create_sampler_view;
   p->sampler_view_release = sampler_view_release;
   p->set_sampler_views = set_sampler_views;
   p->set_constant_buffer = set_constant_buffer;
   p->set_scissor_states = set_scissor_states;
   p->buffer_subdata = buffer_subdata;
   p->flush = flush;
   p->destroy = context_destroy;
   return p;
}

extern "C" {
struct cso_context *cso_create_context(struct pipe_context *, unsigned) { return (struct cso_context *)&g; }
void cso_destroy_context(struct cso_context *) {}
void cso_unbind_context(struct cso_context *) {}
void cso_set_framebuffer(struct cso_context *, const struct pipe_framebuffer_state *fb) { g.fb = *fb; }
void cso_set_viewport_dims(struct cso_context *, float, float, bool) {}
enum pipe_error cso_set_depth_stencil_alpha(struct cso_context *, const struct pipe_depth_stencil_alpha_state *) { return PIPE_OK; }
enum pipe_error cso_set_rasterizer(struct cso_context *, const struct pipe_rasterizer_state *) { return PIPE_OK; }
enum pipe_error cso_set_blend(struct cso_context *, const struct pipe_blend_state *b) { g.blend = *b; return PIPE_OK; }
void cso_set_samplers(struct cso_context *, mesa_shader_stage, unsigned, const struct pipe_sampler_state **) {}
enum pipe_error cso_set_vertex_elements(struct cso_context *, const struct cso_velems_state *) { return PIPE_OK; }
void cso_set_vertex_shader_handle(struct cso_context *, void *) {}
void cso_set_fragment_shader_handle(struct cso_context *, void *fs) { g.fs = (const struct tgsi_token *)fs; }
void *util_make_vertex_passthrough_shader(struct pipe_context *, unsigned, const enum tgsi_semantic *, const unsigned *, bool) { return malloc(1); }
void u_sampler_view_default_template(struct pipe_sampler_view *v, const struct pipe_resource *, enum pipe_format f)
{
   memset(v, 0, sizeof *v);
   v->format = f;
}
}

/* ----------------------------------------------------------- the test */

static VbSurface
surface(struct pipe_screen *screen, const struct vm_image *m, uint8_t *data, bool array)
{
   Texture *t = (Texture *)calloc(1, sizeof *t);
   VbSurface s;

   t->b.screen = screen;
   t->b.target = array ? PIPE_TEXTURE_2D_ARRAY : PIPE_TEXTURE_2D;
   t->b.width0 = m->w;
   t->b.height0 = m->format == VM_BGRA ? m->h : m->h * 3 / 2;
   t->b.format = m->format == VM_BGRA ? PIPE_FORMAT_B8G8R8A8_UNORM : m->format == VM_NV12 ? PIPE_FORMAT_R8_UNORM
                                                                                        : PIPE_FORMAT_R16_UNORM;
   t->data = data;
   t->pitch = (size_t)m->w * texel_bytes(t->b.format);
   s.tex = &t->b;
   s.level = s.layer = 0;
   s.planar = m->format != VM_BGRA;
   s.width = m->w;
   s.height = m->h;
   return s;
}

static struct vc_space
space(const struct vm_image *m)
{
   struct vc_space s = { m->format != VM_BGRA, (enum vc_matrix)m->matrix, m->full, m->format == VM_P010 };
   return s;
}

static RECT
rect(struct vm_rect r)
{
   RECT x = { r.l, r.t, r.r, r.b };
   return x;
}

int
main(int argc, char **argv)
{
   static struct vp_case cases[VP_MAX_CASES];
   struct pipe_screen screen = {};
   const int n = vp_make_cases(cases, 1);
   int failed = 0;

   g_mali = argc > 1 && !strcmp(argv[1], "--mali");
   setvbuf(stdout, NULL, _IOLBF, 0);
   screen.context_create = context_create;
   screen.resource_create = resource_create;
   screen.resource_destroy = resource_destroy;
   VideoBlitContext *c = VideoBlitCreate(&screen);
   if (!c) {
      printf("no context\n");
      return 1;
   }
   for (int i = 0; i < n; i++) {
      const struct vp_case *t = &cases[i];
      const size_t size = vm_size(t->out.format, t->out.w, t->out.h);
      uint8_t *out = (uint8_t *)malloc(size);
      struct vc_space rgb = { 0, VC_BT709, 1, 0 };
      float m[3][4];
      VbJob j;

      memcpy(out, t->out.data, size);
      memset(&j, 0, sizeof j);
      j.out = surface(&screen, &t->out, out, false);
      j.space = space(&t->out);
      j.target = rect(t->target);
      j.alpha_mode = VB_ALPHA_VALUE;
      j.alpha = 1.0f;
      vc_convert(&rgb, &j.space, m);
      for (int r = 0; r < 3; r++)
         j.background[r] = (float)(m[r][0] * t->background[0] + m[r][1] * t->background[1] +
                                   m[r][2] * t->background[2] + m[r][3]);
      j.num_streams = t->n;
      for (int k = 0; k < t->n; k++) {
         VbStream *s = &j.streams[k];
         s->in = surface(&screen, &t->s[k].img, t->s[k].img.data, i & 1);
         s->space = space(&t->s[k].img);
         s->src = rect(t->s[k].src);
         s->dst = rect(t->s[k].dst);
         s->rotation = t->s[k].rotation;
         s->field = t->s[k].field;
         s->blend = t->s[k].alpha >= 0;
         s->alpha = s->blend ? (float)t->s[k].alpha : 1.0f;
      }
      const char *why = VideoBlitRun(c, &j);
      if (why)
         printf("  %s: %s\n", t->name, why);
      if (why || vp_compare(t, out, g_mali ? -1.0 : 0.02))
         failed++;
      for (int k = 0; k < t->n; k++)
         free(j.streams[k].in.tex);
      free(j.out.tex);
      free(out);
   }
   VideoBlitDestroy(c);
   printf("video processor drawing: %s (%d of %d cases failed, %u draws)\n", failed ? "FAIL" : "PASS", failed, n,
          g.draws);
   return failed ? 1 : 0;
}
