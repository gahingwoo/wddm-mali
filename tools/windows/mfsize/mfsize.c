/*
 * mfsize - does Media Foundation's H.264 (or HEVC) decoder decode this video
 * on the display driver's decoder, and into the same pictures?
 *
 *   mfsize FILE.mp4 real [hash]       this machine's own display driver
 *   mfsize FILE.mp4 umd DLL [hash]    a user-mode driver by itself (CI: this
 *                                     repository's, on softpipe, with the fake decoder)
 *   mfsize FILE.mp4 none [hash]       no device: the software decoder
 *   mfsize selftest                   how long the hash of a 4500x3000 picture takes
 *
 * Every size the decoder asks the driver about, the decoder and the
 * textures it makes and the pictures it submits are said and counted, by
 * replacing those calls in the tables of the device's interfaces, in this
 * process; they go on to the driver. hash: every picture is read back and
 * goes into one FNV-1a hash, its shown part as NV12. H.264 and HEVC decoding
 * is exact, so real and none must print the same one.
 *
 * A mapped texture is uncached memory on a board: read a byte at a time, one
 * 4500x3000 picture took 0.8 s there, and the run looked hung. Each row is
 * copied first. A run without a new picture for 60 s says so and ends (exit
 * 3).
 *
 * What it found about msmpeg2vdec.dll is in docs/dev/VIDEO-DECODE.md
 * (Large pictures).
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#define COBJMACROS
#include <initguid.h>
#include <windows.h>
#include <psapi.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxguid.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "psapi.lib")

static unsigned asked, created, refused, textures, submitted;
static UINT made_w, made_h;
static unsigned long long texture_bytes;
static int umd;

static ID3D11VideoDeviceVtbl vd;        /* the originals */
static ID3D11VideoContextVtbl vc;
static ID3D11DeviceVtbl dv;
static IDXGIAdapterVtbl av;

static void put(void *slot, const void *fn)
{
   DWORD old;
   VirtualProtect(slot, sizeof(void *), PAGE_READWRITE, &old);
   *(const void **)slot = fn;
   VirtualProtect(slot, sizeof(void *), old, &old);
}

static HRESULT STDMETHODCALLTYPE X_ConfigCount(ID3D11VideoDevice *d, const D3D11_VIDEO_DECODER_DESC *p, UINT *n)
{
   HRESULT hr = vd.GetVideoDecoderConfigCount(d, p, n);
   asked++;
   printf("  asks: a decoder for %ux%u, format %u: %u configurations (0x%08lx)\n", p->SampleWidth, p->SampleHeight,
          p->OutputFormat, *n, (unsigned long)hr);
   return hr;
}

static HRESULT STDMETHODCALLTYPE X_CreateDecoder(ID3D11VideoDevice *d, const D3D11_VIDEO_DECODER_DESC *p,
                                                 const D3D11_VIDEO_DECODER_CONFIG *c, ID3D11VideoDecoder **out)
{
   HRESULT hr = vd.CreateVideoDecoder(d, p, c, out);
   if (SUCCEEDED(hr)) {
      created++;
      made_w = p->SampleWidth;
      made_h = p->SampleHeight;
   } else {
      refused++;
   }
   printf("  makes a decoder %ux%u: 0x%08lx\n", p->SampleWidth, p->SampleHeight, (unsigned long)hr);
   return hr;
}

static HRESULT STDMETHODCALLTYPE X_End(ID3D11VideoContext *c, ID3D11VideoDecoder *d)
{
   submitted++;
   return vc.DecoderEndFrame(c, d);
}

static HRESULT STDMETHODCALLTYPE X_Texture(ID3D11Device *d, const D3D11_TEXTURE2D_DESC *p, const D3D11_SUBRESOURCE_DATA *i,
                                           ID3D11Texture2D **out)
{
   HRESULT hr = dv.CreateTexture2D(d, p, i, out);
   if (!(p->BindFlags & D3D11_BIND_DECODER))
      return hr;
   if (out && SUCCEEDED(hr)) {
      textures += p->ArraySize;
      texture_bytes += (unsigned long long)p->Width * p->Height * 3 / 2 * p->ArraySize;
   }
   printf("  makes a texture %ux%u x %u, format %u, bind 0x%x, misc 0x%x: 0x%08lx\n", p->Width, p->Height, p->ArraySize,
          p->Format, p->BindFlags, p->MiscFlags, (unsigned long)hr);
   return hr;
}

/* A driver loaded by itself has no adapter, and msmpeg2vdec.dll refuses a
 * device whose adapter has the vendor 0: it gets what a board says. */
static HRESULT STDMETHODCALLTYPE X_AdapterDesc(IDXGIAdapter *a, DXGI_ADAPTER_DESC *d)
{
   HRESULT hr = av.GetDesc(a, d);
   if (SUCCEEDED(hr) && !d->VendorId) {
      d->VendorId = 0x50434b52;
      d->DeviceId = 0x30313437;
      d->SharedSystemMemory = 2048u << 20;
   }
   return hr;
}

static int watch(ID3D11Device *dev, ID3D11DeviceContext *ctx)
{
   static const GUID CTX1 = { 0xA7F026DA, 0xA5F8, 0x4487, { 0xA5, 0x64, 0x15, 0xE3, 0x43, 0x57, 0x65, 0x1E } };
   ID3D11VideoDevice *v = NULL;
   ID3D11VideoContext *c = NULL, *more = NULL;
   IDXGIDevice *x = NULL;
   IDXGIAdapter *a = NULL;
   DXGI_ADAPTER_DESC d;

   if (FAILED(ID3D11Device_QueryInterface(dev, &IID_ID3D11VideoDevice, (void **)&v)) ||
       FAILED(ID3D11DeviceContext_QueryInterface(ctx, &IID_ID3D11VideoContext, (void **)&c))) {
      printf("the device has no video interfaces\n");
      return -1;
   }
   printf("%u decoder profiles\n", ID3D11VideoDevice_GetVideoDecoderProfileCount(v));
   dv = *dev->lpVtbl;
   vd = *v->lpVtbl;
   vc = *c->lpVtbl;
   put(&dev->lpVtbl->CreateTexture2D, X_Texture);
   put(&v->lpVtbl->GetVideoDecoderConfigCount, X_ConfigCount);
   put(&v->lpVtbl->CreateVideoDecoder, X_CreateDecoder);
   put(&c->lpVtbl->DecoderEndFrame, X_End);
   /* ID3D11VideoContext1 begins with the same calls */
   if (SUCCEEDED(ID3D11DeviceContext_QueryInterface(ctx, &CTX1, (void **)&more)) && more->lpVtbl != c->lpVtbl)
      put(&more->lpVtbl->DecoderEndFrame, X_End);
   if (SUCCEEDED(ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void **)&x)) &&
       SUCCEEDED(IDXGIDevice_GetAdapter(x, &a))) {
      av = *a->lpVtbl;
      if (umd)
         put(&a->lpVtbl->GetDesc, X_AdapterDesc);
      if (SUCCEEDED(IDXGIAdapter_GetDesc(a, &d)))
         printf("adapter %ls, vendor 0x%08x device 0x%08x\n", d.Description, d.VendorId, d.DeviceId);
   }
   return 0;
}

/* ------------------------------------------------------------- the hash */

static HRESULT frame_size(IMFMediaType *t, UINT32 *w, UINT32 *h)
{
   UINT64 v = 0;
   HRESULT hr = IMFMediaType_GetUINT64(t, &MF_MT_FRAME_SIZE, &v);
   *w = (UINT32)(v >> 32);
   *h = (UINT32)v;
   return hr;
}

static unsigned long long hash = 0xcbf29ce484222325ull;
static UINT32 show_w, show_h;           /* the shown part, from the file */

static void add(const BYTE *p, size_t n)
{
   while (n--)
      hash = (hash ^ *p++) * 0x100000001b3ull;
}

static double now_ms(void)
{
   LARGE_INTEGER t, f;
   QueryPerformanceCounter(&t);
   QueryPerformanceFrequency(&f);
   return (double)t.QuadPart * 1000 / (double)f.QuadPart;
}

static void add_nv12(const BYTE *p, size_t pitch, size_t rows)
{
   static BYTE row[16384];
   UINT y;

   if (show_w > sizeof row)
      return;
   for (y = 0; y < show_h + show_h / 2; y++) {
      memcpy(row, p + (y < show_h ? y : rows + y - show_h) * pitch, show_w);
      add(row, show_w);
   }
}

/* The hash of a picture in memory that is not cached, as a board's textures
 * are and a runner's are not. */
static int selftest(void)
{
   const size_t pitch = 4544, rows = 3008, n = pitch * rows * 3 / 2;
   BYTE *cached = (BYTE *)malloc(n), *wc = (BYTE *)VirtualAlloc(NULL, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE | PAGE_WRITECOMBINE);
   unsigned long long a, b;
   double t0, t1, t2, t3;
   size_t i;

   if (!cached || !wc)
      return 1;
   for (i = 0; i < n; i++)
      cached[i] = (BYTE)(i * 7 + i / pitch);
   memcpy(wc, cached, n);
   show_w = 4500;
   show_h = 3000;
   add_nv12(cached, pitch, rows);
   a = hash;
   hash = 0xcbf29ce484222325ull;
   t0 = now_ms();
   add_nv12(wc, pitch, rows);
   t1 = now_ms();
   b = hash;
   for (i = 0; i < 300; i++)
      add(cached + i * pitch, show_w);
   t2 = now_ms();
   for (i = 0; i < 300; i++)
      add(wc + i * pitch, show_w);
   t3 = now_ms();
   printf("selftest: uncached picture %.0f ms (a byte at a time it would be %.0f ms, cached %.0f ms), hashes %s\n", t1 - t0,
          (t3 - t2) * 15, (t2 - t1) * 15, a == b ? "equal" : "DIFFER");
   return a == b && t1 - t0 < 300 ? 0 : 1;
}

static volatile LONG progress;

static DWORD WINAPI watchdog(void *p)
{
   LONG last = -1;
   int still = 0;

   (void)p;
   for (;;) {
      Sleep(1000);
      if (progress != last) {
         last = progress;
         still = 0;
      } else if (++still == 60) {
         printf("result: STUCK: no new picture for 60 s after %ld, %u submitted\n", last, submitted);
         fflush(stdout);
         TerminateProcess(GetCurrentProcess(), 3);
      }
   }
}

static HRESULT add_texture(ID3D11Device *dev, ID3D11DeviceContext *ctx, IMFDXGIBuffer *x)
{
   static ID3D11Texture2D *staging;
   ID3D11Texture2D *t = NULL;
   D3D11_TEXTURE2D_DESC d;
   D3D11_MAPPED_SUBRESOURCE m;
   UINT slice = 0;
   HRESULT hr = IMFDXGIBuffer_GetResource(x, &IID_ID3D11Texture2D, (void **)&t);

   if (FAILED(hr))
      return hr;
   IMFDXGIBuffer_GetSubresourceIndex(x, &slice);
   ID3D11Texture2D_GetDesc(t, &d);
   if (!staging) {
      D3D11_TEXTURE2D_DESC s = d;
      s.ArraySize = 1;
      s.MiscFlags = s.BindFlags = 0;
      s.Usage = D3D11_USAGE_STAGING;
      s.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      hr = dv.CreateTexture2D(dev, &s, NULL, &staging);
   }
   if (SUCCEEDED(hr)) {
      ID3D11DeviceContext_CopySubresourceRegion(ctx, (ID3D11Resource *)staging, 0, 0, 0, 0, (ID3D11Resource *)t, slice, NULL);
      hr = ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &m);
   }
   if (SUCCEEDED(hr)) {
      add_nv12((const BYTE *)m.pData, m.RowPitch, d.Height);
      ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)staging, 0);
   }
   ID3D11Texture2D_Release(t);
   return hr;
}

static HRESULT add_memory(IMFMediaBuffer *b, IMFSourceReader *reader)
{
   IMFMediaType *t = NULL;
   UINT32 w = 0, h = 0, stride = 0;
   BYTE *p;
   DWORD n = 0;
   HRESULT hr = IMFSourceReader_GetCurrentMediaType(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &t);

   if (SUCCEEDED(hr))
      hr = frame_size(t, &w, &h);
   if (SUCCEEDED(hr) && FAILED(IMFMediaType_GetUINT32(t, &MF_MT_DEFAULT_STRIDE, &stride)))
      stride = w;
   if (t)
      IMFMediaType_Release(t);
   if (FAILED(hr))
      return hr;
   hr = IMFMediaBuffer_Lock(b, &p, NULL, &n);
   if (FAILED(hr))
      return hr;
   if (h < show_h || stride < show_w || n < (size_t)stride * (h + show_h / 2)) {
      printf("a picture of %lu bytes, %u x %u, rows of %u: not understood\n", n, w, h, stride);
      hr = E_UNEXPECTED;
   } else {
      add_nv12(p, stride, h);
   }
   IMFMediaBuffer_Unlock(b);
   return hr;
}

/* ------------------------------------------------------------------ main */

int main(int argc, char **argv)
{
   ID3D11Device *dev = NULL;
   ID3D11DeviceContext *ctx = NULL;
   ID3D10Multithread *mt = NULL;
   IMFDXGIDeviceManager *mgr = NULL;
   IMFSourceReader *reader = NULL;
   IMFAttributes *at = NULL;
   IMFMediaType *mtp = NULL, *native = NULL;
   PROCESS_MEMORY_COUNTERS pm = { sizeof pm }, before = { sizeof before };
   ULONGLONG t0;
   FILETIME a, b, k, u;
   UINT token = 0;
   HRESULT hr;
   WCHAR path[MAX_PATH];
   unsigned samples = 0, on_gpu = 0;
   double reading = 0, t;
   const char *mode = argc > 2 ? argv[2] : "";
   int none = !strcmp(mode, "none"), real = !strcmp(mode, "real"), want_hash = !strcmp(argv[argc - 1], "hash");
   HMODULE module = NULL;

   if (argc == 2 && !strcmp(argv[1], "selftest"))
      return selftest();
   umd = !strcmp(mode, "umd") && argc > 3;
   setvbuf(stdout, NULL, _IONBF, 0);
   if (!none && !real && !umd) {
      printf("usage: mfsize FILE.mp4 real | umd DLL | none [hash]\n");
      return 1;
   }
   printf("mfsize %s %s\n", argv[1], mode);
   CreateThread(NULL, 0, watchdog, NULL, 0, NULL);
   CoInitializeEx(NULL, COINIT_MULTITHREADED);
   hr = MFStartup(MF_VERSION, MFSTARTUP_FULL);
   if (FAILED(hr)) {
      printf("MFStartup 0x%08lx\n", (unsigned long)hr);
      return 1;
   }
   MFCreateAttributes(&at, 2);
   if (!none) {
      D3D_FEATURE_LEVEL got, want[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1 };

      if (umd && !(module = LoadLibraryExA(argv[3], NULL, LOAD_WITH_ALTERED_SEARCH_PATH))) {
         printf("%s: error %lu\n", argv[3], GetLastError());
         return 1;
      }
      hr = D3D11CreateDevice(NULL, umd ? D3D_DRIVER_TYPE_SOFTWARE : D3D_DRIVER_TYPE_HARDWARE, module,
                             D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, want, 3,
                             D3D11_SDK_VERSION, &dev, &got, &ctx);
      printf("device for video 0x%08lx\n", (unsigned long)hr);
      if (FAILED(hr))
         return 1;
      if (SUCCEEDED(ID3D11Device_QueryInterface(dev, &IID_ID3D10Multithread, (void **)&mt)))
         ID3D10Multithread_SetMultithreadProtected(mt, TRUE);
      if (watch(dev, ctx))
         return 1;
      hr = MFCreateDXGIDeviceManager(&token, &mgr);
      if (SUCCEEDED(hr))
         hr = IMFDXGIDeviceManager_ResetDevice(mgr, (IUnknown *)dev, token);
      if (FAILED(hr)) {
         printf("device manager 0x%08lx\n", (unsigned long)hr);
         return 1;
      }
      IMFAttributes_SetUnknown(at, &MF_SOURCE_READER_D3D_MANAGER, (IUnknown *)mgr);
   }
   GetProcessMemoryInfo(GetCurrentProcess(), &before, sizeof before);
   t0 = GetTickCount64();
   MultiByteToWideChar(CP_ACP, 0, argv[1], -1, path, MAX_PATH);
   hr = MFCreateSourceReaderFromURL(path, at, &reader);
   if (FAILED(hr)) {
      printf("source reader 0x%08lx\n", (unsigned long)hr);
      return 1;
   }
   if (SUCCEEDED(IMFSourceReader_GetNativeMediaType(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &native)))
      frame_size(native, &show_w, &show_h);
   MFCreateMediaType(&mtp);
   IMFMediaType_SetGUID(mtp, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
   IMFMediaType_SetGUID(mtp, &MF_MT_SUBTYPE, &MFVideoFormat_NV12);
   hr = IMFSourceReader_SetCurrentMediaType(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, mtp);
   printf("%ux%u, NV12 output 0x%08lx\n", show_w, show_h, (unsigned long)hr);
   while (SUCCEEDED(hr)) {
      DWORD flags = 0;
      LONGLONG when;
      IMFSample *s = NULL;

      hr = IMFSourceReader_ReadSample(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, NULL, &flags, &when, &s);
      if (s) {
         IMFMediaBuffer *m = NULL;
         IMFDXGIBuffer *x = NULL;
         samples++;
         hr = IMFSample_GetBufferByIndex(s, 0, &m);
         if (SUCCEEDED(hr) && SUCCEEDED(IMFMediaBuffer_QueryInterface(m, &IID_IMFDXGIBuffer, (void **)&x)))
            on_gpu++;
         t = now_ms();
         if (want_hash && m)
            hr = x ? add_texture(dev, ctx, x) : add_memory(m, reader);
         reading += now_ms() - t;
         progress++;
         if (x)
            IMFDXGIBuffer_Release(x);
         if (m)
            IMFMediaBuffer_Release(m);
         IMFSample_Release(s);
      }
      if (FAILED(hr))
         printf("picture %u: 0x%08lx\n", samples, (unsigned long)hr);
      if (flags & (MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_ERROR))
         break;
   }
   GetProcessMemoryInfo(GetCurrentProcess(), &pm, sizeof pm);
   GetProcessTimes(GetCurrentProcess(), &a, &b, &k, &u);
   printf("result: %s: %u pictures (%u in textures), asked %u times, %u decoders (%ux%u), %u refused, %u decoder textures "
          "(%llu MB), %u pictures submitted; %llu ms, cpu %llu ms, private bytes at most %llu MB more\n",
          submitted ? "HARDWARE" : "software", samples, on_gpu, asked, created, made_w, made_h, refused, textures,
          texture_bytes >> 20, submitted, GetTickCount64() - t0,
          ((((ULONGLONG)u.dwHighDateTime << 32) | u.dwLowDateTime) + (((ULONGLONG)k.dwHighDateTime << 32) | k.dwLowDateTime)) / 10000,
          (unsigned long long)(pm.PeakPagefileUsage - before.PagefileUsage) >> 20);
   if (want_hash)
      printf("hash: %u pictures %016llx (%.0f ms of the time for reading them back)\n", samples, hash, reading);
   ExitProcess(SUCCEEDED(hr) && samples ? 0 : 2);
}
