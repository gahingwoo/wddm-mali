/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Which way an OpenGL window's frames reach the screen (UmdGlPresent).
 *
 *   0  map:   GPU copy to linear, wait, CPU read, StretchDIBits (0060)
 *   1  async: the same, a thread waits and draws (0171)
 *   2  flip:  the frame is rendered into a shared linear texture, our own
 *             Direct3D 11 device copies it into the back buffer of a DXGI
 *             flip-model swap chain on the window, no CPU read
 *
 * No Windows header and no Mesa header: the host test compiles it as it is.
 *
 * The rules come from Microsoft's documentation:
 *  - "Use flip model in an HWND that is not also targeted by other APIs,
 *    including DXGI bitblt presentation model, other versions of Direct3D,
 *    or GDI." (win32/direct3ddxgi/dxgi-flip-model)
 *  - "After the first successful call to IDXGISwapChain1::Present1 on a
 *    flip-model swap chain, GDI no longer works with the HWND that is
 *    associated with that swap chain, even after the destruction of the
 *    swap chain." (win32/api/dxgi/ne-dxgi-dxgi_swap_effect)
 *  - flip swap effects "cannot be used with multisampling" (same page): the
 *    swap chain is single-sampled and the state tracker resolves into it.
 * and from Mesa's own user of a swap chain under OpenGL, which gives up on
 * a pixel format with PFD_SUPPORT_GDI (d3d12_wgl_create_framebuffer in
 * src/gallium/winsys/d3d12/wgl/d3d12_wgl_framebuffer.cpp).
 */
#ifndef WGL_PRESENT_PICK_H
#define WGL_PRESENT_PICK_H

#include <stdbool.h>

enum wgl_pan_way {
   WGL_PAN_WAY_MAP = 0,
   WGL_PAN_WAY_ASYNC = 1,
   WGL_PAN_WAY_FLIP = 2,
};

struct wgl_pan_window {
   unsigned setting;        /* UmdGlPresent, or MALI_WGL_PRESENT for the process */
   bool has_hwnd;           /* false: pbuffer, memory DC, printer */
   bool layered;            /* WS_EX_LAYERED on the window or on an ancestor */
   bool pfd_gdi;            /* the pixel format has PFD_SUPPORT_GDI */
   bool pfd_double;         /* PFD_DOUBLEBUFFER */
   bool format_ok;          /* B8G8R8A8, B8G8R8X8, R8G8B8A8 or R8G8B8X8 */
   bool d3d11;              /* our Direct3D 11 device and the shared texture exist */
   bool gdi_presented;      /* a frame of this window went out through GDI */
   bool flip_presented;     /* a flip present of this window succeeded */
};

/* Why a window with setting 2 did not get the flip way; for the log. */
enum wgl_pan_why {
   WGL_PAN_WHY_NONE = 0,
   WGL_PAN_WHY_SETTING,
   WGL_PAN_WHY_NO_WINDOW,
   WGL_PAN_WHY_LAYERED,
   WGL_PAN_WHY_GDI_FORMAT,
   WGL_PAN_WHY_SINGLE,
   WGL_PAN_WHY_FORMAT,
   WGL_PAN_WHY_NO_D3D11,
   WGL_PAN_WHY_GDI_FIRST,
};

static inline enum wgl_pan_way
wgl_pan_old_way(unsigned setting)
{
   /* 2 falls back to the way that is the default, not to the other option. */
   return setting == 1 ? WGL_PAN_WAY_ASYNC : WGL_PAN_WAY_MAP;
}

static inline enum wgl_pan_way
wgl_pan_pick(const struct wgl_pan_window *w, enum wgl_pan_why *why)
{
   enum wgl_pan_why y = WGL_PAN_WHY_NONE;

   /* GDI no longer works with this window: there is no way back, whatever
    * has changed since (the setting is read once, a style can change). */
   if (w->flip_presented) {
      if (why)
         *why = WGL_PAN_WHY_NONE;
      return WGL_PAN_WAY_FLIP;
   }

   if (w->setting != 2)
      y = WGL_PAN_WHY_SETTING;
   else if (!w->has_hwnd)
      y = WGL_PAN_WHY_NO_WINDOW;
   else if (w->layered)
      y = WGL_PAN_WHY_LAYERED;
   else if (w->pfd_gdi)
      y = WGL_PAN_WHY_GDI_FORMAT;
   else if (!w->pfd_double)
      y = WGL_PAN_WHY_SINGLE;
   else if (!w->format_ok)
      y = WGL_PAN_WHY_FORMAT;
   else if (!w->d3d11)
      y = WGL_PAN_WHY_NO_D3D11;
   else if (w->gdi_presented)
      /* The window already shows GDI content of ours; a window is one or
       * the other for its whole life. */
      y = WGL_PAN_WHY_GDI_FIRST;

   if (why)
      *why = y;
   return y == WGL_PAN_WHY_NONE ? WGL_PAN_WAY_FLIP : wgl_pan_old_way(w->setting);
}

/*
 * A flip present, or the making of the swap chain, failed. Before the first
 * successful flip present the window can still take the old way, for good
 * (true). After it, GDI is gone: drop the frame and make the swap chain
 * again at the next one (false).
 */
static inline bool
wgl_pan_flip_failed_use_gdi(const struct wgl_pan_window *w)
{
   return !w->flip_presented;
}

/*
 * The arguments of IDXGISwapChain::Present for a swap interval.
 * Interval 0 tears only when the factory allows it
 * (DXGI_FEATURE_PRESENT_ALLOW_TEARING); without it Present(0, 0) on a
 * flip-model swap chain replaces the queued frame at the next composition.
 * Mesa does the same in d3d12_wgl_framebuffer_present.
 */
#define WGL_PAN_PRESENT_ALLOW_TEARING 0x200u /* DXGI_PRESENT_ALLOW_TEARING */

static inline void
wgl_pan_present_args(int interval, bool tearing, unsigned *sync, unsigned *flags)
{
   if (interval < 1) {
      *sync = 0;
      *flags = tearing ? WGL_PAN_PRESENT_ALLOW_TEARING : 0;
   } else {
      *sync = interval > 4 ? 4 : (unsigned)interval; /* DXGI takes 0 to 4 */
      *flags = 0;
   }
}

#endif
