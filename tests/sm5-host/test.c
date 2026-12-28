/*
 * Compute shaders written as shader model 5 tokens, through the D3D11
 * frontend's parser and translator (ShaderParse.c, ShaderTGSI.c of Mesa's
 * d3d10umd with mesa-patches/), run by Mesa's TGSI interpreter, and what
 * they leave in memory compared with what Direct3D says they must.
 *
 * The token format is d3d11TokenizedProgramFormat.hpp's (Windows SDK). The
 * end-to-end counterpart, HLSL through the D3D11 runtime against WARP, is
 * tools/windows/cstest.cpp.
 *
 * With SM5_SPIRV the shaders go through dxbc-spirv and NIR instead
 * (DxbcNir.cpp, mesa-patches/0150), and nir_to_tgsi for the interpreter.
 *
 * SPDX-License-Identifier: GPL-2.0
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ShaderParse.h"
#include "ShaderDump.h"
#include "tgsi/tgsi_exec.h"
#include "tgsi/tgsi_ureg.h"
#include "tgsi/tgsi_dump.h"
#include "util/format/u_format.h"
#include "util/u_cpu_detect.h"
#ifdef SM5_SPIRV
#include "dxbc_nir/DxbcNir.h"
#include "nir/nir_to_tgsi.h"
#include "pipe/p_screen.h"
#include "softpipe/sp_public.h"
#include "null/null_sw_winsys.h"
#endif

/* ------------------------------------------- what the files expect */

static int verbose;

void
DebugPrintf(const char *format, ...)
{
   va_list ap;
   if (!verbose)
      return;
   va_start(ap, format);
   vprintf(format, ap);
   va_end(ap);
}
void DebugTraceEntry(const char *f, int own_wait) { }
void AssertFail(const char *e, const char *f, unsigned l, const char *fn) { printf("%s:%u %s\n", f, l, e); abort(); }
void dx10_shader_dump_tokens(const unsigned *code) { }
#ifndef SM5_SPIRV
void _debug_vprintf(const char *format, va_list ap) { vprintf(format, ap); }

/* Asked for by the half float conversions on x86: no special instructions. */
struct _util_cpu_caps_state_t _util_cpu_caps_state;
void _util_cpu_detect_once(void) { _util_cpu_caps_state.detect_done = 1; }

/* For the format's name in a TGSI dump: the generated table is large. */
const struct util_format_description *
util_format_description(enum pipe_format format)
{
   static const struct util_format_description d = { .name = "format", .short_name = "format" };
   return &d;
}
#endif

/* --------------------------------------------------- the assembler */

static unsigned code[4096], n, op_at;

enum { X, Y, Z, W };
#define SWZ(a, b, c, d) ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE(a, b, c, d)
#define NOSWZ SWZ(X, Y, Z, W)
#define T_TEMP D3D10_SB_OPERAND_TYPE_TEMP
#define T_UAV D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW
#define T_SRV D3D10_SB_OPERAND_TYPE_RESOURCE
#define T_TGSM D3D11_SB_OPERAND_TYPE_THREAD_GROUP_SHARED_MEMORY
#define T_ID D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID
#define T_GROUP D3D11_SB_OPERAND_TYPE_INPUT_THREAD_GROUP_ID
#define T_LOCAL D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID_IN_GROUP
#define T_FLAT D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID_IN_GROUP_FLATTENED
#define NEG 0x100     /* of a source: negated */

static void
begin_stage(unsigned type)
{
   n = 0;
   code[n++] = ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(type, 5, 0);
   code[n++] = 0;
}
static void begin(void) { begin_stage(D3D11_SB_COMPUTE_SHADER); }

static void op(unsigned opcode, unsigned bits) { op_at = n; code[n++] = ENCODE_D3D10_SB_OPCODE_TYPE(opcode) | bits; }
static void end(void) { code[op_at] |= ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(n - op_at); }
static void dword(unsigned v) { code[n++] = v; }

static unsigned
operand(unsigned type, int dims)
{
   return ENCODE_D3D10_SB_OPERAND_TYPE(type) |
          ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(dims);
}

/* A register with a write mask (0: a declaration's or an atomic's, with no
 * components); index < 0: a register with no number. */
static void
dst(unsigned type, int index, unsigned mask)
{
   unsigned t = operand(type, index < 0 ? D3D10_SB_OPERAND_INDEX_0D : D3D10_SB_OPERAND_INDEX_1D);
   if (mask)
      t |= ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
           ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
           ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(mask << D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT);
   dword(t);
   if (index >= 0)
      dword(index);
}

static void
src(unsigned type, int index, unsigned swizzle)
{
   bool neg = type & NEG;
   type &= ~NEG;
   dword(operand(type, index < 0 ? D3D10_SB_OPERAND_INDEX_0D : D3D10_SB_OPERAND_INDEX_1D) |
         ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
         ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
         swizzle | ENCODE_D3D10_SB_OPERAND_EXTENDED(neg));
   if (neg)
      dword(ENCODE_D3D10_SB_EXTENDED_OPERAND_MODIFIER(D3D10_SB_OPERAND_MODIFIER_NEG));
   if (index >= 0)
      dword(index);
}

static void
imm1(unsigned v)
{
   dword(operand(D3D10_SB_OPERAND_TYPE_IMMEDIATE32, D3D10_SB_OPERAND_INDEX_0D) |
         ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_1_COMPONENT));
   dword(v);
}

static void
imm4(unsigned a, unsigned b, unsigned c, unsigned d)
{
   dword(operand(D3D10_SB_OPERAND_TYPE_IMMEDIATE32, D3D10_SB_OPERAND_INDEX_0D) |
         ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT));
   dword(a); dword(b); dword(c); dword(d);
}

/* x0[index + base] or icb[index + base], the index a component of a register. */
static void
indexed(unsigned type, int first, unsigned base, unsigned rel_type, int rel, unsigned comp,
        unsigned mask, unsigned swizzle)
{
   int dims = first >= 0 ? D3D10_SB_OPERAND_INDEX_2D : D3D10_SB_OPERAND_INDEX_1D;
   int d = first >= 0 ? 1 : 0;
   bool one = rel_type == T_FLAT;
   dword(operand(type, dims) |
         ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
         (mask ? ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
                 ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(mask << D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT)
               : ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
                 swizzle) |
         ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(d, D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE));
   if (first >= 0)
      dword(first);
   dword(base);
   dword(operand(rel_type, rel < 0 ? D3D10_SB_OPERAND_INDEX_0D : D3D10_SB_OPERAND_INDEX_1D) |
         (one ? ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_1_COMPONENT)
              : ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
                ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) |
                ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(comp)));
   if (rel >= 0)
      dword(rel);
}

static void group(unsigned x, unsigned y, unsigned z) { op(D3D11_SB_OPCODE_DCL_THREAD_GROUP, 0); dword(x); dword(y); dword(z); end(); }
static void temps(unsigned t) { op(D3D10_SB_OPCODE_DCL_TEMPS, 0); dword(t); end(); }
static void input(unsigned type, unsigned mask) { op(D3D10_SB_OPCODE_DCL_INPUT, 0); dst(type, -1, mask); end(); }
static void uav_raw(int u) { op(D3D11_SB_OPCODE_DCL_UNORDERED_ACCESS_VIEW_RAW, 0); dst(T_UAV, u, 0); end(); }
static void uav_struct(int u, unsigned s) { op(D3D11_SB_OPCODE_DCL_UNORDERED_ACCESS_VIEW_STRUCTURED, 0); dst(T_UAV, u, 0); dword(s); end(); }
static void srv_raw(int t) { op(D3D11_SB_OPCODE_DCL_RESOURCE_RAW, 0); dst(T_SRV, t, 0); end(); }
static void srv_struct(int t, unsigned s) { op(D3D11_SB_OPCODE_DCL_RESOURCE_STRUCTURED, 0); dst(T_SRV, t, 0); dword(s); end(); }
static void
uav_typed(int u, unsigned dim, unsigned ret)
{
   op(D3D11_SB_OPCODE_DCL_UNORDERED_ACCESS_VIEW_TYPED, ENCODE_D3D10_SB_RESOURCE_DIMENSION(dim));
   dst(T_UAV, u, 0);
   dword(ret * 0x1111);
   end();
}
static void op0(unsigned o) { op(o, 0); end(); }

/* ----------------------------------------------------- the machine */

static struct { unsigned *data; unsigned bytes; } uav[8], srv[8];
static unsigned counters[8];
/* Typed views: 8x8 texels of one or four words, whatever the target. */
static struct { unsigned texel[8][8][4]; unsigned w, h; enum pipe_format seen; } img[8];

static struct Shader_cs_info info;
static unsigned flags;      /* SHADER_XLATE_* */

static void *
lookup(const struct tgsi_buffer *b, uint32_t unit, uint32_t *size)
{
   *size = 0;
   if (unit >= info.num_buffers)
      return NULL;
   unsigned i = info.buffers[unit].index;
   switch (info.buffers[unit].kind) {
   case SHADER_CS_BUFFER_UAV: *size = uav[i].bytes; return uav[i].data;
   case SHADER_CS_BUFFER_SRV: *size = srv[i].bytes; return srv[i].data;
   default: *size = 4; return &counters[i];
   }
}

static unsigned *
texel(const struct tgsi_image_params *p, int s, int t)
{
   unsigned y = p->tgsi_tex_instr == TGSI_TEXTURE_BUFFER || p->tgsi_tex_instr == TGSI_TEXTURE_1D ? 0 : t;
   img[p->unit].seen = p->format;
   return (unsigned)s < img[p->unit].w && y < img[p->unit].h ? img[p->unit].texel[y][s] : NULL;
}

static void
image_load(const struct tgsi_image *i, const struct tgsi_image_params *p, const int s[4],
           const int t[4], const int r[4], const int sm[4], float rgba[4][4])
{
   for (int j = 0; j < 4; j++) {
      unsigned *px = texel(p, s[j], t[j]);
      for (int c = 0; c < 4; c++)
         ((unsigned *)rgba[c])[j] = px ? (c ? c == 3 : px[0]) : 0;
   }
}

static void
image_store(const struct tgsi_image *i, const struct tgsi_image_params *p, const int s[4],
            const int t[4], const int r[4], const int sm[4], float rgba[4][4])
{
   for (int j = 0; j < 4; j++) {
      unsigned *px = texel(p, s[j], t[j]);
      if (px && (p->execmask & (1 << j)))
         for (int c = 0; c < 4; c++)
            px[c] = ((unsigned *)rgba[c])[j];
   }
}

static void
image_op(const struct tgsi_image *i, const struct tgsi_image_params *p, enum tgsi_opcode o,
         const int s[4], const int t[4], const int r[4], const int sm[4], float rgba[4][4],
         float rgba2[4][4])
{
   for (int j = 0; j < 4; j++) {
      unsigned *px = texel(p, s[j], t[j]), v = ((unsigned *)rgba[0])[j], old = 0;
      if (px && (p->execmask & (1 << j))) {
         old = px[0];
         if (o == TGSI_OPCODE_ATOMUADD)
            px[0] += v;
         else if (o == TGSI_OPCODE_ATOMCAS)
            px[0] = old == v ? ((unsigned *)rgba2[0])[j] : old;
         else
            abort();
      }
      ((unsigned *)rgba[0])[j] = old;
   }
}

static void
image_dims(const struct tgsi_image *i, const struct tgsi_image_params *p, int dims[4])
{
   dims[0] = img[p->unit].w;
   dims[1] = img[p->unit].h;
   dims[2] = dims[3] = 0;
}

/* A gather as the samplers see it: what they were given, not a texture. */
static void
sample(struct tgsi_sampler *smp, const unsigned view, const unsigned sampler, const float s[4],
       const float t[4], const float r[4], const float c0[4], const float c1[4],
       float derivs[3][2][4], const int8_t offset[3], enum tgsi_sampler_control control,
       float rgba[4][4])
{
   if (control != TGSI_SAMPLER_GATHER)
      abort();
   for (int j = 0; j < 4; j++) {
      rgba[0][j] = s[j];
      rgba[1][j] = offset[0];
      rgba[2][j] = offset[1];
      rgba[3][j] = r[j] * 100 + ((const unsigned *)c1)[j];
   }
}

static struct tgsi_sampler sampler = { sample };
static struct tgsi_buffer buffer = { lookup };
static struct tgsi_image image = { image_load, image_store, image_op, image_dims };

#ifdef SM5_SPIRV
static unsigned max_threads;     /* cut larger groups, 0: do not */

static struct pipe_screen *
get_screen(void)
{
   static struct pipe_screen *screen;
   if (!screen)
      screen = softpipe_create_screen(null_sw_create());
   return screen;
}

static const struct tgsi_token *
finish(void)
{
   struct pipe_screen *screen = get_screen();
   struct dxbc_nir_options options = { .max_threads = max_threads, .pair_units = true };
   struct dxbc_nir_resources r;
   char why[256];

   op0(D3D10_SB_OPCODE_RET);
   code[1] = n;
   struct nir_shader *nir = dxbc_to_nir(code, screen, &options, &r, why, sizeof why);
   if (!nir) {
      printf("     not taken: %s\n", why);
      return NULL;
   }
   memset(&info, 0, sizeof info);
   for (int i = 0; i < 3; i++)
      info.block[i] = r.block[i];
   info.shared_size = r.shared_size;
   info.images = r.images;
   info.num_buffers = r.num_buffers;
   for (unsigned i = 0; i < r.num_buffers; i++) {
      info.buffers[i].kind = r.buffers[i].kind;
      info.buffers[i].index = r.buffers[i].index;
   }
   return nir_to_tgsi(nir, screen);
}
#else
static const struct tgsi_token *
finish(void)
{
   op0(D3D10_SB_OPCODE_RET);
   code[1] = n;
   return flags ? Shader_tgsi_translate_flags(code, NULL, flags, &info)
                : Shader_tgsi_translate_compute(code, &info);
}
#endif

/* As softpipe_launch_grid. */
static bool
dispatch(unsigned gx, unsigned gy, unsigned gz)
{
   const struct tgsi_token *tokens = finish();
   if (!tokens)
      return false;
   if (verbose)
      tgsi_dump(tokens, 0);

   unsigned bw = info.block[0], bh = info.block[1], bd = info.block[2];
   unsigned threads = ((bw + 3) / 4) * bh * bd, idx = 0;
   struct tgsi_exec_machine **m = calloc(threads, sizeof *m);
   char *local = calloc(1, info.shared_size + 1);

   for (unsigned z = 0; z < bd; z++)
      for (unsigned y = 0; y < bh; y++)
         for (unsigned x = 0; x < bw; x += 4, idx++) {
            m[idx] = tgsi_exec_machine_create(MESA_SHADER_COMPUTE);
            m[idx]->LocalMem = local;
            m[idx]->LocalMemSize = info.shared_size;
            m[idx]->NonHelperMask = (1 << (bw - x < 4 ? bw - x : 4)) - 1;
            tgsi_exec_machine_bind_shader(m[idx], tokens, &sampler, &image, &buffer);
            int sv = m[idx]->SysSemanticToIndex[TGSI_SEMANTIC_THREAD_ID];
            for (int j = 0; j < 4 && sv != -1; j++) {
               m[idx]->SystemValue[sv].xyzw[0].i[j] = x + j;
               m[idx]->SystemValue[sv].xyzw[1].i[j] = y;
               m[idx]->SystemValue[sv].xyzw[2].i[j] = z;
            }
         }
   for (unsigned g = 0; g < gx * gy * gz; g++) {
      bool again = false, first = true;
      do {
         again = false;
         for (unsigned i = 0; i < threads; i++) {
            int sv = m[i]->SysSemanticToIndex[TGSI_SEMANTIC_BLOCK_ID];
            for (int j = 0; j < 4 && sv != -1 && first; j++) {
               m[i]->SystemValue[sv].xyzw[0].i[j] = g % gx;
               m[i]->SystemValue[sv].xyzw[1].i[j] = g / gx % gy;
               m[i]->SystemValue[sv].xyzw[2].i[j] = g / gx / gy;
            }
            tgsi_exec_machine_run(m[i], first ? 0 : m[i]->pc);
            again |= m[i]->pc != -1;
         }
         first = false;
      } while (again);
   }
   for (unsigned i = 0; i < threads; i++) {
      tgsi_exec_machine_bind_shader(m[i], NULL, NULL, NULL, NULL);
      tgsi_exec_machine_destroy(m[i]);
   }
   free(m);
   free(local);
   ureg_free_tokens(tokens);
   return true;
}

/* ------------------------------------------------------- the tests */

static unsigned mem_u[2][64], mem_t[2][64];
static int failed;

static void
reset(void)
{
   memset(mem_u, 0xcd, sizeof mem_u);
   for (int i = 0; i < 64; i++) {
      mem_t[0][i] = 100 + i;
      mem_t[1][i] = 1000 + i;
   }
   for (int i = 0; i < 2; i++) {
      uav[i].data = mem_u[i]; uav[i].bytes = sizeof mem_u[i];
      srv[i].data = mem_t[i]; srv[i].bytes = sizeof mem_t[i];
   }
   memset(counters, 0, sizeof counters);
   memset(img, 0, sizeof img);
   img[0].w = 8; img[0].h = 8;
   begin();
}

static void
check(const char *what, const unsigned *got, const unsigned *want, unsigned count)
{
   for (unsigned i = 0; i < count; i++)
      if (got[i] != want[i]) {
         printf("FAIL %s: word %u is 0x%x, not 0x%x\n", what, i, got[i], want[i]);
         failed++;
         return;
      }
   printf("ok   %s\n", what);
}

static void
check_that(const char *what, bool ok)
{
   printf("%s %s\n", ok ? "ok  " : "FAIL", what);
   failed += !ok;
}

#define GUARD 0xcdcdcdcdu

static void
test_ids(void)
{
   /* u0[flat * 16 + group.x * 96] = (id.x, id.y, id.z, flat) in groups of 3x2x1 */
   unsigned want[64];
   reset();
   uav_raw(0); input(T_ID, 7); input(T_GROUP, 1); input(T_FLAT, 0); temps(1); group(3, 2, 1);
   op(D3D10_SB_OPCODE_IMAD, 0); dst(T_TEMP, 0, 1); src(T_GROUP, -1, NOSWZ); imm1(6); src(T_FLAT, -1, SWZ(X, X, X, X)); end();
   op(D3D10_SB_OPCODE_ISHL, 0); dst(T_TEMP, 0, 1); src(T_TEMP, 0, NOSWZ); imm1(4); end();
   op(D3D11_SB_OPCODE_STORE_RAW, 0); dst(T_UAV, 0, 7); src(T_TEMP, 0, NOSWZ); src(T_ID, -1, NOSWZ); end();
   op(D3D10_SB_OPCODE_IADD, 0); dst(T_TEMP, 0, 1); src(T_TEMP, 0, NOSWZ); imm1(12); end();
   op(D3D11_SB_OPCODE_STORE_RAW, 0); dst(T_UAV, 0, 1); src(T_TEMP, 0, NOSWZ); src(T_FLAT, -1, SWZ(X, X, X, X)); end();
   bool ran = dispatch(2, 1, 1);
   for (int i = 0; i < 64; i++)
      want[i] = GUARD;
   for (unsigned g = 0; g < 2; g++)
      for (unsigned f = 0; f < 6; f++) {
         unsigned *w = &want[(g * 6 + f) * 4];
         w[0] = g * 3 + f % 3; w[1] = f / 3; w[2] = 0; w[3] = f;
      }
   check_that("ids: translated", ran);
   check("ids: vThreadID, vThreadGroupID, flattened, raw stores", mem_u[0], want, 64);
}

static void
test_structured(void)
{
   /* struct { uint a, b, c; } t1 (stride 12) -> u0 (stride 8):
    * u0[i] = (t1[i].c, t1[i].a); the swizzle picks words from the address on */
   unsigned want[8];
   reset();
   srv_struct(1, 12); uav_struct(0, 8); input(T_ID, 1); temps(1); group(4, 1, 1);
   op(D3D11_SB_OPCODE_LD_STRUCTURED, 0); dst(T_TEMP, 0, 3); src(T_ID, -1, SWZ(X, X, X, X)); imm1(0); src(T_SRV, 1, SWZ(Z, X, X, X)); end();
   op(D3D11_SB_OPCODE_STORE_STRUCTURED, 0); dst(T_UAV, 0, 3); src(T_ID, -1, SWZ(X, X, X, X)); imm1(0); src(T_TEMP, 0, NOSWZ); end();
   dispatch(1, 1, 1);
   for (unsigned i = 0; i < 4; i++) {
      want[i * 2] = 1000 + i * 3 + 2;
      want[i * 2 + 1] = 1000 + i * 3;
   }
   check("structured: t# to u#, swizzle", mem_u[0], want, 8);
   /* In the order of their use, but by way of SPIR-V u# come first. */
   const unsigned t = info.buffers[0].kind == SHADER_CS_BUFFER_SRV ? 0 : 1;
   check_that("structured: t1 and u0 are two buffers",
              info.num_buffers == 2 && info.buffers[t].kind == SHADER_CS_BUFFER_SRV &&
              info.buffers[t].index == 1 && info.buffers[1 - t].kind == SHADER_CS_BUFFER_UAV &&
              info.buffers[1 - t].index == 0);
}

static void
test_bounds(void)
{
   /* a load past the end reads 0, a store there writes nothing, bufinfo */
   unsigned want[8] = { 0, 103, 256, 21, GUARD, GUARD, GUARD, GUARD };
   reset();
   srv_raw(0); srv_struct(1, 12); uav_raw(0); uav_raw(1); temps(1); group(1, 1, 1);
   op(D3D11_SB_OPCODE_LD_RAW, 0); dst(T_TEMP, 0, 1); imm1(256); src(T_SRV, 0, NOSWZ); end();
   op(D3D11_SB_OPCODE_LD_RAW, 0); dst(T_TEMP, 0, 2); imm1(12); src(T_SRV, 0, SWZ(X, X, X, X)); end();
   op(D3D11_SB_OPCODE_BUFINFO, 0); dst(T_TEMP, 0, 4); src(T_SRV, 0, NOSWZ); end();
   op(D3D11_SB_OPCODE_BUFINFO, 0); dst(T_TEMP, 0, 8); src(T_SRV, 1, NOSWZ); end();
   op(D3D11_SB_OPCODE_STORE_RAW, 0); dst(T_UAV, 0, 15); imm1(0); src(T_TEMP, 0, NOSWZ); end();
   op(D3D11_SB_OPCODE_STORE_RAW, 0); dst(T_UAV, 1, 1); imm1(256); imm1(7); end();
   dispatch(1, 1, 1);
   check("bounds: reads past the end, bufinfo", mem_u[0], want, 8);
   check("bounds: a store past the end", mem_u[1], want + 4, 4);
}

static void
test_atomics(void)
{
   /* 8 threads: u0[0] += id; u0[1] = max; each gets the old u0[2]++;
    * cmp_exch on u0[3]: one thread wins */
   unsigned total = 0, seen = 0;
   reset();
   memset(mem_u, 0, sizeof mem_u);
   uav_raw(0); uav_struct(1, 8); input(T_ID, 1); temps(1); group(8, 1, 1);
   op(D3D11_SB_OPCODE_ATOMIC_IADD, 0); dst(T_UAV, 0, 0); imm1(0); src(T_ID, -1, SWZ(X, X, X, X)); end();
   op(D3D11_SB_OPCODE_ATOMIC_UMAX, 0); dst(T_UAV, 0, 0); imm1(4); src(T_ID, -1, SWZ(X, X, X, X)); end();
   op(D3D11_SB_OPCODE_IMM_ATOMIC_IADD, 0); dst(T_TEMP, 0, 1); dst(T_UAV, 0, 0); imm1(8); imm1(1); end();
   op(D3D11_SB_OPCODE_IMM_ATOMIC_CMP_EXCH, 0); dst(T_TEMP, 0, 2); dst(T_UAV, 0, 0); imm1(12); imm1(0); imm1(5); end();
   op(D3D11_SB_OPCODE_STORE_STRUCTURED, 0); dst(T_UAV, 1, 3); src(T_ID, -1, SWZ(X, X, X, X)); imm1(0); src(T_TEMP, 0, NOSWZ); end();
   /* a structured atomic: index id.x (as (id.x, 4)) */
   op(D3D10_SB_OPCODE_MOV, 0); dst(T_TEMP, 0, 1); src(T_ID, -1, NOSWZ); end();
   op(D3D10_SB_OPCODE_MOV, 0); dst(T_TEMP, 0, 2); imm1(4); end();
   op(D3D11_SB_OPCODE_ATOMIC_OR, 0); dst(T_UAV, 1, 0); src(T_TEMP, 0, NOSWZ); imm1(0x100); end();
   dispatch(1, 1, 1);
   const unsigned want[4] = { 28, 7, 8, 5 };
   check("atomics: iadd, umax, imm iadd, cmp_exch", mem_u[0], want, 4);
   for (int i = 0; i < 8; i++) {
      seen |= 1u << mem_u[1][i * 2];
      total += (mem_u[1][i * 2 + 1] & 0xff) == 0;
   }
   check_that("atomics: every old value once, one winner", seen == 0xff && total == 1);
   check_that("atomics: on a structure's member", (mem_u[1][1] & 0x100) && (mem_u[1][15] & 0x100));
}

static void
test_counter(void)
{
   /* append: u0[alloc] = id; then consume twice from u1's counter */
   unsigned want[4] = { 6, 5, 4, 3 };
   unsigned seen = 0;
   reset();
   uav_struct(0, 4); input(T_ID, 1); temps(1); group(5, 1, 1);
   op(D3D11_SB_OPCODE_IMM_ATOMIC_ALLOC, 0); dst(T_TEMP, 0, 1); dst(T_UAV, 0, 0); end();
   op(D3D11_SB_OPCODE_STORE_STRUCTURED, 0); dst(T_UAV, 0, 1); src(T_TEMP, 0, NOSWZ); imm1(0); src(T_ID, -1, SWZ(X, X, X, X)); end();
   counters[0] = 2;
   dispatch(1, 1, 1);
   for (int i = 2; i < 7; i++)
      seen |= 1u << (mem_u[0][i] & 31);
   check_that("counter: append from 2", counters[0] == 7 && seen == 0x1f && mem_u[0][1] == GUARD && mem_u[0][7] == GUARD);

   reset();
   uav_struct(0, 4); uav_struct(1, 4); input(T_ID, 1); temps(1); group(1, 1, 1);
   op(D3D11_SB_OPCODE_IMM_ATOMIC_CONSUME, 0); dst(T_TEMP, 0, 1); dst(T_UAV, 1, 0); end();
   op(D3D11_SB_OPCODE_STORE_STRUCTURED, 0); dst(T_UAV, 0, 1); src(T_ID, -1, SWZ(X, X, X, X)); imm1(0); src(T_TEMP, 0, NOSWZ); end();
   counters[1] = 7;
   dispatch(4, 1, 1);
   check("counter: consume from 7", mem_u[0], want, 4);
}

static void
test_shared(void)
{
   /* g0[id] = id * 3; barrier; u0[group * 8 + id] = g0[7 - id]. g1 before it
    * keeps g0 off address 0. A write past g0 stays inside g0. */
   unsigned want[16];
   reset();
   uav_raw(0); input(T_LOCAL, 1); input(T_ID, 1); temps(1); group(8, 1, 1);
   op(D3D11_SB_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_RAW, 0); dst(T_TGSM, 1, 0); dword(16); end();
   op(D3D11_SB_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_STRUCTURED, 0); dst(T_TGSM, 0, 0); dword(4); dword(8); end();
   op(D3D11_SB_OPCODE_STORE_RAW, 0); dst(T_TGSM, 1, 15); imm1(0); imm4(9, 9, 9, 9); end();
   op(D3D10_SB_OPCODE_IMUL, 0); dword(operand(D3D10_SB_OPERAND_TYPE_NULL, D3D10_SB_OPERAND_INDEX_0D)); dst(T_TEMP, 0, 1); src(T_LOCAL, -1, NOSWZ); imm1(3); end();
   op(D3D11_SB_OPCODE_STORE_STRUCTURED, 0); dst(T_TGSM, 0, 1); src(T_LOCAL, -1, SWZ(X, X, X, X)); imm1(0); src(T_TEMP, 0, NOSWZ); end();
   op(D3D11_SB_OPCODE_SYNC, D3D11_SB_SYNC_THREADS_IN_GROUP | D3D11_SB_SYNC_THREAD_GROUP_SHARED_MEMORY); end();
   op(D3D10_SB_OPCODE_IADD, 0); dst(T_TEMP, 0, 1); src(T_LOCAL | NEG, -1, SWZ(X, X, X, X)); imm1(7); end();
   op(D3D11_SB_OPCODE_LD_STRUCTURED, 0); dst(T_TEMP, 0, 1); src(T_TEMP, 0, NOSWZ); imm1(0); src(T_TGSM, 0, SWZ(X, X, X, X)); end();
   op(D3D10_SB_OPCODE_ISHL, 0); dst(T_TEMP, 0, 2); src(T_ID, -1, SWZ(X, X, X, X)); imm1(2); end();
   op(D3D11_SB_OPCODE_STORE_RAW, 0); dst(T_UAV, 0, 1); src(T_TEMP, 0, SWZ(Y, Y, Y, Y)); src(T_TEMP, 0, SWZ(X, X, X, X)); end();
   dispatch(2, 1, 1);
   for (unsigned i = 0; i < 16; i++)
      want[i] = (7 - i % 8) * 3;
   check("groupshared: written, synced, read reversed", mem_u[0], want, 16);
#ifndef SM5_SPIRV
   /* Of the TGSI path only: SPIR-V drops g1, which nothing reads, and holds
    * a write past a variable inside the group's memory, not the variable. */
   check_that("groupshared: 48 bytes", info.shared_size == 48);

   reset();
   uav_raw(0); temps(1); group(1, 1, 1);
   op(D3D11_SB_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_STRUCTURED, 0); dst(T_TGSM, 0, 0); dword(8); dword(2); end();
   op(D3D11_SB_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_RAW, 0); dst(T_TGSM, 1, 0); dword(4); end();
   op(D3D11_SB_OPCODE_STORE_RAW, 0); dst(T_TGSM, 1, 1); imm1(0); imm1(77); end();
   op(D3D11_SB_OPCODE_STORE_STRUCTURED, 0); dst(T_TGSM, 0, 1); imm1(2); imm1(0); imm1(5); end();
   op(D3D11_SB_OPCODE_LD_RAW, 0); dst(T_TEMP, 0, 1); imm1(0); src(T_TGSM, 1, NOSWZ); end();
   op(D3D11_SB_OPCODE_STORE_RAW, 0); dst(T_UAV, 0, 1); imm1(0); src(T_TEMP, 0, NOSWZ); end();
   dispatch(1, 1, 1);
   check_that("groupshared: a write past one variable leaves the next", mem_u[0][0] == 77);
#endif
}

static void
test_indexed(void)
{
   /* x0[flat] = id * 10, read back at 3 - id, plus icb[id + 1].y */
   static const unsigned icb[] = { 1, 2, 0, 0,  3, 4, 0, 0,  5, 6, 0, 0,  7, 8, 0, 0,  9, 10, 0, 0 };
   unsigned want[8];
   reset();
   dword(ENCODE_D3D10_SB_CUSTOMDATA_CLASS(D3D10_SB_CUSTOMDATA_DCL_IMMEDIATE_CONSTANT_BUFFER));
   dword(2 + 20);
   for (int i = 0; i < 20; i++)
      dword(icb[i]);
   uav_raw(0); input(T_ID, 1); input(T_FLAT, 0); temps(2);
   op(D3D10_SB_OPCODE_DCL_INDEXABLE_TEMP, 0); dword(0); dword(4); dword(4); end();
   group(4, 1, 1);
   for (int i = 0; i < 4; i++) {
      op(D3D10_SB_OPCODE_MOV, 0);
      dword(operand(D3D10_SB_OPERAND_TYPE_INDEXABLE_TEMP, D3D10_SB_OPERAND_INDEX_2D) |
            ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
            ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(0xf << D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT));
      dword(0); dword(i);
      imm4(500 + i, 0, 0, 0);
      end();
   }
   op(D3D10_SB_OPCODE_IMAD, 0); dst(T_TEMP, 0, 1); src(T_ID, -1, SWZ(X, X, X, X)); imm1(10); imm1(0); end();
   op(D3D10_SB_OPCODE_MOV, 0); indexed(D3D10_SB_OPERAND_TYPE_INDEXABLE_TEMP, 0, 0, T_FLAT, -1, X, 1, 0); src(T_TEMP, 0, NOSWZ); end();
   op(D3D10_SB_OPCODE_IADD, 0); dst(T_TEMP, 0, 2); src(T_ID | NEG, -1, SWZ(X, X, X, X)); imm1(3); end();
   op(D3D10_SB_OPCODE_MOV, 0); dst(T_TEMP, 0, 4); indexed(D3D10_SB_OPERAND_TYPE_INDEXABLE_TEMP, 0, 0, T_TEMP, 0, Y, 0, SWZ(X, X, X, X)); end();
   op(D3D10_SB_OPCODE_MOV, 0); dst(T_TEMP, 0, 8); indexed(D3D10_SB_OPERAND_TYPE_IMMEDIATE_CONSTANT_BUFFER, -1, 1, T_ID, -1, X, 0, SWZ(Y, Y, Y, Y)); end();
   op(D3D10_SB_OPCODE_ISHL, 0); dst(T_TEMP, 0, 1); src(T_ID, -1, SWZ(X, X, X, X)); imm1(3); end();
   op(D3D11_SB_OPCODE_STORE_RAW, 0); dst(T_UAV, 0, 3); src(T_TEMP, 0, NOSWZ); src(T_TEMP, 0, SWZ(Z, W, W, W)); end();
   dispatch(1, 1, 1);
   for (unsigned i = 0; i < 4; i++) {
      want[i * 2] = 500 + 3 - i;
      want[i * 2 + 1] = icb[(i + 1) * 4 + 1];
   }
   check("indexed: x#[vThreadIDInGroupFlattened] written, icb[id + 1]", mem_u[0], want, 8);
}

static void
test_images(void)
{
   /* a write only typed view keeps no format; one that is read has it */
   reset();
   uav_typed(0, D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D, D3D10_SB_RETURN_TYPE_UNORM);
   input(T_ID, 3); temps(1); group(4, 4, 1);
   op(D3D11_SB_OPCODE_STORE_UAV_TYPED, 0); dst(T_UAV, 0, 15); src(T_ID, -1, SWZ(X, Y, Y, Y)); src(T_ID, -1, SWZ(Y, X, X, X)); end();
   dispatch(1, 1, 1);
   check_that("typed: stored at (x, y)", img[0].texel[2][3][0] == 2 && img[0].texel[2][3][1] == 3 && img[0].texel[4][4][0] == 0);
   check_that("typed: a store names no format", img[0].seen == PIPE_FORMAT_NONE && info.images == 1 && info.num_buffers == 0);

   reset();
   uav_typed(0, D3D10_SB_RESOURCE_DIMENSION_BUFFER, D3D10_SB_RETURN_TYPE_UINT);
   uav_raw(0 + 1); input(T_ID, 1); temps(1); group(4, 1, 1);
   op(D3D11_SB_OPCODE_IMM_ATOMIC_IADD, 0); dst(T_TEMP, 0, 1); dst(T_UAV, 0, 0); imm1(2); imm1(10); end();
   op(D3D11_SB_OPCODE_SYNC, D3D11_SB_SYNC_THREADS_IN_GROUP | D3D11_SB_SYNC_UNORDERED_ACCESS_VIEW_MEMORY_GROUP); end();
   op(D3D11_SB_OPCODE_LD_UAV_TYPED, 0); dst(T_TEMP, 0, 1); imm4(2, 2, 2, 2); src(T_UAV, 0, NOSWZ); end();
#ifdef SM5_SPIRV      /* dxbc-spirv takes resinfo of textures only, as FXC makes it */
   op(D3D11_SB_OPCODE_BUFINFO, 0); dst(T_TEMP, 0, 2); src(T_UAV, 0, SWZ(X, X, X, X)); end();
#else
   op(D3D10_SB_OPCODE_RESINFO, ENCODE_D3D10_SB_RESINFO_INSTRUCTION_RETURN_TYPE(D3D10_SB_RESINFO_INSTRUCTION_RETURN_UINT)); dst(T_TEMP, 0, 2); imm1(0); src(T_UAV, 0, SWZ(X, X, X, X)); end();
#endif
   op(D3D11_SB_OPCODE_STORE_RAW, 0); dst(T_UAV, 1, 3); imm1(0); src(T_TEMP, 0, NOSWZ); end();
   dispatch(1, 1, 1);
   const unsigned want[2] = { 40, 8 };
   check("typed: atomics, a load, its size", mem_u[1], want, 2);
   check_that("typed: read as R32_UINT", img[0].seen == PIPE_FORMAT_R32_UINT);
}

static void
test_carry(void)
{
   unsigned want[8] = { 4, 1, 0xfffffffb, 1, 7, 3, 0, 0 };
   reset();
   memset(mem_u, 0, sizeof mem_u);
   uav_raw(0); temps(3); group(1, 1, 1);
   op(D3D11_SB_OPCODE_UADDC, 0); dst(T_TEMP, 0, 1); dst(T_TEMP, 0, 2); imm1(0xffffffff); imm1(5); end();
   op(D3D11_SB_OPCODE_USUBB, 0); dst(T_TEMP, 0, 4); dst(T_TEMP, 0, 8); imm1(0); imm1(5); end();
   op(D3D11_SB_OPCODE_SWAPC, 0); dst(T_TEMP, 1, 1); dst(T_TEMP, 1, 2); imm1(1); imm1(3); imm1(7); end();
   op(D3D11_SB_OPCODE_STORE_RAW, 0); dst(T_UAV, 0, 15); imm1(0); src(T_TEMP, 0, NOSWZ); end();
   op(D3D11_SB_OPCODE_STORE_RAW, 0); dst(T_UAV, 0, 3); imm1(16); src(T_TEMP, 1, NOSWZ); end();
   dispatch(1, 1, 1);
   check("uaddc, usubb, swapc", mem_u[0], want, 8);
}

static void
test_branches(void)
{
   /* branches no thread, some and every thread take, nested, in a loop:
    * r0.x counts up to id.x + 1, r0.y collects */
   unsigned want[4];
   reset();
   uav_raw(0); input(T_ID, 1); temps(2); group(4, 1, 1);
   op(D3D10_SB_OPCODE_MOV, 0); dst(T_TEMP, 0, 15); imm4(0, 0, 0, 0); end();
   op0(D3D10_SB_OPCODE_LOOP);
   op(D3D10_SB_OPCODE_UGE, 0); dst(T_TEMP, 1, 1); src(T_ID, -1, SWZ(X, X, X, X)); src(T_TEMP, 0, SWZ(X, X, X, X)); end();
   op(D3D10_SB_OPCODE_BREAKC, ENCODE_D3D10_SB_INSTRUCTION_TEST_BOOLEAN(D3D10_SB_INSTRUCTION_TEST_ZERO)); src(T_TEMP, 1, SWZ(X, X, X, X)); end();
   op(D3D10_SB_OPCODE_IEQ, 0); dst(T_TEMP, 1, 2); src(T_TEMP, 0, SWZ(X, X, X, X)); imm1(99); end();
   op(D3D10_SB_OPCODE_IF, ENCODE_D3D10_SB_INSTRUCTION_TEST_BOOLEAN(D3D10_SB_INSTRUCTION_TEST_NONZERO)); src(T_TEMP, 1, SWZ(Y, Y, Y, Y)); end();
   op(D3D10_SB_OPCODE_IADD, 0); dst(T_TEMP, 0, 2); src(T_TEMP, 0, SWZ(Y, Y, Y, Y)); imm1(1000); end();     /* none */
   op0(D3D10_SB_OPCODE_ELSE);
   op(D3D10_SB_OPCODE_IEQ, 0); dst(T_TEMP, 1, 2); src(T_TEMP, 0, SWZ(X, X, X, X)); imm1(2); end();
   op(D3D10_SB_OPCODE_IF, ENCODE_D3D10_SB_INSTRUCTION_TEST_BOOLEAN(D3D10_SB_INSTRUCTION_TEST_NONZERO)); src(T_TEMP, 1, SWZ(Y, Y, Y, Y)); end();
   op(D3D10_SB_OPCODE_IADD, 0); dst(T_TEMP, 0, 2); src(T_TEMP, 0, SWZ(Y, Y, Y, Y)); imm1(100); end();
   op0(D3D10_SB_OPCODE_ENDIF);
   op(D3D10_SB_OPCODE_IADD, 0); dst(T_TEMP, 0, 2); src(T_TEMP, 0, SWZ(Y, Y, Y, Y)); imm1(1); end();
   op0(D3D10_SB_OPCODE_ENDIF);
   op(D3D10_SB_OPCODE_IADD, 0); dst(T_TEMP, 0, 1); src(T_TEMP, 0, SWZ(X, X, X, X)); imm1(1); end();
   op0(D3D10_SB_OPCODE_ENDLOOP);
   op(D3D10_SB_OPCODE_ISHL, 0); dst(T_TEMP, 0, 1); src(T_ID, -1, SWZ(X, X, X, X)); imm1(2); end();
   op(D3D11_SB_OPCODE_STORE_RAW, 0); dst(T_UAV, 0, 1); src(T_TEMP, 0, NOSWZ); src(T_TEMP, 0, SWZ(Y, Y, Y, Y)); end();
   dispatch(1, 1, 1);
   for (unsigned i = 0; i < 4; i++)
      want[i] = i + 1 + (i >= 2 ? 100 : 0);
   check("branches no thread takes, in a loop", mem_u[0], want, 4);
}

static void sw_case(unsigned v) { op(D3D10_SB_OPCODE_CASE, 0); imm1(v); end(); }
static void add(unsigned mask, unsigned swz, unsigned v) { op(D3D10_SB_OPCODE_IADD, 0); dst(T_TEMP, 0, mask); src(T_TEMP, 0, swz); imm1(v); end(); }
static void
when(unsigned opcode, unsigned type, int index, unsigned swz, unsigned v)
{
   /* r1.w = register == v, then a conditional instruction on it */
   op(D3D10_SB_OPCODE_IEQ, 0); dst(T_TEMP, 1, 8); src(type, index, swz); imm1(v); end();
   op(opcode, ENCODE_D3D10_SB_INSTRUCTION_TEST_BOOLEAN(D3D10_SB_INSTRUCTION_TEST_NONZERO)); src(T_TEMP, 1, SWZ(W, W, W, W)); end();
}

static unsigned
switch_model(unsigned id)
{
   unsigned y = 0;
   for (unsigned x = 0; ; ) {
      if (x >= 6)
         break;
      x++;
      switch (x + id) {
      case 1: y += 1; break;
      case 2:                       /* runs into the next */
      case 3: y += 10; if (id == 1) break; y += 5;
      default: y += 100; break;     /* in the middle; 3 falls into it */
      case 5: continue;
      case 6:
         switch (id) {
         case 2: continue;
         case 3: y += 1000; break;
         }
         y += 7;
         break;
      }
      y += 10000;
   }
   return y;
}

static void
test_switch(void)
{
   unsigned want[8];
   reset();
   flags = SHADER_XLATE_SM5;
   uav_raw(0); input(T_ID, 1); temps(2); group(8, 1, 1);
   op(D3D10_SB_OPCODE_MOV, 0); dst(T_TEMP, 0, 15); imm4(0, 0, 0, 0); end();
   op0(D3D10_SB_OPCODE_LOOP);
   op(D3D10_SB_OPCODE_UGE, 0); dst(T_TEMP, 1, 1); src(T_TEMP, 0, SWZ(X, X, X, X)); imm1(6); end();
   op(D3D10_SB_OPCODE_BREAKC, ENCODE_D3D10_SB_INSTRUCTION_TEST_BOOLEAN(D3D10_SB_INSTRUCTION_TEST_NONZERO)); src(T_TEMP, 1, SWZ(X, X, X, X)); end();
   add(1, SWZ(X, X, X, X), 1);
   op(D3D10_SB_OPCODE_IADD, 0); dst(T_TEMP, 1, 2); src(T_TEMP, 0, SWZ(X, X, X, X)); src(T_ID, -1, SWZ(X, X, X, X)); end();
   op(D3D10_SB_OPCODE_SWITCH, 0); src(T_TEMP, 1, SWZ(Y, Y, Y, Y)); end();
   sw_case(1); add(2, SWZ(Y, Y, Y, Y), 1); op0(D3D10_SB_OPCODE_BREAK);
   sw_case(2); sw_case(3); add(2, SWZ(Y, Y, Y, Y), 10);
   when(D3D10_SB_OPCODE_BREAKC, T_ID, -1, SWZ(X, X, X, X), 1);
   add(2, SWZ(Y, Y, Y, Y), 5);
   op0(D3D10_SB_OPCODE_DEFAULT); add(2, SWZ(Y, Y, Y, Y), 100); op0(D3D10_SB_OPCODE_BREAK);
   sw_case(5); op0(D3D10_SB_OPCODE_CONTINUE);
   sw_case(6);
   op(D3D10_SB_OPCODE_SWITCH, 0); src(T_ID, -1, SWZ(X, X, X, X)); end();
   sw_case(2); op0(D3D10_SB_OPCODE_CONTINUE);
   sw_case(3); add(2, SWZ(Y, Y, Y, Y), 1000); op0(D3D10_SB_OPCODE_BREAK);
   op0(D3D10_SB_OPCODE_ENDSWITCH);
   add(2, SWZ(Y, Y, Y, Y), 7); op0(D3D10_SB_OPCODE_BREAK);
   op0(D3D10_SB_OPCODE_ENDSWITCH);
   add(2, SWZ(Y, Y, Y, Y), 10000);
   op0(D3D10_SB_OPCODE_ENDLOOP);
   op(D3D10_SB_OPCODE_ISHL, 0); dst(T_TEMP, 0, 1); src(T_ID, -1, SWZ(X, X, X, X)); imm1(2); end();
   op(D3D11_SB_OPCODE_STORE_RAW, 0); dst(T_UAV, 0, 1); src(T_TEMP, 0, NOSWZ); src(T_TEMP, 0, SWZ(Y, Y, Y, Y)); end();
   check_that("switch: lowered, translated", dispatch(1, 1, 1) && !info.needs_tgsi_driver);
   for (unsigned i = 0; i < 8; i++)
      want[i] = switch_model(i);
   check("switch: fall through, default in the middle, break, continue, nested", mem_u[0], want, 8);
   flags = 0;
}

static void
test_half(void)
{
   const unsigned want[8] = { 0x3c00, 0xc000, 0x3800, 0, 0x3f800000, 0xc0000000, 0x3f000000, 0x477fe000 };
   reset();
   flags = SHADER_XLATE_SM5;
   uav_raw(0); temps(2); group(1, 1, 1);
   op(D3D11_SB_OPCODE_F32TOF16, 0); dst(T_TEMP, 0, 15); imm4(0x3f800000, 0xc0000000, 0x3f000000, 0); end();
   op(D3D11_SB_OPCODE_STORE_RAW, 0); dst(T_UAV, 0, 15); imm1(0); src(T_TEMP, 0, NOSWZ); end();
   /* the upper half is not read; written over its own source */
   op(D3D10_SB_OPCODE_MOV, 0); dst(T_TEMP, 0, 15); imm4(0x7bff3c00, 0x1234c000, 0x3800, 0x7bff); end();
   op(D3D11_SB_OPCODE_F16TOF32, 0); dst(T_TEMP, 0, 15); src(T_TEMP, 0, NOSWZ); end();
   op(D3D11_SB_OPCODE_STORE_RAW, 0); dst(T_UAV, 0, 15); imm1(16); src(T_TEMP, 0, NOSWZ); end();
   dispatch(1, 1, 1);
   check("f32tof16, f16tof32", mem_u[0], want, 8);

#ifndef SM5_SPIRV
   reset();
   temps(1); group(1, 1, 1);
   op(D3D10_SB_OPCODE_CALL, 0);
   dword(operand(D3D10_SB_OPERAND_TYPE_LABEL, D3D10_SB_OPERAND_INDEX_1D)); dword(0); end();
   check_that("refused: a subroutine", !dispatch(1, 1, 1));
#endif
   flags = 0;
}

/* Gather with an offset in a register: each thread's own, six bits signed. */
static void
test_gather(void)
{
   unsigned want[32];
   for (int compare = 0; compare < 2; compare++) {
      reset();
      flags = SHADER_XLATE_SM5;
      op(D3D10_SB_OPCODE_DCL_RESOURCE, ENCODE_D3D10_SB_RESOURCE_DIMENSION(D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D));
      dst(T_SRV, 0, 0); dword(D3D10_SB_RETURN_TYPE_FLOAT * 0x1111); end();
      op(D3D10_SB_OPCODE_DCL_SAMPLER, 0); dst(D3D10_SB_OPERAND_TYPE_SAMPLER, 0, 0); end();
      uav_raw(0); input(T_ID, 1); temps(3); group(8, 1, 1);
      op(D3D10_SB_OPCODE_UTOF, 0); dst(T_TEMP, 0, 15); src(T_ID, -1, SWZ(X, X, X, X)); end();
      op(D3D10_SB_OPCODE_IMUL, 0); dword(operand(D3D10_SB_OPERAND_TYPE_NULL, D3D10_SB_OPERAND_INDEX_0D));
      dst(T_TEMP, 1, 3); src(T_ID, -1, SWZ(X, X, X, X)); imm4(3, 65, 0, 0); end();
      op(D3D10_SB_OPCODE_IADD, 0); dst(T_TEMP, 1, 3); src(T_TEMP, 1, NOSWZ); imm4(-11, -4, 0, 0); end();
      op(compare ? D3D11_SB_OPCODE_GATHER4_PO_C : D3D11_SB_OPCODE_GATHER4_PO, 0);
      dst(T_TEMP, 1, 15); src(T_TEMP, 0, NOSWZ); src(T_TEMP, 1, NOSWZ); src(T_SRV, 0, NOSWZ);
      src(D3D10_SB_OPERAND_TYPE_SAMPLER, 0, compare ? SWZ(X, X, X, X) : SWZ(Z, Z, Z, Z));
      if (compare) src(T_TEMP, 0, SWZ(X, X, X, X));
      end();
      op(D3D10_SB_OPCODE_FTOI, 0); dst(T_TEMP, 1, 15); src(T_TEMP, 1, NOSWZ); end();
      op(D3D10_SB_OPCODE_ISHL, 0); dst(T_TEMP, 0, 1); src(T_ID, -1, SWZ(X, X, X, X)); imm1(4); end();
      op(D3D11_SB_OPCODE_STORE_RAW, 0); dst(T_UAV, 0, 15); src(T_TEMP, 0, SWZ(X, X, X, X)); src(T_TEMP, 1, NOSWZ); end();
      check_that("gather: translated", dispatch(1, 1, 1));
      for (int i = 0; i < 8; i++) {
         want[i * 4] = i;
         want[i * 4 + 1] = i * 3 - 11;
         want[i * 4 + 2] = i - 4;
         want[i * 4 + 3] = compare ? i * 100 : 2;
      }
      check(compare ? "GatherCmp: each thread's own offset" : "Gather: each thread's own offset, the component",
            mem_u[0], want, 32);
   }
   flags = 0;
}

#ifdef SM5_SPIRV
static void
test_refused(void)
{
   reset();
   uav_raw(0); temps(1);
   check_that("refused: no thread group", !dispatch(1, 1, 1));

   reset();
   uav_raw(0); temps(1); group(1, 1, 1);
   op(D3D11_SB_OPCODE_LD_RAW, 0); dst(T_TEMP, 0, 15); imm1(16); src(T_UAV, 0, NOSWZ); end();
   op(D3D11_SB_OPCODE_DADD, 0); dst(T_TEMP, 0, 3); src(T_TEMP, 0, NOSWZ); src(T_TEMP, 0, SWZ(Z, W, Z, W)); end();
   op(D3D11_SB_OPCODE_STORE_RAW, 0); dst(T_UAV, 0, 3); imm1(0); src(T_TEMP, 0, NOSWZ); end();
   check_that("refused: doubles", !dispatch(1, 1, 1));
}

/* ---------------------------------------- the stages of a draw: made, not
 * run (d3d11gaps runs them). Mesa's assertions and validation are the test,
 * and what the frontend is told to bind. */

#define T_IN D3D10_SB_OPERAND_TYPE_INPUT
#define T_OUT D3D10_SB_OPERAND_TYPE_OUTPUT
#define T_SAMPLER D3D10_SB_OPERAND_TYPE_SAMPLER
#define T_STREAM D3D11_SB_OPERAND_TYPE_STREAM

static void out(int r, unsigned mask) { op(D3D10_SB_OPCODE_DCL_OUTPUT, 0); dst(T_OUT, r, mask); end(); }
static void out_siv(int r, unsigned mask, unsigned name) { op(D3D10_SB_OPCODE_DCL_OUTPUT_SIV, 0); dst(T_OUT, r, mask); dword(name); end(); }
static void mov(unsigned dtype, int d, unsigned mask, unsigned stype, int s, unsigned swizzle)
{ op(D3D10_SB_OPCODE_MOV, 0); dst(dtype, d, mask); src(stype, s, swizzle); end(); }

/* v[vertex][r], as a declaration (mask) or a source (swizzle). */
static void
vertex_input(unsigned vertex, unsigned r, unsigned mask, unsigned swizzle)
{
   dword(operand(T_IN, D3D10_SB_OPERAND_INDEX_2D) |
         ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
         (mask ? ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
                 ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(mask << D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT)
               : ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
                 swizzle));
   dword(vertex);
   dword(r);
}

static bool
translate(struct dxbc_nir_options *options, struct dxbc_nir_resources *r,
          struct pipe_stream_output_info *so)
{
   char why[256];

   op0(D3D10_SB_OPCODE_RET);
   code[1] = n;
   options->pair_units = true;
   struct nir_shader *nir = dxbc_to_nir(code, get_screen(), options, r, why, sizeof why);
   if (!nir) {
      printf("     not taken: %s\n", why);
      return false;
   }
   if (so)
      dxbc_nir_get_stream_output(nir, so);
   const struct tgsi_token *tokens = nir_to_tgsi(nir, get_screen());
   if (tokens && verbose)
      tgsi_dump(tokens, 0);
   if (tokens)
      ureg_free_tokens(tokens);
   return tokens != NULL;
}

static void
test_stages(void)
{
   struct dxbc_nir_options options;
   struct dxbc_nir_resources r;

   /* Position, two elements in one register, five clip distances. */
   memset(&options, 0, sizeof options);
   begin_stage(D3D10_SB_VERTEX_SHADER);
   op(D3D10_SB_OPCODE_DCL_INPUT, 0); dst(T_IN, 0, 7); end();
   op(D3D10_SB_OPCODE_DCL_INPUT, 0); dst(T_IN, 3, 1); end();
   op(D3D10_SB_OPCODE_DCL_INPUT_SGV, 0); dst(T_IN, 1, 1); dword(D3D10_SB_NAME_VERTEX_ID); end();
   out_siv(0, 15, D3D10_SB_NAME_POSITION); out(1, 3); out(1, 4);
   out_siv(2, 15, D3D10_SB_NAME_CLIP_DISTANCE); out_siv(3, 1, D3D10_SB_NAME_CLIP_DISTANCE);
   temps(1);
   mov(T_OUT, 0, 7, T_IN, 0, NOSWZ);
   op(D3D10_SB_OPCODE_MOV, 0); dst(T_OUT, 0, 8); imm1(0x3f800000); end();
   op(D3D10_SB_OPCODE_UTOF, 0); dst(T_OUT, 1, 3); src(T_IN, 1, SWZ(X, X, X, X)); end();
   mov(T_OUT, 1, 4, T_IN, 3, SWZ(X, X, X, X));
   mov(T_OUT, 2, 15, T_IN, 0, SWZ(X, Y, Z, X));
   mov(T_OUT, 3, 1, T_IN, 0, SWZ(X, X, X, X));
   const bool vs = translate(&options, &r, NULL);
   unsigned seen = 0;
   for (unsigned i = 0; i < DXBC_NIR_MAX_OUTPUTS; i++)
      if (r.outputs[i] < 32)
         seen |= 1u << r.outputs[i];
   printf("     first vertex %d, buffers %u, outputs 0x%x\n", r.first_vertex, r.num_buffers, seen);
   check_that("vertex shader", vs && r.first_vertex && !r.num_buffers && (seen & 7) == 7);

   /* A texture, a structured buffer, the coverage; then with its levels
    * held, which reads the frontend's constants. */
   for (int clamp = 0; clamp < 2; clamp++) {
      memset(&options, 0, sizeof options);
      options.clamp_lod = clamp;
      begin_stage(D3D10_SB_PIXEL_SHADER);
      op(D3D10_SB_OPCODE_DCL_SAMPLER, ENCODE_D3D10_SB_SAMPLER_MODE(D3D10_SB_SAMPLER_MODE_DEFAULT)); dst(T_SAMPLER, 2, 0); end();
      op(D3D10_SB_OPCODE_DCL_RESOURCE, ENCODE_D3D10_SB_RESOURCE_DIMENSION(D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D)); dst(T_SRV, 3, 0); dword(0x5555); end();
      srv_struct(5, 16);
      op(D3D10_SB_OPCODE_DCL_INPUT_PS_SIV, ENCODE_D3D10_SB_INPUT_INTERPOLATION_MODE(D3D10_SB_INTERPOLATION_LINEAR_NOPERSPECTIVE));
      dst(T_IN, 0, 3); dword(D3D10_SB_NAME_POSITION); end();
      op(D3D10_SB_OPCODE_DCL_INPUT_PS, ENCODE_D3D10_SB_INPUT_INTERPOLATION_MODE(D3D10_SB_INTERPOLATION_LINEAR)); dst(T_IN, 1, 3); end();
      op(D3D10_SB_OPCODE_DCL_INPUT_PS, ENCODE_D3D10_SB_INPUT_INTERPOLATION_MODE(D3D10_SB_INTERPOLATION_LINEAR)); dst(T_IN, 1, 4); end();
      op(D3D10_SB_OPCODE_DCL_INPUT_PS_SGV, ENCODE_D3D10_SB_INPUT_INTERPOLATION_MODE(D3D10_SB_INTERPOLATION_CONSTANT));
      dst(T_IN, 2, 1); dword(D3D10_SB_NAME_IS_FRONT_FACE); end();
      input(D3D11_SB_OPERAND_TYPE_INPUT_COVERAGE_MASK, 1);
      out(0, 15); out(1, 3);
      temps(2);
      op(D3D10_SB_OPCODE_SAMPLE, 0); dst(T_TEMP, 0, 15); src(T_IN, 1, SWZ(X, Y, X, X)); src(T_SRV, 3, NOSWZ); dst(T_SAMPLER, 2, 0); end();
      op(D3D11_SB_OPCODE_LD_STRUCTURED, 0); dst(T_TEMP, 1, 15); imm1(1); imm1(0); src(T_SRV, 5, NOSWZ); end();
      op(D3D10_SB_OPCODE_ADD, 0); dst(T_TEMP, 0, 15); src(T_TEMP, 0, NOSWZ); src(T_TEMP, 1, NOSWZ); end();
      op(D3D10_SB_OPCODE_ADD, 0); dst(T_OUT, 0, 15); src(T_TEMP, 0, NOSWZ); src(T_IN, 0, SWZ(X, Y, X, Y)); end();
      mov(T_OUT, 1, 1, D3D11_SB_OPERAND_TYPE_INPUT_COVERAGE_MASK, -1, SWZ(X, X, X, X));
      mov(T_OUT, 1, 2, T_IN, 2, SWZ(X, X, X, X));
      check_that(clamp ? "pixel shader, levels held" : "pixel shader",
                 translate(&options, &r, NULL) && r.num_units == 1 && r.units[0].view == 3 &&
                 r.units[0].sampler == 2 && r.num_buffers == 1 && r.buffers[0].index == 5 &&
                 !r.first_vertex);
   }

   /* Two streams that share o0, both written to memory. */
   struct dxbc_nir_stream_output so;
   struct pipe_stream_output_info info;
   memset(&options, 0, sizeof options);
   memset(&so, 0, sizeof so);
   so.count = 2;
   so.entries[0].reg = 0; so.entries[0].mask = 1;
   so.entries[1].stream = so.entries[1].buffer = 1; so.entries[1].mask = 6; so.entries[1].offset = 4;
   so.stride[0] = 4; so.stride[1] = 12;
   options.stream_output = &so;
   begin_stage(D3D10_SB_GEOMETRY_SHADER);
   op(D3D10_SB_OPCODE_DCL_INPUT, 0); vertex_input(1, 1, 3, 0); end();
   op(D3D10_SB_OPCODE_DCL_GS_INPUT_PRIMITIVE, ENCODE_D3D10_SB_GS_INPUT_PRIMITIVE(D3D10_SB_PRIMITIVE_POINT)); end();
   op(D3D11_SB_OPCODE_DCL_STREAM, 0); dst(T_STREAM, 0, 0); end();
   op(D3D10_SB_OPCODE_DCL_GS_OUTPUT_PRIMITIVE_TOPOLOGY, ENCODE_D3D10_SB_GS_OUTPUT_PRIMITIVE_TOPOLOGY(D3D10_SB_PRIMITIVE_TOPOLOGY_POINTLIST)); end();
   out(0, 1);
   op(D3D11_SB_OPCODE_DCL_STREAM, 0); dst(T_STREAM, 1, 0); end();
   op(D3D10_SB_OPCODE_DCL_GS_OUTPUT_PRIMITIVE_TOPOLOGY, ENCODE_D3D10_SB_GS_OUTPUT_PRIMITIVE_TOPOLOGY(D3D10_SB_PRIMITIVE_TOPOLOGY_POINTLIST)); end();
   out(0, 7);
   op(D3D10_SB_OPCODE_DCL_MAX_OUTPUT_VERTEX_COUNT, 0); dword(2); end();
   op(D3D10_SB_OPCODE_MOV, 0); dst(T_OUT, 0, 1); vertex_input(0, 1, 0, NOSWZ); end();
   op(D3D11_SB_OPCODE_EMIT_STREAM, 0); dst(T_STREAM, 0, 0); end();
   op(D3D10_SB_OPCODE_MOV, 0); dst(T_OUT, 0, 7); vertex_input(0, 1, 0, SWZ(Y, X, Y, X)); end();
   op(D3D11_SB_OPCODE_EMIT_STREAM, 0); dst(T_STREAM, 1, 0); end();
   check_that("geometry shader, two streams",
              translate(&options, &r, &info) && info.num_outputs == 2 && info.stride[1] == 3 &&
              info.output[0].stream == 0 && info.output[1].stream == 1 &&
              info.output[1].start_component == 1 && info.output[1].num_components == 2 &&
              info.output[1].dst_offset == 1 &&
              info.output[0].register_index != info.output[1].register_index);
}

/* A thread group larger than the driver runs: every thread's own number,
 * and a barrier that all of them reach before one goes on. */
static void
test_cut(void)
{
   static const unsigned sizes[][3] = { { 8, 4, 1 }, { 7, 3, 2 }, { 33, 1, 1 } };
   static const unsigned limits[] = { 16, 5, 1 };
   for (unsigned s = 0; s < 3; s++)
      for (unsigned l = 0; l < 3; l++) {
         const unsigned x = sizes[s][0], y = sizes[s][1], total = x * y * sizes[s][2];
         unsigned want[64];
         char what[80];
         reset();
         max_threads = limits[l];
         uav_raw(0); input(T_FLAT, 0); input(T_LOCAL, 7); temps(1); group(x, y, sizes[s][2]);
         op(D3D11_SB_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_STRUCTURED, 0); dst(T_TGSM, 0, 0); dword(4); dword(total); end();
         /* g0[flat] = local.x + local.y * 100 + local.z * 10000 */
         op(D3D10_SB_OPCODE_IMAD, 0); dst(T_TEMP, 0, 1); src(T_LOCAL, -1, SWZ(Y, Y, Y, Y)); imm1(100); src(T_LOCAL, -1, SWZ(X, X, X, X)); end();
         op(D3D10_SB_OPCODE_IMAD, 0); dst(T_TEMP, 0, 1); src(T_LOCAL, -1, SWZ(Z, Z, Z, Z)); imm1(10000); src(T_TEMP, 0, SWZ(X, X, X, X)); end();
         op(D3D11_SB_OPCODE_STORE_STRUCTURED, 0); dst(T_TGSM, 0, 1); src(T_FLAT, -1, SWZ(X, X, X, X)); imm1(0); src(T_TEMP, 0, SWZ(X, X, X, X)); end();
         op(D3D11_SB_OPCODE_SYNC, D3D11_SB_SYNC_THREADS_IN_GROUP | D3D11_SB_SYNC_THREAD_GROUP_SHARED_MEMORY); end();
         /* u0[flat] = g0[total - 1 - flat] */
         op(D3D10_SB_OPCODE_IADD, 0); dst(T_TEMP, 0, 1); src(T_FLAT | NEG, -1, SWZ(X, X, X, X)); imm1(total - 1); end();
         op(D3D11_SB_OPCODE_LD_STRUCTURED, 0); dst(T_TEMP, 0, 1); src(T_TEMP, 0, SWZ(X, X, X, X)); imm1(0); src(T_TGSM, 0, SWZ(X, X, X, X)); end();
         op(D3D10_SB_OPCODE_ISHL, 0); dst(T_TEMP, 0, 2); src(T_FLAT, -1, SWZ(X, X, X, X)); imm1(2); end();
         op(D3D11_SB_OPCODE_STORE_RAW, 0); dst(T_UAV, 0, 1); src(T_TEMP, 0, SWZ(Y, Y, Y, Y)); src(T_TEMP, 0, SWZ(X, X, X, X)); end();
         const bool ran = dispatch(1, 1, 1);
         for (unsigned i = 0; i < 64; i++) {
            const unsigned f = total - 1 - i;
            want[i] = i < total ? f % x + f / x % y * 100 + f / x / y * 10000 : GUARD;
         }
         snprintf(what, sizeof what, "%ux%ux%u threads, %u at a time", x, y, sizes[s][2], limits[l]);
         check_that(what, ran && info.block[0] * info.block[1] * info.block[2] == limits[l]);
         check(what, mem_u[0], want, 64);
      }
   max_threads = 0;
}
#else
static void
test_refused(void)
{
   reset();
   uav_raw(0); temps(1);
   check_that("refused: no thread group", !dispatch(1, 1, 1));

   reset();
   uav_raw(0); temps(1); group(1, 1, 1);
   op(D3D11_SB_OPCODE_F32TOF16, 0); dst(T_TEMP, 0, 1); imm1(0); end();
   check_that("refused: f32tof16", !dispatch(1, 1, 1));

   reset();
   uav_raw(0); temps(1); group(1, 1, 1);
   op(D3D11_SB_OPCODE_DADD, 0); dst(T_TEMP, 0, 3); src(T_TEMP, 0, NOSWZ); src(T_TEMP, 0, NOSWZ); end();
   check_that("refused: doubles", !dispatch(1, 1, 1));

   reset();
   temps(1); group(1, 1, 1);
   op(D3D11_SB_OPCODE_STORE_RAW, 0); dst(T_UAV, 3, 1); imm1(0); imm1(1); end();
   check_that("refused: an undeclared u#", !dispatch(1, 1, 1));

   reset();
   temps(1); group(1, 1, 1);
   op(D3D10_SB_OPCODE_SWITCH, 0); imm1(1); end();
   op0(D3D10_SB_OPCODE_DEFAULT); op0(D3D10_SB_OPCODE_BREAK); op0(D3D10_SB_OPCODE_ENDSWITCH);
   check_that("switch: only for a driver that takes TGSI", dispatch(1, 1, 1) && info.needs_tgsi_driver);
}
#endif

int
main(int argc, char **argv)
{
   verbose = argc > 1 && !strcmp(argv[1], "-v");
   setvbuf(stdout, NULL, _IONBF, 0);
   test_ids();
   test_structured();
   test_bounds();
   test_atomics();
   test_counter();
   test_shared();
   test_indexed();
   test_images();
   test_carry();
   test_branches();
   test_switch();
   test_half();
#ifdef SM5_SPIRV
   test_cut();
   test_stages();
#else
   test_gather();
#endif
   test_refused();
   printf("%s\n", failed ? "FAILED" : "PASS");
   return failed != 0;
}
