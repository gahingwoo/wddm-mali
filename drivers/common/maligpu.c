// SPDX-License-Identifier: GPL-2.0
/*
 * The Mali-G52 itself: see maligpu.h. Moved out of drivers/malikm/gpu.c
 * unchanged in behaviour, so the WDDM driver can share it.
 */
#include "maligpu.h"
#include "memcount.h"

volatile LONG64 MkPagesLive;
volatile LONG MkMapsLive;

/* Poll (reg & mask) == want, 10 us apart, for up to Us microseconds. */
static BOOLEAN Poll(MK_GPU *Gpu, ULONG Off, ULONG Mask, ULONG Want, ULONG Us)
{
    for (ULONG i = 0; i <= Us / 10; i++) {
        if ((MK_RD(Gpu, Off) & Mask) == Want)
            return TRUE;
        KeStallExecutionProcessor(10);
    }
    return FALSE;
}

/* ---- power-up ---- */

enum { STEP_PMU = 1, STEP_ID, STEP_RESET, STEP_POWER, STEP_MMU, STEP_READY };

/* The firmware powers PD_GPU and sets its clock. A GPU access while the
 * domain is off or its bus is idle is an SError, so look before touching:
 * the SoC's PMU, as its row in malisoc.c describes it. */
static BOOLEAN PmuSaysGpuIsOn(const MK_SOC *Soc)
{
    return MkSocGpuPowered(Soc);
}

static void ReadFeatures(MK_GPU *Gpu)
{
    GPU_FEATURES *f = &Gpu->F;
    ULONG id = MK_RD(Gpu, GPU_ID);

    f->Id = id >> 16;
    f->Revision = id & 0xffff;
    f->L2Features = MK_RD(Gpu, GPU_L2_FEATURES);
    f->CoreFeatures = MK_RD(Gpu, GPU_CORE_FEATURES);
    f->TilerFeatures = MK_RD(Gpu, GPU_TILER_FEATURES);
    f->MemFeatures = MK_RD(Gpu, GPU_MEM_FEATURES);
    f->MmuFeatures = MK_RD(Gpu, GPU_MMU_FEATURES);
    f->ThreadFeatures = MK_RD(Gpu, GPU_THREAD_FEATURES);
    f->MaxThreads = MK_RD(Gpu, GPU_THREAD_MAX_THREADS);
    f->MaxWorkgroupSize = MK_RD(Gpu, GPU_THREAD_MAX_WORKGROUP_SIZE);
    f->MaxBarrierSize = MK_RD(Gpu, GPU_THREAD_MAX_BARRIER_SIZE);
    f->CoherencyFeatures = MK_RD(Gpu, GPU_COHERENCY_FEATURES);   /* G52 has COHERENCY_REG */
    f->AfbcFeatures = MK_RD(Gpu, GPU_AFBC_FEATURES);
    for (ULONG i = 0; i < 4; i++)
        f->TextureFeatures[i] = MK_RD(Gpu, GPU_TEXTURE_FEATURES(i));
    f->AsPresent = MK_RD(Gpu, GPU_AS_PRESENT);
    f->JsPresent = MK_RD(Gpu, GPU_JS_PRESENT);
    for (ULONG i = 0; i < 16; i++)
        if (f->JsPresent & (1u << i))
            f->JsFeatures[i] = MK_RD(Gpu, GPU_JS_FEATURES(i));
    f->ShaderPresent = MK_RD(Gpu, GPU_SHADER_PRESENT_LO) | ((ULONG64)MK_RD(Gpu, GPU_SHADER_PRESENT_HI) << 32);
    f->TilerPresent = MK_RD(Gpu, GPU_TILER_PRESENT_LO) | ((ULONG64)MK_RD(Gpu, GPU_TILER_PRESENT_HI) << 32);
    f->L2Present = MK_RD(Gpu, GPU_L2_PRESENT_LO) | ((ULONG64)MK_RD(Gpu, GPU_L2_PRESENT_HI) << 32);
    f->StackPresent = MK_RD(Gpu, GPU_STACK_PRESENT_LO) | ((ULONG64)MK_RD(Gpu, GPU_STACK_PRESENT_HI) << 32);
    f->ThreadTlsAlloc = MK_RD(Gpu, GPU_THREAD_TLS_ALLOC);
    f->NrCoreGroups = 0;
    for (ULONG64 m = f->L2Present; m != 0; m &= m - 1)
        f->NrCoreGroups++;
}

static BOOLEAN SoftReset(MK_GPU *Gpu)
{
    MK_WR(Gpu, GPU_INT_MASK, 0);
    MK_WR(Gpu, GPU_INT_CLEAR, GPU_IRQ_RESET_COMPLETED);
    MK_WR(Gpu, GPU_CMD, GPU_CMD_SOFT_RESET);
    if (!Poll(Gpu, GPU_INT_RAWSTAT, GPU_IRQ_RESET_COMPLETED, GPU_IRQ_RESET_COMPLETED, 10000)) {
        MK_WR(Gpu, GPU_CMD, GPU_CMD_HARD_RESET);
        if (!Poll(Gpu, GPU_INT_RAWSTAT, GPU_IRQ_RESET_COMPLETED, GPU_IRQ_RESET_COMPLETED, 10000))
            return FALSE;
    }
    MK_WR(Gpu, GPU_INT_CLEAR, 0xffffffff);
    MK_WR(Gpu, GPU_INT_MASK, GPU_IRQ_FAULT | GPU_IRQ_MULTIPLE_FAULT);
    return TRUE;
}

static BOOLEAN GpuPowerOn(MK_GPU *Gpu)
{
    GPU_FEATURES *f = &Gpu->F;

    /* panfrost_gpu_init_quirks for a G52: no shader quirks, TILER_CONFIG
     * written back as read, the default IDVS group size. */
    MK_WR(Gpu, GPU_TILER_CONFIG, MK_RD(Gpu, GPU_TILER_CONFIG));
    MK_WR(Gpu, GPU_JM_CONFIG, JM_DEFAULT_IDVS_GROUP_SIZE << JM_IDVS_GROUP_SIZE_SHIFT);

    MK_WR(Gpu, L2_PWRON_LO, (ULONG)f->L2Present);
    if (!Poll(Gpu, L2_READY_LO, 0xffffffff, (ULONG)f->L2Present, 20000))
        return FALSE;
    MK_WR(Gpu, SHADER_PWRON_LO, (ULONG)f->ShaderPresent);
    if (!Poll(Gpu, SHADER_READY_LO, 0xffffffff, (ULONG)f->ShaderPresent, 20000))
        return FALSE;
    MK_WR(Gpu, TILER_PWRON_LO, (ULONG)f->TilerPresent);
    if (!Poll(Gpu, TILER_READY_LO, 0xffffffff, (ULONG)f->TilerPresent, 1000))
        return FALSE;
    /* A reset stops it. Linux starts it for each job that wants it
     * (panfrost_cycle_counter_get), to save power; here it stays on. */
    if (Gpu->Timestamps)
        MK_WR(Gpu, GPU_CMD, GPU_CMD_CYCLE_COUNT_START);
    return TRUE;
}

/* panfrost_timestamp_read */
ULONG64 MkGpuTimestamp(MK_GPU *Gpu)
{
    ULONG hi, lo, again;

    if (!Gpu->Ready || !Gpu->Timestamps)
        return 0;
    hi = MK_RD(Gpu, GPU_TIMESTAMP_HI);
    for (ULONG i = 0;; i++) {
        lo = MK_RD(Gpu, GPU_TIMESTAMP_LO);
        again = MK_RD(Gpu, GPU_TIMESTAMP_HI);
        if (again == hi || i == 3)
            return ((ULONG64)hi << 32) | lo;
        hi = again;
    }
}

static BOOLEAN AsWaitReady(MK_GPU *Gpu, ULONG As)
{
    return Poll(Gpu, AS_REGS(As) + AS_STATUS, AS_STATUS_ACTIVE, 0, 10000);
}

static void AsWrite(MK_GPU *Gpu, ULONG As, ULONG64 L0Pa)
{
    const ULONG as = AS_REGS(As);

    /* Mali LPAE: table, read-inner. Memory attributes as Linux programs them
     * for this format; ATTRINDX 1 is write-allocate. */
    MK_WR(Gpu, as + AS_TRANSTAB_LO, (ULONG)(L0Pa | 0x7));
    MK_WR(Gpu, as + AS_TRANSTAB_HI, (ULONG)(L0Pa >> 32));
    MK_WR(Gpu, as + AS_MEMATTR_LO, 0x00888d88);
    MK_WR(Gpu, as + AS_MEMATTR_HI, 0);
    MK_WR(Gpu, as + AS_TRANSCFG_LO, 0);
    MK_WR(Gpu, as + AS_TRANSCFG_HI, 0);
    (void)AsWaitReady(Gpu, As);
    MK_WR(Gpu, as + AS_COMMAND, AS_COMMAND_UPDATE);
    (void)AsWaitReady(Gpu, As);
}

static void AsEnable(MK_GPU *Gpu)
{
    MK_WR(Gpu, MMU_INT_CLEAR, 0xffffffff);
    MK_WR(Gpu, MMU_INT_MASK, 0xffffffff);
    AsWrite(Gpu, 0, Gpu->T.L0Pa);
    if (Gpu->AsLost != NULL)
        Gpu->AsLost(Gpu->AsOwner);
}

BOOLEAN MkGpuBringup(MK_GPU *Gpu)
{
    if (!SoftReset(Gpu))
        return FALSE;
    if (!GpuPowerOn(Gpu)) {
        /* SoftReset unmasked the fault interrupts, and MkIsr claims nothing
         * while the GPU is not ready: a fault now would never be
         * acknowledged. */
        MK_WR(Gpu, GPU_INT_MASK, 0);
        return FALSE;
    }
    AsEnable(Gpu);
    MK_WR(Gpu, JOB_INT_CLEAR, 0xffffffff);
    MK_WR(Gpu, JOB_INT_MASK, 0x00070007);   /* done and error, slots 0-2 */
    return TRUE;
}

NTSTATUS MkGpuInit(MK_GPU *Gpu)
{
    /* No SoC row: nothing is known about where anything is. */
    if (Gpu->Soc == NULL)
        return STATUS_NOT_SUPPORTED;
    /* A CSF Mali (the RK3588's G610) has no job slots: maliwddm drives it
     * through csfgpu.c, and nothing here may touch it. */
    if (MkSocHas(Gpu->Soc, MK_SOC_CAP_CSF))
        return STATUS_NOT_SUPPORTED;
    MK_LOG(Gpu, L"Soc", Gpu->Soc->Id);
    MK_LOG(Gpu, L"Step", STEP_PMU);
    if (!PmuSaysGpuIsOn(Gpu->Soc))
        return STATUS_DEVICE_NOT_READY;

    MK_LOG(Gpu, L"Step", STEP_ID);
    MK_LOG(Gpu, L"GpuId", MK_RD(Gpu, GPU_ID));
    if (!MkSocGpuIdOk(Gpu->Soc, MK_RD(Gpu, GPU_ID)))
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    MK_LOG(Gpu, L"Step", STEP_RESET);
    if (!SoftReset(Gpu))
        return STATUS_DEVICE_NOT_READY;
    ReadFeatures(Gpu);
    MK_LOG(Gpu, L"ShaderPresent", (ULONG)Gpu->F.ShaderPresent);
    MK_LOG(Gpu, L"MmuFeatures", Gpu->F.MmuFeatures);
    MK_LOG(Gpu, L"AfbcFeatures", Gpu->F.AfbcFeatures);     /* 0: the GPU has AFBC (docs/dev/SCANOUT.md) */

    MK_LOG(Gpu, L"Step", STEP_POWER);
    if (!GpuPowerOn(Gpu))
        return STATUS_DEVICE_NOT_READY;

    MK_LOG(Gpu, L"Step", STEP_MMU);
    AsEnable(Gpu);
    MK_WR(Gpu, JOB_INT_CLEAR, 0xffffffff);
    MK_WR(Gpu, JOB_INT_MASK, 0x00070007);

    Gpu->Ready = TRUE;
    MK_LOG(Gpu, L"Step", STEP_READY);
    return STATUS_SUCCESS;
}

void MkGpuStop(MK_GPU *Gpu)
{
    if (!Gpu->Ready)
        return;
    MK_WR(Gpu, JOB_INT_MASK, 0);
    MK_WR(Gpu, MMU_INT_MASK, 0);
    MK_WR(Gpu, GPU_INT_MASK, 0);
    Gpu->Ready = FALSE;
    /* A chain still running would go on reading the page tables and writing
     * its buffers, which the caller frees next: only a reset ends it now. */
    for (ULONG s = 0; s < 3; s++)
        if (MK_RD(Gpu, JS_SLOT(s) + JS_STATUS) == JS_STATUS_ACTIVE) {
            (void)SoftReset(Gpu);
            MK_WR(Gpu, GPU_INT_MASK, 0);
            break;
        }
}

/* ---- page tables ---- */

static PULONG64 AllocTable(PULONG64 Pa)
{
    PHYSICAL_ADDRESS low, high, skip;
    PVOID p;

    low.QuadPart = 0;
    high.QuadPart = 0xFFFFFFFFFFULL;        /* the GPU sees 40 bits */
    skip.QuadPart = 0;
    /* Uncached, so the GPU's walker sees every write without maintenance. */
    p = MmAllocateContiguousMemorySpecifyCache(PAGE_SIZE, low, high, skip, MmNonCached);
    if (p == NULL)
        return NULL;
    RtlZeroMemory(p, PAGE_SIZE);
    *Pa = (ULONG64)MmGetPhysicalAddress(p).QuadPart;
    return (PULONG64)p;
}

static void FreeTable(PULONG64 T)
{
    if (T != NULL)
        MmFreeContiguousMemorySpecifyCache(T, PAGE_SIZE, MmNonCached);
}

NTSTATUS MkTablesInit(MK_TABLES *T)
{
    ULONG64 l1pa;

    T->L0 = AllocTable(&T->L0Pa);
    T->L1 = AllocTable(&l1pa);
    if (T->L0 == NULL || T->L1 == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    T->L0[0] = l1pa | MK_PTE_TABLE;
    return STATUS_SUCCESS;
}

void MkTablesFree(MK_TABLES *T)
{
    for (ULONG g = 0; g < 4; g++) {
        for (ULONG i = 0; i < 512; i++) {
            FreeTable(T->L3[g][i]);
            T->L3[g][i] = NULL;
        }
        FreeTable(T->L2[g]);
        T->L2[g] = NULL;
    }
    FreeTable(T->L1);
    FreeTable(T->L0);
    T->L1 = T->L0 = NULL;
}

NTSTATUS MkMmuInit(MK_GPU *Gpu)
{
    SIZE_T bytes = ((SIZE_T)MK_VA_PAGES + 31) / 32 * 4;
    NTSTATUS st = MkTablesInit(&Gpu->T);

    Gpu->VaBits = (PULONG)ExAllocatePool2(POOL_FLAG_NON_PAGED, bytes, 'kmlM');
    if (!NT_SUCCESS(st) || Gpu->VaBits == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlInitializeBitMap(&Gpu->VaMap, Gpu->VaBits, MK_VA_PAGES);
    RtlClearAllBits(&Gpu->VaMap);
    return STATUS_SUCCESS;
}

void MkMmuFree(MK_GPU *Gpu)
{
    MkTablesFree(&Gpu->T);
    if (Gpu->VaBits != NULL)
        ExFreePoolWithTag(Gpu->VaBits, 'kmlM');
    Gpu->VaBits = NULL;
}

/* The L3 table covering Va, created on first use. */
static PULONG64 L3For(MK_TABLES *T, ULONG64 Va)
{
    ULONG g = (ULONG)(Va >> 30) & 3, m = (ULONG)(Va >> 21) & 511;
    ULONG64 pa;

    if (T->L2[g] == NULL) {
        T->L2[g] = AllocTable(&pa);
        if (T->L2[g] == NULL)
            return NULL;
        T->L1[g] = pa | MK_PTE_TABLE;
    }
    if (T->L3[g][m] == NULL) {
        T->L3[g][m] = AllocTable(&pa);
        if (T->L3[g][m] == NULL)
            return NULL;
        T->L2[g][m] = pa | MK_PTE_TABLE;
    }
    return T->L3[g][m];
}

static ULONG Fls64(ULONG64 X)
{
    ULONG idx;
    return _BitScanReverse64(&idx, X) ? idx + 1 : 0;
}

/* panfrost_mmu.c, mmu_hw_do_operation_locked: lock the region, then the
 * operation, which ends the lock. */
static void AsOperation(MK_GPU *Gpu, ULONG As, ULONG64 Va, ULONG64 Size, ULONG Op)
{
    const ULONG as = AS_REGS(As);
    ULONG width;
    ULONG64 region;

    width = Fls64(Va ^ (Va + Size - 1));
    if (width < 15)
        width = 15;                         /* AS_LOCK_REGION_MIN_SIZE: 32 KB */
    width -= 1;
    region = (Va & ~((1ULL << width) - 1)) | width;

    (void)AsWaitReady(Gpu, As);
    MK_WR(Gpu, as + AS_LOCKADDR_LO, (ULONG)region);
    MK_WR(Gpu, as + AS_LOCKADDR_HI, (ULONG)(region >> 32));
    MK_WR(Gpu, as + AS_COMMAND, AS_COMMAND_LOCK);
    (void)AsWaitReady(Gpu, As);
    MK_WR(Gpu, as + AS_COMMAND, Op);
    (void)AsWaitReady(Gpu, As);
}

void MkAsFlush(MK_GPU *Gpu, ULONG As, ULONG64 Va, ULONG64 Size)
{
    if (Gpu->Ready)
        AsOperation(Gpu, As, Va, Size, AS_COMMAND_FLUSH_PT);
}

/* panfrost_mmu_enable: what the address space had cached goes first. */
void MkAsSet(MK_GPU *Gpu, ULONG As, ULONG64 L0Pa)
{
    AsOperation(Gpu, As, 0, ~0ULL, AS_COMMAND_FLUSH_MEM);
    AsWrite(Gpu, As, L0Pa);
}

BOOLEAN MkVaAlloc(MK_GPU *Gpu, ULONG Pages, BOOLEAN Exec, ULONG64 *Va)
{
    ULONG hint = 0, idx;

    if (Exec && (ULONG64)Pages * PAGE_SIZE > MK_EXEC_WINDOW)
        return FALSE;
    for (ULONG tries = 0; tries < 512; tries++) {
        idx = RtlFindClearBits(&Gpu->VaMap, Pages, hint);
        if (idx == 0xFFFFFFFF)
            return FALSE;
        ULONG64 start = MK_VA_START + ((ULONG64)idx << PAGE_SHIFT);
        ULONG64 last = start + ((ULONG64)Pages << PAGE_SHIFT) - 1;
        if (!Exec || (start / MK_EXEC_WINDOW) == (last / MK_EXEC_WINDOW)) {
            RtlSetBits(&Gpu->VaMap, idx, Pages);
            *Va = start;
            return TRUE;
        }
        hint = (ULONG)(((last & ~(MK_EXEC_WINDOW - 1)) - MK_VA_START) >> PAGE_SHIFT);
    }
    return FALSE;
}

void MkVaFree(MK_GPU *Gpu, ULONG64 Va, ULONG Pages)
{
    RtlClearBits(&Gpu->VaMap, (ULONG)((Va - MK_VA_START) >> PAGE_SHIFT), Pages);
}

NTSTATUS MkTablesMap(MK_TABLES *T, ULONG64 Va, const PFN_NUMBER *Pfn, ULONG Pages, BOOLEAN NoExec)
{
    ULONG64 attr = MK_PTE_PAGE | (NoExec ? MK_PTE_XN : 0);

    for (ULONG i = 0; i < Pages; i++) {
        ULONG64 va = Va + ((ULONG64)i << PAGE_SHIFT);
        PULONG64 l3 = L3For(T, va);
        if (l3 == NULL) {
            /* Nothing of the range stays, not the pages an earlier map
             * left beyond this one either; the tables themselves stay.
             * The caller has the GPU's TLB told. */
            MkTablesUnmap(T, Va, Pages);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        l3[(va >> 12) & 511] = ((ULONG64)Pfn[i] << PAGE_SHIFT) | attr;
    }
    MkStoreBarrier();
    return STATUS_SUCCESS;
}

void MkTablesUnmap(MK_TABLES *T, ULONG64 Va, ULONG Pages)
{
    for (ULONG i = 0; i < Pages; i++) {
        ULONG64 va = Va + ((ULONG64)i << PAGE_SHIFT);
        PULONG64 l3 = T->L3[(va >> 30) & 3][(va >> 21) & 511];
        if (l3 != NULL)
            l3[(va >> 12) & 511] = 0;
    }
    MkStoreBarrier();
}

NTSTATUS MkMmuMapPages(MK_GPU *Gpu, ULONG64 Va, const PFN_NUMBER *Pfn, ULONG Pages, BOOLEAN NoExec)
{
    NTSTATUS st = MkTablesMap(&Gpu->T, Va, Pfn, Pages, NoExec);

    MkAsFlush(Gpu, 0, Va, (ULONG64)Pages << PAGE_SHIFT);
    return st;
}

void MkMmuUnmapPages(MK_GPU *Gpu, ULONG64 Va, ULONG Pages)
{
    MkTablesUnmap(&Gpu->T, Va, Pages);
    MkAsFlush(Gpu, 0, Va, (ULONG64)Pages << PAGE_SHIFT);
}

/* ---- jobs ---- */

void MkJobStart(MK_GPU *Gpu, ULONG Slot, ULONG64 Jc, BOOLEAN ChainFlag)
{
    MkJobStartAs(Gpu, Slot, Jc, ChainFlag, 0);
}

void MkJobStartAs(MK_GPU *Gpu, ULONG Slot, ULONG64 Jc, BOOLEAN ChainFlag, ULONG As)
{
    ULONG cfg = JS_CONFIG_AS(As) | JS_CONFIG_THREAD_PRI(8) |
                JS_CONFIG_START_FLUSH_CLEAN_INVALIDATE | JS_CONFIG_END_FLUSH_CLEAN_INVALIDATE |
                (ChainFlag ? JS_CONFIG_JOB_CHAIN_FLAG : 0);

    MK_WR(Gpu, JS_SLOT(Slot) + JS_HEAD_NEXT_LO, (ULONG)Jc);
    MK_WR(Gpu, JS_SLOT(Slot) + JS_HEAD_NEXT_HI, (ULONG)(Jc >> 32));
    MK_WR(Gpu, JS_SLOT(Slot) + JS_AFFINITY_NEXT_LO, (ULONG)Gpu->F.ShaderPresent);
    MK_WR(Gpu, JS_SLOT(Slot) + JS_AFFINITY_NEXT_HI, (ULONG)(Gpu->F.ShaderPresent >> 32));
    MK_WR(Gpu, JS_SLOT(Slot) + JS_CONFIG_NEXT, cfg);
    MkStoreBarrier();
    MK_WR(Gpu, JS_SLOT(Slot) + JS_COMMAND_NEXT, JS_COMMAND_START);
}

/* What the ISR saw plus what the raw register says now, so a misrouted
 * interrupt only costs latency. The raw bits are acknowledged. */
ULONG MkJobTakeStatus(MK_GPU *Gpu, ULONG Slot)
{
    ULONG mine = (1u << Slot) | (1u << (16 + Slot));
    ULONG bits = (ULONG)InterlockedAnd(&Gpu->JobIrqStatus, ~(LONG)mine) & mine;
    ULONG raw = MK_RD(Gpu, JOB_INT_RAWSTAT) & mine;

    if (raw != 0)
        MK_WR(Gpu, JOB_INT_CLEAR, raw);
    return bits | raw;
}

ULONG MkJobRawStat(MK_GPU *Gpu)
{
    return MK_RD(Gpu, JOB_INT_RAWSTAT);
}

ULONG MkJobSlotStatus(MK_GPU *Gpu, ULONG Slot)
{
    return MK_RD(Gpu, JS_SLOT(Slot) + JS_STATUS);
}

void MkJobHardStop(MK_GPU *Gpu, ULONG Slot)
{
    MK_WR(Gpu, JS_SLOT(Slot) + JS_COMMAND, JS_COMMAND_HARD_STOP);
}

void MkJobSoftStop(MK_GPU *Gpu, ULONG Slot, BOOLEAN ChainFlag)
{
    MK_WR(Gpu, JS_SLOT(Slot) + JS_COMMAND, ChainFlag ? JS_COMMAND_SOFT_STOP_1 : JS_COMMAND_SOFT_STOP_0);
}

ULONG64 MkJobHead(MK_GPU *Gpu, ULONG Slot)
{
    return MK_RD(Gpu, JS_SLOT(Slot) + JS_HEAD_LO) | ((ULONG64)MK_RD(Gpu, JS_SLOT(Slot) + JS_HEAD_HI) << 32);
}

ULONG64 MkJobTail(MK_GPU *Gpu, ULONG Slot)
{
    return MK_RD(Gpu, JS_SLOT(Slot) + JS_TAIL_LO) | ((ULONG64)MK_RD(Gpu, JS_SLOT(Slot) + JS_TAIL_HI) << 32);
}

/* ---- interrupts ---- */

/* One handler for all three lines (job, MMU, GPU): it claims whatever is
 * pending, so a wrong line order in the DSDT costs nothing. */
BOOLEAN MkIsr(MK_GPU *Gpu)
{
    ULONG j, m, g;

    if (!Gpu->Ready)
        return FALSE;
    j = MK_RD(Gpu, JOB_INT_STAT);
    m = MK_RD(Gpu, MMU_INT_STAT);
    g = MK_RD(Gpu, GPU_INT_STAT);
    if ((j | m | g) == 0)
        return FALSE;
    if (j != 0) {
        MK_WR(Gpu, JOB_INT_CLEAR, j);
        InterlockedOr(&Gpu->JobIrqStatus, (LONG)j);
    }
    if (m != 0) {
        /* Bit n: a fault in address space n; 16 + n: a bus error there. */
        ULONG as = 0;
        while (as < 15 && !(m & (0x10001u << as)))
            as++;
        Gpu->LastFaultAs = as;
        Gpu->LastMmuFault = MK_RD(Gpu, AS_REGS(as) + AS_FAULTSTATUS);
        Gpu->LastFaultAddress = MK_RD(Gpu, AS_REGS(as) + AS_FAULTADDRESS_LO) |
                                ((ULONG64)MK_RD(Gpu, AS_REGS(as) + AS_FAULTADDRESS_HI) << 32);
        MK_WR(Gpu, MMU_INT_CLEAR, m);
        InterlockedOr(&Gpu->MmuIrqStatus, (LONG)m);
    }
    if (g != 0)
        MK_WR(Gpu, GPU_INT_CLEAR, g);
    Gpu->Irqs++;
    return TRUE;
}
