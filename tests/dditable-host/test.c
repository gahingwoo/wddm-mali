// SPDX-License-Identifier: GPL-2.0-only
/*
 * The DDI table of every WDDM version the driver can report, against what
 * dxgkrnl and dxgmms2 do with it: DriverEntry from adapter.c, unchanged,
 * and the callers as the public symbols of 10.0.26100.9711 (amd64) show
 * them. `make run`; `make run KMD=path` tests another tree's driver.
 */
#include <stdio.h>
#include <string.h>
#include WDDM2PLAN

typedef int NTSTATUS;
typedef void *PDRIVER_OBJECT, *PUNICODE_STRING;
typedef int BOOLEAN;
#define STATUS_SUCCESS 0
#define NT_SUCCESS(s) ((s) >= 0)
/* d3dukmdt.h; past 2.4 only their order matters here */
#define DXGKDDI_WDDMv1_3 0x1300u
#define DXGKDDI_WDDMv2   0x2000u
#define DXGKDDI_WDDMv2_1 0x2100u
#define DXGKDDI_WDDMv2_2 0x2200u
#define DXGKDDI_WDDMv2_3 0x2300u
#define DXGKDDI_WDDMv2_4 0x2400u
#define DXGKDDI_WDDMv2_5 0x2500u
#define DXGKDDI_WDDMv2_6 0x2600u
#define DXGKDDI_WDDMv2_7 0x2700u
#define DXGKDDI_WDDMv2_8 0x2800u
#define DXGKDDI_WDDMv2_9 0x2900u
#define DXGKDDI_WDDMv3_0 0x3000u
#define DXGKDDI_WDDMv3_1 0x3100u
#define DXGKDDI_INTERFACE_VERSION_WDDM1_3 0x4002u
#define DXGKDDI_INTERFACE_VERSION_WDDM2_0 0x5023u
#define DXGKDDI_INTERFACE_VERSION_WDDM2_1 0x6003u
#define DXGKDDI_INTERFACE_VERSION_WDDM2_2 0x700Au
#define DXGKDDI_INTERFACE_VERSION_WDDM2_3 0x8001u
#define DXGKDDI_INTERFACE_VERSION_WDDM2_4 0x9006u
#define DXGKDDI_INTERFACE_VERSION_WDDM2_5 0xA00Bu
#define DXGKDDI_INTERFACE_VERSION_WDDM2_6 0xB004u
#define DXGKDDI_INTERFACE_VERSION_WDDM2_7 0xC004u
#define DXGKDDI_INTERFACE_VERSION_WDDM2_8 0xD001u
#define DXGKDDI_INTERFACE_VERSION_WDDM2_9 0xE003u
#define DXGKDDI_INTERFACE_VERSION_WDDM3_0 0xF003u
#define DXGKDDI_INTERFACE_VERSION_WDDM3_1 0x10004u

static unsigned MwDdiInterface;
static MW2_PLAN MwPlan;
static int gpummu;
static void *MwDriverObject;
static void MwVersionInit(void *p) { (void)p; }
static int MwGpuMmu(void) { return gpummu; }
static void MwPcwInit(void) { }
static void MwPcwExit(void) { }
#define DxgkInitialize(o, r, i) (memcpy(&table, (i), sizeof(table)), (void)(o), STATUS_SUCCESS)
#include "table.inc"

static int checks, fails;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %d: ", __LINE__); \
    printf(__VA_ARGS__); printf("\n"); } } while (0)
#define T(e) (table.DxgkDdi##e)

/* The flip that switches a source's plane off, without overlay caps
 * (DXGADAPTER::Initialize then leaves bytes 0xBE2 to 0xBE4 0):
 * IsLegacyDisplayStateSynchronization, then VidSchiExecuteMmIoFlip. The
 * entry it calls, "" for none. */
static const char *plane_off(unsigned Wddm)
{
    int form3 = T(SetVidPnSourceAddressWithMultiPlaneOverlay3) != NULL && Wddm >= 0x2200;

    if (Wddm < 0x2300)
        return "";
    return form3 ? T(SetVidPnSourceAddressWithMultiPlaneOverlay3) : T(SetVidPnSourceAddressWithMultiPlaneOverlay);
}

/* A plain flip: every one takes the 2.1 form where that entry is there. */
static const char *flip(unsigned Wddm)
{
    if (T(SetVidPnSourceAddressWithMultiPlaneOverlay3) != NULL && Wddm >= 0x2200)
        return T(SetVidPnSourceAddressWithMultiPlaneOverlay3);
    return T(SetVidPnSourceAddress);
}

/* A primary destroyed while it is shown (a mode change does it):
 * DxgkDestroyAllocationInternal, ForcePlanesOff, DisableMPOPlanes. From 2.3
 * on, and the 2.1 form whatever the table has. */
static const char *destroy_shown(unsigned Wddm)
{
    return Wddm < 0x2300 ? "" : T(SetVidPnSourceAddressWithMultiPlaneOverlay3);
}

static void level(unsigned Wddm, unsigned Ddi)
{
    static const char form3[] = "T_SetVidPnSourceAddressWithMultiPlaneOverlay3";
    const char *off, *every = Wddm < 0x2300 ? "T_SetVidPnSourceAddress" : form3;

    /* A stop of the adapter (DxgkCddDisable), a source that loses its owner
     * (RemoveVidPnOwnership), a mode set (SetTimingsFromVidPn), and a source
     * made invisible (SetVidPnSourceVisibility) ask for the same flip. */
    off = plane_off(Wddm);
    CHECK(off != NULL, "0x%x: dxgkrnl jumps to 0 when it switches the plane off (0xD1)", Wddm);
    if (Wddm < 0x2300)
        CHECK(T(SetVidPnSourceAddressWithMultiPlaneOverlay) == NULL && T(SetVidPnSourceAddressWithMultiPlaneOverlay3) == NULL,
              "0x%x: the table as it was", Wddm);
    else
        CHECK(off && !strcmp(off, form3), "0x%x: goes to %s", Wddm, off);
    CHECK(destroy_shown(Wddm) != NULL, "0x%x: dxgkrnl jumps to 0 when a shown primary is destroyed (0x3B)", Wddm);
    CHECK(flip(Wddm) && !strcmp(flip(Wddm), every), "0x%x: a plain flip goes to %s", Wddm, flip(Wddm));

    /* Called at a stop and a start whatever the caps are, no test for NULL. */
#define NEED(e) CHECK(T(e) != NULL, "0x%x: no DxgkDdi" #e, Wddm)
    NEED(SetVidPnSourceVisibility); NEED(CommitVidPn); NEED(IsSupportedVidPn); NEED(EnumVidPnCofuncModality);
    NEED(RecommendFunctionalVidPn); NEED(UpdateActiveVidPnPresentPath); NEED(SetPointerPosition); NEED(SetPointerShape);
    NEED(GetScanLine); NEED(ControlInterrupt); NEED(QueryAdapterInfo); NEED(Escape); NEED(CreateDevice);
    NEED(CreateAllocation); NEED(DestroyAllocation); NEED(DescribeAllocation); NEED(GetStandardAllocationDriverData);
    NEED(BuildPagingBuffer); NEED(SubmitCommand); NEED(PreemptCommand); NEED(Patch); NEED(QueryCurrentFence);
    NEED(ResetFromTimeout); NEED(RestartFromTimeout); NEED(QueryDependentEngineGroup); NEED(QueryEngineStatus);
    NEED(ResetEngine); NEED(CancelCommand); NEED(GetNodeMetadata); NEED(StopDeviceAndReleasePostDisplayOwnership);
    if (Ddi >= 0x5008) { NEED(CalibrateGpuClock); NEED(SetStablePowerState); }
    if (Wddm >= 0x2400) NEED(UpdateMonitorLinkInfo);

    /* An entry is a claim: these change what dxgkrnl does, and the driver
     * does not do their part. */
#define NONE(e) CHECK(T(e) == NULL, "0x%x: DxgkDdi" #e " is claimed", Wddm)
    NONE(SetVidPnSourceAddressWithMultiPlaneOverlay2); NONE(CheckMultiPlaneOverlaySupport); NONE(CheckMultiPlaneOverlaySupport2);
    NONE(CheckMultiPlaneOverlaySupport3); NONE(GetMultiPlaneOverlayCaps); NONE(GetPostCompositionCaps);
    NONE(PostMultiPlaneOverlayPresent); NONE(SetTimingsFromVidPn); NONE(SubmitCommandToHwQueue);
    NONE(PowerRuntimeControlRequest); NONE(SetPowerComponentFState);
    /* One of the two without the other fails the start from 2.4 on. */
    CHECK((T(QueryDiagnosticTypesSupport) == NULL) == (T(ControlDiagnosticReporting) == NULL), "0x%x: diagnostics", Wddm);
}

int main(void)
{
    for (unsigned i = 0; i < sizeof(Levels) / sizeof(Levels[0]); i++) {
        for (gpummu = 0; gpummu <= 1; gpummu++) {
            MwDdiInterface = Levels[i].Ddi;
            Mw2Plan(Levels[i].Wddm, (unsigned)gpummu, 0, &MwPlan);
            CHECK(DriverEntry(NULL, NULL) == STATUS_SUCCESS && table.Version == Levels[i].Ddi, "0x%x", Levels[i].Wddm);
            level(Levels[i].Wddm, Levels[i].Ddi);
        }
    }
    printf("dditable-host: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
