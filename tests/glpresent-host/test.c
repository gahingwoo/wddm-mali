/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The choice of the present way of an OpenGL window (wgl_present_pick.h). */
#include <stdio.h>
#include "wgl_present_pick.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static struct wgl_pan_window
good(void)
{
   struct wgl_pan_window w = {
      .setting = 2, .has_hwnd = true, .pfd_double = true, .format_ok = true, .d3d11 = true,
   };
   return w;
}

int
main(void)
{
   enum wgl_pan_why why;
   struct wgl_pan_window w = good();
   unsigned sync, flags;

   CHECK(wgl_pan_pick(&w, &why) == WGL_PAN_WAY_FLIP && why == WGL_PAN_WHY_NONE);
   CHECK(wgl_pan_pick(&w, NULL) == WGL_PAN_WAY_FLIP);

   /* The default and the present without a wait are what they were. */
   w = good(); w.setting = 0;
   CHECK(wgl_pan_pick(&w, &why) == WGL_PAN_WAY_MAP && why == WGL_PAN_WHY_SETTING);
   w.setting = 1;
   CHECK(wgl_pan_pick(&w, &why) == WGL_PAN_WAY_ASYNC && why == WGL_PAN_WHY_SETTING);
   w.setting = 7;
   CHECK(wgl_pan_pick(&w, &why) == WGL_PAN_WAY_MAP);

   /* Every reason alone sends setting 2 to the default way. */
   w = good(); w.has_hwnd = false;
   CHECK(wgl_pan_pick(&w, &why) == WGL_PAN_WAY_MAP && why == WGL_PAN_WHY_NO_WINDOW);
   w = good(); w.layered = true;
   CHECK(wgl_pan_pick(&w, &why) == WGL_PAN_WAY_MAP && why == WGL_PAN_WHY_LAYERED);
   w = good(); w.pfd_gdi = true;
   CHECK(wgl_pan_pick(&w, &why) == WGL_PAN_WAY_MAP && why == WGL_PAN_WHY_GDI_FORMAT);
   w = good(); w.pfd_double = false;
   CHECK(wgl_pan_pick(&w, &why) == WGL_PAN_WAY_MAP && why == WGL_PAN_WHY_SINGLE);
   w = good(); w.format_ok = false;
   CHECK(wgl_pan_pick(&w, &why) == WGL_PAN_WAY_MAP && why == WGL_PAN_WHY_FORMAT);
   w = good(); w.d3d11 = false;
   CHECK(wgl_pan_pick(&w, &why) == WGL_PAN_WAY_MAP && why == WGL_PAN_WHY_NO_D3D11);
   w = good(); w.gdi_presented = true;
   CHECK(wgl_pan_pick(&w, &why) == WGL_PAN_WAY_MAP && why == WGL_PAN_WHY_GDI_FIRST);

   /* No way back after the first flip present, whatever changed. */
   w = good(); w.flip_presented = true;
   w.layered = true; w.pfd_gdi = true; w.d3d11 = false; w.setting = 0;
   CHECK(wgl_pan_pick(&w, &why) == WGL_PAN_WAY_FLIP && why == WGL_PAN_WHY_NONE);
   CHECK(!wgl_pan_flip_failed_use_gdi(&w));
   w = good();
   CHECK(wgl_pan_flip_failed_use_gdi(&w));

   /* A window is never both: all 2^8 states at setting 2. */
   for (unsigned m = 0; m < 256; m++) {
      struct wgl_pan_window x = {
         .setting = 2, .has_hwnd = m & 1, .layered = m & 2, .pfd_gdi = m & 4, .pfd_double = m & 8,
         .format_ok = m & 16, .d3d11 = m & 32, .gdi_presented = m & 64, .flip_presented = m & 128,
      };
      enum wgl_pan_way way = wgl_pan_pick(&x, &why);
      CHECK(way == WGL_PAN_WAY_FLIP || way == WGL_PAN_WAY_MAP);
      CHECK((way == WGL_PAN_WAY_FLIP) == (why == WGL_PAN_WHY_NONE));
      if (x.flip_presented)
         CHECK(way == WGL_PAN_WAY_FLIP);
      else if (x.layered || x.pfd_gdi || x.gdi_presented || !x.d3d11)
         CHECK(way == WGL_PAN_WAY_MAP);
   }

   wgl_pan_present_args(0, true, &sync, &flags);
   CHECK(sync == 0 && flags == WGL_PAN_PRESENT_ALLOW_TEARING);
   wgl_pan_present_args(0, false, &sync, &flags);
   CHECK(sync == 0 && flags == 0);
   wgl_pan_present_args(-1, false, &sync, &flags);
   CHECK(sync == 0 && flags == 0);
   wgl_pan_present_args(1, true, &sync, &flags);
   CHECK(sync == 1 && flags == 0);
   wgl_pan_present_args(9, true, &sync, &flags);
   CHECK(sync == 4 && flags == 0);

   printf(fails ? "glpresent-host: %d FAILED\n" : "glpresent-host: ok\n", fails);
   return fails != 0;
}
