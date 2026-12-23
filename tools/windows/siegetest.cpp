// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
//
// siegetest: programs that must not suffer, and programs that make trouble,
// for tools/windows/board-test-more.ps1 (docs/BOARD-TEST.md). Everything is
// judged from pixels read back and from clocks; nobody has to look.
//
//   siegetest victim SECONDS SEED [warp] [window] [break=N] [lose=N]
//       Draws a known picture again and again, reads it back and compares
//       every pixel with the same picture made by the CPU. The picture
//       depends on the pixel, SEED, the frame's number and a texture of
//       random words, so a lost frame, an old frame, another program's
//       memory or a damaged texture all show.
//       window: a small window on the desktop instead, a new pattern each
//       time; compared is what the desktop shows of it (BitBlt from the
//       screen), and the time until it shows.
//       break, lose: pretend frame N was wrong, or the device lost there, to
//       test the test.
//       VICTIM seed= kind= frames= bad= lost= p50= p99= max= reason=
//   siegetest attack ROUNDS GAP LIMIT PROGRAM [ARGUMENTS]
//       Runs PROGRAM, ROUNDS times, one start every GAP seconds, each ended
//       after LIMIT seconds. ROUND lines, then ATTACKS rounds= killed=.
//   siegetest endless [warp]
//       One draw whose pixel shader never ends (warp: one that does).
//       ENDLESS ended= ms= reason=
//   siegetest oom SECONDS [warp] [cap=MB]
//       Takes graphics memory until there is no more, gives it back, again.
//       Stops earlier when Windows itself would run out: at least 1.5 GB of
//       memory stays free. Then a draw that needs a lot of tiler heap.
//       OOM rounds= most_mb= stop=refused|cap|ram|time
//   siegetest ten [warp]
//       A P010 picture with all 1024 levels: through the shader into
//       R10G10B10A2, converted to RGB at 10 bits, and by the video processor
//       to BGRA8, each compared with the CPU's own result. maliumd offers
//       P010 to some program names only: run it as d3dprobe.exe.
//
// Exit: 0 all right, 1 not, 2 a step failed or bad arguments, 3 no Mali,
// 4 (ten) P010 is not offered. Each ends itself some time after it should.

#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dwmapi.h>
#include <dxgi1_2.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <string>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")

typedef unsigned int u32;

static bool g_warp;
static HRESULT g_hr;            // the last call that failed

static bool ok(HRESULT hr, const char *what)
{
    if (SUCCEEDED(hr))
        return true;
    g_hr = hr;
    printf("%s: 0x%08lx\n", what, (unsigned long)hr);
    return false;
}

static double now_ms(void)
{
    static LARGE_INTEGER f;
    LARGE_INTEGER t;
    if (!f.QuadPart)
        QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return 1000.0 * (double)t.QuadPart / (double)f.QuadPart;
}

// No mode may outlive its time: a wait in the driver included.
static DWORD WINAPI watchdog(void *ms)
{
    Sleep((DWORD)(ULONG_PTR)ms);
    printf("no end in time, stopped\n");
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 9);
    return 0;
}
static void end_within(DWORD ms)
{
    HANDLE h = CreateThread(NULL, 0, watchdog, (void *)(ULONG_PTR)ms, 0, NULL);
    if (h)
        CloseHandle(h);
}

// ---- the device ----

struct Gpu {
    ID3D11Device *d;
    ID3D11DeviceContext *c;
};

static int open_gpu(Gpu &g)
{
    static const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    IDXGIFactory1 *f = NULL;
    IDXGIAdapter1 *a = NULL, *mali = NULL;
    HRESULT hr;

    g = {};
    if (g_warp) {
        hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, levels, 3, D3D11_SDK_VERSION, &g.d, NULL, &g.c);
        return ok(hr, "D3D11CreateDevice (WARP)") ? 0 : 2;
    }
    if (!ok(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void **)&f), "CreateDXGIFactory1"))
        return 2;
    for (UINT i = 0; !mali && f->EnumAdapters1(i, &a) == S_OK; i++) {
        DXGI_ADAPTER_DESC1 desc;
        if (SUCCEEDED(a->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && wcsstr(desc.Description, L"Mali"))
            mali = a;
        else
            a->Release();
    }
    f->Release();
    if (!mali) {
        printf("no Mali adapter\n");
        return 3;
    }
    hr = D3D11CreateDevice(mali, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, levels, 3, D3D11_SDK_VERSION, &g.d, NULL, &g.c);
    mali->Release();
    return ok(hr, "D3D11CreateDevice") ? 0 : 2;
}

static ID3DBlob *compile(const char *src, const char *target)
{
    ID3DBlob *b = NULL, *e = NULL;
    HRESULT hr = D3DCompile(src, strlen(src), "s", NULL, NULL, "main", target, 0, 0, &b, &e);
    if (FAILED(hr)) {
        printf("HLSL: %s\n", e ? (const char *)e->GetBufferPointer() : "?");
        ok(hr, "D3DCompile");
    }
    if (e)
        e->Release();
    return b;
}

static ID3D11VertexShader *make_vs(Gpu &g, const char *src)
{
    ID3D11VertexShader *s = NULL;
    ID3DBlob *b = compile(src, "vs_4_0");
    if (b) {
        ok(g.d->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), NULL, &s), "CreateVertexShader");
        b->Release();
    }
    return s;
}
static ID3D11PixelShader *make_ps(Gpu &g, const char *src)
{
    ID3D11PixelShader *s = NULL;
    ID3DBlob *b = compile(src, "ps_4_0");
    if (b) {
        ok(g.d->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), NULL, &s), "CreatePixelShader");
        b->Release();
    }
    return s;
}

static ID3D11Texture2D *make_tex(Gpu &g, UINT w, UINT h, DXGI_FORMAT f, UINT bind, bool staging = false,
                                 const void *data = NULL, UINT pitch = 0)
{
    D3D11_TEXTURE2D_DESC d = {};
    D3D11_SUBRESOURCE_DATA s = {data, pitch, 0};
    ID3D11Texture2D *t = NULL;
    d.Width = w;
    d.Height = h;
    d.MipLevels = d.ArraySize = 1;
    d.Format = f;
    d.SampleDesc.Count = 1;
    d.Usage = staging ? D3D11_USAGE_STAGING : D3D11_USAGE_DEFAULT;
    d.CPUAccessFlags = staging ? D3D11_CPU_ACCESS_READ : 0;
    d.BindFlags = staging ? 0 : bind;
    g_hr = g.d->CreateTexture2D(&d, data ? &s : NULL, &t);
    return SUCCEEDED(g_hr) ? t : NULL;
}

static ID3D11Buffer *make_cb(Gpu &g)
{
    D3D11_BUFFER_DESC d = {};
    ID3D11Buffer *b = NULL;
    d.ByteWidth = 16;
    d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    ok(g.d->CreateBuffer(&d, NULL, &b), "CreateBuffer");
    return b;
}

// A triangle over the whole target.
static const char k_vs[] =
    "float4 main(uint id : SV_VertexID) : SV_Position {\n"
    "  float2 t = float2((id << 1) & 2, id & 2);\n"
    "  return float4(t * float2(2, -2) + float2(-1, 1), 0, 1);\n"
    "}\n";

static void draw_full(Gpu &g, ID3D11RenderTargetView *rtv, UINT w, UINT h, ID3D11VertexShader *vs, ID3D11PixelShader *ps,
                      ID3D11Buffer *cb, ID3D11ShaderResourceView *const *srv, UINT nsrv)
{
    D3D11_VIEWPORT vp = {0, 0, (float)w, (float)h, 0, 1};
    ID3D11ShaderResourceView *none[2] = {};
    g.c->OMSetRenderTargets(1, &rtv, NULL);
    g.c->RSSetViewports(1, &vp);
    g.c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g.c->IASetInputLayout(NULL);
    g.c->VSSetShader(vs, NULL, 0);
    g.c->PSSetShader(ps, NULL, 0);
    if (cb)
        g.c->PSSetConstantBuffers(0, 1, &cb);
    if (nsrv)
        g.c->PSSetShaderResources(0, nsrv, srv);
    g.c->Draw(3, 0);
    if (nsrv)
        g.c->PSSetShaderResources(0, nsrv, none);
    g.c->OMSetRenderTargets(0, NULL, NULL);
}

// ---- victim ----

static u32 mix(u32 x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    return x ^ (x >> 16);
}

struct Times {
    std::vector<double> v;
    double at(double share)
    {
        if (v.empty())
            return 0;
        std::sort(v.begin(), v.end());
        return v[std::min(v.size() - 1, (size_t)((double)v.size() * share))];
    }
};

static int victim_says(u32 seed, const char *kind, unsigned frames, unsigned bad, bool lost, Times &t, HRESULT reason)
{
    printf("VICTIM seed=%u kind=%s frames=%u bad=%u lost=%d p50=%.1f p99=%.1f max=%.1f reason=0x%08lx\n", seed, kind, frames,
           bad, lost ? 1 : 0, t.at(0.5), t.at(0.99), t.at(1), (unsigned long)reason);
    return bad || lost || !frames ? 1 : 0;
}

#define SIDE 512
#define WALK 200

static const char k_walk[] =
    "Texture2D<uint> src : register(t0);\n"
    "cbuffer C : register(b0) { uint seed; uint frame; uint steps; uint pad; };\n"
    "uint main(float4 p : SV_Position) : SV_Target {\n"
    "  uint2 q = uint2(p.xy);\n"
    "  uint v = q.x + q.y * 4096u + seed * 2654435769u;\n"
    "  [loop] for (uint i = 0; i < steps; i++) { v ^= v << 13; v ^= v >> 17; v ^= v << 5; }\n"
    "  return (v ^ src.Load(int3(q, 0))) + frame * 2654435761u;\n"
    "}\n";

static int victim(double seconds, u32 seed, unsigned brk, unsigned lose)
{
    Gpu g;
    int r = open_gpu(g);
    if (r)
        return r;
    std::vector<u32> tex(SIDE * SIDE), want(SIDE * SIDE);
    for (u32 y = 0; y < SIDE; y++)
        for (u32 x = 0; x < SIDE; x++) {
            u32 i = y * SIDE + x, v = x + y * 4096u + seed * 2654435769u;
            tex[i] = mix(i * 31u + seed * 977u);
            for (int k = 0; k < WALK; k++) {
                v ^= v << 13;
                v ^= v >> 17;
                v ^= v << 5;
            }
            want[i] = v ^ tex[i];
        }
    ID3D11Texture2D *src = make_tex(g, SIDE, SIDE, DXGI_FORMAT_R32_UINT, D3D11_BIND_SHADER_RESOURCE, false, tex.data(), SIDE * 4);
    ID3D11Texture2D *rt = make_tex(g, SIDE, SIDE, DXGI_FORMAT_R32_UINT, D3D11_BIND_RENDER_TARGET);
    ID3D11Texture2D *st = make_tex(g, SIDE, SIDE, DXGI_FORMAT_R32_UINT, 0, true);
    ID3D11ShaderResourceView *srv = NULL;
    ID3D11RenderTargetView *rtv = NULL;
    ID3D11VertexShader *vs = make_vs(g, k_vs);
    ID3D11PixelShader *ps = make_ps(g, k_walk);
    ID3D11Buffer *cb = make_cb(g);
    if (!src || !rt || !st || !vs || !ps || !cb || !ok(g.d->CreateShaderResourceView(src, NULL, &srv), "CreateShaderResourceView") ||
        !ok(g.d->CreateRenderTargetView(rt, NULL, &rtv), "CreateRenderTargetView")) {
        printf("the picture could not be set up (0x%08lx)\n", (unsigned long)g_hr);
        return 2;
    }
    Times t;
    unsigned frames = 0, bad = 0;
    bool lost = false;
    HRESULT why = S_OK;
    double start = now_ms(), last = start;
    while (now_ms() - start < seconds * 1000 && !lost) {
        u32 c[4] = {seed, frames, WALK, 0}, add = frames * 2654435761u;
        D3D11_MAPPED_SUBRESOURCE m;
        g.c->UpdateSubresource(cb, 0, NULL, c, 0, 0);
        draw_full(g, rtv, SIDE, SIDE, vs, ps, cb, &srv, 1);
        g.c->CopyResource(st, rt);
        HRESULT hr = g.c->Map(st, 0, D3D11_MAP_READ, 0, &m);
        frames++;
        if (FAILED(hr) || frames == lose) {
            why = g.d->GetDeviceRemovedReason();
            if (SUCCEEDED(why))
                why = FAILED(hr) ? hr : E_FAIL;
            lost = true;
            break;
        }
        unsigned off = 0, first = 0;
        for (u32 y = 0; y < SIDE; y++) {
            const u32 *row = (const u32 *)((const char *)m.pData + (size_t)y * m.RowPitch);
            for (u32 x = 0; x < SIDE; x++)
                if (row[x] != want[y * SIDE + x] + add && !off++)
                    first = y * SIDE + x;
        }
        if (frames == brk)
            off++;
        if (off && !bad++) {
            const u32 *row = (const u32 *)((const char *)m.pData + (size_t)(first / SIDE) * m.RowPitch);
            printf("frame %u: %u pixels wrong, first at %u,%u: 0x%08x, not 0x%08x\n", frames, off, first % SIDE, first / SIDE,
                   row[first % SIDE], want[first] + add);
        }
        g.c->Unmap(st, 0);
        double n = now_ms();
        t.v.push_back(n - last);
        last = n;
    }
    if (!lost && FAILED(why = g.d->GetDeviceRemovedReason()))
        lost = true;
    return victim_says(seed, "memory", frames, bad, lost, t, why);
}

// ---- victim with a window ----

#define WIN 256
#define EDGE 8          // left out of the comparison on every side

static const char k_tiles[] =
    "cbuffer C : register(b0) { uint seed; uint frame; uint steps; uint pad; };\n"
    "uint mix(uint x) { x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; return x ^ (x >> 16); }\n"
    "float4 main(float4 p : SV_Position) : SV_Target {\n"
    "  uint2 q = uint2(p.xy) / 16;\n"
    "  uint v = mix(q.x + q.y * 64u + frame * 4096u + seed * 16777216u);\n"
    "  return float4(v & 255u, (v >> 8) & 255u, (v >> 16) & 255u, 255) / 255.0;\n"
    "}\n";

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_ERASEBKGND)
        return 1;
    if (m == WM_MOUSEACTIVATE)
        return MA_NOACTIVATE;
    return DefWindowProcW(h, m, w, l);
}

static void pump(void)
{
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE))
        DispatchMessageW(&m);
}

// What the desktop shows at x, y: BGRA rows. Empty: the screen cannot be read.
static bool grab(int x, int y, std::vector<u32> &px)
{
    BITMAPINFO bi = {};
    HDC s = GetDC(NULL), d = CreateCompatibleDC(s);
    void *bits = NULL;
    bool good = false;
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = WIN;
    bi.bmiHeader.biHeight = -WIN;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    HBITMAP b = CreateDIBSection(s, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (b) {
        HGDIOBJ old = SelectObject(d, b);
        good = BitBlt(d, 0, 0, WIN, WIN, s, x, y, SRCCOPY) != 0;
        GdiFlush();
        if (good)
            px.assign((u32 *)bits, (u32 *)bits + WIN * WIN);
        SelectObject(d, old);
        DeleteObject(b);
    }
    DeleteDC(d);
    ReleaseDC(NULL, s);
    return good;
}

static unsigned tiles_off(const std::vector<u32> &px, u32 seed, u32 frame)
{
    unsigned off = 0;
    for (u32 y = EDGE; y < WIN - EDGE; y++)
        for (u32 x = EDGE; x < WIN - EDGE; x++) {
            u32 v = mix(x / 16 + y / 16 * 64u + frame * 4096u + seed * 16777216u), p = px[y * WIN + x];
            int r = (int)(v & 255) - (int)(p >> 16 & 255), gr = (int)(v >> 8 & 255) - (int)(p >> 8 & 255),
                b = (int)(v >> 16 & 255) - (int)(p & 255);
            off += abs(r) > 2 || abs(gr) > 2 || abs(b) > 2;
        }
    return off;
}

// The window over ours at one of three points, or NULL.
static HWND cover(HWND h, int x, int y)
{
    for (int i = 1; i < 4; i++) {
        POINT p = {x + WIN / 4 * i, y + WIN / 4 * i};
        HWND top = GetAncestor(WindowFromPoint(p), GA_ROOT);
        DWORD cloaked = 0;
        if (!top || top == h)
            continue;
        // There, but not shown: covers nothing.
        if (SUCCEEDED(DwmGetWindowAttribute(top, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)
            continue;
        return top;
    }
    return NULL;
}

static int victim_window(double seconds, u32 seed, unsigned brk, unsigned lose)
{
    Gpu g;
    IDXGIDevice *dd = NULL;
    IDXGIAdapter *da = NULL;
    IDXGIFactory2 *f = NULL;
    IDXGISwapChain1 *sc = NULL;
    WNDCLASSW wc = {};
    RECT wa = {};
    int r = open_gpu(g);
    if (r)
        return r;
    SetProcessDPIAware();
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    // Somewhere else when another window is in the way: the corners.
    const int xs[] = {wa.left + 40, wa.right - WIN - 40}, ys[] = {wa.top + 40, wa.bottom - WIN - 40};
    int X = xs[0], Y = ys[0];
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"siegetest";
    RegisterClassW(&wc);
    HWND h = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"siegetest", L"siegetest", WS_POPUP, X, Y, WIN,
                             WIN, NULL, NULL, wc.hInstance, NULL);
    if (!h) {
        printf("no window (%lu)\n", GetLastError());
        return 2;
    }
    SetWindowPos(h, HWND_TOPMOST, X, Y, WIN, WIN, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    pump();
    DXGI_SWAP_CHAIN_DESC1 d = {};
    d.Width = d.Height = WIN;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = 2;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    ID3D11VertexShader *vs = make_vs(g, k_vs);
    ID3D11PixelShader *ps = make_ps(g, k_tiles);
    ID3D11Buffer *cb = make_cb(g);
    if (!vs || !ps || !cb || !ok(g.d->QueryInterface(__uuidof(IDXGIDevice), (void **)&dd), "IDXGIDevice") ||
        !ok(dd->GetAdapter(&da), "GetAdapter") || !ok(da->GetParent(__uuidof(IDXGIFactory2), (void **)&f), "IDXGIFactory2") ||
        !ok(f->CreateSwapChainForHwnd(g.d, h, &d, NULL, NULL, &sc), "CreateSwapChainForHwnd"))
        return 2;
    Times t;
    unsigned frames = 0, bad = 0, drawn = 0, covered = 0;
    bool lost = false;
    HRESULT why = S_OK;
    double start = now_ms();
    while (now_ms() - start < seconds * 1000 && !lost) {
        u32 c[4] = {seed, drawn, 0, 0};
        ID3D11Texture2D *bb = NULL;
        ID3D11RenderTargetView *rtv = NULL;
        double t0 = now_ms();
        HRESULT hr = sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void **)&bb);
        if (SUCCEEDED(hr))
            hr = g.d->CreateRenderTargetView(bb, NULL, &rtv);
        if (SUCCEEDED(hr)) {
            g.c->UpdateSubresource(cb, 0, NULL, c, 0, 0);
            draw_full(g, rtv, WIN, WIN, vs, ps, cb, NULL, 0);
            hr = sc->Present(1, 0);
        }
        if (rtv)
            rtv->Release();
        if (bb)
            bb->Release();
        if (FAILED(hr) || frames + 1 == lose) {
            why = g.d->GetDeviceRemovedReason();
            if (SUCCEEDED(why))
                why = FAILED(hr) ? hr : E_FAIL;
            lost = true;
            break;
        }
        // Until the desktop shows it: a frame or two, longer when the GPU
        // is held up. Never within 6 s is a wrong picture.
        std::vector<u32> px;
        unsigned off = WIN * WIN;
        bool seen = false;
        for (;;) {
            pump();
            if (FAILED(DwmFlush()))
                Sleep(15);
            if (grab(X, Y, px)) {
                seen = true;
                off = tiles_off(px, seed, drawn);
            }
            if (!off || now_ms() - t0 > 6000 || (now_ms() - t0 > 1000 && cover(h, X, Y)))
                break;
        }
        if (!seen) {
            printf("the screen cannot be read here\n");
            return 2;
        }
        drawn++;
        // Another window on top (a notification): this one says nothing.
        if (HWND top = off ? cover(h, X, Y) : NULL) {
            char name[64] = "", title[64] = "";
            GetClassNameA(top, name, sizeof(name));
            GetWindowTextA(top, title, sizeof(title));
            if (++covered <= 4)
                printf("the window is covered by %s '%s'\n", name, title);
            X = xs[covered & 1];
            Y = ys[covered >> 1 & 1];
            SetWindowPos(h, HWND_TOPMOST, X, Y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
            Sleep(200);
            continue;
        }
        frames++;
        if (frames == brk)
            off++;
        if (off && !bad++) {
            printf("picture %u: %u pixels on the screen are not the program's\n", frames, off);
            for (u32 at = 64; at < WIN; at += 64) {
                u32 v = mix(at / 16 + at / 16 * 64u + (drawn - 1) * 4096u + seed * 16777216u);
                printf("  at %u,%u of the window: %06x, not %06x\n", at, at, px[at * WIN + at] & 0xffffff,
                       (v & 255) << 16 | (v & 0xff00) | (v >> 16 & 255));
            }
        }
        t.v.push_back(now_ms() - t0);
        Sleep(50);
    }
    if (!lost && FAILED(why = g.d->GetDeviceRemovedReason()))
        lost = true;
    DestroyWindow(h);
    return victim_says(seed, "screen", frames, bad, lost, t, why);
}

// ---- attacks ----

static int attack(unsigned rounds, unsigned gap, unsigned limit, const std::string &line)
{
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li = {};
    HANDLE job = CreateJobObjectW(NULL, NULL);
    unsigned killed = 0, failed = 0;
    // What it started ends with it, however it ends.
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof(li)))
        return 2;
    double t0 = now_ms();
    for (unsigned i = 0; i < rounds; i++) {
        STARTUPINFOA si = {};
        PROCESS_INFORMATION pi = {};
        std::string l = line;
        DWORD code = 0;
        double at = t0 + 1000.0 * gap * i, n = now_ms();
        if (at > n)
            Sleep((DWORD)(at - n));
        si.cb = sizeof(si);
        n = now_ms();
        if (!CreateProcessA(NULL, &l[0], NULL, NULL, TRUE, CREATE_SUSPENDED, NULL, NULL, &si, &pi)) {
            printf("ROUND %u did not start (%lu)\n", i + 1, GetLastError());
            failed++;
            continue;
        }
        AssignProcessToJobObject(job, pi.hProcess);
        ResumeThread(pi.hThread);
        bool late = WaitForSingleObject(pi.hProcess, limit * 1000) != WAIT_OBJECT_0;
        if (late) {
            TerminateProcess(pi.hProcess, 99);
            WaitForSingleObject(pi.hProcess, 5000);
            killed++;
        }
        GetExitCodeProcess(pi.hProcess, &code);
        printf("ROUND %u code=%lu ms=%.0f killed=%d\n", i + 1, code, now_ms() - n, late ? 1 : 0);
        failed += !late && code != 0;
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    printf("ATTACKS rounds=%u failed=%u killed=%u\n", rounds, failed, killed);
    return killed || failed ? 1 : 0;
}

static const char k_endless[] =
    "cbuffer C : register(b0) { uint stop; uint steps; uint a; uint b; };\n"
    "uint main(float4 p : SV_Position) : SV_Target {\n"
    "  uint v = uint(p.x) * 2 + 1, n = 0;\n"
    // v stays odd, stop is even: it never ends unless steps is not 0
    "  [loop] while (v != stop && (steps == 0 || n < steps)) { v = (v * 5u + 2u) | 1u; n++; }\n"
    "  return v;\n"
    "}\n";

static int endless(void)
{
    Gpu g;
    int r = open_gpu(g);
    if (r)
        return r;
    ID3D11Texture2D *rt = make_tex(g, 64, 64, DXGI_FORMAT_R32_UINT, D3D11_BIND_RENDER_TARGET);
    ID3D11RenderTargetView *rtv = NULL;
    ID3D11VertexShader *vs = make_vs(g, k_vs);
    ID3D11PixelShader *ps = make_ps(g, k_endless);
    ID3D11Buffer *cb = make_cb(g);
    ID3D11Query *q = NULL;
    D3D11_QUERY_DESC qd = {D3D11_QUERY_EVENT, 0};
    u32 c[4] = {0, g_warp ? 1000u : 0u, 0, 0};
    BOOL done = FALSE;
    HRESULT hr = S_FALSE;
    if (!rt || !vs || !ps || !cb || !ok(g.d->CreateRenderTargetView(rt, NULL, &rtv), "CreateRenderTargetView") ||
        !ok(g.d->CreateQuery(&qd, &q), "CreateQuery"))
        return 2;
    g.c->UpdateSubresource(cb, 0, NULL, c, 0, 0);
    double t0 = now_ms();
    draw_full(g, rtv, 64, 64, vs, ps, cb, NULL, 0);
    g.c->End(q);
    g.c->Flush();
    while (hr == S_FALSE && now_ms() - t0 < 15000) {
        hr = g.c->GetData(q, &done, sizeof(done), 0);
        if (hr == S_FALSE)
            Sleep(5);
        if (FAILED(g.d->GetDeviceRemovedReason()))
            break;
    }
    HRESULT why = g.d->GetDeviceRemovedReason();
    bool ended = hr != S_FALSE || FAILED(why);
    printf("ENDLESS ended=%d ms=%.0f reason=0x%08lx\n", ended ? 1 : 0, now_ms() - t0, (unsigned long)why);
    fflush(stdout);
    // Not through the driver's clean up: that is Windows' to do.
    TerminateProcess(GetCurrentProcess(), ended ? 0 : 1);
    return 1;
}

static const char k_many[] =
    "float4 main(uint id : SV_VertexID) : SV_Position {\n"
    "  uint t = id / 3, k = id % 3;\n"
    "  float2 c = float2(t % 1009, (t / 1009) % 1013) / float2(1009, 1013) * 1.9 - 0.95;\n"
    "  return float4(c + float2(k == 1, k == 2) * 0.004, 0.5, 1);\n"
    "}\n";
static const char k_white[] = "float4 main() : SV_Target { return 1; }\n";

static int oom(double seconds, unsigned cap_mb)
{
    Gpu g;
    int r = open_gpu(g);
    if (r)
        return r;
    const UINT side = 2048, mb = side * side * 4 / 1048576;
    ID3D11VertexShader *vs = make_vs(g, k_many);
    ID3D11PixelShader *ps = make_ps(g, k_white);
    unsigned rounds = 0, most = 0;
    const char *stop = "time";
    HRESULT refused = S_OK;
    double start = now_ms();
    if (!vs || !ps)
        return 2;
    do {
        std::vector<ID3D11Texture2D *> all;
        stop = "time";
        while (now_ms() - start < seconds * 1000) {
            MEMORYSTATUSEX ms = {sizeof(ms)};
            ID3D11RenderTargetView *rtv = NULL;
            const float grey[4] = {0.5f, 0.5f, 0.5f, 1};
            GlobalMemoryStatusEx(&ms);
            if (ms.ullAvailPhys < 1536ull << 20 || ms.ullAvailPageFile < 1536ull << 20) {
                stop = "ram";
                break;
            }
            if ((all.size() + 1) * mb > cap_mb) {
                stop = "cap";
                break;
            }
            ID3D11Texture2D *t = make_tex(g, side, side, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_RENDER_TARGET);
            if (!t || FAILED(g_hr = g.d->CreateRenderTargetView(t, NULL, &rtv))) {
                refused = g_hr;
                stop = "refused";
                if (t)
                    t->Release();
                break;
            }
            // Used, or it may exist on paper only.
            g.c->ClearRenderTargetView(rtv, grey);
            g.c->Flush();
            rtv->Release();
            all.push_back(t);
        }
        most = std::max(most, (unsigned)all.size() * mb);
        Sleep(500);
        for (size_t i = 0; i < all.size(); i++)
            all[i]->Release();
        g.c->ClearState();
        g.c->Flush();
        rounds++;
        // Many small triangles in one pass: each is a record in tiler heap.
        ID3D11Texture2D *t = make_tex(g, 1024, 1024, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_RENDER_TARGET);
        ID3D11RenderTargetView *rtv = NULL;
        if (t && SUCCEEDED(g.d->CreateRenderTargetView(t, NULL, &rtv))) {
            D3D11_VIEWPORT vp = {0, 0, 1024, 1024, 0, 1};
            g.c->OMSetRenderTargets(1, &rtv, NULL);
            g.c->RSSetViewports(1, &vp);
            g.c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            g.c->VSSetShader(vs, NULL, 0);
            g.c->PSSetShader(ps, NULL, 0);
            g.c->Draw(3 * (g_warp ? 20000 : 1000000), 0);
            g.c->ClearState();
            g.c->Flush();
            rtv->Release();
        }
        if (t)
            t->Release();
        Sleep(200);
    } while (now_ms() - start < seconds * 1000 && SUCCEEDED(g.d->GetDeviceRemovedReason()));
    printf("OOM rounds=%u most_mb=%u stop=%s refused=0x%08lx reason=0x%08lx\n", rounds, most, stop, (unsigned long)refused,
           (unsigned long)g.d->GetDeviceRemovedReason());
    return most ? 0 : 2;
}

// ---- 10 bits ----

#define TW 1024
#define TH 64

static const char k_planes[] =
    "Texture2D<float> ty : register(t0);\n"
    "Texture2D<float2> tc : register(t1);\n"
    "float4 main(float4 p : SV_Position) : SV_Target {\n"
    "  int2 q = int2(p.xy);\n"
    // P010 keeps the 10 bits on top: 1023 is 65472 of 65535.
    "  return float4(float3(ty.Load(int3(q, 0)), tc.Load(int3(q / 2, 0))) * (65535.0 / 65472.0), 1);\n"
    "}\n";
// BT.709, studio range in, full range out.
static const char k_rgb[] =
    "Texture2D<float> ty : register(t0);\n"
    "Texture2D<float2> tc : register(t1);\n"
    "float4 main(float4 p : SV_Position) : SV_Target {\n"
    "  int2 q = int2(p.xy);\n"
    "  float y = (ty.Load(int3(q, 0)) * 65535.0 / 64.0 - 64.0) / 876.0;\n"
    "  float2 c = (tc.Load(int3(q / 2, 0)) * 65535.0 / 64.0 - 512.0) / 896.0;\n"
    "  return float4(saturate(float3(y + 1.5748 * c.y, y - 0.187324 * c.x - 0.468124 * c.y, y + 1.8556 * c.x)), 1);\n"
    "}\n";

static void rgb_of(double y, double u, double v, double *rgb)
{
    y = (y - 64) / 876;
    u = (u - 512) / 896;
    v = (v - 512) / 896;
    rgb[0] = y + 1.5748 * v;
    rgb[1] = y - 0.187324 * u - 0.468124 * v;
    rgb[2] = y + 1.8556 * u;
    for (int i = 0; i < 3; i++)
        rgb[i] = std::min(1.0, std::max(0.0, rgb[i]));
}

static bool read_px(Gpu &g, ID3D11Texture2D *t, DXGI_FORMAT f, std::vector<u32> &px)
{
    ID3D11Texture2D *s = make_tex(g, TW, TH, f, 0, true);
    D3D11_MAPPED_SUBRESOURCE m;
    bool good = false;
    px.assign(TW * TH, 0);
    if (!s)
        return false;
    g.c->CopyResource(s, t);
    if (ok(g.c->Map(s, 0, D3D11_MAP_READ, 0, &m), "Map")) {
        for (u32 y = 0; y < TH; y++)
            memcpy(&px[y * TW], (const char *)m.pData + (size_t)y * m.RowPitch, TW * 4);
        g.c->Unmap(s, 0);
        good = true;
    }
    s->Release();
    return good;
}

// Y, U and V codes (0 to 1023) at each pixel.
typedef void (*Pattern)(u32 x, u32 y, u32 *yuv);
static void all_codes(u32 x, u32 y, u32 *c)
{
    u32 cx = x / 2, cy = y / 2;
    c[0] = (x + y * 5) & 1023;
    c[1] = (cx * 2 + cy) & 1023;
    c[2] = 1023 - ((cx * 2 + cy * 3) & 1023);
}
static void grey(u32 x, u32, u32 *c)
{
    c[0] = 64 + x * 876 / 1023;
    c[1] = c[2] = 512;
}
static void coloured(u32 x, u32, u32 *c)
{
    c[0] = 64 + x * 876 / 1023;
    c[1] = 602;
    c[2] = 418;
}

static ID3D11Texture2D *make_p010(Gpu &g, Pattern pat)
{
    std::vector<unsigned short> d(TW * TH * 3 / 2);
    ID3D11Texture2D *t;
    for (u32 y = 0; y < TH; y++)
        for (u32 x = 0; x < TW; x++) {
            u32 c[3];
            pat(x, y, c);
            d[y * TW + x] = (unsigned short)(c[0] << 6);
            if (!(x & 1) && !(y & 1)) {
                d[(TH + y / 2) * TW + x] = (unsigned short)(c[1] << 6);
                d[(TH + y / 2) * TW + x + 1] = (unsigned short)(c[2] << 6);
            }
        }
    t = make_tex(g, TW, TH, DXGI_FORMAT_P010, D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE);
    if (!t)
        t = make_tex(g, TW, TH, DXGI_FORMAT_P010, D3D11_BIND_SHADER_RESOURCE);
    if (t)
        g.c->UpdateSubresource(t, 0, NULL, d.data(), TW * 2, 0);
    return t;
}

static int g_bad;
static void line(const char *what, unsigned off, int most, const char *more)
{
    printf("TEN %s %s: %u of %u pixels off, largest difference %d%s\n", off ? "FAIL" : "PASS", what, off, (unsigned)(TW * TH), most,
           more);
    g_bad += off != 0;
}

static bool planes_drawn(Gpu &g, ID3D11Texture2D *p010, const char *ps_src, std::vector<u32> &px)
{
    ID3D11ShaderResourceView *srv[2] = {};
    ID3D11RenderTargetView *rtv = NULL;
    ID3D11Texture2D *rt = make_tex(g, TW, TH, DXGI_FORMAT_R10G10B10A2_UNORM, D3D11_BIND_RENDER_TARGET);
    ID3D11VertexShader *vs = make_vs(g, k_vs);
    ID3D11PixelShader *ps = make_ps(g, ps_src);
    bool good = rt && vs && ps && ok(g.d->CreateRenderTargetView(rt, NULL, &rtv), "CreateRenderTargetView (R10G10B10A2)");
    for (int i = 0; good && i < 2; i++) {
        D3D11_SHADER_RESOURCE_VIEW_DESC d = {};
        d.Format = i ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R16_UNORM;
        d.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        d.Texture2D.MipLevels = 1;
        good = ok(g.d->CreateShaderResourceView(p010, &d, &srv[i]), i ? "the chroma plane's view" : "the luma plane's view");
    }
    if (good) {
        draw_full(g, rtv, TW, TH, vs, ps, NULL, srv, 2);
        good = read_px(g, rt, DXGI_FORMAT_R10G10B10A2_UNORM, px);
    }
    for (int i = 0; i < 2; i++)
        if (srv[i])
            srv[i]->Release();
    if (rtv)
        rtv->Release();
    if (rt)
        rt->Release();
    if (vs)
        vs->Release();
    if (ps)
        ps->Release();
    return good;
}

// Every pixel against the CPU's; red in the low bits (R10G10B10A2, ten) or
// in 23:16 (BGRA8).
static void compare(const char *what, const std::vector<u32> &px, Pattern pat, bool rgb, bool ten, int tol)
{
    unsigned off = 0, levels = 0;
    int most = 0;
    std::vector<char> seen(1024);
    char more[64];
    for (u32 y = 0; y < TH; y++)
        for (u32 x = 0; x < TW; x++) {
            u32 c[3], p = px[y * TW + x];
            double v[3];
            int got[3] = {(int)(ten ? p & 1023 : p >> 16 & 255), (int)(ten ? p >> 10 & 1023 : p >> 8 & 255),
                          (int)(ten ? p >> 20 & 1023 : p & 255)}, worst = 0;
            pat(x, y, c);
            if (rgb)
                rgb_of(c[0], c[1], c[2], v);
            else
                for (int i = 0; i < 3; i++)
                    v[i] = c[i] / 1023.0;
            for (int i = 0; i < 3; i++)
                worst = std::max(worst, abs(got[i] - (int)lrint(v[i] * (ten ? 1023 : 255))));
            most = std::max(most, worst);
            off += worst > tol;
            levels += !seen[(size_t)got[1]];
            seen[(size_t)got[1]] = 1;
        }
    snprintf(more, sizeof(more), ", %u levels", levels);
    line(what, off, most, more);
}

// The video processor, as a player uses it: 1 when it ran.
static int by_vp(Gpu &g, ID3D11Texture2D *in, std::vector<u32> &px)
{
    ID3D11VideoDevice *vd = NULL;
    ID3D11VideoContext *vc = NULL;
    ID3D11VideoProcessorEnumerator *e = NULL;
    ID3D11VideoProcessor *vp = NULL;
    ID3D11VideoProcessorInputView *iv = NULL;
    ID3D11VideoProcessorOutputView *ov = NULL;
    ID3D11Texture2D *out = make_tex(g, TW, TH, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_RENDER_TARGET);
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd = {};
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd = {};
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd = {};
    UINT caps = 0;
    int ran = 0;
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputWidth = cd.OutputWidth = TW;
    cd.InputHeight = cd.OutputHeight = TH;
    cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
    ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    if (out && ok(g.d->QueryInterface(__uuidof(ID3D11VideoDevice), (void **)&vd), "ID3D11VideoDevice") &&
        ok(g.c->QueryInterface(__uuidof(ID3D11VideoContext), (void **)&vc), "ID3D11VideoContext") &&
        ok(vd->CreateVideoProcessorEnumerator(&cd, &e), "CreateVideoProcessorEnumerator") &&
        ok(e->CheckVideoProcessorFormat(DXGI_FORMAT_P010, &caps), "CheckVideoProcessorFormat") &&
        (caps & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT) && ok(vd->CreateVideoProcessor(e, 0, &vp), "CreateVideoProcessor") &&
        ok(vd->CreateVideoProcessorInputView(in, e, &ivd, &iv), "CreateVideoProcessorInputView") &&
        ok(vd->CreateVideoProcessorOutputView(out, e, &ovd, &ov), "CreateVideoProcessorOutputView")) {
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE cs = {}, ocs = {};
        D3D11_VIDEO_PROCESSOR_STREAM s = {};
        cs.YCbCr_Matrix = 1;            // BT.709
        cs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
        ocs.YCbCr_Matrix = 1;
        vc->VideoProcessorSetStreamColorSpace(vp, 0, &cs);
        vc->VideoProcessorSetOutputColorSpace(vp, &ocs);
        s.Enable = TRUE;
        s.pInputSurface = iv;
        ran = ok(vc->VideoProcessorBlt(vp, ov, 0, 1, &s), "VideoProcessorBlt") && read_px(g, out, DXGI_FORMAT_B8G8R8A8_UNORM, px);
    }
    if (iv)
        iv->Release();
    if (ov)
        ov->Release();
    if (vp)
        vp->Release();
    if (e)
        e->Release();
    if (vc)
        vc->Release();
    if (vd)
        vd->Release();
    if (out)
        out->Release();
    return ran;
}

static int ten(void)
{
    Gpu g;
    UINT fs = 0;
    std::vector<u32> px;
    int r = open_gpu(g);
    if (r)
        return r;
    if (FAILED(g.d->CheckFormatSupport(DXGI_FORMAT_P010, &fs)) || !(fs & D3D11_FORMAT_SUPPORT_TEXTURE2D)) {
        printf("P010 is not offered (support 0x%08x)\n", fs);
        return 4;
    }
    ID3D11Texture2D *a = make_p010(g, all_codes), *b = make_p010(g, grey), *c = make_p010(g, coloured);
    if (!a || !b || !c) {
        printf("a P010 texture could not be made (0x%08lx)\n", (unsigned long)g_hr);
        return 2;
    }
    if (!planes_drawn(g, a, k_planes, px))
        return 2;
    compare("every level of Y, U and V", px, all_codes, false, true, 0);
    if (!planes_drawn(g, b, k_rgb, px))
        return 2;
    compare("a grey ramp to RGB at 10 bits", px, grey, true, true, 1);
    if (!planes_drawn(g, c, k_rgb, px))
        return 2;
    compare("a coloured ramp to RGB at 10 bits", px, coloured, true, true, 1);
    if (by_vp(g, b, px)) {
        compare("the grey ramp by the video processor", px, grey, true, false, 2);
        if (by_vp(g, c, px))
            compare("the coloured ramp by the video processor", px, coloured, true, false, 2);
        else
            g_bad++;
    } else if (g_warp) {
        printf("TEN SKIP the video processor: WARP has none for P010\n");
    } else {
        printf("TEN FAIL the video processor does not take P010\n");
        g_bad++;
    }
    printf("TEN done, %d wrong\n", g_bad);
    return g_bad ? 1 : 0;
}

int main(int argc, char **argv)
{
    std::string mode = argc > 1 ? argv[1] : "";
    bool window = false;
    unsigned brk = 0, lose = 0, cap = 6144;

    setvbuf(stdout, NULL, _IONBF, 0);
    if (mode == "attack" && argc >= 6) {
        unsigned rounds = strtoul(argv[2], NULL, 10), gap = strtoul(argv[3], NULL, 10), limit = strtoul(argv[4], NULL, 10);
        std::string line = std::string("\"") + argv[5] + "\"";
        for (int i = 6; i < argc; i++)
            line += std::string(" ") + argv[i];
        if (rounds < 1 || rounds > 1000 || gap > 600 || limit < 1 || limit > 600)
            return 2;
        end_within((rounds * std::max(gap, limit + 6) + 30) * 1000);
        return attack(rounds, gap, limit, line);
    }
    for (int i = 2; i < argc; i++) {
        g_warp |= !strcmp(argv[i], "warp");
        window |= !strcmp(argv[i], "window");
        if (!strncmp(argv[i], "break=", 6))
            brk = strtoul(argv[i] + 6, NULL, 10);
        if (!strncmp(argv[i], "lose=", 5))
            lose = strtoul(argv[i] + 5, NULL, 10);
        if (!strncmp(argv[i], "cap=", 4))
            cap = strtoul(argv[i] + 4, NULL, 10);
    }
    double seconds = argc > 2 ? atof(argv[2]) : 0;
    if ((mode == "victim" && argc < 4) || ((mode == "victim" || mode == "oom") && (seconds < 1 || seconds > 3600)))
        mode = "";
    if (mode == "victim") {
        end_within((DWORD)(seconds * 1000) + 40000);
        return window ? victim_window(seconds, strtoul(argv[3], NULL, 10), brk, lose)
                      : victim(seconds, strtoul(argv[3], NULL, 10), brk, lose);
    }
    if (mode == "oom") {
        end_within((DWORD)(seconds * 1000) + 15000);
        return oom(seconds, cap);
    }
    if (mode == "endless") {
        end_within(25000);
        return endless();
    }
    if (mode == "ten") {
        end_within(60000);
        return ten();
    }
    printf("siegetest victim SECONDS SEED | attack ROUNDS GAP LIMIT PROGRAM | endless | oom SECONDS | ten\n");
    return 2;
}
