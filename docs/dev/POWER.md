# Hibernation and back (`PowerResume`)

Windows on these boards has no S1 to S3. What takes the adapter out of D0 is
a shutdown, a restart, a hibernation (S4) and Fast Startup, which is a
hibernation of the kernel. After a hibernation the board has been without
power and the firmware has run again: every register of the GPU and of the
display is the firmware's, or reset.

Without the setting the driver does at D0 what it did before: scan-out and
the IOMMU on again, cursor and gamma. Read from the code, not seen on a
board: the GPU is not brought up, so the first work after it is lost (on
the G52 its job times out and the driver resets the GPU, on the G610
nothing completes until a TDR reboots the MCU); an output the driver had
set itself keeps the firmware's mode, with two displays the panel is on
another port than the driver thinks, and the backlight has the firmware's
level. Hibernation and Fast Startup are off in the install script.

`PowerResume` (Device Parameters, default 0, read at adapter start):

| Bit | What |
|---|---|
| 1 | The GPU: stopped at D3, brought up again at D0 |
| 2 | The display: what the firmware left is looked at, outputs the driver had set are set again |

3 is both. With 0 every register write is the old one
(`tests/displays4-host/powertest.c`, first part). No capability is announced
for it: WDDM has none for hibernation, and `SupportRuntimePowerManagement`
stays 0.

Not run on a board. The model tests are what there is.

## What Windows promises

- [DxgkDdiSetPowerState](https://learn.microsoft.com/windows-hardware/drivers/ddi/dispmprt/nc-dispmprt-dxgkddi_set_power_state):
  save at D3, restore at D0, never fail. At D0 the action is not to be relied
  on. The POST adapter is not powered down for a hibernation, so that the
  progress can be drawn; the bus driver does it.
- [DxgkCbAcquirePostDisplayOwnership](https://learn.microsoft.com/windows-hardware/drivers/ddi/dispmprt/nc-dispmprt-dxgkcb_acquire_post_display_ownership):
  may be called at D0 after a hibernation; a width of 0 means no display
  information.
- [Seamless state transitions](https://learn.microsoft.com/windows-hardware/drivers/display/seamless-state-transitions-in-wddm-1-2-and-later):
  after a hibernation the adapter is started with SetPowerState, not
  StartDevice.
- [Level three](https://learn.microsoft.com/windows-hardware/drivers/display/threading-and-synchronization-third-level):
  SetPowerState is called with the hardware idle, nothing in the scheduler,
  and video memory evicted. dxgkrnl pages its allocations in again through
  the ordinary paging path.

## D3

1. As before: the RK3566's VOP2 interrupt off, cursor and gamma off, no
   clock switch, the firmware's window and the IOMMU off. The outputs keep
   their signal.
2. Bit 1: the GPU.
   - Mali-G52: a chain that still runs is ended and the rest of its
     submission dropped; its fence completes after D0. The queue is held,
     the interrupts masked. Nothing touches a GPU register until D0.
   - Mali-G610: the MCU is stopped as before a full reset. The mappings and
     each process's views stay. A TDR that comes now boots nothing.

## D0

1. Bit 1: PD_GPU on (the PMU says) and GPU_ID the SoC's. GPU0 has no
   `_PS0`, `_PS3` or power resource in the DSDT, so there is no ACPI method
   to switch the domain or a clock with: the firmware turns PD_GPU on at
   every boot, and that is what a resume finds. Then:
   - Mali-G52: soft reset, cores on, AS 0 on its tables, each process's
     address space bound again at its next job, interrupts on. RK3576: the
     clock the adapter left D0 with, at most 594 MHz.
   - Mali-G610: the clock, then the firmware loaded and booted again, the
     VM rebuilt from the mappings, the groups made again. Every device's
     contexts start again, as after a TDR's full reset.
   - No power, or it does not come up: the G52 is tried again as after a
     failed reset, or left alone for good when PD_GPU is off; the G610 is
     let go of as at a start where it did not boot. Submissions complete
     without running and the desktop is copied to the framebuffer. No hang.
2. Bit 2: the firmware's framebuffer is asked for and compared with the
   start's (`Pw_Fb`). The IOMMU's state is read back, then scan-out on.
3. Bit 2, outputs (`HdmiHpd` 3, not `Displays4`): if the driver had set a
   mode or moved the panel since the start, HDMI is reported gone, Windows
   commits what is left, and after `PowerResumeReplugMs` (2000) the monitor
   is reported again and the commit sets everything. The EDID is read
   again, so another monitor, or none, is found. DisplayPort is switched
   off and set again. An output that still has the firmware's mode is left;
   its EDID is compared once.
4. Cursor and gamma, then the backlight at the level Windows had.

## Trace

`PowerResume`, `Pw_Action`, `Pw_Step` (15 at the end, `power_calc.h`),
`Pw_GpuDowns`, `Pw_GpuUps`, `Pw_GpuUp`, `Pw_GpuFails`, `Pw_GpuId`,
`Pw_GpuCut`, `Pw_GpuClk`, `Pw_Fb` (0 same, 1 changed, 2 none), `Pw_FbW`,
`Pw_FbH`, `Pw_Relit`, `Pw_RelitFails`; G610: `CsfPowerDowns`, `CsfPowerUps`,
`CsfPowerUpResult`, `CsfPowerKept`, `CsfPowerBusy`.

## Tests

| Test | What |
|---|---|
| `tests/jm-host` | G52 (RK3576, RK3566): idle D3, a chain cut at D3, evicted and paged in again, 50 hibernations, a reset that fails, PD_GPU off |
| `tests/g610-host` (`csf-wddm-host`) | G610: the same, with one VM and with one per process |
| `tests/rk3568-host` | RK3566: the VOP2's IOMMU off at D3, a power cycle, on again at D0, 50 times |
| `tests/displays4-host/powertest.c` | VOP2 of the RK3588 and RK3576, 12 arrangements: setting 0 writes as before, D3 and back, a hibernation, the firmware's screen changed or none, another monitor, no monitor, 50 hibernations |

## Open

- No board has run it. Whether dxgkrnl commits the VidPN again by itself
  after D0 is not known; the driver does not depend on it.
- RK3566: the GPU half and the IOMMU are tested on their models; the rest
  of its display (`rk356x.c`: ports, HDMI) has none in `powertest`.
  `Displays4`: outputs are not set again.
- Cursor and gamma come back through the code that brings them back after
  a display timeout; no model test sets a pointer or a ramp.
- A firmware that sets no display up at all (`Pw_Fb` 2) is only traced.
- RK3576: a clock above 600 MHz is 594 MHz after a hibernation until the
  next start. The TSADC and the rail are taken to be as at the start.
- HDMI audio and HDCP state after the monitor comes back are the ordinary
  hot plug's.
- Fast Startup also needs the other drivers (woa-rockchip, `docs/dev/power-states.md`).

Board sheet: [POWER-TEST.zh.md](POWER-TEST.zh.md).
