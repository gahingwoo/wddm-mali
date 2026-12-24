// SPDX-License-Identifier: GPL-2.0
/*
 * xamlcalls: the Direct3D 11, DXGI, DirectComposition and Direct2D calls a
 * XAML program (the touch keyboard, the Start menu) lives on, each of which
 * can make it wait for ever if the driver never says "done". Nothing here
 * looks at pixels, so it also runs where nothing executes the jobs; but for
 * two steps that only a real adapter gets to: what a shared surface holds
 * after ReleaseSync, and what a window shows after a dirty rectangle.
 *
 *   xamlcalls <umd.dll | hw | warp> [frames=N] [wait=MS] [only=<text>]
 *
 *   umd.dll  D3D_DRIVER_TYPE_SOFTWARE with that DLL (CI)
 *   hw       the adapter whose description names the Mali
 *   warp     the reference
 *   frames=  how many frames the steps that draw frames draw (120)
 *   wait=    how long one wait may take (2000)
 *   only=    the steps whose name has this text
 *
 * maliumd looks at the program's name: copy this file to TextInputHost.exe
 * to get what the touch keyboard gets.
 *
 * Each step runs in its own thread with its own device and a time limit. A
 * step over the limit is a HANG with the call it was in; its thread is left
 * behind and the next step runs. SKIP: this runtime or driver has no such
 * interface. Exit 0: no FAIL and no HANG, 1: some, 2: no device at all.
 */
#define NOMINMAX
#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_4.h>
#include <d2d1_1.h>
#include <dcomp.h>
#include <d3dcompiler.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _MSC_VER
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dcomp.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")      /* GetPixel */
#pragma comment(lib, "ole32.lib")     /* CoInitializeEx */
#endif

/* What the GPU may take for one of these small pieces of work. Longer is
 * what a person calls "stuck". */
static DWORD g_wait = 2000;

enum { PASS, FAIL, SKIP };

static HMODULE g_sw;
static IDXGIAdapter1 *g_adapter;
static bool g_warp;
static UINT g_frames = 120;

struct Dev {
   ID3D11Device *d;
   ID3D11DeviceContext *c;
   IDXGIDevice2 *x;
   ID3D11Texture2D *target;
   ID3D11RenderTargetView *rtv;
};

/* A step's state, on the heap: a thread that hangs keeps it. */
struct Step {
   const char *name;
   int (*run)(Step &s);
   const char *volatile at;     /* the call it is in */
   char say[256];
   Dev v;
};

static int
Say(Step &s, int r, const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(s.say, sizeof s.say, fmt, ap);
   va_end(ap);
   return r;
}

#define CALL(s, call)                                                               \
   do {                                                                             \
      (s).at = #call;                                                               \
      HRESULT hr_ = (call);                                                         \
      if (FAILED(hr_))                                                              \
         return Say((s), FAIL, "0x%08lx from %.150s", (unsigned long)hr_, #call);   \
   } while (0)

#define NEED(s, call)                                                               \
   do {                                                                             \
      (s).at = #call;                                                               \
      HRESULT hr_ = (call);                                                         \
      if (FAILED(hr_))                                                              \
         return Say((s), SKIP, "0x%08lx from %.150s", (unsigned long)hr_, #call);   \
   } while (0)

/* ------------------------------------------------------------- helpers */

static HRESULT
MakeDevice(Dev &v, UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT)
{
   static const D3D_FEATURE_LEVEL levels[] = {
      D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0,
   };
   const D3D_DRIVER_TYPE type = g_sw ? D3D_DRIVER_TYPE_SOFTWARE :
                                g_warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_UNKNOWN;
   memset(&v, 0, sizeof v);
   HRESULT hr = D3D11CreateDevice(g_adapter, type, g_sw, flags, levels, 4, D3D11_SDK_VERSION, &v.d,
                                  NULL, &v.c);
   if (FAILED(hr))
      return hr;
   hr = v.d->QueryInterface(__uuidof(IDXGIDevice2), (void **)&v.x);
   if (FAILED(hr))
      return hr;

   D3D11_TEXTURE2D_DESC t = {};
   t.Width = t.Height = 256;
   t.MipLevels = t.ArraySize = 1;
   t.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
   t.SampleDesc.Count = 1;
   t.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
   hr = v.d->CreateTexture2D(&t, NULL, &v.target);
   return FAILED(hr) ? hr : v.d->CreateRenderTargetView(v.target, NULL, &v.rtv);
}

template <class T>
static void
Drop(T *&p)
{
   if (p)
      p->Release();
   p = NULL;
}

static void
FreeDevice(Dev &v)
{
   Drop(v.rtv);
   Drop(v.target);
   Drop(v.x);
   Drop(v.c);
   Drop(v.d);
}

static void
Clear(Dev &v, UINT n)
{
   const float c[4] = { (n & 7) / 7.0f, 0.5f, 0.25f, 1.0f };
   v.c->ClearRenderTargetView(v.rtv, c);
}

static HRESULT
MakeEvent(Dev &v, ID3D11Query **q)
{
   D3D11_QUERY_DESC d = { D3D11_QUERY_EVENT, 0 };
   return v.d->CreateQuery(&d, q);
}

/*
 * Asks an event query until it is done, a millisecond apart, as a frame
 * loop does. Done is S_OK and TRUE: Direct2D (CheckQuerySuccess) and others
 * look at the BOOL too, and S_OK with FALSE is "never" to them.
 */
static int
WaitEvent(Step &s, ID3D11DeviceContext *c, ID3D11Query *q, UINT flags, const char *what)
{
   const ULONGLONG t0 = GetTickCount64();
   UINT asked = 0, said_false = 0;

   for (;;) {
      BOOL done = FALSE;
      s.at = "ID3D11DeviceContext::GetData (event)";
      HRESULT hr = c->GetData(q, &done, sizeof done, flags);
      asked++;
      if (FAILED(hr))
         return Say(s, FAIL, "%s: GetData 0x%08lx", what, (unsigned long)hr);
      if (hr == S_OK && done)
         return PASS;
      if (hr == S_OK)
         said_false++;
      if (GetTickCount64() - t0 > g_wait)
         return Say(s, FAIL, "%s: never done, asked %u times in %lu ms, %u of the answers S_OK with FALSE",
                    what, asked, g_wait, said_false);
      Sleep(1);
   }
}

#define EVENT(s, c, q, flags, what)                          \
   do {                                                      \
      int r_ = WaitEvent((s), (c), (q), (flags), (what));    \
      if (r_ != PASS)                                        \
         return r_;                                          \
   } while (0)

static int
WaitHandle(Step &s, HANDLE h, const char *what)
{
   s.at = what;
   if (WaitForSingleObject(h, g_wait) != WAIT_OBJECT_0)
      return Say(s, FAIL, "%s: not signalled in %lu ms", what, g_wait);
   return PASS;
}

/* ------------------------------------------------------- event queries */

static int
EventIdle(Step &s)
{
   ID3D11Query *q;
   CALL(s, MakeEvent(s.v, &q));
   s.v.c->End(q);
   EVENT(s, s.v.c, q, 0, "nothing was drawn");
   q->Release();
   return PASS;
}

static int
EventFlush(Step &s)
{
   ID3D11Query *q;
   CALL(s, MakeEvent(s.v, &q));
   for (UINT i = 0; i < 20; i++) {
      Clear(s.v, i);
      s.v.c->End(q);
      EVENT(s, s.v.c, q, 0, "GetData flushes");
      Clear(s.v, i);
      s.v.c->End(q);
      s.v.c->Flush();
      EVENT(s, s.v.c, q, D3D11_ASYNC_GETDATA_DONOTFLUSH, "Flush, then DONOTFLUSH");
   }
   q->Release();
   return PASS;
}

/*
 * The touch keyboard's paint loop (EdgeHTML in TextInputHost.exe:
 * CPaintController::CanPaintNow, CDXSystem::IsReadyForNextFrame): a frame is
 * painted once the query of the frame before last is done, S_OK and not
 * FALSE, asked without a flush and with Sleep(3) between. It asks for as long
 * as it takes, and the keyboard takes no key meanwhile.
 */
static int
PaintLoop(Step &s, bool flush)
{
   ID3D11Query *ring[3];
   for (UINT i = 0; i < 3; i++)
      CALL(s, MakeEvent(s.v, &ring[i]));
   for (UINT n = 0; n < g_frames; n++) {
      const ULONGLONG t0 = GetTickCount64();
      UINT asked = 0, said_false = 0;
      while (n >= 2) {
         BOOL ready = FALSE;
         s.at = "the paint loop's GetData, frame n - 2";
         HRESULT hr = s.v.c->GetData(ring[(n - 2) % 3], &ready, sizeof ready, D3D11_ASYNC_GETDATA_DONOTFLUSH);
         if (FAILED(hr))
            return Say(s, FAIL, "frame %u: GetData 0x%08lx", n, (unsigned long)hr);
         if (hr == S_OK && ready)
            break;
         asked++;
         said_false += hr == S_OK;
         if (GetTickCount64() - t0 > g_wait)
            return !flush && g_warp ? Say(s, SKIP, "nobody submits, and WARP does not either") :
                   Say(s, FAIL, "frame %u is never painted: never done, asked %u times, %u of the answers S_OK with FALSE",
                       n, asked, said_false);
         Sleep(3);
      }
      Clear(s.v, n);
      s.v.c->End(ring[n % 3]);
      if (flush)
         s.v.c->Flush();
   }
   for (UINT i = 0; i < 3; i++)
      ring[i]->Release();
   return PASS;
}

static int PaintFlushed(Step &s) { return PaintLoop(s, true); }
static int PaintNoFlush(Step &s) { return PaintLoop(s, false); }

/* Direct3D lets a driver say "not yet" for ever here. A program that asks
 * once a frame and draws nothing more must still get on. */
static int
EventNoFlush(Step &s)
{
   ID3D11Query *q;
   CALL(s, MakeEvent(s.v, &q));
   Clear(s.v, 1);
   s.v.c->End(q);
   const ULONGLONG t0 = GetTickCount64();
   for (UINT i = 0;; i++) {
      BOOL done = FALSE;
      s.at = "GetData, DONOTFLUSH, once a frame";
      HRESULT hr = s.v.c->GetData(q, &done, sizeof done, D3D11_ASYNC_GETDATA_DONOTFLUSH);
      if (hr == S_OK && done)
         break;
      if (GetTickCount64() - t0 > 500)
         return Say(s, g_warp ? SKIP : FAIL, "not done after %u frames, last 0x%08lx", i, (unsigned long)hr);
      Sleep(16);
   }
   q->Release();
   return PASS;
}

static int
EventNoData(Step &s)
{
   ID3D11Query *q;
   CALL(s, MakeEvent(s.v, &q));
   Clear(s.v, 1);
   s.v.c->End(q);
   s.v.c->Flush();
   const ULONGLONG t0 = GetTickCount64();
   HRESULT hr;
   s.at = "GetData without a buffer";
   while ((hr = s.v.c->GetData(q, NULL, 0, 0)) != S_OK) {
      if (FAILED(hr) || GetTickCount64() - t0 > g_wait)
         return Say(s, FAIL, "last answer 0x%08lx", (unsigned long)hr);
      Sleep(1);
   }
   q->Release();
   return PASS;
}

/* A pool of buffers, each free again when the event after its last use is
 * done. Nothing free: that frame waits. */
static int
EventRing(Step &s)
{
   ID3D11Query *q[4];
   for (UINT i = 0; i < 4; i++)
      CALL(s, MakeEvent(s.v, &q[i]));
   for (UINT f = 0; f < g_frames; f++) {
      if (f >= 4)
         EVENT(s, s.v.c, q[f % 4], 0, "the buffer of four frames ago");
      Clear(s.v, f);
      s.v.c->End(q[f % 4]);
      s.v.c->Flush();
   }
   for (UINT i = 0; i < 4; i++)
      q[i]->Release();
   return PASS;
}

/* ----------------------------------------------------- events, fences */

static int
EnqueueEvent(Step &s)
{
   HANDLE h = CreateEventW(NULL, FALSE, FALSE, NULL);
   for (UINT i = 0; i < 20; i++) {
      if (i & 1)
         Clear(s.v, i);
      NEED(s, s.v.x->EnqueueSetEvent(h));
      s.v.c->Flush();
      if (WaitHandle(s, h, i & 1 ? "EnqueueSetEvent after work" : "EnqueueSetEvent, no work") != PASS)
         return FAIL;
   }
   CloseHandle(h);
   return PASS;
}

static int
Flush1(Step &s)
{
   ID3D11DeviceContext3 *c3;
   HANDLE h = CreateEventW(NULL, FALSE, FALSE, NULL);
   NEED(s, s.v.c->QueryInterface(__uuidof(ID3D11DeviceContext3), (void **)&c3));
   for (UINT i = 0; i < 20; i++) {
      if (i & 1)
         Clear(s.v, i);
      s.at = "Flush1";
      c3->Flush1(D3D11_CONTEXT_TYPE_ALL, h);
      if (WaitHandle(s, h, i & 1 ? "Flush1 after work" : "Flush1, no work") != PASS)
         return FAIL;
   }
   c3->Release();
   CloseHandle(h);
   return PASS;
}

static int
Fence(Step &s)
{
   ID3D11Device5 *d5;
   ID3D11DeviceContext4 *c4;
   ID3D11Fence *f;
   HANDLE h = CreateEventW(NULL, FALSE, FALSE, NULL);
   NEED(s, s.v.d->QueryInterface(__uuidof(ID3D11Device5), (void **)&d5));
   NEED(s, s.v.c->QueryInterface(__uuidof(ID3D11DeviceContext4), (void **)&c4));
   NEED(s, d5->CreateFence(0, D3D11_FENCE_FLAG_NONE, __uuidof(ID3D11Fence), (void **)&f));
   for (UINT i = 1; i <= 20; i++) {
      Clear(s.v, i);
      CALL(s, c4->Signal(f, i));
      s.v.c->Flush();
      CALL(s, f->SetEventOnCompletion(i, h));
      if (WaitHandle(s, h, "ID3D11Fence") != PASS)
         return FAIL;
   }
   f->Release();
   c4->Release();
   d5->Release();
   CloseHandle(h);
   return PASS;
}

/* ------------------------------------------------------------ uploads */

static int
MapNoWait(Step &s)
{
   ID3D11Texture2D *st;
   D3D11_TEXTURE2D_DESC t;
   s.v.target->GetDesc(&t);
   t.BindFlags = 0;
   t.Usage = D3D11_USAGE_STAGING;
   t.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
   CALL(s, s.v.d->CreateTexture2D(&t, NULL, &st));
   for (UINT i = 0; i < 20; i++) {
      D3D11_MAPPED_SUBRESOURCE m;
      HRESULT hr;
      Clear(s.v, i);
      s.v.c->CopyResource(st, s.v.target);
      const ULONGLONG t0 = GetTickCount64();
      s.at = "Map, DO_NOT_WAIT";
      while ((hr = s.v.c->Map(st, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m)) ==
             DXGI_ERROR_WAS_STILL_DRAWING) {
         if (GetTickCount64() - t0 > g_wait)
            return Say(s, FAIL, "still drawing after %lu ms", g_wait);
         Sleep(1);
      }
      if (FAILED(hr))
         return Say(s, FAIL, "Map 0x%08lx", (unsigned long)hr);
      s.v.c->Unmap(st, 0);
   }
   st->Release();
   return PASS;
}

static const char kVs[] =
   "struct O { float4 p : SV_Position; float2 t : T; };\n"
   "O main(uint i : SV_VertexID) { O o; o.t = float2(i & 1, i >> 1);\n"
   "  o.p = float4(o.t * float2(2, -2) + float2(-1, 1), 0, 1); return o; }\n";
static const char kPs[] =
   "Texture2D a : register(t0); SamplerState m : register(s0);\n"
   "float4 main(float4 p : SV_Position, float2 t : T) : SV_Target { return a.Sample(m, t).aaaa; }\n";

struct Quad {
   ID3D11VertexShader *vs;
   ID3D11PixelShader *ps;
   ID3D11SamplerState *smp;
};

static int
MakeQuad(Step &s, Quad &q)
{
   ID3DBlob *v = NULL, *p = NULL;
   CALL(s, D3DCompile(kVs, strlen(kVs), "v", NULL, NULL, "main", "vs_4_0", 0, 0, &v, NULL));
   CALL(s, D3DCompile(kPs, strlen(kPs), "p", NULL, NULL, "main", "ps_4_0", 0, 0, &p, NULL));
   CALL(s, s.v.d->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), NULL, &q.vs));
   CALL(s, s.v.d->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), NULL, &q.ps));
   v->Release();
   p->Release();
   D3D11_SAMPLER_DESC d = {};
   d.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
   d.AddressU = d.AddressV = d.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
   d.MaxLOD = D3D11_FLOAT32_MAX;
   CALL(s, s.v.d->CreateSamplerState(&d, &q.smp));
   return PASS;
}

static void
DrawQuad(Dev &v, Quad &q, ID3D11ShaderResourceView *srv)
{
   D3D11_VIEWPORT vp = { 0, 0, 256, 256, 0, 1 };
   v.c->OMSetRenderTargets(1, &v.rtv, NULL);
   v.c->RSSetViewports(1, &vp);
   v.c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
   v.c->VSSetShader(q.vs, NULL, 0);
   v.c->PSSetShader(q.ps, NULL, 0);
   v.c->PSSetSamplers(0, 1, &q.smp);
   v.c->PSSetShaderResources(0, 1, &srv);
   v.c->Draw(4, 0);
}

/* Glyphs written into an atlas that earlier frames still draw from. */
static int
Atlas(Step &s, DXGI_FORMAT format, UINT row)
{
   Quad quad;
   ID3D11DeviceContext1 *c1;
   ID3D11Texture2D *tex;
   ID3D11ShaderResourceView *srv;
   ID3D11Query *q;
   static BYTE glyph[64 * 64 * 4];
   int r = MakeQuad(s, quad);
   if (r != PASS)
      return r;
   CALL(s, s.v.c->QueryInterface(__uuidof(ID3D11DeviceContext1), (void **)&c1));
   D3D11_TEXTURE2D_DESC t = {};
   t.Width = t.Height = 1024;
   t.MipLevels = t.ArraySize = 1;
   t.Format = format;
   t.SampleDesc.Count = 1;
   t.BindFlags = D3D11_BIND_SHADER_RESOURCE;
   NEED(s, s.v.d->CreateTexture2D(&t, NULL, &tex));
   CALL(s, s.v.d->CreateShaderResourceView(tex, NULL, &srv));
   CALL(s, MakeEvent(s.v, &q));
   for (UINT f = 0; f < g_frames; f++) {
      s.at = "DiscardView, UpdateSubresource, Draw";
      c1->DiscardView(s.v.rtv);
      for (UINT g = 0; g < 8; g++) {
         const UINT n = f * 8 + g;
         D3D11_BOX b = { (n % 32) * 32, (n / 32 % 32) * 32, 0, (n % 32) * 32 + 32, (n / 32 % 32) * 32 + 32, 1 };
         s.v.c->UpdateSubresource(tex, 0, &b, glyph, row, 0);
         DrawQuad(s.v, quad, srv);
      }
      s.v.c->End(q);
      s.v.c->Flush();
      EVENT(s, s.v.c, q, D3D11_ASYNC_GETDATA_DONOTFLUSH, "a frame of glyphs");
   }
   q->Release();
   srv->Release();
   tex->Release();
   c1->Release();
   quad.vs->Release();
   quad.ps->Release();
   quad.smp->Release();
   return PASS;
}

static int AtlasA8(Step &s) { return Atlas(s, DXGI_FORMAT_A8_UNORM, 32); }
static int AtlasBC3(Step &s) { return Atlas(s, DXGI_FORMAT_BC3_UNORM, 8 * 16); }

/* ------------------------------- the event query, in its plain cases */

/* End, then the question with DONOTFLUSH after a Flush, and without. */
static int
EventBoth(Step &s, Dev &v, Quad *quad, ID3D11ShaderResourceView *srv, const char *what)
{
   ID3D11Query *q;
   CALL(s, MakeEvent(v, &q));
   for (UINT i = 0; i < 10; i++) {
      if (quad)
         DrawQuad(v, *quad, srv);
      v.c->End(q);
      if (i & 1)
         v.c->Flush();
      EVENT(s, v.c, q, i & 1 ? D3D11_ASYNC_GETDATA_DONOTFLUSH : 0, what);
   }
   q->Release();
   return PASS;
}

static int
EventDraw(Step &s)
{
   Quad quad;
   ID3D11Texture2D *tex;
   ID3D11ShaderResourceView *srv;
   int r = MakeQuad(s, quad);
   if (r != PASS)
      return r;
   D3D11_TEXTURE2D_DESC t = {};
   t.Width = t.Height = 16;
   t.MipLevels = t.ArraySize = 1;
   t.Format = DXGI_FORMAT_A8_UNORM;
   t.SampleDesc.Count = 1;
   t.BindFlags = D3D11_BIND_SHADER_RESOURCE;
   CALL(s, s.v.d->CreateTexture2D(&t, NULL, &tex));
   CALL(s, s.v.d->CreateShaderResourceView(tex, NULL, &srv));
   r = EventBoth(s, s.v, &quad, srv, "after a draw");
   srv->Release();
   tex->Release();
   quad.vs->Release();
   quad.ps->Release();
   quad.smp->Release();
   return r;
}

static int
EventEmpty(Step &s)
{
   s.v.c->Flush();
   return EventBoth(s, s.v, NULL, NULL, "after an empty batch");
}

static int
EventSecond(Step &s)
{
   Dev o;
   CALL(s, MakeDevice(o));
   Clear(s.v, 1);               /* work of the first, not submitted */
   Clear(o, 1);
   int r = EventBoth(s, o, NULL, NULL, "on a second device");
   if (r == PASS)
      r = EventBoth(s, s.v, NULL, NULL, "on the first device after it");
   FreeDevice(o);
   return r;
}

/* ---------------------------------------------------------- timestamps */

/* GetData until it has the data, a millisecond apart. */
static int
WaitData(Step &s, ID3D11Asynchronous *q, void *data, UINT size, const char *what)
{
   const ULONGLONG t0 = GetTickCount64();

   for (;;) {
      s.at = "ID3D11DeviceContext::GetData";
      HRESULT hr = s.v.c->GetData(q, data, size, 0);
      if (FAILED(hr))
         return Say(s, FAIL, "%s: GetData 0x%08lx", what, (unsigned long)hr);
      if (hr == S_OK)
         return PASS;
      if (GetTickCount64() - t0 > g_wait)
         return Say(s, FAIL, "%s: no data in %lu ms", what, g_wait);
      Sleep(1);
   }
}

/*
 * Two timestamps in a disjoint query, as a frame timer has them (ANGLE's
 * Query11 for EXT_disjoint_timer_query). The frequency is what the caller
 * divides by: 0 is an answer Direct3D does not have. Values that are not
 * disjoint do not go backwards.
 */
static int
Timestamps(Step &s)
{
   D3D11_QUERY_DESC dd = { D3D11_QUERY_TIMESTAMP_DISJOINT, 0 }, dt = { D3D11_QUERY_TIMESTAMP, 0 };
   ID3D11Query *qd, *q0, *q1;
   CALL(s, s.v.d->CreateQuery(&dd, &qd));
   CALL(s, s.v.d->CreateQuery(&dt, &q0));
   CALL(s, s.v.d->CreateQuery(&dt, &q1));
   s.v.c->OMSetRenderTargets(1, &s.v.rtv, NULL);
   for (UINT f = 0; f < 8; f++) {
      D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d = {};
      UINT64 t0 = 0, t1 = 0;
      int r;
      s.v.c->Begin(qd);
      s.v.c->End(q0);
      Clear(s.v, f);
      s.v.c->End(q1);
      s.v.c->End(qd);
      if ((r = WaitData(s, qd, &d, sizeof d, "the disjoint query")) != PASS ||
          (r = WaitData(s, q0, &t0, sizeof t0, "the first timestamp")) != PASS ||
          (r = WaitData(s, q1, &t1, sizeof t1, "the second timestamp")) != PASS)
         return r;
      if (!d.Frequency)
         return Say(s, FAIL, "round %u: Frequency 0 (Disjoint %d)", f, (int)d.Disjoint);
      if (!d.Disjoint && t1 < t0)
         return Say(s, FAIL, "round %u: not disjoint, and %llu after %llu", f, (unsigned long long)t1,
                    (unsigned long long)t0);
   }
   q1->Release();
   q0->Release();
   qd->Release();
   return PASS;
}

/* ------------------------------------------- hidden and shown again */

static int
OfferReclaim(Step &s)
{
   IDXGIDevice3 *d3 = NULL;
   IDXGIResource *r;
   ID3D11Query *q;
   CALL(s, s.v.target->QueryInterface(__uuidof(IDXGIResource), (void **)&r));
   CALL(s, MakeEvent(s.v, &q));
   s.v.d->QueryInterface(__uuidof(IDXGIDevice3), (void **)&d3);
   for (UINT i = 0; i < 20; i++) {
      BOOL gone = FALSE;
      Clear(s.v, i);
      s.v.c->ClearState();
      s.v.c->Flush();
      NEED(s, s.v.x->OfferResources(1, &r, DXGI_OFFER_RESOURCE_PRIORITY_LOW));
      if (d3)
         d3->Trim();
      CALL(s, s.v.x->ReclaimResources(1, &r, &gone));
      Clear(s.v, i);
      s.v.c->End(q);
      EVENT(s, s.v.c, q, 0, "after ReclaimResources");
   }
   Drop(d3);
   q->Release();
   r->Release();
   return PASS;
}

/* ------------------------------------------------------------ sharing */

static int
Shared(Step &s, bool nt)
{
   Dev o;
   ID3D11Texture2D *a, *b;
   IDXGIKeyedMutex *ma, *mb;
   ID3D11RenderTargetView *ra, *rb;
   HANDLE h = NULL;
   D3D11_TEXTURE2D_DESC t;
   s.v.target->GetDesc(&t);
   t.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX | (nt ? D3D11_RESOURCE_MISC_SHARED_NTHANDLE : 0);
   CALL(s, MakeDevice(o));
   NEED(s, s.v.d->CreateTexture2D(&t, NULL, &a));
   if (nt) {
      IDXGIResource1 *r;
      ID3D11Device1 *d1;
      CALL(s, a->QueryInterface(__uuidof(IDXGIResource1), (void **)&r));
      NEED(s, r->CreateSharedHandle(NULL, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, NULL, &h));
      CALL(s, o.d->QueryInterface(__uuidof(ID3D11Device1), (void **)&d1));
      NEED(s, d1->OpenSharedResource1(h, __uuidof(ID3D11Texture2D), (void **)&b));
      d1->Release();
      r->Release();
      CloseHandle(h);
   } else {
      IDXGIResource *r;
      CALL(s, a->QueryInterface(__uuidof(IDXGIResource), (void **)&r));
      NEED(s, r->GetSharedHandle(&h));
      NEED(s, o.d->OpenSharedResource(h, __uuidof(ID3D11Texture2D), (void **)&b));
      r->Release();
   }
   CALL(s, a->QueryInterface(__uuidof(IDXGIKeyedMutex), (void **)&ma));
   CALL(s, b->QueryInterface(__uuidof(IDXGIKeyedMutex), (void **)&mb));
   CALL(s, s.v.d->CreateRenderTargetView(a, NULL, &ra));
   CALL(s, o.d->CreateRenderTargetView(b, NULL, &rb));
   for (UINT i = 0; i < g_frames; i++) {
      const float c[4] = { 0, 1, 0, 1 };
      s.at = "AcquireSync, the first device";
      HRESULT hr = ma->AcquireSync(0, g_wait);
      if (hr != S_OK)
         return Say(s, FAIL, "round %u, first device: AcquireSync 0x%08lx", i, (unsigned long)hr);
      s.v.c->ClearRenderTargetView(ra, c);
      CALL(s, ma->ReleaseSync(1));
      s.at = "AcquireSync, the second device";
      hr = mb->AcquireSync(1, g_wait);
      if (hr != S_OK)
         return Say(s, FAIL, "round %u, second device: AcquireSync 0x%08lx", i, (unsigned long)hr);
      o.c->ClearRenderTargetView(rb, c);
      CALL(s, mb->ReleaseSync(0));
   }
   ra->Release();
   rb->Release();
   ma->Release();
   mb->Release();
   b->Release();
   a->Release();
   FreeDevice(o);
   return PASS;
}

static int SharedKeyed(Step &s) { return Shared(s, false); }
static int SharedNt(Step &s) { return Shared(s, true); }

/* The first pixel of a 2D texture of four bytes a pixel, by a staging copy. */
static HRESULT
FirstPixel(Dev &v, ID3D11Texture2D *t, UINT *px)
{
   D3D11_TEXTURE2D_DESC d;
   D3D11_MAPPED_SUBRESOURCE m;
   ID3D11Texture2D *st;
   t->GetDesc(&d);
   d.Usage = D3D11_USAGE_STAGING;
   d.BindFlags = 0;
   d.MiscFlags = 0;
   d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
   HRESULT hr = v.d->CreateTexture2D(&d, NULL, &st);
   if (FAILED(hr))
      return hr;
   v.c->CopyResource(st, t);
   hr = v.c->Map(st, 0, D3D11_MAP_READ, 0, &m);
   if (SUCCEEDED(hr)) {
      *px = *(const UINT *)m.pData;
      v.c->Unmap(st, 0);
   }
   st->Release();
   return hr;
}

/*
 * What the second device finds in a shared surface the first one drew into
 * and gave up with ReleaseSync, without a Flush of its own: ReleaseSync is
 * what submits it (pfnResolveSharedResource, "the driver must flush any
 * partially built command buffers that might modify the resource").
 */
static int
SharedContents(Step &s)
{
   Dev o;
   ID3D11Texture2D *a, *b;
   IDXGIKeyedMutex *ma, *mb;
   ID3D11RenderTargetView *ra;
   IDXGIResource *r;
   HANDLE h = NULL;
   D3D11_TEXTURE2D_DESC t;
   s.v.target->GetDesc(&t);
   t.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
   CALL(s, MakeDevice(o));
   NEED(s, s.v.d->CreateTexture2D(&t, NULL, &a));
   CALL(s, a->QueryInterface(__uuidof(IDXGIResource), (void **)&r));
   NEED(s, r->GetSharedHandle(&h));
   NEED(s, o.d->OpenSharedResource(h, __uuidof(ID3D11Texture2D), (void **)&b));
   r->Release();
   CALL(s, a->QueryInterface(__uuidof(IDXGIKeyedMutex), (void **)&ma));
   CALL(s, b->QueryInterface(__uuidof(IDXGIKeyedMutex), (void **)&mb));
   CALL(s, s.v.d->CreateRenderTargetView(a, NULL, &ra));
   for (UINT i = 0; i < 16; i++) {
      /* B8G8R8A8: blue, green, red, alpha from the low byte up. */
      const float c[4] = { (i & 1) ? 1.0f : 0.0f, (i & 2) ? 1.0f : 0.0f, (i & 4) ? 1.0f : 0.0f, 1.0f };
      const UINT want = 0xff000000u | ((i & 1) ? 0xff0000u : 0) | ((i & 2) ? 0xff00u : 0) | ((i & 4) ? 0xffu : 0);
      UINT got = 0x12345678;
      s.at = "AcquireSync, the first device";
      HRESULT hr = ma->AcquireSync(0, g_wait);
      if (hr != S_OK)
         return Say(s, FAIL, "round %u, first device: AcquireSync 0x%08lx", i, (unsigned long)hr);
      s.v.c->ClearRenderTargetView(ra, c);
      CALL(s, ma->ReleaseSync(1));          /* and no Flush */
      s.at = "AcquireSync, the second device";
      hr = mb->AcquireSync(1, g_wait);
      if (hr != S_OK)
         return Say(s, FAIL, "round %u, second device: AcquireSync 0x%08lx", i, (unsigned long)hr);
      s.at = "reading the surface on the second device";
      CALL(s, FirstPixel(o, b, &got));
      CALL(s, mb->ReleaseSync(0));
      if (got != want)
         return Say(s, FAIL, "round %u: the second device reads 0x%08x, the first drew 0x%08x", i, got, want);
   }
   ra->Release();
   ma->Release();
   mb->Release();
   b->Release();
   a->Release();
   FreeDevice(o);
   return PASS;
}

/* ------------------------------------------------- threads, contexts */

struct Other {
   Dev *v;
   volatile LONG stop;
};

static DWORD WINAPI
OtherThread(void *p)
{
   Other *o = (Other *)p;
   for (UINT i = 0; !o->stop; i++) {
      Clear(*o->v, i);
      o->v->c->Flush();
      if (!(i & 15))
         Sleep(1);
   }
   return 0;
}

static int
TwoThreads(Step &s)
{
   ID3D11Multithread *m;
   ID3D11Query *q;
   NEED(s, s.v.c->QueryInterface(__uuidof(ID3D11Multithread), (void **)&m));
   m->SetMultithreadProtected(TRUE);
   CALL(s, MakeEvent(s.v, &q));
   Other *o = (Other *)calloc(1, sizeof *o);      /* kept if this hangs */
   o->v = &s.v;
   HANDLE t = CreateThread(NULL, 0, OtherThread, o, 0, NULL);
   int r = PASS;
   for (UINT i = 0; i < g_frames && r == PASS; i++) {
      s.at = "two threads: End";
      m->Enter();
      Clear(s.v, i);
      s.v.c->End(q);
      m->Leave();
      r = WaitEvent(s, s.v.c, q, 0, "with another thread drawing");
   }
   o->stop = 1;
   s.at = "two threads: the other one's end";
   WaitForSingleObject(t, INFINITE);
   CloseHandle(t);
   free(o);
   q->Release();
   m->Release();
   return r;
}

static int
Deferred(Step &s)
{
   ID3D11DeviceContext *d;
   ID3D11Query *q;
   NEED(s, s.v.d->CreateDeferredContext(0, &d));
   CALL(s, MakeEvent(s.v, &q));
   for (UINT i = 0; i < 20; i++) {
      const float c[4] = { 1, 0, 0, 1 };
      ID3D11CommandList *l;
      d->ClearRenderTargetView(s.v.rtv, c);
      CALL(s, d->FinishCommandList(FALSE, &l));
      s.at = "ExecuteCommandList";
      s.v.c->ExecuteCommandList(l, FALSE);
      l->Release();
      s.v.c->End(q);
      EVENT(s, s.v.c, q, 0, "after a command list");
   }
   q->Release();
   d->Release();
   return PASS;
}

static int
ManyDevices(Step &s)
{
   Dev v[8];
   for (UINT round = 0; round < 3; round++) {
      for (UINT i = 0; i < 8; i++)
         CALL(s, MakeDevice(v[i]));
      for (UINT i = 0; i < 8; i++) {
         ID3D11Query *q;
         CALL(s, MakeEvent(v[i], &q));
         Clear(v[i], i);
         v[i].c->End(q);
         EVENT(s, v[i].c, q, 0, "one of eight devices");
         q->Release();
      }
      s.at = "releasing eight devices";
      for (UINT i = 0; i < 8; i++)
         FreeDevice(v[i]);
   }
   return PASS;
}

/* ----------------------------------------- composition, Direct2D */

static HWND
MakeWindow()
{
   WNDCLASSW wc = {};
   wc.lpfnWndProc = DefWindowProcW;
   wc.hInstance = GetModuleHandleW(NULL);
   wc.lpszClassName = L"xamlcalls";
   RegisterClassW(&wc);
   return CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_NOACTIVATE | WS_EX_TOPMOST, L"xamlcalls",
                          L"xamlcalls", WS_POPUP | WS_VISIBLE, 0, 0, 256, 256, NULL, NULL,
                          wc.hInstance, NULL);
}

static void
Pump()
{
   MSG m;
   while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE))
      DispatchMessageW(&m);
}

struct Tree {
   HWND w;
   IDCompositionDevice *dc;
   IDCompositionTarget *target;
   IDCompositionVisual *visual;
};

static int
MakeTree(Step &s, Tree &t)
{
   memset(&t, 0, sizeof t);
   t.w = MakeWindow();
   if (!t.w)
      return Say(s, SKIP, "no window (%lu)", GetLastError());
   NEED(s, DCompositionCreateDevice(s.v.x, __uuidof(IDCompositionDevice), (void **)&t.dc));
   NEED(s, t.dc->CreateTargetForHwnd(t.w, TRUE, &t.target));
   CALL(s, t.dc->CreateVisual(&t.visual));
   CALL(s, t.target->SetRoot(t.visual));
   return PASS;
}

static void
FreeTree(Tree &t)
{
   Drop(t.visual);
   Drop(t.target);
   Drop(t.dc);
   DestroyWindow(t.w);
}

/* A flip model swap chain for composition, paced by its waitable object;
 * later frames say what changed and what scrolled. */
static int
SwapChain(Step &s)
{
   Tree tree;
   IDXGIAdapter *ad;
   IDXGIFactory2 *fac;
   IDXGISwapChain1 *sc;
   IDXGISwapChain2 *sc2;
   ID3D11Texture2D *back;
   ID3D11RenderTargetView *rtv;
   int r = MakeTree(s, tree);
   if (r != PASS)
      return r;
   CALL(s, s.v.x->GetAdapter(&ad));
   CALL(s, ad->GetParent(__uuidof(IDXGIFactory2), (void **)&fac));
   DXGI_SWAP_CHAIN_DESC1 d = {};
   d.Width = d.Height = 256;
   d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
   d.SampleDesc.Count = 1;
   d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
   d.BufferCount = 2;
   d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
   d.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
   d.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
   NEED(s, fac->CreateSwapChainForComposition(s.v.d, &d, NULL, &sc));
   CALL(s, sc->QueryInterface(__uuidof(IDXGISwapChain2), (void **)&sc2));
   CALL(s, sc2->SetMaximumFrameLatency(1));
   HANDLE wait = sc2->GetFrameLatencyWaitableObject();
   CALL(s, tree.visual->SetContent(sc));
   CALL(s, tree.dc->Commit());
   CALL(s, sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void **)&back));
   CALL(s, s.v.d->CreateRenderTargetView(back, NULL, &rtv));
   for (UINT f = 0; f < g_frames; f++) {
      const float c[4] = { (f & 31) / 31.0f, 0, 0, 1 };
      /* The scrolled part comes from 8 lines below it, which have to be in
       * the buffer too; what it leaves behind is drawn anew. */
      RECT dirty[2] = { { 0, 0, 256, 64 }, { 0, 248, 256, 256 } }, scroll = { 0, 64, 256, 248 };
      POINT by = { 0, -8 };
      DXGI_PRESENT_PARAMETERS p = {};
      if (WaitHandle(s, wait, "the frame latency waitable object") != PASS)
         return FAIL;
      s.v.c->OMSetRenderTargets(1, &rtv, NULL);
      s.v.c->ClearRenderTargetView(rtv, c);
      if (f) {
         p.DirtyRectsCount = 2;
         p.pDirtyRects = dirty;
         if (f & 1) {
            p.pScrollRect = &scroll;
            p.pScrollOffset = &by;
         }
      }
      CALL(s, sc->Present1(1, 0, &p));
      Pump();
   }
   rtv->Release();
   back->Release();
   CloseHandle(wait);
   sc2->Release();
   sc->Release();
   fac->Release();
   ad->Release();
   FreeTree(tree);
   return PASS;
}

/* Composition surfaces, which is what XAML draws a keyboard into: a part
 * of one is drawn, by Direct2D, and the tree committed. */
static int
Surfaces(Step &s)
{
   Tree tree;
   ID2D1Factory1 *f2;
   ID2D1Device *d2;
   ID2D1DeviceContext *c2;
   ID2D1SolidColorBrush *brush;
   IDCompositionSurface *sf;
   ID3D11Query *q;
   int r = MakeTree(s, tree);
   if (r != PASS)
      return r;
   CALL(s, D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, __uuidof(ID2D1Factory1), NULL, (void **)&f2));
   NEED(s, f2->CreateDevice(s.v.x, &d2));
   CALL(s, d2->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &c2));
   const D2D1_COLOR_F white = { 1, 1, 1, 1 };
   CALL(s, c2->CreateSolidColorBrush(&white, NULL, &brush));
   NEED(s, tree.dc->CreateSurface(256, 256, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_ALPHA_MODE_PREMULTIPLIED, &sf));
   CALL(s, tree.visual->SetContent(sf));
   CALL(s, MakeEvent(s.v, &q));
   for (UINT f = 0; f < g_frames; f++) {
      IDXGISurface *x;
      ID2D1Bitmap1 *bm;
      POINT at;
      const LONG k = (f % 16) * 16;
      RECT key = { k, k, k + 16, k + 16 };
      CALL(s, sf->BeginDraw(f ? &key : NULL, __uuidof(IDXGISurface), (void **)&x, &at));
      D2D1_BITMAP_PROPERTIES1 bp = {};
      bp.pixelFormat.format = DXGI_FORMAT_B8G8R8A8_UNORM;
      bp.pixelFormat.alphaMode = D2D1_ALPHA_MODE_PREMULTIPLIED;
      bp.bitmapOptions = D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW;
      CALL(s, c2->CreateBitmapFromDxgiSurface(x, &bp, &bm));
      c2->SetTarget(bm);
      c2->BeginDraw();
      D2D1_ROUNDED_RECT rr = { { (float)at.x, (float)at.y, (float)at.x + 16, (float)at.y + 16 }, 4, 4 };
      c2->FillRoundedRectangle(&rr, brush);
      CALL(s, c2->EndDraw(NULL, NULL));
      c2->SetTarget(NULL);
      bm->Release();
      x->Release();
      CALL(s, sf->EndDraw());
      s.v.c->End(q);
      CALL(s, tree.dc->Commit());
      EVENT(s, s.v.c, q, 0, "after a composition surface");
      if (!(f & 15))
         CALL(s, tree.dc->WaitForCommitCompletion());
      Pump();
   }
   q->Release();
   sf->Release();
   brush->Release();
   c2->Release();
   d2->Release();
   f2->Release();
   FreeTree(tree);
   return PASS;
}

/* --------------------------------------------------------------- main */

/*
 * A window's bitblt model swap chain that says what changed: the second
 * frame is blue on the left and green on the right, and only a rectangle
 * in the blue part is said to be dirty. The driver gets that as a source
 * rectangle (pfnBlt1), and one that puts the whole frame there instead
 * shows green in its right half. Nothing else is held against it: a window
 * that cannot be read back is a SKIP.
 */
static int
BltDirty(Step &s)
{
   IDXGIAdapter *ad;
   IDXGIFactory2 *fac;
   IDXGISwapChain1 *sc;
   ID3D11Texture2D *back;
   WNDCLASSW wc = {};
   /* The runtime presents for a driver it loaded as a file, and where
    * nothing executes the jobs there is nothing to show. */
   if (g_sw)
      return Say(s, SKIP, "a window is presented to by an adapter only");
   wc.lpfnWndProc = DefWindowProcW;
   wc.hInstance = GetModuleHandleW(NULL);
   wc.lpszClassName = L"xamlcalls-blt";
   RegisterClassW(&wc);
   HWND w = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOPMOST, L"xamlcalls-blt", L"xamlcalls", WS_POPUP | WS_VISIBLE,
                            0, 0, 256, 256, NULL, NULL, wc.hInstance, NULL);
   if (!w)
      return Say(s, SKIP, "no window (%lu)", GetLastError());
   Pump();
   CALL(s, s.v.x->GetAdapter(&ad));
   CALL(s, ad->GetParent(__uuidof(IDXGIFactory2), (void **)&fac));
   DXGI_SWAP_CHAIN_DESC1 d = {};
   d.Width = d.Height = 256;
   d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
   d.SampleDesc.Count = 1;
   d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
   d.BufferCount = 1;
   d.SwapEffect = DXGI_SWAP_EFFECT_SEQUENTIAL;
   NEED(s, fac->CreateSwapChainForHwnd(s.v.d, w, &d, NULL, NULL, &sc));
   CALL(s, sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void **)&back));
   UINT *px = (UINT *)malloc(256 * 256 * sizeof(UINT));
   COLORREF got = CLR_INVALID;
   HRESULT hr = S_OK;
   for (UINT f = 0; f < 2 && SUCCEEDED(hr); f++) {
      RECT dirty = { 0, 0, 64, 64 };
      DXGI_PRESENT_PARAMETERS p = {};
      for (UINT i = 0; i < 256 * 256; i++)
         px[i] = !f ? 0xffff0000u : (i % 256) < 128 ? 0xff0000ffu : 0xff00ff00u;
      s.v.c->UpdateSubresource(back, 0, NULL, px, 256 * sizeof(UINT), 0);
      if (f) {
         p.DirtyRectsCount = 1;
         p.pDirtyRects = &dirty;
      }
      s.at = "IDXGISwapChain1::Present1 (bitblt model)";
      hr = sc->Present1(0, 0, &p);
      Pump();
   }
   if (SUCCEEDED(hr)) {
      Sleep(200);                /* the compositor's turn */
      Pump();
      HDC dc = GetDC(w);
      got = GetPixel(dc, 48, 32);
      ReleaseDC(w, dc);
   }
   free(px);
   back->Release();
   sc->Release();
   fac->Release();
   ad->Release();
   DestroyWindow(w);
   if (FAILED(hr))
      return FAILED(s.v.d->GetDeviceRemovedReason()) ? Say(s, FAIL, "Present1 0x%08lx, and the device is removed",
                                                           (unsigned long)hr)
                                                     : Say(s, SKIP, "Present1 0x%08lx", (unsigned long)hr);
   if (got == RGB(0, 255, 0))
      return Say(s, FAIL, "the dirty rectangle shows the whole frame in small (green at 48,32)");
   if (got != RGB(0, 0, 255))
      return Say(s, SKIP, "the window reads 0x%06lx at 48,32, neither frame's colour there", (unsigned long)got);
   return PASS;
}

static const struct {
   const char *name;
   int (*run)(Step &s);
} kSteps[] = {
   { "paint loop of the touch keyboard", PaintFlushed },
   { "paint loop, work nobody submits", PaintNoFlush },
   { "event query, after a draw", EventDraw },
   { "event query, after an empty batch", EventEmpty },
   { "event query, on a second device", EventSecond },
   { "event query, nothing ever drawn", EventIdle },
   { "event query, flushed", EventFlush },
   { "event query, DONOTFLUSH and no Flush", EventNoFlush },
   { "event query, no buffer", EventNoData },
   { "event queries, a pool of four", EventRing },
   { "EnqueueSetEvent", EnqueueEvent },
   { "Flush1 with an event", Flush1 },
   { "ID3D11Fence", Fence },
   { "Map with DO_NOT_WAIT", MapNoWait },
   { "A8 glyph atlas, DiscardView", AtlasA8 },
   { "BC3 atlas, DiscardView", AtlasBC3 },
   { "OfferResources, Trim, ReclaimResources", OfferReclaim },
   { "shared surface, keyed mutex", SharedKeyed },
   { "shared surface, NT handle", SharedNt },
   { "shared surface, what ReleaseSync submits", SharedContents },
   { "timestamps in a disjoint query", Timestamps },
   { "window swap chain, bitblt model, a dirty rectangle", BltDirty },
   { "two threads, ID3D11Multithread", TwoThreads },
   { "deferred context", Deferred },
   { "eight devices", ManyDevices },
   { "composition swap chain, waitable, dirty and scroll", SwapChain },
   { "composition surfaces, Direct2D", Surfaces },
};

static DWORD WINAPI
StepThread(void *p)
{
   Step *s = (Step *)p;
   int r;
   CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
   s->at = "D3D11CreateDevice";
   HRESULT hr = MakeDevice(s->v);
   if (FAILED(hr)) {
      r = Say(*s, FAIL, "no device, 0x%08lx", (unsigned long)hr);
   } else {
      r = s->run(*s);
      if (r != SKIP && FAILED(s->v.d->GetDeviceRemovedReason()))
         r = Say(*s, FAIL, "device removed, 0x%08lx", (unsigned long)s->v.d->GetDeviceRemovedReason());
      s->at = "releasing the device";
      if (r == PASS)
         FreeDevice(s->v);
   }
   return (DWORD)r;
}

int
main(int argc, char **argv)
{
   const char *only = NULL;
   UINT failed = 0, skipped = 0, run = 0;

   setvbuf(stdout, NULL, _IONBF, 0);
   SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
   if (argc < 2) {
      printf("xamlcalls <umd.dll | hw | warp> [frames=N] [wait=MS] [only=<text>]\n");
      return 2;
   }
   for (int i = 2; i < argc; i++) {
      if (!strncmp(argv[i], "frames=", 7))
         g_frames = (UINT)atoi(argv[i] + 7);
      else if (!strncmp(argv[i], "wait=", 5))
         g_wait = (DWORD)atoi(argv[i] + 5);
      else if (!strncmp(argv[i], "only=", 5))
         only = argv[i] + 5;
   }
   if (!strcmp(argv[1], "warp")) {
      g_warp = true;
   } else if (!strcmp(argv[1], "hw")) {
      IDXGIFactory1 *fac;
      IDXGIAdapter1 *a;
      if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void **)&fac)))
         return 2;
      for (UINT i = 0; !g_adapter && fac->EnumAdapters1(i, &a) == S_OK; i++) {
         DXGI_ADAPTER_DESC1 d;
         a->GetDesc1(&d);
         if (wcsstr(d.Description, L"Mali"))
            g_adapter = a;
         else
            a->Release();
      }
      if (!g_adapter) {
         printf("no adapter named Mali\n");
         return 2;
      }
   } else {
      g_sw = LoadLibraryA(argv[1]);
      if (!g_sw) {
         printf("LoadLibrary(%s): %lu\n", argv[1], GetLastError());
         return 2;
      }
   }

   for (UINT i = 0; i < sizeof kSteps / sizeof kSteps[0]; i++) {
      if (only && !strstr(kSteps[i].name, only))
         continue;
      Step *s = (Step *)calloc(1, sizeof *s);
      s->name = kSteps[i].name;
      s->run = kSteps[i].run;
      s->at = "start";
      run++;
      const ULONGLONG t0 = GetTickCount64();
      HANDLE t = CreateThread(NULL, 0, StepThread, s, 0, NULL);
      /* Longer than a step whose waits all take as long as they may. */
      const DWORD limit = 20000 + g_wait + g_frames * 100;
      DWORD r = FAIL;
      if (WaitForSingleObject(t, limit) != WAIT_OBJECT_0) {
         printf("HANG %s: %lu ms in %s\n", s->name, limit, s->at);
         failed++;
         continue;               /* the thread keeps s */
      }
      GetExitCodeThread(t, &r);
      CloseHandle(t);
      printf("%s %s (%u ms)%s%s\n", r == PASS ? "PASS" : r == SKIP ? "SKIP" : "FAIL", s->name,
             (unsigned)(GetTickCount64() - t0), s->say[0] ? ": " : "", s->say);
      failed += r == FAIL;
      skipped += r == SKIP;
      free(s);
   }
   printf("done, %u failed, %u skipped, %u run\n", failed, skipped, run);
   fflush(stdout);
   /* Not through the DLLs' exit code: a thread may still be in them. */
   TerminateProcess(GetCurrentProcess(), failed ? 1 : 0);
   return 1;
}
