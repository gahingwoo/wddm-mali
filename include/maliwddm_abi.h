/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The private data maliwddm (the WDDM 1.3 kernel driver) exchanges with its
 * user-mode side through the D3D runtime: allocation private data, the
 * command buffer of a render, and escapes. Shared by the KMD, the UMD's
 * Panfrost backend and the D3DKMT test (tools/windows/m5test.c).
 *
 * The model (docs/M5.2-PLAN.md): the KMD owns the Mali's GPU address space.
 * It reserves a GPU address for every allocation when it is created, maps
 * the allocation's pages there whenever VidMm makes it resident, and the UMD
 * asks for the address once (MW_ESCAPE_ALLOC_INFO). Addresses never move,
 * so nothing is ever patched.
 */
#pragma once

#ifndef _KERNEL_MODE
#include <stdint.h>
typedef uint32_t mw_u32;
typedef uint64_t mw_u64;
typedef int32_t mw_s32;
#else
typedef unsigned __int32 mw_u32;
typedef unsigned __int64 mw_u64;
typedef __int32 mw_s32;
#endif

/* Allocation private data (D3DDDI_ALLOCATIONINFO.pPrivateDriverData). */
#define MW_ALLOC_NOEXEC         0x1     /* not shader code: may lie anywhere, XN */
#define MW_ALLOC_PRIMARY        0x2     /* scan-out capable (step d) */
#define MW_ALLOC_CACHED         0x4     /* backed by cached pages: the surface a windowed present
                                         * is copied from on the CPU (maliwddm invalidates the
                                         * CPU caches before it reads). Never mapped by the UMD. */
#define MW_ALLOC_CPU            0x8     /* with MW_ALLOC_CACHED: only the CPU reads and writes it
                                         * (dxgkrnl's shadow and staging surfaces), so nothing
                                         * has to be invalidated. Set by maliwddm alone. */
#define MW_ALLOC_GPU_UNCACHED   0x10    /* CSF Malis: mapped uncached for the GPU, as Panthor's
                                         * VM_BIND_OP_MAP_UNCACHED (words the CPU and the GPU
                                         * both write while a job runs). A KMD that does not say
                                         * MW_CSF_STATE_GROUPS ignores it. */
#define MW_ALLOC_AFBC           0x20    /* with MW_ALLOC_PRIMARY: compressed, the layout of
                                         * MW_AFBC_MODIFIER. Only after MW_ESCAPE_AFBC allowed
                                         * it; Pitch is a linear picture's. */
/* Bits 8..11 of a primary: its VidPnSourceId + 1, set by maliwddm on the
 * runtime's shared primary and by the UMD on the primaries it creates
 * (0: not known, as from an older UMD). Sources of the same size are told
 * apart by it (hpd.c MwDualSourceOfAlloc). */
#define MW_ALLOC_SRC_SHIFT      8
#define MW_ALLOC_SRC_MASK       (0xFu << MW_ALLOC_SRC_SHIFT)
#define MW_ALLOC_SRC_FLAGS(id)  ((unsigned)(id) < 0xFu ? ((unsigned)(id) + 1u) << MW_ALLOC_SRC_SHIFT : 0u)

typedef struct _MW_ALLOCATION_INFO {
    mw_u32 Version;                     /* MW_ABI_VERSION */
    mw_u32 Flags;                       /* MW_ALLOC_* */
    mw_u64 Size;                        /* bytes; rounded up to pages */
    /* Surfaces the runtime creates itself (primary, shadow, staging); 0 for
     * plain buffers. Format is a D3DDDIFORMAT. */
    mw_u32 Width, Height, Pitch, Format;
} MW_ALLOCATION_INFO;

#define MW_ABI_VERSION          1

/* A render's command buffer is a sequence of these. */
#define MW_CMD_JOB              1       /* run one job chain, wait for it */

typedef struct _MW_COMMAND {
    mw_u32 Type;                        /* MW_CMD_* */
    mw_u32 Slot;                        /* 0: fragment, 1: vertex/tiler/compute */
    mw_u64 Jc;                          /* GPU address of the first job header */
} MW_COMMAND;

/* At most this many commands per render; also the DMA buffer private data. */
#define MW_MAX_COMMANDS         32

/*
 * The Mali-G610 (CSF, the RK3588's; docs/G610-M4.md): a render's command
 * buffer is a sequence of MW_CSF_COMMAND instead, each the size of two
 * MW_COMMANDs, so at most MW_MAX_COMMANDS / 2 per render. One command is one
 * of Panthor's queue submissions: the UMD's command stream, which the KMD
 * CALLs from its own ring. LatestFlush is the UMD's LATEST_FLUSH_ID; the KMD
 * reads the register itself at submission and uses that.
 *
 * Gen is the KMD's reset generation (MW_ESCAPE_CSF_DATA.ResetGen) plus one
 * when the UMD context that built the stream was made, 0 if not known. A
 * render reaches the KMD later than it was built: dxgkrnl holds DMA buffers
 * in its own queue, and gives them to the KMD after a TDR. One made before
 * the KMD's last reset belongs to a context whose tiler heap may be gone
 * (the UMD starts every context again after a reset): it is not run, and its
 * fence completes with the one before it.
 *
 * Group is 0 for the KMD's shared group, which has the one queue 0, or the
 * handle GROUP_CREATE gave this WDDM device through MW_ESCAPE_CSF: a group
 * of its own with several queues, for Vulkan (docs/VULKAN.md). All commands
 * of a render name the same group. MW_CSF_QUEUE_AFTER_ALL in Queue: the
 * stream does not start before everything the device's own groups were given
 * in earlier renders is done; without it, only the order within one queue
 * holds.
 */
#define MW_CMD_CSF              2
#define MW_CSF_QUEUE_MASK       0xFFu
#define MW_CSF_QUEUE_AFTER_ALL  0x80000000u

typedef struct _MW_CSF_COMMAND {
    mw_u32 Type;                        /* MW_CMD_CSF */
    mw_u32 Queue;                       /* the group's queue, and MW_CSF_QUEUE_AFTER_ALL */
    mw_u64 StreamAddr;                  /* GPU address, 64-byte aligned */
    mw_u32 StreamSize;                  /* bytes, a multiple of 8, not 0 */
    mw_u32 LatestFlush;
    mw_u32 Gen;                         /* ResetGen + 1 when the context was made; 0: any */
    mw_u32 Group;                       /* 0: the shared group, else this device's own */
} MW_CSF_COMMAND;

#define MW_MAX_CSF_COMMANDS     (MW_MAX_COMMANDS / 2)
typedef char mw_csf_command_size[(sizeof(MW_CSF_COMMAND) == 2 * sizeof(MW_COMMAND)) ? 1 : -1];

/* GPU_ID >> 16 (GET_PARAM 0, GPU_PROD_ID, in MW_ESCAPE_GPU_INFO): bits 15:12
 * are the architecture's major number. 10 and above is CSF, and the UMD
 * then speaks the Panthor uAPI to the KMD (win32-compat/malikm_panthor.c). */
#define MW_GPU_ARCH_MAJOR(prod) (((prod) >> 12) & 0xFu)
#define MW_GPU_ARCH_CSF         10u

/* Escapes (D3DKMTEscape, private driver data starts with the code). */
#define MW_ESCAPE_ALLOC_INFO    1
#define MW_ESCAPE_GPU_INFO      2
#define MW_ESCAPE_STATS         3
#define MW_ESCAPE_SCANOUT       4
#define MW_ESCAPE_WDDM          8
#define MW_ESCAPE_VDEC_EXPORT   9
#define MW_ESCAPE_VDEC_CALL     10      /* the decoder's calls through maliwddm: video/vdec_kmd.h */
#define MW_ESCAPE_CSF           11      /* the Mali-G610 (CSF) backend, below */

/*
 * MW_ESCAPE_CSF: what the Panthor uAPI needs of the KMD besides allocations
 * and renders (docs/G610-M4.md). Refused by a KMD on a job-manager GPU.
 *
 * MW_CSF_OP_INFO: the reset generation and state, for GROUP_GET_STATE (a
 * group the UMD made before a TDR is lost) and VM_GET_STATE.
 * MW_CSF_OP_DRM: one Panthor ioctl, carried as IOCTL_MALIKM_DRM carries it
 * (the Linux struct, its arrays appended, pointers as offsets from the
 * struct; include/malikm_ioctl.h), Size bytes of it after this header.
 * DEV_QUERY, VM_GET_STATE, TILER_HEAP_CREATE and TILER_HEAP_DESTROY, and
 * with MW_CSF_STATE_GROUPS also GROUP_CREATE (2 to 4 queues), GROUP_DESTROY
 * and GROUP_GET_STATE; a heap or a group belongs to the device that made it
 * and goes with it.
 */
#define MW_CSF_OP_INFO          0
#define MW_CSF_OP_DRM           1
#define MW_CSF_OP_HANG          2       /* test: a job that never finishes, so the next fences need a TDR;
                                         * refused unless the setting CsfHangTest is 1 (m5test csf hang) */
#define MW_CSF_OP_GROUP         4       /* what became of the renders of the device's own group Nr: an
                                         * MW_CSF_GROUP_DATA follows the header, Size = its size */
#define MW_CSF_OP_PROBE         3       /* test: where the GPU writes the shown primary (m5test csf probe);
                                         * an MW_CSF_PROBE_DATA follows the header, Size = its size */

/* MW_CSF_OP_PROBE: the primary last flipped to (else the newest resident
 * one) at its middle pixel. The KMD reads the GPU page table entry for that
 * VA and the pages it gave the core, has a GPU job store Value there, waits
 * for it, cleans the GPU's caches and reads the word back through the CPU
 * page that flips and presents copy from. CpuAfter == Value: the GPU writes
 * where the KMD reads. Control == ~Value: the job ran. */
typedef struct _MW_CSF_PROBE_DATA {
    mw_u64 GpuVa;                       /* out */
    mw_u64 Pte;                         /* out: the GPU's level 3 entry for GpuVa (0: none) */
    mw_u64 RecPa;                       /* out: the page the KMD gave the core for GpuVa */
    mw_u64 CpuPa;                       /* out: the page the KMD copies from (the allocation's MDL) */
    mw_u32 Value;                       /* out: the word the GPU stored */
    mw_u32 CpuBefore, CpuAfter;         /* out: the word at CpuPa before the job and after it */
    mw_u32 Control;                     /* out: ~Value once the job ran */
    mw_u32 Done;                        /* out: the job completed within 500 ms */
    mw_u32 Found;                       /* out: 1 the primary last flipped to, 2 another resident primary, 0 none */
    mw_u32 AllocW, AllocH, AllocPitch, AllocFlags;  /* out */
    mw_s32 ProbeResult;                 /* out: 0 or the core's negative errno */
    mw_u32 Reserved;
} MW_CSF_PROBE_DATA;

#define MW_CSF_STATE_UP         0x1u    /* the MCU runs and the KMD's group exists */
#define MW_CSF_STATE_HUNG       0x2u    /* the group was ended (fault or timeout); a TDR will reset it */
#define MW_CSF_STATE_GROUPS     0x4u    /* groups with several queues may be made (the setting G610Vulkan) */
#define MW_CSF_STATE_LOST       0x8u    /* a group of this device ended, or a render for it was dropped */

/* The setting G610Vulkan where it is not set, on the RK3588: Vulkan is on
 * (drivers/maliwddm/vulkan_calc.h). Also what the shim's emulated G610 does. */
#define MW_G610_VULKAN_DEFAULT  1u
/* Groups with several queues at once, for the whole machine. */
#define MW_CSF_CLIENT_GROUPS    4u

/* MW_CSF_OP_GROUP. A render's fence completes whether or not its streams
 * ran, so the UMD counts what it rendered and compares: once the last render
 * is done, Ran is that number, or something between Render and the GPU's
 * queue lost work. Dropped streams are the ones the KMD itself gave up. A
 * KMD that does not know the Op refuses the escape. */
typedef struct _MW_CSF_GROUP_DATA {
    mw_u32 Ran;                         /* out: streams put on the group's queues */
    mw_u32 Dropped;                     /* out: streams not put there (the group had ended) */
    mw_u32 Ended;                       /* out: the group ended by itself */
    mw_u32 Rendered;                    /* out: streams DxgkDdiRender took for it; more than Ran + Dropped
                                         * once all is done: dxgkrnl did not submit them */
} MW_CSF_GROUP_DATA;

typedef struct _MW_ESCAPE_CSF_DATA {
    mw_u32 Code;                        /* MW_ESCAPE_CSF */
    mw_u32 Op;                          /* MW_CSF_OP_* */
    mw_u32 Nr;                          /* OP_DRM: MALIKM_NR_PANTHOR_* */
    mw_s32 Result;                      /* out: 0 or a negative Linux errno */
    mw_u32 Size;                        /* OP_DRM: bytes that follow */
    mw_u32 ResetGen;                    /* out: TDRs so far */
    mw_u32 State;                       /* out: MW_CSF_STATE_* */
    mw_u32 GpuId;                       /* out */
} MW_ESCAPE_CSF_DATA;

/* The WDDM version the KMD reported at this start (DXGK_DRIVERCAPS), and
 * what that asks of the UMD. A KMD that does not know the code refuses it:
 * WDDM 1.3, nothing asked. */
#define MW_WDDM_NEEDS_RESIDENCY 0x1u    /* allocations must be made resident (MakeResident) before a
                                         * render names them: WDDM 2.x, docs/WDDM2.md 16.10 */
typedef struct _MW_ESCAPE_WDDM_DATA {
    mw_u32 Code;                        /* MW_ESCAPE_WDDM */
    mw_u32 WddmVersion;                 /* out: 0x1300, 0x2000, ... */
    mw_u32 Needs;                       /* out: MW_WDDM_NEEDS_* */
    mw_u32 Reserved;
} MW_ESCAPE_WDDM_DATA;

/* Scan-out of primaries by the display controller, on and off.
 * Mode: 1 on, 0 off (flips are copied), 2 off and the IOMMU off too,
 * 3 only report; 5 on and the ScanOut setting 1, 4 off and the setting 0.
 * The setting decides the state at every start; without it scan-out is on
 * (it was off before 2026-11-21). */
typedef struct _MW_ESCAPE_SCANOUT_DATA {
    mw_u32 Code;                        /* MW_ESCAPE_SCANOUT */
    mw_u32 Mode;
    mw_u32 Status;                      /* 1 on, 2 translating, 4 a primary is shown; ~0 not available */
    mw_u32 Mmu0Status, Mmu1Status;
    mw_u32 Flips, Maps, ToFbs, Mismatch, NoSlot;
    mw_u32 FbPa;
    mw_u32 Faults, FaultAddr;           /* IOMMU page faults seen and cleared; the last address */
} MW_ESCAPE_SCANOUT_DATA;

typedef struct _MW_ESCAPE_ALLOC_INFO_DATA {
    mw_u32 Code;                        /* MW_ESCAPE_ALLOC_INFO */
    mw_u32 hAllocation;                 /* in: D3DKMT allocation handle */
    mw_u64 GpuVa;                       /* out */
    mw_u64 Size;                        /* out */
} MW_ESCAPE_ALLOC_INFO_DATA;

/* Zero-copy decode (docs/VIDEO-DECODE.md, V3b): the allocation's pages for
 * the VDPU383, which writes the picture into them through its own IOMMU.
 * The KMD returns a token naming the export, for the calling process only;
 * the process gives it to vdpu383.sys (IOCTL_VDPU383_IMPORT), which gets
 * the pages from the KMD kernel to kernel (video/vdpu383/vdpu383_import.h).
 * The same token comes back while the export lasts; the KMD ends it when
 * the pages stop being the allocation's (eviction, destruction), after
 * vdpu383.sys has let go of them. Refused (STATUS_NOT_SUPPORTED) unless
 * UmdVideo and UmdVideoZeroCopy are on, and for an allocation that is not
 * resident. */
typedef struct _MW_ESCAPE_VDEC_EXPORT_DATA {
    mw_u32 Code;                        /* MW_ESCAPE_VDEC_EXPORT */
    mw_u32 hAllocation;                 /* in: D3DKMT allocation handle */
    mw_u64 Token;                       /* out */
    mw_u32 Pages;                       /* out: 4 KiB pages, the whole allocation */
    mw_u32 Reserved;
} MW_ESCAPE_VDEC_EXPORT_DATA;

/* GET_PARAM's values for the UMD, by Panfrost parameter number. */
#define MW_GPU_PARAMS           45
typedef struct _MW_ESCAPE_GPU_INFO_DATA {
    mw_u32 Code;                        /* MW_ESCAPE_GPU_INFO */
    mw_u32 Count;                       /* out: valid entries */
    mw_u64 Value[MW_GPU_PARAMS];        /* out; index = DRM_PANFROST_PARAM_* */
    mw_u64 Valid;                       /* out: bit n = Value[n] is meaningful */
} MW_ESCAPE_GPU_INFO_DATA;

/* A CSF Mali's MW_ESCAPE_GPU_INFO: Value[0] GPU_ID >> 16, [1] its low half,
 * [2] SHADER_PRESENT, and with Valid bit 3 [3] the node ordinal the asking
 * device makes its contexts on (G610Csg 3: dwm's, the desktop node); bit 3
 * clear: node 0. */
#define MW_GPU_INFO_CSF_NODE    3

/* The node a device's contexts go on, from that answer. Entry 3 is a node
 * on a CSF Mali only: a job-manager one has TILER_PRESENT there, always
 * valid and 1 on the G52, and node 1 is the copy node. */
static __inline mw_u32 MwGpuInfoNode(const MW_ESCAPE_GPU_INFO_DATA *D)
{
    if (!(D->Valid & 1u) || MW_GPU_ARCH_MAJOR(D->Value[0]) < MW_GPU_ARCH_CSF ||
        !(D->Valid & ((mw_u64)1 << MW_GPU_INFO_CSF_NODE)))
        return 0;
    return (mw_u32)D->Value[MW_GPU_INFO_CSF_NODE];
}

/* What the user-mode driver does on the CPU and on the GPU, by kind: each
 * process's UMD counts these and hands the KMD what it counted since the
 * last time, about once a second (MW_ESCAPE_UMD); MW_ESCAPE_STATS returns
 * the sums. Bytes are what was copied, uploaded, mapped or presented;
 * Ticks the CPU time the calls took in the UMD (for a GPU copy that is the
 * time to queue it, not the GPU's). */
#define MW_UMD_COPY_GPU         0       /* CopyResource / CopySubresourceRegion as a GPU job */
#define MW_UMD_COPY_CPU         1       /* the same between textures, done on the CPU */
#define MW_UMD_COPY_CPU_BUFFER  2       /* the same between buffers, on the CPU */
#define MW_UMD_UPLOAD           3       /* UpdateSubresource (from application memory) */
#define MW_UMD_MAP_READ         4       /* Map for reading (staging read-back) */
#define MW_UMD_MAP_WRITE        5       /* Map for writing only */
#define MW_UMD_PRESENT_READBACK 6       /* a present read back on the CPU and blitted by the KMD */
#define MW_UMD_PRESENT_DIRECT   7       /* a present of a surface the runtime already has: no copy */
#define MW_UMD_GPU_WAIT         8       /* waits for the GPU to be idle (the shim's wddm_idle) */
#define MW_UMD_BLT              9       /* DXGI pfnBlt calls, which the UMD does not carry out */
#define MW_UMD_RESOLVE          10      /* ResolveSubresource */
#define MW_UMD_SUBMIT           11      /* pfnRenderCb from the Panfrost shim: Calls are renders,
                                         * Bytes the allocation-list entries they carried (not
                                         * bytes), Ticks the CPU time in the call */
#define MW_UMD_KINDS            12

typedef struct _MW_UMD_COUNT {
    mw_u64 Calls, Bytes, Ticks;
} MW_UMD_COUNT;

/* MW_ESCAPE_AFBC: may the UMD make the primary it is about to create
 * compressed (AfbcScanOut, docs/SCANOUT.md). Asked for each one: the answer
 * changes to no for good when something needed a linear one. A KMD that
 * does not know the code refuses it, which is a no as well.
 *
 * The one layout there is, as a DRM modifier: DRM_FORMAT_MOD_ARM_AFBC of
 * 16 x 16 superblocks (1), the colour transform (YTR, bit 4) and sparse
 * payloads (bit 6). Mesa renders it on the Mali-G610, and the RK3588's
 * VOP2 reads it in its Cluster windows. */
#define MW_ESCAPE_AFBC          13
#define MW_AFBC_MODIFIER        0x0800000000000051ull

typedef struct _MW_ESCAPE_AFBC_DATA {
    mw_u32 Code;                        /* MW_ESCAPE_AFBC */
    mw_u32 Allowed;                     /* out */
    mw_u32 Source, Width, Height;       /* in: VidPnSourceId, pixels */
    mw_u32 Pitch;                       /* in: bytes a row of the linear picture */
} MW_ESCAPE_AFBC_DATA;

/* MW_ESCAPE_UMD: in, the UMD's counts since its previous report; out, the
 * switches the KMD's settings give (UmdCopyOnGpu, UmdReadbackOneCopy,
 * UmdMergeSubmit and UmdCopyBatch in Device Parameters, each on
 * unless 0, and UmdGlPresent, off unless 1). */
#define MW_ESCAPE_UMD           7
#define MW_UMD_FLAG_COPY_GPU    0x1     /* copies between textures may run on the GPU */
#define MW_UMD_FLAG_READBACK_1  0x2     /* a read-back present copies once, straight into the surface */
#define MW_UMD_FLAG_MERGE_SUBMIT 0x4    /* UmdMergeSubmit (on unless 0): a batch's vertex/tiler
                                         * chain and the fragment chain Panfrost submits right
                                         * after it go to the KMD as one render with two commands */
#define MW_UMD_FLAG_COPY_BATCH  0x8     /* UmdCopyBatch (on unless 0): a GPU copy is a draw in
                                         * the batches the UMD has open, not two flushes and
                                         * a job of its own (docs/PERF.md, "DWM's copies") */
#define MW_UMD_FLAG_GL_ASYNC    0x10    /* UmdGlPresent (off unless 1): SwapBuffers
                                         * does not wait for the frame (docs/PERF.md, "OpenGL") */
#define MW_UMD_FLAG_STREAM_LINEAR 0x40  /* UmdStreamLinear (on unless 0): a large texture the CPU
                                         * overwrites whole becomes linear at once (docs/dev/PERF.md,
                                         * "Frames from system memory") */
#define MW_UMD_FLAG_UPLOAD_BATCH 0x80   /* UmdUploadBatch (on unless 0): uploads into one compressed
                                         * texture are one batch */
/* UmdHoldBatches (default 8, 0 or 1 off): this many of a device's batches go
 * to the KMD as one render (docs/dev/PERF.md, "Submits"). In dwm.exe, or
 * with UmdHoldScope 2 (HOLD_ALL) in every process. */
#define MW_UMD_FLAG_HOLD(f)     (((f) >> 16) & 0x1Fu)
#define MW_UMD_FLAG_HOLD_SHIFT  16
#define MW_UMD_FLAG_HOLD_ALL    0x200000
/* UmdListNamed (default 1): a render lists the buffers its jobs name, not
 * every live one. 1 in dwm.exe, 2 (LIST_NAMED_ALL) in every process. */
#define MW_UMD_FLAG_LIST_NAMED  0x400000
#define MW_UMD_FLAG_LIST_NAMED_ALL 0x800000
#define MW_UMD_FLAG_CHEAP_BATCH 0x1000000 /* UmdCheapBatches (on unless 0): blits join the batch they draw
                                         * into, whole clears are no draws, shared buffers no sync files */
#define MW_UMD_FLAG_HOLD_RAMP   0x2000000 /* UmdHoldRamp (on unless 0): after a Flush 2 batches go, then 4,
                                         * then UmdHoldBatches */
#define MW_UMD_FLAG_VALID       0x80000000u

/* Why Panfrost ended a batch, 0 to 9, and how renders were put together, by
 * count (the UMD's mali_count.h, MALI_WHY_*). */
#define MW_UMD_WHY_FLUSH        0       /* the application's Flush, a present, the end of a query */
#define MW_UMD_WHY_QUERY        1       /* a query's result asked for */
#define MW_UMD_WHY_COPY         2       /* a copy or blit that is not part of the open batches */
#define MW_UMD_WHY_UPLOAD       3       /* an upload into a compressed texture */
#define MW_UMD_WHY_MAP          4       /* the CPU reads or writes what the batch uses */
#define MW_UMD_WHY_READ         5       /* another batch reads what this one draws */
#define MW_UMD_WHY_WRITE        6       /* another batch draws into what this one uses */
#define MW_UMD_WHY_SLOTS        7       /* too many batches open */
#define MW_UMD_WHY_STATE        8       /* too many draws, or a state a batch has once */
#define MW_UMD_WHY_OTHER        9
#define MW_UMD_WHY_ALONG        10      /* batches that went along in another's render */
#define MW_UMD_WHY_FULL         11      /* held batches sent: enough of them */
#define MW_UMD_WHY_KICK         12      /* ... a Flush */
#define MW_UMD_WHY_WAIT         13      /* ... a wait for the GPU */
#define MW_UMD_WHY_RUNTIME      14      /* ... a call of the runtime's */
#define MW_UMD_WHYS             16

typedef struct _MW_ESCAPE_UMD_DATA {
    mw_u32 Code;                        /* MW_ESCAPE_UMD */
    mw_u32 Flags;                       /* out: MW_UMD_FLAG_* */
    MW_UMD_COUNT Delta[MW_UMD_KINDS];   /* in */
    mw_u32 Why[MW_UMD_WHYS];            /* in; not there from an older UMD */
} MW_ESCAPE_UMD_DATA;
#define MW_ESCAPE_UMD_V1_SIZE   (2 * sizeof(mw_u32) + MW_UMD_KINDS * sizeof(MW_UMD_COUNT))

#define MW_UMD_PROCS            12
typedef struct _MW_UMD_PROC {
    mw_u32 Pid, Reports;
    MW_UMD_COUNT Count[MW_UMD_KINDS];
} MW_UMD_PROC;

/* What the UMD may offer, from the KMD: the answer to the UMD's
 * KMTQAITYPE_UMDRIVERPRIVATE query (pfnQueryAdapterInfoCb at
 * OpenAdapter10_2, before there is a device to escape through). The KMD
 * fills it from DWORD settings in Device Parameters, so each step of the
 * D3D11 work (docs/D3D11-UMD.md) can be turned back without reinstalling.
 * A KMD that refuses the query means: Ddi 100, as before it existed.
 * Fields are only ever added at the end; Size says how many there are. */
#define MW_UMD_INFO_MAGIC       0x3149574Du     /* 'MWI1' */
#define MW_UMD_DDI_D3D10_0      100     /* what the UMD always offered: feature level 10_0 */
#define MW_UMD_DDI_D3D10_1      101     /* the D3D10.1 DDI: feature level 10_1, ANGLE's ES 3.0 */
#define MW_UMD_DDI_D3D11_0      110
#define MW_UMD_DDI_D3D11_1      111
#define MW_UMD_NO_NODE          0xFFFFFFFFu

typedef struct _MW_UMD_ADAPTER_INFO {
    mw_u32 Magic;                       /* MW_UMD_INFO_MAGIC */
    mw_u32 Size;                        /* bytes filled in */
    mw_u32 Ddi;                         /* UmdDdi: the highest DDI, MW_UMD_DDI_* (default 101) */
    mw_u32 FeatureLevel;                /* UmdFeatureLevel: a D3D_FEATURE_LEVEL (default 0xa000) */
    mw_u32 Dxgi12;                      /* UmdDxgi12: the DXGI 1.2 DDI and flip model (default 0) */
    mw_u32 Video;                       /* UmdVideo: 0 none, 1 video DDI without profiles, 2 with,
                                         * 3 2 in every process (default 0); with it nonzero,
                                         * the decoder's switches above it (MW_UMD_VIDEO_*) */
    mw_u32 DecodeNode;                  /* node ordinal of the VIDEO_DECODE engine, MW_UMD_NO_NODE none */
    mw_u32 VirtualMode;                 /* 1: WDDM 2.x with GPU virtual addressing (D3DWDDM2_0 DDI) */
    mw_u32 KmdBuild;                    /* the CI run that built the KMD (MW_BUILD) */
    mw_u32 Msaa;                        /* UmdMsaa: 0 none; 1 every format Panfrost renders
                                         * at 4x is a multisample render target at 1x and 4x,
                                         * in the browsers and d3dprobe only (ANGLE then
                                         * uses 1x, which Skia needs); 2 the same in every
                                         * process; 4 and 5 as 1 and 2 (default 1) */
    mw_u32 Redirect;                    /* UmdRedirect, MW_UMD_REDIRECT_*: which processes
                                         * get DXGI redirection by default (Mesa patch
                                         * 0077); 0 from a KMD that predates it */
    mw_u32 ReportFl11;                  /* UmdReportFL11: 1 the Chromium GPU process
                                         * (msedge.exe, chrome.exe, msedgewebview2.exe
                                         * with --type=gpu-process) gets the D3D11.1
                                         * DDI at feature level 11_0, without hull,
                                         * domain or compute shaders (Mesa patch 0080,
                                         * docs/CHROMIUM-VIDEO.md C1); 0 nothing
                                         * changes (default 0) */
    mw_u32 Primary10;                   /* Hdmi10Bit 1 on the RK3576: 1 maliwddm scans
                                         * out A2B10G10R10 primaries, so the UMD makes
                                         * an R10G10B10A2 swap chain's buffers the
                                         * primaries (Mesa patch 0130); 0 as before */
    mw_u32 Reserved[1];                 /* taken from the front */
    mw_u32 Fixes;                       /* UmdD3D11Fixes, a mask: 1 queries, 2 format
                                         * answers and ClearView, 4 shader model 5
                                         * instructions in every stage, 8 buffers and
                                         * unordered access views in draws, 16 feature
                                         * level 11_0 for applications, 32 compute
                                         * shaders by way of SPIR-V, 64 what else 11_0
                                         * requires, 128 geometry, hull and domain
                                         * shaders in a build that has them (Mesa
                                         * patches 0141 to 0144, 0150 and 0151,
                                         * docs/dev/D3D11-FL11.md); 0 none. Default 111
                                         * on the RK3588, 0 elsewhere */
    mw_u32 Compute;                     /* UmdCompute: 1 compute shaders and unordered
                                         * access views where the UMD offers 11_0, and
                                         * 11_0 for cstest.exe, the test of them (Mesa
                                         * patch 0124, docs/dev/D3D11-FL11.md); 0
                                         * none. Not set: 1 where Fixes needs it on
                                         * the RK3588, else 0 */
} MW_UMD_ADAPTER_INFO;
/* The UMD reads 16 words and the last two by number (Mesa patches 0124 and
 * 0141, Adapter.cpp); adapter.c checks where they are. */
typedef char mw_umd_info_size[sizeof(MW_UMD_ADAPTER_INFO) == 16 * sizeof(mw_u32) ? 1 : -1];
/* MW_UMD_ADAPTER_INFO.Fixes: all of them, and those ignored without Compute. */
#define MW_UMD_FIX_ALL              0xFFu
#define MW_UMD_FIX_NEED_COMPUTE     0xF8u

/* MW_UMD_ADAPTER_INFO.Video: UmdVideo in the low byte; when it is not 0
 * the KMD adds, from Device Parameters (Mesa patch 0081, Video.cpp):
 * UmdVideoCodecs, which decoder profiles (bit 0 H.264, 1 HEVC Main, 2 VP9
 * profile 0, 3 AV1 Main; 0 or absent: all four); UmdAv1Synth, how AV1
 * tiles are wrapped for the decoder (0 a tile group OBU, 1 a frame OBU);
 * UmdVp9Mpp, VP9 frame context handling (0 the specification's, 1-3
 * MPP's, V383_VP9_OPT_*); UmdVideoZeroCopy 0, MW_UMD_VIDEO_NO_ZERO_COPY.
 * A UMD that predates them offers no video at all when any is set. */
#define MW_UMD_VIDEO_LEVEL(v)       ((v) & 0xFFu)
#define MW_UMD_VIDEO_CODECS(v)      (((v) >> 8) & 0xFFu)
#define MW_UMD_VIDEO_AV1_SYNTH(v)   (((v) >> 16) & 1u)
#define MW_UMD_VIDEO_VP9_MPP(v)     (((v) >> 18) & 3u)
/* UmdVideoZeroCopy 0 (default 1): the decoder's pictures are copied into
 * the application's texture by the CPU, as before zero copy (V3b). */
#define MW_UMD_VIDEO_NO_ZERO_COPY   (1u << 20)
/* UmdVideoAsync 1 (default 0, RK3588 1): H.264 and HEVC pictures decoded into the
 * application's texture are queued to a worker thread (video/vdec.c,
 * Mesa patch 0106) instead of waited for one by one. */
#define MW_UMD_VIDEO_ASYNC          (1u << 21)
/* UmdVideo10Bit 1 (default 0): HEVC Main 10 and VP9 profile 2 with P010
 * output, on the RK3576 AV1 Main too, the NV15 pictures unpacked into P010
 * by the UMD (video/vdec.c, Mesa patch 0108); on the RK3588 AV1 Main with
 * P010 output on the AV1 decoder, which writes P010 itself (Mesa patch
 * 0109). */
#define MW_UMD_VIDEO_10BIT          (1u << 22)
/* UmdVideoProcessor 1 (default 0): the D3D11 video processor of
 * VideoBlit.cpp (Mesa patch 0176): NV12 and P010 out, streams blended,
 * quarter turns, bob, 10-bit levels and chroma positions exact. */
#define MW_UMD_VIDEO_PROCESSOR      (1u << 23)
/* UmdVideoAv1ZeroCopy 1 or 2 (default 0), RK3588 only: its AV1 decoder
 * writes 8 and 10-bit pictures into the application's texture, 2 also when
 * that has fewer rows than the picture rounded up to 16 (Chromium's 1080);
 * vdec.h vdec_options.av1_zero_copy (Mesa patch 0402). */
#define MW_UMD_VIDEO_AV1_ZERO_COPY(v)   (((v) >> 24) & 3u)
/* UmdVideoLarge 1 or 2 (default 0): pictures beyond 4096x2304. 1: what the
 * chip is said to decode, upright 4K pictures included; 2: on the RK3576
 * also H.264 beyond 4096x2304, which nobody promises there. With either,
 * UmdVideo 2 also reaches WWAHost.exe (vdec.h vdec_size_offered, Mesa patch
 * 0403). */
#define MW_UMD_VIDEO_LARGE(v)       (((v) >> 26) & 3u)

/* MW_UMD_ADAPTER_INFO.Redirect. The files C:\mali\redirect and
 * C:\mali\noredirect still win over it in the UMD. */
#define MW_UMD_REDIRECT_UNSAID  0       /* an older KMD: the UMD keeps patch 0076's default */
#define MW_UMD_REDIRECT_NONE    1       /* no process */
#define MW_UMD_REDIRECT_BROWSERS 2      /* msedge, chrome, msedgewebview2, d3dprobe (the default at 1.3) */
#define MW_UMD_REDIRECT_ALL     3       /* every process (the default at WDDM 2.x) */

/* The KMD's counters, for tests and bring-up. */
typedef struct _MW_ESCAPE_STATS_DATA {
    mw_u32 Code;                        /* MW_ESCAPE_STATS */
    mw_u32 GpuUp;
    mw_u32 Renders, Presents, Submits;
    mw_u32 LastSubmittedFence, LastCompletedFence;
    mw_u32 Queued, Running;
    mw_u32 JobsDone, JobsFailed, JobsTimedOut;
    mw_u32 LastJsStatus, LastFaultStatus;
    mw_u32 Irqs, Resets;
    mw_u64 LastFaultAddress;
    /* BuildPagingBuffer: calls by DXGK_BUILDPAGINGBUFFER_OPERATION (0-15),
     * and the last aperture map. */
    mw_u32 PagingOps[16];
    mw_u32 Maps, MapFails, Unmaps, LastMapPages, LastMapStatus, Allocations;
    mw_u64 LastMapVa, LastAllocVa;
    /* What VidMm handed DxgkDdiPatch: the allocation list of the last
     * patched DMA buffer, first entry. */
    mw_u32 Patches, PatchAllocations, PatchPatchLocations, PatchSegment0;
    mw_u64 PatchAddress0;
    /* Presents carried out on the CPU, and skipped (no pages known). */
    mw_u32 PresentBlts, PresentFills, PresentSkips;
    mw_u32 PresentGone;                 /* dropped: an allocation was destroyed before the submission */
    /* Emulated vsyncs, flips (SetVidPnSourceAddress), and flips whose
     * primary was copied to the framebuffer or could not be. */
    mw_u32 Vsyncs, Flips, FlipCopies, FlipCopySkips;
    /* Where the time goes, summed since the driver started, in ticks of the
     * performance counter (PerfHz a second; 0 from a driver without these).
     * Two readings a few seconds apart give the cost per flip, per job and
     * per vsync in between (m5test perf). The Max values are microseconds,
     * since the start. */
    mw_u64 PerfHz;
    mw_u64 FlipCopyTicks;               /* copying a primary to the framebuffer */
    mw_u64 FlipWaitTicks;               /* SetVidPnSourceAddress to the vsync that showed it */
    mw_u64 JobTicks;                    /* a job chain on the GPU, start to collected */
    mw_u64 PresentBltTicks;             /* blt and fill presents on the CPU */
    mw_u64 VsyncTicks;                  /* between emulated vsyncs; with Vsyncs, the period */
    mw_u32 FlipCopyMaxUs, FlipWaitMaxUs, JobMaxUs, VsyncGapMaxUs;
    /* Flips that arrived while a job chain was running or queued. */
    mw_u32 FlipsWhileBusy, Reserved1;
    /* Preemption (setting TimeSlice; 0 from a driver without it, or with
     * it off). Counts since the driver started. */
    mw_u32 TimeSliceMs;                 /* the setting in effect; 0 off */
    mw_u32 PreemptRequests;             /* DxgkDdiPreemptCommand calls acted on */
    mw_u32 PreemptIdle;                 /* of those, nothing was on the GPU: reported at once */
    mw_u32 PreemptOverlap;              /* a request came while one was still waiting */
    mw_u32 PreemptDropped;              /* submissions handed back to the scheduler */
    mw_u32 SoftStops;                   /* soft-stops written */
    mw_u32 StopsTaken;                  /* of those, the chain stopped (STOPPED, tail saved) */
    mw_u32 StopsRacedDone;              /* of those, the chain finished first */
    mw_u32 StopsAtBoundary;             /* preempted between chains, nothing stopped */
    mw_u32 StopSlow;                    /* a soft-stop not taken within 100 ms */
    mw_u32 Resumes;                     /* resubmissions recognised and continued */
    mw_u32 ResumeMismatch;              /* a saved point whose next submission differed */
    mw_u32 ResumeLost;                  /* a partly run submission with nowhere to save it */
    mw_u32 StopBadTail;                 /* STOPPED with a zero tail, or tail != head */
    mw_u32 StopUnasked;                 /* STOPPED without a stop asked for */
    mw_u32 PreemptMaxUs;                /* request to DMA_PREEMPTED, longest */
    mw_u64 PreemptTicks;                /* request to DMA_PREEMPTED, summed */
    /* Submission to its first chain starting: all submissions with jobs,
     * and those that arrived while another context's chain was running. */
    mw_u64 WaitTicks;
    mw_u32 WaitCount, WaitMaxUs;
    mw_u32 WaitOtherCount, WaitOtherMaxUs;
    /* How flips reach the screen (0 from a driver without these). A flip
     * is scanned out (the VOP2 is pointed at the primary, no pixel is
     * copied) or left to the copy thread, which copies it into the
     * firmware framebuffer, turned if it has to be. */
    mw_u32 ScanState;                   /* 1 on, 2 translating, 4 a primary shown, 8 set up, 16 ScanOut setting on */
    mw_u32 FlipsScanned;                /* flips scanned out at SetVidPnSourceAddress: copies avoided */
    mw_u32 FlipsRotCopied;              /* of FlipCopies, those turned on the CPU */
    mw_u32 WhyScanOff;                  /* flips not scanned out: scan-out off or not translating */
    mw_u32 WhyNotMapped;                /* ... the primary has no VOP2 address (size, slot, not resident) */
    mw_u32 WhyRotated;                  /* ... the driver has to turn it (a primary of the turned size) */
    mw_u32 WhyInvisible;                /* ... the source was invisible (display off) */
    mw_u32 ScanAutoOff;                 /* times an IOMMU fault turned scan-out off */
    mw_u32 ScanFaults, ScanFaultAddr;   /* IOMMU faults seen, the last address */
    mw_u32 FlipIntervals, FlipIntervalMaxUs;    /* gaps between flips: their count, the longest */
    mw_u32 FlipShows, FlipShowMaxUs;    /* flips a vsync reported shown; flip to that vsync, longest */
    mw_u32 FlipCallMaxUs;               /* the longest SetVidPnSourceAddress */
    mw_u32 LastPath;                    /* the last flip shown: 1 scanned out, 2 copied, 3 copied and turned */
    mw_u64 FlipIntervalTicks;           /* between flips, summed: with FlipIntervals, the flip rate */
    mw_u64 FlipShowTicks;               /* flip to the vsync that reported it, summed, either path */
    mw_u64 FlipCallTicks;               /* inside SetVidPnSourceAddress, summed over Flips */
    mw_u64 CopyBytesAvoided;            /* bytes the scanned-out flips did not copy */
    /* Blt presents carried out on the CPU (PresentBlts): the bytes copied. */
    mw_u64 PresentBltBytes;
    /* What the user-mode drivers reported (MW_ESCAPE_UMD), summed over
     * every process, and by process: UmdProc has up to MW_UMD_PROCS of the
     * processes that reported most recently. Ticks are of the performance
     * counter (PerfHz). */
    mw_u32 UmdReports;                  /* escapes received */
    mw_u32 UmdFlags;                    /* MW_UMD_FLAG_* the KMD hands out now */
    MW_UMD_COUNT Umd[MW_UMD_KINDS];
    MW_UMD_PROC UmdProc[MW_UMD_PROCS];
    mw_u32 UmdWhy[MW_UMD_PROCS][MW_UMD_WHYS];   /* MW_UMD_WHY_*, by UmdProc's entries */
} MW_ESCAPE_STATS_DATA;

/* GPU memory: what is allocated, what VidMm has made resident, and by which
 * process (m5test mem). A process is the one that was current when the
 * allocation was created: for a UMD's allocations, the process the UMD is
 * loaded in. Up to MW_MEM_PROCS processes; allocations made by any others
 * are counted in the totals and in NoSlot. A process's entry is reused once
 * it holds nothing, so an exited process with Count 0 may be gone. */
#define MW_ESCAPE_MEMORY        5
#define MW_ESCAPE_GPUCLK        6

/* The GPU's clock (RK3576: clk_gpu_src_pre, CRU_CLKSEL_CON165).
 * Parent: 0 GPLL (1188 MHz), 1 CPLL (1000 MHz), 3 SPLL (702 MHz); Div 1 to
 * 32. At most 600 MHz unless the setting GpuClkHigh allows more and the
 * supply meets the operating point (adapter.c, GpuClkWrite).
 * Mode: 0 report only; 1 set now; 2 set now and at every start; 3 forget
 * the stored setting (from the next start: 702 MHz when GpuClkHigh is on
 * and allows it, else 594 MHz).
 * A caller may send only the first six fields (MW_ESCAPE_GPUCLK_V1_SIZE). */
typedef struct _MW_ESCAPE_GPUCLK_DATA {
    mw_u32 Code;                        /* MW_ESCAPE_GPUCLK */
    mw_u32 Mode;
    mw_u32 Parent, Div;
    mw_u32 Applied;                     /* what this driver last wrote, or 0: (Parent << 8) | Div */
    mw_u32 Stored;                      /* the setting kept for the next start, same form, or 0 */
    mw_u32 High;                        /* GpuClkHigh this start: 0 off, 1 mainline OPPs, 2 vendor slowest (not set: 1 when the firmware's rail is >= 775 mV) */
    mw_u32 RailUv;                      /* the supply the checks use, 0 unknown */
    mw_u32 RailSource;                  /* 1 firmware, 2 GpuRailUv, 3 both; 0x100: not a plain RK3576; 0x200: High is the default, GpuClkHigh not set */
    mw_u32 AllowedHz;                   /* the highest operating point allowed now */
    mw_u32 NeedUv702;                   /* what 702 MHz (SPLL / 1) needs, 0 with High 0 */
    mw_u32 Fallbacks;                   /* clocks dropped to 594 MHz by a job fault */
    /* The temperature fallback (thermal_calc.h), with GpuClkHigh on. */
    mw_u32 ThermalGuard;                /* 1: the TSADC is read once a second */
    mw_u32 ThermalHeld;                 /* 1: held at 594 MHz, hotter GPU channel was >= 85 C, not yet < 75 C */
    mw_s32 ThermalMilliC;               /* the hotter of channels 3 and 5 at the last reading, no OTP trim */
    mw_u32 ThermalDrops;                /* times held for heat */
    mw_u32 ThermalRestores;             /* times the clock asked for came back */
    mw_u32 Wanted;                      /* the clock above 600 MHz asked for, (Parent << 8) | Div, or 0 */
    /* The switch between job chains and the fault policy (gpuclk_calc.h,
     * thermal_calc.h). */
    mw_u32 ThrottleReason;              /* 0 none, 1 thermal, 2 faults (locked at 594 MHz until restart) */
    mw_u32 HighFaults;                  /* job faults, timeouts and TDRs while above 600 MHz */
    mw_u32 RestoreHoldSec;              /* the time below 75 C before the clock comes back */
    mw_u32 CoolForSec;                  /* below 75 C for this long now, while held */
    mw_u32 Switches;                    /* clock changes written, each between two job chains */
    mw_u32 Deferred;                    /* of those, how many waited for a running chain to end */
} MW_ESCAPE_GPUCLK_DATA;
#define MW_ESCAPE_GPUCLK_V1_SIZE  24
#define MW_ESCAPE_GPUCLK_V2_SIZE  48
#define MW_ESCAPE_GPUCLK_V3_SIZE  72    /* through Wanted; after it all of the struct */
typedef char mw_escape_gpuclk_v3[sizeof(MW_ESCAPE_GPUCLK_DATA) == MW_ESCAPE_GPUCLK_V3_SIZE + 6 * sizeof(mw_u32) ? 1 : -1];
#define MW_MEM_PROCS            64

typedef struct _MW_MEM_PROC {
    mw_u32 Pid;
    mw_u32 Count;                       /* allocations it holds now */
    mw_u32 Creates;                     /* allocations it has made */
    mw_u32 ResidentCount;
    mw_u64 Bytes;                       /* bytes it holds now */
    mw_u64 ResidentBytes;               /* of those, mapped for the GPU now */
    mw_u64 PeakBytes;
} MW_MEM_PROC;

typedef struct _MW_ESCAPE_MEMORY_DATA {
    mw_u32 Code;                        /* MW_ESCAPE_MEMORY */
    mw_u32 Procs;                       /* out: entries of Proc in use */
    mw_u64 Bytes, PeakBytes;            /* allocated now, and the most ever */
    mw_u64 ResidentBytes;               /* mapped at their GPU address now */
    mw_u64 SegmentSize;                 /* the aperture segment's size */
    mw_u32 Count, ResidentCount;
    mw_u32 Creates, Destroys, CreateFails, NoSlot;
    MW_MEM_PROC Proc[MW_MEM_PROCS];
} MW_ESCAPE_MEMORY_DATA;

/* What a process's user-mode driver holds GPU memory for, as it says itself
 * (win32-compat/malikm_drm.c, about once a second while it submits): m5test
 * mem prints it. MW_MEM_PROC has what the KMD holds for the process; what
 * that has more than the sum here, dxgkrnl has been given back and has not
 * destroyed yet. Put 1 stores the caller's Now, and may end after it; Put 0
 * reads the last of every process. */
#define MW_ESCAPE_UMDMEM        14
#define MW_UMDMEM_CACHE         0       /* in Panfrost's BO cache, no one's */
#define MW_UMDMEM_BATCH         1       /* the batches' own pools */
#define MW_UMDMEM_SMALL         2       /* others below 1 MiB */
#define MW_UMDMEM_BIG           3       /* others of 1 MiB and more: textures, large buffers */
#define MW_UMDMEM_RUNTIME       4       /* shared surfaces and primaries, the runtime's allocations */
#define MW_UMDMEM_CLOSED        5       /* closed, waiting to be destroyed */
#define MW_UMDMEM_KINDS         6
typedef struct _MW_UMDMEM {
    mw_u64 Bytes[MW_UMDMEM_KINDS];
    mw_u32 Count[MW_UMDMEM_KINDS];
    mw_u32 SizeCount, Devices;          /* the BIG and CACHE buffers of Size; kernel devices */
    mw_u64 Size;                        /* the size of 1 MiB and more most of them have */
    mw_u64 TexBytes;                    /* textures of 1 MiB and more the application has now */
    mw_u32 Tex, TexMade;                /* how many, and how many it ever made */
    mw_u32 FetchHit, FetchBusy, FetchNone;      /* the BO cache asked for 1 MiB and more */
    mw_u32 Closed, Freed, FreeFails;    /* allocations closed; destroyed; destroys refused */
    mw_u32 Pending, PendingMax;         /* submissions not known done, now and the most ever */
    mw_u32 RingFull;                    /* a submission's event dropped for want of room */
    mw_u32 FlushFlags;                  /* every flag Flush came with (D3D11.1) */
    /* Calls of the Direct3D runtime: DestroyResource, all and for textures
     * of 1 MiB and more; of shader resource and render target views; Flush;
     * QueryGetData; and pfnPerformAmortizedProcessingCb, the driver's. */
    mw_u32 DestroyRes, DestroyBig, DestroySrv, DestroyRtv, Flushes, QueryData, Amortized;
    mw_u32 NoRoom;                      /* buffers refused because the segment was full */
} MW_UMDMEM;
#define MW_UMDMEM_PROCS         16
typedef struct _MW_UMDMEM_PROC {
    mw_u32 Pid, Reports;
    MW_UMDMEM Mem;
} MW_UMDMEM_PROC;
typedef struct _MW_ESCAPE_UMDMEM_DATA {
    mw_u32 Code;                        /* MW_ESCAPE_UMDMEM */
    mw_u32 Put;
    MW_UMDMEM Now;
    mw_u32 Procs, Reserved;             /* out: entries of Proc in use */
    MW_UMDMEM_PROC Proc[MW_UMDMEM_PROCS];
} MW_ESCAPE_UMDMEM_DATA;
#define MW_ESCAPE_UMDMEM_PUT_SIZE (2 * sizeof(mw_u32) + sizeof(MW_UMDMEM))
typedef char mw_umdmem_size[sizeof(MW_UMDMEM) == 176 ? 1 : -1];

/* Where the time goes, in more detail than MW_ESCAPE_STATS (m5test prof,
 * docs/PERF.md). Everything is a running total since the driver started:
 * two readings a few seconds apart give rates and averages. Ticks are of
 * the performance counter, PerfHz a second, Now the counter at the
 * reading. Each Max is the longest since the start.
 *
 * Histograms: bucket b counts durations of 2^b to 2^(b+1) - 1 us (bucket 0
 * also counts 0 us, the last one everything longer). */
#define MW_ESCAPE_PERF          0x20
#define MW_PERF_VERSION         1
#define MW_PERF_BUCKETS         20
#define MW_PERF_RING            128

/* The DDIs timed, by index into Ddi[]: CPU time inside the driver's own
 * function, from entry to return, whatever dxgkrnl does around it. */
#define MW_DDI_RENDER           0
#define MW_DDI_PRESENT          1
#define MW_DDI_SUBMIT           2       /* SubmitCommand, including a blt present done there */
#define MW_DDI_PAGING           3       /* BuildPagingBuffer: GPU page tables written here */
#define MW_DDI_PATCH            4
#define MW_DDI_CREATE_ALLOC     5
#define MW_DDI_DESTROY_ALLOC    6
#define MW_DDI_OPEN_ALLOC       7
#define MW_DDI_ESCAPE           8       /* includes the UMD's reports and its fence polls */
#define MW_DDI_SET_SOURCE       9       /* SetVidPnSourceAddress, a flip */
#define MW_DDI_ISR              10      /* the interrupt routine, at DIRQL, claimed or not */
#define MW_DDI_DPC              11
#define MW_PERF_DDIS            12

typedef struct _MW_PERF_TIME {
    mw_u64 Calls, Ticks, MaxTicks;
} MW_PERF_TIME;

/* One job chain as it ran, newest last (RingNext - 1). */
#define MW_PERF_JOB_FAILED      0x100   /* faulted or timed out; the low byte is JS_STATUS */
#define MW_PERF_JOB_STOPPED     0x200   /* soft-stopped, to be resumed */
#define MW_PERF_JOB_BY_POLL     0x400   /* collected by the poll timer, not the interrupt */
#define MW_PERF_JOB_SECOND      0x800   /* not the first chain of its submission */
typedef struct _MW_PERF_JOB {
    mw_u32 Fence;                       /* the submission's fence */
    mw_u32 SlotFlags;                   /* slot (0 fragment, 1 vertex/tiler/compute) << 16 | MW_PERF_JOB_* | JS_STATUS */
    mw_u64 SubmitTick;                  /* SubmitCommand of its submission */
    mw_u64 StartTick;                   /* written to JS_COMMAND_NEXT */
    mw_u64 EndTick;                     /* collected */
} MW_PERF_JOB;

typedef struct _MW_ESCAPE_PERF_DATA {
    mw_u32 Code;                        /* MW_ESCAPE_PERF */
    mw_u32 Version;                     /* out: MW_PERF_VERSION */
    mw_u64 PerfHz, Now;
    MW_PERF_TIME Ddi[MW_PERF_DDIS];
    /* Renders: allocation-list entries and commands they carried. */
    mw_u64 RenderAllocs, RenderCmds;
    mw_u32 RenderAllocsMax, RenderCmdsMax;
    /* Aperture maps: pages written into the GPU page tables. */
    mw_u64 MapPages;
    /* Job chains by slot: 0 fragment, 1 vertex/tiler/compute. On the GPU
     * one at a time, so their ticks over the interval are its busy time. */
    mw_u64 SlotJobs[2], SlotTicks[2], SlotMaxTicks[2];
    mw_u32 SlotHist[2][MW_PERF_BUCKETS];
    /* Submissions with jobs, SubmitCommand to DMA_COMPLETED. */
    mw_u64 FenceCount, FenceTicks, FenceMaxTicks;
    mw_u32 FenceHist[MW_PERF_BUCKETS];
    /* Bubbles: a chain whose submission was already queued when the chain
     * before it ended; the time from that end to its start. This is the
     * driver's own latency (interrupt or poll, then the start). */
    mw_u64 GapCount, GapTicks, GapMaxTicks;
    mw_u32 GapHist[MW_PERF_BUCKETS];
    /* Who collected finished chains, and the poll timer's runs. */
    mw_u32 ReapIsr, ReapPoll, PollRuns, PollMs;
    /* A completion noticed (DMA_COMPLETED) to the DPC that tells dxgkrnl. */
    mw_u64 DpcCount, DpcTicks, DpcMaxTicks;
    /* Submissions already queued in the driver when one arrived, summed. */
    mw_u64 QueueDepthSum;
    mw_u32 QueueDepthMax, Submissions;
    /* The GPU clock as the CRU says now: CRU_CLKSEL_CON165, raw (mux
     * [7:5] 0 GPLL, 1 CPLL, 2 AUPLL, 3 SPLL; divider - 1 in [4:0]), and the
     * rate it gives with GPLL 1188, CPLL 1000 and SPLL 702 MHz; 0 when the
     * parent's rate is not known here. ~0 for both: not read. */
    mw_u32 ClkSel165, GpuHz;
    /* TSADC channels 0-5 (0 centre, 1 big cores, 2 little cores, 3 GPU by
     * the TRM, 4 NPU, 5 DDR): the raw 9-bit codes and the temperature in
     * millidegrees C by mainline's table, WITHOUT the per-chip OTP trim
     * (a few degrees). Read only with the setting PerfTemp 1; TempValid 0
     * otherwise, or when a code is not a temperature. Also read without
     * PerfTemp once the CRU says the TSADC runs (adapter.c, TsadcMapIfRunning). */
    mw_u32 TempValid;                   /* bit n: channel n read and in the table */
    mw_u32 TsadcCode[6];
    mw_s32 TempMilliC[6];
    mw_u32 GpuClkThermalDrops;          /* was Reserved0: times the GPU clock was held at 594 MHz for heat */
    /* The last MW_PERF_RING chains: RingNext chains have been recorded
     * since the start; the newest is Ring[(RingNext - 1) % MW_PERF_RING]. */
    mw_u32 RingNext, Reserved1;
    MW_PERF_JOB Ring[MW_PERF_RING];
} MW_ESCAPE_PERF_DATA;
