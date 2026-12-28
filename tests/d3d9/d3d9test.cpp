// SPDX-License-Identifier: GPL-2.0
//
// d3d9test: Direct3D 9 pictures, compared pixel by pixel with the ones
// Microsoft's software renderer (WARP) draws.
//
//   d3d9test.exe [umd=<dll>] [kmd=sim] [out=<dir>] [ref=<dir>] [ex]
//                [show=<ms>] [full] [only=<name>] [skip=<name>,...] [nocheck]
//
// The runtime is always Microsoft's d3d9.dll. With no umd= it uses the
// display adapter's own driver: on a board the Mali's, on a machine without
// a graphics driver WARP. umd= gives it this user-mode driver instead, in
// this process only: the runtime asks the kernel for the driver's file name
// (D3DKMTQueryAdapterInfo) and the answer is changed here. That is how CI
// runs a build of maliumd with softpipe, which needs no kernel driver.
//
//   kmd=sim   with umd=: the kernel driver is played too (simkmd.h).
//   lose=     with kmd=sim: after 300 submissions the GPU is reset, and the
//             kernel gives the device this state: 2 reset, 3 hung, 4 stopped.
//   out=      every picture as <name>.raw there: width and height in 32 bits
//             each, then BGRA rows. A run with no umd= on WARP makes a
//             reference.
//   ref=      compare with those; a picture that differs is written next to
//             the program as <name>.bmp, ours on the left, theirs on the right.
//   ex        IDirect3D9Ex, as WPF uses.
//   full      a full screen swap chain as well.
//   only=     one picture, or queries, present, reset or fullscreen.
//   show=     keep the window open and draw into it for so long.
//   nocheck   the pixels are only reported (a driver that draws nothing).
//
// Each line starts with PASS, FAIL or SKIP; "done, N failed" is the last.
// Exit code: 0 no failure, 1 failures, 2 no device, 3 usage, 5 stopped.
//
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <winternl.h>
#include <d3dkmthk.h>
#include <d3d9.h>
#include <d3dcompiler.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

#pragma comment(lib, "d3d9.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

typedef std::vector<DWORD> Pixels;

static const char *g_out, *g_ref, *g_only, *g_skip;
static bool g_ex, g_nocheck;
static int g_failed, g_passed, g_skipped;
static HWND g_window;
static UINT g_w = 128, g_h = 128;

static IDirect3D9 *d3d;
static IDirect3DDevice9 *dev;
static D3DPRESENT_PARAMETERS g_pp;
static D3DCAPS9 g_caps;
static HRESULT g_hr;           // the first failure of the running test
static const char *g_what;

#define T(x)                                                                                       \
    do {                                                                                           \
        HRESULT hr_ = (x);                                                                         \
        if (FAILED(hr_) && SUCCEEDED(g_hr)) {                                                      \
            g_hr = hr_;                                                                            \
            g_what = #x;                                                                           \
        }                                                                                          \
    } while (0)

#include "umdhook.h"

// Where the program is. A minute without a word of it, and a second thread
// says so, writes d3d9test-hang.dmp with every stack, and ends it (exit 5).
static const char *volatile g_stage = "start";
static volatile LONG g_beat;

static void stage(const char *what)
{
    g_stage = what;
    InterlockedIncrement(&g_beat);
}

typedef BOOL(WINAPI *PFN_DUMP)(HANDLE, DWORD, HANDLE, int, void *, void *, void *);
static PFN_DUMP p_dump;

static DWORD WINAPI watch(void *)
{
    LONG seen = g_beat;
    for (int quiet = 0; quiet < 60; quiet++) {
        Sleep(1000);
        if (g_beat != seen)
            seen = g_beat, quiet = 0;
    }
    // Not through stdio: the other thread may hold its lock.
    char t[160];
    DWORD done;
    int n = snprintf(t, sizeof t, "FAIL no progress for 60 s at: %s (d3d9test-hang.dmp)\r\n", g_stage);
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), t, n, &done, nullptr);
    HANDLE f = CreateFileA("d3d9test-hang.dmp", GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (p_dump && f != INVALID_HANDLE_VALUE)
        p_dump(GetCurrentProcess(), GetCurrentProcessId(), f, 0, nullptr, nullptr, nullptr);
    TerminateProcess(GetCurrentProcess(), 5);
    return 0;
}

template <typename I> static void drop(I *&i)
{
    if (i)
        i->Release();
    i = nullptr;
}

// ---- shaders -----------------------------------------------------------

typedef HRESULT(WINAPI *PFN_COMPILE)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO *, ID3DInclude *,
                                     LPCSTR, LPCSTR, UINT, UINT, ID3DBlob **, ID3DBlob **);
typedef HRESULT(WINAPI *PFN_ASSEMBLE)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO *, ID3DInclude *,
                                      UINT, ID3DBlob **, ID3DBlob **);
static PFN_COMPILE p_compile;
static PFN_ASSEMBLE p_assemble;

static ID3DBlob *compile(const char *src, const char *entry, const char *target)
{
    ID3DBlob *code = nullptr, *err = nullptr;
    HRESULT hr = p_compile(src, strlen(src), entry, nullptr, nullptr, entry, target, 0, 0, &code, &err);
    if (FAILED(hr)) {
        printf("INFO %s for %s: %s\n", entry, target, err ? (const char *)err->GetBufferPointer() : "?");
        T(hr);
    }
    drop(err);
    return code;
}

static ID3DBlob *assemble(const char *src)
{
    ID3DBlob *code = nullptr, *err = nullptr;
    HRESULT hr = p_assemble ? p_assemble(src, strlen(src), nullptr, nullptr, nullptr, 0, &code, &err) : E_NOTIMPL;
    if (FAILED(hr)) {
        printf("INFO assembly: %s\n", err ? (const char *)err->GetBufferPointer() : "?");
        T(hr);
    }
    drop(err);
    return code;
}

static IDirect3DVertexShader9 *vertex_shader(ID3DBlob *b)
{
    IDirect3DVertexShader9 *s = nullptr;
    if (b)
        T(dev->CreateVertexShader((const DWORD *)b->GetBufferPointer(), &s));
    drop(b);
    return s;
}

static IDirect3DPixelShader9 *pixel_shader(ID3DBlob *b)
{
    IDirect3DPixelShader9 *s = nullptr;
    if (b)
        T(dev->CreatePixelShader((const DWORD *)b->GetBufferPointer(), &s));
    drop(b);
    return s;
}

// ---- small things the pictures are made of -------------------------------

struct VT { float x, y, z, w; DWORD c; };                       // transformed, diffuse
struct VTT { float x, y, z, w; DWORD c; float u, v; };
struct VP { float x, y, z; DWORD c; };
struct VPT { float x, y, z; float u, v; };
struct VPN { float x, y, z; float nx, ny, nz; };
#define FVF_VT (D3DFVF_XYZRHW | D3DFVF_DIFFUSE)
#define FVF_VTT (D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1)
#define FVF_VP (D3DFVF_XYZ | D3DFVF_DIFFUSE)
#define FVF_VPT (D3DFVF_XYZ | D3DFVF_TEX1)
#define FVF_VPN (D3DFVF_XYZ | D3DFVF_NORMAL)

static const D3DMATRIX kIdentity = {{{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}}};

static void clear(DWORD c = 0xff203040)
{
    T(dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL, c, 1.0f, 0));
}

static IDirect3DTexture9 *checker(D3DFORMAT f, UINT size, UINT levels, D3DPOOL pool = D3DPOOL_MANAGED,
                                  DWORD usage = 0)
{
    IDirect3DTexture9 *t = nullptr, *s = nullptr;
    // D3D9Ex has no managed pool: through a system memory texture instead.
    bool update = g_ex && pool == D3DPOOL_MANAGED;
    T(dev->CreateTexture(size, size, levels, usage, f, update ? D3DPOOL_SYSTEMMEM : pool, &t, nullptr));
    if (!t)
        return nullptr;
    for (UINT l = 0; l < t->GetLevelCount(); l++) {
        D3DLOCKED_RECT r;
        UINT n = size >> l ? size >> l : 1;
        HRESULT hr = t->LockRect(l, &r, nullptr, 0);
        T(hr);
        if (FAILED(hr))
            break;
        for (UINT y = 0; y < n; y++) {
            BYTE *row = (BYTE *)r.pBits + y * r.Pitch;
            for (UINT x = 0; x < n; x++) {
                bool on = ((x * 8 / n) ^ (y * 8 / n)) & 1;
                DWORD c = on ? 0xffffe020 - (l * 0x300000) : 0x402060ff + (l * 0x3000);
                if (l == 0 && x * 4 < n && y * 4 < n)
                    c = 0xffff0000;                             // which corner is which
                switch (f) {
                case D3DFMT_A8R8G8B8:
                case D3DFMT_X8R8G8B8: ((DWORD *)row)[x] = c; break;
                case D3DFMT_R5G6B5:
                    ((WORD *)row)[x] = (WORD)((c >> 8 & 0xf800) | (c >> 5 & 0x7e0) | (c >> 3 & 0x1f));
                    break;
                case D3DFMT_A1R5G5B5:
                    ((WORD *)row)[x] = (WORD)((c >> 16 & 0x8000) | (c >> 9 & 0x7c00) | (c >> 6 & 0x3e0) |
                                              (c >> 3 & 0x1f));
                    break;
                case D3DFMT_A4R4G4B4:
                    ((WORD *)row)[x] = (WORD)((c >> 16 & 0xf000) | (c >> 12 & 0xf00) | (c >> 8 & 0xf0) |
                                              (c >> 4 & 0xf));
                    break;
                case D3DFMT_L8:
                case D3DFMT_A8: row[x] = (BYTE)(c >> 8); break;
                case D3DFMT_A8L8: ((WORD *)row)[x] = (WORD)((c >> 16 & 0xff00) | (c >> 8 & 0xff)); break;
                default: break;
                }
            }
        }
        T(t->UnlockRect(l));
    }
    if (!update)
        return t;
    T(dev->CreateTexture(size, size, levels, usage, f, D3DPOOL_DEFAULT, &s, nullptr));
    if (s)
        T(dev->UpdateTexture(t, s));
    t->Release();
    return s;
}

static void quad(float l, float t, float r, float b, DWORD c, float z = 0.5f, float u = 1, float v = 1)
{
    // Texels on pixels: D3D9's pixel centres are at whole numbers.
    const VTT q[4] = {{l - .5f, t - .5f, z, 1, c, 0, 0}, {r - .5f, t - .5f, z, 1, c, u, 0},
                      {l - .5f, b - .5f, z, 1, c, 0, v}, {r - .5f, b - .5f, z, 1, c, u, v}};
    T(dev->SetFVF(FVF_VTT));
    T(dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof q[0]));
}

static void look()             // a perspective camera on the origin
{
    const float n = 1, f = 10, s = 1.6f;
    const D3DMATRIX proj = {{{s, 0, 0, 0, 0, s, 0, 0, 0, 0, f / (f - n), 1, 0, 0, -n * f / (f - n), 0}}};
    const D3DMATRIX view = {{{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 3, 1}}};
    const float a = 0.6f, b = 0.4f;
    const D3DMATRIX world = {{{cosf(a), sinf(a) * sinf(b), -sinf(a) * cosf(b), 0, 0, cosf(b), sinf(b), 0,
                               sinf(a), -cosf(a) * sinf(b), cosf(a) * cosf(b), 0, 0, 0, 0, 1}}};
    T(dev->SetTransform(D3DTS_PROJECTION, &proj));
    T(dev->SetTransform(D3DTS_VIEW, &view));
    T(dev->SetTransform(D3DTS_WORLD, &world));
}

// ---- the pictures ------------------------------------------------------

static void t_clear()
{
    clear(0xff102030);
    const D3DRECT r[2] = {{10, 10, 50, 40}, {60, 50, 120, 120}};
    T(dev->Clear(2, r, D3DCLEAR_TARGET, 0xffff8000, 1, 0));
    const D3DVIEWPORT9 v = {30, 90, 20, 30, 0, 1};
    T(dev->SetViewport(&v));
    T(dev->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff00ff80, 1, 0));
}

static void t_ff_triangle()
{
    clear();
    const VT v[3] = {{64, 8, .5f, 1, 0xffff0000}, {120, 118, .5f, 1, 0xff00ff00}, {8, 118, .5f, 1, 0xff0000ff}};
    T(dev->SetFVF(FVF_VT));
    T(dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, v, sizeof v[0]));
}

static void t_ff_flat()
{
    T(dev->SetRenderState(D3DRS_SHADEMODE, D3DSHADE_FLAT));
    t_ff_triangle();
}

static void t_ff_light()
{
    clear();
    look();
    // A bent sheet, so that every row has another normal.
    enum { N = 12 };
    static VPN v[(N + 1) * (N + 1)];
    static WORD idx[N * N * 6];
    for (int y = 0; y <= N; y++)
        for (int x = 0; x <= N; x++) {
            float a = (x / (float)N - .5f) * 2.4f;
            VPN p = {sinf(a), (y / (float)N - .5f) * 1.8f, 1 - cosf(a), sinf(a), 0, -cosf(a)};
            v[y * (N + 1) + x] = p;
        }
    int n = 0;
    for (int y = 0; y < N; y++)
        for (int x = 0; x < N; x++) {
            WORD a = (WORD)(y * (N + 1) + x), b = (WORD)(a + 1), c = (WORD)(a + N + 1), d = (WORD)(c + 1);
            idx[n++] = a, idx[n++] = c, idx[n++] = b, idx[n++] = b, idx[n++] = c, idx[n++] = d;
        }
    D3DLIGHT9 l = {};
    l.Type = D3DLIGHT_DIRECTIONAL;
    l.Diffuse.r = 1, l.Diffuse.g = .9f, l.Diffuse.b = .6f;
    l.Specular.r = l.Specular.g = l.Specular.b = 1;
    l.Direction.x = .4f, l.Direction.y = -.3f, l.Direction.z = 1;
    T(dev->SetLight(0, &l));
    T(dev->LightEnable(0, TRUE));
    D3DLIGHT9 p = {};
    p.Type = D3DLIGHT_POINT;
    p.Diffuse.b = 1, p.Diffuse.g = .3f;
    p.Position.x = -1.5f, p.Position.y = 1, p.Position.z = -1;
    p.Range = 10, p.Attenuation0 = .3f, p.Attenuation1 = .3f;
    T(dev->SetLight(1, &p));
    T(dev->LightEnable(1, TRUE));
    D3DMATERIAL9 m = {};
    m.Diffuse.r = .8f, m.Diffuse.g = .5f, m.Diffuse.b = .9f, m.Diffuse.a = 1;
    m.Ambient.r = m.Ambient.g = m.Ambient.b = 1;
    m.Specular.r = m.Specular.g = m.Specular.b = .7f;
    m.Power = 12;
    T(dev->SetMaterial(&m));
    T(dev->SetRenderState(D3DRS_LIGHTING, TRUE));
    T(dev->SetRenderState(D3DRS_SPECULARENABLE, TRUE));
    T(dev->SetRenderState(D3DRS_AMBIENT, 0xff202030));
    T(dev->SetRenderState(D3DRS_NORMALIZENORMALS, TRUE));
    T(dev->SetFVF(FVF_VPN));
    T(dev->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, 0, (N + 1) * (N + 1), N * N * 2, idx, D3DFMT_INDEX16, v,
                                  sizeof v[0]));
    T(dev->LightEnable(0, FALSE));
    T(dev->LightEnable(1, FALSE));
}

static void t_ff_texture()
{
    clear();
    IDirect3DTexture9 *t = checker(D3DFMT_A8R8G8B8, 64, 0);
    T(dev->SetTexture(0, t));
    T(dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE));
    quad(0, 0, 64, 64, 0xffffffff);
    quad(64, 0, 128, 64, 0xff80ff80, .5f, 2, 2);
    T(dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR));
    T(dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR));
    quad(0, 64, 64, 128, 0xffffffff, .5f, .5f, .5f);
    T(dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP));
    T(dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_MIRROR));
    quad(64, 64, 128, 128, 0xffff80ff, .5f, 1.5f, 2);
    drop(t);
}

static void t_ff_perspective()
{
    clear();
    look();
    IDirect3DTexture9 *t = checker(D3DFMT_X8R8G8B8, 64, 0);
    T(dev->SetTexture(0, t));
    T(dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1));
    T(dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT));
    const VPT v[4] = {{-1, 1, 0, 0, 0}, {1, 1, 0, 1, 0}, {-1, -1, 0, 0, 1}, {1, -1, 0, 1, 1}};
    T(dev->SetFVF(FVF_VPT));
    T(dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, v, sizeof v[0]));
    drop(t);
}

static void t_mipmap()
{
    clear();
    IDirect3DTexture9 *t = checker(D3DFMT_X8R8G8B8, 64, 0);
    T(dev->SetTexture(0, t));
    T(dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1));
    T(dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_POINT));
    quad(0, 0, 64, 64, ~0u);
    quad(64, 0, 96, 32, ~0u);
    quad(96, 0, 112, 16, ~0u);
    quad(112, 0, 120, 8, ~0u);
    T(dev->SetSamplerState(0, D3DSAMP_MAXMIPLEVEL, 2));
    quad(0, 64, 64, 128, ~0u);
    quad(64, 64, 72, 72, ~0u);          // a level below the one asked for as the largest
    drop(t);
}

static void t_ff_stages()
{
    clear();
    IDirect3DTexture9 *a = checker(D3DFMT_A8R8G8B8, 32, 1), *b = checker(D3DFMT_L8, 16, 1);
    struct { float x, y, z, w; DWORD c, s; float u0, v0, u1, v1; } q[4] = {
        {-.5f, -.5f, .5f, 1, 0xff8080ff, 0, 0, 0, 0, 0}, {127.5f, -.5f, .5f, 1, 0xffff8080, 0x40404040, 2, 0, 1, 0},
        {-.5f, 127.5f, .5f, 1, 0x80ffffff, 0, 0, 2, 0, 1}, {127.5f, 127.5f, .5f, 1, 0xff80ff80, 0x00202020, 2, 2, 1, 1}};
    T(dev->SetTexture(0, a));
    T(dev->SetTexture(1, b));
    T(dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE2X));
    T(dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1));
    T(dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_ADDSIGNED));
    T(dev->SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_TEXTURE));
    T(dev->SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_CURRENT));
    T(dev->SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 1));
    T(dev->SetRenderState(D3DRS_SPECULARENABLE, TRUE));
    T(dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_SPECULAR | D3DFVF_TEX2));
    T(dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof q[0]));
    drop(a);
    drop(b);
}

static void t_formats()
{
    static const D3DFORMAT f[] = {D3DFMT_A8R8G8B8, D3DFMT_X8R8G8B8, D3DFMT_R5G6B5, D3DFMT_A1R5G5B5,
                                  D3DFMT_A4R4G4B4, D3DFMT_L8,       D3DFMT_A8,     D3DFMT_A8L8};
    clear();
    T(dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1));
    T(dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1));
    T(dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE));
    T(dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE));
    T(dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA));
    T(dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA));
    for (int i = 0; i < 8; i++) {
        IDirect3DTexture9 *t = checker(f[i], 32, 1);
        T(dev->SetTexture(0, t));
        quad(32.f * (i & 3), i < 4 ? 0.f : 64.f, 32.f * (i & 3) + 32, i < 4 ? 64.f : 128.f, ~0u);
        drop(t);
    }
}

static void t_dxt()
{
    static const D3DFORMAT f[3] = {D3DFMT_DXT1, D3DFMT_DXT3, D3DFMT_DXT5};
    clear();
    T(dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1));
    T(dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1));
    T(dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE));
    T(dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE));
    T(dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA));
    T(dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA));
    for (int i = 0; i < 3; i++) {
        IDirect3DTexture9 *t = nullptr, *s = nullptr;
        D3DLOCKED_RECT r = {};
        T(dev->CreateTexture(16, 16, 1, 0, f[i], D3DPOOL_SYSTEMMEM, &t, nullptr));
        T(dev->CreateTexture(16, 16, 1, 0, f[i], D3DPOOL_DEFAULT, &s, nullptr));
        if (!t || !s || FAILED(t->LockRect(0, &r, nullptr, 0))) {
            T(E_FAIL);
            drop(t);
            drop(s);
            return;
        }
        for (int y = 0; y < 4; y++)
            for (int x = 0; x < 4; x++) {
                BYTE *b = (BYTE *)r.pBits + y * r.Pitch + x * (i ? 16 : 8);
                if (i) {
                    for (int k = 0; k < 8; k++)
                        b[k] = (BYTE)(i == 1 ? 0x37 * (x + 1) + k * 0x11 : k == 0 ? 255 - y * 40 : k == 1 ? x * 30 : 0x53 * k + x);
                    b += 8;
                }
                WORD c0 = (WORD)(0xf800 >> x), c1 = (WORD)(0x07e0 | y);
                memcpy(b, &c0, 2);
                memcpy(b + 2, &c1, 2);
                b[4] = 0x1b, b[5] = 0xe4, b[6] = 0x1b, b[7] = 0xe4;
            }
        T(t->UnlockRect(0));
        T(dev->UpdateTexture(t, s));
        T(dev->SetTexture(0, s));
        quad(42.f * i, 0, 42.f * i + 42, 128, ~0u);
        drop(t);
        drop(s);
    }
}

static const char kHlsl[] = R"(
float4x4 m : register(c0);
float4 k : register(c4);
float4 many[8] : register(c8);
int4 count : register(i0);
bool flip : register(b0);
sampler2D s0 : register(s0);
samplerCUBE sc : register(s1);
sampler2D sv : register(s0);

struct V { float4 p : POSITION; float4 c : COLOR0; float2 t : TEXCOORD0; };

V vs20(float3 p : POSITION, float4 c : COLOR0, float2 t : TEXCOORD0) {
    V o;
    o.p = mul(float4(p, 1), m);
    o.c = c * k;
    o.t = t * k.w;
    return o;
}
float4 ps20(V i) : COLOR0 {
    float4 t = tex2D(s0, i.t);
    float2 d = i.t * 2 - 1;
    return lerp(i.c, t, smoothstep(0.2, 0.9, length(d))) + 0.1 * sin(i.t.x * 12);
}
V vs30(float3 p : POSITION, float4 c : COLOR0, float2 t : TEXCOORD0) {
    V o;
    float3 q = p;
    for (int i = 0; i < count.x; i++)
        q.xy += many[i].xy;
    if (flip)
        q.x = -q.x;
    o.p = mul(float4(q, 1), m);
    o.c = c + many[(int)(t.x * 3)];
    o.t = t;
    return o;
}
float4 ps30(float2 t : TEXCOORD0, float4 c : COLOR0, float2 at : VPOS, float face : VFACE) : COLOR0 {
    float4 o = c * 0.5;
    [loop] for (int i = 0; i < 6; i++) {
        if (t.x * 6 < i)
            break;
        o.rgb += tex2Dlod(s0, float4(t * (i + 1) * 0.25, 0, 0)).rgb * 0.15;
    }
    if (fmod(at.x + at.y, 8) < 2)
        o.g = 1;
    if (face < 0)
        o.b = 1;
    return o + float4(abs(ddx(t.x)) * 8, 0, 0, 0);
}
struct MRT { float4 a : COLOR0; float4 b : COLOR1; };
MRT psmrt(float2 t : TEXCOORD0, float4 c : COLOR0) {
    MRT o;
    o.a = float4(t, 0, 1);
    o.b = float4(1 - t.x, c.g, t.y, 1);
    return o;
}
float4 pscube(float2 t : TEXCOORD0) : COLOR0 {
    float2 a = t * float2(6.28318, 3.14159);
    return texCUBE(sc, float3(sin(a.y) * sin(a.x), cos(a.y), sin(a.y) * cos(a.x)));
}
V vsvtf(float3 p : POSITION, float2 t : TEXCOORD0) {
    V o;
    float4 h = tex2Dlod(sv, float4(t, 0, 0));
    o.p = float4(p.xy * (0.5 + 0.5 * h.x), 0.5, 1);
    o.c = h;
    o.t = t;
    return o;
}
float4 vsvtf0(float3 p : POSITION) : POSITION { return float4(p.xy, 0.5, 1); }
float4 psface(float face : VFACE) : COLOR0 { return face < 0 ? float4(0, 0, 1, 1) : float4(1, 1, 0, 1); }
float4 pscolor(float4 c : COLOR0) : COLOR0 { return c; }
float4 a : register(c5);
float4 b : register(c6);
V vstypes(float4 p : POSITION, float4 c : TEXCOORD0) {
    V o;
    o.p = float4(p.xy * k.xy + k.zw, 0.5, p.w);
    o.c = c * a + b;
    o.t = 0;
    return o;
}
V vsinst(float3 p : POSITION, float4 c : COLOR0, float4 at : TEXCOORD1) {
    V o;
    o.p = float4(p.xy * at.z + at.xy, 0.5, 1);
    o.c = c * at.w;
    o.t = 0;
    return o;
}
)";

struct VS3 { float x, y, z; DWORD c; float u, v; };
static const VS3 kSheet[4] = {{-.9f, .9f, .5f, 0xffff4040, 0, 0}, {.9f, .9f, .5f, 0xff40ff40, 1, 0},
                              {-.9f, -.9f, .5f, 0xff4040ff, 0, 1}, {.9f, -.9f, .5f, 0xffffff40, 1, 1}};
#define FVF_VS3 (D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX1)

static void with_shaders(const char *vs, const char *vt, const char *ps, const char *pt)
{
    IDirect3DVertexShader9 *v = vertex_shader(compile(kHlsl, vs, vt));
    IDirect3DPixelShader9 *p = pixel_shader(compile(kHlsl, ps, pt));
    IDirect3DTexture9 *t = checker(D3DFMT_X8R8G8B8, 32, 1);
    const float m[16] = {.9f, .1f, 0, 0, -.1f, .9f, 0, 0, 0, 0, 1, 0, .05f, 0, 0, 1};
    const float k[4] = {1, .8f, .6f, 1};
    const float many[8][4] = {{.02f, .03f, .1f, 0}, {.02f, -.05f, 0, 0}, {.01f, .02f, .3f, 0}, {-.1f, 0, 0, 0}};
    const int count[4] = {3, 0, 0, 0};
    const BOOL flip = TRUE;
    T(dev->SetVertexShader(v));
    T(dev->SetPixelShader(p));
    T(dev->SetTexture(0, t));
    T(dev->SetFVF(FVF_VS3));
    T(dev->SetVertexShaderConstantF(0, m, 4));
    T(dev->SetVertexShaderConstantF(4, k, 1));
    T(dev->SetVertexShaderConstantF(8, many[0], 8));
    T(dev->SetVertexShaderConstantI(0, count, 1));
    T(dev->SetVertexShaderConstantB(0, &flip, 1));
    T(dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, kSheet, sizeof kSheet[0]));
    T(dev->SetVertexShader(nullptr));
    T(dev->SetPixelShader(nullptr));
    drop(v);
    drop(p);
    drop(t);
}

static void t_shader20() { clear(); with_shaders("vs20", "vs_2_0", "ps20", "ps_2_0"); }
static void t_shader30() { clear(); with_shaders("vs30", "vs_3_0", "ps30", "ps_3_0"); }

// Which way round a triangle is, as the pixel shader is told.
static void t_face()
{
    clear();
    IDirect3DVertexShader9 *v = vertex_shader(compile(kHlsl, "vsvtf0", "vs_3_0"));
    IDirect3DPixelShader9 *p = pixel_shader(compile(kHlsl, "psface", "ps_3_0"));
    const VPT q[6] = {{-.9f, .9f, 0, 0, 0}, {-.1f, .9f, 0, 0, 0}, {-.9f, -.9f, 0, 0, 0},
                      {.1f, .9f, 0, 0, 0}, {.1f, -.9f, 0, 0, 0}, {.9f, .9f, 0, 0, 0}};
    T(dev->SetVertexShader(v));
    T(dev->SetPixelShader(p));
    T(dev->SetFVF(FVF_VPT));
    T(dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 2, q, sizeof q[0]));
    T(dev->SetVertexShader(nullptr));
    T(dev->SetPixelShader(nullptr));
    drop(v);
    drop(p);
}

static void t_shader11()
{
    clear();
    IDirect3DVertexShader9 *v = vertex_shader(assemble("vs_1_1\ndcl_position v0\ndcl_color v1\ndcl_texcoord v2\n"
                                                       "def c1, 0.5, 0.5, 0, 1\nmov oPos, v0\nmul oD0, v1, c0\nmov oT0, v2\n"));
    IDirect3DPixelShader9 *p = pixel_shader(assemble("ps_1_4\ntexld r0, t0\nmul_x2 r0, r0, v0\nadd_sat r0, r0, c0\n"));
    IDirect3DPixelShader9 *q = pixel_shader(assemble("ps_1_1\ntex t0\nlrp r0, v0, t0, 1-v0\n"));
    IDirect3DTexture9 *t = checker(D3DFMT_X8R8G8B8, 32, 1);
    const float k[4] = {1, .7f, .7f, 1}, a[4] = {.1f, 0, .2f, 0};
    T(dev->SetVertexShader(v));
    T(dev->SetTexture(0, t));
    T(dev->SetFVF(FVF_VS3));
    T(dev->SetVertexShaderConstantF(0, k, 1));
    T(dev->SetPixelShaderConstantF(0, a, 1));
    T(dev->SetPixelShader(p));
    T(dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, kSheet, sizeof kSheet[0]));
    T(dev->SetPixelShader(q));
    T(dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 1, kSheet + 1, sizeof kSheet[0]));
    T(dev->SetVertexShader(nullptr));
    T(dev->SetPixelShader(nullptr));
    drop(v);
    drop(p);
    drop(q);
    drop(t);
}

static void t_alphatest()
{
    clear();
    IDirect3DTexture9 *t = checker(D3DFMT_A8R8G8B8, 32, 1);
    T(dev->SetTexture(0, t));
    T(dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1));
    T(dev->SetRenderState(D3DRS_ALPHATESTENABLE, TRUE));
    // Back and forth between two tests with one shader.
    static const struct { DWORD func, ref; } k[8] = {{D3DCMP_GREATER, 0x80}, {D3DCMP_LESS, 0x80},
        {D3DCMP_GREATEREQUAL, 0xff}, {D3DCMP_LESSEQUAL, 0x40}, {D3DCMP_EQUAL, 0x40}, {D3DCMP_NOTEQUAL, 0x40},
        {D3DCMP_ALWAYS, 0}, {D3DCMP_NEVER, 0}};
    for (int i = 0; i < 8; i++) {
        T(dev->SetRenderState(D3DRS_ALPHAFUNC, k[i].func));
        T(dev->SetRenderState(D3DRS_ALPHAREF, k[i].ref));
        quad(32.f * (i & 3), i < 4 ? 0.f : 64.f, 32.f * (i & 3) + 32, i < 4 ? 64.f : 128.f, ~0u);
    }
    drop(t);
}

static void t_blend()
{
    clear(0xff406080);
    quad(0, 0, 128, 40, 0xffa0a000);
    T(dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE));
    static const DWORD k[8][3] = {{D3DBLEND_SRCALPHA, D3DBLEND_INVSRCALPHA, D3DBLENDOP_ADD},
        {D3DBLEND_ONE, D3DBLEND_ONE, D3DBLENDOP_ADD}, {D3DBLEND_ONE, D3DBLEND_ONE, D3DBLENDOP_SUBTRACT},
        {D3DBLEND_ONE, D3DBLEND_ONE, D3DBLENDOP_REVSUBTRACT}, {D3DBLEND_DESTCOLOR, D3DBLEND_ZERO, D3DBLENDOP_ADD},
        {D3DBLEND_ONE, D3DBLEND_ONE, D3DBLENDOP_MIN}, {D3DBLEND_ONE, D3DBLEND_ONE, D3DBLENDOP_MAX},
        {D3DBLEND_BLENDFACTOR, D3DBLEND_INVBLENDFACTOR, D3DBLENDOP_ADD}};
    T(dev->SetRenderState(D3DRS_BLENDFACTOR, 0xff40c080));
    for (int i = 0; i < 8; i++) {
        T(dev->SetRenderState(D3DRS_SRCBLEND, k[i][0]));
        T(dev->SetRenderState(D3DRS_DESTBLEND, k[i][1]));
        T(dev->SetRenderState(D3DRS_BLENDOP, k[i][2]));
        quad(16.f * i, 10, 16.f * i + 14, 90, 0x80c04060);
    }
    T(dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE));
    T(dev->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_GREEN));
    quad(0, 100, 128, 120, 0xffffffff);
}

static void t_depth()
{
    clear();
    T(dev->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE));
    const VT a[6] = {{0, 0, .1f, 1, 0xffff0000}, {128, 0, .9f, 1, 0xffff0000}, {0, 128, .1f, 1, 0xffff0000},
                     {0, 0, .9f, 1, 0xff00ff00}, {128, 0, .1f, 1, 0xff00ff00}, {128, 128, .1f, 1, 0xff00ff00}};
    T(dev->SetFVF(FVF_VT));
    T(dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 2, a, sizeof a[0]));
    T(dev->SetRenderState(D3DRS_ZFUNC, D3DCMP_GREATER));
    T(dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE));
    quad(20, 20, 108, 60, 0xff0000ff, .5f);
    T(dev->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL));
    quad(20, 70, 108, 100, 0xffffffff, .5f);
}

static void t_stencil()
{
    clear();
    T(dev->SetRenderState(D3DRS_STENCILENABLE, TRUE));
    T(dev->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_ALWAYS));
    T(dev->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_INCRSAT));
    T(dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0));
    quad(10, 10, 80, 80, 0);
    quad(40, 40, 120, 120, 0);
    T(dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xf));
    T(dev->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_KEEP));
    T(dev->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_EQUAL));
    T(dev->SetRenderState(D3DRS_STENCILREF, 1));
    quad(0, 0, 128, 128, 0xffff8000);
    T(dev->SetRenderState(D3DRS_STENCILREF, 2));
    quad(0, 0, 128, 128, 0xff00ffff);
}

static void t_fog()
{
    clear(0xff808080);
    look();
    const VP v[4] = {{-1.5f, 1, 2, 0xffff0000}, {1.5f, 1, 2, 0xff00ff00}, {-1.5f, -1, -1, 0xff0000ff}, {1.5f, -1, -1, 0xffffff00}};
    const float s = .5f, e = 9, d = .3f;     // no vertex past either end
    T(dev->SetRenderState(D3DRS_FOGENABLE, TRUE));
    T(dev->SetRenderState(D3DRS_FOGCOLOR, 0xffc0c0c0));
    T(dev->SetRenderState(D3DRS_FOGSTART, *(const DWORD *)&s));
    T(dev->SetRenderState(D3DRS_FOGEND, *(const DWORD *)&e));
    T(dev->SetRenderState(D3DRS_FOGDENSITY, *(const DWORD *)&d));
    T(dev->SetFVF(FVF_VP));
    static const DWORD k[4][2] = {{D3DFOG_NONE, D3DFOG_LINEAR}, {D3DFOG_NONE, D3DFOG_EXP}, {D3DFOG_LINEAR, D3DFOG_NONE},
                                  {D3DFOG_EXP2, D3DFOG_NONE}};
    for (int i = 0; i < 4; i++) {
        const D3DVIEWPORT9 p = {(DWORD)(i & 1) * 64, (DWORD)(i >> 1) * 64, 64, 64, 0, 1};
        T(dev->SetViewport(&p));
        T(dev->SetRenderState(D3DRS_FOGTABLEMODE, k[i][0]));
        T(dev->SetRenderState(D3DRS_FOGVERTEXMODE, k[i][1]));
        T(dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, v, sizeof v[0]));
    }
}

static void t_points()
{
    clear();
    IDirect3DTexture9 *t = checker(D3DFMT_X8R8G8B8, 16, 1);
    const VT v[3] = {{20, 20, .5f, 1, 0xffffffff}, {70.3f, 30.3f, .5f, 1, 0xff80ff80}, {64.3f, 90.3f, .5f, 1, 0xffff8080}};
    float size = 1;
    T(dev->SetFVF(FVF_VT));
    T(dev->DrawPrimitiveUP(D3DPT_POINTLIST, 1, v, sizeof v[0]));
    size = 16;
    T(dev->SetRenderState(D3DRS_POINTSIZE, *(DWORD *)&size));
    T(dev->DrawPrimitiveUP(D3DPT_POINTLIST, 1, v + 1, sizeof v[0]));
    size = 32;
    T(dev->SetRenderState(D3DRS_POINTSIZE, *(DWORD *)&size));
    T(dev->SetRenderState(D3DRS_POINTSPRITEENABLE, TRUE));
    T(dev->SetTexture(0, t));
    T(dev->DrawPrimitiveUP(D3DPT_POINTLIST, 1, v + 2, sizeof v[0]));
    drop(t);
}

static void t_lines()
{
    clear();
    const VT v[6] = {{10, 10, .5f, 1, 0xffff0000}, {110, 10, .5f, 1, 0xffffff00}, {110, 90, .5f, 1, 0xff00ffff},
                     {10, 90, .5f, 1, 0xff0000ff}, {64, 20, .5f, 1, 0xffffffff}, {64, 80, .5f, 1, 0xffffffff}};
    T(dev->SetFVF(FVF_VT));
    T(dev->DrawPrimitiveUP(D3DPT_LINESTRIP, 3, v, sizeof v[0]));
    T(dev->DrawPrimitiveUP(D3DPT_LINELIST, 1, v + 4, sizeof v[0]));
}

static void t_clipplane()
{
    clear();
    look();
    const float p[4] = {1, .5f, 0, .2f}, q[4] = {-.3f, 1, 0, .6f};
    const VP v[4] = {{-1, 1, 0, 0xffff0000}, {1, 1, 0, 0xff00ff00}, {-1, -1, 0, 0xff0000ff}, {1, -1, 0, 0xffffff00}};
    T(dev->SetClipPlane(0, p));
    T(dev->SetClipPlane(1, q));
    T(dev->SetRenderState(D3DRS_CLIPPLANEENABLE, 3));
    T(dev->SetFVF(FVF_VP));
    T(dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, v, sizeof v[0]));
}

static void t_cull_scissor()
{
    clear();
    const VT a[3] = {{10, 10, .5f, 1, 0xffff0000}, {60, 10, .5f, 1, 0xffff0000}, {10, 60, .5f, 1, 0xffff0000}};
    const VT b[3] = {{70, 10, .5f, 1, 0xff00ff00}, {70, 60, .5f, 1, 0xff00ff00}, {120, 10, .5f, 1, 0xff00ff00}};
    T(dev->SetFVF(FVF_VT));
    T(dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_CCW));
    T(dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, a, sizeof a[0]));
    T(dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, b, sizeof b[0]));
    T(dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE));
    const RECT r = {30, 70, 90, 110};
    T(dev->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE));
    T(dev->SetScissorRect(&r));
    quad(0, 64, 128, 128, 0xffffffff);
}

static void t_buffers()
{
    clear();
    IDirect3DVertexBuffer9 *vb = nullptr;
    IDirect3DIndexBuffer9 *ib = nullptr;
    VT *p = nullptr;
    WORD *q = nullptr;
    T(dev->CreateVertexBuffer(64 * sizeof(VT), D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, FVF_VT, D3DPOOL_DEFAULT, &vb, nullptr));
    T(dev->CreateIndexBuffer(12, D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_DEFAULT, &ib, nullptr));
    if (!vb || !ib)
        return;
    T(ib->Lock(0, 0, (void **)&q, 0));
    const WORD idx[6] = {0, 1, 2, 2, 1, 3};
    if (q)
        memcpy(q, idx, sizeof idx);
    T(ib->Unlock());
    T(dev->SetFVF(FVF_VT));
    T(dev->SetStreamSource(0, vb, 0, sizeof(VT)));
    T(dev->SetIndices(ib));
    // 32 rectangles through a buffer of 16: appended, then thrown away and
    // filled again while the first draws may still wait.
    for (int i = 0; i < 32; i++) {
        int at = (i & 15) * 4;
        float x = (float)(i & 7) * 16, y = (float)(i >> 3) * 32;
        DWORD c = 0xff000000 | i * 0x070503 + 0x202020;
        T(vb->Lock(at * sizeof(VT), 4 * sizeof(VT), (void **)&p, at ? D3DLOCK_NOOVERWRITE : D3DLOCK_DISCARD));
        if (!p)
            break;
        const VT v[4] = {{x, y, .5f, 1, c}, {x + 14, y, .5f, 1, c}, {x, y + 30, .5f, 1, ~c}, {x + 14, y + 30, .5f, 1, c}};
        memcpy(p, v, sizeof v);
        T(vb->Unlock());
        T(dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, at, 0, 4, 0, 2));
    }
    T(dev->SetStreamSource(0, nullptr, 0, 0));
    T(dev->SetIndices(nullptr));
    drop(vb);
    drop(ib);
}

static void t_instancing()
{
    clear();
    const D3DVERTEXELEMENT9 e[] = {{0, 0, D3DDECLTYPE_FLOAT3, 0, D3DDECLUSAGE_POSITION, 0},
                                   {0, 12, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 0},
                                   {1, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_TEXCOORD, 1}, D3DDECL_END()};
    const VP v[4] = {{-1, 1, 0, 0xffff0000}, {1, 1, 0, 0xff00ff00}, {-1, -1, 0, 0xff0000ff}, {1, -1, 0, 0xffffffff}};
    const float at[5][4] = {{-.6f, .6f, .3f, 1}, {.6f, .6f, .2f, .8f}, {0, 0, .25f, .6f}, {-.5f, -.6f, .15f, .9f}, {.6f, -.5f, .35f, .5f}};
    const WORD idx[6] = {0, 1, 2, 2, 1, 3};
    IDirect3DVertexDeclaration9 *d = nullptr;
    IDirect3DVertexBuffer9 *a = nullptr, *b = nullptr;
    IDirect3DIndexBuffer9 *i = nullptr;
    void *p = nullptr;
    T(dev->CreateVertexDeclaration(e, &d));
    T(dev->CreateVertexBuffer(sizeof v, 0, 0, D3DPOOL_DEFAULT, &a, nullptr));
    T(dev->CreateVertexBuffer(sizeof at, 0, 0, D3DPOOL_DEFAULT, &b, nullptr));
    T(dev->CreateIndexBuffer(sizeof idx, 0, D3DFMT_INDEX16, D3DPOOL_DEFAULT, &i, nullptr));
    if (!a || !b || !i)
        return;
    T(a->Lock(0, 0, &p, 0)); if (p) memcpy(p, v, sizeof v); T(a->Unlock()); p = nullptr;
    T(b->Lock(0, 0, &p, 0)); if (p) memcpy(p, at, sizeof at); T(b->Unlock()); p = nullptr;
    T(i->Lock(0, 0, &p, 0)); if (p) memcpy(p, idx, sizeof idx); T(i->Unlock());
    IDirect3DVertexShader9 *vs = vertex_shader(compile(kHlsl, "vsinst", "vs_3_0"));
    IDirect3DPixelShader9 *ps = pixel_shader(compile(kHlsl, "pscolor", "ps_3_0"));
    T(dev->SetVertexShader(vs));
    T(dev->SetPixelShader(ps));
    T(dev->SetVertexDeclaration(d));
    T(dev->SetStreamSource(0, a, 0, sizeof v[0]));
    T(dev->SetStreamSourceFreq(0, D3DSTREAMSOURCE_INDEXEDDATA | 5));
    T(dev->SetStreamSource(1, b, 0, sizeof at[0]));
    T(dev->SetStreamSourceFreq(1, D3DSTREAMSOURCE_INSTANCEDATA | 1));
    T(dev->SetIndices(i));
    T(dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 4, 0, 2));
    T(dev->SetStreamSourceFreq(0, 1));
    T(dev->SetStreamSourceFreq(1, 1));
    T(dev->SetStreamSource(0, nullptr, 0, 0));
    T(dev->SetStreamSource(1, nullptr, 0, 0));
    T(dev->SetIndices(nullptr));
    T(dev->SetVertexShader(nullptr));
    T(dev->SetPixelShader(nullptr));
    drop(vs);
    drop(ps);
    drop(d);
    drop(a);
    drop(b);
    drop(i);
}

// Into a texture and with it: the usual post-processing pass.
static void t_render_texture()
{
    IDirect3DTexture9 *t = nullptr;
    IDirect3DSurface9 *s = nullptr, *back = nullptr;
    T(dev->GetRenderTarget(0, &back));
    T(dev->CreateTexture(128, 128, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &t, nullptr));
    if (t)
        T(t->GetSurfaceLevel(0, &s));
    T(dev->SetRenderTarget(0, s));
    t_ff_triangle();
    T(dev->SetRenderTarget(0, back));
    clear(0xff000000);
    T(dev->SetTexture(0, t));
    T(dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR));
    quad(0, 0, 64, 64, ~0u);
    quad(64, 64, 128, 128, 0xff80ffff);
    drop(back);
    drop(s);
    drop(t);
}

static void t_mrt()
{
    IDirect3DTexture9 *t = nullptr;
    IDirect3DSurface9 *s = nullptr;
    T(dev->CreateTexture(128, 128, 1, D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &t, nullptr));
    if (t)
        T(t->GetSurfaceLevel(0, &s));
    T(dev->SetRenderTarget(1, s));
    clear();
    with_shaders("vs20", "vs_2_0", "psmrt", "ps_2_0");
    T(dev->SetRenderTarget(1, nullptr));
    T(dev->SetTexture(0, t));
    T(dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT));
    quad(64, 0, 128, 128, ~0u);
    drop(s);
    drop(t);
}

// Added to what is there, each target with its own write mask.
static void t_mrt_mask()
{
    IDirect3DTexture9 *t = nullptr;
    IDirect3DSurface9 *s = nullptr;
    T(dev->CreateTexture(128, 128, 1, D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &t, nullptr));
    if (t)
        T(t->GetSurfaceLevel(0, &s));
    T(dev->SetRenderTarget(1, s));
    clear();
    T(dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE));
    T(dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE));
    T(dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE));
    T(dev->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_GREEN));
    T(dev->SetRenderState(D3DRS_COLORWRITEENABLE1, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_BLUE));
    with_shaders("vs20", "vs_2_0", "psmrt", "ps_2_0");
    T(dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE));
    T(dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xf));
    T(dev->SetRenderState(D3DRS_COLORWRITEENABLE1, 0xf));
    T(dev->SetRenderTarget(1, nullptr));
    T(dev->SetTexture(0, t));
    T(dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT));
    quad(64, 0, 128, 128, ~0u);
    drop(s);
    drop(t);
}

static void t_cube()
{
    clear();
    IDirect3DCubeTexture9 *t = nullptr, *u = nullptr;
    T(dev->CreateCubeTexture(16, 1, 0, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &t, nullptr));
    T(dev->CreateCubeTexture(16, 1, 0, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &u, nullptr));
    if (!t || !u)
        return;
    static const DWORD c[6] = {0xffff0000, 0xff00ff00, 0xff0000ff, 0xffffff00, 0xff00ffff, 0xffff00ff};
    for (int f = 0; f < 6; f++) {
        D3DLOCKED_RECT r = {};
        T(t->LockRect((D3DCUBEMAP_FACES)f, 0, &r, nullptr, 0));
        for (int y = 0; r.pBits && y < 16; y++)
            for (int x = 0; x < 16; x++)
                ((DWORD *)((BYTE *)r.pBits + y * r.Pitch))[x] = x < 4 && y < 4 ? 0xffffffff : c[f];
        T(t->UnlockRect((D3DCUBEMAP_FACES)f, 0));
    }
    T(dev->UpdateTexture(t, u));
    T(dev->SetTexture(1, u));
    with_shaders("vs20", "vs_2_0", "pscube", "ps_2_0");
    T(dev->SetTexture(1, nullptr));
    drop(t);
    drop(u);
}

static void t_vertex_texture()
{
    clear();
    IDirect3DTexture9 *t = nullptr, *s = nullptr;
    D3DLOCKED_RECT r = {};
    T(dev->CreateTexture(4, 4, 1, 0, D3DFMT_A32B32G32R32F, D3DPOOL_SYSTEMMEM, &s, nullptr));
    T(dev->CreateTexture(4, 4, 1, 0, D3DFMT_A32B32G32R32F, D3DPOOL_DEFAULT, &t, nullptr));
    if (!s || !t || FAILED(s->LockRect(0, &r, nullptr, 0))) {
        T(E_FAIL);
        return;
    }
    for (int y = 0; y < 4; y++)
        for (int x = 0; x < 4; x++) {
            const float v[4] = {(x + y) / 6.f, x / 3.f, y / 3.f, 1};
            memcpy((BYTE *)r.pBits + y * r.Pitch + x * 16, v, 16);
        }
    T(s->UnlockRect(0));
    T(dev->UpdateTexture(s, t));
    IDirect3DVertexShader9 *vs = vertex_shader(compile(kHlsl, "vsvtf", "vs_3_0"));
    IDirect3DPixelShader9 *ps = pixel_shader(compile(kHlsl, "pscolor", "ps_3_0"));
    T(dev->SetTexture(D3DVERTEXTEXTURESAMPLER0, t));
    T(dev->SetVertexShader(vs));
    T(dev->SetPixelShader(ps));
    VPT v[4] = {{-1, 1, 0, .1f, .1f}, {1, 1, 0, .9f, .1f}, {-1, -1, 0, .1f, .9f}, {1, -1, 0, .9f, .9f}};
    T(dev->SetFVF(FVF_VPT));
    T(dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, v, sizeof v[0]));
    T(dev->SetTexture(D3DVERTEXTEXTURESAMPLER0, nullptr));
    T(dev->SetVertexShader(nullptr));
    T(dev->SetPixelShader(nullptr));
    drop(vs);
    drop(ps);
    drop(s);
    drop(t);
}

static void t_copies()
{
    clear();
    IDirect3DSurface9 *back = nullptr, *rt = nullptr, *sys = nullptr;
    T(dev->GetRenderTarget(0, &back));
    T(dev->CreateRenderTarget(64, 64, D3DFMT_X8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &rt, nullptr));
    T(dev->CreateOffscreenPlainSurface(32, 32, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, nullptr));
    if (!back || !rt || !sys)
        return;
    D3DLOCKED_RECT r = {};
    T(sys->LockRect(&r, nullptr, 0));
    for (int y = 0; r.pBits && y < 32; y++)
        for (int x = 0; x < 32; x++)
            ((DWORD *)((BYTE *)r.pBits + y * r.Pitch))[x] = 0xff000000 | x * 8 << 16 | y * 8 << 8 | 0x40;
    T(sys->UnlockRect());
    T(dev->ColorFill(rt, nullptr, 0xff800080));
    const RECT f = {8, 8, 24, 40}, d = {0, 0, 128, 60}, part = {0, 16, 32, 48}, right = {70, 70, 120, 120};
    const POINT at = {20, 20};
    T(dev->ColorFill(rt, &f, 0xffffff00));
    T(dev->UpdateSurface(sys, nullptr, rt, &at));
    T(dev->StretchRect(rt, nullptr, back, &d, D3DTEXF_POINT));
    T(dev->StretchRect(rt, &part, back, &right, D3DTEXF_LINEAR));
    drop(back);
    drop(rt);
    drop(sys);
}

static void t_srgb()
{
    clear(0xff000000);
    IDirect3DTexture9 *t = checker(D3DFMT_A8R8G8B8, 32, 1);
    T(dev->SetTexture(0, t));
    T(dev->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, TRUE));
    quad(0, 0, 64, 64, 0xffc0c0c0);
    T(dev->SetRenderState(D3DRS_SRGBWRITEENABLE, TRUE));
    quad(64, 0, 128, 64, 0xffc0c0c0);
    T(dev->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE));
    quad(0, 64, 64, 128, 0xffc0c0c0);
    drop(t);
}

static void t_autogen()
{
    clear();
    IDirect3DTexture9 *t = nullptr;
    IDirect3DSurface9 *s = nullptr, *back = nullptr;
    T(dev->GetRenderTarget(0, &back));
    T(dev->CreateTexture(128, 128, 0, D3DUSAGE_RENDERTARGET | D3DUSAGE_AUTOGENMIPMAP, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &t, nullptr));
    if (!t)
        return;
    T(t->GetSurfaceLevel(0, &s));
    T(dev->SetRenderTarget(0, s));
    t_ff_triangle();
    T(dev->SetRenderTarget(0, back));
    T(dev->SetTexture(0, t));
    T(dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_POINT));
    T(dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR));
    quad(0, 0, 64, 64, ~0u);
    quad(64, 64, 96, 96, ~0u);
    quad(100, 100, 108, 108, ~0u);
    drop(back);
    drop(s);
    drop(t);
}

// ---- many resources that look alike ----------------------------------------
// A landscape in tiles: buffers and textures of one size and one format, all
// filled first and drawn later, so nothing but the handle tells them apart.

static DWORD tint(int i, UINT level = 0)
{
    static const DWORD c[8] = {0xffe03030, 0xff30c030, 0xff4060ff, 0xffe0d020, 0xff20c0d0, 0xffd040d0, 0xffffffff, 0xffff9020};
    return (c[i & 7] >> level & 0x7f7f7f7f) | 0xff000000;
}

static void t_alike_buffers()
{
    clear();
    // D3D9Ex has no managed pool.
    const D3DPOOL pool = g_ex ? D3DPOOL_DEFAULT : D3DPOOL_MANAGED;
    IDirect3DVertexBuffer9 *vb[6] = {};
    IDirect3DIndexBuffer9 *ib[6] = {};
    T(dev->SetFVF(FVF_VT));
    for (int i = 0; i < 6; i++) {
        VT *p = nullptr;
        WORD *q = nullptr;
        T(dev->CreateVertexBuffer(8 * sizeof(VT), D3DUSAGE_WRITEONLY, FVF_VT, pool, &vb[i], nullptr));
        T(dev->CreateIndexBuffer(12, D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, pool, &ib[i], nullptr));
        if (!vb[i] || !ib[i])
            return;
        const float x = (float)(i % 3) * 42, y = (float)(i / 3) * 64;
        const VT v[8] = {{x, y, .5f, 1, tint(i)}, {x + 38, y, .5f, 1, tint(i)}, {x, y + 26, .5f, 1, tint(i)}, {x + 38, y + 26, .5f, 1, tint(i)},
                         {x, y + 30, .5f, 1, tint(i + 1)}, {x + 38, y + 30, .5f, 1, tint(i + 1)}, {x, y + 60, .5f, 1, 0xff000000}, {x + 38, y + 60, .5f, 1, tint(i)}};
        T(vb[i]->Lock(0, 0, (void **)&p, 0));
        if (p)
            memcpy(p, v, sizeof v);
        T(vb[i]->Unlock());
        // Every second one shows its lower half.
        const WORD a = (i & 1) * 4;
        const WORD idx[6] = {a, (WORD)(a + 1), (WORD)(a + 2), (WORD)(a + 2), (WORD)(a + 1), (WORD)(a + 3)};
        T(ib[i]->Lock(0, 0, (void **)&q, 0));
        if (q)
            memcpy(q, idx, sizeof idx);
        T(ib[i]->Unlock());
    }
    // The last one filled is not drawn: only what is near is.
    for (int i = 0; i < 5; i++) {
        T(dev->SetStreamSource(0, vb[i], 0, sizeof(VT)));
        T(dev->SetIndices(ib[i]));
        T(dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 8, 0, 2));
    }
    // One changes in part, and the others have to stay.
    VT *p = nullptr;
    T(vb[2]->Lock(sizeof(VT), 2 * sizeof(VT), (void **)&p, 0));
    if (p) {
        const VT v[2] = {{122, 20, .5f, 1, 0xffffffff}, {84, 60, .5f, 1, 0xffffffff}};
        memcpy(p, v, sizeof v);
    }
    T(vb[2]->Unlock());
    for (int i = 0; i < 5; i += 2) {
        T(dev->SetStreamSource(0, vb[i], 0, sizeof(VT)));
        T(dev->SetIndices(ib[i]));
        T(dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 8, 0, 2));
    }
    T(dev->SetStreamSource(0, nullptr, 0, 0));
    T(dev->SetIndices(nullptr));
    for (int i = 0; i < 6; i++) {
        drop(vb[i]);
        drop(ib[i]);
    }
}

static void paint(IDirect3DTexture9 *t, int i, UINT level, const RECT *part = nullptr)
{
    D3DLOCKED_RECT r = {};
    D3DSURFACE_DESC d = {};
    T(t->GetLevelDesc(level, &d));
    HRESULT hr = t->LockRect(level, &r, part, 0);
    T(hr);
    if (FAILED(hr))
        return;
    const UINT w = part ? part->right - part->left : d.Width, h = part ? part->bottom - part->top : d.Height;
    for (UINT y = 0; y < h; y++)
        for (UINT x = 0; x < w; x++)
            ((DWORD *)((BYTE *)r.pBits + y * r.Pitch))[x] = x + y < w / 3 ? 0xff000000 : tint(i, level);
    T(t->UnlockRect(level));
}

static void t_alike_textures()
{
    clear();
    static const UINT size[8] = {64, 32, 64, 16, 32, 64, 32, 64};
    IDirect3DTexture9 *t[8] = {}, *s[8] = {};
    for (int i = 0; i < 8; i++) {
        T(dev->CreateTexture(size[i], size[i], 0, 0, D3DFMT_X8R8G8B8, g_ex ? D3DPOOL_SYSTEMMEM : D3DPOOL_MANAGED, &t[i], nullptr));
        if (!t[i])
            return;
        for (UINT l = 0; l < t[i]->GetLevelCount(); l++)
            paint(t[i], i, l);
    }
    for (int i = 0; g_ex && i < 8; i++) {
        T(dev->CreateTexture(size[i], size[i], 0, 0, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &s[i], nullptr));
        if (s[i])
            T(dev->UpdateTexture(t[i], s[i]));
    }
    T(dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_POINT));
    for (int i = 0; i < 7; i++) {
        const float x = (float)(i & 3) * 32, y = (float)(i >> 2) * 64;
        T(dev->SetTexture(0, g_ex ? s[i] : t[i]));
        quad(x, y, x + 30, y + 30, ~0u);
        quad(x, y + 32, x + 14, y + 46, ~0u);
        quad(x + 16, y + 32, x + 22, y + 38, ~0u);
    }
    // A texture made last to be drawn into is of nobody's content either.
    IDirect3DTexture9 *r = nullptr;
    IDirect3DSurface9 *o = nullptr, *back = nullptr;
    T(dev->GetRenderTarget(0, &back));
    T(dev->CreateTexture(32, 32, 1, D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &r, nullptr));
    if (r && SUCCEEDED(r->GetSurfaceLevel(0, &o))) {
        T(dev->SetTexture(0, nullptr));
        T(dev->SetRenderTarget(0, o));
        T(dev->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff808000, 1, 0));
        T(dev->SetRenderTarget(0, back));
        T(dev->SetTexture(0, r));
        quad(96, 64, 126, 94, ~0u);
    }
    T(dev->SetTexture(0, nullptr));
    drop(o);
    drop(back);
    drop(r);
    for (int i = 0; i < 8; i++) {
        drop(t[i]);
        drop(s[i]);
    }
}

// The six faces next to each other, and under them their second level.
static void show_cube(IDirect3DCubeTexture9 *t, float left, float top, int levels)
{
    struct { float x, y, z, w, u, v, r; } q[4];
    T(dev->SetTexture(0, t));
    T(dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1));
    T(dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1 | D3DFVF_TEXCOORDSIZE3(0)));
    for (int i = 0; i < 12; i++) {
        if (i % 2 >= levels)
            continue;
        const float n = i & 1 ? 6.f : 14.f, x = left + (i / 2) * 15.f - .5f, y = top + (i & 1 ? 16.f : 0.f) - .5f, g = i / 2 & 1 ? -1.f : 1.f;
        for (int k = 0; k < 4; k++) {
            const float e = k & 1 ? .8f : -.8f, h = k & 2 ? .8f : -.8f;
            q[k] = {x + (k & 1) * n, y + (k >> 1) * n, .5f, 1, i < 4 ? g : e, i < 4 ? e : i < 8 ? g : h, i < 8 ? h : g};
        }
        T(dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof q[0]));
    }
    T(dev->SetTexture(0, nullptr));
}

// Parts of a texture that change, and one staging texture for many: how a
// program that loads as it goes brings its textures up to date.
static void t_streaming()
{
    clear();
    IDirect3DTexture9 *s = nullptr, *a = nullptr, *b = nullptr, *m = nullptr, *little = nullptr;
    T(dev->CreateTexture(32, 32, 0, 0, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &s, nullptr));
    T(dev->CreateTexture(32, 32, 0, 0, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &a, nullptr));
    T(dev->CreateTexture(32, 32, 0, 0, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &b, nullptr));
    T(dev->CreateTexture(16, 16, 0, 0, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &little, nullptr));
    if (!s || !a || !b || !little)
        return;
    T(dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_POINT));
    for (UINT l = 0; l < s->GetLevelCount(); l++)
        paint(s, 0, l);
    T(dev->UpdateTexture(s, a));
    for (UINT l = 0; l < s->GetLevelCount(); l++)
        paint(s, 1, l);
    T(dev->UpdateTexture(s, b));
    // The smaller one takes the levels it has.
    for (UINT l = 0; l < s->GetLevelCount(); l++)
        paint(s, 2, l);
    T(dev->UpdateTexture(s, little));
    IDirect3DTexture9 *all[3] = {a, b, little};
    for (int i = 0; i < 3; i++) {
        T(dev->SetTexture(0, all[i]));
        quad(i * 34.f, 0, i * 34.f + 32, 32, ~0u);
        quad(i * 34.f, 34, i * 34.f + 16, 50, ~0u);
        quad(i * 34.f + 18, 34, i * 34.f + 26, 42, ~0u);
    }
    // A quarter of every level, by the managed pool where there is one.
    T(dev->CreateTexture(32, 32, 3, 0, D3DFMT_X8R8G8B8, g_ex ? D3DPOOL_SYSTEMMEM : D3DPOOL_MANAGED, &m, nullptr));
    if (m) {
        IDirect3DTexture9 *v = nullptr;
        if (g_ex)
            T(dev->CreateTexture(32, 32, 3, 0, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &v, nullptr));
        for (int pass = 0; pass < 2; pass++) {
            for (UINT l = 0; l < 3; l++) {
                const LONG n = 32 >> l;
                const RECT part = {n / 2, 0, n, n / 2};
                paint(m, 3 + pass, l, pass ? &part : nullptr);
            }
            if (v)
                T(dev->UpdateTexture(m, v));
            T(dev->SetTexture(0, v ? v : m));
            const float x = pass * 64.f;
            quad(x, 54, x + 32, 86, ~0u);
            quad(x + 34, 54, x + 50, 70, ~0u);
            quad(x + 34, 72, x + 42, 80, ~0u);
        }
        drop(v);
    }
    // Blocks of a compressed texture, one at a time into a larger one.
    IDirect3DTexture9 *from = nullptr, *atlas = nullptr;
    IDirect3DSurface9 *sf = nullptr, *sa = nullptr;
    T(dev->CreateTexture(16, 16, 1, 0, D3DFMT_DXT1, D3DPOOL_SYSTEMMEM, &from, nullptr));
    T(dev->CreateTexture(32, 32, 1, 0, D3DFMT_DXT1, D3DPOOL_DEFAULT, &atlas, nullptr));
    D3DLOCKED_RECT r = {};
    if (from && atlas && SUCCEEDED(from->GetSurfaceLevel(0, &sf)) && SUCCEEDED(atlas->GetSurfaceLevel(0, &sa)) &&
        SUCCEEDED(sf->LockRect(&r, nullptr, 0))) {
        for (int i = 0; i < 16; i++) {
            const WORD block[4] = {(WORD)(0x1f << i % 11 | i * 0x800), (WORD)(i * 0x7ff), 0xe4e4, 0x1b1b};
            memcpy((BYTE *)r.pBits + (i / 4) * r.Pitch + (i % 4) * 8, block, 8);
        }
        T(sf->UnlockRect());
        for (int i = 0; i < 4; i++) {
            const RECT part = {(i & 1) * 8, (i >> 1) * 8, (i & 1) * 8 + 8, (i >> 1) * 8 + 8};
            for (int k = 0; k < 4; k++) {
                const POINT at = {((3 - i) & 1) * 8 + (k & 1) * 16, (i >> 1) * 8 + (k >> 1) * 16};
                T(dev->UpdateSurface(sf, &part, sa, &at));
            }
        }
        T(dev->SetTexture(0, atlas));
        quad(0, 90, 32, 122, ~0u);
    } else {
        T(E_FAIL);
    }
    // Every face and level of a cube.
    IDirect3DCubeTexture9 *cs = nullptr, *cd = nullptr;
    T(dev->CreateCubeTexture(16, 2, 0, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &cs, nullptr));
    T(dev->CreateCubeTexture(16, 2, 0, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &cd, nullptr));
    if (cs && cd) {
        for (int f = 0; f < 12; f++) {
            D3DLOCKED_RECT c = {};
            T(cs->LockRect((D3DCUBEMAP_FACES)(f / 2), f & 1, &c, nullptr, 0));
            for (int y = 0; c.pBits && y < (16 >> (f & 1)); y++)
                for (int x = 0; x < (16 >> (f & 1)); x++)
                    ((DWORD *)((BYTE *)c.pBits + y * c.Pitch))[x] = tint(f / 2, f & 1);
            T(cs->UnlockRect((D3DCUBEMAP_FACES)(f / 2), f & 1));
        }
        T(dev->UpdateTexture(cs, cd));
        show_cube(cd, 36, 90, 2);
        T(dev->SetTexture(0, nullptr));
    }
    drop(cs);
    drop(cd);
    drop(sf);
    drop(sa);
    drop(from);
    drop(atlas);
    drop(s);
    drop(a);
    drop(b);
    drop(m);
    drop(little);
}

// Every kind of vertex element. Those that are integers and not normalized
// are numbers to a shader: the ground in Unigine Valley is SHORT4, all of it
// with negative numbers, and was missing on the Mali until 2026-12-28.
static void t_vertex_types()
{
    clear();
    static const struct { BYTE type; float mul, add; } k[10] = {
        {D3DDECLTYPE_SHORT4, 1 / 60000.f, .5f}, {D3DDECLTYPE_SHORT2, 1 / 60000.f, .5f}, {D3DDECLTYPE_UBYTE4, 1 / 255.f, 0},
        {D3DDECLTYPE_UBYTE4N, 1, 0}, {D3DDECLTYPE_D3DCOLOR, 1, 0}, {D3DDECLTYPE_SHORT4N, .5f, .5f}, {D3DDECLTYPE_SHORT2N, .5f, .5f},
        {D3DDECLTYPE_USHORT4N, 1, 0}, {D3DDECLTYPE_USHORT2N, 1, 0}, {D3DDECLTYPE_FLOAT16_4, .25f, .5f}};
    static const WORD half[4] = {0xc000, 0x4000, 0x3c00, 0xb800};       // -2, 2, 1, -.5
    IDirect3DVertexShader9 *vs = vertex_shader(compile(kHlsl, "vstypes", "vs_3_0"));
    IDirect3DPixelShader9 *ps = pixel_shader(compile(kHlsl, "pscolor", "ps_3_0"));
    T(dev->SetVertexShader(vs));
    T(dev->SetPixelShader(ps));
    for (int i = 0; i < 10; i++) {
        const D3DVERTEXELEMENT9 e[] = {{0, 0, D3DDECLTYPE_SHORT4, 0, D3DDECLUSAGE_POSITION, 0},
                                       {0, 8, k[i].type, 0, D3DDECLUSAGE_TEXCOORD, 0}, D3DDECL_END()};
        IDirect3DVertexDeclaration9 *d = nullptr;
        struct { SHORT p[4]; WORD c[4]; } v[4] = {};
        for (int n = 0; n < 4; n++) {
            v[n].p[0] = (SHORT)(-32768 + (i % 5) * 200 + (n & 1) * 180);
            v[n].p[1] = (SHORT)(-1000 - (i / 5) * 500 - (n >> 1) * 450);
            v[n].p[2] = -7;
            v[n].p[3] = 1;
            if (k[i].type == D3DDECLTYPE_FLOAT16_4)
                for (int m = 0; m < 4; m++)
                    v[n].c[m] = half[(m + n) & 3];
            else if (k[i].type == D3DDECLTYPE_UBYTE4 || k[i].type == D3DDECLTYPE_UBYTE4N || k[i].type == D3DDECLTYPE_D3DCOLOR)
                for (int m = 0; m < 4; m++)
                    ((BYTE *)v[n].c)[m] = (BYTE)(20 + 70 * ((m + n) & 3));
            else
                for (int m = 0; m < 4; m++)
                    v[n].c[m] = (WORD)(SHORT)(-28000 + 18000 * ((m + n) & 3));
        }
        const float at[4] = {2 / 1000.f, 2 / 1000.f, 32768 * 2 / 1000.f - .997f, 2000 * 2 / 1000.f - .997f};
        const float a[4] = {k[i].mul, k[i].mul, k[i].mul, k[i].mul}, b[4] = {k[i].add, k[i].add, k[i].add, k[i].add};
        T(dev->CreateVertexDeclaration(e, &d));
        T(dev->SetVertexDeclaration(d));
        T(dev->SetVertexShaderConstantF(4, at, 1));
        T(dev->SetVertexShaderConstantF(5, a, 1));
        T(dev->SetVertexShaderConstantF(6, b, 1));
        T(dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, v, sizeof v[0]));
        T(dev->SetFVF(FVF_VT));
        drop(d);
    }
    T(dev->SetVertexShader(nullptr));
    T(dev->SetPixelShader(nullptr));
    drop(vs);
    drop(ps);
}

// The faces of a cube locked one after the other, as a program does that works
// its surroundings' light out itself: the rocks in Unigine Valley are lit by
// such a cube, and were black.
static void t_locked_cube()
{
    clear();
    static const DWORD how[3] = {0, D3DLOCK_DISCARD, D3DLOCK_NO_DIRTY_UPDATE};
    for (int n = 0; n < 3; n++) {
        IDirect3DCubeTexture9 *t = nullptr;
        T(dev->CreateCubeTexture(16, 1, D3DUSAGE_DYNAMIC, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &t, nullptr));
        if (!t)
            return;
        for (int f = 0; f < 6; f++) {
            D3DLOCKED_RECT r = {};
            T(t->LockRect((D3DCUBEMAP_FACES)f, 0, &r, nullptr, f && n == 1 ? 0 : how[n]));   // the runtime has DISCARD for the first only
            for (int y = 0; r.pBits && y < 16; y++)
                for (int x = 0; x < 16; x++)
                    ((DWORD *)((BYTE *)r.pBits + y * r.Pitch))[x] = tint(f + n) - (x * 4 + y * 0x400);
            T(t->UnlockRect((D3DCUBEMAP_FACES)f, 0));
        }
        show_cube(t, 2, 2 + n * 18.f, 1);
        // A part of one, read before it is written: the rest stays.
        const RECT part = {4, 4, 12, 10};
        D3DLOCKED_RECT r = {};
        T(t->LockRect((D3DCUBEMAP_FACES)(3 + n % 2), 0, &r, &part, 0));
        for (int y = 0; r.pBits && y < 6; y++)
            for (int x = 0; x < 8; x++)
                ((DWORD *)((BYTE *)r.pBits + y * r.Pitch))[x] ^= 0xffffff;
        T(t->UnlockRect((D3DCUBEMAP_FACES)(3 + n % 2), 0));
        show_cube(t, 2, 58 + n * 18.f, 1);
        drop(t);
    }
    // One that was drawn into, a face at a time, and one face read back.
    IDirect3DCubeTexture9 *t = nullptr;
    IDirect3DSurface9 *back = nullptr, *s = nullptr, *m = nullptr;
    T(dev->GetRenderTarget(0, &back));
    T(dev->CreateCubeTexture(16, 1, D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &t, nullptr));
    T(dev->CreateOffscreenPlainSurface(16, 16, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &m, nullptr));
    for (int f = 0; t && m && f < 6; f++) {
        T(t->GetCubeMapSurface((D3DCUBEMAP_FACES)f, 0, &s));
        T(dev->SetRenderTarget(0, s));
        T(dev->Clear(0, nullptr, D3DCLEAR_TARGET, tint(f + 1), 1, 0));
        if (f == 4)
            T(dev->GetRenderTargetData(s, m));
        drop(s);
    }
    T(dev->SetRenderTarget(0, back));
    if (t && m) {
        show_cube(t, 2, 112, 1);
        const POINT at = {100, 100};
        T(dev->UpdateSurface(m, nullptr, back, &at));
    }
    drop(m);
    drop(t);
    drop(back);
}

static void t_volume()
{
    clear();
    T(dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_POINT));
    T(dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1));
    for (int n = 0; n < 3; n++) {
        const D3DFORMAT f = n == 1 ? D3DFMT_L8 : D3DFMT_A8R8G8B8;
        IDirect3DVolumeTexture9 *s = nullptr, *t = nullptr;
        if (n < 2)      // through system memory, every level
            T(dev->CreateVolumeTexture(16, 16, 8, 0, 0, f, D3DPOOL_SYSTEMMEM, &s, nullptr));
        T(dev->CreateVolumeTexture(16, 16, 8, n < 2 ? 0 : 1, n < 2 ? 0 : D3DUSAGE_DYNAMIC, f, D3DPOOL_DEFAULT, &t, nullptr));
        IDirect3DVolumeTexture9 *w = n < 2 ? s : t;
        if (!w || !t)
            return;
        for (UINT l = 0; l < w->GetLevelCount(); l++) {
            D3DLOCKED_BOX b = {};
            const UINT size = 16 >> l ? 16 >> l : 1, deep = 8 >> l ? 8 >> l : 1;
            T(w->LockBox(l, &b, nullptr, n < 2 ? 0 : D3DLOCK_DISCARD));
            for (UINT z = 0; b.pBits && z < deep; z++)
                for (UINT y = 0; y < size; y++)
                    for (UINT x = 0; x < size; x++) {
                        BYTE *p = (BYTE *)b.pBits + z * b.SlicePitch + y * b.RowPitch;
                        if (n == 1)
                            p[x] = (BYTE)(z * 28 + (x * 2 < size ? 20 : 0) + l * 8);
                        else
                            ((DWORD *)p)[x] = tint(z + n, l) - (y * 2 < size ? 0x202020 : 0);
                    }
            T(w->UnlockBox(l));
        }
        if (n < 2) {
            T(dev->UpdateTexture(s, t));
        } else {
            // A box inside it.
            const D3DBOX in = {4, 4, 12, 12, 2, 5};
            D3DLOCKED_BOX b = {};
            T(t->LockBox(0, &b, &in, 0));
            for (int z = 0; b.pBits && z < 3; z++)
                for (int y = 0; y < 8; y++)
                    for (int x = 0; x < 8; x++)
                        ((DWORD *)((BYTE *)b.pBits + z * b.SlicePitch + y * b.RowPitch))[x] = 0xff000000 | z * 0x500000 | 0x80;
            T(t->UnlockBox(0));
        }
        T(dev->SetTexture(0, t));
        T(dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1 | D3DFVF_TEXCOORDSIZE3(0)));
        for (int i = 0; i < 12; i++) {
            const int l = i < 8 ? 0 : 1;
            const float x = l ? (i - 8) * 10.f : i * 16.f, y = n * 42.f + l * 20, size = l ? 8.f : 16.f, d = l ? (i - 8 + .5f) / 4 : (i + .5f) / 8;
            struct { float x, y, z, w, u, v, r; } q[4];
            for (int k = 0; k < 4; k++)
                q[k] = {x + (k & 1) * size - .5f, y + (k >> 1) * size - .5f, .5f, 1, (float)(k & 1), (float)(k >> 1), d};
            if (!l || t->GetLevelCount() > 1)
                T(dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof q[0]));
        }
        T(dev->SetTexture(0, nullptr));
        drop(s);
        drop(t);
    }
}

// What lies outside of a texture, and an anisotropic filter.
static void t_samplers()
{
    clear();
    IDirect3DTexture9 *t = checker(D3DFMT_A8R8G8B8, 32, 1), *a = checker(D3DFMT_L8, 32, 1);
    T(dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1));
    static const DWORD mode[4] = {D3DTADDRESS_BORDER, D3DTADDRESS_MIRROR, D3DTADDRESS_CLAMP, D3DTADDRESS_BORDER};
    for (int i = 0; i < 8; i++) {
        T(dev->SetTexture(0, i < 4 ? t : a));
        T(dev->SetSamplerState(0, D3DSAMP_ADDRESSU, mode[i & 3]));
        T(dev->SetSamplerState(0, D3DSAMP_ADDRESSV, mode[(i & 3) == 3 ? 1 : i & 3]));
        T(dev->SetSamplerState(0, D3DSAMP_BORDERCOLOR, i == 3 ? 0xffffffff : i < 4 ? 0xff40c080 : 0xff808080));
        const float x = (i & 3) * 32.f - .5f, y = (i >> 2) * 40.f - .5f;
        const VTT q[4] = {{x, y, .5f, 1, ~0u, -.97f, -.97f}, {x + 30, y, .5f, 1, ~0u, 1.97f, -.97f},
                          {x, y + 38, .5f, 1, ~0u, -.97f, 1.97f}, {x + 30, y + 38, .5f, 1, ~0u, 1.97f, 1.97f}};
        T(dev->SetFVF(FVF_VTT));
        T(dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof q[0]));
    }
    T(dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP));
    T(dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP));
    T(dev->SetSamplerState(0, D3DSAMP_BORDERCOLOR, 0));
    T(dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_ANISOTROPIC));
    T(dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR));
    T(dev->SetSamplerState(0, D3DSAMP_MAXANISOTROPY, 2));
    T(dev->SetTexture(0, t));
    quad(0, 84, 128, 116, ~0u);      // weights without a remainder
    T(dev->SetSamplerState(0, D3DSAMP_MAXANISOTROPY, 1));
    T(dev->SetTexture(0, nullptr));
    drop(t);
    drop(a);
}

// render-texture: WARP for ARM64 and for x64 differ by 1 % here themselves (a
// sample between two texels, 2026-12-28).
struct Case { const char *name; void (*draw)(); double bad; };    // bad: % of pixels that may differ
static const Case kCases[] = {
    {"clear", t_clear, 0}, {"ff-triangle", t_ff_triangle, .2}, {"ff-flat", t_ff_flat, .2},
    {"ff-light", t_ff_light, 1}, {"ff-texture", t_ff_texture, 1}, {"ff-perspective", t_ff_perspective, 2},
    {"mipmap", t_mipmap, .5}, {"ff-stages", t_ff_stages, 1}, {"formats", t_formats, .5}, {"dxt", t_dxt, 1},
    {"shader11", t_shader11, 1}, {"shader20", t_shader20, 1}, {"shader30", t_shader30, 2}, {"face", t_face, .5},
    {"alphatest", t_alphatest, .5}, {"blend", t_blend, .2}, {"depth", t_depth, .5}, {"stencil", t_stencil, .2},
    {"fog", t_fog, 1}, {"points", t_points, 1}, {"lines", t_lines, .5}, {"clipplane", t_clipplane, 1},
    {"cull-scissor", t_cull_scissor, .2}, {"buffers", t_buffers, .5}, {"instancing", t_instancing, .5},
    {"render-texture", t_render_texture, 1.5}, {"mrt", t_mrt, 1}, {"mrt-mask", t_mrt_mask, 1}, {"cube", t_cube, 2},
    {"vertex-texture", t_vertex_texture, 1}, {"copies", t_copies, 1}, {"srgb", t_srgb, .5},
    {"autogen", t_autogen, 1}, {"alike-buffers", t_alike_buffers, .2}, {"alike-textures", t_alike_textures, .5},
    {"streaming", t_streaming, 1}, {"vertex-types", t_vertex_types, .5},
    {"locked-cube", t_locked_cube, .5}, {"volume", t_volume, .5}, {"samplers", t_samplers, 1},
};

// ---- the machinery -----------------------------------------------------

static bool wanted(const char *name)
{
    // What a check draws belongs to it.
    const bool check = g_only && ((!strcmp(g_only, "reset") && !strncmp(name, "reset-", 6)) ||
                                  (!strcmp(g_only, "present") && !strcmp(name, "on-screen")) ||
                                  (!strcmp(g_only, "fullscreen") && !strcmp(name, "after-fullscreen")));
    if (g_only && strcmp(g_only, name) && !check)
        return false;
    for (const char *s = g_skip; s && *s;) {
        size_t n = strcspn(s, ",");
        if (n == strlen(name) && !strncmp(s, name, n))
            return false;
        s += n + (s[n] == ',');
    }
    return true;
}

static void say(const char *name, bool ok, const char *more)
{
    printf("%s %s%s%s\n", ok ? "PASS" : "FAIL", name, *more ? ": " : "", more);
    fflush(stdout);
    ok ? g_passed++ : g_failed++;
}

static void begin()
{
    g_hr = S_OK;
    g_what = "";
    for (int i = 0; i < 8; i++) {
        T(dev->SetTexture(i, nullptr));
        T(dev->SetTextureStageState(i, D3DTSS_COLOROP, i ? D3DTOP_DISABLE : D3DTOP_MODULATE));
        T(dev->SetTextureStageState(i, D3DTSS_COLORARG1, D3DTA_TEXTURE));
        T(dev->SetTextureStageState(i, D3DTSS_COLORARG2, D3DTA_CURRENT));
        T(dev->SetTextureStageState(i, D3DTSS_ALPHAOP, i ? D3DTOP_DISABLE : D3DTOP_SELECTARG1));
        T(dev->SetTextureStageState(i, D3DTSS_ALPHAARG1, D3DTA_TEXTURE));
        T(dev->SetTextureStageState(i, D3DTSS_TEXCOORDINDEX, i));
        T(dev->SetSamplerState(i, D3DSAMP_MINFILTER, D3DTEXF_POINT));
        T(dev->SetSamplerState(i, D3DSAMP_MAGFILTER, D3DTEXF_POINT));
        T(dev->SetSamplerState(i, D3DSAMP_MIPFILTER, D3DTEXF_NONE));
        T(dev->SetSamplerState(i, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP));
        T(dev->SetSamplerState(i, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP));
        T(dev->SetSamplerState(i, D3DSAMP_MAXMIPLEVEL, 0));
        T(dev->SetSamplerState(i, D3DSAMP_SRGBTEXTURE, FALSE));
    }
    const float one = 1;
    static const DWORD states[][2] = {{D3DRS_LIGHTING, FALSE}, {D3DRS_SPECULARENABLE, FALSE}, {D3DRS_CULLMODE, D3DCULL_NONE},
        {D3DRS_ZENABLE, D3DZB_FALSE}, {D3DRS_ZWRITEENABLE, TRUE}, {D3DRS_ZFUNC, D3DCMP_LESSEQUAL}, {D3DRS_ALPHATESTENABLE, FALSE},
        {D3DRS_ALPHABLENDENABLE, FALSE}, {D3DRS_BLENDOP, D3DBLENDOP_ADD}, {D3DRS_COLORWRITEENABLE, 0xf}, {D3DRS_STENCILENABLE, FALSE},
        {D3DRS_FOGENABLE, FALSE}, {D3DRS_FOGTABLEMODE, D3DFOG_NONE}, {D3DRS_FOGVERTEXMODE, D3DFOG_NONE}, {D3DRS_POINTSPRITEENABLE, FALSE},
        {D3DRS_CLIPPLANEENABLE, 0}, {D3DRS_SCISSORTESTENABLE, FALSE}, {D3DRS_SHADEMODE, D3DSHADE_GOURAUD}, {D3DRS_SRGBWRITEENABLE, FALSE},
        {D3DRS_AMBIENT, 0}, {D3DRS_NORMALIZENORMALS, FALSE}};
    for (auto &s : states)
        T(dev->SetRenderState((D3DRENDERSTATETYPE)s[0], s[1]));
    T(dev->SetRenderState(D3DRS_POINTSIZE, *(const DWORD *)&one));
    T(dev->SetTransform(D3DTS_WORLD, &kIdentity));
    T(dev->SetTransform(D3DTS_VIEW, &kIdentity));
    T(dev->SetTransform(D3DTS_PROJECTION, &kIdentity));
    T(dev->SetVertexShader(nullptr));
    T(dev->SetPixelShader(nullptr));
    const D3DVIEWPORT9 v = {0, 0, g_w, g_h, 0, 1};
    T(dev->SetViewport(&v));
}

static bool grab(Pixels &out, UINT &w, UINT &h)
{
    IDirect3DSurface9 *rt = nullptr, *sys = nullptr;
    D3DSURFACE_DESC d = {};
    D3DLOCKED_RECT r = {};
    T(dev->GetRenderTarget(0, &rt));
    if (!rt)
        return false;
    T(rt->GetDesc(&d));
    T(dev->CreateOffscreenPlainSurface(d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &sys, nullptr));
    if (sys) {
        T(dev->GetRenderTargetData(rt, sys));
        T(sys->LockRect(&r, nullptr, D3DLOCK_READONLY));
    }
    w = d.Width, h = d.Height;
    out.assign((size_t)w * h, 0);
    for (UINT y = 0; r.pBits && y < h; y++)
        memcpy(&out[(size_t)y * w], (BYTE *)r.pBits + y * r.Pitch, w * 4);
    if (r.pBits)
        T(sys->UnlockRect());
    drop(rt);
    drop(sys);
    return r.pBits != nullptr;
}

static void bmp(const char *name, const Pixels &a, const Pixels &b, UINT w, UINT h)
{
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%s.bmp", name);
    FILE *f = fopen(path, "wb");
    if (!f)
        return;
    BITMAPFILEHEADER fh = {};
    BITMAPINFOHEADER ih = {};
    ih.biSize = sizeof ih, ih.biWidth = w * 2, ih.biHeight = -(LONG)h, ih.biPlanes = 1, ih.biBitCount = 32;
    fh.bfType = 0x4d42, fh.bfOffBits = sizeof fh + sizeof ih, fh.bfSize = fh.bfOffBits + w * h * 8;
    fwrite(&fh, sizeof fh, 1, f);
    fwrite(&ih, sizeof ih, 1, f);
    for (UINT y = 0; y < h; y++) {
        fwrite(&a[(size_t)y * w], 4, w, f);
        fwrite(&b[(size_t)y * w], 4, w, f);
    }
    fclose(f);
}

// Ours against the reference: a pixel is wrong when a colour is off by more
// than 4 of 255 (rounding differs between renderers).
static void judge(const char *name, double allowed)
{
    Pixels p, q;
    UINT w = 0, h = 0, size[2] = {};
    char path[MAX_PATH], text[256];

    grab(p, w, h);
    if (FAILED(g_hr)) {
        snprintf(text, sizeof text, "0x%08lx from %.120s", (unsigned long)g_hr, g_what);
        say(name, false, text);
        return;
    }
    if (g_out) {
        snprintf(path, sizeof path, "%s\\%s.raw", g_out, name);
        FILE *f = fopen(path, "wb");
        if (f) {
            size[0] = w, size[1] = h;
            fwrite(size, 4, 2, f);
            fwrite(p.data(), 4, p.size(), f);
            fclose(f);
        }
    }
    if (g_ref) {
        snprintf(path, sizeof path, "%s\\%s.raw", g_ref, name);
        FILE *f = fopen(path, "rb");
        if (f && fread(size, 4, 2, f) == 2 && size[0] == w && size[1] == h) {
            q.resize(p.size());
            if (fread(q.data(), 4, q.size(), f) != q.size())
                q.clear();
        }
        if (f)
            fclose(f);
        if (q.empty()) {
            say(name, false, "no reference picture");
            return;
        }
        size_t wrong = 0;
        int most = 0;
        for (size_t i = 0; i < p.size(); i++) {
            int worst = 0;
            for (int s = 0; s < 24; s += 8) {
                int d = abs((int)(p[i] >> s & 255) - (int)(q[i] >> s & 255));
                worst = d > worst ? d : worst;
            }
            wrong += worst > 4;
            most = worst > most ? worst : most;
        }
        double percent = 100.0 * wrong / p.size();
        bool ok = percent <= allowed;
        snprintf(text, sizeof text, "%.2f %% of the pixels differ (%.1f allowed), the most by %d%s", percent, allowed,
                 most, ok || !g_nocheck ? "" : ", not judged");
        if (!ok)
            bmp(name, p, q, w, h);
        say(name, ok || g_nocheck, text);
        return;
    }
    // Without a reference: something other than one colour was drawn.
    bool same = true;
    for (DWORD c : p)
        same = same && (c & 0xffffff) == (p[0] & 0xffffff);
    say(name, !same || g_nocheck, same ? "one colour everywhere" : "drawn, not compared");
}

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcA(h, m, w, l); }

static void pump()
{
    MSG m;
    while (PeekMessageA(&m, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
}

static HRESULT make_device()
{
    memset(&g_pp, 0, sizeof g_pp);
    g_pp.BackBufferWidth = g_w;
    g_pp.BackBufferHeight = g_h;
    g_pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    g_pp.BackBufferCount = 1;
    g_pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    g_pp.hDeviceWindow = g_window;
    g_pp.Windowed = TRUE;
    g_pp.EnableAutoDepthStencil = TRUE;
    g_pp.AutoDepthStencilFormat = D3DFMT_D24S8;
    g_pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    const DWORD flags = D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE;
    if (g_ex)
        return ((IDirect3D9Ex *)d3d)->CreateDeviceEx(0, D3DDEVTYPE_HAL, g_window, flags, &g_pp, nullptr, (IDirect3DDevice9Ex **)&dev);
    return d3d->CreateDevice(0, D3DDEVTYPE_HAL, g_window, flags, &g_pp, &dev);
}

static HRESULT reset(UINT w, UINT h)
{
    g_pp.BackBufferWidth = g_w = w;
    g_pp.BackBufferHeight = g_h = h;
    RECT r = {0, 0, (LONG)w, (LONG)h};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    SetWindowPos(g_window, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    pump();
    return dev->Reset(&g_pp);
}

static void check_caps()
{
    char t[256];
    HRESULT hr = d3d->GetDeviceCaps(0, D3DDEVTYPE_HAL, &g_caps);
    bool ok = SUCCEEDED(hr) && (g_caps.DevCaps & D3DDEVCAPS_HWTRANSFORMANDLIGHT) &&
              g_caps.VertexShaderVersion >= D3DVS_VERSION(3, 0) && g_caps.PixelShaderVersion >= D3DPS_VERSION(3, 0) &&
              g_caps.MaxTextureWidth >= 4096 && g_caps.NumSimultaneousRTs >= 4;
    snprintf(t, sizeof t, "0x%08lx, vertex shaders %lu.%lu, pixel shaders %lu.%lu, textures to %lu, %lu render targets, DevCaps 0x%08lx",
             (unsigned long)hr, g_caps.VertexShaderVersion >> 8 & 255, g_caps.VertexShaderVersion & 255,
             g_caps.PixelShaderVersion >> 8 & 255, g_caps.PixelShaderVersion & 255, g_caps.MaxTextureWidth,
             g_caps.NumSimultaneousRTs, g_caps.DevCaps);
    say("caps", ok, t);
}

static void check_queries()
{
    stage("queries");
    IDirect3DQuery9 *q = nullptr, *e = nullptr;
    DWORD n = 0;
    BOOL done = FALSE;
    char t[128];
    begin();
    clear();
    T(dev->CreateQuery(D3DQUERYTYPE_OCCLUSION, &q));
    T(dev->CreateQuery(D3DQUERYTYPE_EVENT, &e));
    T(dev->BeginScene());
    if (q)
        T(q->Issue(D3DISSUE_BEGIN));
    quad(10, 10, 50, 30, ~0u);
    if (q)
        T(q->Issue(D3DISSUE_END));
    T(dev->EndScene());
    if (e)
        T(e->Issue(D3DISSUE_END));
    ULONGLONG end = GetTickCount64() + 10000;
    HRESULT hq = S_FALSE, he = S_FALSE;
    while (q && e && (hq == S_FALSE || he == S_FALSE) && GetTickCount64() < end) {
        if (hq == S_FALSE)
            hq = q->GetData(&n, sizeof n, D3DGETDATA_FLUSH);
        if (he == S_FALSE)
            he = e->GetData(&done, sizeof done, D3DGETDATA_FLUSH);
        Sleep(0);
    }
    snprintf(t, sizeof t, "0x%08lx %.60s, occlusion 0x%08lx %lu pixels of 800, event 0x%08lx %d", (unsigned long)g_hr,
             g_what, (unsigned long)hq, n, (unsigned long)he, done);
    say("queries", SUCCEEDED(g_hr) && hq == S_OK && he == S_OK && done && (n == 800 || g_nocheck), t);
    drop(q);
    drop(e);
}

static void run_case(const Case &c, const char *as = nullptr)
{
    const char *name = as ? as : c.name;
    if (!wanted(name)) {
        printf("SKIP %s\n", name);
        g_skipped++;
        return;
    }
    stage(name);
    begin();
    T(dev->BeginScene());
    c.draw();
    T(dev->EndScene());
    judge(name, c.bad);
    dev->Present(nullptr, nullptr, nullptr, nullptr);
    pump();
}

// Reset is also what a program does after a lost device. A real loss needs
// a driver that is restarted: show=, and MALIKM_FAKE_LOST in CI.
static void check_reset()
{
    stage("reset");
    static const UINT sizes[][2] = {{200, 150}, {64, 64}, {128, 128}};
    char name[64], t[128];
    for (auto &s : sizes) {
        // A default pool resource left alive has to make it fail.
        IDirect3DTexture9 *hold = nullptr;
        if (!g_ex && s[0] == 200) {
            dev->CreateTexture(16, 16, 1, D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &hold, nullptr);
            HRESULT hr = reset(s[0], s[1]);
            HRESULT now = dev->TestCooperativeLevel();
            drop(hold);
            snprintf(t, sizeof t, "Reset 0x%08lx, TestCooperativeLevel 0x%08lx", (unsigned long)hr, (unsigned long)now);
            say("reset-refused", hr == D3DERR_INVALIDCALL && now == D3DERR_DEVICENOTRESET, t);
        }
        HRESULT hr = reset(s[0], s[1]);
        snprintf(name, sizeof name, "reset-%ux%u", s[0], s[1]);
        if (FAILED(hr)) {
            snprintf(t, sizeof t, "Reset 0x%08lx", (unsigned long)hr);
            say(name, false, t);
            return;
        }
        run_case(kCases[1], name);
    }
}

static void check_present()
{
    stage("present");
    HRESULT hr = S_OK;
    char t[64];
    begin();
    for (int i = 0; i < 20 && SUCCEEDED(hr); i++) {
        dev->BeginScene();
        t_ff_triangle();
        dev->EndScene();
        hr = dev->Present(nullptr, nullptr, nullptr, nullptr);
        pump();
    }
    snprintf(t, sizeof t, "0x%08lx after 20 frames", (unsigned long)hr);
    say("present", SUCCEEDED(hr) && SUCCEEDED(g_hr), t);
    // Is it on the screen? Not where nothing can show it: softpipe without a
    // kernel driver, or a GPU that is played.
    if (FAILED(hr) || sim::on || !wanted("on-screen") || (g_umd[0] && !g_mali))
        return;
    Pixels want, got((size_t)g_w * g_h);
    UINT w = 0, h = 0;
    SetWindowPos(g_window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    dev->BeginScene();
    t_ff_triangle();
    dev->EndScene();
    grab(want, w, h);
    dev->Present(nullptr, nullptr, nullptr, nullptr);
    for (int i = 0; i < 20; i++) {
        pump();
        Sleep(20);
    }
    POINT at = {0, 0};
    ClientToScreen(g_window, &at);
    HDC screen = GetDC(nullptr), mem = CreateCompatibleDC(screen);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w, bi.bmiHeader.biHeight = -(LONG)h, bi.bmiHeader.biPlanes = 1, bi.bmiHeader.biBitCount = 32;
    void *bits = nullptr;
    HBITMAP dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(mem, dib);
    BOOL ok = BitBlt(mem, 0, 0, w, h, screen, at.x, at.y, SRCCOPY);
    GdiFlush();
    size_t same = 0;
    if (bits && ok) {
        memcpy(got.data(), bits, (size_t)w * h * 4);
        for (size_t i = 0; i < want.size(); i++) {
            int worst = 0;
            for (int s = 0; s < 24; s += 8)
                worst = max(worst, abs((int)(want[i] >> s & 255) - (int)(got[i] >> s & 255)));
            same += worst <= 8;
        }
        bmp("on-screen", got, want, w, h);
    }
    SelectObject(mem, old);
    DeleteObject(dib);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    SetWindowPos(g_window, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    snprintf(t, sizeof t, "%.0f %% of the window is what was drawn", want.empty() ? 0 : 100.0 * same / want.size());
    say("on-screen", want.size() && same >= want.size() * 95 / 100, t);
}

// A full screen swap chain of the desktop's size, and back to the window.
static void check_fullscreen()
{
    stage("fullscreen");
    D3DDISPLAYMODE m = {};
    const D3DPRESENT_PARAMETERS windowed = g_pp;
    const UINT w = g_w, h = g_h;
    HRESULT hr = d3d->GetAdapterDisplayMode(0, &m), draw = S_OK, back = S_OK;
    char t[256];
    unsigned frames = 0;

    g_hr = S_OK;

    g_pp.Windowed = FALSE;
    g_pp.BackBufferWidth = g_w = m.Width;
    g_pp.BackBufferHeight = g_h = m.Height;
    g_pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    g_pp.BackBufferCount = 2;
    g_pp.SwapEffect = D3DSWAPEFFECT_FLIP;
    if (g_ex) {
        g_pp.FullScreen_RefreshRateInHz = m.RefreshRate;
        D3DDISPLAYMODEEX x = {sizeof x, m.Width, m.Height, m.RefreshRate, m.Format, D3DSCANLINEORDERING_PROGRESSIVE};
        hr = ((IDirect3DDevice9Ex *)dev)->ResetEx(&g_pp, &x);
    } else {
        hr = dev->Reset(&g_pp);
    }
    if (SUCCEEDED(hr)) {
        begin();
        for (int i = 0; i < 12 && SUCCEEDED(draw); i++, frames++) {
            dev->BeginScene();
            t_ff_triangle();
            dev->EndScene();
            draw = dev->Present(nullptr, nullptr, nullptr, nullptr);
            pump();
        }
        if (g_ex && SUCCEEDED(draw))
            draw = S_OK;                // S_PRESENT_OCCLUDED and the like
    }
    g_pp = windowed;
    g_w = w, g_h = h;
    back = g_ex ? ((IDirect3DDevice9Ex *)dev)->ResetEx(&g_pp, nullptr) : dev->Reset(&g_pp);
    snprintf(t, sizeof t, "%ux%u: Reset 0x%08lx, %u frames, the last 0x%08lx, back to the window 0x%08lx%s%.80s", m.Width,
             m.Height, (unsigned long)hr, frames, (unsigned long)draw, (unsigned long)back, FAILED(g_hr) ? ", failed: " : "",
             FAILED(g_hr) ? g_what : "");
    say("fullscreen", SUCCEEDED(hr) && SUCCEEDED(draw) && SUCCEEDED(back) && SUCCEEDED(g_hr), t);
    if (SUCCEEDED(back))
        run_case(kCases[1], "after-fullscreen");
}

static HRESULT new_direct3d()
{
    HRESULT hr = S_OK;
    drop(d3d);
    if (g_ex)
        hr = Direct3DCreate9Ex(D3D_SDK_VERSION, (IDirect3D9Ex **)&d3d);
    else
        d3d = Direct3DCreate9(D3D_SDK_VERSION);
    if (!d3d)
        return FAILED(hr) ? hr : E_FAIL;
    RECT r;
    GetClientRect(g_window, &r);
    g_w = r.right > 0 ? r.right : 128, g_h = r.bottom > 0 ? r.bottom : 128;
    return make_device();
}

// For a board: a window to look at, to size and to cover, that keeps going
// when the driver is restarted or the GPU is reset. It does what programs do,
// in this order, and says which step brought the picture back:
//   1. TestCooperativeLevel until D3DERR_DEVICENOTRESET, then Reset. That is
//      all Direct3D 9 documents, and all most games do.
//      9Ex: Reset at D3DERR_DEVICEHUNG and D3DERR_DEVICELOST (CheckDeviceState).
//   2. 9Ex: at D3DERR_DEVICEREMOVED, or if that Reset fails, a new
//      IDirect3D9Ex and device, as documented. Direct3D 9: only after ten
//      seconds of step 1, first a new device on the old IDirect3D9, then a new
//      IDirect3D9.
// "show" is whether it draws at the end. "show-reset" fails where the runtime
// allowed a Reset and it did not work, which is the driver's fault. After a
// restart of the adapter the runtime never allows one: D3DERR_DEVICELOST for
// good, with Microsoft's WARP as well (docs/dev/D3D9.md).
static void show(DWORD ms)
{
    ShowWindow(g_window, SW_SHOWNORMAL);
    const ULONGLONG start = GetTickCount64();
    ULONGLONG lost_at = 0, second = start, tried = 0;
    unsigned frames = 0, all = 0, losses = 0, by_reset = 0, allowed = 0;
    bool may_reset = false;
    HRESULT last_state = S_OK, last_reset = S_OK;
    const char *how = "";
    RECT was;
    GetClientRect(g_window, &was);
    while (GetTickCount64() - start < ms) {
        stage("show");
        pump();
        RECT now;
        GetClientRect(g_window, &now);
        HRESULT hr = S_OK;
        if (dev && !lost_at && !IsIconic(g_window) && now.right > 0 && now.bottom > 0 &&
            (now.right != was.right || now.bottom != was.bottom)) {
            was = now;
            g_pp.BackBufferWidth = g_w = now.right;
            g_pp.BackBufferHeight = g_h = now.bottom;
            hr = dev->Reset(&g_pp);
            printf("INFO %ldx%ld: Reset 0x%08lx\n", now.right, now.bottom, (unsigned long)hr);
        }
        if (dev && SUCCEEDED(hr)) {
            begin();
            dev->BeginScene();
            clear(0xff203040);
            look();
            const float a = (GetTickCount64() - start) / 1000.f;
            const D3DMATRIX world = {{{cosf(a), 0, -sinf(a), 0, 0, 1, 0, 0, sinf(a), 0, cosf(a), 0, 0, 0, 0, 1}}};
            dev->SetTransform(D3DTS_WORLD, &world);
            const VP v[3] = {{0, 1, 0, 0xffff0000}, {1, -1, 0, 0xff00ff00}, {-1, -1, 0, 0xff0000ff}};
            dev->SetFVF(FVF_VP);
            dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, v, sizeof v[0]);
            dev->EndScene();
            hr = dev->Present(nullptr, nullptr, nullptr, nullptr);
        }
        if (dev && SUCCEEDED(hr)) {
            frames++, all++;
            if (lost_at) {
                printf("INFO draws again after %llu ms, by %s\n", GetTickCount64() - lost_at, how);
                by_reset += !strcmp(how, "Reset");
            }
            lost_at = 0;
        } else {
            const ULONGLONG t = GetTickCount64();
            if (!lost_at) {
                losses++;
                lost_at = tried = t;
                last_state = last_reset = S_OK;
                may_reset = false;
                printf("INFO device lost: 0x%08lx\n", (unsigned long)hr);
            }
            Sleep(100);
            // 9Ex's TestCooperativeLevel is S_OK whatever happened.
            const HRESULT state = !dev   ? E_FAIL
                                  : g_ex ? ((IDirect3DDevice9Ex *)dev)->CheckDeviceState(g_window)
                                         : dev->TestCooperativeLevel();
            if (dev && state != last_state)
                printf("INFO %llu ms: %s 0x%08lx\n", GetTickCount64() - lost_at,
                       g_ex ? "CheckDeviceState" : "TestCooperativeLevel", (unsigned long)state);
            last_state = state;
            bool back = false;
            const bool ex_reset = g_ex && (state == D3DERR_DEVICEHUNG || state == D3DERR_DEVICELOST ||
                                           state == D3DERR_DEVICENOTRESET) && SUCCEEDED(last_reset);
            if (dev && (g_ex ? ex_reset : state == D3DERR_DEVICENOTRESET)) {
                allowed += !may_reset;
                may_reset = true;
                const HRESULT again = dev->Reset(&g_pp);
                if (again != last_reset || SUCCEEDED(again))
                    printf("INFO %llu ms: Reset 0x%08lx\n", GetTickCount64() - lost_at, (unsigned long)again);
                last_reset = again;
                back = SUCCEEDED(again);
                how = "Reset";
            }
            const bool other = g_ex && dev && !ex_reset && FAILED(state);
            if (!back && (other || t - tried >= 10000 || (!dev && t - tried >= 1000))) {
                tried = t;
                if (dev && !g_ex) {
                    printf("INFO TestCooperativeLevel and Reset did not bring it back in ten seconds\n");
                    drop(dev);
                    const HRESULT on_old = make_device();
                    printf("INFO %llu ms: new device on the old IDirect3D9: 0x%08lx\n", GetTickCount64() - lost_at,
                           (unsigned long)on_old);
                    how = "a new device";
                    back = SUCCEEDED(on_old);
                }
                if (!back) {
                    drop(dev);
                    const HRESULT anew = new_direct3d();
                    printf("INFO %llu ms: new IDirect3D9 and device: 0x%08lx\n", GetTickCount64() - lost_at,
                           (unsigned long)anew);
                    how = "a new IDirect3D9";
                }
            }
        }
        if (GetTickCount64() - second >= 5000) {
            printf("INFO %.0f frames a second\n", frames * 1000.0 / (GetTickCount64() - second));
            second = GetTickCount64();
            frames = 0;
        }
    }
    char t[128];
    snprintf(t, sizeof t, "%u frames, %u losses, %s at the end", all, losses, lost_at ? "no picture" : "drawing");
    say("show", !lost_at && all > 0, t);
    if (losses) {
        snprintf(t, sizeof t, "%u losses, Reset allowed after %u, worked after %u", losses, allowed, by_reset);
        if (allowed)
            say("show-reset", by_reset >= allowed, t);
        else
            printf("SKIP show-reset: %s\n", t);
    }
}

int main(int argc, char **argv)
{
    DWORD show_ms = 0;
    bool full = false;
    // First of all, and every line at once: a run that stopped before the
    // driver was loaded said nothing (TaishanPi 4M, 2026-12-28).
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (HMODULE h = LoadLibraryA("dbghelp.dll"))
        p_dump = (PFN_DUMP)GetProcAddress(h, "MiniDumpWriteDump");
    CreateThread(nullptr, 0, watch, nullptr, 0, nullptr);
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strncmp(a, "umd=", 4)) {
            wchar_t w[MAX_PATH];
            MultiByteToWideChar(CP_ACP, 0, a + 4, -1, w, MAX_PATH);
            GetFullPathNameW(w, MAX_PATH, g_umd, nullptr);
        } else if (!strncmp(a, "out=", 4)) {
            g_out = a + 4;
            CreateDirectoryA(g_out, nullptr);
        } else if (!strncmp(a, "ref=", 4)) {
            g_ref = a + 4;
        } else if (!strncmp(a, "only=", 5)) {
            g_only = a + 5;
        } else if (!strncmp(a, "skip=", 5)) {
            g_skip = a + 5;
        } else if (!strncmp(a, "show=", 5)) {
            show_ms = (DWORD)atoi(a + 5);
        } else if (!strcmp(a, "kmd=sim")) {
            sim::on = true;
        } else if (!strncmp(a, "lose=", 5)) {
            sim::lose_as = atoi(a + 5);
        } else if (!strcmp(a, "trace")) {
            sim::trace = true;
        } else if (!strcmp(a, "full")) {
            full = true;
        } else if (!strcmp(a, "ex")) {
            g_ex = true;
        } else if (!strcmp(a, "nocheck")) {
            g_nocheck = true;
        } else {
            printf("d3d9test [umd=<dll>] [kmd=sim] [out=<dir>] [ref=<dir>] [ex] [show=<ms>] [full] [only=<name>] [skip=<names>] [nocheck]\n");
            return 3;
        }
    }
    printf("INFO d3d9test for %s, Direct3D 9%s\n",
#if defined(_M_ARM64)
           "ARM64",
#elif defined(_M_X64)
           "x64",
#else
           "x86",
#endif
           g_ex ? "Ex" : "");

    stage("loading d3dcompiler_47.dll");
    HMODULE c = LoadLibraryA("d3dcompiler_47.dll");
    stage("loading d3d9.dll");
    HMODULE m = LoadLibraryA("d3d9.dll");
    p_compile = c ? (PFN_COMPILE)GetProcAddress(c, "D3DCompile") : nullptr;
    p_assemble = c ? (PFN_ASSEMBLE)GetProcAddress(c, "D3DAssemble") : nullptr;
    if (!m || !p_compile) {
        printf("FAIL d3d9.dll %p, D3DCompile %p\n", (void *)m, (void *)p_compile);
        return 2;
    }
    if (g_umd[0] && !hook_driver_name(m)) {
        printf("FAIL umd= does not work with this d3d9.dll\n");
        return 2;
    }

    stage("making the window");
    WNDCLASSA wc = {};
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.lpszClassName = "d3d9test";
    wc.hCursor = LoadCursorA(nullptr, (LPCSTR)IDC_ARROW);
    RegisterClassA(&wc);
    RECT r = {0, 0, 128, 128};
    if (show_ms)
        r.right = 640, r.bottom = 480;
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    g_window = CreateWindowA("d3d9test", "d3d9test", WS_OVERLAPPEDWINDOW, 60, 60, r.right - r.left, r.bottom - r.top,
                             nullptr, nullptr, wc.hInstance, nullptr);
    stage("showing the window");
    ShowWindow(g_window, SW_SHOWNOACTIVATE);
    pump();

    stage("Direct3DCreate9");
    HRESULT hr = S_OK;
    if (g_ex)
        hr = Direct3DCreate9Ex(D3D_SDK_VERSION, (IDirect3D9Ex **)&d3d);
    else
        d3d = Direct3DCreate9(D3D_SDK_VERSION);
    if (!d3d) {
        printf("FAIL Direct3DCreate9%s: 0x%08lx\n", g_ex ? "Ex" : "", (unsigned long)hr);
        return 2;
    }
    D3DADAPTER_IDENTIFIER9 id = {};
    stage("GetAdapterIdentifier and GetDeviceCaps");
    hr = d3d->GetAdapterIdentifier(0, 0, &id);
    printf("INFO adapter 0: \"%s\", driver %s, device %s (0x%08lx)\n", id.Description, id.Driver, id.DeviceName, (unsigned long)hr);
    if (!show_ms)
        check_caps();
    if (show_ms)
        g_w = 640, g_h = 480;
    stage("CreateDevice");
    hr = make_device();
    printf("INFO CreateDevice: 0x%08lx\n", (unsigned long)hr);
    // Which drivers the process has: the Mali's, WARP, or Direct3D 9 on 12.
    static const char *const mods[] = {"maliumd_arm64.dll", "maliumd_x64.dll", "maliumd_x86.dll", "maliumd.dll", "libgallium_d3d10.dll",
                                       "d3d10warp.dll", "d3d9on12.dll", "d3d12.dll"};
    for (const char *n : mods) {
        char path[MAX_PATH];
        HMODULE h = GetModuleHandleA(n);
        if (h && GetModuleFileNameA(h, path, sizeof path))
            printf("INFO loaded: %s\n", path);
    }
    fflush(stdout);
    if (FAILED(hr) || !dev) {
        printf("FAIL no device\n");
        return 2;
    }

    if (show_ms) {
        show(show_ms);
    } else {
        for (const Case &k : kCases)
            run_case(k);
        if (!g_only || !strcmp(g_only, "queries"))
            check_queries();
        if (!g_only || !strcmp(g_only, "present") || !strcmp(g_only, "on-screen"))
            check_present();
        if (!g_only || !strcmp(g_only, "reset"))
            check_reset();
        if (g_only ? !strcmp(g_only, "fullscreen") : full) {
            check_fullscreen();
        }
    }
    drop(dev);
    drop(d3d);
    if (sim::on) {
        char t[200];
        snprintf(t, sizeof t, "%u submissions, %u presents, %u of them flips, %u primaries, %u display modes, %ld allocations left, %u wrong",
                 sim::renders, sim::presents, sim::flips, sim::primaries, sim::modes, sim::live, sim::bad);
        say("sim", sim::renders && sim::presents && !sim::live && !sim::bad, t);
    }
    printf("done, %d failed, %d passed, %d skipped\n", g_failed, g_passed, g_skipped);
    return g_failed ? 1 : 0;
}
