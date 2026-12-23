/*
 * vpcolor.h --
 *    The colour matrices of the video processor (VideoProcessor.cpp,
 *    VideoBlit.cpp): plain C with no Mesa and no Windows in it, so that
 *    tests/vp-host of wddm-mali checks them on any machine.
 *
 * Y'CbCr as ITU-T H.273 defines it for the matrix coefficients of BT.601,
 * BT.709 and BT.2020 (non-constant luminance), in studio range (luma 16 to
 * 235, chroma 16 to 240, times 4 at 10 bits) or full range (0 to 255 or
 * 1023, chroma centred on 128 or 512).
 *
 * A sample is what a shader reads from a UNORM texture: code / 255 at 8
 * bits. P010 keeps its 10 bits at the top of 16, so its sample is
 * code * 64 / 65535, which is not code / 1023 nor (code / 4) / 255.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#ifndef VPCOLOR_H
#define VPCOLOR_H

enum vc_matrix { VC_BT601, VC_BT709, VC_BT2020 };

struct vc_space {
   int ycbcr;               /* 0: R'G'B' */
   enum vc_matrix matrix;   /* of Y'CbCr */
   int full;                /* else studio range */
   int ten_bit;             /* the texture is P010; else 8 bits a sample */
};

/* Codes per unit of a sample. */
static inline double
vc_codes(const struct vc_space *s)
{
   return s->ten_bit ? 65535.0 / 64.0 : 255.0;
}

/* Channel i of the samples: value = (code - *mid) / *span, 0 to 1 for luma
 * and R'G'B', -0.5 to 0.5 for chroma. */
static inline void
vc_range(const struct vc_space *s, int i, double *mid, double *span)
{
   const double unit = s->ten_bit ? 4.0 : 1.0;
   const int chroma = s->ycbcr && i > 0;

   *mid = chroma ? 128.0 * unit : s->full ? 0.0 : 16.0 * unit;
   *span = s->full ? (s->ten_bit ? 1023.0 : 255.0) : (chroma ? 224.0 : 219.0) * unit;
}

static inline void
vc_weights(enum vc_matrix m, double *kr, double *kb)
{
   *kr = m == VC_BT601 ? 0.299 : m == VC_BT709 ? 0.2126 : 0.2627;
   *kb = m == VC_BT601 ? 0.114 : m == VC_BT709 ? 0.0722 : 0.0593;
}

/* m = a * b, both affine 3x4. */
static inline void
vc_mul(double m[3][4], double a[3][4], double b[3][4])
{
   for (int r = 0; r < 3; r++)
      for (int c = 0; c < 4; c++) {
         m[r][c] = c == 3 ? a[r][3] : 0.0;
         for (int k = 0; k < 3; k++)
            m[r][c] += a[r][k] * b[k][c];
      }
}

/* Samples of s to R'G'B', 0 black and 1 white. */
static inline void
vc_to_rgb(const struct vc_space *s, double m[3][4])
{
   double norm[3][4] = { { 0 } }, conv[3][4] = { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 } };

   for (int i = 0; i < 3; i++) {
      double mid, span;
      vc_range(s, i, &mid, &span);
      norm[i][i] = vc_codes(s) / span;
      norm[i][3] = -mid / span;
   }
   if (s->ycbcr) {
      double kr, kb, kg;
      vc_weights(s->matrix, &kr, &kb);
      kg = 1.0 - kr - kb;
      for (int i = 0; i < 3; i++)
         conv[i][0] = 1.0;
      conv[0][1] = 0.0;
      conv[0][2] = 2.0 * (1.0 - kr);
      conv[1][1] = -2.0 * kb * (1.0 - kb) / kg;
      conv[1][2] = -2.0 * kr * (1.0 - kr) / kg;
      conv[2][1] = 2.0 * (1.0 - kb);
      conv[2][2] = 0.0;
   }
   vc_mul(m, conv, norm);
}

/* R'G'B' to samples of s. */
static inline void
vc_from_rgb(const struct vc_space *s, double m[3][4])
{
   double denorm[3][4] = { { 0 } }, conv[3][4] = { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 } };

   for (int i = 0; i < 3; i++) {
      double mid, span;
      vc_range(s, i, &mid, &span);
      denorm[i][i] = span / vc_codes(s);
      denorm[i][3] = mid / vc_codes(s);
   }
   if (s->ycbcr) {
      double kr, kb, k[3];
      vc_weights(s->matrix, &kr, &kb);
      k[0] = kr;
      k[1] = 1.0 - kr - kb;
      k[2] = kb;
      for (int c = 0; c < 3; c++) {
         conv[0][c] = k[c];
         conv[1][c] = ((c == 2) - k[c]) / (2.0 * (1.0 - kb));
         conv[2][c] = ((c == 0) - k[c]) / (2.0 * (1.0 - kr));
      }
   }
   vc_mul(m, denorm, conv);
}

/* Samples of in to samples of out. The same space on both sides is the
 * identity exactly: nothing is lost where nothing is converted. */
static inline void
vc_convert(const struct vc_space *in, const struct vc_space *out, float m[3][4])
{
   double a[3][4], b[3][4], c[3][4];

   if (in->ycbcr == out->ycbcr && (!in->ycbcr || in->matrix == out->matrix) && !in->full == !out->full &&
       !in->ten_bit == !out->ten_bit) {
      for (int r = 0; r < 3; r++)
         for (int k = 0; k < 4; k++)
            m[r][k] = r == k ? 1.0f : 0.0f;
      return;
   }
   vc_to_rgb(in, a);
   vc_from_rgb(out, b);
   vc_mul(c, b, a);
   for (int r = 0; r < 3; r++)
      for (int k = 0; k < 4; k++)
         m[r][k] = (float)c[r][k];
}

#endif /* VPCOLOR_H */
