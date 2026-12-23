/*
 * d3d11gaps - what Direct3D 11 programs use beyond the desktop and
 * Chromium, each run on the driver and on WARP and the results compared:
 * queries, BC6H and BC7, format answers, Gather, switch, half floats,
 * structured buffers and unordered access views in draws, ClearView,
 * conservative depth, deferred contexts, multisample loads
 * (mesa-patches/0141 to 0144, UmdD3D11Fixes, docs/D3D11-FL11.md).
 *
 *   d3d11gaps <umd.dll | hw | warp> [nocheck] [formats] [list]
 *             [only=<text>] [known=<case>] [all]
 *
 *   umd.dll  D3D_DRIVER_TYPE_SOFTWARE with that DLL (CI)
 *   hw       the adapter whose description names the Mali
 *   warp     WARP against itself
 *   nocheck  run everything, compare nothing (nothing executes the jobs)
 *   formats  also list each format whose answer differs from WARP's, and
 *            what each lacks of Microsoft's table for 11_0
 *   only=    the cases whose name has this text; more than one may be given
 *   known=   a case that is known to fail on the driver: KNOWN, not FAIL
 *   all      print every word that differs, not the first twelve
 *   list     a failure is listed as MISS and does not make the exit code:
 *            for a build that is known to lack something
 *
 * The cases of fl11cases.h that need geometry or hull and domain shaders
 * SKIP on a driver without them. Most of that file needs UmdD3D11Fixes 64.
 *
 * maliumd gives feature level 11_0 with compute shaders to a process named
 * d3d11gaps.exe when UmdCompute is 1 and UmdD3D11Fixes is not 0, so the
 * program must keep its name.
 *
 * Exit 0 all passed, 1 a case failed, 3 not at feature level 11_0.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#define NOMINMAX
#include <windows.h>
#include <d3d11_1.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <string>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "dxgi.lib")

typedef std::vector<UINT> Words;

struct Dev {
   ID3D11Device *d;
   ID3D11DeviceContext *c;
   D3D_FEATURE_LEVEL level;
};

static std::string g_err;     /* the first call of a case that failed */
static const char *g_skip;    /* why the case does not apply to the device */
static bool g_nocheck;

static bool
ok(HRESULT hr, const char *what)
{
   if (SUCCEEDED(hr))
      return true;
   if (g_err.empty()) {
      char s[200];
      snprintf(s, sizeof s, "%s: hr=0x%08lx", what, (unsigned long)hr);
      g_err = s;
   }
   return false;
}

/* ------------------------------------------------------------- helpers */

static ID3DBlob *
Compile(const char *src, const char *target)
{
   ID3DBlob *code = NULL, *err = NULL;
   HRESULT hr = D3DCompile(src, strlen(src), "t", NULL, NULL, "main", target, 0, 0, &code, &err);
   if (FAILED(hr)) {
      printf("HLSL: %s\n", err ? (const char *)err->GetBufferPointer() : "?");
      ok(hr, "D3DCompile");
      return NULL;
   }
   return code;
}

static ID3D11VertexShader *
Vs(Dev &v, const char *src)
{
   ID3DBlob *b = Compile(src, "vs_5_0");
   ID3D11VertexShader *s = NULL;
   if (b)
      ok(v.d->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), NULL, &s), "CreateVertexShader");
   return s;
}

static ID3D11PixelShader *
Ps(Dev &v, const char *src)
{
   ID3DBlob *b = Compile(src, "ps_5_0");
   ID3D11PixelShader *s = NULL;
   if (b)
      ok(v.d->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), NULL, &s), "CreatePixelShader");
   return s;
}

static ID3D11ComputeShader *
Cs(Dev &v, const char *src)
{
   ID3DBlob *b = Compile(src, "cs_5_0");
   ID3D11ComputeShader *s = NULL;
   if (b)
      ok(v.d->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), NULL, &s), "CreateComputeShader");
   return s;
}

/* A triangle over the whole target at the depth in the constant z. */
static const char kFull[] =
   "float4 main(uint i : SV_VertexID) : SV_Position { return float4(i == 1 ? 3 : -1, i == 2 ? -3 : 1, 0.5, 1); }\n";

static ID3D11Buffer *
Buf(Dev &v, const void *init, UINT bytes, UINT stride)     /* stride 0: raw */
{
   D3D11_BUFFER_DESC d = {};
   std::vector<BYTE> zero(bytes);
   d.ByteWidth = bytes;
   d.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
   d.MiscFlags = stride ? D3D11_RESOURCE_MISC_BUFFER_STRUCTURED : D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
   d.StructureByteStride = stride;
   D3D11_SUBRESOURCE_DATA s = { init ? init : zero.data(), 0, 0 };
   ID3D11Buffer *b = NULL;
   ok(v.d->CreateBuffer(&d, &s, &b), "CreateBuffer");
   return b;
}

static ID3D11UnorderedAccessView *
Uav(Dev &v, ID3D11Buffer *b, UINT num, UINT flags)         /* flags with RAW: words */
{
   D3D11_UNORDERED_ACCESS_VIEW_DESC d = {};
   d.Format = flags & D3D11_BUFFER_UAV_FLAG_RAW ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_UNKNOWN;
   d.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
   d.Buffer.NumElements = num;
   d.Buffer.Flags = flags;
   ID3D11UnorderedAccessView *u = NULL;
   if (b)
      ok(v.d->CreateUnorderedAccessView(b, &d, &u), "CreateUnorderedAccessView");
   return u;
}

static ID3D11ShaderResourceView *
Srv(Dev &v, ID3D11Buffer *b, UINT num, bool raw)
{
   D3D11_SHADER_RESOURCE_VIEW_DESC d = {};
   d.Format = raw ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_UNKNOWN;
   d.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
   d.BufferEx.NumElements = num;
   d.BufferEx.Flags = raw ? D3D11_BUFFEREX_SRV_FLAG_RAW : 0;
   ID3D11ShaderResourceView *s = NULL;
   if (b)
      ok(v.d->CreateShaderResourceView(b, &d, &s), "CreateShaderResourceView (buffer)");
   return s;
}

static ID3D11Texture2D *
Tex(Dev &v, UINT w, UINT h, DXGI_FORMAT f, UINT bind, const void *init = NULL, UINT pitch = 0,
    UINT samples = 1, UINT mips = 1)
{
   D3D11_TEXTURE2D_DESC d = {};
   d.Width = w; d.Height = h; d.MipLevels = mips; d.ArraySize = 1; d.Format = f;
   d.SampleDesc.Count = samples; d.BindFlags = bind;
   D3D11_SUBRESOURCE_DATA s = { init, pitch, 0 };
   ID3D11Texture2D *t = NULL;
   ok(v.d->CreateTexture2D(&d, init ? &s : NULL, &t), "CreateTexture2D");
   return t;
}

static ID3D11ShaderResourceView *
Srv(Dev &v, ID3D11Resource *t)
{
   ID3D11ShaderResourceView *s = NULL;
   if (t)
      ok(v.d->CreateShaderResourceView(t, NULL, &s), "CreateShaderResourceView");
   return s;
}

static ID3D11RenderTargetView *
Rtv(Dev &v, ID3D11Resource *t)
{
   ID3D11RenderTargetView *s = NULL;
   if (t)
      ok(v.d->CreateRenderTargetView(t, NULL, &s), "CreateRenderTargetView");
   return s;
}

static void
ReadBuf(Dev &v, ID3D11Buffer *b, Words &w)
{
   if (!b)
      return;
   D3D11_BUFFER_DESC d;
   b->GetDesc(&d);
   d.Usage = D3D11_USAGE_STAGING;
   d.BindFlags = d.MiscFlags = d.StructureByteStride = 0;
   d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
   ID3D11Buffer *s = NULL;
   if (!ok(v.d->CreateBuffer(&d, NULL, &s), "CreateBuffer (staging)"))
      return;
   v.c->CopyResource(s, b);
   D3D11_MAPPED_SUBRESOURCE m;
   if (ok(v.c->Map(s, 0, D3D11_MAP_READ, 0, &m), "Map")) {
      w.insert(w.end(), (const UINT *)m.pData, (const UINT *)m.pData + d.ByteWidth / 4);
      v.c->Unmap(s, 0);
   }
   s->Release();
}

static void
ReadTex(Dev &v, ID3D11Texture2D *t, UINT texel, Words &w)
{
   if (!t)
      return;
   D3D11_TEXTURE2D_DESC d;
   t->GetDesc(&d);
   d.Usage = D3D11_USAGE_STAGING; d.BindFlags = d.MiscFlags = 0;
   d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
   ID3D11Texture2D *s = NULL;
   if (!ok(v.d->CreateTexture2D(&d, NULL, &s), "CreateTexture2D (staging)"))
      return;
   v.c->CopyResource(s, t);
   D3D11_MAPPED_SUBRESOURCE m;
   if (ok(v.c->Map(s, 0, D3D11_MAP_READ, 0, &m), "Map (texture)")) {
      for (UINT y = 0; y < d.Height; y++) {
         const UINT *p = (const UINT *)((const BYTE *)m.pData + y * m.RowPitch);
         w.insert(w.end(), p, p + d.Width * texel / 4);
      }
      v.c->Unmap(s, 0);
   }
   s->Release();
}

/* Everything a draw over a whole w x h target needs, but for the targets. */
static void
Full(Dev &v, ID3D11VertexShader *vs, ID3D11PixelShader *ps, UINT w, UINT h)
{
   D3D11_VIEWPORT vp = { 0, 0, (FLOAT)w, (FLOAT)h, 0, 1 };
   v.c->RSSetViewports(1, &vp);
   v.c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   v.c->VSSetShader(vs, NULL, 0);
   v.c->PSSetShader(ps, NULL, 0);
}

/* A pixel shader over a w x h target of four uint words a pixel. */
static Words
Pixels(Dev &v, UINT w, UINT h, const char *ps_src, std::vector<ID3D11ShaderResourceView *> t = {},
       std::vector<ID3D11SamplerState *> s = {})
{
   Words r;
   ID3D11Texture2D *rt = Tex(v, w, h, DXGI_FORMAT_R32G32B32A32_UINT, D3D11_BIND_RENDER_TARGET);
   ID3D11RenderTargetView *rtv = Rtv(v, rt);
   ID3D11VertexShader *vs = Vs(v, kFull);
   ID3D11PixelShader *ps = Ps(v, ps_src);
   if (!g_err.empty())
      return r;
   const FLOAT none[4] = { 77, 77, 77, 77 };
   v.c->ClearRenderTargetView(rtv, none);
   Full(v, vs, ps, w, h);
   v.c->OMSetRenderTargets(1, &rtv, NULL);
   if (!t.empty())
      v.c->PSSetShaderResources(0, (UINT)t.size(), t.data());
   if (!s.empty())
      v.c->PSSetSamplers(0, (UINT)s.size(), s.data());
   v.c->Draw(3, 0);
   v.c->ClearState();
   ReadTex(v, rt, 16, r);
   return r;
}

static ID3D11SamplerState *
Sampler(Dev &v, D3D11_FILTER f, D3D11_COMPARISON_FUNC func = D3D11_COMPARISON_NEVER)
{
   D3D11_SAMPLER_DESC d = {};
   d.Filter = f;
   d.AddressU = d.AddressV = d.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
   d.ComparisonFunc = func;
   d.MaxLOD = D3D11_FLOAT32_MAX;
   ID3D11SamplerState *s = NULL;
   ok(v.d->CreateSamplerState(&d, &s), "CreateSamplerState");
   return s;
}

/* ------------------------------------------------------------- queries */

static ID3D11Query *
Query(Dev &v, D3D11_QUERY q)
{
   D3D11_QUERY_DESC d = { q, 0 };
   ID3D11Query *p = NULL;
   ok(v.d->CreateQuery(&d, &p), "CreateQuery");
   return p;
}

/* GetData until it answers, at most ten seconds. */
static bool
Wait(Dev &v, ID3D11Asynchronous *q, void *data, UINT size, const char *what)
{
   ULONGLONG t0 = GetTickCount64();
   for (;;) {
      HRESULT hr = v.c->GetData(q, data, size, 0);
      if (hr == S_OK)
         return true;
      if (FAILED(hr))
         return ok(hr, what);
      if (GetTickCount64() - t0 > 10000)
         return ok(HRESULT_FROM_WIN32(ERROR_TIMEOUT), what);
      Sleep(0);
   }
}

/* A target of 16x16 with a full draw, n instances. */
static bool
Work(Dev &v, UINT instances)
{
   ID3D11Texture2D *rt = Tex(v, 16, 16, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_RENDER_TARGET);
   ID3D11RenderTargetView *rtv = Rtv(v, rt);
   ID3D11VertexShader *vs = Vs(v, kFull);
   ID3D11PixelShader *ps = Ps(v, "float4 main(float4 p : SV_Position) : SV_Target { return p.x / 16; }\n");
   if (!g_err.empty())
      return false;
   Full(v, vs, ps, 16, 16);
   v.c->OMSetRenderTargets(1, &rtv, NULL);
   if (instances)
      v.c->DrawInstanced(3, instances, 0, 0);
   return true;
}

static Words
Event(Dev &v)
{
   Words r;
   for (int i = 0; i < 3; i++) {
      ID3D11Query *q = Query(v, D3D11_QUERY_EVENT);
      if (!q || !Work(v, 50))
         return r;
      v.c->End(q);
      /* An event that is finished is TRUE; one that is not has no data. */
      BOOL b = 0x55;
      UINT wrong = 0;
      HRESULT hr = v.c->GetData(q, &b, sizeof b, D3D11_ASYNC_GETDATA_DONOTFLUSH);
      wrong += hr == S_OK && b != TRUE;
      b = 0x55;
      if (!Wait(v, q, &b, sizeof b, "GetData (event)"))
         return r;
      r.push_back(b);
      r.push_back(wrong);
   }
   v.c->ClearState();
   return r;
}

static Words
Timestamps(Dev &v)
{
   Words r;
   ID3D11Query *dj = Query(v, D3D11_QUERY_TIMESTAMP_DISJOINT), *a = Query(v, D3D11_QUERY_TIMESTAMP),
               *b = Query(v, D3D11_QUERY_TIMESTAMP);
   D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d = {};
   UINT64 t0 = 0, t1 = 0;
   if (!g_err.empty())
      return r;
   v.c->Begin(dj);
   if (!Work(v, 1))
      return r;
   v.c->End(a);
   v.c->Flush();
   if (!Wait(v, a, &t0, sizeof t0, "GetData (timestamp)"))
      return r;
   Sleep(100);
   if (!Work(v, 1))
      return r;
   v.c->End(b);
   v.c->End(dj);
   if (!Wait(v, b, &t1, sizeof t1, "GetData (timestamp)") ||
       !Wait(v, dj, &d, sizeof d, "GetData (disjoint)"))
      return r;
   v.c->ClearState();
   double ms = d.Frequency ? (double)(INT64)(t1 - t0) * 1000.0 / (double)d.Frequency : -1;
   printf("     timestamps: %.3f ms over a sleep of 100, frequency %llu, disjoint %d\n", ms,
          (unsigned long long)d.Frequency, d.Disjoint);
   /* Disjoint is an honest answer: a program throws the numbers away. */
   r.push_back(d.Frequency != 0);
   r.push_back(d.Disjoint || (ms > 80 && ms < 5000));
   return r;
}

static Words
Occlusion(Dev &v)
{
   Words r;
   for (UINT n = 0; n < 3; n++) {
      ID3D11Query *q = Query(v, D3D11_QUERY_OCCLUSION);
      D3D11_QUERY_DESC pd = { D3D11_QUERY_OCCLUSION_PREDICATE, 0 };
      ID3D11Predicate *pr = NULL;
      ok(v.d->CreatePredicate(&pd, &pr), "CreatePredicate");
      UINT64 count = ~0ull;
      BOOL any = 0x55;
      if (!g_err.empty())
         return r;
      v.c->Begin(q);
      v.c->Begin(pr);
      if (!Work(v, n))
         return r;
      v.c->End(pr);
      v.c->End(q);
      if (!Wait(v, q, &count, sizeof count, "GetData (occlusion)") ||
          !Wait(v, pr, &any, sizeof any, "GetData (predicate)"))
         return r;
      r.push_back((UINT)count);
      r.push_back(any);
   }
   v.c->ClearState();
   return r;
}

/* Three at a time that begin and end across each other. */
static Words
OcclusionCrossing(Dev &v)
{
   Words r;
   D3D11_QUERY_DESC pd = { D3D11_QUERY_OCCLUSION_PREDICATE, 0 };
   ID3D11Query *a = Query(v, D3D11_QUERY_OCCLUSION), *b = Query(v, D3D11_QUERY_OCCLUSION);
   ID3D11Predicate *c = NULL;
   ok(v.d->CreatePredicate(&pd, &c), "CreatePredicate");
   for (int i = 0; i < 2; i++) {        /* twice: a query is used again */
      if (!g_err.empty())
         return r;
      UINT64 na = ~0ull, nb = ~0ull;
      BOOL any = 0x55;
      v.c->Begin(a);
      Work(v, 1);
      v.c->Begin(b);
      Work(v, 2 + i);
      v.c->End(a);
      v.c->Begin(c);
      Work(v, i);
      v.c->End(b);
      v.c->End(c);
      Work(v, 1);
      if (!Wait(v, a, &na, sizeof na, "GetData (first)") || !Wait(v, b, &nb, sizeof nb, "GetData (second)") ||
          !Wait(v, c, &any, sizeof any, "GetData (predicate)"))
         return r;
      r.push_back((UINT)na);
      r.push_back((UINT)nb);
      r.push_back(any);
   }
   v.c->ClearState();
   return r;
}

static Words
Statistics(Dev &v)
{
   Words r;
   ID3D11Query *q = Query(v, D3D11_QUERY_PIPELINE_STATISTICS);
   D3D11_QUERY_DATA_PIPELINE_STATISTICS s;
   memset(&s, 0x55, sizeof s);
   if (!q)
      return r;
   v.c->Begin(q);
   if (!Work(v, 4))
      return r;
   v.c->End(q);
   if (!Wait(v, q, &s, sizeof s, "GetData (statistics)"))
      return r;
   v.c->ClearState();
   printf("     statistics: IA %llu/%llu VS %llu GS %llu/%llu C %llu/%llu PS %llu HS %llu DS %llu CS %llu\n",
          s.IAVertices, s.IAPrimitives, s.VSInvocations, s.GSInvocations, s.GSPrimitives,
          s.CInvocations, s.CPrimitives, s.PSInvocations, s.HSInvocations, s.DSInvocations, s.CSInvocations);
   /* What every device agrees on: how many a stage runs is its own. */
   for (UINT64 x : { s.IAVertices, s.IAPrimitives, s.CInvocations, s.GSInvocations, s.HSInvocations,
                     s.DSInvocations, s.CSInvocations })
      r.push_back((UINT)x);
   return r;
}

/* ------------------------------------------------------------- formats */

static const DXGI_FORMAT kBc[] = {
   DXGI_FORMAT_BC6H_UF16, DXGI_FORMAT_BC6H_SF16, DXGI_FORMAT_BC7_UNORM, DXGI_FORMAT_BC7_UNORM_SRGB,
};

static Words
FormatAnswers(Dev &v)
{
   Words r;
   const UINT sampled = D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_TEXTURECUBE |
                        D3D11_FORMAT_SUPPORT_SHADER_LOAD | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE |
                        D3D11_FORMAT_SUPPORT_MIP;
   for (DXGI_FORMAT f : kBc) {
      UINT s = 0;
      v.d->CheckFormatSupport(f, &s);
      r.push_back(s & sampled);
   }
   for (DXGI_FORMAT f : { DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R8G8B8A8_UINT, DXGI_FORMAT_R16G16_SINT,
                          DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT }) {
      UINT s = 0;
      v.d->CheckFormatSupport(f, &s);
      r.push_back(s & (D3D11_FORMAT_SUPPORT_BLENDABLE | D3D11_FORMAT_SUPPORT_RENDER_TARGET |
                       D3D11_FORMAT_SUPPORT_BUFFER | D3D11_FORMAT_SUPPORT_IA_VERTEX_BUFFER |
                       D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW));
   }
   return r;
}

static void
ListFormats(Dev &a, Dev &b)
{
   for (UINT f = 1; f <= 115; f++) {
      UINT x = 0, y = 0;
      D3D11_FEATURE_DATA_FORMAT_SUPPORT2 x2 = { (DXGI_FORMAT)f, 0 }, y2 = { (DXGI_FORMAT)f, 0 };
      a.d->CheckFormatSupport((DXGI_FORMAT)f, &x);
      b.d->CheckFormatSupport((DXGI_FORMAT)f, &y);
      a.d->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &x2, sizeof x2);
      b.d->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &y2, sizeof y2);
      if (x != y || x2.OutFormatSupport2 != y2.OutFormatSupport2)
         printf("INFO format %3u: 0x%08x/%03x, WARP 0x%08x/%03x: only here 0x%08x, only WARP 0x%08x\n", f,
                x, x2.OutFormatSupport2, y, y2.OutFormatSupport2, x & ~y, y & ~x);
   }
}

/* Every texel of an 8x8 texture of blocks, loaded in a pixel shader. */
static Words
BcBlocks(Dev &v)
{
   Words r;
   UINT blocks[16];
   /* CheckFormatSupport has the bits of these on any 11_0 device, so only a
    * texture tells. The GPU that CI emulates as a G52 has no BC formats; on
    * a real one 11_0 requires them and their absence is a failure. */
   if (g_nocheck) {
      const D3D11_TEXTURE2D_DESC d = { 8, 8, 1, 1, DXGI_FORMAT_BC7_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT,
                                       D3D11_BIND_SHADER_RESOURCE, 0, 0 };
      ID3D11Texture2D *t = NULL;
      if (FAILED(v.d->CreateTexture2D(&d, NULL, &t))) {
         g_skip = "the device makes no texture of BC7";
         return r;
      }
      t->Release();
   }
   for (DXGI_FORMAT f : { DXGI_FORMAT_BC7_UNORM, DXGI_FORMAT_BC6H_UF16, DXGI_FORMAT_BC6H_SF16 }) {
      UINT x = 0x12345678 + f;
      for (UINT i = 0; i < 16; i++) {
         x = x * 1664525 + 1013904223;
         blocks[i] = x ^ x >> 13;
      }
      /* BC7: modes 6, 5, 1 and 3; BC6H: modes 11, 1, 10 and 12 */
      static const UINT m7[4] = { 0x40, 0x20, 0x02, 0x08 }, k7[4] = { 0x7f, 0x3f, 0x03, 0x0f };
      static const UINT m6[4] = { 0x03, 0x00, 0x1e, 0x07 }, k6[4] = { 0x1f, 0x03, 0x1f, 0x1f };
      for (UINT i = 0; i < 4; i++)
         blocks[i * 4] = f == DXGI_FORMAT_BC7_UNORM ? (blocks[i * 4] & ~k7[i]) | m7[i]
                                                    : (blocks[i * 4] & ~k6[i]) | m6[i];
      ID3D11Texture2D *t = Tex(v, 8, 8, f, D3D11_BIND_SHADER_RESOURCE, blocks, 32);
      Words w = Pixels(v, 8, 8, f == DXGI_FORMAT_BC7_UNORM ?
         "Texture2D<float4> t : register(t0); uint4 main(float4 p : SV_Position) : SV_Target {\n"
         "   return round(t.Load(int3(p.xy, 0)) * 255); }\n" :
         "Texture2D<float4> t : register(t0); uint4 main(float4 p : SV_Position) : SV_Target {\n"
         "   return f32tof16(t.Load(int3(p.xy, 0))); }\n", { Srv(v, t) });
      r.insert(r.end(), w.begin(), w.end());
   }
   return r;
}

/* ------------------------------------------------------------- shaders */

static ID3D11ShaderResourceView *
Numbered(Dev &v)     /* 8x8, each component of each texel a number of its own */
{
   UINT c[64];
   for (UINT i = 0; i < 64; i++)
      c[i] = i | (i + 64) << 8 | (i + 128) << 16 | (i + 190) << 24;
   return Srv(v, Tex(v, 8, 8, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_SHADER_RESOURCE, c, 32));
}

static Words
Gather(Dev &v)
{
   /* The point where four texels meet: which four is not a rounding matter. */
   return Pixels(v, 8, 32,
      "Texture2D<float4> t : register(t0); SamplerState s : register(s0);\n"
      "uint4 main(float4 p : SV_Position) : SV_Target {\n"
      "   uint2 i = uint2(p.xy); float2 c = (float2(i.x, i.y & 7) + 1) / 8; float4 g;\n"
      "   if (i.y < 8) g = t.GatherRed(s, c);\n"
      "   else if (i.y < 16) g = i.x & 1 ? t.GatherGreen(s, c) : t.GatherAlpha(s, c);\n"
      "   else if (i.y < 24) g = t.GatherBlue(s, c, int2(-3, 2));\n"
      "   else g = t.GatherRed(s, c, int2(i.x - 4, i.x * 3 - 11));\n"
      "   return round(g * 255); }\n",
      { Numbered(v) }, { Sampler(v, D3D11_FILTER_MIN_MAG_MIP_LINEAR) });
}

static Words
GatherCmp(Dev &v)
{
   FLOAT z[64];
   for (int i = 0; i < 64; i++)
      z[i] = (i * 37 % 64) / 64.0f;
   ID3D11Texture2D *t = Tex(v, 8, 8, DXGI_FORMAT_R32_FLOAT, D3D11_BIND_SHADER_RESOURCE, z, 32);
   return Pixels(v, 8, 16,
      "Texture2D<float> t : register(t0); SamplerComparisonState s : register(s0);\n"
      "uint4 main(float4 p : SV_Position) : SV_Target {\n"
      "   uint2 i = uint2(p.xy); float2 c = (float2(i.x, i.y & 7) + 1) / 8;\n"
      "   if (i.y < 8) return t.GatherCmpRed(s, c, 0.51) * 100;\n"
      "   return t.GatherCmpRed(s, c, 0.26, int2(i.x - 4, 3 - i.y % 5)) * 100; }\n",
      { Srv(v, t) }, { Sampler(v, D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT, D3D11_COMPARISON_LESS_EQUAL) });
}

static Words
Lod(Dev &v)
{
   ID3D11Texture2D *t = Tex(v, 256, 256, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_SHADER_RESOURCE, NULL, 0, 1, 5);
   /* 1, 4 and 64 texels a pixel: levels 0, 2 and 6, of a texture with 5 */
   return Pixels(v, 24, 8,
      "Texture2D<float4> t : register(t0); SamplerState s : register(s0);\n"
      "uint4 main(float4 p : SV_Position) : SV_Target {\n"
      "   float a = t.CalculateLevelOfDetail(s, p.xy / 256), b = t.CalculateLevelOfDetail(s, p.xy / 64);\n"
      "   float c = t.CalculateLevelOfDetail(s, p.xy / 4), d = t.CalculateLevelOfDetailUnclamped(s, p.xy / 4);\n"
      "   return round(max(float4(a, b, c, d), 0)); }\n",
      { Srv(v, t) }, { Sampler(v, D3D11_FILTER_MIN_MAG_MIP_LINEAR) });
}

static Words
Half(Dev &v)
{
   return Pixels(v, 8, 8,
      "uint4 main(float4 p : SV_Position) : SV_Target { uint i = uint(p.y) * 8 + uint(p.x);\n"
      "   float x = (float(i) - 20) * 0.25; uint h = f32tof16(x);\n"
      "   return uint4(h, asuint(f16tof32(h | 0x7bff0000)), asuint(f16tof32(0x3c00 + (i << 4))),\n"
      "                asuint(f16tof32(f32tof16(x * 2)))); }\n");
}

/* fxc takes no continue in a switch (X3708); tests/sm5-host has one. */
static const char kSwitchBody[] =
   "   uint y = 0; bool skip = false;\n"
   "   for (uint x = 0; x < 6; x++) {\n"
   "      [forcecase] switch ((x + i) % 9) {\n"
   "      case 1: y += 1; break;\n"
   "      case 2: case 3: y += 10; if (i & 1) break; y += 5; break;\n"
   "      default: y += 100; break;\n"
   "      case 5: skip = true; break;\n"
   "      case 6: [forcecase] switch (i & 3) { case 2: y += 3; break; case 3: y += 1000; break; } y += 7; break;\n"
   "      }\n"
   "      if (skip) { skip = false; continue; }\n"
   "      y += 10000;\n"
   "   }\n";

static Words
SwitchPs(Dev &v)
{
   std::string s = std::string("uint4 main(float4 p : SV_Position) : SV_Target { uint i = uint(p.y) * 8 + uint(p.x);\n") +
                   kSwitchBody + "   return uint4(y, i, 1, 2); }\n";
   return Pixels(v, 8, 8, s.c_str());
}

static Words
ComputeToo(Dev &v)
{
   Words r;
   ID3D11Buffer *o = Buf(v, NULL, 64 * 16, 0);
   ID3D11UnorderedAccessView *u = Uav(v, o, 64 * 4, D3D11_BUFFER_UAV_FLAG_RAW);
   std::string s = std::string("RWByteAddressBuffer o : register(u0); Texture2D<float4> t : register(t0); SamplerState s : register(s0);\n"
      "[numthreads(16, 1, 1)] void main(uint i : SV_DispatchThreadID) {\n") + kSwitchBody +
      "   float4 g = t.GatherGreen(s, (float2(i & 7, i >> 3) + 1) / 8);\n"
      "   o.Store4(i * 16, uint4(y, f32tof16(i * 0.5), asuint(f16tof32(i << 8)), dot(round(g * 255), 1))); }\n";
   ID3D11ComputeShader *cs = Cs(v, s.c_str());
   ID3D11ShaderResourceView *t = Numbered(v);
   ID3D11SamplerState *sm = Sampler(v, D3D11_FILTER_MIN_MAG_MIP_LINEAR);
   if (!g_err.empty())
      return r;
   v.c->CSSetShader(cs, NULL, 0);
   v.c->CSSetUnorderedAccessViews(0, 1, &u, NULL);
   v.c->CSSetShaderResources(0, 1, &t);
   v.c->CSSetSamplers(0, 1, &sm);
   v.c->Dispatch(4, 1, 1);
   v.c->ClearState();
   ReadBuf(v, o, r);
   return r;
}

static Words
Indexed(Dev &v)
{
   return Pixels(v, 8, 8,
      "uint4 main(float4 p : SV_Position) : SV_Target { uint i = uint(p.y) * 8 + uint(p.x); uint a[8]; uint k;\n"
      "   for (k = 0; k < 8; k++) a[k] = k * 100;\n"
      "   a[i & 7] = i; a[(i >> 3) ^ 5] += 7;\n"
      "   return uint4(a[0] + a[1] * 3, a[i >> 3], a[(i * 5) & 7], a[7]); }\n");
}

/* -------------------------------------------------------- memory in draws */

static Words
VertexPulling(Dev &v)
{
   Words r;
   struct Vtx { FLOAT x, y; UINT color; } q[6] = {
      /* No pixel centre on an edge: who gets those is not the question. */
      { -1, 1, 0x11 }, { 0.97f, 1, 0x22 }, { -1, -0.97f, 0x33 }, { 0, 0, 0x44 }, { 0.97f, 0, 0x55 }, { 0, -0.97f, 0x66 },
   };
   UINT index[6] = { 0, 1, 2, 3, 4, 5 };
   ID3D11Buffer *a = Buf(v, q, sizeof q, 12), *b = Buf(v, index, sizeof index, 0);
   ID3D11ShaderResourceView *t[2] = { Srv(v, a, 6, false), Srv(v, b, 6, true) };
   ID3D11Texture2D *rt = Tex(v, 16, 16, DXGI_FORMAT_R32G32B32A32_UINT, D3D11_BIND_RENDER_TARGET);
   ID3D11RenderTargetView *rtv = Rtv(v, rt);
   ID3D11VertexShader *vs = Vs(v,
      "struct V { float2 p; uint c; }; StructuredBuffer<V> a : register(t0); ByteAddressBuffer b : register(t1);\n"
      "float4 main(uint i : SV_VertexID, out nointerpolation uint c : C) : SV_Position {\n"
      "   V x = a[b.Load(i * 4)]; c = x.c; return float4(x.p, 0, 1); }\n");
   ID3D11PixelShader *ps = Ps(v,
      "struct V { float2 p; uint c; }; StructuredBuffer<V> a : register(t0); ByteAddressBuffer b : register(t1);\n"
      "uint4 main(float4 p : SV_Position, nointerpolation uint c : C) : SV_Target {\n"
      "   uint n, s; a.GetDimensions(n, s); return uint4(c, a[uint(p.x) % 6].c, b.Load(uint(p.y) % 6 * 4), n * 100 + s); }\n");
   if (!g_err.empty())
      return r;
   const FLOAT none[4] = {};
   v.c->ClearRenderTargetView(rtv, none);
   Full(v, vs, ps, 16, 16);
   v.c->OMSetRenderTargets(1, &rtv, NULL);
   v.c->VSSetShaderResources(0, 2, t);
   v.c->PSSetShaderResources(0, 2, t);
   v.c->Draw(6, 0);
   v.c->ClearState();
   ReadTex(v, rt, 16, r);
   return r;
}

static Words
PixelUavs(Dev &v)
{
   Words r;
   ID3D11Buffer *count = Buf(v, NULL, 64, 0), *list = Buf(v, NULL, 80 * 4, 4);
   ID3D11Texture2D *img = Tex(v, 8, 8, DXGI_FORMAT_R32_UINT, D3D11_BIND_UNORDERED_ACCESS),
                   *rt = Tex(v, 8, 8, DXGI_FORMAT_R32G32B32A32_UINT, D3D11_BIND_RENDER_TARGET);
   ID3D11UnorderedAccessView *u[3] = { Uav(v, count, 16, D3D11_BUFFER_UAV_FLAG_RAW),
                                       Uav(v, list, 80, D3D11_BUFFER_UAV_FLAG_APPEND), NULL };
   if (img)
      ok(v.d->CreateUnorderedAccessView(img, NULL, &u[2]), "CreateUnorderedAccessView");
   ID3D11RenderTargetView *rtv = Rtv(v, rt);
   ID3D11VertexShader *vs = Vs(v, kFull);
   ID3D11PixelShader *ps = Ps(v,
      "RWByteAddressBuffer n : register(u1); AppendStructuredBuffer<uint> l : register(u2); RWTexture2D<uint> t : register(u3);\n"
      "uint4 main(float4 p : SV_Position) : SV_Target { uint2 i = uint2(p.xy);\n"
      "   n.InterlockedAdd(0, 1); n.InterlockedMax(4, i.x * i.y); if (i.x < 4) l.Append(i.y * 8 + i.x + 1);\n"
      "   t[i] = i.x + i.y * 256; return uint4(i, 1, 2); }\n");
   if (!g_err.empty())
      return r;
   const UINT start[3] = { (UINT)-1, 5, (UINT)-1 };
   Full(v, vs, ps, 8, 8);
   v.c->OMSetRenderTargetsAndUnorderedAccessViews(1, &rtv, NULL, 1, 3, u, start);
   v.c->Draw(3, 0);
   v.c->Draw(3, 0);
   v.c->CopyStructureCount(count, 32, u[1]);
   v.c->ClearState();
   ReadBuf(v, count, r);
   ReadTex(v, img, 4, r);
   ReadTex(v, rt, 16, r);
   /* The order of an append is the device's: sorted. */
   Words l;
   ReadBuf(v, list, l);
   std::sort(l.begin(), l.end());
   r.insert(r.end(), l.begin(), l.end());
   return r;
}

/* No target at all, and what one draw wrote read by the next one's vertex
 * shader. */
static Words
WriteThenDraw(Dev &v)
{
   Words r;
   ID3D11Buffer *pos = Buf(v, NULL, 8 * 8 * 16, 16);
   ID3D11UnorderedAccessView *u = Uav(v, pos, 64, 0);
   ID3D11ShaderResourceView *s = Srv(v, pos, 64, false);
   ID3D11Texture2D *rt = Tex(v, 8, 8, DXGI_FORMAT_R32G32B32A32_UINT, D3D11_BIND_RENDER_TARGET);
   ID3D11RenderTargetView *rtv = Rtv(v, rt);
   ID3D11VertexShader *vs = Vs(v, kFull), *vs2 = Vs(v,
      "StructuredBuffer<float4> b : register(t0); float4 main(uint i : SV_VertexID) : SV_Position { return b[i]; }\n");
   ID3D11PixelShader *ps = Ps(v,
      "RWStructuredBuffer<float4> b : register(u0); void main(float4 p : SV_Position) { uint i = uint(p.y) * 8 + uint(p.x);\n"
      "   b[i] = i < 3 ? float4(i == 1 ? 3 : -1, i == 2 ? -3 : 1, 0, 1) : float4(i, 0, 0, 1); }\n"),
      *ps2 = Ps(v, "uint4 main(float4 p : SV_Position) : SV_Target { return uint4(p.xy, 5, 6); }\n");
   if (!g_err.empty())
      return r;
   const FLOAT none[4] = {};
   v.c->ClearRenderTargetView(rtv, none);
   Full(v, vs, ps, 8, 8);
   v.c->OMSetRenderTargetsAndUnorderedAccessViews(0, NULL, NULL, 0, 1, &u, NULL);
   v.c->Draw(3, 0);
   v.c->OMSetRenderTargets(1, &rtv, NULL);
   v.c->VSSetShader(vs2, NULL, 0);
   v.c->PSSetShader(ps2, NULL, 0);
   v.c->VSSetShaderResources(0, 1, &s);
   v.c->Draw(3, 0);
   v.c->ClearState();
   ReadBuf(v, pos, r);
   ReadTex(v, rt, 16, r);
   return r;
}

/* --------------------------------------------------------------- the rest */

static const D3D11_RECT kRects[2] = { { 2, 3, 7, 9 }, { 10, 0, 40, 5 } };

static Words
ClearViews(Dev &v)
{
   Words r;
   ID3D11DeviceContext1 *c = NULL;
   if (!ok(v.c->QueryInterface(__uuidof(ID3D11DeviceContext1), (void **)&c), "ID3D11DeviceContext1"))
      return r;
   ID3D11Texture2D *rt = Tex(v, 16, 16, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_RENDER_TARGET),
                   *ut = Tex(v, 16, 16, DXGI_FORMAT_R32_UINT, D3D11_BIND_UNORDERED_ACCESS);
   ID3D11RenderTargetView *rtv = Rtv(v, rt);
   ID3D11UnorderedAccessView *u = NULL;
   if (!g_err.empty() || !ok(v.d->CreateUnorderedAccessView(ut, NULL, &u), "CreateUnorderedAccessView"))
      return r;
   const FLOAT black[4] = {}, color[4] = { 1, 0.2f, 0.4f, 0.6f }, n[4] = { 1234, 0, 0, 0 };
   const UINT zero[4] = {};
   v.c->ClearRenderTargetView(rtv, black);
   v.c->ClearUnorderedAccessViewUint(u, zero);
   c->ClearView(rtv, color, kRects, 2);
   c->ClearView(u, n, kRects, 2);
   ReadTex(v, rt, 4, r);
   ReadTex(v, ut, 4, r);
   return r;
}

/* Of a depth view by itself: pfnClearView is documented without them, and
 * the runtime drops what it does not hand on, so then nothing changes. */
static Words
ClearDepthView(Dev &v)
{
   Words r;
   ID3D11DeviceContext1 *c = NULL;
   if (!ok(v.c->QueryInterface(__uuidof(ID3D11DeviceContext1), (void **)&c), "ID3D11DeviceContext1"))
      return r;
   ID3D11Texture2D *zt = Tex(v, 16, 16, DXGI_FORMAT_R32_TYPELESS, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE);
   ID3D11DepthStencilView *z = NULL;
   ID3D11ShaderResourceView *zs = NULL;
   D3D11_DEPTH_STENCIL_VIEW_DESC zd = {};
   zd.Format = DXGI_FORMAT_D32_FLOAT;
   zd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
   D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
   sd.Format = DXGI_FORMAT_R32_FLOAT;
   sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
   sd.Texture2D.MipLevels = 1;
   if (!g_err.empty() || !ok(v.d->CreateDepthStencilView(zt, &zd, &z), "CreateDepthStencilView") ||
       !ok(v.d->CreateShaderResourceView(zt, &sd, &zs), "CreateShaderResourceView"))
      return r;
   const FLOAT d[4] = { 0.25f };
   v.c->ClearDepthStencilView(z, D3D11_CLEAR_DEPTH, 1, 0);
   c->ClearView(z, d, kRects, 2);
   r = Pixels(v, 16, 16, "Texture2D<float> t : register(t0); uint4 main(float4 p : SV_Position) : SV_Target {\n"
                         "   return asuint(t.Load(int3(p.xy, 0))); }\n", { zs });
   if (!r.empty() && std::count(r.begin(), r.end(), 0x3f800000u) == (ptrdiff_t)r.size())
      g_skip = "nothing cleared: the runtime did not hand it on (CI checks that in the UMD's log)";
   return r;
}

/* SV_DepthGreaterEqual (fxc wants the position by centroid, X8000), and
 * [earlydepthstencil] with a count of the pixels. */
static Words
DepthOut(Dev &v)
{
   Words r;
   ID3D11Texture2D *zt = Tex(v, 8, 8, DXGI_FORMAT_D32_FLOAT, D3D11_BIND_DEPTH_STENCIL),
                   *rt = Tex(v, 8, 8, DXGI_FORMAT_R32G32B32A32_UINT, D3D11_BIND_RENDER_TARGET);
   ID3D11RenderTargetView *rtv = Rtv(v, rt);
   ID3D11DepthStencilView *z = NULL;
   ID3D11Buffer *n = Buf(v, NULL, 16, 0);
   ID3D11UnorderedAccessView *u = Uav(v, n, 4, D3D11_BUFFER_UAV_FLAG_RAW);
   ID3D11VertexShader *vs = Vs(v, kFull);
   ID3D11PixelShader *ge = Ps(v, "uint4 main(linear noperspective centroid float4 p : SV_Position,\n"
                                 "           out float d : SV_DepthGreaterEqual) : SV_Target {\n"
                                 "   d = 0.5 + p.x / 32; return 1; }\n"),
                     *early = Ps(v, "RWByteAddressBuffer n : register(u1);\n"
                                    "[earlydepthstencil] uint4 main(float4 p : SV_Position) : SV_Target {\n"
                                    "   n.InterlockedAdd(0, 1); return 2; }\n");
   if (!g_err.empty() || !ok(v.d->CreateDepthStencilView(zt, NULL, &z), "CreateDepthStencilView"))
      return r;
   const FLOAT none[4] = {};
   v.c->ClearRenderTargetView(rtv, none);
   v.c->ClearDepthStencilView(z, D3D11_CLEAR_DEPTH, 0.625f, 0);
   Full(v, vs, ge, 8, 8);
   v.c->OMSetRenderTargets(1, &rtv, z);
   v.c->Draw(3, 0);           /* less than 0.625: x of 0 to 3 pass */
   ReadTex(v, rt, 16, r);
   v.c->PSSetShader(early, NULL, 0);
   v.c->OMSetRenderTargetsAndUnorderedAccessViews(1, &rtv, z, 1, 1, &u, NULL);
   v.c->Draw(3, 0);           /* at 0.5: less than what those wrote */
   v.c->Draw(3, 0);           /* nowhere */
   v.c->ClearState();
   ReadTex(v, rt, 16, r);
   ReadBuf(v, n, r);
   return r;
}

static Words
Deferred(Dev &v)
{
   Words r;
   ID3D11DeviceContext *dc = NULL;
   ID3D11CommandList *list = NULL;
   if (!ok(v.d->CreateDeferredContext(0, &dc), "CreateDeferredContext"))
      return r;
   ID3D11Texture2D *rt = Tex(v, 8, 8, DXGI_FORMAT_R32G32B32A32_UINT, D3D11_BIND_RENDER_TARGET);
   ID3D11RenderTargetView *rtv = Rtv(v, rt);
   ID3D11VertexShader *vs = Vs(v, kFull);
   ID3D11PixelShader *ps = Ps(v, "cbuffer c { uint4 k; }; uint4 main(float4 p : SV_Position) : SV_Target { return k + uint4(p.xy, 0, 0); }\n");
   D3D11_BUFFER_DESC bd = { 16, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
   ID3D11Buffer *cb = NULL;
   if (!g_err.empty() || !ok(v.d->CreateBuffer(&bd, NULL, &cb), "CreateBuffer"))
      return r;
   Dev rec = { v.d, dc, v.level };
   const FLOAT none[4] = {};
   dc->ClearRenderTargetView(rtv, none);
   Full(rec, vs, ps, 8, 8);
   dc->OMSetRenderTargets(1, &rtv, NULL);
   dc->PSSetConstantBuffers(0, 1, &cb);
   for (UINT i = 0; i < 2; i++) {
      D3D11_MAPPED_SUBRESOURCE m;
      D3D11_RECT sc = { 0, 0, 8, 8 };
      if (!ok(dc->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m), "Map (deferred)"))
         return r;
      const UINT k[4] = { 100 + i, 200, 300, i };
      memcpy(m.pData, k, sizeof k);
      dc->Unmap(cb, 0);
      dc->RSSetScissorRects(1, &sc);
      D3D11_VIEWPORT vp = { 0, 0, i ? 4.0f : 8.0f, 8, 0, 1 };
      dc->RSSetViewports(1, &vp);
      dc->Draw(3, 0);
   }
   if (!ok(dc->FinishCommandList(FALSE, &list), "FinishCommandList"))
      return r;
   v.c->ExecuteCommandList(list, FALSE);
   ReadTex(v, rt, 16, r);
   return r;
}

static Words
Multisample(Dev &v)
{
   Words r;
   UINT q = 0;
   v.d->CheckMultisampleQualityLevels(DXGI_FORMAT_R8G8B8A8_UNORM, 4, &q);
   if (!q) {
      g_skip = "the device has no 4x multisampling";
      return r;
   }
   ID3D11Texture2D *t = Tex(v, 8, 8, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
                            NULL, 0, 4);
   ID3D11RenderTargetView *rtv = Rtv(v, t);
   ID3D11VertexShader *vs = Vs(v, "float4 main(uint i : SV_VertexID) : SV_Position { return float4(i == 1 ? 1 : -1, i == 2 ? -1 : 1, 0, 1); }\n");
   ID3D11PixelShader *ps = Ps(v, "float4 main() : SV_Target { return 1; }\n");
   if (!g_err.empty())
      return r;
   const FLOAT none[4] = {};
   v.c->ClearRenderTargetView(rtv, none);
   Full(v, vs, ps, 8, 8);
   v.c->OMSetRenderTargets(1, &rtv, NULL);
   v.c->Draw(3, 0);           /* half the target: the samples of its edge differ */
   v.c->ClearState();
   /* How many of the four are covered: which is the pattern's order. */
   return Pixels(v, 8, 8, "Texture2DMS<float4> t : register(t0); uint4 main(float4 p : SV_Position) : SV_Target {\n"
                          "   uint w, h, n; t.GetDimensions(w, h, n); uint c = 0;\n"
                          "   [loop] for (uint i = 0; i < n; i++) c += t.Load(int2(p.xy), i).x > 0.5;\n"
                          "   return uint4(w, h, n, c); }\n", { Srv(v, t) });
}

#include "fl11cases.h"

static const struct { const char *name; Words (*run)(Dev &); } kCases[] = {
   { "event query", Event },
   { "timestamps", Timestamps },
   { "occlusion", Occlusion },
   { "occlusion, crossing", OcclusionCrossing },
   { "pipeline statistics", Statistics },
   { "format answers", FormatAnswers },
   { "BC6H and BC7", BcBlocks },
   { "Gather", Gather },
   { "GatherCmp", GatherCmp },
   { "CalculateLevelOfDetail", Lod },
   { "f32tof16, f16tof32", Half },
   { "switch", SwitchPs },
   { "indexed arrays", Indexed },
   { "compute: switch, half, Gather", ComputeToo },
   { "buffers in vertex and pixel shaders", VertexPulling },
   { "pixel shader UAVs", PixelUavs },
   { "UAVs without a target, then a draw", WriteThenDraw },
   { "ClearView", ClearViews },
   { "ClearView of a depth view", ClearDepthView },
   { "depth from a pixel shader", DepthOut },
   { "deferred context", Deferred },
   { "multisample load", Multisample },
   FL11_CASES
};

static HRESULT
Create(const char *what, Dev *v)
{
   static const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                               D3D_FEATURE_LEVEL_10_0 };
   if (_stricmp(what, "warp") == 0)
      return D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, levels, ARRAYSIZE(levels),
                               D3D11_SDK_VERSION, &v->d, &v->level, &v->c);
   if (_stricmp(what, "hw") == 0) {
      IDXGIFactory1 *fac = NULL;
      IDXGIAdapter1 *a = NULL, *pick = NULL;
      HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void **)&fac);
      if (FAILED(hr))
         return hr;
      for (UINT i = 0; fac->EnumAdapters1(i, &a) == S_OK; i++) {
         DXGI_ADAPTER_DESC1 d;
         a->GetDesc1(&d);
         printf("adapter %u: %ls\n", i, d.Description);
         if (!pick && wcsstr(d.Description, L"Mali"))
            pick = a;
         else
            a->Release();
      }
      fac->Release();
      if (!pick) {
         printf("no adapter named Mali\n");
         return E_FAIL;
      }
      hr = D3D11CreateDevice(pick, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, levels, ARRAYSIZE(levels),
                             D3D11_SDK_VERSION, &v->d, &v->level, &v->c);
      pick->Release();
      return hr;
   }
   HMODULE m = LoadLibraryA(what);
   if (!m) {
      printf("cannot load %s (%lu)\n", what, GetLastError());
      return E_FAIL;
   }
   return D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_SOFTWARE, m, 0, levels, ARRAYSIZE(levels),
                            D3D11_SDK_VERSION, &v->d, &v->level, &v->c);
}

int
main(int argc, char **argv)
{
   const char *what = argc > 1 ? argv[1] : "hw";
   std::vector<std::string> only, known;
   bool formats = false, list = false, all = false;
   int fails = 0;
   Dev dut = {}, ref = {};

   setvbuf(stdout, NULL, _IONBF, 0);
   for (int i = 2; i < argc; i++) {
      g_nocheck |= !strcmp(argv[i], "nocheck");
      formats |= !strcmp(argv[i], "formats");
      list |= !strcmp(argv[i], "list");
      all |= !strcmp(argv[i], "all");
      if (!strncmp(argv[i], "only=", 5))
         only.push_back(argv[i] + 5);
      if (!strncmp(argv[i], "known=", 6))
         known.push_back(argv[i] + 6);
   }
   HRESULT hr = Create(what, &dut);
   if (FAILED(hr)) {
      printf("FAIL D3D11CreateDevice: hr=0x%08lx\n", (unsigned long)hr);
      return 1;
   }
   printf("feature level %u_%u\n", dut.level >> 12, dut.level >> 8 & 15);
   if (dut.level < D3D_FEATURE_LEVEL_11_0) {
      printf("not at 11_0 (UmdCompute 1, UmdD3D11Fixes not 0, and this program named d3d11gaps.exe?)\n");
      return 3;
   }
   if (FAILED(Create("warp", &ref))) {
      printf("FAIL no WARP device to compare with\n");
      return 1;
   }
   if (formats) {
      ListFormats(dut, ref);
      Requirements(dut);
   }

   for (auto &c : kCases) {
      if (!only.empty() && std::none_of(only.begin(), only.end(), [&](const std::string &o) {
             return strstr(c.name, o.c_str()) != NULL; }))
         continue;
      printf("---- %s\n", c.name);
      g_err.clear();
      g_skip = NULL;
      Words want = c.run(ref);
      if (!g_err.empty() || want.empty()) {
         printf("FAIL %s: on WARP: %s\n", c.name, g_err.c_str());
         fails++;
         continue;
      }
      Words got = c.run(dut);
      const bool expected = std::find(known.begin(), known.end(), c.name) != known.end();
      if (g_skip) {
         printf("SKIP %s: %s\n", c.name, g_skip);
         continue;
      }
      if (!g_err.empty()) {
         printf("FAIL %s: %s\n", c.name, g_err.c_str());
         fails++;
         dut.c->ClearState();
         continue;
      }
      UINT bad = 0, at = 0;
      for (UINT i = 0; i < want.size(); i++)
         if (i >= got.size() || got[i] != want[i])
            if (!bad++)
               at = i;
      if (g_nocheck)
         printf("RUN  %s: %u of %u words as WARP's\n", c.name, (unsigned)want.size() - bad, (unsigned)want.size());
      else if (bad) {
         printf("%s %s: %u of %u words, first %u: 0x%08x, WARP 0x%08x\n", expected ? "KNOWN" : "FAIL", c.name, bad,
                (unsigned)want.size(), at, at < got.size() ? got[at] : 0, want[at]);
         for (UINT i = at, n = 0; i < want.size() && i < got.size() && (all || n < 12); i++)
            if (got[i] != want[i]) {
               printf("     word %u: 0x%08x, WARP 0x%08x\n", i, got[i], want[i]);
               n++;
            }
         fails += !expected;
      } else
         printf("PASS %s (%u words)\n", c.name, (unsigned)want.size());
   }

   hr = dut.d->GetDeviceRemovedReason();
   if (hr != S_OK) {
      printf("FAIL the device was removed: 0x%08lx\n", (unsigned long)hr);
      fails++;
   }
   printf("done, %d failed\n", fails);
   return fails && !list ? 1 : 0;
}
