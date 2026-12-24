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
| framebuffers left for good | `Fb_Lost` | any |
| screens that are on, and their sizes | Windows, with somebody logged on | not the same after the last round |
| other drivers' pool | Windows' pool table | never; a note when it grew in every round |

`LeftPages` is in 4 KiB pages: 8101 is a 3840x2160 framebuffer.

The driver's own framebuffers stay while the adapter is off, also one that
was never shown: a later start may find no piece of memory that large. The
next start takes them over (`drivers/maliwddm/fbkeep.c`). So `LeftPages`
settles after the first round with a panel (one framebuffer), after the second
with HDMI (two: the one on the screen cannot be reused at once), and `Fb_Kept`
says how many. When the driver is removed and not started again they stay
until Windows restarts.

In CI: `tests/restart-leak` (the script on a pretend board),
`tests/fbkeep-host` (the framebuffers, on a pretend display), and 50 starts
and stops of the memory, queue and firmware side of both drivers in
`tests/kmd-fuzz`.
