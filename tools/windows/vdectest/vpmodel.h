/*
 * vpmodel.h - what a VideoProcessorBlt has to give, computed pixel by pixel
 * in double precision from the definitions, for vpnew.cpp (vdectest --vpnew)
 * and tests/vp-host. It shares no code with the driver.
 *
 *   levels     ITU-T H.273 equations for studio and full range, in whole
 *              codes (8 bits, or the upper 10 of P010's 16)
 *   matrix     Kr, Kb of BT.601, BT.709, BT.2020, H.273 equations 38 to 40
 *   sampling   the output pixel's centre taken back to the source, bilinear
 *              between texel centres, nothing from outside the source
 *              rectangle
 *   chroma     4:2:0 with the samples on the even luma columns and between
 *              the two luma rows (location type 0); RGB is averaged 1 2 1
 *              across and 1 1 down to make it
 *   bob        one field's lines, at their places in the frame
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#ifndef VPMODEL_H
#define VPMODEL_H

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum vm_format { VM_BGRA, VM_NV12, VM_P010 };
enum vm_matrix { VM_601, VM_709, VM_2020 };

struct vm_image {
   enum vm_format format;
   enum vm_matrix matrix;   /* NV12, P010 */
   int full;                /* range */
   int w, h;
   uint8_t *data;           /* tightly packed as D3D11 lays it out */
};

struct vm_rect { int l, t, r, b; };

struct vm_stream {
   struct vm_image img;
   struct vm_rect src, dst;
   int rotation;            /* quarter turns clockwise */
   int field;               /* -1 the frame, 0 the top, 1 the bottom field */
   double alpha;            /* below 0: not blended */
};

static inline size_t
vm_size(enum vm_format f, int w, int h)
{
   return (size_t)w * h * (f == VM_BGRA ? 8 : f == VM_NV12 ? 3 : 6) / 2;
}

static inline double
vm_code(const struct vm_image *m, size_t i)
{
   if (m->format == VM_P010)
      return (m->data[2 * i] | m->data[2 * i + 1] << 8) >> 6;
   return m->data[i];
}

static inline int
vm_clampi(int v, int lo, int hi)
{
   return v < lo ? lo : v > hi ? hi : v;
}

/* Between the texels of one channel at (x, y), the texel centres at whole
 * numbers; step and first pick the rows of a field. */
static inline double
vm_bilinear(const struct vm_image *m, size_t base, int stride, int pitch, double x, double y, int x0, int x1,
            int y0, int y1, int field)
{
   double lines = field < 0 ? y : (y - field) / 2;
   int col = (int)floor(x), line = (int)floor(lines);
   double ax = x - col, ay = lines - line, v[2];

   if (field >= 0) {
      y0 = (y0 - field + 1) / 2;
      y1 = (y1 - field) / 2;
   }
   for (int i = 0; i < 2; i++) {
      int row = vm_clampi(line + i, y0, y1);
      size_t r;
      if (field >= 0)
         row = row * 2 + field;
      r = base + (size_t)row * pitch;
      v[i] = vm_code(m, r + (size_t)vm_clampi(col, x0, x1) * stride) * (1 - ax) +
             vm_code(m, r + (size_t)vm_clampi(col + 1, x0, x1) * stride) * ax;
   }
   return v[0] * (1 - ay) + v[1] * ay;
}

static inline void
vm_kr_kb(enum vm_matrix m, double *kr, double *kb)
{
   static const double k[3][2] = { { 0.299, 0.114 }, { 0.2126, 0.0722 }, { 0.2627, 0.0593 } };
   *kr = k[m][0];
   *kb = k[m][1];
}

/* Codes to R'G'B' 0 to 1, not clipped. */
static inline void
vm_decode(const struct vm_image *m, const double c[3], double rgb[3])
{
   double s = m->format == VM_P010 ? 4 : 1, top = m->format == VM_P010 ? 1023 : 255;

   if (m->format == VM_BGRA) {
      for (int i = 0; i < 3; i++)
         rgb[i] = m->full ? c[i] / 255 : (c[i] - 16) / 219;
      return;
   }
   double y = m->full ? c[0] / top : (c[0] / s - 16) / 219;
   double pb = m->full ? (c[1] - 128 * s) / top : (c[1] / s - 128) / 224;
   double pr = m->full ? (c[2] - 128 * s) / top : (c[2] / s - 128) / 224;
   double kr, kb;
   vm_kr_kb(m->matrix, &kr, &kb);
   rgb[0] = y + 2 * (1 - kr) * pr;
   rgb[2] = y + 2 * (1 - kb) * pb;
   rgb[1] = (y - kr * rgb[0] - kb * rgb[2]) / (1 - kr - kb);
}

/* R'G'B' to codes, not rounded. */
static inline void
vm_encode(const struct vm_image *m, const double rgb[3], double c[3])
{
   double s = m->format == VM_P010 ? 4 : 1, top = m->format == VM_P010 ? 1023 : 255;

   if (m->format == VM_BGRA) {
      for (int i = 0; i < 3; i++)
         c[i] = m->full ? rgb[i] * 255 : rgb[i] * 219 + 16;
      return;
   }
   double kr, kb;
   vm_kr_kb(m->matrix, &kr, &kb);
   double y = kr * rgb[0] + (1 - kr - kb) * rgb[1] + kb * rgb[2];
   double pb = (rgb[2] - y) / (2 * (1 - kb)), pr = (rgb[0] - y) / (2 * (1 - kr));
   c[0] = m->full ? y * top : (219 * y + 16) * s;
   c[1] = m->full ? pb * top + 128 * s : (224 * pb + 128) * s;
   c[2] = m->full ? pr * top + 128 * s : (224 * pr + 128) * s;
}

/* The stream's R'G'B' and alpha at the output point (x, y) in pixels, edges
 * at whole numbers. */
static inline void
vm_sample(const struct vm_stream *s, double x, double y, double rgb[3], double *alpha)
{
   const struct vm_image *m = &s->img;
   double u = (x - s->dst.l) / (s->dst.r - s->dst.l), v = (y - s->dst.t) / (s->dst.b - s->dst.t);
   double su = u, sv = v, c[3];

   if (s->rotation == 1) { su = v; sv = 1 - u; }
   if (s->rotation == 2) { su = 1 - u; sv = 1 - v; }
   if (s->rotation == 3) { su = 1 - v; sv = u; }
   double sx = s->src.l + su * (s->src.r - s->src.l), sy = s->src.t + sv * (s->src.b - s->src.t);
   *alpha = 1;
   if (m->format == VM_BGRA) {
      for (int i = 0; i < 4; i++) {
         double t = vm_bilinear(m, i == 3 ? 3 : 2 - i, 4, m->w * 4, sx - 0.5, sy - 0.5, s->src.l,
                                s->src.r - 1, s->src.t, s->src.b - 1, -1);
         if (i == 3)
            *alpha = t / 255;
         else
            c[i] = t;
      }
   } else {
      size_t uv = (size_t)m->w * m->h;
      c[0] = vm_bilinear(m, 0, 1, m->w, sx - 0.5, sy - 0.5, s->src.l, s->src.r - 1, s->src.t, s->src.b - 1,
                         s->field);
      for (int i = 0; i < 2; i++)
         c[1 + i] = vm_bilinear(m, uv + i, 2, m->w, (sx - 0.5) / 2, (sy - 1) / 2, s->src.l / 2,
                                (s->src.r + 1) / 2 - 1, s->src.t / 2, (s->src.b + 1) / 2 - 1, s->field);
   }
   vm_decode(m, c, rgb);
}

/* The output's codes at a pixel (chroma 0) or a chroma sample (chroma 1):
 * B G R as R G B in want[0..2], Y in want[0], or Cb and Cr in want[1..2].
 * Outside the target: *inside 0 and nothing else. */
static inline void
vm_expect(const struct vm_image *out, const struct vm_stream *s, int n, struct vm_rect target,
          const double background[3], int chroma, int px, int py, double want[3], int *inside)
{
   int x0 = chroma ? 2 * px : px, y0 = chroma ? 2 * py : py, k = chroma ? 2 : 1;
   double x = chroma ? 2 * px + 0.5 : px + 0.5, y = chroma ? 2 * py + 1 : py + 0.5;
   int top = out->format == VM_P010 ? 1023 : 255;

   *inside = x0 + k > target.l && x0 < target.r && y0 + k > target.t && y0 < target.b;
   if (!*inside)
      return;
   vm_encode(out, background, want);
   for (int i = 0; i < n; i++) {
      double rgb[3], c[3], a;
      const struct vm_rect *d = &s[i].dst;
      if (x0 + k <= d->l || x0 >= d->r || y0 + k <= d->t || y0 >= d->b)
         continue;
      if (chroma && s[i].img.format == VM_BGRA) {
         double l[3], r[3], al, ar;
         vm_sample(&s[i], x - 0.5, y, l, &al);
         vm_sample(&s[i], x + 0.5, y, r, &ar);
         for (int j = 0; j < 3; j++)
            rgb[j] = (l[j] + r[j]) / 2;
         a = (al + ar) / 2;
      } else {
         vm_sample(&s[i], x, y, rgb, &a);
      }
      vm_encode(out, rgb, c);
      if (s[i].alpha < 0)
         a = 1;
      else
         a *= s[i].alpha;
      for (int j = 0; j < 3; j++) {
         c[j] = c[j] < 0 ? 0 : c[j] > top ? top : c[j];
         want[j] = want[j] * (1 - a) + c[j] * a;
      }
   }
}

#endif /* VPMODEL_H */
