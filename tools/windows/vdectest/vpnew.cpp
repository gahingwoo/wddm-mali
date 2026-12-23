/*
 * vpnew - the video processor with UmdVideoProcessor 1 (vdectest --vpnew):
 *
 *   1. What programs ask first: the format answers, the caps, the rate
 *      conversion caps; the textures they make for the output.
 *   2. The cases of vpcases.h through ID3D11VideoContext, every sample of
 *      the output against vpmodel.h; every second one from slice 1 of a
 *      texture array, as a decoder's pictures are.
 *   3. The colour spaces as the DXGI enumeration names them
 *      (VideoProcessorSetStreamColorSpace1), which Chromium and mpv use;
 *      BT.2020 in P010 and studio range, which only they can name.
 *   4. An NV12 output read through its R8 and R8G8 views, as Chromium reads
 *      the pictures it copies.
 *
 * --vpbench: blits a second, alone and with a copy into the input before
 * each, as a player's next picture.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include <windows.h>
#include <d3d11_1.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vpcases.h"
#include "vpnew.h"
#include "vptest.h"

struct Run {
   ID3D11Device *dev;
   ID3D11DeviceContext *ctx;
   ID3D11VideoDevice *vdev;
   ID3D11VideoContext *vctx;
   ID3D11VideoContext1 *vctx1;
   int failed, skipped;
};

template <class T> static void
drop(T *&p)
{
   if (p)
      p->Release();
   p = NULL;
}

static void
expect(Run *r, bool ok, const char *what)
{
   printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
   if (!ok)
      r->failed++;
}

static DXGI_FORMAT
dxgi(enum vm_format f)
{
   return f == VM_BGRA ? DXGI_FORMAT_B8G8R8A8_UNORM : f == VM_NV12 ? DXGI_FORMAT_NV12 : DXGI_FORMAT_P010;
}

static ID3D11Texture2D *
texture(Run *r, DXGI_FORMAT f, UINT w, UINT h, UINT slices, UINT bind, bool staging)
{
   D3D11_TEXTURE2D_DESC d = {};
   ID3D11Texture2D *t = NULL;

   d.Width = w;
   d.Height = h;
   d.MipLevels = 1;
   d.ArraySize = slices;
   d.Format = f;
   d.SampleDesc.Count = 1;
   d.Usage = staging ? D3D11_USAGE_STAGING : D3D11_USAGE_DEFAULT;
   d.CPUAccessFlags = staging ? D3D11_CPU_ACCESS_READ : 0;
   d.BindFlags = bind;
   HRESULT hr = r->dev->CreateTexture2D(&d, NULL, &t);
   if (FAILED(hr))
      printf("  CreateTexture2D %ux%u format %u bind 0x%x: 0x%08lx\n", w, h, (unsigned)f, bind,
             (unsigned long)hr);
   return t;
}

static UINT
row_bytes(const struct vm_image *m)
{
   return (UINT)(m->w * (m->format == VM_BGRA ? 4 : m->format == VM_NV12 ? 1 : 2));
}

static uint8_t *
read_back(Run *r, ID3D11Texture2D *t, const struct vm_image *m)
{
   ID3D11Texture2D *s = texture(r, dxgi(m->format), m->w, m->h, 1, 0, true);
   D3D11_MAPPED_SUBRESOURCE map;
   uint8_t *out = NULL;
   const size_t row = row_bytes(m), rows = m->format == VM_BGRA ? m->h : m->h * 3 / 2;

   if (!s)
      return NULL;
   r->ctx->CopyResource(s, t);
   if (SUCCEEDED(r->ctx->Map(s, 0, D3D11_MAP_READ, 0, &map))) {
      out = (uint8_t *)malloc(row * rows);
      for (size_t y = 0; y < rows; y++)
         memcpy(out + y * row, (uint8_t *)map.pData + y * map.RowPitch, row);
      r->ctx->Unmap(s, 0);
   }
   s->Release();
   return out;
}

static D3D11_VIDEO_PROCESSOR_COLOR_SPACE
legacy_space(const struct vm_image *m)
{
   D3D11_VIDEO_PROCESSOR_COLOR_SPACE s = {};

   s.YCbCr_Matrix = m->matrix == VM_709;
   s.RGB_Range = m->format == VM_BGRA && !m->full;
   s.Nominal_Range = m->full ? D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255
                             : D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
   return s;
}

static DXGI_COLOR_SPACE_TYPE
dxgi_space(const struct vm_image *m)
{
   if (m->format == VM_BGRA)
      return m->full ? DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 : DXGI_COLOR_SPACE_RGB_STUDIO_G22_NONE_P709;
   switch (m->matrix) {
   case VM_601:
      return m->full ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P601 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601;
   case VM_709:
      return m->full ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
   default:
      return m->full ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P2020 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P2020;
   }
}

static RECT
rect(struct vm_rect x)
{
   RECT r = { x.l, x.t, x.r, x.b };
   return r;
}

/* One case; index picks the slice and the order of the fields. With kept
 * the output is *kept, or a new texture that is left there. */
static bool
run_case(Run *r, const struct vp_case *t, int index, bool dxgi_spaces, double bound, ID3D11Texture2D **kept)
{
   D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd = {};
   ID3D11VideoProcessorEnumerator *e = NULL;
   ID3D11VideoProcessor *vp = NULL;
   ID3D11VideoProcessorOutputView *ov = NULL;
   ID3D11VideoProcessorInputView *iv[VP_CASE_STREAMS] = {};
   ID3D11Texture2D *in[VP_CASE_STREAMS] = {}, *out = NULL;
   D3D11_VIDEO_PROCESSOR_STREAM s[VP_CASE_STREAMS] = {};
   D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC od = {};
   const UINT slice = index & 1;
   uint8_t *px = NULL;
   HRESULT hr;
   bool ok = false;

   cd.InputFrameFormat = t->n && t->s[0].field >= 0 ? D3D11_VIDEO_FRAME_FORMAT_INTERLACED_TOP_FIELD_FIRST
                                                    : D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
   cd.InputFrameRate.Numerator = cd.OutputFrameRate.Numerator = 60;
   cd.InputFrameRate.Denominator = cd.OutputFrameRate.Denominator = 1;
   cd.InputWidth = t->s[0].img.w;
   cd.InputHeight = t->s[0].img.h;
   cd.OutputWidth = t->out.w;
   cd.OutputHeight = t->out.h;
   cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
   hr = r->vdev->CreateVideoProcessorEnumerator(&cd, &e);
   if (SUCCEEDED(hr))
      hr = r->vdev->CreateVideoProcessor(e, 0, &vp);
   if (FAILED(hr)) {
      printf("  %s: no video processor: 0x%08lx\n", t->name, (unsigned long)hr);
      goto done;
   }
   out = kept && *kept ? *kept : texture(r, dxgi(t->out.format), t->out.w, t->out.h, 1,
                                         D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, false);
   if (!out)
      goto done;
   r->ctx->UpdateSubresource(out, 0, NULL, t->out.data, row_bytes(&t->out), 0);
   od.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
   hr = r->vdev->CreateVideoProcessorOutputView(out, e, &od, &ov);
   if (FAILED(hr)) {
      printf("  %s: CreateVideoProcessorOutputView: 0x%08lx\n", t->name, (unsigned long)hr);
      goto done;
   }
   for (int i = 0; i < t->n; i++) {
      const struct vm_stream *m = &t->s[i];
      D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC id = {};
      const RECT src = rect(m->src), dst = rect(m->dst);

      /* The runtime takes no input that is a shader resource only: a
       * decoder's texture, or one that was drawn. */
      in[i] = texture(r, dxgi(m->img.format), m->img.w, m->img.h, slice + 1,
                      D3D11_BIND_SHADER_RESOURCE | (m->img.format == VM_BGRA || !slice ? D3D11_BIND_RENDER_TARGET
                                                                                      : D3D11_BIND_DECODER), false);
      if (!in[i])
         goto done;
      r->ctx->UpdateSubresource(in[i], slice, NULL, m->img.data, row_bytes(&m->img), 0);
      id.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
      id.Texture2D.ArraySlice = slice;
      hr = r->vdev->CreateVideoProcessorInputView(in[i], e, &id, &iv[i]);
      if (FAILED(hr)) {
         printf("  %s: CreateVideoProcessorInputView: 0x%08lx\n", t->name, (unsigned long)hr);
         goto done;
      }
      s[i].Enable = TRUE;
      s[i].pInputSurface = iv[i];
      if (m->field >= 0) {
         /* the same field, told as the first or the second of the frame */
         s[i].OutputIndex = slice ? 1 - m->field : m->field;
         r->vctx->VideoProcessorSetStreamFrameFormat(vp, i, slice
            ? D3D11_VIDEO_FRAME_FORMAT_INTERLACED_BOTTOM_FIELD_FIRST
            : D3D11_VIDEO_FRAME_FORMAT_INTERLACED_TOP_FIELD_FIRST);
      } else {
         r->vctx->VideoProcessorSetStreamFrameFormat(vp, i, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
      }
      if (dxgi_spaces) {
         r->vctx1->VideoProcessorSetStreamColorSpace1(vp, i, dxgi_space(&m->img));
      } else {
         D3D11_VIDEO_PROCESSOR_COLOR_SPACE cs = legacy_space(&m->img);
         r->vctx->VideoProcessorSetStreamColorSpace(vp, i, &cs);
      }
      r->vctx->VideoProcessorSetStreamAutoProcessingMode(vp, i, FALSE);
      r->vctx->VideoProcessorSetStreamSourceRect(vp, i, TRUE, &src);
      r->vctx->VideoProcessorSetStreamDestRect(vp, i, TRUE, &dst);
      r->vctx->VideoProcessorSetStreamRotation(vp, i, m->rotation != 0, (D3D11_VIDEO_PROCESSOR_ROTATION)m->rotation);
      if (m->alpha >= 0)
         r->vctx->VideoProcessorSetStreamAlpha(vp, i, TRUE, (float)m->alpha);
   }
   {
      const RECT target = rect(t->target);
      D3D11_VIDEO_COLOR bg = {};
      bg.RGBA.R = (float)t->background[0];
      bg.RGBA.G = (float)t->background[1];
      bg.RGBA.B = (float)t->background[2];
      bg.RGBA.A = 1.0f;
      r->vctx->VideoProcessorSetOutputTargetRect(vp, TRUE, &target);
      r->vctx->VideoProcessorSetOutputBackgroundColor(vp, FALSE, &bg);
      if (dxgi_spaces) {
         r->vctx1->VideoProcessorSetOutputColorSpace1(vp, dxgi_space(&t->out));
      } else {
         D3D11_VIDEO_PROCESSOR_COLOR_SPACE cs = legacy_space(&t->out);
         r->vctx->VideoProcessorSetOutputColorSpace(vp, &cs);
      }
   }
   hr = r->vctx->VideoProcessorBlt(vp, ov, 0, t->n, s);
   if (FAILED(hr)) {
      printf("  %s: VideoProcessorBlt: 0x%08lx\n", t->name, (unsigned long)hr);
      goto done;
   }
   px = read_back(r, out, &t->out);
   ok = px && vp_compare(t, px, bound) == 0;
done:
   free(px);
   if (kept) {
      *kept = out;
      out = NULL;
   }
   for (int i = 0; i < VP_CASE_STREAMS; i++) {
      drop(iv[i]);
      drop(in[i]);
   }
   drop(ov);
   drop(out);
   drop(vp);
   drop(e);
   return ok;
}

static void
answers(Run *r, bool *p010)
{
   static const struct { DXGI_FORMAT f; const char *name; } formats[] = {
      { DXGI_FORMAT_NV12, "NV12" }, { DXGI_FORMAT_P010, "P010" }, { DXGI_FORMAT_B8G8R8A8_UNORM, "B8G8R8A8" },
   };
   D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd = {};
   ID3D11VideoProcessorEnumerator *e = NULL;
   D3D11_VIDEO_PROCESSOR_CAPS caps = {};

   /* as Chromium asks (direct_composition_support.cc) */
   cd.InputFrameRate.Numerator = cd.OutputFrameRate.Numerator = 60;
   cd.InputFrameRate.Denominator = cd.OutputFrameRate.Denominator = 1;
   cd.InputWidth = cd.OutputWidth = 1920;
   cd.InputHeight = cd.OutputHeight = 1080;
   cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
   if (FAILED(r->vdev->CreateVideoProcessorEnumerator(&cd, &e))) {
      expect(r, false, "a video processor enumerator");
      return;
   }
   for (unsigned i = 0; i < ARRAYSIZE(formats); i++) {
      UINT dev = 0, vp = 0;
      char line[160];
      r->dev->CheckFormatSupport(formats[i].f, &dev);
      e->CheckVideoProcessorFormat(formats[i].f, &vp);
      const bool both = (dev & D3D11_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT) &&
                        (dev & D3D11_FORMAT_SUPPORT_VIDEO_PROCESSOR_OUTPUT) &&
                        vp == (D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT | D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT);
      snprintf(line, sizeof line, "%s in and out (device 0x%08x, processor 0x%x)", formats[i].name, dev, vp);
      if (formats[i].f == DXGI_FORMAT_P010) {
         *p010 = both;
         if (!both && !vp && !(dev & D3D11_FORMAT_SUPPORT_TEXTURE2D)) {
            printf("  --   P010 is not offered (UmdVideo10Bit): its cases are left out\n");
            continue;
         }
      }
      expect(r, both, line);
   }
   expect(r, SUCCEEDED(e->GetVideoProcessorCaps(&caps)), "GetVideoProcessorCaps");
   printf("       device caps 0x%x, feature caps 0x%x, filter caps 0x%x, automatic 0x%x, %u streams, %u rates\n",
          caps.DeviceCaps, caps.FeatureCaps, caps.FilterCaps, caps.AutoStreamCaps, caps.MaxInputStreams,
          caps.RateConversionCapsCount);
   expect(r, (caps.FeatureCaps & D3D11_VIDEO_PROCESSOR_FEATURE_CAPS_ROTATION) != 0, "quarter turns");
   expect(r, (caps.FeatureCaps & D3D11_VIDEO_PROCESSOR_FEATURE_CAPS_ALPHA_STREAM) != 0, "alpha of a stream");
   expect(r, caps.MaxInputStreams >= VP_CASE_STREAMS, "streams to blend");
   D3D11_VIDEO_PROCESSOR_RATE_CONVERSION_CAPS rate = {};
   expect(r, caps.RateConversionCapsCount >= 1 && SUCCEEDED(e->GetVideoProcessorRateConversionCaps(0, &rate)) &&
             (rate.ProcessorCaps & D3D11_VIDEO_PROCESSOR_PROCESSOR_CAPS_DEINTERLACE_BOB) && !rate.PastFrames &&
             !rate.FutureFrames, "rate conversion 0: bob, no other frames needed");
   drop(e);
}

static int
open_run(Run *r, ID3D11Device *dev, ID3D11DeviceContext *ctx)
{
   memset(r, 0, sizeof *r);
   r->dev = dev;
   r->ctx = ctx;
   if (FAILED(dev->QueryInterface(__uuidof(ID3D11VideoDevice), (void **)&r->vdev)) ||
       FAILED(ctx->QueryInterface(__uuidof(ID3D11VideoContext), (void **)&r->vctx))) {
      printf("no video device\n");
      return 1;
   }
   ctx->QueryInterface(__uuidof(ID3D11VideoContext1), (void **)&r->vctx1);
   return 0;
}

static void
close_run(Run *r)
{
   drop(r->vctx1);
   drop(r->vctx);
   drop(r->vdev);
}

static bool
has_p010(const struct vp_case *t)
{
   bool p = t->out.format == VM_P010;
   for (int i = 0; i < t->n; i++)
      p |= t->s[i].img.format == VM_P010;
   return p;
}

static void
even(struct vm_rect *r)
{
   r->l &= ~1;
   r->t &= ~1;
   r->r = (r->r + 1) & ~1;
   r->b = (r->b + 1) & ~1;
}

/* What the D3D11 runtime does to a case before the driver sees it (Windows
 * 11 26200): rectangles on an NV12 or P010 output get even edges; a
 * destination outside the output is refused (E_INVALIDARG), so here it ends
 * at the output's edges. tests/vp-host has both as they are written. */
static void
as_the_runtime_takes_it(struct vp_case *t)
{
   if (t->out.format != VM_BGRA)
      even(&t->target);
   for (int i = 0; i < t->n; i++) {
      struct vm_rect *d = &t->s[i].dst;
      if (t->out.format != VM_BGRA)
         even(d);
      d->l = vm_clampi(d->l, 0, t->out.w);
      d->t = vm_clampi(d->t, 0, t->out.h);
      d->r = vm_clampi(d->r, 0, t->out.w);
      d->b = vm_clampi(d->b, 0, t->out.h);
   }
}

/* 0: no BT.2020 in it; 1: in P010 and studio range; 2: in another form. */
static int
has_2020(const struct vp_case *t)
{
   int k = 0;
   for (int i = -1; i < t->n; i++) {
      const struct vm_image *m = i < 0 ? &t->out : &t->s[i].img;
      if (m->format != VM_BGRA && m->matrix == VM_2020)
         k = m->format == VM_P010 && !m->full && k < 2 ? 1 : 2;
   }
   return k;
}

int
vpnew_run(ID3D11Device *dev, ID3D11DeviceContext *ctx, double bound)
{
   static struct vp_case cases[VP_MAX_CASES];
   Run r;
   bool p010 = false;

   setvbuf(stdout, NULL, _IONBF, 0);
   if (open_run(&r, dev, ctx))
      return 1;
   printf("the answers:\n");
   answers(&r, &p010);

   const int n = vp_make_cases(cases, 1);
   int ran = 0;
   for (int i = 0; i < n; i++)
      as_the_runtime_takes_it(&cases[i]);
   if (bound < 0)
      printf("the pictures, within each case's limit for a Mali:\n");
   else
      printf("the pictures, within %.2f codes and rounding:\n", bound);
   for (int i = 0; i < n; i++) {
      if (has_2020(&cases[i]))
         continue;
      if (has_p010(&cases[i]) && !p010) {
         r.skipped++;
         continue;
      }
      ran++;
      if (!run_case(&r, &cases[i], i, false, bound, NULL))
         r.failed++;
   }

   printf("DXGI colour spaces (ID3D11VideoContext1 %s):\n", r.vctx1 ? "yes" : "no");
   for (int i = 0; r.vctx1 && i < n; i++) {
      const struct vp_case *t = &cases[i];
      /* the unscaled ones, by their names "A to B" */
      if (!strstr(t->name, " to ") || strchr(t->name, ',') || (has_p010(t) && !p010) || has_2020(t) == 2)
         continue;
      ran++;
      if (!run_case(&r, t, i, true, bound, NULL))
         r.failed++;
   }

   printf("an NV12 output through its plane views, made before the last picture:\n");
   {
      const struct vp_case *t = NULL, *before = NULL;
      ID3D11Texture2D *out = NULL;
      ID3D11ShaderResourceView *srv[2] = {};
      for (int i = 0; i < n; i++) {
         if (!strcmp(cases[i].name, "RGB to NV12 709"))
            t = &cases[i];
         if (!strcmp(cases[i].name, "RGB to NV12 601"))
            before = &cases[i];
      }
      ran += 2;
      if (run_case(&r, before, 0, false, bound, &out) && out && vp_make_plane_views(dev, out, 0, srv) == 0 &&
          vp_check_plane_views(dev, ctx, srv, 0, t->out.w, t->out.h, 0, 0, 0, 0, before->out.data) == 0 &&
          run_case(&r, t, 0, false, bound, &out)) {
         uint8_t *px = read_back(&r, out, &t->out);
         const size_t luma = (size_t)t->out.w * t->out.h;
         uint8_t *i420 = (uint8_t *)malloc(luma * 3 / 2);
         memcpy(i420, px, luma);
         for (size_t k = 0; k < luma / 4; k++) {
            i420[luma + k] = px[luma + 2 * k];
            i420[luma + luma / 4 + k] = px[luma + 2 * k + 1];
         }
         expect(&r, vp_check_plane_views(dev, ctx, srv, 0, t->out.w, t->out.h, 0, 0, t->out.w, t->out.h, i420) == 0,
                "the same codes as in memory");
         free(i420);
         free(px);
      } else {
         expect(&r, false, "the views");
      }
      drop(srv[0]);
      drop(srv[1]);
      drop(out);
   }
   close_run(&r);
   printf("video processor, new: %s (%d failed, %d blits checked, %d cases left out)\n", r.failed ? "FAIL" : "PASS",
          r.failed, ran, r.skipped);
   return r.failed ? 2 : 0;
}

/* Blits for about three seconds. The driver waits for the device's work
 * before each and for the blit after it, so one call is all of it. */
static void
bench(Run *r, ID3D11VideoProcessor *vp, ID3D11VideoProcessorOutputView *ov, ID3D11VideoProcessorInputView *iv,
      ID3D11Texture2D *in, ID3D11Texture2D *next, const char *name)
{
   D3D11_VIDEO_PROCESSOR_STREAM s = {};
   LARGE_INTEGER f, t0, t1, t;
   unsigned n = 0;
   double sec = 0, worst = 0;
   HRESULT hr;

   s.Enable = TRUE;
   s.pInputSurface = iv;
   QueryPerformanceFrequency(&f);
   if (next)
      r->ctx->CopyResource(in, next);
   hr = r->vctx->VideoProcessorBlt(vp, ov, 0, 1, &s);   /* the shaders are made here */
   QueryPerformanceCounter(&t0);
   while (sec < 3 && SUCCEEDED(hr)) {
      QueryPerformanceCounter(&t1);
      if (next)
         r->ctx->CopyResource(in, next);
      hr = r->vctx->VideoProcessorBlt(vp, ov, ++n, 1, &s);
      QueryPerformanceCounter(&t);
      const double ms = (double)(t.QuadPart - t1.QuadPart) * 1000 / f.QuadPart;
      if (ms > worst)
         worst = ms;
      sec = (double)(t.QuadPart - t0.QuadPart) / f.QuadPart;
   }
   if (FAILED(hr) || !n) {
      printf("%-32s %-14s failed: 0x%08lx\n", name, next ? "copy and blit" : "blit", (unsigned long)hr);
      r->failed++;
      return;
   }
   printf("%-32s %-14s %7.1f a second, %6.2f ms each, slowest %6.2f ms\n", name, next ? "copy and blit" : "blit",
          n / sec, sec * 1000 / n, worst);
}

int
vpnew_bench(ID3D11Device *dev, ID3D11DeviceContext *ctx, unsigned divide)
{
   static const struct { DXGI_FORMAT in; UINT iw, ih; DXGI_FORMAT out; UINT w, h; const char *name; } runs[] = {
      { DXGI_FORMAT_NV12, 1920, 1080, DXGI_FORMAT_B8G8R8A8_UNORM, 1920, 1080, "NV12 1080p to BGRA 1080p" },
      { DXGI_FORMAT_NV12, 1920, 1080, DXGI_FORMAT_B8G8R8A8_UNORM, 2560, 1440, "NV12 1080p to BGRA 1440p" },
      { DXGI_FORMAT_NV12, 1920, 1080, DXGI_FORMAT_NV12, 1920, 1080, "NV12 1080p to NV12 1080p" },
      { DXGI_FORMAT_P010, 3840, 2160, DXGI_FORMAT_B8G8R8A8_UNORM, 3840, 2160, "P010 4K to BGRA 4K" },
      { DXGI_FORMAT_P010, 3840, 2160, DXGI_FORMAT_B8G8R8A8_UNORM, 1920, 1080, "P010 4K to BGRA 1080p" },
   };
   Run r;

   setvbuf(stdout, NULL, _IONBF, 0);
   if (open_run(&r, dev, ctx))
      return 1;
   for (unsigned i = 0; i < ARRAYSIZE(runs); i++) {
      const UINT iw = runs[i].iw / divide & ~1u, ih = runs[i].ih / divide & ~1u;
      const UINT ow = runs[i].w / divide & ~1u, oh = runs[i].h / divide & ~1u;
      D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd = {};
      D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC id = {};
      D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC od = {};
      ID3D11VideoProcessorEnumerator *e = NULL;
      ID3D11VideoProcessor *vp = NULL;
      ID3D11VideoProcessorInputView *iv = NULL;
      ID3D11VideoProcessorOutputView *ov = NULL;
      ID3D11Texture2D *in = NULL, *next = NULL, *out = NULL;
      UINT way_in = 0, way_out = 0;

      cd.InputFrameRate.Numerator = cd.OutputFrameRate.Numerator = 60;
      cd.InputFrameRate.Denominator = cd.OutputFrameRate.Denominator = 1;
      cd.InputWidth = iw;
      cd.InputHeight = ih;
      cd.OutputWidth = ow;
      cd.OutputHeight = oh;
      id.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
      od.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
      if (SUCCEEDED(r.vdev->CreateVideoProcessorEnumerator(&cd, &e))) {
         e->CheckVideoProcessorFormat(runs[i].in, &way_in);
         e->CheckVideoProcessorFormat(runs[i].out, &way_out);
      }
      if (!(way_in & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT) ||
          !(way_out & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT)) {
         printf("%-32s not offered\n", runs[i].name);
         drop(e);
         continue;
      }
      in = texture(&r, runs[i].in, iw, ih, 1, D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE, false);
      next = texture(&r, runs[i].in, iw, ih, 1, D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE, false);
      out = texture(&r, runs[i].out, ow, oh, 1, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, false);
      if (in && next && out && SUCCEEDED(r.vdev->CreateVideoProcessor(e, 0, &vp)) &&
          SUCCEEDED(r.vdev->CreateVideoProcessorInputView(in, e, &id, &iv)) &&
          SUCCEEDED(r.vdev->CreateVideoProcessorOutputView(out, e, &od, &ov))) {
         bench(&r, vp, ov, iv, in, NULL, runs[i].name);
         bench(&r, vp, ov, iv, in, next, runs[i].name);
      } else {
         printf("%-32s offered, but it could not be made\n", runs[i].name);
         r.failed++;
      }
      drop(iv);
      drop(ov);
      drop(vp);
      drop(e);
      drop(in);
      drop(next);
      drop(out);
   }
   close_run(&r);
   printf("speed: %s\n", r.failed ? "FAIL" : "done");
   return r.failed ? 2 : 0;
}
