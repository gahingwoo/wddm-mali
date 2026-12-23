/*
 * vp-host - video/vpcolor.h on the host: every conversion between NV12,
 * P010 and RGB, BT.601, BT.709 and BT.2020, studio and full range.
 *
 *   1. The studio-range matrices against the numbers everyone prints
 *      (BT.601 and BT.709 to 8-bit R'G'B', BT.2020 at 10 bits).
 *   2. A grid of codes in float, as the shader computes it, against
 *      vpmodel.h in double: at most 0.51 of a code of the output from the
 *      exact value once rounded, so never the wrong one of two codes but
 *      at a tie.
 *   3. Black, white and grey are exact; the same space on both sides
 *      changes nothing.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include <stdio.h>

#include "../../tools/windows/vdectest/vpmodel.h"
#include "../../video/vpcolor.h"

static int failures;

static void
check(int ok, const char *what, double got, double want)
{
   if (!ok) {
      printf("FAIL %s: got %.6f, want %.6f\n", what, got, want);
      failures++;
   }
}

static void
published(void)
{
   /* R, G, B rows of Y, Cb, Cr with 8-bit codes / 255 on both sides */
   static const struct { enum vc_matrix m; double k[5]; } t[] = {
      { VC_BT601, { 1.164384, 1.596027, -0.391762, -0.812968, 2.017232 } },
      { VC_BT709, { 1.164384, 1.792741, -0.213249, -0.532909, 2.112402 } },
      { VC_BT2020, { 1.164384, 1.678674, -0.187326, -0.650424, 2.141772 } },
   };
   for (unsigned i = 0; i < 3; i++) {
      struct vc_space in = { 1, t[i].m, 0, 0 }, out = { 0, VC_BT709, 1, 0 };
      float m[3][4];
      vc_convert(&in, &out, m);
      const double got[5] = { m[0][0], m[0][2], m[1][1], m[1][2], m[2][1] };
      for (int j = 0; j < 5; j++)
         check(fabs(got[j] - t[i].k[j]) < 2e-6, "published coefficient", got[j], t[i].k[j]);
      check(fabs(m[0][1]) < 1e-7 && fabs(m[2][2]) < 1e-7, "zero coefficient", m[0][1], 0);
   }
}

static const char *const format_names[] = { "RGB", "NV12", "P010" };
static const char *const matrix_names[] = { "601", "709", "2020" };

static double
grid(const struct vm_image *in, const struct vm_image *out, int identity)
{
   struct vc_space a = { in->format != VM_BGRA, (enum vc_matrix)in->matrix, in->full, in->format == VM_P010 };
   struct vc_space b = { out->format != VM_BGRA, (enum vc_matrix)out->matrix, out->full, out->format == VM_P010 };
   const int top = a.ten_bit ? 1023 : 255, otop = b.ten_bit ? 1023 : 255, step = a.ten_bit ? 93 : 17;
   const float to = a.ten_bit ? 64.0f / 65535.0f : 1.0f / 255.0f, from = b.ten_bit ? 65535.0f / 64.0f : 255.0f;
   float m[3][4];
   double worst = 0;

   vc_convert(&a, &b, m);
   for (int x = 0; x <= top; x += step)
      for (int y = 0; y <= top; y += step)
         for (int z = 0; z <= top; z += step) {
            const double c[3] = { x, y, z };
            double rgb[3], want[3];
            vm_decode(in, c, rgb);
            vm_encode(out, rgb, want);
            for (int r = 0; r < 3; r++) {
               float v = m[r][0] * (x * to) + m[r][1] * (y * to) + m[r][2] * (z * to) + m[r][3];
               double got = floor(v * from + 0.5f), w = want[r];
               got = got < 0 ? 0 : got > otop ? otop : got;
               w = w < 0 ? 0 : w > otop ? otop : w;
               if (identity)
                  check(got == c[r], "identity", got, c[r]);
               worst = fmax(worst, fabs(got - w));
            }
         }
   return worst;
}

int
main(void)
{
   published();
   for (int f = 0; f < 3; f++)
      for (int m = 0; m < 3; m++)
         for (int r = 0; r < 2; r++)
            for (int g = 0; g < 3; g++)
               for (int n = 0; n < 3; n++)
                  for (int q = 0; q < 2; q++) {
                     struct vm_image in = { (enum vm_format)f, (enum vm_matrix)m, r, 0, 0, NULL };
                     struct vm_image out = { (enum vm_format)g, (enum vm_matrix)n, q, 0, 0, NULL };
                     if ((f == VM_BGRA && m) || (g == VM_BGRA && n))
                        continue;
                     double e = grid(&in, &out, f == g && m == n && r == q);
                     char what[96];
                     snprintf(what, sizeof what, "%s %s %s to %s %s %s, codes from exact", format_names[f],
                              matrix_names[m], r ? "full" : "studio", format_names[g], matrix_names[n],
                              q ? "full" : "studio");
                     check(e <= 0.51, what, e, 0.5);
                  }
   /* black, white, grey */
   for (int m = 0; m < 3; m++)
      for (int f = VM_NV12; f <= VM_P010; f++) {
         struct vm_image in = { (enum vm_format)f, (enum vm_matrix)m, 0, 0, 0, NULL };
         struct vc_space a = { 1, (enum vc_matrix)m, 0, f == VM_P010 }, b = { 0, VC_BT709, 1, 0 };
         const int s = f == VM_P010 ? 4 : 1;
         const float to = f == VM_P010 ? 64.0f / 65535.0f : 1.0f / 255.0f;
         float k[3][4];
         vc_convert(&a, &b, k);
         for (int c = 0; c < 2; c++) {
            const int y = c ? 235 * s : 16 * s;
            const double codes[3] = { y, 128 * s, 128 * s };
            double rgb[3];
            vm_decode(&in, codes, rgb);
            for (int r = 0; r < 3; r++) {
               float v = k[r][0] * (y * to) + (k[r][1] + k[r][2]) * (128 * s * to) + k[r][3];
               check(fabsf(v - c) < 1e-5f, c ? "white" : "black", v, c);
               check(fabs(rgb[r] - c) < 1e-9, "the model's own", rgb[r], c);
            }
         }
      }
   printf("video processor colours: %s (%d failed)\n", failures ? "FAIL" : "PASS", failures);
   return failures ? 1 : 0;
}
