# Does a restart of the adapter leave anything behind?

`restart-leak.ps1` turns the Mali off and on and compares what is left while
it is off. After the first three rounds the numbers must stay the same.

```
powershell -ExecutionPolicy Bypass -File C:\mali\restart-leak.ps1 -AllowBlackScreen
```

As an administrator, over SSH or in a window. `board-test.ps1` must be in
the same folder. 12 rounds take about four minutes and the screens go dark
in each; `-Rounds 50` for a longer run, `-Load` to have the desktop draw in
between. If the script dies, the adapter comes back after 90 seconds.

| Compared | From | FAIL |
|---|---|---|
| the driver's pool (`Mlwd`, `Mwcf`, `Mwhx`, `Mlmk`) | Windows' pool table | any growth |
| contiguous memory and MDL pages | `LeftPages`, counted by the driver | any growth |
| register mappings | `LeftMaps`, counted by the driver | any growth |
| handles of the System process | Windows | one or more in every round |
| other drivers' pool | Windows' pool table | never; a note when it grew in every round |

`LeftPages` is in 4 KiB pages: 8100 more each time is a 3840x2160
framebuffer.

**Known:** when an HDMI or DP mode of the driver's own is on the screen at
the stop, its framebuffer stays allocated, because the display goes on
reading it (`MwHpdDisplayStop`). Nobody frees it after the next start, so
such a restart leaves up to 33 MB and the test says FAIL. With only the
firmware's framebuffer in use nothing should stay.

In CI: `tests/restart-leak` (the script on a pretend board), and 50 starts
and stops of the memory, queue and firmware side of both drivers in
`tests/kmd-fuzz`.
