// SPDX-License-Identifier: GPL-2.0-only
/*
 * The same test as woa-rockchip drivers/audio/csaudiork3x/test/hdmisink.c,
 * on this copy of the header. What csaudiork3x takes from maliwddm through
 * \Callback\RkHdmiSink0: sizes and versions (an older or a newer sender),
 * another port, the order of a QUERY answer and a CHANGED, a display
 * driver that stops and starts again, and random bytes.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "wdk.h"
#include "../../drivers/maliwddm/rk_hdmi_sink.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

_Static_assert(sizeof(RK_HDMI_SINK_STATE) == RK_HDMI_SINK_SIZE_V1, "version 1 layout");

static RK_HDMI_SINK_STATE mk(ULONG port, ULONG gen, ULONG conn, ULONG audio, const char *name)
{
    RK_HDMI_SINK_STATE s;

    memset(&s, 0, sizeof(s));
    s.Size = sizeof(s);
    s.Version = RK_HDMI_SINK_VERSION;
    s.Port = port;
    s.Generation = gen;
    s.Connected = conn;
    s.Audio = audio;
    s.ManufacturerId = 0x1234;
    strncpy(s.Name, name, sizeof(s.Name) - 1);
    return s;
}

/* The receiver as hdmisink.cpp hdmi_take keeps it. */
struct rx { RK_HDMI_SINK_STATE cur; int updates, force; };

static void take(struct rx *r, const RK_HDMI_SINK_STATE *in, ULONG port)
{
    RK_HDMI_SINK_STATE s;

    if (!RkHdmiSinkTake(in, port, &s))
        return;
    if (!RkHdmiSinkNewer(&r->cur, &s))
        return;
    if (RkHdmiSinkOther(&r->cur, &s))
        r->force = 1;
    r->cur = s;
    r->updates++;
}

static void test_sizes(void)
{
    RK_HDMI_SINK_STATE in = mk(0, 1, 1, 1, "MONITOR"), out;
    struct { RK_HDMI_SINK_STATE s; UCHAR more[64]; } big;

    CHECK(!RkHdmiSinkTake(NULL, 0, &out));
    CHECK(RkHdmiSinkTake(&in, 0, &out) && out.Connected == 1 && !strcmp(out.Name, "MONITOR"));
    CHECK(!RkHdmiSinkTake(&in, 1, &out));                   /* another port */
    in.Size = RK_HDMI_SINK_SIZE_V1 - 1;                     /* shorter than version 1 */
    CHECK(!RkHdmiSinkTake(&in, 0, &out));
    in.Size = 0;
    CHECK(!RkHdmiSinkTake(&in, 0, &out));

    /* A later version: longer, a higher number; the part we know is taken
     * and nothing past our own struct is written. */
    memset(&big, 0xEE, sizeof(big));
    big.s = mk(0, 7, 1, 1, "NEWER");
    big.s.Size = sizeof(big);
    big.s.Version = 9;
    {
        struct { RK_HDMI_SINK_STATE s; UCHAR guard[16]; } o;
        memset(&o, 0x55, sizeof(o));
        CHECK(RkHdmiSinkTake(&big.s, 0, &o.s));
        CHECK(o.s.Size == sizeof(o.s) && o.s.Version == 9 && o.s.Generation == 7);
        for (unsigned i = 0; i < sizeof(o.guard); i++)
            CHECK(o.guard[i] == 0x55);
    }

    /* Out of range fields are bounded, the name ends. */
    in = mk(0, 1, 1, 1, "");
    in.EldSize = 0xFFFFFFFFu;
    memset(in.Name, 'A', sizeof(in.Name));
    CHECK(RkHdmiSinkTake(&in, 0, &out));
    CHECK(out.EldSize == RK_HDMI_SINK_ELD_MAX && out.Name[RK_HDMI_SINK_NAME_MAX - 1] == 0);
}

static void test_order(void)
{
    struct rx r;
    RK_HDMI_SINK_STATE a, gone;

    memset(&r, 0, sizeof(r));
    CHECK(RkHdmiSinkPlugged(&r.cur));                       /* nothing known: plugged */

    /* CHANGED (generation 3, unplugged) arrives before the answer to our
     * QUERY (generation 2, plugged): the answer loses. */
    a = mk(0, 3, 0, 0, "");
    take(&r, &a, 0);
    CHECK(r.updates == 1 && !RkHdmiSinkPlugged(&r.cur));
    a = mk(0, 2, 1, 1, "MONITOR");
    take(&r, &a, 0);
    CHECK(r.updates == 1 && !RkHdmiSinkPlugged(&r.cur));

    /* Plugged, no audio (DVI): not a jack. With audio: plugged. */
    a = mk(0, 4, 1, 0, "DVI");
    take(&r, &a, 0);
    CHECK(!RkHdmiSinkPlugged(&r.cur));
    a = mk(0, 5, 1, 1, "TV");
    r.force = 0;
    take(&r, &a, 0);
    CHECK(RkHdmiSinkPlugged(&r.cur) && r.force);
    r.force = 0;
    a = mk(0, 6, 1, 1, "TV");                               /* the same monitor: no force */
    take(&r, &a, 0);
    CHECK(r.updates == 4 && !r.force);

    /* The display driver stops (Version 0), starts again and counts from
     * 1: both are taken although 1 < 6. */
    memset(&gone, 0, sizeof(gone));
    gone.Size = sizeof(gone);
    take(&r, &gone, 0);
    CHECK(r.cur.Version == 0 && RkHdmiSinkPlugged(&r.cur));
    a = mk(0, 1, 0, 0, "");
    take(&r, &a, 0);
    CHECK(r.cur.Version == 1 && !RkHdmiSinkPlugged(&r.cur));

    /* The counter wraps. */
    a = mk(0, 0xFFFFFFFFu, 1, 1, "TV");
    r.cur = a;
    a = mk(0, 0, 0, 0, "");
    take(&r, &a, 0);
    CHECK(!RkHdmiSinkPlugged(&r.cur));
}

/* Random bytes of random claimed sizes, in a buffer that ends where Size
 * says (AddressSanitizer sees a read past it). */
static void test_fuzz(void)
{
    unsigned seed = 20261224u;

    for (int n = 0; n < 200000; n++) {
        ULONG size, port;
        UCHAR *buf;
        RK_HDMI_SINK_STATE out;

        seed = seed * 1103515245u + 12345u;
        size = (seed >> 8) % 400;
        if (size < 16)
            size = 16;                                      /* Size and Port are read first */
        buf = malloc(size);
        for (ULONG i = 0; i < size; i++) {
            seed = seed * 1103515245u + 12345u;
            buf[i] = (UCHAR)(seed >> 16);
        }
        /* Size is the sender's word for its buffer: nothing can check a
         * false one, so it is honest here and all the rest is noise. */
        memcpy(buf, &size, sizeof(size));
        port = buf[12] % RK_HDMI_SINK_PORTS;
        if (n & 2) {
            ULONG p = port;
            memcpy(buf + 12, &p, sizeof(p));
        }
        if (RkHdmiSinkTake((const RK_HDMI_SINK_STATE *)buf, port, &out)) {
            CHECK(out.Size == sizeof(out) && out.Port == port);
            CHECK(out.EldSize <= RK_HDMI_SINK_ELD_MAX && out.Name[RK_HDMI_SINK_NAME_MAX - 1] == 0);
        }
        free(buf);
    }
}

int main(void)
{
    test_sizes();
    test_order();
    test_fuzz();
    printf(fails ? "hdmisink: %d FAILED\n" : "hdmisink: ok\n", fails);
    return fails != 0;
}
