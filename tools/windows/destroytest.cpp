/*
 * destroytest - what a program releases is destroyed without a Flush
 *
 *   destroytest <umd.dll | hw> [query | event | draw]
 *
 * Makes a render target of 1024x1024, binds and clears it, unbinds it, lets
 * go of it and makes the next, 256 times, as Edge's GPU process does with the canvas buffers of a
 * WebGL page, and never calls Flush:
 *
 *   query   ends an event query after each and asks until it is done, which
 *           submits (ANGLE's glFinish and fences);
 *   event   IDXGIDevice2::EnqueueSetEvent after each, for which the runtime
 *           calls the driver's Flush but destroys nothing itself;
 *   draw    only clears.
 *
 * It has to be bound once: what never was, the runtime destroys at once.
 *
 * Under a driver with the Direct3D 11 interface the runtime destroys what was
 * released when the driver calls pfnPerformAmortizedProcessingCb. Without the
 * call every texture stays, a gigabyte in all. (Mesa patch 0182.)
 *
 * What is alive is read from the process's private memory (the software
 * rasterizer) and, with hw, from the adapter's video memory in use.
 * Exit 0: not more than 128 MB stay; 1: more; 2: no device.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_4.h>
#pragma comment(lib, "dxgi.lib")
#include <psapi.h>
#include <stdio.h>
#include <string.h>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "psapi.lib")

static IDXGIAdapter3 *g_adapter;

static double
held_mb(void)
{
   if (g_adapter) {
      double mb = 0;
      for (int g = 0; g < 2; g++) {
         DXGI_QUERY_VIDEO_MEMORY_INFO i = {};
         if (SUCCEEDED(g_adapter->QueryVideoMemoryInfo(0, (DXGI_MEMORY_SEGMENT_GROUP)g, &i)))
            mb += (double)i.CurrentUsage / 1048576;
      }
      return mb;
   }
   PROCESS_MEMORY_COUNTERS_EX c = {};
   GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&c, sizeof c);
   return (double)c.PrivateUsage / 1048576;
}

int
main(int argc, char **argv)
{
   const char *what = argc > 1 ? argv[1] : "hw";
   const char *mode = argc > 2 ? argv[2] : "query";
   const bool query = strcmp(mode, "query") == 0, event = strcmp(mode, "event") == 0;
   static const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
   const bool hw = _stricmp(what, "hw") == 0;
   HMODULE m = hw ? NULL : LoadLibraryA(what);
   ID3D11Device *dev = NULL;
   ID3D11DeviceContext *ctx = NULL;
   D3D_FEATURE_LEVEL fl;

   setvbuf(stdout, NULL, _IONBF, 0);
   HRESULT hr = D3D11CreateDevice(NULL, hw ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_SOFTWARE, m, 0, levels,
                                  ARRAYSIZE(levels), D3D11_SDK_VERSION, &dev, &fl, &ctx);
   if (FAILED(hr)) {
      printf("no device: 0x%08lx\n", (unsigned long)hr);
      return 2;
   }
   if (hw) {
      IDXGIDevice *d = NULL;
      IDXGIAdapter *a = NULL;
      if (SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice), (void **)&d)) && SUCCEEDED(d->GetAdapter(&a)))
         a->QueryInterface(__uuidof(IDXGIAdapter3), (void **)&g_adapter);
   }

   IDXGIDevice2 *dxgi = NULL;
   HANDLE done = CreateEventW(NULL, FALSE, FALSE, NULL);
   if (event && FAILED(dev->QueryInterface(__uuidof(IDXGIDevice2), (void **)&dxgi))) {
      printf("no IDXGIDevice2\n");
      return 2;
   }
   ID3D11Query *q = NULL;
   D3D11_QUERY_DESC qd = { D3D11_QUERY_EVENT, 0 };
   dev->CreateQuery(&qd, &q);
   D3D11_TEXTURE2D_DESC td = {};
   td.Width = td.Height = 1024;
   td.MipLevels = td.ArraySize = 1;
   td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   td.SampleDesc.Count = 1;
   td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

   const double before = held_mb();
   double most = 0;
   for (int i = 0; i < 256; i++) {
      const float color[4] = { (float)(i & 1), 0.5f, 0.25f, 1 };
      ID3D11Texture2D *t = NULL;
      ID3D11RenderTargetView *rtv = NULL;
      if (FAILED(hr = dev->CreateTexture2D(&td, NULL, &t)) ||
          FAILED(hr = dev->CreateRenderTargetView(t, NULL, &rtv))) {
         printf("texture %d: 0x%08lx, %.0f MB held\n", i, (unsigned long)hr, held_mb() - before);
         return 1;
      }
      ID3D11RenderTargetView *none = NULL;
      ctx->OMSetRenderTargets(1, &rtv, NULL);
      ctx->ClearRenderTargetView(rtv, color);
      ctx->OMSetRenderTargets(1, &none, NULL);
      rtv->Release();
      t->Release();
      if (query && q) {
         ctx->End(q);
         while (ctx->GetData(q, NULL, 0, 0) == S_FALSE)
            Sleep(0);
      }
      if (event) {
         if (FAILED(hr = dxgi->EnqueueSetEvent(done))) {
            printf("EnqueueSetEvent: 0x%08lx\n", (unsigned long)hr);
            return 2;
         }
         WaitForSingleObject(done, 1000);
      }
      Sleep(5);                 /* a frame, short */
      const double now = held_mb() - before;
      if (now > most)
         most = now;
      if (i % 64 == 63)
         printf("  %d textures of 4 MB made and released: %.0f MB held\n", i + 1, now);
   }
   ctx->Flush();
   Sleep(50);
   ctx->Flush();
   printf("%s: at most %.0f MB held, %.0f MB after a Flush\n", mode, most, held_mb() - before);
   printf("%s\n", most <= 128 ? "PASS" : "FAIL: released textures stay");
   return most <= 128 ? 0 : 1;
}
