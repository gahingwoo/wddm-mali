# Four displays at once (Displays4, RK3588)

The DSI panel, both HDMI outputs and USB-C DisplayPort of the JLCLab (LCKFB)
TaishanPi 4M as one extended desktop. Off by default. **Not run on a board
yet**, only on the host models below.

## Turning it on

`Displays4` 1 in `HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7410\0\Device
Parameters`, then restart Windows. 0 or no value: the driver as before.

| Firmware | What can be on at once |
|---|---|
| Setup option "Four Displays" on | all four |
| off, or an older firmware | the panel and any two of the others |

The option and the setting go together: with the option on and `Displays4` 0
the driver finds the panel on another port and leaves the display alone (no
HDMI hot plug or mode set).

With it on:

- Every display has its own resolution, refresh rate and orientation.
- USB-C works as with `UsbcDp` 2 (hot plug with `rkusbcpd`); set `UsbcDp` 1
  or 0 to change that.
- Together the displays may ask for 1260 MHz of pixel clock: one at
  3840x2160 60 Hz and two at up to 297 MHz (3840x2160 30 Hz, 1080p120) next
  to the panel. Settings then lists only the modes that still fit.
  `Displays4MaxMHz` changes the sum, for tests.
- Windows draws the mouse pointer (`HwCursor`, `VopGamma` and `AfbcScanOut`
  are ignored), and Duplicate is refused.
- 97 MB of memory are set aside at start for three framebuffers, 65 MB on a
  board with less than 6 GB. When that much is not there in one piece an
  output gets a smaller one, and with it a lower largest mode; one that gets
  none is not offered.

## How it works

| Output | Child | Port | Window | Pixel clock |
|---|---|---|---|---|
| Panel | 0 | VP3 (VP2 on an older firmware), as the firmware lit it | Esmart2 | V0PLL, never written |
| HDMI port 0 | 1 | VP0 | Esmart0 | its own PHY |
| HDMI port 1 | 2 | VP2 (VP1, or VP0 next to DP, on an older firmware) | Esmart3 | its own PHY |
| USB-C | 3 | VP1 | Esmart1 | GPLL or CPLL divided |

Code: `four.c` (what runs, the commit), `four_calc.h` (ports, overlay,
limits, vsync), `hdmiport.c` and `hdmi.c` (each HDMI port), `dp.c`, `hpd.c`,
`scanout.c`. `Hdmi.Out[]` is the table of outputs, `Hdmi.Set` the arrangement
of the last commit.

- A commit touches only the outputs that change. When one cannot be set the
  commit fails and the old arrangement is put back.
- `Hdmi.Busy` is a mask of ports: the other displays go on flipping during a
  mode set.
- Each source has its own emulated vsync at its own rate. The VOP2 has one
  interrupt for all ports (GSIV 188), which the firmware does not list yet.
- At a start the driver takes over whatever is lit, also four displays of
  its own after a restart of the adapter. External outputs get a mode set at
  the first commit; the panel is not touched.

## Trace

Under `Device Parameters\maliwddm`:

| Name | Meaning |
|---|---|
| `D4_Setting`, `D4_Off` | The setting; why it does not run (3 nothing lit, 4 the framebuffer is on no window, 5 no panel window) |
| `D4_PanelVp`, `D4_Ports`, `D4_Children`, `D4_Sources` | The panel's port (0xFF none), ports for the others, children, sources |
| `D4_Fb1`..`3`, `D4_RamMb` | Framebuffer of HDMI 0, HDMI 1, DP in KB (0 none); memory |
| `D4_AclkMHz` | The VOP2's bus clock; below 500 there are only three sources |
| `D4_Commit` | A hex digit a source, source 0 lowest: 0 panel, 1 HDMI 0, 2 HDMI 1, 3 DP, F none |
| `D4_CommitWhy`, `D4_CommitStatus`, `D4_Fails`, `D4_Back` | A refused topology (0x26 no port, 0x27 over the clock sum), the commit's status, failures, the way back |
| `D4_SetOut`, `D4_SetMode` | The last mode set: output << 28 \| port << 24 \| status; size |
| `D4_Fit` | Modes left out: child << 28 \| before << 8 \| after |
| `D4_Vp0`..`3` | VP_DSP_CTRL \| interrupt status << 16 (bit 20: the port ran out of pixels) |
| `D4_Empty` | How often a port ran out of pixels |
| `D4_Out0`..`3` | Mode sets of an output \| failures << 16 |
| `H0_*`, `H1_*` | Each HDMI port's own trace ([HDMI-HPD.md](HDMI-HPD.md)) |

## Tests

`tests/displays4-host` builds the display half of the driver whole, on a
pretend board and a pretend dxgkrnl, with `tests/four-model` judging the
registers: every set of outputs and every way between two sets, every order
of plugging, a mode set that fails, the limits, restarts with four displays,
flips during mode sets. It also compares every register write with
`Displays4` 0 with the driver before it and `DisplayOffSignal` (`legacy.txt`).
