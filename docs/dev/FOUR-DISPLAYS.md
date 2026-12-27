# Four displays at once (Displays4, RK3588)

The DSI panel, both HDMI outputs and USB-C DisplayPort of the JLCLab (LCKFB)
TaishanPi 4M at once, extended or duplicated. On by default there, off on
other RK3588 boards. Board-tested
2026-12-27 with the panel and both HDMI outputs extended (800x1280, a capture
card, 2560x1440), unplugging and plugging in. Not on a board yet: USB-C among
them, four at once, Duplicate, a start without the panel.

## Turning it on

`Displays4` 1 in `HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7410\0\Device
Parameters`, then restart Windows; 0 turns it off. With no value it is 1, and
`HdmiDuplicate` too, on the board whose firmware calls it "TaishanPi 4M" (the
SMBIOS product name; `BoardTspi4m` in the trace), 0 on every other.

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
  or 0 to change that. On by default, it is 0 while `rkusbcpd` is missing.
- Together the displays may ask for 1260 MHz of pixel clock: one at
  3840x2160 60 Hz and two at up to 297 MHz (3840x2160 30 Hz, 1080p120) next
  to the panel. Settings then lists only the modes that still fit.
  `Displays4MaxMHz` changes the sum, for tests.
- Windows draws the mouse pointer (`HwCursor`, `VopGamma` and `AfbcScanOut`
  are ignored).
- `HdmiDuplicate` 1 allows Win+P "Duplicate" (below).
- 97 MB of memory are set aside at start for three framebuffers, 65 MB on a
  board with less than 6 GB. When that much is not there in one piece an
  output gets a smaller one, and with it a lower largest mode; one that gets
  none is not offered.

## Duplicate

With `HdmiDuplicate` 1 a VidPN source may be on any outputs, and several
sources next to each other: all displays the same, or two duplicated and a
third extended.

| Outputs on one source | Its size | What they show |
|---|---|---|
| the panel and others | the panel's | the panel as ever; the others the desktop upright, letterboxed |
| others alone | any size one of them has and the rest can show | the desktop letterboxed; a rotation turns all of them |

All windows of a source read the one buffer DWM flips to, each scaled to its
monitor's own mode, so a flip costs a few register writes and nothing is
copied. Only a **turned panel** needs a copy: DWM draws the desktop turned for
it, and an Esmart window cannot rotate. The panel still reads DWM's buffer;
the copy thread turns the desktop back once a flip, 4 MB at 800x1280, one copy
for all the other outputs, in two buffers used in turn. It takes at most half
of that thread's time (frames are left out then) and nothing while nothing is
drawn. `D4_DupUsAvg` has the measured time.

Refused, so that Windows tries another arrangement or keeps the one it has: a
size that would have to be scaled down 2 times or more, or up more than 8 (a
3840x2160 desktop on a 1920x1080 monitor); more outputs than ports (three
others next to the panel without the firmware option); more than the pixel
clock sum, where a window that scales down counts what it reads. When an
output cannot be set the old arrangement comes back.

The source runs at the panel's rate, or the slowest output's.

## When it does not run

The start then goes on as with `Displays4` 0, and `D4_Off` says why:

| `D4_Off` | |
|---|---|
| 3 | No output lit |
| 4, 5 | dxgkrnl's framebuffer, or the panel, is on no window |
| 6 | Two outputs on one port: the firmware's "Duplicate Output", or every output lit because there was no monitor |
| 7 | An overlay next to the panel that is not the firmware's |
| 8 | No panel and no monitor. The first one plugged in works; for a second one restart Windows |
| 9 | No memory for even one framebuffer |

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
| `D4_Setting`, `D4_Off` | The setting; why it does not run (above) |
| `D4_PanelVp`, `D4_Ports`, `D4_Children`, `D4_Sources` | The panel's port (0xFF none), ports for the others, children, sources |
| `D4_Fb1`..`3`, `D4_RamMb` | Framebuffer of HDMI 0, HDMI 1, DP in KB (0 none); memory |
| `D4_AclkMHz` | The VOP2's bus clock; below 500 there are only three sources |
| `D4_Commit` | A hex digit a source, source 0 lowest: 0 panel, 1 HDMI 0, 2 HDMI 1, 3 DP, F none; duplicated: the one it runs at |
| `D4_Dup` | A hex digit a duplicated source: its outputs, 1 panel, 2 HDMI 0, 4 HDMI 1, 8 DP; 0 not duplicated |
| `D4_DupHow` | A hex digit a source: 1 one buffer for all, 2 the turned panel's copy |
| `D4_DupCopies`, `D4_DupSkips`, `D4_DupUsAvg`, `D4_DupUsMax` | Those copies: how many, not possible, microseconds each |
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
flips during mode sets. `dup.c`: every arrangement with Duplicate and the
ways between two (all with `FULL=1`), the copy pixel by pixel. `starts.c`:
whatever the firmware lit, with any monitors, little memory and restarts,
against `Displays4` 0. `legacy.txt` holds every register write with
`Displays4` 0 to those of the driver before it and `DisplayOffSignal`.
