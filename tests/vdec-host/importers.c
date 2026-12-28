/*
 * drivers/maliwddm/vdecimporters.h: an export with two importers, against a
 * model that keeps them in a plain list. Whatever imports and releases come,
 * every import that was accepted and not released is revoked when the pages
 * go, with its own context and cookie.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef void *PVOID;
typedef uint64_t ULONG64;
typedef void VDPU383_REVOKE_ROUTINE(PVOID Context, ULONG64 Cookie);
typedef VDPU383_REVOKE_ROUTINE *PVDPU383_REVOKE_ROUTINE;

#include "../../drivers/maliwddm/vdecimporters.h"

static unsigned failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static int vdpu, av1d;                  /* two devices */
static struct { PVOID ctx; ULONG64 cookie; int live; } model[2];
static unsigned revoked[2];

static void revoke(PVOID ctx, ULONG64 cookie)
{
    unsigned i = ctx == &av1d;

    CHECK(model[i].live && model[i].cookie == cookie);
    revoked[i]++;
}

static MW_VDEC_IMPORTER *import(MW_VDEC_IMPORTER *I, PVOID ctx, ULONG64 cookie)
{
    MW_VDEC_IMPORTER *p = VdecImporterFor(I, ctx, cookie);

    if (p) {
        p->Revoke = revoke;
        p->RevokeContext = ctx;
        p->Cookie = cookie;
    }
    return p;
}

int main(void)
{
    MW_VDEC_IMPORTER I[MW_VDEC_IMPORTERS];
    uint64_t rng = 0x9E3779B97F4A7C15ull;
    unsigned n, i, both = 0;

    memset(I, 0, sizeof(I));
    CHECK(!VdecImported(I));
    CHECK(import(I, &vdpu, 5) && VdecImported(I));
    CHECK(import(I, &vdpu, 5) == &I[0]);        /* a refresh */
    CHECK(!import(I, &vdpu, 6));                /* a second import of the same decoder */
    CHECK(!import(I, &av1d, 5));                /* a release could not tell them apart */
    CHECK(import(I, &av1d, 7) == &I[1]);
    VdecImporterRelease(I, 5);
    CHECK(VdecImported(I) && I[0].Revoke == NULL && I[1].Cookie == 7);
    VdecImporterRelease(I, 5);                  /* told twice */
    CHECK(import(I, &vdpu, 8) == &I[0]);
    VdecImporterRelease(I, 7);
    VdecImporterRelease(I, 8);
    CHECK(!VdecImported(I));

    for (n = 0; n < 200000; n++) {
        rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
        i = rng >> 20 & 1;
        ULONG64 cookie = 1 + (rng >> 24) % 4;
        PVOID ctx = i ? (PVOID)&av1d : (PVOID)&vdpu;

        switch ((rng >> 40) % 8) {
        case 0: case 1: case 2: case 3: {
            int ok = model[i].live ? model[i].cookie == cookie : !(model[!i].live && model[!i].cookie == cookie);

            CHECK((import(I, ctx, cookie) != NULL) == ok);
            if (ok) {
                model[i].live = 1;
                model[i].cookie = cookie;
            }
            break;
        }
        case 4: case 5: case 6:
            if (model[i].live) {
                VdecImporterRelease(I, model[i].cookie);
                model[i].live = 0;
            }
            break;
        default: {                              /* the pages go */
            unsigned was[2] = { revoked[0], revoked[1] }, k;

            both += model[0].live && model[1].live;
            for (k = 0; k < MW_VDEC_IMPORTERS; k++)
                if (I[k].Revoke)
                    I[k].Revoke(I[k].RevokeContext, I[k].Cookie);
            for (k = 0; k < 2; k++) {
                CHECK(revoked[k] - was[k] == (unsigned)model[k].live);
                model[k].live = 0;
            }
            memset(I, 0, sizeof(I));
        }
        }
        CHECK(VdecImported(I) == (model[0].live || model[1].live));
    }
    CHECK(both > 1000);
    printf("importers: %u revokes of the VDPU, %u of the AV1 decoder, %u of both at once; %u failures\n", revoked[0],
           revoked[1], both, failures);
    return failures ? 1 : 0;
}
