/*
 * cstest - shader model 5 compute shaders, unordered access views and
 * dispatches: the same shaders on the driver and on WARP, the memory they
 * leave compared (mesa-patches/0120 to 0124, docs/D3D11-FL11.md).
 *
 *   cstest <umd.dll | hw | warp> [nocheck] [off] [all] [only=<text>]
 *
 *   umd.dll  D3D_DRIVER_TYPE_SOFTWARE with that DLL (CI: softpipe, or
 *            Panfrost on the emulated kernel driver with MALIKM_FAKE)
 *   hw       the adapter whose description names the Mali
 *   warp     WARP against itself
 *   nocheck  run everything, compare nothing (MALIKM_FAKE: nothing executes
 *            the jobs)
 *   off      UmdCompute is 0: exit 0 when no compute shader can be made
 *   all      also what a driver may refuse without UmdD3D11Fixes 32: groups
 *            of more than 256 threads, half floats, Gather, a switch
 *   only=    the cases whose name has this text
 *
 * maliumd gives feature level 11_0 with compute shaders to a process named
 * cstest.exe when UmdCompute is 1, so the program must keep its name.
 *
 * Prints "feature level X_Y", a PASS or FAIL line a case, a REFUSED line
 * for each shader the driver says it does not take, "done". Exit 0 all
 * passed, 1 a case failed, 3 not at 11_0 or no compute shaders.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <map>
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
Compile(const char *src, const char *target = "cs_5_0", UINT flags = 0)
{
   ID3DBlob *code = NULL, *err = NULL;
   HRESULT hr = D3DCompile(src, strlen(src), "t", NULL, NULL, "main", target, flags, 0, &code, &err);
   if (FAILED(hr)) {
      printf("HLSL: %s\n", err ? (const char *)err->GetBufferPointer() : "?");
      ok(hr, "D3DCompile");
      return NULL;
   }
   return code;
}

static ID3D11ComputeShader *
Cs(Dev &v, const char *src)
{
   ID3DBlob *b = Compile(src);
   ID3D11ComputeShader *cs = NULL;
   if (b) {
      ok(v.d->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), NULL, &cs),
         "CreateComputeShader");
      b->Release();
   }
   return cs;
}

enum { RAW = 1, STRUCTURED = 2, TYPED = 4, ARGS = 8 };

static ID3D11Buffer *
Buf(Dev &v, UINT bytes, int kind, UINT stride = 0, const void *init = NULL)
{
   D3D11_BUFFER_DESC d = {};
   d.ByteWidth = bytes;
   d.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
   if (kind & RAW)
      d.MiscFlags |= D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
   if (kind & ARGS)
      d.MiscFlags |= D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
   if (kind & STRUCTURED) {
      d.MiscFlags |= D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
      d.StructureByteStride = stride;
   }
   std::vector<BYTE> zero(bytes);
   D3D11_SUBRESOURCE_DATA s = { init ? init : zero.data(), 0, 0 };
   ID3D11Buffer *b = NULL;
   ok(v.d->CreateBuffer(&d, &s, &b), "CreateBuffer");
   return b;
}

static ID3D11UnorderedAccessView *
BufUav(Dev &v, ID3D11Buffer *b, DXGI_FORMAT f, UINT first, UINT num, UINT flags = 0)
{
   D3D11_UNORDERED_ACCESS_VIEW_DESC d = {};
   d.Format = f;
   d.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
   d.Buffer.FirstElement = first;
   d.Buffer.NumElements = num;
   d.Buffer.Flags = flags;
   ID3D11UnorderedAccessView *u = NULL;
   if (b)
      ok(v.d->CreateUnorderedAccessView(b, &d, &u), "CreateUnorderedAccessView (buffer)");
   return u;
}

static ID3D11UnorderedAccessView *
RawUav(Dev &v, ID3D11Buffer *b, UINT first, UINT num)
{
   return BufUav(v, b, DXGI_FORMAT_R32_TYPELESS, first, num, D3D11_BUFFER_UAV_FLAG_RAW);
}

static ID3D11ShaderResourceView *
BufSrv(Dev &v, ID3D11Buffer *b, DXGI_FORMAT f, UINT first, UINT num, bool raw = false)
{
   D3D11_SHADER_RESOURCE_VIEW_DESC d = {};
   d.Format = f;
   d.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
   d.BufferEx.FirstElement = first;
   d.BufferEx.NumElements = num;
   d.BufferEx.Flags = raw ? D3D11_BUFFEREX_SRV_FLAG_RAW : 0;
   ID3D11ShaderResourceView *s = NULL;
   if (b)
      ok(v.d->CreateShaderResourceView(b, &d, &s), "CreateShaderResourceView (buffer)");
   return s;
}

static Words
Read(Dev &v, ID3D11Buffer *b)
{
   Words w;
   if (!b)
      return w;
   D3D11_BUFFER_DESC d;
   b->GetDesc(&d);
   d.Usage = D3D11_USAGE_STAGING;
   d.BindFlags = d.MiscFlags = 0;
   d.StructureByteStride = 0;
   d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
   ID3D11Buffer *s = NULL;
   if (!ok(v.d->CreateBuffer(&d, NULL, &s), "CreateBuffer (staging)"))
      return w;
   v.c->CopyResource(s, b);
   D3D11_MAPPED_SUBRESOURCE m;
   if (ok(v.c->Map(s, 0, D3D11_MAP_READ, 0, &m), "Map")) {
      w.assign((const UINT *)m.pData, (const UINT *)m.pData + d.ByteWidth / 4);
      v.c->Unmap(s, 0);
   }
   s->Release();
   return w;
}

/* Every texel of one subresource, in words, rows packed. */
static void
ReadTex(Dev &v, ID3D11Resource *staging, UINT sub, UINT row_bytes, UINT rows, UINT slices, Words &w)
{
   D3D11_MAPPED_SUBRESOURCE m;
   if (!ok(v.c->Map(staging, sub, D3D11_MAP_READ, 0, &m), "Map (texture)"))
      return;
   for (UINT z = 0; z < slices; z++)
      for (UINT y = 0; y < rows; y++) {
         const UINT *p = (const UINT *)((const BYTE *)m.pData + z * m.DepthPitch + y * m.RowPitch);
         w.insert(w.end(), p, p + row_bytes / 4);
      }
   v.c->Unmap(staging, sub);
}

struct Tex2 {
   ID3D11Texture2D *t;
   UINT w, h, mips, slices, bpp;
};

static Tex2
Tex(Dev &v, UINT w, UINT h, DXGI_FORMAT f, UINT bpp, UINT mips = 1, UINT slices = 1,
    UINT bind = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, const UINT *init = NULL)
{
   Tex2 t = { NULL, w, h, mips, slices, bpp };
   D3D11_TEXTURE2D_DESC d = {};
   d.Width = w; d.Height = h; d.MipLevels = mips; d.ArraySize = slices; d.Format = f;
   d.SampleDesc.Count = 1; d.BindFlags = bind;
   std::vector<UINT> zero(w * h * 4);
   std::vector<D3D11_SUBRESOURCE_DATA> s(mips * slices);
   for (UINT i = 0; i < s.size(); i++) {
      s[i].pSysMem = init ? init + i * w * h : zero.data();
      s[i].SysMemPitch = w * bpp;
      s[i].SysMemSlicePitch = 0;
   }
   ok(v.d->CreateTexture2D(&d, s.data(), &t.t), "CreateTexture2D");
   return t;
}

static Words
Read(Dev &v, Tex2 &t)
{
   Words w;
   if (!t.t)
      return w;
   D3D11_TEXTURE2D_DESC d;
   t.t->GetDesc(&d);
   d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.MiscFlags = 0;
   d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
   ID3D11Texture2D *s = NULL;
   if (!ok(v.d->CreateTexture2D(&d, NULL, &s), "CreateTexture2D (staging)"))
      return w;
   v.c->CopyResource(s, t.t);
   for (UINT a = 0; a < t.slices; a++)
      for (UINT l = 0; l < t.mips; l++)
         ReadTex(v, s, D3D11CalcSubresource(l, a, t.mips), std::max(t.w >> l, 1u) * t.bpp,
                 std::max(t.h >> l, 1u), 1, w);
   s->Release();
   return w;
}

static ID3D11UnorderedAccessView *
TexUav(Dev &v, Tex2 &t, DXGI_FORMAT f, UINT level = 0, int slice = -1, UINT num = 1)
{
   D3D11_UNORDERED_ACCESS_VIEW_DESC d = {};
   d.Format = f;
   if (slice < 0) {
      d.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
      d.Texture2D.MipSlice = level;
   } else {
      d.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY;
      d.Texture2DArray.MipSlice = level;
      d.Texture2DArray.FirstArraySlice = slice;
      d.Texture2DArray.ArraySize = num;
   }
   ID3D11UnorderedAccessView *u = NULL;
   if (t.t)
      ok(v.d->CreateUnorderedAccessView(t.t, &d, &u), "CreateUnorderedAccessView (texture)");
   return u;
}

static void
Bind(Dev &v, ID3D11ComputeShader *cs, std::vector<ID3D11UnorderedAccessView *> u,
     std::vector<ID3D11ShaderResourceView *> t = {}, const UINT *counts = NULL)
{
   v.c->CSSetShader(cs, NULL, 0);
   if (!u.empty())
      v.c->CSSetUnorderedAccessViews(0, (UINT)u.size(), u.data(), counts);
   if (!t.empty())
      v.c->CSSetShaderResources(0, (UINT)t.size(), t.data());
}

static void
Run(Dev &v, ID3D11ComputeShader *cs, std::vector<ID3D11UnorderedAccessView *> u,
    std::vector<ID3D11ShaderResourceView *> t, UINT x, UINT y = 1, UINT z = 1)
{
   if (!cs || !g_err.empty())
      return;
   Bind(v, cs, u, t);
   v.c->Dispatch(x, y, z);
   v.c->ClearState();
}

static void
Append(Words &a, const Words &b)
{
   a.insert(a.end(), b.begin(), b.end());
}

static Words
Pattern(UINT n, UINT mul = 0x01010101, UINT add = 7)
{
   Words w(n);
   for (UINT i = 0; i < n; i++)
      w[i] = i * mul + add;
   return w;
}

/* --------------------------------------------------------------- cases */

static Words
Ids(Dev &v)
{
   ID3D11Buffer *o = Buf(v, 72 * 16 * 2, RAW);
   Run(v, Cs(v, "RWByteAddressBuffer o : register(u0);\n"
                "[numthreads(3, 2, 2)] void main(uint3 d : SV_DispatchThreadID, uint3 g : SV_GroupID,\n"
                "   uint3 l : SV_GroupThreadID, uint f : SV_GroupIndex) {\n"
                "   uint i = (g.y * 2 + g.x) * 12 + f;\n"
                "   o.Store4(i * 32, uint4(d, f)); o.Store4(i * 32 + 16, uint4(g, l.x + l.y * 16 + l.z * 256)); }\n"),
       { RawUav(v, o, 0, 72 * 8) }, {}, 2, 3);
   return Read(v, o);
}

static Words
RawViews(Dev &v)
{
   Words in = Pattern(64);
   ID3D11Buffer *a = Buf(v, 256, RAW, 0, in.data()), *o = Buf(v, 256, RAW);
   /* views that start at an element which is a multiple of 4 words */
   Run(v, Cs(v, "ByteAddressBuffer a : register(t0); RWByteAddressBuffer o : register(u0);\n"
                "[numthreads(4, 1, 1)] void main(uint i : SV_DispatchThreadID) {\n"
                "   uint n, m; a.GetDimensions(n); o.GetDimensions(m);\n"
                "   if (i < 4) o.Store3(i * 12, a.Load3(i * 8 + 4));\n"
                "   else if (i == 4) o.Store2(64, uint2(n, m));\n"
                "   else o.Store(80 + i * 4, a.Load(200 + i * 4)); }\n"),    /* past the end */
       { RawUav(v, o, 8, 48) }, { BufSrv(v, a, DXGI_FORMAT_R32_TYPELESS, 16, 40, true) }, 2);
   return Read(v, o);
}

static Words
StructuredViews(Dev &v)
{
   Words in = Pattern(7 * 12, 3, 1);
   ID3D11Buffer *a = Buf(v, 28 * 12, STRUCTURED, 28, in.data()), *o = Buf(v, 20 * 16, STRUCTURED, 20);
   Run(v, Cs(v, "struct A { uint2 p; float3 q; uint r[2]; }; struct B { uint r1; float3 q; uint n; };\n"
                "StructuredBuffer<A> a : register(t0); RWStructuredBuffer<B> o : register(u0);\n"
                "[numthreads(4, 1, 1)] void main(uint i : SV_DispatchThreadID) {\n"
                "   uint n, s; a.GetDimensions(n, s);\n"
                "   B b; b.r1 = a[i].r[i & 1] + a[7 - i].p.y; b.q = a[i].q.zxy; b.n = n * 256 + s;\n"
                "   o[i] = b; }\n"),
       { BufUav(v, o, DXGI_FORMAT_UNKNOWN, 3, 8) }, { BufSrv(v, a, DXGI_FORMAT_UNKNOWN, 2, 9) }, 2);
   return Read(v, o);
}

static Words
TypedBuffers(Dev &v)
{
   Words r;
   ID3D11Buffer *a = Buf(v, 256, TYPED), *b = Buf(v, 256, TYPED), *c = Buf(v, 256, TYPED),
                *d = Buf(v, 256, TYPED);
   ID3D11ComputeShader *cs =
      Cs(v, "RWBuffer<uint> a : register(u0); RWBuffer<unorm float4> b : register(u1);\n"
            "RWBuffer<float4> c : register(u2); RWBuffer<int2> d : register(u3);\n"
            "[numthreads(8, 1, 1)] void main(uint i : SV_DispatchThreadID) {\n"
            "   uint n; b.GetDimensions(n);\n"
            "   a[i] = i * 3 + n; b[i] = float4(i / 15.0, 1, 0, 0.2); c[i] = float4(i, -0.5, 2, i * 0.25);\n"
            "   d[i] = int2(-(int)i, i * 1000); }\n");
   /* firsts that are not multiples of 64 bytes */
   Run(v, cs, { BufUav(v, a, DXGI_FORMAT_R32_UINT, 3, 20), BufUav(v, b, DXGI_FORMAT_R8G8B8A8_UNORM, 5, 14),
                BufUav(v, c, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, 16), BufUav(v, d, DXGI_FORMAT_R16G16_SINT, 17, 16) },
       {}, 2);
   for (ID3D11Buffer *x : { a, b, c, d })
      Append(r, Read(v, x));
   /* and a typed load of what was stored */
   ID3D11Buffer *e = Buf(v, 64, TYPED);
   Run(v, Cs(v, "RWBuffer<uint> a : register(u0); RWBuffer<uint> e : register(u1); Buffer<float4> b : register(t0);\n"
                "[numthreads(8, 1, 1)] void main(uint i : SV_DispatchThreadID) {\n"
                "   e[i] = a[7 - i]; e[i + 8] = (uint)(b[i].x * 15.0 + 0.5) + a[100]; }\n"),
       { BufUav(v, a, DXGI_FORMAT_R32_UINT, 3, 20), BufUav(v, e, DXGI_FORMAT_R32_UINT, 0, 16) },
       { BufSrv(v, b, DXGI_FORMAT_R8G8B8A8_UNORM, 5, 14) }, 1);
   Append(r, Read(v, e));
   return r;
}

static Words
Textures(Dev &v)
{
   Words r;
   static const struct { DXGI_FORMAT f; UINT bpp; const char *type, *value; } fmts[] = {
      { DXGI_FORMAT_R8G8B8A8_UNORM, 4, "unorm float4", "float4(p.x / 51.0, p.y / 51.0, 0.6, 1)" },
      { DXGI_FORMAT_R32_FLOAT, 4, "float", "p.x + p.y * 0.125" },
      { DXGI_FORMAT_R32G32B32A32_UINT, 16, "uint4", "uint4(p, 0xffffffff, p.x * p.y)" },
      { DXGI_FORMAT_R16G16_SINT, 4, "int2", "int2(p.x - 7, -(int)p.y)" },
      { DXGI_FORMAT_R16G16B16A16_FLOAT, 8, "float4", "float4(p.x, p.y * 0.5, -1, 0.25)" },
      { DXGI_FORMAT_R10G10B10A2_UNORM, 4, "unorm float4", "float4(p.x / 1023.0, 1, p.y / 1023.0, 1)" },
      { DXGI_FORMAT_R11G11B10_FLOAT, 4, "float3", "float3(p.x, p.y * 0.5, 4)" },
   };
   for (auto &f : fmts) {
      char src[500];
      Tex2 t = Tex(v, 13, 9, f.f, f.bpp, 2);
      snprintf(src, sizeof src, "RWTexture2D<%s> o : register(u0);\n"
               "[numthreads(4, 4, 1)] void main(uint2 p : SV_DispatchThreadID) { o[p] = %s; }\n", f.type, f.value);
      ID3D11ComputeShader *cs = Cs(v, src);
      Run(v, cs, { TexUav(v, t, f.f) }, {}, 4, 3);
      Run(v, cs, { TexUav(v, t, f.f, 1) }, {}, 1);      /* a part of level 1 */
      Append(r, Read(v, t));
   }
   return r;
}

static Words
TextureKinds(Dev &v)
{
   Words r;
   /* read, change, write R32 texels; slices 1 and 2 of 4 as an array; one
    * slice of an array as RWTexture2D's one-slice array */
   Words in = Pattern(16 * 8 * 4, 5, 0);
   Tex2 t = Tex(v, 16, 8, DXGI_FORMAT_R32_UINT, 4, 1, 4,
                D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, in.data());
   Run(v, Cs(v, "RWTexture2DArray<uint> o : register(u0);\n"
                "[numthreads(8, 8, 2)] void main(uint3 p : SV_DispatchThreadID) {\n"
                "   uint w, h, s; o.GetDimensions(w, h, s);\n"
                "   o[p] = o[p] * 2 + w * 1000000 + h * 10000 + s * 100; }\n"),
       { TexUav(v, t, DXGI_FORMAT_R32_UINT, 0, 1, 2) }, {}, 2);
   Append(r, Read(v, t));

   D3D11_TEXTURE3D_DESC d3 = {};
   d3.Width = 8; d3.Height = 4; d3.Depth = 6; d3.MipLevels = 1; d3.Format = DXGI_FORMAT_R32_UINT;
   d3.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
   ID3D11Texture3D *t3 = NULL, *s3 = NULL;
   std::vector<UINT> zero(8 * 4 * 6);
   D3D11_SUBRESOURCE_DATA sd = { zero.data(), 32, 128 };
   ok(v.d->CreateTexture3D(&d3, &sd, &t3), "CreateTexture3D");
   ID3D11UnorderedAccessView *u3 = NULL;
   if (t3)
      ok(v.d->CreateUnorderedAccessView(t3, NULL, &u3), "CreateUnorderedAccessView (3D)");
   Run(v, Cs(v, "RWTexture3D<uint> o : register(u0);\n"
                "[numthreads(4, 4, 3)] void main(uint3 p : SV_DispatchThreadID) { o[p] = p.x + p.y * 16 + p.z * 256 + 1; }\n"),
       { u3 }, {}, 2, 1, 2);
   d3.Usage = D3D11_USAGE_STAGING; d3.BindFlags = 0; d3.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
   if (t3 && ok(v.d->CreateTexture3D(&d3, NULL, &s3), "CreateTexture3D (staging)")) {
      v.c->CopyResource(s3, t3);
      ReadTex(v, s3, 0, 32, 4, 6, r);
   }

   D3D11_TEXTURE1D_DESC d1 = {};
   d1.Width = 32; d1.MipLevels = 1; d1.ArraySize = 1; d1.Format = DXGI_FORMAT_R32_FLOAT;
   d1.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
   ID3D11Texture1D *t1 = NULL, *s1 = NULL;
   D3D11_SUBRESOURCE_DATA s1d = { zero.data(), 128, 0 };
   ok(v.d->CreateTexture1D(&d1, &s1d, &t1), "CreateTexture1D");
   ID3D11UnorderedAccessView *u1 = NULL;
   if (t1)
      ok(v.d->CreateUnorderedAccessView(t1, NULL, &u1), "CreateUnorderedAccessView (1D)");
   Run(v, Cs(v, "RWTexture1D<float> o : register(u0);\n"
                "[numthreads(16, 1, 1)] void main(uint p : SV_DispatchThreadID) { o[p] = p * 0.5; }\n"), { u1 }, {}, 2);
   d1.Usage = D3D11_USAGE_STAGING; d1.BindFlags = 0; d1.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
   if (t1 && ok(v.d->CreateTexture1D(&d1, NULL, &s1), "CreateTexture1D (staging)")) {
      v.c->CopyResource(s1, t1);
      ReadTex(v, s1, 0, 128, 1, 1, r);
   }
   return r;
}

static Words
Atomics(Dev &v)
{
   Words r;
   ID3D11Buffer *a = Buf(v, 64, RAW), *b = Buf(v, 64, STRUCTURED, 8), *o = Buf(v, 64 * 4, RAW);
   Tex2 t = Tex(v, 4, 4, DXGI_FORMAT_R32_UINT, 4);
   UINT minus1[4] = { 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff };
   v.c->ClearUnorderedAccessViewUint(RawUav(v, a, 12, 4), minus1);
   Run(v, Cs(v, "RWByteAddressBuffer a : register(u0); RWStructuredBuffer<uint2> b : register(u1);\n"
                "RWTexture2D<uint> t : register(u2); RWByteAddressBuffer o : register(u3);\n"
                "groupshared uint g; groupshared int gi[2];\n"
                "[numthreads(8, 4, 1)] void main(uint3 d : SV_DispatchThreadID, uint f : SV_GroupIndex) {\n"
                "   uint i = d.y * 16 + d.x, x;\n"
                "   a.InterlockedAdd(0, i); a.InterlockedMax(4, i); a.InterlockedOr(8, 1u << (i & 31));\n"
                "   a.InterlockedXor(12, i * 0x101); a.InterlockedMin(48, i + 5); a.InterlockedAnd(52, ~(1u << (i & 31)));\n"
                "   a.InterlockedAdd(16, 1, x); o.InterlockedAdd(x * 4, 1);\n"       /* every ticket once */
                "   a.InterlockedCompareExchange(20, 0, 9, x); if (x == 0) a.InterlockedAdd(24, 1);\n"
                "   a.InterlockedExchange(28, 7, x); a.InterlockedAdd(32, x == 0);\n"
                "   InterlockedAdd(b[i & 3].y, i); InterlockedMax(b[i & 3].x, i);\n"
                "   InterlockedAdd(t[uint2(i & 3, 2)], i, x); InterlockedMax(t[uint2(1, 3)], i);\n"
                "   InterlockedAdd(t[uint2(40, i)], 1);\n"
                "   if (f == 0) { g = 0; gi[1] = 100; }\n"
                "   GroupMemoryBarrierWithGroupSync();\n"
                "   InterlockedAdd(g, f); InterlockedMin(gi[1], -(int)f);\n"
                "   GroupMemoryBarrierWithGroupSync();\n"
                "   if (f == 0) { a.InterlockedAdd(36, g); a.InterlockedAdd(40, (uint)gi[1]); } }\n"),
       { RawUav(v, a, 0, 16), BufUav(v, b, DXGI_FORMAT_UNKNOWN, 0, 8), TexUav(v, t, DXGI_FORMAT_R32_UINT),
         RawUav(v, o, 0, 64) }, {}, 2);
   Append(r, Read(v, a));
   Append(r, Read(v, b));
   Append(r, Read(v, t));
   Append(r, Read(v, o));
   return r;
}

static Words
AppendConsume(Dev &v)
{
   Words r;
   ID3D11Buffer *a = Buf(v, 256, STRUCTURED, 4), *b = Buf(v, 256, STRUCTURED, 4), *c = Buf(v, 16, RAW);
   ID3D11UnorderedAccessView *ua = BufUav(v, a, DXGI_FORMAT_UNKNOWN, 0, 64, D3D11_BUFFER_UAV_FLAG_APPEND),
                             *ub = BufUav(v, b, DXGI_FORMAT_UNKNOWN, 0, 64, D3D11_BUFFER_UAV_FLAG_COUNTER);
   ID3D11ComputeShader *app = Cs(v, "AppendStructuredBuffer<uint> a : register(u0);\n"
      "[numthreads(8, 1, 1)] void main(uint i : SV_DispatchThreadID) { if (i % 3) a.Append(i + 100); }\n");
   ID3D11ComputeShader *con = Cs(v, "ConsumeStructuredBuffer<uint> a : register(u0); RWStructuredBuffer<uint> b : register(u1);\n"
      "[numthreads(4, 1, 1)] void main(uint i : SV_DispatchThreadID) { b[b.IncrementCounter()] = a.Consume() * 2; }\n");
   if (!app || !con || !ua || !ub)
      return r;
   UINT start[2] = { 2, 0 }, keep[2] = { (UINT)-1, 5 };
   Bind(v, app, { ua }, {}, start);
   v.c->Dispatch(3, 1, 1);
   v.c->ClearState();
   v.c->CopyStructureCount(c, 4, ua);
   Words x = Read(v, a);
   if (x.size() == 64)
      std::sort(x.begin() + 2, x.begin() + 18);
   Append(r, x);
   Bind(v, con, { ua, ub }, {}, keep);
   v.c->Dispatch(2, 1, 1);
   v.c->ClearState();
   v.c->CopyStructureCount(c, 8, ua);
   v.c->CopyStructureCount(c, 12, ub);
   x = Read(v, b);
   /* which eight were consumed depends on the order they were appended in */
   for (UINT i = 0; i < x.size(); i++)
      x[i] = x[i] != 0;
   Append(r, x);
   Append(r, Read(v, c));
   return r;
}

static Words
GroupShared(Dev &v)
{
   Words in = Pattern(256, 7, 3);
   ID3D11Buffer *a = Buf(v, 1024, RAW, 0, in.data()), *o = Buf(v, 1024, STRUCTURED, 8);
   Run(v, Cs(v, "ByteAddressBuffer a : register(t0); RWStructuredBuffer<uint2> o : register(u0);\n"
                "struct S { uint v; float3 w; }; groupshared S s[64]; groupshared uint sum[64];\n"
                "[numthreads(8, 8, 1)] void main(uint3 g : SV_GroupID, uint f : SV_GroupIndex) {\n"
                "   s[f].v = a.Load((g.x * 64 + f) * 4); s[f].w = float3(f, 1, 2);\n"
                "   GroupMemoryBarrierWithGroupSync();\n"
                "   sum[f] = s[f].v;\n"
                "   GroupMemoryBarrierWithGroupSync();\n"
                "   for (uint d = 32; d; d >>= 1) {\n"
                "      if (f < d) sum[f] += sum[f + d];\n"
                "      GroupMemoryBarrierWithGroupSync();\n"
                "   }\n"
                "   o[g.x * 64 + f] = uint2(s[63 - f].v + (uint)s[63 - f].w.x, sum[0]); }\n"),
       { BufUav(v, o, DXGI_FORMAT_UNKNOWN, 0, 128) }, { BufSrv(v, a, DXGI_FORMAT_R32_TYPELESS, 0, 256, true) }, 2);
   return Read(v, o);
}

static Words
Sampling(Dev &v)
{
   Words in = Pattern(8 * 8 * 4, 0x00030507, 0xff000000), r;
   Tex2 t = Tex(v, 8, 8, DXGI_FORMAT_R8G8B8A8_UNORM, 4, 4, 1, D3D11_BIND_SHADER_RESOURCE, in.data());
   ID3D11ShaderResourceView *s = NULL;
   if (t.t)
      ok(v.d->CreateShaderResourceView(t.t, NULL, &s), "CreateShaderResourceView");
   D3D11_SAMPLER_DESC sd = {};
   sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
   sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
   sd.MaxLOD = D3D11_FLOAT32_MAX;
   ID3D11SamplerState *samp = NULL;
   ok(v.d->CreateSamplerState(&sd, &samp), "CreateSamplerState");
   ID3D11Buffer *o = Buf(v, 64 * 16, RAW);
   ID3D11ComputeShader *cs =
      Cs(v, "Texture2D<float4> t : register(t0); SamplerState s : register(s0); RWByteAddressBuffer o : register(u0);\n"
            "uint pack(float4 c) { uint4 u = (uint4)(c * 255.0 + 0.5); return u.x | u.y << 8 | u.z << 16 | u.w << 24; }\n"
            "[numthreads(8, 8, 1)] void main(uint3 d : SV_DispatchThreadID) {\n"
            "   uint i = d.y * 8 + d.x, w, h, l; t.GetDimensions(i & 3, w, h, l);\n"
            "   o.Store4(i * 16, uint4(pack(t.SampleLevel(s, (d.xy + 0.5) / 8.0 + 1.0, 0)),\n"
            "      pack(t.Load(int3(d.xy >> 1, 1))), pack(t.SampleLevel(s, (d.xy + 0.5) / 8.0, 2)), w | h << 8 | l << 16)); }\n");
   if (cs && g_err.empty()) {
      Bind(v, cs, { RawUav(v, o, 0, 256) }, { s });
      v.c->CSSetSamplers(0, 1, &samp);
      v.c->Dispatch(1, 1, 1);
      v.c->ClearState();
   }
   return Read(v, o);
}

static Words
ControlFlow(Dev &v)
{
   Words k = Pattern(64, 11, 2);
   D3D11_BUFFER_DESC d = { 256, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
   D3D11_SUBRESOURCE_DATA sd = { k.data(), 0, 0 };
   ID3D11Buffer *cb = NULL, *o = Buf(v, 64 * 8, RAW);
   ok(v.d->CreateBuffer(&d, &sd, &cb), "CreateBuffer (constants)");
   ID3D11ComputeShader *cs =
      Cs(v, "cbuffer C : register(b1) { uint4 k[16]; }; RWByteAddressBuffer o : register(u0);\n"
            "static const uint tab[8] = { 3, 1, 4, 1, 5, 9, 2, 6 };\n"
            "[numthreads(8, 8, 1)] void main(uint i : SV_GroupIndex, uint3 g : SV_GroupThreadID) {\n"
            "   uint x[8]; uint j; for (j = 0; j < 8; j++) x[j] = tab[(i + j) & 7] * j;\n"
            "   x[g.x] = 1000 + k[g.y][g.x & 3]; x[(g.x + g.y) & 7] += tab[g.y];\n"
            "   uint n = 0, c = i * 27 + 1;\n"
            "   [loop] while (c != 1 && n < 60) { if (c & 1) c = c * 3 + 1; else c >>= 1; n++; if (n == 50) break; }\n"
            "   if (g.y == 7) { o.Store2(i * 8, uint2(n, 77)); return; }\n"
            "   uint s = 0; for (j = 0; j < 8; j++) { if (j == g.x) continue; s = s * 3 + x[j]; }\n"
            "   o.Store2(i * 8, uint2(n, s + (uint)(-(int)i) / 3 + i % 5)); }\n");
   if (cs && g_err.empty()) {
      Bind(v, cs, { RawUav(v, o, 0, 128) });
      v.c->CSSetConstantBuffers(1, 1, &cb);
      v.c->Dispatch(1, 1, 1);
      v.c->ClearState();
   }
   return Read(v, o);
}

static Words
Indirect(Dev &v)
{
   Words r;
   ID3D11Buffer *args = Buf(v, 64, RAW | ARGS), *o = Buf(v, 64, RAW);
   Run(v, Cs(v, "RWByteAddressBuffer a : register(u0);\n"
                "[numthreads(1, 1, 1)] void main() { a.Store3(20, uint3(3, 2, 2)); a.Store3(32, uint3(4, 0, 1)); }\n"),
       { RawUav(v, args, 0, 16) }, {}, 1);
   ID3D11ComputeShader *cs = Cs(v, "RWByteAddressBuffer o : register(u0);\n"
      "[numthreads(2, 1, 1)] void main(uint3 g : SV_GroupID) { o.InterlockedAdd(0, 1); o.InterlockedMax(4, g.x);\n"
      "   o.InterlockedMax(8, g.y); o.InterlockedMax(12, g.z); }\n");
   if (cs && g_err.empty()) {
      Bind(v, cs, { RawUav(v, o, 0, 16) });
      v.c->DispatchIndirect(args, 20);
      v.c->DispatchIndirect(args, 32);     /* no groups in y */
      v.c->Dispatch(0, 1, 1);
      v.c->ClearState();
   }
   Append(r, Read(v, args));
   Append(r, Read(v, o));
   return r;
}

static Words
Clears(Dev &v)
{
   Words r;
   ID3D11Buffer *a = Buf(v, 128, RAW), *b = Buf(v, 120, STRUCTURED, 12), *c = Buf(v, 128, TYPED);
   Tex2 t = Tex(v, 8, 8, DXGI_FORMAT_R8G8B8A8_UNORM, 4, 2, 3), f = Tex(v, 5, 3, DXGI_FORMAT_R16G16B16A16_FLOAT, 8);
   const UINT u[4] = { 0x11223344, 0x55, 0x1ff, 0x80 };
   const FLOAT x[4] = { 0.25f, -2.0f, 100.0f, 1.0f };
   ID3D11UnorderedAccessView *views[] = {
      RawUav(v, a, 4, 20), BufUav(v, b, DXGI_FORMAT_UNKNOWN, 2, 5), BufUav(v, c, DXGI_FORMAT_R16G16_UINT, 3, 9),
      TexUav(v, t, DXGI_FORMAT_R8G8B8A8_UNORM, 1, 1, 2) };
   for (auto *w : views)
      if (w)
         v.c->ClearUnorderedAccessViewUint(w, u);
   ID3D11UnorderedAccessView *fv = TexUav(v, f, DXGI_FORMAT_R16G16B16A16_FLOAT),
                             *fb = BufUav(v, c, DXGI_FORMAT_R32_FLOAT, 20, 6);
   if (fv && fb) {
      v.c->ClearUnorderedAccessViewFloat(fv, x);
      v.c->ClearUnorderedAccessViewFloat(fb, x);
   }
   for (ID3D11Buffer *y : { a, b, c })
      Append(r, Read(v, y));
   Append(r, Read(v, t));
   Append(r, Read(v, f));
   return r;
}

static Words
Unbound(Dev &v)
{
   ID3D11Buffer *o = Buf(v, 64, RAW);
   Run(v, Cs(v, "ByteAddressBuffer a : register(t0); StructuredBuffer<uint4> b : register(t1); Texture2D<float4> t : register(t2);\n"
                "RWByteAddressBuffer o : register(u0); RWByteAddressBuffer p : register(u1); RWTexture2D<uint> q : register(u2);\n"
                "[numthreads(4, 1, 1)] void main(uint i : SV_DispatchThreadID) {\n"
                "   p.Store(i * 4, 1); q[uint2(i, 0)] = 1; uint x, n, w, h; p.InterlockedAdd(0, 1, x); a.GetDimensions(n);\n"
                "   t.GetDimensions(w, h);\n"
                "   o.Store4(i * 16, uint4(a.Load(i * 4) + 5, b[i].y + x + 6, q[uint2(i, 0)] + n + 7, w + h + 8));\n"
                "   o.Store4(64 + i * 16, 9); }\n"),
       { RawUav(v, o, 0, 16), NULL, NULL }, {}, 1);
   return Read(v, o);
}

static Words
RenderAndCompute(Dev &v)
{
   Words r;
   /* a target is cleared, a compute shader reads it and writes a texture,
    * a pixel shader reads that, twice over */
   UINT both = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
   Tex2 rt = Tex(v, 16, 16, DXGI_FORMAT_R8G8B8A8_UNORM, 4, 1, 1, both),
        mid = Tex(v, 16, 16, DXGI_FORMAT_R8G8B8A8_UNORM, 4);
   ID3D11RenderTargetView *rtv = NULL;
   ID3D11ShaderResourceView *rs = NULL, *ms = NULL;
   if (!rt.t || !mid.t || !ok(v.d->CreateRenderTargetView(rt.t, NULL, &rtv), "CreateRenderTargetView") ||
       !ok(v.d->CreateShaderResourceView(rt.t, NULL, &rs), "CreateShaderResourceView") ||
       !ok(v.d->CreateShaderResourceView(mid.t, NULL, &ms), "CreateShaderResourceView"))
      return r;
   ID3D11UnorderedAccessView *mu = TexUav(v, mid, DXGI_FORMAT_R8G8B8A8_UNORM);
   ID3D11ComputeShader *cs = Cs(v, "Texture2D<float4> a : register(t0); RWTexture2D<unorm float4> o : register(u0);\n"
      "[numthreads(8, 8, 1)] void main(uint2 p : SV_DispatchThreadID) { o[p] = a[p].yxwz + float4(p.x / 255.0, 0, 0, 0); }\n");
   ID3DBlob *vb = Compile("float4 main(uint i : SV_VertexID) : SV_Position { return float4(i == 1 ? 3 : -1, i == 2 ? -3 : 1, 0, 1); }\n", "vs_5_0");
   ID3DBlob *pb = Compile("Texture2D<float4> t : register(t0); float4 main(float4 p : SV_Position) : SV_Target {\n"
                          "   return t.Load(int3(p.xy, 0)) + float4(0, 0, p.y / 255.0 - 0.5 / 255.0, 0); }\n", "ps_5_0");
   ID3D11VertexShader *vs = NULL;
   ID3D11PixelShader *ps = NULL;
   if (!cs || !vb || !pb ||
       !ok(v.d->CreateVertexShader(vb->GetBufferPointer(), vb->GetBufferSize(), NULL, &vs), "CreateVertexShader") ||
       !ok(v.d->CreatePixelShader(pb->GetBufferPointer(), pb->GetBufferSize(), NULL, &ps), "CreatePixelShader"))
      return r;
   const FLOAT color[4] = { 0.2f, 0.4f, 0.0f, 0.6f };
   v.c->ClearRenderTargetView(rtv, color);
   for (int i = 0; i < 2; i++) {
      Bind(v, cs, { mu }, { rs });
      v.c->Dispatch(2, 2, 1);
      v.c->ClearState();
      D3D11_VIEWPORT vp = { 0, 0, 16, 16, 0, 1 };
      v.c->RSSetViewports(1, &vp);
      v.c->OMSetRenderTargets(1, &rtv, NULL);
      v.c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
      v.c->VSSetShader(vs, NULL, 0);
      v.c->PSSetShader(ps, NULL, 0);
      v.c->PSSetShaderResources(0, 1, &ms);
      v.c->Draw(3, 0);
      v.c->ClearState();
   }
   Append(r, Read(v, rt));
   Append(r, Read(v, mid));
   return r;
}

/* The pixel's centre, (0.5, 0.5) in the first one, exactly. */
static Words
PixelPosition(Dev &v)
{
   Words r;
   Tex2 rt = Tex(v, 8, 8, DXGI_FORMAT_R32G32B32A32_FLOAT, 16, 1, 1, D3D11_BIND_RENDER_TARGET);
   ID3D11RenderTargetView *rtv = NULL;
   ID3D11VertexShader *vs = NULL;
   ID3D11PixelShader *ps = NULL;
   ID3DBlob *vb = Compile("float4 main(uint i : SV_VertexID) : SV_Position { return float4(i == 1 ? 3 : -1, i == 2 ? -3 : 1, 0, 1); }\n", "vs_5_0");
   ID3DBlob *pb = Compile("float4 main(float4 p : SV_Position) : SV_Target { return float4(p.xy, 3, 7); }\n", "ps_5_0");
   if (!rt.t || !vb || !pb || !ok(v.d->CreateRenderTargetView(rt.t, NULL, &rtv), "CreateRenderTargetView") ||
       !ok(v.d->CreateVertexShader(vb->GetBufferPointer(), vb->GetBufferSize(), NULL, &vs), "CreateVertexShader") ||
       !ok(v.d->CreatePixelShader(pb->GetBufferPointer(), pb->GetBufferSize(), NULL, &ps), "CreatePixelShader"))
      return r;
   D3D11_VIEWPORT vp = { 0, 0, 8, 8, 0, 1 };
   v.c->RSSetViewports(1, &vp);
   v.c->OMSetRenderTargets(1, &rtv, NULL);
   v.c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   v.c->VSSetShader(vs, NULL, 0);
   v.c->PSSetShader(ps, NULL, 0);
   v.c->Draw(3, 0);
   v.c->ClearState();
   return Read(v, rt);
}

static Words
Groups256(Dev &v)
{
   ID3D11Buffer *o = Buf(v, 1024, RAW);
   Run(v, Cs(v, "RWByteAddressBuffer o : register(u0); groupshared uint g[256];\n"
                "[numthreads(16, 16, 1)] void main(uint f : SV_GroupIndex) { g[f] = f * f;\n"
                "   GroupMemoryBarrierWithGroupSync(); o.Store(f * 4, g[255 - f]); }\n"),
       { RawUav(v, o, 0, 256) }, {}, 1);
   return Read(v, o);
}

/* 1024 threads, the most of feature level 11_0, around barriers, one in a
 * loop: every thread's ids, and what the others wrote before each barrier. */
static Words
Groups1024(Dev &v)
{
   ID3D11Buffer *o = Buf(v, 2 * 1024 * 16, RAW);
   Run(v, Cs(v, "RWByteAddressBuffer o : register(u0); groupshared uint g[1024], sum;\n"
                "[numthreads(32, 16, 2)] void main(uint f : SV_GroupIndex, uint3 l : SV_GroupThreadID,\n"
                "   uint3 d : SV_DispatchThreadID, uint3 id : SV_GroupID) {\n"
                "   g[f] = l.x + l.y * 100 + l.z * 10000; if (f == 0) sum = 0;\n"
                "   GroupMemoryBarrierWithGroupSync();\n"
                "   uint x = g[1023 - f];\n"
                "   for (uint k = 0; k < 3; k++) {\n"
                "      GroupMemoryBarrierWithGroupSync();\n"
                "      if ((f & 3) == k) InterlockedAdd(sum, f + k);\n"
                "      GroupMemoryBarrierWithGroupSync();\n"
                "      x += sum;\n"
                "   }\n"
                "   o.Store4((id.y * 1024 + f) * 16, uint4(x, d)); }\n"),
       { RawUav(v, o, 0, 2 * 1024 * 4) }, {}, 1, 2);
   return Read(v, o);
}

/* 512 threads with no barrier, early returns, by DispatchIndirect. */
static Words
Groups512(Dev &v)
{
   const UINT args[3] = { 1, 1, 2 };
   ID3D11Buffer *o = Buf(v, 2 * 512 * 4, RAW), *a = Buf(v, 12, RAW | ARGS, 0, args);
   ID3D11ComputeShader *cs = Cs(v, "RWByteAddressBuffer o : register(u0);\n"
      "[numthreads(8, 64, 1)] void main(uint3 d : SV_DispatchThreadID, uint f : SV_GroupIndex) {\n"
      "   if (d.y % 5 == 1) return;\n"
      "   uint n = 0; while (n < d.x + d.z) { n += 3; if (n == 9) break; }\n"
      "   o.Store((d.z * 512 + f) * 4, n * 1000000 + d.x * 1000 + d.y); }\n");
   if (!cs || !a || !g_err.empty())
      return Words();
   Bind(v, cs, { RawUav(v, o, 0, 1024) });
   v.c->DispatchIndirect(a, 0);
   v.c->ClearState();
   return Read(v, o);
}

/* Half floats both ways, a gather with an offset of each thread's own, a
 * switch FXC keeps, a texture with two samplers. */
static Words
ShaderModel5(Dev &v)
{
   std::vector<UINT> px(16 * 16);
   for (UINT i = 0; i < 256; i++)
      px[i] = i | (255 - i) << 8 | (i * 7 & 255) << 16 | 0xff000000;
   Tex2 t = Tex(v, 16, 16, DXGI_FORMAT_R8G8B8A8_UNORM, 4, 1, 1, D3D11_BIND_SHADER_RESOURCE, px.data());
   ID3D11ShaderResourceView *sv = NULL;
   ID3D11SamplerState *s[2] = {};
   D3D11_SAMPLER_DESC d = {};
   d.AddressU = d.AddressV = d.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
   d.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
   d.MaxLOD = D3D11_FLOAT32_MAX;
   ok(v.d->CreateSamplerState(&d, &s[0]), "CreateSamplerState");
   d.AddressU = D3D11_TEXTURE_ADDRESS_WRAP;
   ok(v.d->CreateSamplerState(&d, &s[1]), "CreateSamplerState");
   ID3D11Buffer *o = Buf(v, 64 * 32, RAW);
   ID3D11ComputeShader *cs = Cs(v,
      "Texture2D<float4> t : register(t0); SamplerState a : register(s0), b : register(s1); RWByteAddressBuffer o : register(u0);\n"
      "[numthreads(8, 8, 1)] void main(uint2 d : SV_DispatchThreadID, uint f : SV_GroupIndex) {\n"
      "   uint x = 0;\n"
      "   [forcecase] switch (f % 7) { case 1: x = f; break; case 2: case 3: x = 5; if (d.y > 3) break; x += 7; break; default: x += 100; break; case 5: x = f * f; break; }\n"
      "   uint4 g = (uint4)(t.Gather(a, (d * 2 + 1) / 16.0, int2(d) - 3) * 255 + 0.5);\n"
      "   uint2 q = (uint2)(float2(t.SampleLevel(a, float2(1.2, 0.3), 0).x, t.SampleLevel(b, float2(1.2, 0.3), 0).x) * 255 + 0.5);\n"
      "   float h = (int(f) - 20) * 0.375;\n"
      "   o.Store4(f * 32, uint4(x, f32tof16(h), asuint(f16tof32(0x3c00 + f * 37)), q.x | q.y << 8));\n"
      "   o.Store4(f * 32 + 16, g); }\n");
   if (!cs || !t.t || !ok(v.d->CreateShaderResourceView(t.t, NULL, &sv), "CreateShaderResourceView"))
      return Words();
   Bind(v, cs, { RawUav(v, o, 0, 64 * 8) }, { sv });
   v.c->CSSetSamplers(0, 2, s);
   v.c->Dispatch(1, 1, 1);
   v.c->ClearState();
   return Read(v, o);
}

static const struct { const char *name; Words (*run)(Dev &); bool all; } kCases[] = {
   { "thread and group ids", Ids },
   { "raw buffers", RawViews },
   { "structured buffers", StructuredViews },
   { "typed buffers", TypedBuffers },
   { "texture formats", Textures },
   { "texture arrays, 3D, 1D", TextureKinds },
   { "atomics", Atomics },
   { "append and consume", AppendConsume },
   { "groupshared memory", GroupShared },
   { "sampling", Sampling },
   { "control flow and indexing", ControlFlow },
   { "DispatchIndirect", Indirect },
   { "clears", Clears },
   { "unbound views", Unbound },
   { "render, compute, render", RenderAndCompute },
   { "pixel position", PixelPosition },
   { "256 threads a group", Groups256 },
   { "1024 threads a group, barriers", Groups1024, true },
   { "512 threads a group, DispatchIndirect", Groups512, true },
   { "half floats, Gather, switch, two samplers", ShaderModel5, true },
};

/* What feature level 11_0 has and the driver may refuse: for the record. */
static const struct { const char *name, *src; } kMayRefuse[] = {
   { "512 threads a group", "RWByteAddressBuffer o : register(u0); [numthreads(32, 16, 1)] void main(uint f : SV_GroupIndex) { o.Store(f * 4, f); }\n" },
   { "1024 threads a group", "RWByteAddressBuffer o : register(u0); [numthreads(32, 32, 1)] void main(uint f : SV_GroupIndex) { o.Store(f * 4, f); }\n" },
   { "f16tof32, f32tof16", "RWByteAddressBuffer o : register(u0); [numthreads(1, 1, 1)] void main() { o.Store(0, f32tof16(asfloat(o.Load(4))) + asuint(f16tof32(o.Load(8)))); }\n" },
   { "Gather", "Texture2D<float4> t : register(t0); SamplerState s : register(s0); RWByteAddressBuffer o : register(u0); [numthreads(1, 1, 1)] void main() { o.Store4(0, asuint(t.Gather(s, 0.5))); }\n" },
   { "switch", "RWByteAddressBuffer o : register(u0); [numthreads(4, 1, 1)] void main(uint f : SV_GroupIndex) { uint x = 0; [forcecase] switch (o.Load(64)) { case 1: x = f; break; case 5: x = o.Load(f); break; default: x = 3; break; } o.Store(f * 4, x); }\n" },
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
   const char *what = argc > 1 ? argv[1] : "hw", *only = NULL;
   bool nocheck = false, off = false, all = false;
   int fails = 0;
   Dev dut = {}, ref = {};

   setvbuf(stdout, NULL, _IONBF, 0);
   for (int i = 2; i < argc; i++) {
      nocheck |= !strcmp(argv[i], "nocheck");
      off |= !strcmp(argv[i], "off");
      all |= !strcmp(argv[i], "all");
      if (!strncmp(argv[i], "only=", 5))
         only = argv[i] + 5;
   }
   HRESULT hr = Create(what, &dut);
   if (FAILED(hr)) {
      printf("FAIL D3D11CreateDevice: hr=0x%08lx\n", (unsigned long)hr);
      return 1;
   }
   printf("feature level %u_%u\n", dut.level >> 12, dut.level >> 8 & 15);

   ID3D11ComputeShader *first = NULL;
   if (dut.level >= D3D_FEATURE_LEVEL_11_0) {
      ID3DBlob *b = Compile("RWByteAddressBuffer o : register(u0); [numthreads(1, 1, 1)] void main() { o.Store(0, 1); }\n");
      hr = b ? dut.d->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), NULL, &first) : E_FAIL;
      printf("CreateComputeShader: hr=0x%08lx\n", (unsigned long)hr);
   }
   if (off) {
      printf("%s no compute shaders with UmdCompute 0\ndone\n", first ? "FAIL" : "PASS");
      return first ? 1 : 0;
   }
   if (!first) {
      printf("no compute shaders here (UmdCompute 1, and this program named cstest.exe?)\n");
      return 3;
   }
   if (FAILED(Create("warp", &ref))) {
      printf("FAIL no WARP device to compare with\n");
      return 1;
   }

   for (auto &c : kCases) {
      if ((only && !strstr(c.name, only)) || (c.all && !all))
         continue;
      g_err.clear();
      Words want = c.run(ref);
      if (!g_err.empty() || want.empty()) {
         printf("FAIL %s: on WARP: %s\n", c.name, g_err.c_str());
         fails++;
         continue;
      }
      Words got = c.run(dut);
      if (!g_err.empty()) {
         printf("FAIL %s: %s\n", c.name, g_err.c_str());
         fails++;
         continue;
      }
      UINT bad = 0, at = 0;
      for (UINT i = 0; i < want.size(); i++)
         if (i >= got.size() || got[i] != want[i])
            if (!bad++)
               at = i;
      if (nocheck)
         printf("RUN  %s: %u of %u words as WARP's\n", c.name, (unsigned)want.size() - bad, (unsigned)want.size());
      else if (bad) {
         printf("FAIL %s: %u of %u words, first %u: 0x%08x, WARP 0x%08x\n", c.name, bad,
                (unsigned)want.size(), at, at < got.size() ? got[at] : 0, want[at]);
         for (UINT i = at, n = 0; i < want.size() && i < got.size() && n < 8; i++)
            if (got[i] != want[i]) {
               printf("     word %u: 0x%08x, WARP 0x%08x\n", i, got[i], want[i]);
               n++;
            }
         fails++;
      } else
         printf("PASS %s (%u words)\n", c.name, (unsigned)want.size());
   }

   for (auto &m : kMayRefuse) {
      if (only)
         break;
      ID3DBlob *b = Compile(m.src);
      ID3D11ComputeShader *cs = NULL;
      hr = b ? dut.d->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), NULL, &cs) : E_FAIL;
      printf("%s %s: hr=0x%08lx\n", cs ? "TAKEN  " : "REFUSED", m.name, (unsigned long)hr);
   }

   hr = dut.d->GetDeviceRemovedReason();
   if (hr != S_OK) {
      printf("FAIL the device was removed: 0x%08lx\n", (unsigned long)hr);
      fails++;
   }
   printf("done, %d failed\n", fails);
   return fails ? 1 : 0;
}
