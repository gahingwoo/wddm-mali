/* SPDX-License-Identifier: GPL-2.0 */
/*
 * vdecimporters.h - who has imported one export (vdecexport.c). On the
 * RK3588 vdpu383.sys drives two decoders, each a device with an IOMMU of its
 * own, and one texture may be imported into both: an H.264 or VP9 stream's
 * and later an AV1 stream's. Each importer has a revoke routine that must
 * run when the pages go away, or its decoder would go on writing into pages
 * that belong to somebody else by then.
 *
 * An importer is told apart by its RevokeContext (the device) and its
 * Cookie (the import, numbered by each device for itself). The release
 * request of vdpu383_import.h names the cookie alone, so a second importer
 * whose cookie is the first one's is refused: a release could not be told
 * to be either's. The UMD then copies that texture's pictures.
 *
 * No kernel calls and no locks (VdecLock is the caller's), so that a host
 * test can include it (tests/vdec-host/importers.c).
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 */
#ifndef VDECIMPORTERS_H
#define VDECIMPORTERS_H

#define MW_VDEC_IMPORTERS 2

typedef struct _MW_VDEC_IMPORTER {
    PVDPU383_REVOKE_ROUTINE Revoke;     /* NULL: free */
    PVOID RevokeContext;
    ULONG64 Cookie;
} MW_VDEC_IMPORTER;

/* The place for an import: its own if it has one (a refresh), a free one,
 * NULL when it has to be refused. */
static __inline MW_VDEC_IMPORTER *VdecImporterFor(MW_VDEC_IMPORTER *I, PVOID RevokeContext, ULONG64 Cookie)
{
    MW_VDEC_IMPORTER *place = NULL;
    unsigned i;

    for (i = 0; i < MW_VDEC_IMPORTERS; i++) {
        if (I[i].Revoke == NULL) {
            if (place == NULL)
                place = &I[i];
        } else if (I[i].RevokeContext == RevokeContext) {
            /* one import for each device */
            return I[i].Cookie == Cookie ? &I[i] : NULL;
        } else if (I[i].Cookie == Cookie) {
            return NULL;
        }
    }
    return place;
}

static __inline void VdecImporterRelease(MW_VDEC_IMPORTER *I, ULONG64 Cookie)
{
    unsigned i;

    for (i = 0; i < MW_VDEC_IMPORTERS; i++)
        if (I[i].Revoke != NULL && I[i].Cookie == Cookie) {
            I[i].Revoke = NULL;
            I[i].RevokeContext = NULL;
            I[i].Cookie = 0;
        }
}

static __inline int VdecImported(const MW_VDEC_IMPORTER *I)
{
    unsigned i;

    for (i = 0; i < MW_VDEC_IMPORTERS; i++)
        if (I[i].Revoke != NULL)
            return 1;
    return 0;
}

#endif /* VDECIMPORTERS_H */
