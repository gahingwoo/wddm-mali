/*
 * vpcases.h - the pictures and the blits of the video processor's test, for
 * vpnew.cpp (through ID3D11VideoContext) and tests/vp-host/blit.cpp (the
 * driver's drawing code and its shaders on the host), and the comparison
 * with vpmodel.h.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#ifndef VPCASES_H
#define VPCASES_H

#include <stdio.h>

#include "vpmodel.h"

#define VP_MAX_CASES 80
#define VP_CASE_STREAMS 3

struct vp_case {
   char name[80];
   struct vm_image out;         /* data: what was in the texture before */
   int n;
   struct vm_stream s[VP_CASE_STREAMS];
   struct vm_rect target;
   double background[3];        /* R'G'B' 0 to 1 */
   double slack;                /* codes above the runner's bound: blends quantise twice */
};

static inline unsigned
vp_rand(unsigned *state)
{
   *state = *state * 1103515245u + 12345u;
   return *state >> 16 & 0x7fff;
}

static inline unsigned
vp_seed(unsigned *seed)
{
   return *seed += 7919;
}

/* A picture of random codes within its range: the hardest thing to scale
 * right. BGRA has a random alpha too. */
static inline struct vm_image
vp_picture(enum vm_format f, enum vm_matrix m, int full, int w, int h, unsigned seed)
{
   struct vm_image im = { f, m, full, w, h, NULL };
   size_t luma = (size_t)w * h, n = vm_size(f, w, h);

   im.data = (uint8_t *)malloc(n);
   if (f != VM_P010) {
      for (size_t i = 0; i < n; i++) {
         int top = f == VM_BGRA || i < luma ? 235 : 240;
         im.data[i] = (uint8_t)(full || (f == VM_BGRA && i % 4 == 3) ? vp_rand(&seed) % 256
                                                                     : 16 + vp_rand(&seed) % (top - 15));
      }
      return im;
   }
   for (size_t i = 0; i < n / 2; i++) {
      int top = i < luma ? 940 : 960;
      unsigned c = (full ? vp_rand(&seed) % 1024 : 64 + vp_rand(&seed) % (top - 63)) << 6;
      im.data[2 * i] = (uint8_t)c;
      im.data[2 * i + 1] = (uint8_t)(c >> 8);
   }
   return im;
}

static inline struct vp_case *
vp_add(struct vp_case *list, int *count, const char *name, struct vm_image in, struct vm_image out)
{
   struct vp_case *c = &list[(*count)++];
   const struct vm_rect all = { 0, 0, out.w, out.h }, src = { 0, 0, in.w, in.h };

   memset(c, 0, sizeof *c);
   snprintf(c->name, sizeof c->name, "%s", name);
   c->out = out;
   c->target = all;
   c->n = 1;
   c->s[0].img = in;
   c->s[0].src = src;
   c->s[0].dst = all;
   c->s[0].field = -1;
   c->s[0].alpha = -1;
   return c;
}

static inline struct vm_rect
vp_rect(int l, int t, int r, int b)
{
   struct vm_rect x = { l, t, r, b };
   return x;
}

static inline const char *
vp_name(const struct vm_image *m)
{
   static const char *const names[3][3][2] = {
      { { "RGB studio", "RGB" }, { "RGB studio", "RGB" }, { "RGB studio", "RGB" } },
      { { "NV12 601", "NV12 601 full" }, { "NV12 709", "NV12 709 full" }, { "NV12 2020", "NV12 2020 full" } },
      { { "P010 601", "P010 601 full" }, { "P010 709", "P010 709 full" }, { "P010 2020", "P010 2020 full" } },
   };
   return names[m->format][m->matrix][m->full];
}

/* Every case, how many. bt2020: with the cases of that matrix. */
static inline int
vp_make_cases(struct vp_case *list, int bt2020)
{
   int n = 0;
   unsigned seed = 1;
   struct vp_case *c;
   const int W = 48, H = 32;
#define IN(f, m, r, w, h) vp_picture(f, m, r, w, h, vp_seed(&seed))

   /* colours, no scaling */
   for (int f = VM_NV12; f <= VM_P010; f++)
      for (int m = VM_601; m <= (bt2020 ? VM_2020 : VM_709); m++)
         for (int r = 0; r < 2; r++) {
            struct vm_image yuv = IN((enum vm_format)f, (enum vm_matrix)m, r, W, H);
            struct vm_image rgb = IN(VM_BGRA, VM_709, 1, W, H);
            c = vp_add(list, &n, "", yuv, rgb);
            snprintf(c->name, sizeof c->name, "%s to %s", vp_name(&yuv), vp_name(&rgb));
            c = vp_add(list, &n, "", rgb, yuv);
            snprintf(c->name, sizeof c->name, "%s to %s", vp_name(&rgb), vp_name(&yuv));
         }
   vp_add(list, &n, "NV12 709 to RGB studio", IN(VM_NV12, VM_709, 0, W, H), IN(VM_BGRA, VM_709, 0, W, H));
   vp_add(list, &n, "RGB studio to RGB", IN(VM_BGRA, VM_709, 0, W, H), IN(VM_BGRA, VM_709, 1, W, H));
   vp_add(list, &n, "NV12 709 to NV12 709", IN(VM_NV12, VM_709, 0, W, H), IN(VM_NV12, VM_709, 0, W, H));
   vp_add(list, &n, "P010 709 to P010 709", IN(VM_P010, VM_709, 0, W, H), IN(VM_P010, VM_709, 0, W, H));
   if (bt2020)
      vp_add(list, &n, "P010 2020 to P010 2020", IN(VM_P010, VM_2020, 0, W, H), IN(VM_P010, VM_2020, 0, W, H));
   vp_add(list, &n, "NV12 601 to NV12 709", IN(VM_NV12, VM_601, 0, W, H), IN(VM_NV12, VM_709, 0, W, H));
   vp_add(list, &n, "NV12 709 full to NV12 709", IN(VM_NV12, VM_709, 1, W, H), IN(VM_NV12, VM_709, 0, W, H));
   vp_add(list, &n, "NV12 709 to P010 709", IN(VM_NV12, VM_709, 0, W, H), IN(VM_P010, VM_709, 0, W, H));
   vp_add(list, &n, "P010 709 to NV12 709", IN(VM_P010, VM_709, 0, W, H), IN(VM_NV12, VM_709, 0, W, H));

   /* scaling; every source rectangle has other random codes around it */
   c = vp_add(list, &n, "NV12 to RGB, 2.3x up", IN(VM_NV12, VM_709, 0, W, H), IN(VM_BGRA, VM_709, 1, 110, 74));
   c = vp_add(list, &n, "NV12 to RGB, part of it, up", IN(VM_NV12, VM_709, 0, W, H), IN(VM_BGRA, VM_709, 1, 96, 64));
   c->s[0].src = vp_rect(6, 4, 38, 26);
   c = vp_add(list, &n, "NV12 to RGB, 0.6x", IN(VM_NV12, VM_709, 0, W, H), IN(VM_BGRA, VM_709, 1, 29, 19));
   c = vp_add(list, &n, "NV12 to NV12, up, part of it", IN(VM_NV12, VM_709, 0, W, H), IN(VM_NV12, VM_709, 0, 90, 58));
   c->s[0].src = vp_rect(2, 2, 46, 28);
   c = vp_add(list, &n, "P010 to P010, 0.7x", IN(VM_P010, VM_709, 0, W, H), IN(VM_P010, VM_709, 0, 34, 22));
   c = vp_add(list, &n, "RGB to RGB, up, part of it", IN(VM_BGRA, VM_709, 1, W, H), IN(VM_BGRA, VM_709, 1, 77, 58));
   c->s[0].src = vp_rect(5, 3, 40, 29);
   c = vp_add(list, &n, "RGB to NV12, up", IN(VM_BGRA, VM_709, 1, W, H), IN(VM_NV12, VM_709, 0, 78, 50));

   /* quarter turns */
   for (int q = 1; q < 4; q++) {
      const int w = q & 1 ? H : W, h = q & 1 ? W : H;
      c = vp_add(list, &n, "", IN(VM_NV12, VM_709, 0, W, H), IN(VM_BGRA, VM_709, 1, w, h));
      snprintf(c->name, sizeof c->name, "NV12 to RGB, %d degrees", q * 90);
      c->s[0].rotation = q;
      c = vp_add(list, &n, "", IN(VM_NV12, VM_709, 0, W, H), IN(VM_NV12, VM_709, 0, w * 3 / 2, h * 3 / 2));
      snprintf(c->name, sizeof c->name, "NV12 to NV12, %d degrees, part of it, up", q * 90);
      c->s[0].rotation = q;
      c->s[0].src = vp_rect(4, 2, 40, 30);
      c = vp_add(list, &n, "", IN(VM_BGRA, VM_709, 1, W, H), IN(VM_NV12, VM_709, 0, w, h));
      snprintf(c->name, sizeof c->name, "RGB to NV12, %d degrees", q * 90);
      c->s[0].rotation = q;
   }

   /* one field of an interlaced frame */
   for (int p = 0; p < 2; p++) {
      c = vp_add(list, &n, p ? "bottom field, NV12 to RGB" : "top field, NV12 to RGB",
                 IN(VM_NV12, VM_709, 0, W, H), IN(VM_BGRA, VM_709, 1, W, H));
      c->s[0].field = p;
      c = vp_add(list, &n, p ? "bottom field, NV12 to NV12" : "top field, NV12 to NV12",
                 IN(VM_NV12, VM_709, 0, W, H), IN(VM_NV12, VM_709, 0, W, H));
      c->s[0].field = p;
      c = vp_add(list, &n, p ? "bottom field, part of it, up" : "top field, part of it, up",
                 IN(VM_NV12, VM_709, 0, W, H), IN(VM_BGRA, VM_709, 1, 70, 60));
      c->s[0].field = p;
      c->s[0].src = vp_rect(2, 6, 44, 30);
   }

   /* rectangles and the background */
   for (int f = VM_BGRA; f <= VM_P010; f++) {
      struct vm_image in = IN(VM_NV12, VM_709, 0, W, H), out = IN((enum vm_format)f, VM_709, f == VM_BGRA, 96, 64);
      c = vp_add(list, &n, "", in, out);
      snprintf(c->name, sizeof c->name, "target, bars and picture on %s", vp_name(&out));
      c->target = vp_rect(9, 5, 90, 59);
      c->s[0].dst = vp_rect(17, 11, 81, 47);
      c->background[0] = 0.2;
      c->background[1] = 0.4;
      c->background[2] = 0.8;
      c = vp_add(list, &n, "", in, out);
      snprintf(c->name, sizeof c->name, "a picture larger than %s", vp_name(&out));
      c->s[0].dst = vp_rect(-20, -13, 120, 77);
      c = vp_add(list, &n, "", in, out);
      snprintf(c->name, sizeof c->name, "background alone on %s", vp_name(&out));
      c->n = 0;
      c->background[0] = 0.9;
      c->background[1] = 0.3;
      c->background[2] = 0.1;
   }

   /* streams over each other */
   for (int f = VM_BGRA; f <= VM_NV12; f++) {
      struct vm_image out = IN((enum vm_format)f, VM_709, f == VM_BGRA, W, H);
      const struct vm_stream none = { { VM_BGRA, VM_709, 1, 0, 0, NULL }, { 0, 0, 0, 0 }, { 0, 0, 0, 0 }, 0, -1, -1 };
      c = vp_add(list, &n, "", IN(VM_NV12, VM_709, 0, W, H), out);
      snprintf(c->name, sizeof c->name, "NV12, RGB by its alpha, NV12 at a half, on %s", vp_name(&out));
      c->n = 3;
      c->slack = 1.0;
      c->s[1] = none;
      c->s[1].img = IN(VM_BGRA, VM_709, 1, 20, 14);
      c->s[1].src = vp_rect(0, 0, 20, 14);
      c->s[1].dst = vp_rect(4, 6, 24, 20);
      c->s[1].alpha = 1;
      c->s[2] = none;
      c->s[2].img = IN(VM_NV12, VM_601, 0, 24, 16);
      c->s[2].src = vp_rect(0, 0, 24, 16);
      c->s[2].dst = vp_rect(12, 10, 44, 30);
      c->s[2].alpha = 0.5;
      c = vp_add(list, &n, "", IN(VM_BGRA, VM_709, 1, W, H), out);
      snprintf(c->name, sizeof c->name, "RGB at 0.7 over the background, on %s", vp_name(&out));
      c->slack = 0.5;
      c->s[0].alpha = 0.7;
      c->background[1] = 0.5;
   }
#undef IN
   return n;
}

/*
 * How far from the exact value a Mali may be, in codes of the output beyond
 * the rounding. Where every source sample is read at its centre or by a
 * texel fetch only the arithmetic is left: a quarter of a code, half of one
 * at 10 bits. Where a picture is scaled the sampler's weights count, which
 * have 8 fraction bits: up to 1/512 of a step between two neighbours, across
 * and down. Random pictures step by up to 219 of 255 codes, so 0.86 of a code of
 * luma, 1.0 of R'G'B'; four times that at 10 bits. A copy into the same
 * space is exact.
 */
static inline double
vp_mali_bound(const struct vp_case *c)
{
   const int ten = c->out.format == VM_P010;
   int scaled = 0, same = c->n == 1;

   for (int i = 0; i < c->n; i++) {
      const struct vm_stream *s = &c->s[i];
      const int w = s->src.r - s->src.l, h = s->src.b - s->src.t;
      scaled |= (s->rotation & 1 ? h : w) != s->dst.r - s->dst.l || (s->rotation & 1 ? w : h) != s->dst.b - s->dst.t;
      same &= s->img.format == c->out.format && s->img.matrix == c->out.matrix && s->img.full == c->out.full &&
              s->rotation == 0 && s->field < 0 && s->alpha < 0;
   }
   if (scaled)
      return ten ? 4.5 : 1.25;
   return same ? 0.0 : ten ? 0.5 : 0.25;
}

/* The output, packed as the case's picture, against the model: how many
 * samples are further from the exact value than bound codes (and half a
 * code, the rounding), or changed outside the target; a bound below 0 is
 * vp_mali_bound's. Prints a line. */
static inline int
vp_compare(const struct vp_case *c, const uint8_t *got, double bound)
{
   struct vm_image g = c->out;
   const struct vm_image *o = &c->out;
   const size_t luma = (size_t)o->w * o->h;
   const double limit = 0.5 + (bound < 0 ? vp_mali_bound(c) : bound) + c->slack;
   int bad = 0, low = 0;
   double worst = 0;
   char first[120] = "";

   g.data = (uint8_t *)got;
   for (int plane = 0; plane < (o->format == VM_BGRA ? 1 : 2); plane++)
      for (int y = 0; y < o->h >> plane; y++)
         for (int x = 0; x < o->w >> plane; x++) {
            double want[3];
            int inside;
            vm_expect(o, c->s, c->n, c->target, c->background, plane, x, y, want, &inside);
            for (int k = plane; k < (o->format == VM_BGRA || plane ? 3 : 1); k++) {
               size_t i = o->format == VM_BGRA ? ((size_t)y * o->w + x) * 4 + (2 - k)
                        : plane ? luma + (size_t)y * o->w + 2 * x + (k - 1) : (size_t)y * o->w + x;
               double v = vm_code(&g, i), w = inside ? want[k] : vm_code(o, i), d = fabs(v - w);
               if (o->format == VM_P010 && inside && c->slack == 0 && (got[2 * i] & 63))
                  low++;
               if (d > worst)
                  worst = d;
               if (d > (inside ? limit : 0) && !bad++)
                  snprintf(first, sizeof first, "; first at %d,%d %s: got %g, want %.3f%s", x, y,
                           plane ? (k == 1 ? "Cb" : "Cr") : o->format == VM_BGRA ? (k == 0 ? "R" : k == 1 ? "G" : "B")
                                 : "Y", v, w, inside ? "" : " (outside the target)");
            }
         }
   if (low) {
      bad += low;
      snprintf(first, sizeof first, "; %d samples with the low six bits not 0", low);
   }
   printf("  %s %-58s worst %.3f of %.2f codes%s\n", bad ? "FAIL" : "ok  ", c->name, worst, limit, first);
   return bad;
}

#endif /* VPCASES_H */
