// SPDX-License-Identifier: GPL-2.0
//
// fourscreens: every screen of the desktop at once, for boards with several
// outputs (docs/DUAL-DISPLAY.md, "Checking several screens").
//
//   fourscreens list               the lit screens, and the monitors that are
//                                  connected but not lit
//   fourscreens extend             lights every connected monitor as one
//                                  extended desktop (one source for each)
//   fourscreens row                puts the lit screens in a row, the primary
//                                  at the left, tops in line
//   fourscreens run [s] [N]        a test picture on every screen for s
//                                  seconds (20), or on screen N alone: its
//                                  number, a bar that moves, the mode. At the
//                                  end the frame rate of each screen.
//
// extend and row are not saved: the next start has the old layout.
// Run it in the desktop's session (from SSH: four-displays.ps1). Escape or a
// click ends the pictures. Exit code: 0 all well; 1 something failed or a
// screen was below 95 % of its refresh rate; 2 no screen or a wrong argument.
//
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <algorithm>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

struct Screen {
    int no;                     // 1.. from left to right
    WCHAR gdi[32];              // \\.\DISPLAYn
    WCHAR monitor[64];
    const char *tech;
    UINT32 source, target;
    LONG x, y, w, h;            // on the desktop, turned
    UINT32 rotation;            // DISPLAYCONFIG_ROTATION_*
    double hz;
    bool shared;                // its source has another monitor too
};

static const char *Tech(DISPLAYCONFIG_VIDEO_OUTPUT_TECHNOLOGY t)
{
    switch (t) {
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI: return "HDMI";
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INTERNAL: return "panel";
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EXTERNAL: return "DisplayPort";
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EMBEDDED: return "eDP";
    default: return "other";
    }
}

static LONG Query(UINT32 flags, std::vector<DISPLAYCONFIG_PATH_INFO> &p, std::vector<DISPLAYCONFIG_MODE_INFO> &m)
{
    LONG r;
    do {
        UINT32 np = 0, nm = 0;
        r = GetDisplayConfigBufferSizes(flags, &np, &nm);
        if (r != ERROR_SUCCESS)
            return r;
        p.resize(np);
        m.resize(nm);
        r = QueryDisplayConfig(flags, &np, p.data(), &nm, m.data(), nullptr);
        p.resize(np);
        m.resize(nm);
    } while (r == ERROR_INSUFFICIENT_BUFFER);
    return r;
}

static void MonitorName(const DISPLAYCONFIG_PATH_TARGET_INFO &t, WCHAR *out, size_t n)
{
    DISPLAYCONFIG_TARGET_DEVICE_NAME tn = {};
    tn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
    tn.header.size = sizeof(tn);
    tn.header.adapterId = t.adapterId;
    tn.header.id = t.id;
    out[0] = 0;
    if (DisplayConfigGetDeviceInfo(&tn.header) == ERROR_SUCCESS)
        (void)_snwprintf_s(out, n, _TRUNCATE, L"%ls", tn.monitorFriendlyDeviceName);
    if (!out[0])
        (void)_snwprintf_s(out, n, _TRUNCATE, L"(no name)");
}

// The desktop's rectangle of a source, as turned, and its GDI name (DISPLAYn).
static bool SourceRect(const DISPLAYCONFIG_PATH_SOURCE_INFO &i, WCHAR *gdi, size_t n, RECT *r)
{
    DISPLAYCONFIG_SOURCE_DEVICE_NAME sn = {};
    DEVMODEW dm = {};
    sn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
    sn.header.size = sizeof(sn);
    sn.header.adapterId = i.adapterId;
    sn.header.id = i.id;
    dm.dmSize = sizeof(dm);
    if (DisplayConfigGetDeviceInfo(&sn.header) != ERROR_SUCCESS ||
        !EnumDisplaySettingsExW(sn.viewGdiDeviceName, ENUM_CURRENT_SETTINGS, &dm, 0))
        return false;
    (void)_snwprintf_s(gdi, n, _TRUNCATE, L"%ls", sn.viewGdiDeviceName);
    SetRect(r, dm.dmPosition.x, dm.dmPosition.y, dm.dmPosition.x + (LONG)dm.dmPelsWidth,
            dm.dmPosition.y + (LONG)dm.dmPelsHeight);
    return true;
}

static LONG Screens(std::vector<Screen> &out)
{
    std::vector<DISPLAYCONFIG_PATH_INFO> p;
    std::vector<DISPLAYCONFIG_MODE_INFO> m;
    LONG r = Query(QDC_ONLY_ACTIVE_PATHS, p, m);

    out.clear();
    if (r != ERROR_SUCCESS)
        return r;
    for (const auto &q : p) {
        Screen s = {};
        RECT rc;
        if (!SourceRect(q.sourceInfo, s.gdi, ARRAYSIZE(s.gdi), &rc))
            continue;
        MonitorName(q.targetInfo, s.monitor, ARRAYSIZE(s.monitor));
        s.tech = Tech(q.targetInfo.outputTechnology);
        s.source = q.sourceInfo.id;
        s.target = q.targetInfo.id;
        s.x = rc.left;
        s.y = rc.top;
        s.w = rc.right - rc.left;
        s.h = rc.bottom - rc.top;
        s.rotation = (UINT32)q.targetInfo.rotation;
        if (q.targetInfo.refreshRate.Denominator)
            s.hz = (double)q.targetInfo.refreshRate.Numerator / q.targetInfo.refreshRate.Denominator;
        for (const auto &o : p)
            if (&o != &q && o.sourceInfo.id == q.sourceInfo.id &&
                memcmp(&o.sourceInfo.adapterId, &q.sourceInfo.adapterId, sizeof(LUID)) == 0)
                s.shared = true;
        out.push_back(s);
    }
    std::sort(out.begin(), out.end(), [](const Screen &a, const Screen &b) {
        return a.x != b.x ? a.x < b.x : a.y != b.y ? a.y < b.y : a.target < b.target;
    });
    for (size_t i = 0; i < out.size(); i++)
        out[i].no = (int)i + 1;
    return ERROR_SUCCESS;
}

static bool SameTarget(const DISPLAYCONFIG_PATH_TARGET_INFO &a, const DISPLAYCONFIG_PATH_TARGET_INFO &b)
{
    return a.id == b.id && memcmp(&a.adapterId, &b.adapterId, sizeof(LUID)) == 0;
}

// Every monitor that is there, one path for each, no source twice. Active
// paths keep their source.
static LONG Connected(std::vector<DISPLAYCONFIG_PATH_INFO> &pick, size_t *monitors)
{
    std::vector<DISPLAYCONFIG_PATH_INFO> p;
    std::vector<DISPLAYCONFIG_MODE_INFO> m;
    std::vector<DISPLAYCONFIG_PATH_TARGET_INFO> seen;
    LONG r = Query(QDC_ALL_PATHS, p, m);

    pick.clear();
    *monitors = 0;
    if (r != ERROR_SUCCESS)
        return r;
    auto taken = [&pick](const DISPLAYCONFIG_PATH_INFO &q) {
        for (const auto &o : pick)
            if (SameTarget(o.targetInfo, q.targetInfo) ||
                (o.sourceInfo.id == q.sourceInfo.id &&
                 memcmp(&o.sourceInfo.adapterId, &q.sourceInfo.adapterId, sizeof(LUID)) == 0))
                return true;
        return false;
    };
    for (int active = 1; active >= 0; active--)
        for (const auto &q : p) {
            if (!q.targetInfo.targetAvailable || ((q.flags & DISPLAYCONFIG_PATH_ACTIVE) != 0) != (active != 0))
                continue;
            if (std::none_of(seen.begin(), seen.end(),
                             [&q](const DISPLAYCONFIG_PATH_TARGET_INFO &t) { return SameTarget(t, q.targetInfo); }))
                seen.push_back(q.targetInfo);
            if (!taken(q))
                pick.push_back(q);
        }
    *monitors = seen.size();
    return ERROR_SUCCESS;
}

static int List(void)
{
    std::vector<Screen> s;
    std::vector<DISPLAYCONFIG_PATH_INFO> all;
    size_t monitors = 0;
    LONG r = Screens(s);

    if (r != ERROR_SUCCESS) {
        printf("QueryDisplayConfig: %ld\n", r);
        return 1;
    }
    for (const Screen &c : s)
        printf("screen %d: %-11s %ldx%ld at %ld,%ld %.2f Hz, turned %u, source %u target %u, %ls \"%ls\"%s%s\n", c.no,
               c.tech, c.w, c.h, c.x, c.y, c.hz, c.rotation ? (c.rotation - 1) * 90 : 0, c.source, c.target, c.gdi,
               c.monitor, c.x == 0 && c.y == 0 ? " (primary)" : "", c.shared ? " (duplicated)" : "");
    if (Connected(all, &monitors) == ERROR_SUCCESS) {
        for (const auto &q : all)
            if (std::none_of(s.begin(), s.end(), [&q](const Screen &c) { return c.target == q.targetInfo.id; })) {
                WCHAR n[64];
                MonitorName(q.targetInfo, n, ARRAYSIZE(n));
                printf("not lit:  %-11s target %u \"%ls\"\n", Tech(q.targetInfo.outputTechnology), q.targetInfo.id, n);
            }
        printf("%zu lit, %zu connected\n", s.size(), monitors);
        if (all.size() < monitors)
            printf("the driver has fewer sources than monitors: only %zu can be lit as an extended desktop\n", all.size());
    }
    return s.empty() ? 2 : 0;
}

static int Extend(void)
{
    std::vector<DISPLAYCONFIG_PATH_INFO> pick;
    std::vector<Screen> s;
    size_t monitors = 0;
    LONG r = SetDisplayConfig(0, nullptr, 0, nullptr, SDC_TOPOLOGY_EXTEND | SDC_APPLY);

    printf("SetDisplayConfig(extend): %ld\n", r);
    Sleep(3000);
    if (Connected(pick, &monitors) != ERROR_SUCCESS || Screens(s) != ERROR_SUCCESS)
        return 1;
    bool dup = std::any_of(s.begin(), s.end(), [](const Screen &c) { return c.shared; });
    if (s.size() < pick.size() || dup) {
        // Windows' own choice left some dark: name the paths, it picks the modes.
        for (auto &q : pick) {
            q.flags = DISPLAYCONFIG_PATH_ACTIVE;
            q.sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
            q.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
        }
        r = SetDisplayConfig((UINT32)pick.size(), pick.data(), 0, nullptr,
                             SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES | SDC_APPLY);
        printf("SetDisplayConfig(%zu paths by name): %ld\n", pick.size(), r);
        Sleep(3000);
        if (Screens(s) != ERROR_SUCCESS)
            return 1;
    }
    (void)List();
    return s.size() == monitors && std::none_of(s.begin(), s.end(), [](const Screen &c) { return c.shared; }) ? 0 : 1;
}

static int Row(void)
{
    std::vector<DISPLAYCONFIG_PATH_INFO> p;
    std::vector<DISPLAYCONFIG_MODE_INFO> m;
    struct Src { DISPLAYCONFIG_SOURCE_MODE *m; RECT r; };
    std::vector<Src> src;
    LONG x = 0, r = Query(QDC_ONLY_ACTIVE_PATHS, p, m);

    if (r != ERROR_SUCCESS || p.empty()) {
        printf("QueryDisplayConfig: %ld, %zu paths\n", r, p.size());
        return 1;
    }
    for (const auto &q : p) {
        WCHAR gdi[32];
        Src c = {};
        if (q.sourceInfo.modeInfoIdx >= m.size() || !SourceRect(q.sourceInfo, gdi, ARRAYSIZE(gdi), &c.r))
            continue;
        c.m = &m[q.sourceInfo.modeInfoIdx].sourceMode;
        if (std::none_of(src.begin(), src.end(), [&c](const Src &o) { return o.m == c.m; }))
            src.push_back(c);
    }
    // The primary stays the primary (0,0), the others keep their order.
    std::sort(src.begin(), src.end(), [](const Src &a, const Src &b) {
        bool pa = a.r.left == 0 && a.r.top == 0, pb = b.r.left == 0 && b.r.top == 0;
        return pa != pb ? pa : a.r.left != b.r.left ? a.r.left < b.r.left : a.r.top < b.r.top;
    });
    for (auto &c : src) {
        c.m->position.x = x;
        c.m->position.y = 0;
        x += c.r.right - c.r.left;
    }
    r = SetDisplayConfig((UINT32)p.size(), p.data(), (UINT32)m.size(), m.data(),
                         SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_APPLY);
    printf("SetDisplayConfig(row): %ld\n", r);
    Sleep(2000);
    (void)List();
    return r == ERROR_SUCCESS ? 0 : 1;
}

// ---- the pictures ----------------------------------------------------------

static volatile LONG g_stop;
static LARGE_INTEGER g_freq, g_t0;
static double g_run;            // seconds

static double Now(void)
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)(t.QuadPart - g_t0.QuadPart) / (double)g_freq.QuadPart;
}

struct Job {
    Screen s;
    HRESULT hr;                 // the first failure
    const char *where;
    std::vector<float> ms;      // between presents
    double secs;
    UINT shown;                 // presents that reached the screen (GetFrameStatistics)
    bool shownOk;
    double vblankHz;            // IDXGIOutput::WaitForVBlank on its own
};

template <class T> static void Drop(T *&p)
{
    if (p)
        p->Release();
    p = nullptr;
}

static LRESULT CALLBACK Proc(HWND w, UINT m, WPARAM a, LPARAM b)
{
    if (m == WM_KEYDOWN && a == VK_ESCAPE)
        InterlockedExchange(&g_stop, 1);
    if (m == WM_LBUTTONDOWN || m == WM_CLOSE) {
        InterlockedExchange(&g_stop, 1);
        return 0;
    }
    if (m == WM_SETCURSOR) {
        SetCursor(nullptr);
        return TRUE;
    }
    return DefWindowProcW(w, m, a, b);
}

struct Dib {
    HDC dc;
    HBITMAP bmp;
    HGDIOBJ old;
    BYTE *bits;
    LONG w, h;
    bool Make(LONG W, LONG H)
    {
        BITMAPINFO bi = {};
        w = W;
        h = H;
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = W;
        bi.bmiHeader.biHeight = -H;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        dc = CreateCompatibleDC(nullptr);
        void *v = nullptr;
        bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &v, nullptr, 0);
        bits = (BYTE *)v;
        if (!dc || !bmp)
            return false;
        old = SelectObject(dc, bmp);
        SetBkMode(dc, TRANSPARENT);
        return true;
    }
    void Free(void)
    {
        if (bmp) {
            SelectObject(dc, old);
            DeleteObject(bmp);
        }
        if (dc)
            DeleteDC(dc);
        bmp = nullptr;
        dc = nullptr;
    }
};

static void Fill(HDC dc, LONG x, LONG y, LONG w, LONG h, COLORREF c)
{
    RECT r = { x, y, x + w, y + h };
    HBRUSH b = CreateSolidBrush(c);
    FillRect(dc, &r, b);
    DeleteObject(b);
}

static void Text(HDC dc, LONG x, LONG y, LONG w, LONG h, LONG size, COLORREF c, const WCHAR *t)
{
    RECT r = { x, y, x + w, y + h };
    HFONT f = CreateFontW(-(int)size, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0,
                          L"Segoe UI");
    HGDIOBJ o = SelectObject(dc, f);
    SetTextColor(dc, c);
    DrawTextW(dc, t, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, o);
    DeleteObject(f);
}

// What stays: colour bars, a grey ramp, the number, the mode. A white line one
// pixel wide all round: a side that is missing is cut off.
static void Picture(const Screen &s, HDC dc, LONG w, LONG h, LONG barY, LONG barH)
{
    static const COLORREF back[] = { RGB(0, 40, 96), RGB(96, 0, 0), RGB(0, 72, 24), RGB(80, 40, 0), RGB(64, 0, 80) };
    static const COLORREF bars[] = { RGB(255, 255, 255), RGB(255, 255, 0), RGB(0, 255, 255), RGB(0, 255, 0),
                                     RGB(255, 0, 255),   RGB(255, 0, 0),   RGB(0, 0, 255),   RGB(0, 0, 0) };
    WCHAR t[160];

    Fill(dc, 0, 0, w, h, back[(s.no - 1) % 5]);
    for (LONG i = 0; i < 8; i++)
        Fill(dc, w * i / 8, 0, w * (i + 1) / 8 - w * i / 8, h / 8, bars[i]);
    for (LONG i = 0; i < 32; i++)
        Fill(dc, w * i / 32, h / 8, w * (i + 1) / 32 - w * i / 32, h / 24,
             RGB(i * 255 / 31, i * 255 / 31, i * 255 / 31));
    (void)_snwprintf_s(t, _TRUNCATE, L"%d", s.no);
    Text(dc, 0, h / 6, w, h * 3 / 8, h * 3 / 8, RGB(255, 255, 255), t);
    LONG line = std::min(h / 18, w / 22), y = h * 13 / 24;
    (void)_snwprintf_s(t, _TRUNCATE, L"%hs  %ls", s.tech, s.monitor);
    Text(dc, 0, y, w, line * 5 / 4, line, RGB(255, 255, 255), t);
    (void)_snwprintf_s(t, _TRUNCATE, L"%ld x %ld   %.2f Hz", s.w, s.h, s.hz);
    Text(dc, 0, y + line * 5 / 4, w, line * 5 / 4, line, RGB(255, 255, 0), t);
    (void)_snwprintf_s(t, _TRUNCATE, L"at %ld,%ld   source %u   target %u", s.x, s.y, s.source, s.target);
    Text(dc, 0, y + line * 5 / 2, w, line, line * 2 / 3, RGB(200, 200, 200), t);
    Fill(dc, 0, barY, w, barH, RGB(0, 0, 0));
    HBRUSH b = CreateSolidBrush(RGB(255, 255, 255));
    RECT r = { 0, 0, w, h };
    FrameRect(dc, &r, b);
    DeleteObject(b);
}

static HRESULT Upload(ID3D11Device *d, const Dib &b, ID3D11Texture2D **t)
{
    D3D11_TEXTURE2D_DESC td = {};
    D3D11_SUBRESOURCE_DATA init = {};
    td.Width = (UINT)b.w;
    td.Height = (UINT)b.h;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    init.pSysMem = b.bits;
    init.SysMemPitch = (UINT)b.w * 4;
    return d->CreateTexture2D(&td, &init, t);
}

static IDXGIOutput *FindOutput(const WCHAR *gdi, IDXGIAdapter1 **adapter, IDXGIFactory2 **factory)
{
    IDXGIFactory2 *f = nullptr;
    IDXGIAdapter1 *a = nullptr;
    IDXGIOutput *o = nullptr;

    *adapter = nullptr;
    *factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory2), (void **)&f)))
        return nullptr;
    for (UINT i = 0; f->EnumAdapters1(i, &a) == S_OK; i++) {
        for (UINT j = 0; a->EnumOutputs(j, &o) == S_OK; j++) {
            DXGI_OUTPUT_DESC d = {};
            if (SUCCEEDED(o->GetDesc(&d)) && wcscmp(d.DeviceName, gdi) == 0) {
                *adapter = a;
                *factory = f;
                return o;
            }
            Drop(o);
        }
        Drop(a);
    }
    f->Release();
    return nullptr;
}

static DWORD WINAPI VblankThread(void *p)
{
    Job *j = (Job *)p;
    IDXGIAdapter1 *a;
    IDXGIFactory2 *f;
    IDXGIOutput *o = FindOutput(j->s.gdi, &a, &f);
    UINT n = 0;
    double first = 0, last = 0;

    while (o && !g_stop && Now() < g_run) {
        if (FAILED(o->WaitForVBlank()))
            break;
        last = Now();
        if (n++ == 0)
            first = last;
    }
    if (n > 1 && last > first)
        j->vblankHz = (n - 1) / (last - first);
    Drop(o);
    Drop(a);
    Drop(f);
    return 0;
}

static DWORD WINAPI PictureThread(void *p)
{
    Job *j = (Job *)p;
    const Screen &s = j->s;
    const LONG w = s.w, h = s.h, barH = h / 10, barY = h * 3 / 4, barW = std::max(w / 40, 8L);
    const LONG fpsH = h / 14, fpsY = h * 7 / 8, fpsW = w / 2, fpsX = w / 4;
    const D3D_FEATURE_LEVEL want[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    IDXGIAdapter1 *adapter = nullptr;
    IDXGIFactory2 *factory = nullptr;
    IDXGIOutput *output = FindOutput(s.gdi, &adapter, &factory);
    ID3D11Device *dev = nullptr;
    ID3D11DeviceContext *ctx = nullptr;
    IDXGISwapChain1 *sc = nullptr;
    ID3D11Texture2D *still = nullptr, *bar = nullptr, *fps = nullptr, *bb = nullptr;
    Dib dib = {}, small = {};
    HWND wnd = nullptr;
    DXGI_FRAME_STATISTICS f0 = {}, f1 = {};
    bool f0ok = false;

#define TRY(what, e)                    \
    do {                                \
        j->where = what;                \
        j->hr = (e);                    \
        if (FAILED(j->hr))              \
            goto done;                  \
    } while (0)

    TRY("output", output ? S_OK : DXGI_ERROR_NOT_FOUND);
    TRY("device", D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, want,
                                    ARRAYSIZE(want), D3D11_SDK_VERSION, &dev, nullptr, &ctx));
    wnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"fourscreens", L"fourscreens", WS_POPUP, s.x, s.y, w, h,
                          nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    TRY("window", wnd ? S_OK : HRESULT_FROM_WIN32(GetLastError()));
    {
        DXGI_SWAP_CHAIN_DESC1 d = {};
        d.Width = (UINT)w;
        d.Height = (UINT)h;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        d.BufferCount = 3;
        d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        d.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        TRY("swap chain", factory->CreateSwapChainForHwnd(dev, wnd, &d, nullptr, nullptr, &sc));
    }
    TRY("picture", dib.Make(w, h) && small.Make(fpsW, fpsH) ? S_OK : E_OUTOFMEMORY);
    Picture(s, dib.dc, w, h, barY, barH);
    GdiFlush();
    TRY("texture", Upload(dev, dib, &still));
    dib.Free();
    TRY("texture", Upload(dev, small, &fps));
    {
        Dib b = {};
        HRESULT hr = b.Make(barW, barH) ? S_OK : E_OUTOFMEMORY;
        if (SUCCEEDED(hr)) {
            Fill(b.dc, 0, 0, barW, barH, RGB(255, 255, 255));
            GdiFlush();
            hr = Upload(dev, b, &bar);
        }
        b.Free();
        TRY("texture", hr);
    }
    ShowWindow(wnd, SW_SHOWNOACTIVATE);
    {
        double start = 0, prev = 0, sec = 0;
        UINT n = 0, secN = 0;
        const double limit = g_run;
        while (!g_stop && Now() < limit) {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            // One clock for all screens: the bars move side by side.
            double t = Now(), phase = t / 4 - (double)(LONGLONG)(t / 4);
            LONG x = std::min((LONG)(phase * w), w - 1);
            D3D11_BOX box = { 0, 0, 0, (UINT)std::min(barW, w - x), (UINT)barH, 1 };
            TRY("back buffer", sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void **)&bb));
            ctx->CopyResource(bb, still);
            ctx->CopySubresourceRegion(bb, 0, (UINT)x, (UINT)barY, 0, bar, 0, &box);
            ctx->CopySubresourceRegion(bb, 0, (UINT)fpsX, (UINT)fpsY, 0, fps, 0, nullptr);
            Drop(bb);
            TRY("present", sc->Present(1, 0));
            t = Now();
            // The first second is start-up and does not count.
            if (start == 0) {
                if (n++ >= 10 && t > 1) {
                    start = prev = sec = t;
                    f0ok = SUCCEEDED(sc->GetFrameStatistics(&f0));
                }
                continue;
            }
            j->ms.push_back((float)((t - prev) * 1000));
            prev = t;
            j->secs = t - start;
            secN++;
            if (t - sec >= 1) {
                WCHAR txt[64];
                (void)_snwprintf_s(txt, _TRUNCATE, L"%.1f frames/s", secN / (t - sec));
                Fill(small.dc, 0, 0, fpsW, fpsH, RGB(0, 0, 0));
                Text(small.dc, 0, 0, fpsW, fpsH, fpsH * 3 / 4, RGB(255, 255, 255), txt);
                GdiFlush();
                ctx->UpdateSubresource(fps, 0, nullptr, small.bits, (UINT)fpsW * 4, 0);
                sec = t;
                secN = 0;
            }
        }
    }
    if (f0ok && SUCCEEDED(sc->GetFrameStatistics(&f1))) {
        j->shown = f1.PresentCount - f0.PresentCount;
        j->shownOk = true;
    }
done:
    Drop(bb);
    Drop(still);
    Drop(bar);
    Drop(fps);
    Drop(sc);
    if (ctx)
        ctx->ClearState();
    Drop(ctx);
    Drop(dev);
    Drop(output);
    Drop(adapter);
    Drop(factory);
    dib.Free();
    small.Free();
    if (wnd)
        DestroyWindow(wnd);
    return 0;
#undef TRY
}

static int Run(double secs, int only)
{
    std::vector<Screen> s;
    std::vector<Job> jobs;
    std::vector<HANDLE> th;
    WNDCLASSW wc = {};
    int bad = 0;
    LONG r = Screens(s);

    if (r != ERROR_SUCCESS || s.empty()) {
        printf("no screen (QueryDisplayConfig: %ld)\n", r);
        return 2;
    }
    for (size_t i = 0; i < s.size(); i++) {
        // Two monitors on one source show one picture.
        bool again = false;
        for (size_t k = 0; k < i; k++)
            again = again || wcscmp(s[k].gdi, s[i].gdi) == 0;
        if (again || (only && s[i].no != only))
            continue;
        Job j = {};
        j.s = s[i];
        jobs.push_back(j);
    }
    if (jobs.empty()) {
        printf("no screen %d\n", only);
        return 2;
    }
    wc.lpfnWndProc = Proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"fourscreens";
    RegisterClassW(&wc);
    SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
    QueryPerformanceFrequency(&g_freq);
    QueryPerformanceCounter(&g_t0);
    g_run = secs + 1;
    for (auto &j : jobs) {
        th.push_back(CreateThread(nullptr, 0, PictureThread, &j, 0, nullptr));
        th.push_back(CreateThread(nullptr, 0, VblankThread, &j, 0, nullptr));
    }
    for (HANDLE h : th)
        if (h) {
            // A present or a vblank wait can hang when a screen never answers.
            if (WaitForSingleObject(h, (DWORD)(g_run * 1000) + 15000) != WAIT_OBJECT_0) {
                printf("a screen hangs: no answer 15 s after the end\n");
                fflush(stdout);
                TerminateProcess(GetCurrentProcess(), 1);
            }
            CloseHandle(h);
        }
    SetThreadExecutionState(ES_CONTINUOUS);
    printf("%zu screen%s at once, %.0f s\n", jobs.size(), jobs.size() == 1 ? "" : "s", secs);
    for (auto &j : jobs) {
        const char *res = "ok";
        if (FAILED(j.hr)) {
            printf("screen %d: %-11s FAILED: %s 0x%08lx\n", j.s.no, j.s.tech, j.where, (unsigned long)j.hr);
            bad = 1;
            continue;
        }
        if (j.ms.empty() || j.secs <= 0) {
            printf("screen %d: %-11s no frame\n", j.s.no, j.s.tech);
            bad = 1;
            continue;
        }
        double rate = j.ms.size() / j.secs, period = j.s.hz > 1 ? 1000 / j.s.hz : 16.7;
        size_t late = 0;
        for (float v : j.ms)
            late += v > period * 1.5;
        std::sort(j.ms.begin(), j.ms.end());
        if (j.s.hz > 1 && rate < j.s.hz * 0.95) {
            res = "SLOW";
            bad = 1;
        }
        printf("screen %d: %-11s %ldx%ld %.2f Hz: %.2f frames/s, vblank %.2f Hz, frame p50 %.1f p95 %.1f max %.1f ms, "
               "%zu late of %zu",
               j.s.no, j.s.tech, j.s.w, j.s.h, j.s.hz, rate, j.vblankHz, j.ms[j.ms.size() / 2],
               j.ms[j.ms.size() * 95 / 100], j.ms.back(), late, j.ms.size());
        if (j.shownOk)
            printf(", %u shown", j.shown);
        printf(" %s\n", res);
    }
    return bad;
}

int main(int argc, char **argv)
{
    // Real pixels and real positions on every screen.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (argc < 2 || strcmp(argv[1], "list") == 0)
        return List();
    if (strcmp(argv[1], "extend") == 0)
        return Extend();
    if (strcmp(argv[1], "row") == 0)
        return Row();
    if (strcmp(argv[1], "run") == 0) {
        double s = argc > 2 ? atof(argv[2]) : 20;
        int n = argc > 3 ? atoi(argv[3]) : 0;
        if (s >= 2 && s <= 3600 && n >= 0)
            return Run(s, n);
    }
    printf("fourscreens list | extend | row | run [seconds 2..3600] [screen]\n");
    return 2;
}
