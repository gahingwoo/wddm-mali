/*
 * fl11cases.h - what feature level 11_0 requires beyond the cases of
 * d3d11gaps.cpp, which includes this file and has the helpers. One case a
 * requirement of docs/D3D11-FL11.md's table, each run on WARP and on the
 * driver.
 *
 * A stage the driver has not (hull, domain, geometry) makes a case SKIP
 * with the reason; it does not make it pass.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

template <class T> static T *
Made(HRESULT hr, T *p, const char *what)
{
   ok(hr, what);
   return p;
}

static ID3D11Buffer *
Plain(Dev &v, const void *init, UINT bytes, UINT bind, UINT misc = 0)
{
   D3D11_BUFFER_DESC d = { bytes, D3D11_USAGE_DEFAULT, bind, 0, misc, 0 };
   std::vector<BYTE> zero(bytes);
   D3D11_SUBRESOURCE_DATA s = { init ? init : zero.data(), 0, 0 };
   ID3D11Buffer *b = NULL;
   ok(v.d->CreateBuffer(&d, &s, &b), "CreateBuffer (plain)");
   return b;
}

/* A target with nothing in it: Direct3D promises nothing of a new one. */
static ID3D11RenderTargetView *
Cleared(Dev &v, ID3D11Resource *t)
{
   const FLOAT none[4] = {};
   ID3D11RenderTargetView *rtv = Rtv(v, t);
   if (rtv)
      v.c->ClearRenderTargetView(rtv, none);
   return rtv;
}

static ID3D11UnorderedAccessView *
Cleared(Dev &v, ID3D11UnorderedAccessView *u)
{
   const UINT none[4] = {};
   if (u)
      v.c->ClearUnorderedAccessViewUint(u, none);
   return u;
}

/* A compute shader with one raw buffer of n words at u0. */
static Words
Computed(Dev &v, UINT n, const char *src, std::vector<ID3D11ShaderResourceView *> t = {},
         std::vector<ID3D11SamplerState *> s = {}, UINT groups = 1)
{
   Words r;
   ID3D11Buffer *o = Buf(v, NULL, n * 4, 0);
   ID3D11UnorderedAccessView *u = Uav(v, o, n, D3D11_BUFFER_UAV_FLAG_RAW);
   ID3D11ComputeShader *cs = Cs(v, src);
   if (!g_err.empty())
      return r;
   v.c->CSSetShader(cs, NULL, 0);
   v.c->CSSetUnorderedAccessViews(0, 1, &u, NULL);
   if (!t.empty())
      v.c->CSSetShaderResources(0, (UINT)t.size(), t.data());
   if (!s.empty())
      v.c->CSSetSamplers(0, (UINT)s.size(), s.data());
   v.c->Dispatch(groups, 1, 1);
   v.c->ClearState();
   ReadBuf(v, o, r);
   return r;
}

/* ------------------------------------------------------------ textures */

static ID3D11ShaderResourceView *
CubeArray(Dev &v, UINT cubes)
{
   /* Texel (x, y) of slice n: red its slice, green its place. */
   std::vector<UINT> px(cubes * 6 * 16);
   std::vector<D3D11_SUBRESOURCE_DATA> init(cubes * 6);
   for (UINT n = 0; n < cubes * 6; n++) {
      for (UINT i = 0; i < 16; i++)
         px[n * 16 + i] = (n * 10 + 3) | (i * 15 + 5) << 8 | 0xff000000u;
      init[n] = { &px[n * 16], 16, 0 };
   }
   D3D11_TEXTURE2D_DESC d = { 4, 4, 1, cubes * 6, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT,
                              D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_TEXTURECUBE };
   ID3D11Texture2D *t = NULL;
   ID3D11ShaderResourceView *s = NULL;
   if (!ok(v.d->CreateTexture2D(&d, init.data(), &t), "CreateTexture2D (cubes)"))
      return NULL;
   D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
   sd.Format = d.Format;
   sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBEARRAY;
   sd.TextureCubeArray.MipLevels = 1;
   sd.TextureCubeArray.NumCubes = cubes;
   return Made(v.d->CreateShaderResourceView(t, &sd, &s), s, "CreateShaderResourceView (cube array)");
}

#define CUBE_DIR \
   "float3 Dir(uint i) { float2 o = float2((i / 6 % 4) * 0.5 - 0.75, (i / 24 % 4) * 0.5 - 0.75) * 0.9;\n" \
   "   switch (i % 6) { case 0: return float3(1, o); case 1: return float3(-1, o); case 2: return float3(o.x, 1, o.y);\n" \
   "   case 3: return float3(o.x, -1, o.y); case 4: return float3(o, 1); default: return float3(o, -1); } }\n"

static Words
CubeArrays(Dev &v)
{
   ID3D11SamplerState *s = Sampler(v, D3D11_FILTER_MIN_MAG_MIP_POINT);
   ID3D11ShaderResourceView *t = CubeArray(v, 3);
   Words r = Pixels(v, 24, 16,
      "TextureCubeArray<float4> t : register(t0); SamplerState s : register(s0);\n" CUBE_DIR
      "uint4 main(float4 p : SV_Position) : SV_Target { uint i = uint(p.y) * 24 + uint(p.x); uint k = i / 96;\n"
      "   uint w, h, e; t.GetDimensions(w, h, e); float4 a = t.SampleLevel(s, float4(Dir(i), k), 0);\n"
      "   return uint4(round(a.xy * 255), w * 10000 + h * 100 + e, 1); }\n", { t }, { s });
   Words c = Computed(v, 96 * 4,
      "RWByteAddressBuffer o : register(u0); TextureCubeArray<float4> t : register(t0); SamplerState s : register(s0);\n" CUBE_DIR
      "[numthreads(96, 1, 1)] void main(uint i : SV_DispatchThreadID) {\n"
      "   o.Store4(i * 16, uint4(round(t.SampleLevel(s, float4(Dir(i), 2), 0).xyw * 255), i)); }\n", { t }, { s });
   r.insert(r.end(), c.begin(), c.end());
   return r;
}

static Words
CubeArrayGather(Dev &v)
{
   return Pixels(v, 24, 8,
      "TextureCubeArray<float4> t : register(t0); SamplerState s : register(s0);\n" CUBE_DIR
      "uint4 main(float4 p : SV_Position) : SV_Target { uint i = uint(p.y) * 24 + uint(p.x);\n"
      /* Four texels well inside a face: the order of the four is the face's. */
      "   float3 d = Dir(i); d = float3(abs(d.x) == 1 ? d.x : d.x * 0.3, abs(d.y) == 1 ? d.y : d.y * 0.3, abs(d.z) == 1 ? d.z : d.z * 0.3);\n"
      "   return round((i / 96 ? t.GatherRed(s, float4(d, 1)) : t.GatherGreen(s, float4(d, 1))) * 255); }\n",
      { CubeArray(v, 2) }, { Sampler(v, D3D11_FILTER_MIN_MAG_MIP_POINT) });
}

static Words
Large(Dev &v)
{
   Words r;
   std::vector<UINT> px(16384 * 2);
   for (UINT i = 0; i < px.size(); i++)
      px[i] = i * 2654435761u;
   ID3D11Texture2D *wide = Tex(v, 16384, 2, DXGI_FORMAT_R32_UINT, D3D11_BIND_SHADER_RESOURCE, px.data(), 16384 * 4),
                   *tall = Tex(v, 2, 16384, DXGI_FORMAT_R32_UINT, D3D11_BIND_SHADER_RESOURCE, px.data(), 8);
   D3D11_TEXTURE1D_DESC d1 = { 16384, 1, 1, DXGI_FORMAT_R32_UINT, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
   D3D11_SUBRESOURCE_DATA i1 = { px.data(), 0, 0 };
   ID3D11Texture1D *line = NULL;
   ok(v.d->CreateTexture1D(&d1, &i1, &line), "CreateTexture1D");
   std::vector<D3D11_SUBRESOURCE_DATA> ia(2048);
   for (UINT i = 0; i < 2048; i++)
      ia[i] = { &px[i], 4, 0 };
   D3D11_TEXTURE2D_DESC da = { 1, 1, 1, 2048, DXGI_FORMAT_R32_UINT, { 1, 0 }, D3D11_USAGE_DEFAULT,
                               D3D11_BIND_SHADER_RESOURCE, 0, 0 };
   ID3D11Texture2D *layers = NULL;
   ok(v.d->CreateTexture2D(&da, ia.data(), &layers), "CreateTexture2D (2048 slices)");
   r = Pixels(v, 16, 16,
      "Texture2D<uint> w : register(t0), h : register(t1); Texture1D<uint> l : register(t2); Texture2DArray<uint> a : register(t3);\n"
      "uint4 main(float4 p : SV_Position) : SV_Target { uint i = uint(p.y) * 16 + uint(p.x); uint k = i * 64 + 63;\n"
      "   return uint4(w.Load(int3(k, i & 1, 0)), h.Load(int3(i & 1, k, 0)), l.Load(int2(k, 0)), a.Load(int4(0, 0, i * 8 + 7, 0))); }\n",
      { Srv(v, wide), Srv(v, tall), Srv(v, line), Srv(v, layers) });
   /* Drawn to: the last columns and rows of targets of that size. */
   for (int tall_one = 0; tall_one < 2 && g_err.empty(); tall_one++) {
      ID3D11Texture2D *rt = Tex(v, tall_one ? 2 : 16384, tall_one ? 16384 : 2, DXGI_FORMAT_R32_UINT, D3D11_BIND_RENDER_TARGET);
      ID3D11RenderTargetView *rtv = Cleared(v, rt);
      ID3D11VertexShader *vs = Vs(v, kFull);
      ID3D11PixelShader *ps = Ps(v, "uint main(float4 p : SV_Position) : SV_Target { return uint(p.x) + uint(p.y) * 65536; }\n");
      if (!g_err.empty())
         return r;
      Full(v, vs, ps, tall_one ? 2 : 16384, tall_one ? 16384 : 2);
      v.c->OMSetRenderTargets(1, &rtv, NULL);
      v.c->Draw(3, 0);
      v.c->ClearState();
      Words w;
      ReadTex(v, rt, 4, w);
      UINT sum = 0;
      for (UINT x : w)
         sum = sum * 31 + x;
      r.push_back(sum);
      if (w.size() >= 64)
         r.insert(r.end(), w.end() - 64, w.end());
   }
   return r;
}

/* Mips of one value each: 40, 80, 120, 160. */
static ID3D11Texture2D *
Mips(Dev &v, UINT misc)
{
   std::vector<UINT> px[4];
   D3D11_SUBRESOURCE_DATA init[4];
   for (UINT m = 0; m < 4; m++) {
      const UINT w = 8 >> m;
      px[m].assign(w * w, (m + 1) * 0x28282828u);
      init[m] = { px[m].data(), w * 4, 0 };
   }
   D3D11_TEXTURE2D_DESC d = { 8, 8, 4, 1, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT,
                              D3D11_BIND_SHADER_RESOURCE, 0, misc };
   ID3D11Texture2D *t = NULL;
   ok(v.d->CreateTexture2D(&d, init, &t), "CreateTexture2D (mips)");
   return t;
}

static Words
MinLod(Dev &v)
{
   Words r;
   static const char ps[] =
      "Texture2D<float4> t : register(t0); SamplerState s : register(s0);\n"
      "uint4 main(float4 p : SV_Position) : SV_Target { uint i = uint(p.x);\n"
      "   float a = t.SampleLevel(s, p.xy / 8, i * 0.5).x, b = t.Sample(s, p.xy / 8).x, c = t.SampleBias(s, p.xy / 8, i * 0.5).x;\n"
      "   float d = t.SampleGrad(s, p.xy / 8, float2((1u << (i & 3)) / 8.0, 0), float2(0, (1u << (i & 3)) / 8.0)).x;\n"
      "   uint w, h, n; t.GetDimensions(0, w, h, n);\n"
      "   return uint4(round(a * 255), round(b * 255), round(c * 255) * 1000 + round(d * 255), w * 100 + n); }\n";
   ID3D11Texture2D *t = Mips(v, D3D11_RESOURCE_MISC_RESOURCE_CLAMP), *free = Mips(v, 0);
   ID3D11ShaderResourceView *sv = Srv(v, t), *fv = Srv(v, free);
   ID3D11SamplerState *s = Sampler(v, D3D11_FILTER_MIN_MAG_MIP_LINEAR);
   for (FLOAT lod : { 0.0f, 2.0f, 1.0f, 0.0f }) {
      if (!g_err.empty())
         return r;
      v.c->SetResourceMinLOD(t, lod);
      Words a = Pixels(v, 8, 2, ps, { sv }, { s });
      r.insert(r.end(), a.begin(), a.end());
      if (v.c->GetResourceMinLOD(t) != lod)
         r.push_back(0xbad);
   }
   Words a = Pixels(v, 8, 2, ps, { fv }, { s });
   r.insert(r.end(), a.begin(), a.end());
   return r;
}

static Words
Samplers(Dev &v)
{
   Words r;
   UINT px[16];
   for (UINT i = 0; i < 16; i++)
      px[i] = i * 0x0f0f0f0fu + 0x05050505u;
   ID3D11ShaderResourceView *t = Srv(v, Tex(v, 4, 4, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_SHADER_RESOURCE, px, 16));
   ID3D11ShaderResourceView *m = Srv(v, Mips(v, 0));
   for (UINT a = D3D11_TEXTURE_ADDRESS_WRAP; a <= D3D11_TEXTURE_ADDRESS_MIRROR_ONCE; a++) {
      D3D11_SAMPLER_DESC d = {};
      d.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
      d.AddressU = (D3D11_TEXTURE_ADDRESS_MODE)a;
      d.AddressV = a == D3D11_TEXTURE_ADDRESS_BORDER ? D3D11_TEXTURE_ADDRESS_WRAP : D3D11_TEXTURE_ADDRESS_BORDER;
      d.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
      d.BorderColor[0] = 1; d.BorderColor[1] = 0.2f; d.BorderColor[2] = 0.4f; d.BorderColor[3] = 0.6f;
      d.MaxLOD = D3D11_FLOAT32_MAX;
      ID3D11SamplerState *s = NULL;
      if (!ok(v.d->CreateSamplerState(&d, &s), "CreateSamplerState (addressing)"))
         return r;
      Words w = Pixels(v, 24, 12,
         "Texture2D<float4> t : register(t0); SamplerState s : register(s0);\n"
         "uint4 main(float4 p : SV_Position) : SV_Target { return round(t.SampleLevel(s, (p.xy - float2(11.9, 3.9)) / 4, 0) * 255); }\n",
         { t }, { s });
      r.insert(r.end(), w.begin(), w.end());
   }
   /* Level bias and limits, and an anisotropic filter on a round footprint. */
   for (UINT k = 0; k < 4; k++) {
      D3D11_SAMPLER_DESC d = {};
      d.Filter = k == 3 ? D3D11_FILTER_ANISOTROPIC : D3D11_FILTER_MIN_MAG_POINT_MIP_LINEAR;
      d.AddressU = d.AddressV = d.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
      d.MipLODBias = k == 0 ? 1.0f : 0;
      d.MinLOD = k == 1 ? 1.5f : 0;
      d.MaxLOD = k == 2 ? 2 : D3D11_FLOAT32_MAX;
      d.MaxAnisotropy = k == 3 ? 16 : 1;
      ID3D11SamplerState *s = NULL;
      if (!ok(v.d->CreateSamplerState(&d, &s), "CreateSamplerState (levels)"))
         return r;
      Words w = Pixels(v, 8, 8,
         "Texture2D<float4> t : register(t0); SamplerState s : register(s0);\n"
         "uint4 main(float4 p : SV_Position) : SV_Target {\n"
         "   return round(float4(t.Sample(s, p.xy / 8).x, t.Sample(s, p.xy / 2).x, t.Sample(s, p.xy).x, t.Sample(s, p.xy / 4).x) * 255); }\n",
         { m }, { s });
      r.insert(r.end(), w.begin(), w.end());
   }
   return r;
}

static Words
TypedBuffer(Dev &v, bool three, bool outside)
{
   FLOAT f[48];
   for (int i = 0; i < 48; i++)
      f[i] = i * 1.25f - 7;
   ID3D11Buffer *b = Plain(v, f, sizeof f, D3D11_BIND_SHADER_RESOURCE);
   ID3D11ShaderResourceView *t[3] = {};
   const DXGI_FORMAT fmt[3] = { three ? DXGI_FORMAT_R32G32B32_FLOAT : DXGI_FORMAT_R32G32B32A32_FLOAT, DXGI_FORMAT_R16G16_UINT, DXGI_FORMAT_R8G8B8A8_UNORM };
   const UINT size[3] = { three ? 12u : 16u, 4, 4 };
   if (!b)
      return {};
   for (int i = 0; i < 3; i++) {
      D3D11_SHADER_RESOURCE_VIEW_DESC d = {};
      d.Format = fmt[i];
      d.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
      d.Buffer.FirstElement = i == 1 ? 16 : 0;      /* 64 bytes: what 11_0 lets a view start at is any element */
      d.Buffer.NumElements = sizeof f / size[i] - d.Buffer.FirstElement;
      ok(v.d->CreateShaderResourceView(b, &d, &t[i]), "CreateShaderResourceView (typed buffer)");
   }
   return Pixels(v, 8, outside ? 6 : three ? 2 : 1,        /* 48, 16, 8 of the 12 or 16 elements */
      "Buffer<float3> a : register(t0); Buffer<uint2> b : register(t1); Buffer<float4> c : register(t2);\n"
      "uint4 main(float4 p : SV_Position) : SV_Target { uint i = uint(p.y) * 8 + uint(p.x); uint n; b.GetDimensions(n);\n"
      "   uint2 k = b[i]; return uint4(asuint(a[i].z), k.x | k.y << 16, dot(round(c[i] * 255), float4(1, 2, 4, 8)), n); }\n",
      { t[0], t[1], t[2] });
}

static Words TypedBuffers(Dev &v) { return TypedBuffer(v, false, false); }
static Words TypedOutside(Dev &v) { return TypedBuffer(v, false, true); }
static Words TypedBuffers3(Dev &v) { return TypedBuffer(v, true, false); }

/* ------------------------------------------------------------- shaders */

static Words
Bits(Dev &v)
{
   return Pixels(v, 16, 8,
      "uint4 main(float4 p : SV_Position) : SV_Target { uint i = uint(p.y) * 16 + uint(p.x); uint x = i * 2654435761u ^ i << 7; int s = asint(x);\n"
      "   uint a = countbits(x) + firstbithigh(x) * 100 + firstbitlow(x) * 10000; uint b = firstbithigh(s) ^ reversebits(x);\n"
      "   uint c = (x >> 5 & 0x3ff) + ((x & ~0xff0u) | (i << 4 & 0xff0)); int d = (s << 7) >> 20;\n"
      "   uint e = i ? x / i + x % i : x / max(i, 1u); int g = s / (int(i) - 70 == 0 ? 3 : int(i) - 70);\n"
      "   if (i == 0) { a += firstbithigh(0u); b += firstbitlow(0u); }\n"
      "   return uint4(a, b, c + asuint(d), e ^ asuint(g)); }\n");
}

static Words
Msad(Dev &v)
{
   return Pixels(v, 8, 8,
      "uint4 main(float4 p : SV_Position) : SV_Target { uint i = uint(p.y) * 8 + uint(p.x);\n"
      "   return msad4(0x40302010 + i * 0x01010001, uint2(0x35251505 + i, 0x75655545 - i * 256), uint4(1, 2, 3, i)); }\n");
}

/* fxc makes subroutines (call, label, ret) of a switch with [call]. */
static Words
Subroutines(Dev &v)
{
   return Pixels(v, 8, 8,
      "uint Mix(uint a, uint b) { [loop] for (uint k = 0; k < (b & 3); k++) a = a * 5 + k; return a; }\n"
      "uint4 main(float4 p : SV_Position) : SV_Target { uint i = uint(p.y) * 8 + uint(p.x); uint r = i;\n"
      "   [call] switch (i % 5) { case 0: r = Mix(i, i >> 2); break; case 1: r += 7; r = Mix(r, 3); break;\n"
      "   case 2: r = r * r; break; case 3: r ^= 0x55; break; default: r = 1000 + i; break; }\n"
      "   return uint4(r, i, 3, 4); }\n");
}

static Words
Linkage(Dev &v)
{
   Words r;
   static const char src[] =
      "interface ISum { uint Get(uint i); uint Two(uint i); };\n"
      "class CAdd : ISum { uint4 k; uint Get(uint i) { return k.x + i; } uint Two(uint i) { return k.y ^ i; } };\n"
      "class CMul : ISum { uint4 k; uint4 l; uint Get(uint i) { return k.z * i + l.w; } uint Two(uint i) { return l.x - i; } };\n"
      "cbuffer data : register(b2) { uint4 pad[3]; CAdd add[2]; CMul mul; };\n"
      "ISum it[3];\n"
      "uint4 main(float4 p : SV_Position) : SV_Target { uint i = uint(p.y) * 8 + uint(p.x);\n"
      "   return uint4(it[0].Get(i), it[1].Two(i), it[pad[0].x % 3].Get(i), it[2].Get(i) + it[2].Two(i)); }\n";
   ID3D11ClassLinkage *link = NULL;
   ID3D11PixelShader *ps = NULL;
   ID3D11ClassInstance *add0 = NULL, *add1 = NULL, *mul = NULL;
   ID3DBlob *b = Compile(src, "ps_5_0");
   if (!b || !ok(v.d->CreateClassLinkage(&link), "CreateClassLinkage"))
      return r;
   if (FAILED(v.d->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), link, &ps)) || !ps) {
      ok(E_FAIL, "CreatePixelShader (class linkage)");
      return r;
   }
   if (!ok(link->GetClassInstance("add", 0, &add0), "GetClassInstance add 0") ||
       !ok(link->GetClassInstance("add", 1, &add1), "GetClassInstance add 1") ||
       !ok(link->GetClassInstance("mul", 0, &mul), "GetClassInstance mul"))
      return r;
   UINT k[7 * 4];
   for (UINT i = 0; i < 28; i++)
      k[i] = i * 101 + 7;
   ID3D11Buffer *cb = Plain(v, k, sizeof k, D3D11_BIND_CONSTANT_BUFFER);
   ID3D11VertexShader *vs = Vs(v, kFull);
   ID3D11ClassInstance *sets[3][3] = { { add0, add1, mul }, { mul, add0, add1 }, { add1, mul, add0 } };
   for (int n = 0; n < 3 && g_err.empty(); n++) {
      ID3D11Texture2D *rt = Tex(v, 8, 8, DXGI_FORMAT_R32G32B32A32_UINT, D3D11_BIND_RENDER_TARGET);
      ID3D11RenderTargetView *rtv = Cleared(v, rt);
      if (!g_err.empty())
         break;
      Full(v, vs, ps, 8, 8);
      v.c->PSSetShader(ps, sets[n], 3);
      v.c->PSSetConstantBuffers(2, 1, &cb);
      v.c->OMSetRenderTargets(1, &rtv, NULL);
      v.c->Draw(3, 0);
      v.c->ClearState();
      ReadTex(v, rt, 16, r);
   }
   return r;
}

/* Every constant buffer slot, to its last constant, in both stages. */
static Words
Constants(Dev &v)
{
   Words r;
   ID3D11Buffer *cb[14] = {};
   for (UINT i = 0; i < 14; i++) {
      std::vector<UINT> w(i == 13 ? 4096 * 4 : 64);
      for (UINT k = 0; k < w.size(); k++)
         w[k] = i * 1000000 + k;
      cb[i] = Plain(v, w.data(), (UINT)w.size() * 4, D3D11_BIND_CONSTANT_BUFFER);
   }
   std::string head, sum = "0";
   for (int i = 0; i < 14; i++) {
      char s[120];
      snprintf(s, sizeof s, "cbuffer c%d : register(b%d) { uint4 k%d[%d]; };\n", i, i, i, i == 13 ? 4096 : 16);
      head += s;
      snprintf(s, sizeof s, " + k%d[%s].y * %d", i, i == 13 ? "4095 - i * 60" : "i & 15", i * 2 + 1);
      sum += s;
   }
   ID3D11VertexShader *vs = Vs(v, (head +
      "float4 main(uint n : SV_VertexID, out nointerpolation uint o : O) : SV_Position { uint i = 5; o = " + sum + ";\n"
      "   return float4(n == 1 ? 3 : -1, n == 2 ? -3 : 1, 0.5, 1); }\n").c_str());
   ID3D11PixelShader *ps = Ps(v, (head +
      "uint4 main(float4 p : SV_Position, nointerpolation uint o : O) : SV_Target { uint i = uint(p.y) * 8 + uint(p.x);\n"
      "   return uint4(" + sum + ", o, k13[4095].w, k0[0].x); }\n").c_str());
   ID3D11Texture2D *rt = Tex(v, 8, 8, DXGI_FORMAT_R32G32B32A32_UINT, D3D11_BIND_RENDER_TARGET);
   ID3D11RenderTargetView *rtv = Cleared(v, rt);
   if (!g_err.empty())
      return r;
   Full(v, vs, ps, 8, 8);
   v.c->OMSetRenderTargets(1, &rtv, NULL);
   v.c->VSSetConstantBuffers(0, 14, cb);
   v.c->PSSetConstantBuffers(0, 14, cb);
   v.c->Draw(3, 0);
   v.c->ClearState();
   ReadTex(v, rt, 16, r);
   return r;
}

/* n structured buffers in one pixel shader, and a texture in the last slot. */
static Words
ManyBuffers(Dev &v, UINT n)
{
   std::vector<ID3D11ShaderResourceView *> t(128);
   std::string src, sum = "0";
   for (UINT k = 0; k < n; k++) {
      UINT w[8];
      char s[100];
      for (UINT i = 0; i < 8; i++)
         w[i] = (k * 8 + i) * 77 + 1;
      t[k] = Srv(v, Buf(v, w, sizeof w, k & 1 ? 0 : 8), k & 1 ? 8 : 4, k & 1);
      snprintf(s, sizeof s, k & 1 ? "ByteAddressBuffer b%u : register(t%u);\n"
                                  : "StructuredBuffer<uint2> b%u : register(t%u);\n", k, k);
      src += s;
      snprintf(s, sizeof s, k & 1 ? " + b%u.Load((i & 7) * 4) * %u" : " + b%u[i & 3].y * %u", k, k * 2 + 1);
      sum += s;
   }
   UINT px = 0x1234567;
   t[127] = Srv(v, Tex(v, 1, 1, DXGI_FORMAT_R32_UINT, D3D11_BIND_SHADER_RESOURCE, &px, 4));
   src += "Texture2D<uint> last : register(t127);\nuint4 main(float4 p : SV_Position) : SV_Target { uint i = uint(p.x);\n   return uint4(" +
          sum + ", last.Load(int3(0, 0, 0)), i, 1); }\n";
   return Pixels(v, 8, 2, src.c_str(), t);
}

static Words Buffers24(Dev &v) { return ManyBuffers(v, 24); }
static Words Buffers60(Dev &v) { return ManyBuffers(v, 60); }

/* The inputs and outputs a sample has, on a target of one sample. */
static Words
SampleInputs(Dev &v)
{
   Words r;
   ID3D11Texture2D *rt = Tex(v, 8, 8, DXGI_FORMAT_R32G32B32A32_UINT, D3D11_BIND_RENDER_TARGET);
   ID3D11RenderTargetView *rtv = Cleared(v, rt);
   ID3D11VertexShader *vs = Vs(v,
      "float4 main(uint i : SV_VertexID, out float2 a : A, out float2 b : B) : SV_Position {\n"
      "   float4 p = float4(i == 1 ? 3 : -1, i == 2 ? -3 : 1, 0.5, 1); a = b = p.xy; return p; }\n");
   ID3D11PixelShader *ps[3] = {
      Ps(v, "uint4 main(float4 p : SV_Position, float2 a : A, uint cov : SV_Coverage) : SV_Target {\n"
            "   float2 c = EvaluateAttributeCentroid(a), s = EvaluateAttributeAtSample(a, 0), n = EvaluateAttributeSnapped(a, int2(4, -3));\n"
            "   return uint4(cov, dot(round((c + 1) * 64), float2(1, 1000)), dot(round((s + 1) * 64), float2(1, 1000)),\n"
            "                dot(round((n + 1) * 64), float2(1, 1000))); }\n"),
      Ps(v, "uint4 main(float4 p : SV_Position, sample float2 a : A, uint s : SV_SampleIndex) : SV_Target {\n"
            "   uint n = GetRenderTargetSampleCount(); float2 q = GetRenderTargetSamplePosition(0);\n"
            "   return uint4(s, dot(round((a + 1) * 64), float2(1, 1000)), n, asuint(q.x) + asuint(q.y)); }\n"),
      Ps(v, "uint4 main(float4 p : SV_Position, out uint cov : SV_Coverage) : SV_Target {\n"
            "   uint2 i = uint2(p.xy); cov = (i.x ^ i.y) & 1 ? 0xffffffff : 6; return uint4(i, 8, 9); }\n") };
   for (int k = 0; k < 3; k++) {
      if (!g_err.empty())
         return r;
      const FLOAT none[4] = { 77, 77, 77, 77 };
      v.c->ClearRenderTargetView(rtv, none);
      Full(v, vs, ps[k], 8, 8);
      v.c->OMSetRenderTargets(1, &rtv, NULL);
      v.c->Draw(3, 0);
      v.c->ClearState();
      ReadTex(v, rt, 16, r);
   }
   return r;
}

/* The same on four samples: each sample shaded and its index, a mask from
 * the shader, the resolve. Or SV_Coverage where each sample is shaded:
 * Direct3D's is the pixel's, OpenGL's and Vulkan's only the sample's bit. */
static Words
SampleRate(Dev &v, bool coverage)
{
   Words r;
   UINT q = 0;
   v.d->CheckMultisampleQualityLevels(DXGI_FORMAT_R8G8B8A8_UNORM, 4, &q);
   if (!q) {
      g_skip = "the device has no 4x multisampling";
      return r;
   }
   ID3D11Texture2D *t = Tex(v, 8, 8, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
                            NULL, 0, 4), *one = Tex(v, 8, 8, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_RENDER_TARGET);
   ID3D11RenderTargetView *rtv = Cleared(v, t);
   ID3D11ShaderResourceView *srv = Srv(v, t);
   ID3D11VertexShader *vs = Vs(v, kFull);
   ID3D11PixelShader *ps[2] = {
      Ps(v, coverage ?
            "float4 main(float4 p : SV_Position, uint s : SV_SampleIndex, uint c : SV_Coverage) : SV_Target {\n"
            "   return float4(s * 20 + 5, c * 10, 0, 255) / 255; }\n" :
            "float4 main(float4 p : SV_Position, uint s : SV_SampleIndex) : SV_Target {\n"
            "   return float4(s * 20 + 5, 0, GetRenderTargetSampleCount(), 255) / 255; }\n"),
      Ps(v, "float4 main(float4 p : SV_Position, out uint c : SV_Coverage) : SV_Target { c = uint(p.x) + 8 * (uint(p.y) & 1); return 1; }\n") };
   for (int k = 0; k < (coverage ? 1 : 2); k++) {
      if (!g_err.empty())
         return r;
      const FLOAT none[4] = {};
      v.c->ClearRenderTargetView(rtv, none);
      Full(v, vs, ps[k], 8, 8);
      v.c->OMSetRenderTargets(1, &rtv, NULL);
      v.c->Draw(3, 0);
      v.c->ClearState();
      Words w = Pixels(v, 8, 8, "Texture2DMS<float4> t : register(t0); uint4 main(float4 p : SV_Position) : SV_Target { uint4 r = 0;\n"
         "   [unroll] for (uint i = 0; i < 4; i++) { uint4 c = round(t.Load(int2(p.xy), i) * 255); r[i] = c.x | c.y << 8 | c.z << 16 | c.w << 24; }\n"
         "   return r; }\n", { srv });
      r.insert(r.end(), w.begin(), w.end());
   }
   if (coverage)
      return r;
   v.c->ResolveSubresource(one, 0, t, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
   Words w;
   ReadTex(v, one, 4, w);
   for (UINT x : w)
      r.push_back(((x & 255) + 4) / 8);  /* 63 and 64, 127 and 128, 191 and 192 are the same */
   return r;
}

static Words SampleShaded(Dev &v) { return SampleRate(v, false); }
static Words SampleCoverage(Dev &v) { return SampleRate(v, true); }

/* A discarded pixel writes nothing more. */
static Words
Discard(Dev &v)
{
   Words r;
   ID3D11Buffer *n = Buf(v, NULL, 16, 0);
   ID3D11UnorderedAccessView *u = Uav(v, n, 4, D3D11_BUFFER_UAV_FLAG_RAW);
   ID3D11Texture2D *rt = Tex(v, 8, 8, DXGI_FORMAT_R32G32B32A32_UINT, D3D11_BIND_RENDER_TARGET);
   ID3D11RenderTargetView *rtv = Cleared(v, rt);
   ID3D11VertexShader *vs = Vs(v, kFull);
   ID3D11PixelShader *ps = Ps(v, "RWByteAddressBuffer n : register(u1); uint4 main(float4 p : SV_Position) : SV_Target { uint2 i = uint2(p.xy); uint was; float d = ddx_fine(p.x * p.x);\n"
                                 "   n.InterlockedAdd(0, 1, was); if ((i.x + i.y) % 3 == 0) discard;\n"
                                 "   n.InterlockedAdd(4, 1, was); return uint4(i, round(d), 1); }\n");
   if (!g_err.empty())
      return r;
   Full(v, vs, ps, 8, 8);
   v.c->OMSetRenderTargetsAndUnorderedAccessViews(1, &rtv, NULL, 1, 1, &u, NULL);
   v.c->Draw(3, 0);
   v.c->ClearState();
   ReadTex(v, rt, 16, r);
   ReadBuf(v, n, r);
   return r;
}

/* Distances in both registers, and one that culls. */
static Words
ClipDistances(Dev &v)
{
   Words r;
   ID3D11PixelShader *ps = Ps(v, "uint4 main(float4 p : SV_Position) : SV_Target { return uint4(p.xy, 1, 2); }\n");
   static const char *const src[2] = {
      "float4 main(uint i : SV_VertexID, out float4 c : SV_ClipDistance0, out float d : SV_ClipDistance1) : SV_Position {\n"
      "   float4 p = float4(i == 1 ? 3 : -1, i == 2 ? -3 : 1, 0.5, 1); c = float4(p.x + 0.7, 1, 1, p.y + 0.8); d = 0.45 - p.x; return p; }\n",
      "float4 main(uint i : SV_VertexID, uint n : SV_InstanceID, out float c : SV_CullDistance) : SV_Position {\n"
      "   float4 p = float4(i == 1 ? 3 : -1, i == 2 ? -3 : 1, 0.5, 1); c = n ? -1 - (float)i : 1 + i; if (n == 0) p.y -= 0.51; return p; }\n" };
   for (int k = 0; k < 2; k++) {
      ID3D11Texture2D *rt = Tex(v, 16, 16, DXGI_FORMAT_R32G32B32A32_UINT, D3D11_BIND_RENDER_TARGET);
      ID3D11RenderTargetView *rtv = Cleared(v, rt);
      ID3D11VertexShader *vs = Vs(v, src[k]);
      if (!g_err.empty())
         return r;
      Full(v, vs, ps, 16, 16);
      v.c->OMSetRenderTargets(1, &rtv, NULL);
      v.c->DrawInstanced(3, 2, 0, 0);
      v.c->ClearState();
      ReadTex(v, rt, 16, r);
   }
   return r;
}

/* ------------------------------------------------------------ outputs */

static Words
Targets(Dev &v)
{
   Words r;
   static const DXGI_FORMAT fmt[8] = { DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R16G16_UINT, DXGI_FORMAT_R8G8B8A8_UNORM,
      DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R8G8B8A8_UINT };
   ID3D11Texture2D *rt[8];
   ID3D11RenderTargetView *rtv[8];
   for (int i = 0; i < 8; i++)
      rtv[i] = Cleared(v, rt[i] = Tex(v, 8, 8, fmt[i], D3D11_BIND_RENDER_TARGET));
   D3D11_BLEND_DESC bd = {};
   bd.IndependentBlendEnable = TRUE;
   for (int i = 0; i < 8; i++) {
      D3D11_RENDER_TARGET_BLEND_DESC &b = bd.RenderTarget[i];
      b.SrcBlend = b.SrcBlendAlpha = D3D11_BLEND_ONE;
      b.DestBlend = b.DestBlendAlpha = D3D11_BLEND_ONE;
      b.BlendOp = b.BlendOpAlpha = i == 3 ? D3D11_BLEND_OP_MAX : D3D11_BLEND_OP_ADD;
      b.BlendEnable = i == 0 || i == 3 || i == 5;
      b.RenderTargetWriteMask = i == 4 ? 5 : i == 7 ? 0xe : 0xf;
   }
   ID3D11BlendState *bs = NULL;
   ok(v.d->CreateBlendState(&bd, &bs), "CreateBlendState");
   ID3D11VertexShader *vs = Vs(v, kFull);
   ID3D11PixelShader *ps = Ps(v,
      "struct O { float4 a : SV_Target0; uint b : SV_Target1; uint2 c : SV_Target2; float4 d : SV_Target3; float4 e : SV_Target4;\n"
      "   float f : SV_Target5; float2 g : SV_Target6; uint4 h : SV_Target7; };\n"
      "O main(float4 p : SV_Position) { O o; uint i = uint(p.y) * 8 + uint(p.x); o.a = i / 255.0; o.b = i * 7; o.c = uint2(i, 5);\n"
      "   o.d = float4(i * 2, 100, 50, 25) / 255; o.e = float4(10, 20, 30, 40) / 255; o.f = i * 0.5; o.g = float2(i, 0.25); o.h = uint4(i, 1, 2, 3); return o; }\n");
   if (!g_err.empty())
      return r;
   for (int i = 0; i < 8; i++) {
      const FLOAT c[4] = { i == 0 || i == 3 ? 0.2f : 3, 0.4f, 0.6f, 0.8f };
      v.c->ClearRenderTargetView(rtv[i], c);
   }
   Full(v, vs, ps, 8, 8);
   v.c->OMSetRenderTargets(8, rtv, NULL);
   v.c->OMSetBlendState(bs, NULL, ~0u);
   v.c->Draw(3, 0);
   v.c->ClearState();
   for (int i = 0; i < 8; i++)
      ReadTex(v, rt[i], 4, r);
   return r;
}

static Words
DualSource(Dev &v)
{
   Words r;
   ID3D11Texture2D *rt = Tex(v, 8, 8, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_RENDER_TARGET);
   ID3D11RenderTargetView *rtv = Cleared(v, rt);
   D3D11_BLEND_DESC bd = {};
   bd.RenderTarget[0] = { TRUE, D3D11_BLEND_SRC1_COLOR, D3D11_BLEND_INV_SRC1_COLOR, D3D11_BLEND_OP_ADD,
                          D3D11_BLEND_SRC1_ALPHA, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, 0xf };
   ID3D11BlendState *bs = NULL;
   ok(v.d->CreateBlendState(&bd, &bs), "CreateBlendState (dual source)");
   ID3D11VertexShader *vs = Vs(v, kFull);
   ID3D11PixelShader *ps = Ps(v,
      "float4 main(float4 p : SV_Position, out float4 k : SV_Target1) : SV_Target0 { uint2 i = uint2(p.xy);\n"
      "   k = float4(i.x & 1, i.y & 1, i.x >> 1 & 1, 1); return float4(i.x * 20, 200, i.y * 20, 51) / 255; }\n");
   if (!g_err.empty())
      return r;
   const FLOAT c[4] = { 0.2f, 0.4f, 0.6f, 0.8f };
   v.c->ClearRenderTargetView(rtv, c);
   Full(v, vs, ps, 8, 8);
   v.c->OMSetRenderTargets(1, &rtv, NULL);
   v.c->OMSetBlendState(bs, NULL, ~0u);
   v.c->Draw(3, 0);
   v.c->ClearState();
   ReadTex(v, rt, 4, r);
   return r;
}

/* A depth buffer tested against and read by the same draw. */
static Words
ReadOnlyDepth(Dev &v)
{
   Words r;
   ID3D11Texture2D *zt = Tex(v, 8, 8, DXGI_FORMAT_R32_TYPELESS, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE),
                   *rt = Tex(v, 8, 8, DXGI_FORMAT_R32G32B32A32_UINT, D3D11_BIND_RENDER_TARGET);
   ID3D11RenderTargetView *rtv = Cleared(v, rt);
   ID3D11DepthStencilView *z = NULL, *ro = NULL;
   ID3D11ShaderResourceView *zs = NULL;
   D3D11_DEPTH_STENCIL_VIEW_DESC zd = {};
   zd.Format = DXGI_FORMAT_D32_FLOAT;
   zd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
   ID3D11VertexShader *vs = Vs(v, kFull);
   ID3D11PixelShader *put = Ps(v, "float main(float4 p : SV_Position) : SV_Depth { return (uint(p.x) + uint(p.y) * 8) / 64.0; }\n"),
                     *get = Ps(v, "Texture2D<float> t : register(t0); uint4 main(float4 p : SV_Position) : SV_Target {\n"
                                  "   return uint4(asuint(t.Load(int3(p.xy, 0))), asuint(t.Load(int3(7 - p.xy, 0))), 1, 2); }\n");
   if (!g_err.empty() || !ok(v.d->CreateDepthStencilView(zt, &zd, &z), "CreateDepthStencilView"))
      return r;
   zd.Flags = D3D11_DSV_READ_ONLY_DEPTH;
   D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
   sd.Format = DXGI_FORMAT_R32_FLOAT;
   sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
   sd.Texture2D.MipLevels = 1;
   if (!ok(v.d->CreateDepthStencilView(zt, &zd, &ro), "CreateDepthStencilView (read only)") ||
       !ok(v.d->CreateShaderResourceView(zt, &sd, &zs), "CreateShaderResourceView"))
      return r;
   const FLOAT none[4] = { 9, 9, 9, 9 };
   v.c->ClearRenderTargetView(rtv, none);
   v.c->ClearDepthStencilView(z, D3D11_CLEAR_DEPTH, 1, 0);
   Full(v, vs, put, 8, 8);
   v.c->OMSetRenderTargets(0, NULL, z);      /* a shader that writes none leaves its targets undefined */
   v.c->Draw(3, 0);
   v.c->OMSetRenderTargets(1, &rtv, ro);
   v.c->PSSetShader(get, NULL, 0);
   v.c->PSSetShaderResources(0, 1, &zs);
   /* The default state writes depth: through this view nothing may be. */
   v.c->Draw(3, 0);
   v.c->Draw(3, 0);
   v.c->ClearState();
   ReadTex(v, rt, 16, r);
   Words w = Pixels(v, 8, 8, "Texture2D<float> t : register(t0); uint4 main(float4 p : SV_Position) : SV_Target {\n"
                             "   return asuint(t.Load(int3(p.xy, 0))); }\n", { zs });
   r.insert(r.end(), w.begin(), w.end());
   return r;
}

/* Typed views of every shape, a counter and a consume buffer, from draws. */
static Words
PixelUavShapes(Dev &v)
{
   Words r;
   UINT start[32];
   for (UINT i = 0; i < 32; i++)
      start[i] = i * 3 + 1;
   ID3D11Texture2D *arr = NULL, *img = Tex(v, 8, 4, DXGI_FORMAT_R32_UINT, D3D11_BIND_UNORDERED_ACCESS),
                   *rt = Tex(v, 8, 4, DXGI_FORMAT_R32G32B32A32_UINT, D3D11_BIND_RENDER_TARGET);
   ID3D11Texture3D *vol = NULL;
   D3D11_TEXTURE2D_DESC ad = { 8, 4, 1, 3, DXGI_FORMAT_R32_UINT, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, 0 };
   D3D11_TEXTURE3D_DESC vd = { 8, 4, 2, 1, DXGI_FORMAT_R32_FLOAT, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, 0 };
   ok(v.d->CreateTexture2D(&ad, NULL, &arr), "CreateTexture2D (array)");
   ok(v.d->CreateTexture3D(&vd, NULL, &vol), "CreateTexture3D");
   ID3D11Buffer *typed = Plain(v, NULL, 128, D3D11_BIND_UNORDERED_ACCESS), *cons = Buf(v, start, 128, 4), *cnt = Buf(v, NULL, 256, 4),
                *counts = Buf(v, NULL, 16, 0);
   ID3D11UnorderedAccessView *u[7] = {};
   ID3D11RenderTargetView *rtv = Cleared(v, rt);
   ID3D11VertexShader *vs = Vs(v, kFull);
   ID3D11PixelShader *ps = Ps(v,
      "RWTexture2DArray<uint> a : register(u1); RWTexture3D<float> b : register(u2); RWTexture2D<uint> c : register(u3); RWBuffer<uint> d : register(u4);\n"
      "ConsumeStructuredBuffer<uint> e : register(u5); RWStructuredBuffer<uint> f : register(u6);\n"
      "uint4 main(float4 p : SV_Position) : SV_Target { uint2 i = uint2(p.xy); uint n = i.y * 8 + i.x, was;\n"
      "   a[uint3(i, n % 3)] = n + 1; b[uint3(i, n & 1)] = n * 0.5; InterlockedAdd(c[uint2(i.x, 0)], n, was); InterlockedOr(c[uint2(7 - i.x, 1)], 1u << i.y);\n"
      "   InterlockedCompareExchange(c[uint2(i.x, 3)], 0, i.x + 100, was); if (n < 31) d[31 - n] = n * n; InterlockedXor(d[0], n + 1);\n"
      "   uint k = f.IncrementCounter(); f[k] = n + 1000; if (i.x < 4) f[32 + n / 8 * 4 + i.x] = e.Consume() * 0 + 5;\n"
      "   uint w, h; c.GetDimensions(w, h); return uint4(w, h, c[uint2(i.x, 2)], n); }\n");
   if (!g_err.empty())
      return r;
   ok(v.d->CreateUnorderedAccessView(arr, NULL, &u[1]), "CreateUnorderedAccessView (array)");
   ok(v.d->CreateUnorderedAccessView(vol, NULL, &u[2]), "CreateUnorderedAccessView (3D)");
   ok(v.d->CreateUnorderedAccessView(img, NULL, &u[3]), "CreateUnorderedAccessView");
   D3D11_UNORDERED_ACCESS_VIEW_DESC td = {};
   td.Format = DXGI_FORMAT_R32_UINT;
   td.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
   td.Buffer.NumElements = 32;
   ok(v.d->CreateUnorderedAccessView(typed, &td, &u[4]), "CreateUnorderedAccessView (typed buffer)");
   u[5] = Uav(v, cons, 32, D3D11_BUFFER_UAV_FLAG_APPEND);
   u[6] = Uav(v, cnt, 64, D3D11_BUFFER_UAV_FLAG_COUNTER);
   if (!g_err.empty())
      return r;
   for (int i = 1; i < 4; i++)
      Cleared(v, u[i]);
   const UINT init[6] = { 0, 0, 0, 0, 32, 0 };
   Full(v, vs, ps, 8, 4);
   v.c->OMSetRenderTargetsAndUnorderedAccessViews(1, &rtv, NULL, 1, 6, u + 1, init);
   v.c->Draw(3, 0);
   v.c->CopyStructureCount(counts, 0, u[5]);
   v.c->CopyStructureCount(counts, 4, u[6]);
   v.c->ClearState();
   ReadTex(v, rt, 16, r);
   ReadTex(v, img, 4, r);
   ReadBuf(v, typed, r);
   ReadBuf(v, counts, r);
   Words l;
   ReadBuf(v, cnt, l);
   if (l.size() == 64)
      std::sort(l.begin(), l.begin() + 32);
   r.insert(r.end(), l.begin(), l.end());
   for (UINT s = 0; s < 3; s++) {
      ID3D11Texture2D *flat = Tex(v, 8, 4, DXGI_FORMAT_R32_UINT, D3D11_BIND_SHADER_RESOURCE);
      if (!flat)
         return r;
      v.c->CopySubresourceRegion(flat, 0, 0, 0, 0, arr, s, NULL);
      ReadTex(v, flat, 4, r);
   }
   ID3D11Texture3D *stage = NULL;
   vd.Usage = D3D11_USAGE_STAGING;
   vd.BindFlags = 0;
   vd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
   if (!ok(v.d->CreateTexture3D(&vd, NULL, &stage), "CreateTexture3D (staging)"))
      return r;
   v.c->CopyResource(stage, vol);
   D3D11_MAPPED_SUBRESOURCE m;
   if (ok(v.c->Map(stage, 0, D3D11_MAP_READ, 0, &m), "Map (3D)")) {
      for (UINT i = 0; i < 8; i++) {
         const UINT *w = (const UINT *)((const BYTE *)m.pData + i / 4 * m.DepthPitch + i % 4 * m.RowPitch);
         r.insert(r.end(), w, w + 8);
      }
      v.c->Unmap(stage, 0);
   }
   return r;
}

/* ------------------------------------------------------------ commands */

/* Arguments a compute shader wrote, for a dispatch and both draws. */
static Words
Indirect(Dev &v, ID3D11DeviceContext *c)
{
   Words r;
   ID3D11Buffer *args = Plain(v, NULL, 64, D3D11_BIND_UNORDERED_ACCESS,
                              D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS | D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS),
                *out = Buf(v, NULL, 64, 0);
   UINT16 index[10] = { 9, 9, 9, 0, 1, 2, 0, 1, 2, 0 };
   ID3D11Buffer *ib = Plain(v, index, sizeof index, D3D11_BIND_INDEX_BUFFER);
   ID3D11UnorderedAccessView *u[2] = { Uav(v, args, 16, D3D11_BUFFER_UAV_FLAG_RAW), Uav(v, out, 16, D3D11_BUFFER_UAV_FLAG_RAW) },
                             *off[2] = {};
   ID3D11ComputeShader *write = Cs(v,
      "RWByteAddressBuffer a : register(u0); [numthreads(1, 1, 1)] void main() { a.Store3(4, uint3(3, 2, 1));\n"
      "   a.Store4(16, uint4(3, 2, 1, 0)); a.Store4(32, uint4(3, 2, 3, 1)); a.Store(48, 0); }\n"),
      *count = Cs(v, "RWByteAddressBuffer o : register(u1); [numthreads(2, 1, 1)] void main(uint3 g : SV_GroupID) { uint x;\n"
                     "   o.InterlockedAdd(0, 1, x); o.InterlockedMax(4, g.x + 10 * g.y, x); }\n");
   ID3D11VertexShader *vs = Vs(v,
      "float4 main(uint i : SV_VertexID, uint n : SV_InstanceID, out nointerpolation uint o : O) : SV_Position { uint k = i % 3; o = n + 1;\n"
      "   return float4((k == 1 ? 3 : -1) + n, k == 2 ? -3 : 1, 0.5, 1); }\n");
   ID3D11PixelShader *ps = Ps(v, "uint4 main(float4 p : SV_Position, nointerpolation uint o : O) : SV_Target { return uint4(o, uint2(p.xy), 3); }\n");
   ID3D11Texture2D *rt[2];
   ID3D11RenderTargetView *rtv[2];
   for (int i = 0; i < 2; i++)
      rtv[i] = Cleared(v, rt[i] = Tex(v, 8, 8, DXGI_FORMAT_R32G32B32A32_UINT, D3D11_BIND_RENDER_TARGET));
   if (!g_err.empty())
      return r;
   Dev on = { v.d, c, v.level };
   c->CSSetUnorderedAccessViews(0, 2, u, NULL);
   c->CSSetShader(write, NULL, 0);
   c->Dispatch(1, 1, 1);
   c->CSSetShader(count, NULL, 0);
   c->CSSetUnorderedAccessViews(0, 1, off, NULL);      /* arguments are not to be a view at the same time */
   c->DispatchIndirect(args, 4);
   c->CSSetUnorderedAccessViews(0, 2, off, NULL);
   for (int i = 0; i < 2; i++) {
      const FLOAT none[4] = { 7, 7, 7, 7 };
      c->ClearRenderTargetView(rtv[i], none);
      Full(on, vs, ps, 8, 8);
      c->OMSetRenderTargets(1, &rtv[i], NULL);
      c->IASetIndexBuffer(ib, DXGI_FORMAT_R16_UINT, 0);
      if (i)
         c->DrawIndexedInstancedIndirect(args, 32);
      else
         c->DrawInstancedIndirect(args, 16);
   }
   c->ClearState();
   if (c != v.c) {
      ID3D11CommandList *l = NULL;
      if (!ok(c->FinishCommandList(FALSE, &l), "FinishCommandList"))
         return r;
      v.c->ExecuteCommandList(l, FALSE);
   }
   ReadBuf(v, args, r);
   ReadBuf(v, out, r);
   ReadTex(v, rt[0], 16, r);
   ReadTex(v, rt[1], 16, r);
   return r;
}

static Words IndirectNow(Dev &v) { return Indirect(v, v.c); }

static Words
IndirectDeferred(Dev &v)
{
   ID3D11DeviceContext *dc = NULL;
   if (!ok(v.d->CreateDeferredContext(0, &dc), "CreateDeferredContext"))
      return {};
   return Indirect(v, dc);
}

/* ------------------------------------------- geometry and tessellation */

/* A stage's shader, or a SKIP that names the stage the driver has not. */
static bool
Stage(HRESULT hr, const char *why)
{
   if (SUCCEEDED(hr))
      return true;
   if (hr == E_OUTOFMEMORY || hr == E_NOTIMPL || hr == E_INVALIDARG)
      g_skip = why;
   else
      ok(hr, why);
   return false;
}

static ID3D11GeometryShader *
Gs(Dev &v, const char *src)
{
   ID3DBlob *b = Compile(src, "gs_5_0");
   ID3D11GeometryShader *s = NULL;
   if (b)
      Stage(v.d->CreateGeometryShader(b->GetBufferPointer(), b->GetBufferSize(), NULL, &s), "the driver has no geometry shaders");
   return s;
}

static const char kPoints[] =      /* vertex n at the middle of cell n of 4x4 */
   "struct V { float4 p : SV_Position; uint n : N; };\n"
   "V main(uint i : SV_VertexID) { V v; v.p = float4((i % 4 + 0.5) / 2 - 1, 1 - (i / 4 % 4 + 0.5) / 2, 0.5, 1); v.n = i; return v; }\n";

/* Points to quads, four instances to four slices, and a primitive id. */
static Words
Geometry(Dev &v)
{
   Words r;
   ID3D11GeometryShader *gs = Gs(v,
      "struct V { float4 p : SV_Position; uint n : N; };\n"
      "struct G { float4 p : SV_Position; nointerpolation uint n : N; nointerpolation uint id : ID; uint s : SV_RenderTargetArrayIndex; };\n"
      "[instance(3)] [maxvertexcount(8)] void main(point V v[1], uint id : SV_PrimitiveID, uint k : SV_GSInstanceID, inout TriangleStream<G> o) {\n"
      "   float off = (v[0].n + k) % 4 == 3 ? 9 : 0;\n"      /* no early return: WARP then skips the later instances */
      "   G g; g.n = v[0].n * 10 + k; g.id = id * 100 + k; g.s = k;\n"
      "   for (uint i = 0; i < 4; i++) { g.p = v[0].p + float4((i & 1 ? 0.2 : -0.2) + k * 0.01 + off, i & 2 ? -0.2 : 0.2, 0, 0); o.Append(g); } o.RestartStrip(); }\n");
   if (!gs)
      return r;
   ID3D11Texture2D *rt = NULL;
   D3D11_TEXTURE2D_DESC d = { 32, 32, 1, 3, DXGI_FORMAT_R32G32B32A32_UINT, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0 };
   ok(v.d->CreateTexture2D(&d, NULL, &rt), "CreateTexture2D (slices)");
   ID3D11RenderTargetView *rtv = Cleared(v, rt);
   ID3D11VertexShader *vs = Vs(v, kPoints);
   ID3D11PixelShader *ps = Ps(v, "uint4 main(float4 p : SV_Position, nointerpolation uint n : N, nointerpolation uint id : ID) : SV_Target { return uint4(n, id, uint2(p.xy)); }\n");
   if (!g_err.empty())
      return r;
   const FLOAT none[4] = {};
   v.c->ClearRenderTargetView(rtv, none);
   Full(v, vs, ps, 32, 32);
   v.c->GSSetShader(gs, NULL, 0);
   v.c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
   v.c->OMSetRenderTargets(1, &rtv, NULL);
   v.c->Draw(16, 0);
   v.c->ClearState();
   for (UINT s = 0; s < 3; s++) {
      ID3D11Texture2D *flat = Tex(v, 32, 32, DXGI_FORMAT_R32G32B32A32_UINT, D3D11_BIND_SHADER_RESOURCE);
      if (!flat)
         return r;
      v.c->CopySubresourceRegion(flat, 0, 0, 0, 0, rt, s, NULL);
      ReadTex(v, flat, 16, r);
   }
   return r;
}

static Words
Viewports(Dev &v)
{
   Words r;
   ID3D11GeometryShader *gs = Gs(v,
      "struct V { float4 p : SV_Position; uint n : N; };\n"
      "struct G { float4 p : SV_Position; nointerpolation uint n : N; uint s : SV_ViewportArrayIndex; };\n"
      "[maxvertexcount(3)] void main(point V v[1], inout TriangleStream<G> o) { G g; g.n = g.s = v[0].n;\n"
      "   for (uint i = 0; i < 3; i++) { g.p = float4(i == 1 ? 3 : -1, i == 2 ? -3 : 1, 0.5, 1); o.Append(g); } }\n");
   if (!gs)
      return r;
   ID3D11Texture2D *rt = Tex(v, 32, 32, DXGI_FORMAT_R32G32B32A32_UINT, D3D11_BIND_RENDER_TARGET);
   ID3D11RenderTargetView *rtv = Cleared(v, rt);
   ID3D11VertexShader *vs = Vs(v, kPoints);
   ID3D11PixelShader *ps = Ps(v, "uint4 main(float4 p : SV_Position, nointerpolation uint n : N) : SV_Target { return uint4(n + 1, uint2(p.xy), 1); }\n");
   D3D11_VIEWPORT vp[16];
   D3D11_RECT sc[16];
   for (LONG i = 0; i < 16; i++) {
      vp[i] = { (FLOAT)(i % 4 * 8), (FLOAT)(i / 4 * 8), 7, 7, 0, 1 };
      sc[i] = { i % 4 * 8 + (i & 1), i / 4 * 8, i % 4 * 8 + 6, i / 4 * 8 + 5 };
   }
   D3D11_RASTERIZER_DESC rd = {};
   rd.FillMode = D3D11_FILL_SOLID;
   rd.CullMode = D3D11_CULL_NONE;
   rd.DepthClipEnable = rd.ScissorEnable = TRUE;
   ID3D11RasterizerState *rs = NULL;
   if (!g_err.empty() || !ok(v.d->CreateRasterizerState(&rd, &rs), "CreateRasterizerState"))
      return r;
   Full(v, vs, ps, 32, 32);
   v.c->RSSetViewports(16, vp);
   v.c->RSSetScissorRects(16, sc);
   v.c->RSSetState(rs);
   v.c->GSSetShader(gs, NULL, 0);
   v.c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
   v.c->OMSetRenderTargets(1, &rtv, NULL);
   v.c->Draw(16, 0);
   v.c->ClearState();
   ReadTex(v, rt, 16, r);
   return r;
}

/* The slice and the viewport as inputs of the pixel shader. With a geometry
 * shader: every point to one of three slices, through one of five viewports
 * and scissors, the last of them never set. Without one: both are 0, also on a
 * view that starts at the second slice. No two quads overlap: a driver that
 * draws once for each viewport does not keep their order. */
static Words
LayerInput(Dev &v, bool geometry)
{
   Words r;
   ID3D11GeometryShader *gs = NULL;
   if (geometry && !(gs = Gs(v,
      "struct V { float4 p : SV_Position; uint n : N; };\n"
      "struct G { float4 p : SV_Position; nointerpolation uint n : N; uint s : SV_RenderTargetArrayIndex; uint w : SV_ViewportArrayIndex; };\n"
      "[maxvertexcount(4)] void main(point V v[1], inout TriangleStream<G> o) { G g; g.n = v[0].n; g.s = v[0].n % 3; g.w = v[0].n % 5;\n"
      "   for (uint i = 0; i < 4; i++) { g.p = v[0].p + float4(i & 1 ? 0.1 : -0.1, i & 2 ? -0.1 : 0.1, 0, 0); o.Append(g); } }\n")))
      return r;
   ID3D11Texture2D *rt = NULL;
   ID3D11RenderTargetView *rtv = NULL;
   D3D11_TEXTURE2D_DESC d = { 32, 32, 1, 4, DXGI_FORMAT_R32G32B32A32_UINT, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0 };
   D3D11_RENDER_TARGET_VIEW_DESC vd = {};
   vd.Format = d.Format;
   vd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
   vd.Texture2DArray.FirstArraySlice = 1;
   vd.Texture2DArray.ArraySize = 3;
   if (!ok(v.d->CreateTexture2D(&d, NULL, &rt), "CreateTexture2D (slices)") ||
       !ok(v.d->CreateRenderTargetView(rt, &vd, &rtv), "CreateRenderTargetView (slices)"))
      return r;
   ID3D11VertexShader *vs = Vs(v, geometry ? kPoints : kFull);
   ID3D11PixelShader *ps = Ps(v, geometry ?
      "uint4 main(float4 p : SV_Position, nointerpolation uint n : N, uint s : SV_RenderTargetArrayIndex, uint w : SV_ViewportArrayIndex) : SV_Target {\n"
      "   return uint4(n + 1, s, w, uint(p.x) + uint(p.y) * 256); }\n" :
      "uint4 main(float4 p : SV_Position, uint s : SV_RenderTargetArrayIndex, uint w : SV_ViewportArrayIndex) : SV_Target {\n"
      "   return uint4(7, s, w, uint(p.x) + uint(p.y) * 256); }\n");
   D3D11_VIEWPORT vp[4];
   D3D11_RECT sc[4];
   for (LONG i = 0; i < 4; i++) {
      vp[i] = { (FLOAT)i, (FLOAT)(i * 2), (FLOAT)(30 - i), (FLOAT)(24 + i), 0, 1 };
      sc[i] = { i, 0, 31, 32 - i };
   }
   D3D11_RASTERIZER_DESC rd = {};
   rd.FillMode = D3D11_FILL_SOLID;
   rd.CullMode = D3D11_CULL_NONE;
   rd.DepthClipEnable = rd.ScissorEnable = TRUE;
   ID3D11RasterizerState *rs = NULL;
   if (!g_err.empty() || !ok(v.d->CreateRasterizerState(&rd, &rs), "CreateRasterizerState"))
      return r;
   const FLOAT none[4] = {};
   v.c->ClearRenderTargetView(rtv, none);
   Full(v, vs, ps, 32, 32);
   v.c->RSSetViewports(4, vp);
   v.c->RSSetScissorRects(4, sc);
   v.c->RSSetState(rs);
   if (geometry) {
      v.c->GSSetShader(gs, NULL, 0);
      v.c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
   }
   v.c->OMSetRenderTargets(1, &rtv, NULL);
   v.c->Draw(geometry ? 16 : 3, 0);
   v.c->ClearState();
   for (UINT s = 1; s < 4; s++) {
      ID3D11Texture2D *flat = Tex(v, 32, 32, DXGI_FORMAT_R32G32B32A32_UINT, D3D11_BIND_SHADER_RESOURCE);
      if (!flat)
         return r;
      v.c->CopySubresourceRegion(flat, 0, 0, 0, 0, rt, s, NULL);
      ReadTex(v, flat, 16, r);
   }
   return r;
}

static Words LayerRead(Dev &v) { return LayerInput(v, true); }
static Words LayerZero(Dev &v) { return LayerInput(v, false); }

/* What a vertex shader wrote, without a geometry shader, then drawn again
 * by DrawAuto; and what two streams wrote. */
static Words
StreamOut(Dev &v)
{
   Words r;
   ID3DBlob *vb = Compile(kPoints, "vs_5_0");
   ID3D11VertexShader *vs = Vs(v, kPoints);
   ID3D11GeometryShader *so = NULL;
   if (!vb || !vs)
      return r;
   static const D3D11_SO_DECLARATION_ENTRY decl[2] = { { 0, "SV_Position", 0, 0, 4, 0 }, { 0, "N", 0, 0, 1, 0 } };
   const UINT stride = 20;
   if (!Stage(v.d->CreateGeometryShaderWithStreamOutput(vb->GetBufferPointer(), vb->GetBufferSize(), decl, 2, &stride, 1,
                                                        D3D11_SO_NO_RASTERIZED_STREAM, NULL, &so), "the driver has no stream output"))
      return r;
   ID3D11Buffer *b = Plain(v, NULL, 400, D3D11_BIND_STREAM_OUTPUT | D3D11_BIND_VERTEX_BUFFER);
   ID3D11Query *q = Query(v, D3D11_QUERY_SO_STATISTICS);
   if (!g_err.empty())
      return r;
   const UINT zero = 0;
   v.c->Begin(q);
   v.c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
   v.c->VSSetShader(vs, NULL, 0);
   v.c->GSSetShader(so, NULL, 0);
   v.c->SOSetTargets(1, &b, &zero);
   v.c->Draw(7, 0);
   v.c->Draw(5, 3);
   v.c->ClearState();
   v.c->End(q);
   D3D11_QUERY_DATA_SO_STATISTICS st = {};
   Wait(v, q, &st, sizeof st, "GetData (stream output)");
   r.push_back((UINT)st.NumPrimitivesWritten);
   r.push_back((UINT)st.PrimitivesStorageNeeded);
   ReadBuf(v, b, r);
   if (r.size() == 102)
      printf("     SV_VertexID of the first vertex of Draw(5, 3): %u\n", r[2 + 7 * 5 + 4]);

   static const char again[] = "struct V { float4 p : SV_Position; uint n : N; }; V main(float4 p : POS, uint n : N) { V v; v.p = p; v.n = n; return v; }\n";
   static const D3D11_INPUT_ELEMENT_DESC el[2] = { { "POS", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
                                                   { "N", 0, DXGI_FORMAT_R32_UINT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0 } };
   ID3DBlob *ab = Compile(again, "vs_5_0");
   ID3D11InputLayout *il = NULL;
   ID3D11VertexShader *vs2 = Vs(v, again);
   ID3D11Texture2D *rt = Tex(v, 4, 4, DXGI_FORMAT_R32G32B32A32_UINT, D3D11_BIND_RENDER_TARGET);
   ID3D11RenderTargetView *rtv = Cleared(v, rt);
   ID3D11PixelShader *ps = Ps(v, "uint4 main(float4 p : SV_Position, nointerpolation uint n : N) : SV_Target { return uint4(n + 1, uint2(p.xy), 1); }\n");
   if (!ab || !g_err.empty() || !ok(v.d->CreateInputLayout(el, 2, ab->GetBufferPointer(), ab->GetBufferSize(), &il), "CreateInputLayout"))
      return r;
   Full(v, vs2, ps, 4, 4);
   v.c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
   v.c->IASetInputLayout(il);
   v.c->IASetVertexBuffers(0, 1, &b, &stride, &zero);
   v.c->OMSetRenderTargets(1, &rtv, NULL);
   v.c->DrawAuto();
   v.c->ClearState();
   ReadTex(v, rt, 16, r);
   return r;
}

static Words
Streams(Dev &v)
{
   Words r;
   ID3DBlob *b = Compile(
      "struct V { float4 p : SV_Position; uint n : N; }; struct A { uint a : A; }; struct B { uint2 b : B; };\n"
      "[maxvertexcount(4)] void main(point V v[1], inout PointStream<A> s0, inout PointStream<B> s1) { A a; B b;\n"
      "   a.a = v[0].n; s0.Append(a); if (v[0].n & 1) { b.b = uint2(v[0].n * 3, 7); s1.Append(b); a.a += 100; s0.Append(a); } }\n", "gs_5_0");
   static const D3D11_SO_DECLARATION_ENTRY decl[2] = { { 0, "A", 0, 0, 1, 0 }, { 1, "B", 0, 0, 2, 1 } };
   const UINT stride[2] = { 4, 8 }, zero[2] = {};
   ID3D11GeometryShader *gs = NULL;
   if (!b || !Stage(v.d->CreateGeometryShaderWithStreamOutput(b->GetBufferPointer(), b->GetBufferSize(), decl, 2, stride, 2,
                                                              D3D11_SO_NO_RASTERIZED_STREAM, NULL, &gs), "the driver has no geometry shaders"))
      return r;
   ID3D11Buffer *o[2] = { Plain(v, NULL, 128, D3D11_BIND_STREAM_OUTPUT), Plain(v, NULL, 128, D3D11_BIND_STREAM_OUTPUT) };
   ID3D11VertexShader *vs = Vs(v, kPoints);
   if (!g_err.empty())
      return r;
   v.c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
   v.c->VSSetShader(vs, NULL, 0);
   v.c->GSSetShader(gs, NULL, 0);
   v.c->SOSetTargets(2, o, zero);
   v.c->Draw(9, 0);
   v.c->ClearState();
   ReadBuf(v, o[0], r);
   ReadBuf(v, o[1], r);
   return r;
}

/* (WARP draws the lines of isolines differently from one device to the next:
 * their points here.) Patches of each domain and partitioning, filled, and bent, so that the
 * outline shows where the tessellator put its points. */
static Words
Tessellated(Dev &v, const char *domain, const char *partitioning, FLOAT factor)
{
   Words r;
   const bool tri = !strcmp(domain, "tri"), line = !strcmp(domain, "isoline");
   char hs[2000], ds[1200];
   snprintf(hs, sizeof hs,
      "struct V { float4 p : SV_Position; uint n : N; }; struct H { float2 p : P; uint n : N; };\n"
      "struct C { float e[%d] : SV_TessFactor; %s uint k : K; };\n"
      "C Patch(InputPatch<V, %d> v, uint id : SV_PrimitiveID) { C c; for (uint i = 0; i < %d; i++) c.e[i] = %f + i * 0.5; %s c.k = id + 1; return c; }\n"
      "[domain(\"%s\")] [partitioning(\"%s\")] [outputtopology(\"%s\")] [outputcontrolpoints(%d)] [patchconstantfunc(\"Patch\")]\n"
      "H main(InputPatch<V, %d> v, uint i : SV_OutputControlPointID) { H h; h.p = v[i].p.xy; h.n = v[i].n; return h; }\n",
      tri ? 3 : line ? 2 : 4, line ? "" : tri ? "float in_ : SV_InsideTessFactor;" : "float in_[2] : SV_InsideTessFactor;", tri ? 3 : 4,
      tri ? 3 : line ? 2 : 4, factor, line ? "" : tri ? "c.in_ = c.e[0];" : "c.in_[0] = c.e[0]; c.in_[1] = c.e[1];",
      domain, partitioning, line ? "point" : "triangle_cw", tri ? 3 : 4, tri ? 3 : 4);
   snprintf(ds, sizeof ds,
      "struct H { float2 p : P; uint n : N; }; struct C { float e[%d] : SV_TessFactor; %s uint k : K; };\n"
      "struct D { float4 p : SV_Position; nointerpolation uint k : K; };\n"
      "[domain(\"%s\")] D main(C c, float%d u : SV_DomainLocation, const OutputPatch<H, %d> h) { D d; float2 q = %s;\n"
      "   q.y *= 1 - 0.6 * u.x * u.x; d.p = float4(q, 0.5, 1); d.k = c.k; return d; }\n",
      tri ? 3 : line ? 2 : 4, line ? "" : tri ? "float in_ : SV_InsideTessFactor;" : "float in_[2] : SV_InsideTessFactor;",
      domain, tri ? 3 : 2, tri ? 3 : 4,
      tri ? "h[0].p * u.x + h[1].p * u.y + h[2].p * u.z" : "lerp(lerp(h[0].p, h[1].p, u.x), lerp(h[2].p, h[3].p, u.x), u.y)");
   ID3DBlob *hb = Compile(hs, "hs_5_0"), *db = Compile(ds, "ds_5_0");
   ID3D11HullShader *h = NULL;
   ID3D11DomainShader *d = NULL;
   if (!hb || !db || !Stage(v.d->CreateHullShader(hb->GetBufferPointer(), hb->GetBufferSize(), NULL, &h), "the driver has no hull shaders") ||
       !Stage(v.d->CreateDomainShader(db->GetBufferPointer(), db->GetBufferSize(), NULL, &d), "the driver has no domain shaders"))
      return r;
   ID3D11VertexShader *vs = Vs(v,
      "struct V { float4 p : SV_Position; uint n : N; }; V main(uint i : SV_VertexID) { V v; uint k = i & 3;\n"
      "   v.p = float4(k & 1 ? 0.83 : -0.87, k & 2 ? -0.79 : 0.91, 0.5, 1); v.n = i; return v; }\n");
   ID3D11PixelShader *ps = Ps(v, "uint4 main(float4 p : SV_Position, nointerpolation uint k : K) : SV_Target { return uint4(k, 1, 2, 3); }\n");
   ID3D11Texture2D *rt = Tex(v, 32, 32, DXGI_FORMAT_R32G32B32A32_UINT, D3D11_BIND_RENDER_TARGET);
   ID3D11RenderTargetView *rtv = Cleared(v, rt);
   D3D11_RASTERIZER_DESC rd = {};
   rd.FillMode = D3D11_FILL_SOLID;
   rd.CullMode = strncmp(partitioning, "fractional", 10) ? D3D11_CULL_BACK : D3D11_CULL_NONE;   /* the winding */
   rd.DepthClipEnable = TRUE;
   ID3D11RasterizerState *rs = NULL;
   ID3D11Query *q = Query(v, D3D11_QUERY_PIPELINE_STATISTICS);
   if (!g_err.empty() || !ok(v.d->CreateRasterizerState(&rd, &rs), "CreateRasterizerState"))
      return r;
   const FLOAT none[4] = {};
   v.c->ClearRenderTargetView(rtv, none);
   Full(v, vs, ps, 32, 32);
   v.c->Begin(q);
   v.c->HSSetShader(h, NULL, 0);
   v.c->DSSetShader(d, NULL, 0);
   v.c->RSSetState(rs);
   v.c->IASetPrimitiveTopology(tri ? D3D11_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST : D3D11_PRIMITIVE_TOPOLOGY_4_CONTROL_POINT_PATCHLIST);
   v.c->OMSetRenderTargets(1, &rtv, NULL);
   v.c->Draw(tri ? 3 : 4, 0);
   v.c->End(q);
   v.c->ClearState();
   D3D11_QUERY_DATA_PIPELINE_STATISTICS st = {};
   Wait(v, q, &st, sizeof st, "GetData (pipeline statistics)");
   r.push_back((UINT)st.CInvocations);      /* primitives the tessellator made */
   ReadTex(v, rt, 16, r);
   return r;
}

static Words TessTri(Dev &v) { return Tessellated(v, "tri", "integer", 5.2f); }
static Words TessQuad(Dev &v) { return Tessellated(v, "quad", "fractional_odd", 6.3f); }
static Words TessEven(Dev &v) { return Tessellated(v, "tri", "fractional_even", 4.7f); }
static Words TessPow2(Dev &v) { return Tessellated(v, "quad", "pow2", 5.0f); }
static Words TessLine(Dev &v) { return Tessellated(v, "isoline", "integer", 4.0f); }

/* ------------------------------------------------------------- answers */

/* What a device says of itself that 11_0 fixes; 1 for each that holds. */
static Words
Answers(Dev &v)
{
   Words r;
   D3D11_FEATURE_DATA_D3D10_X_HARDWARE_OPTIONS x = {};
   v.d->CheckFeatureSupport(D3D11_FEATURE_D3D10_X_HARDWARE_OPTIONS, &x, sizeof x);
   r.push_back(x.ComputeShaders_Plus_RawAndStructuredBuffers_Via_Shader_4_x != 0);
   r.push_back(v.d->GetFeatureLevel() >= D3D_FEATURE_LEVEL_11_0);
   return r;
}

#include "fl11formats.h"

/* Microsoft's table for 11_0 against the device's answers, one line a
 * format that lacks something. Listed, not judged: the counts are for
 * docs/D3D11-FL11.md. */
static void
Requirements(Dev &v)
{
   UINT formats = 0, no4 = 0, no8 = 0, need4 = 0, need8 = 0;
   for (auto &q : kRequired) {
      UINT s = 0, l4 = 0, l8 = 0;
      D3D11_FEATURE_DATA_FORMAT_SUPPORT2 s2 = { (DXGI_FORMAT)q.format, 0 };
      v.d->CheckFormatSupport((DXGI_FORMAT)q.format, &s);
      v.d->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &s2, sizeof s2);
      v.d->CheckMultisampleQualityLevels((DXGI_FORMAT)q.format, 4, &l4);
      v.d->CheckMultisampleQualityLevels((DXGI_FORMAT)q.format, 8, &l8);
      const UINT miss = q.support & ~s, miss2 = q.support2 & ~s2.OutFormatSupport2;
      const bool m4 = (q.samples & 4) && !l4, m8 = (q.samples & 8) && !l8;
      need4 += (q.samples & 4) != 0;
      need8 += (q.samples & 8) != 0;
      no4 += m4;
      no8 += m8;
      formats += miss || miss2;
      if (miss || miss2 || m4 || m8)
         printf("REQ  %-28s missing 0x%07x/%02x%s%s\n", q.name, miss, miss2, m4 ? " 4x" : "", m8 ? " 8x" : "");
   }
   printf("REQ  %u of %u formats lack something besides samples; 4x missing on %u of %u, 8x on %u of %u\n", formats,
          (UINT)ARRAYSIZE(kRequired), no4, need4, no8, need8);
}

#define FL11_CASES \
   { "cube map arrays", CubeArrays }, \
   { "Gather of a cube map array", CubeArrayGather }, \
   { "textures of 16384 and 2048 slices", Large }, \
   { "SetResourceMinLOD", MinLod }, \
   { "sampler states", Samplers }, \
   { "typed buffers", TypedBuffers }, \
   { "typed buffers, reads past the end", TypedOutside }, \
   { "typed buffers of three floats", TypedBuffers3 }, \
   { "bit instructions", Bits }, \
   { "msad4", Msad }, \
   { "subroutines", Subroutines }, \
   { "class linkage", Linkage }, \
   { "14 constant buffers", Constants }, \
   { "24 buffers in a pixel shader", Buffers24 }, \
   { "60 buffers in a pixel shader", Buffers60 }, \
   { "coverage and evaluation, one sample", SampleInputs }, \
   { "sample rate shading and masks, 4x", SampleShaded }, \
   { "sample rate, the coverage read, 4x", SampleCoverage }, \
   { "discard", Discard }, \
   { "clip and cull distances", ClipDistances }, \
   { "8 targets, blend state each", Targets }, \
   { "dual source blending", DualSource }, \
   { "read-only depth view", ReadOnlyDepth }, \
   { "pixel shader UAVs of every shape", PixelUavShapes }, \
   { "indirect dispatch and draws", IndirectNow }, \
   { "indirect, on a deferred context", IndirectDeferred }, \
   { "geometry shader, instances, slices", Geometry }, \
   { "16 viewports and scissors", Viewports }, \
   { "slice and viewport read by a pixel shader", LayerRead }, \
   { "slice and viewport read, no geometry shader", LayerZero }, \
   { "stream output and DrawAuto", StreamOut }, \
   { "two streams", Streams }, \
   { "tessellation: tri, integer", TessTri }, \
   { "tessellation: quad, fractional odd", TessQuad }, \
   { "tessellation: tri, fractional even", TessEven }, \
   { "tessellation: quad, pow2", TessPow2 }, \
   { "tessellation: isoline", TessLine }, \
   { "device answers", Answers },
