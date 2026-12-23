# Overview

A Windows graphics driver has two halves. Ours are Mesa in the program and a
new kernel driver under it.

```
 a program, or the desktop (dwm.exe)
     |  Direct3D, OpenGL
     v
 Mesa: Panfrost for the Mali           mesa-patches/, built by mesa.yml
     |  talks to the kernel through a small shim, win32-compat/
     v
 Windows' graphics kernel (dxgkrnl)
     |  asks for memory, hands over work, asks to show a picture
     v
 maliwddm.sys                          drivers/maliwddm, built by ci.yml
     |                    |
     v                    v
 the Mali GPU          the display controller (VOP2), HDMI, DSI, DisplayPort
```

| Folder | What it is |
| --- | --- |
| `drivers/maliwddm` | the kernel driver: memory, work, displays |
| `drivers/common` | the Mali-G52 itself: registers, page tables, jobs |
| `drivers/malicsf`, `drivers/g610probe` | the same for the Mali-G610, which runs its own firmware |
| `drivers/malikm`, `drivers/malidod`, `drivers/m1probe` | small drivers from the first months, good for bring-up |
| `include` | the structures both halves share |
| `mesa-patches` | our changes to Mesa 26.2.0, in order |
| `win32-compat` | the pieces of Linux that Mesa expects |
| `video` | video decoding, the part inside the program |
| `tests` | the kernel driver's logic on Linux, against made-up hardware |

## A frame

1. The program draws. Mesa turns it into GPU jobs.
2. Windows calls `maliwddm` to make the memory resident (`memory.c`) and to
   run the jobs (`command.c`; on the G610 `csfgpu.c`).
3. The GPU raises an interrupt, and the driver reports the job's fence.
4. The desktop puts the windows together the same way, and `scanout.c` points
   the display controller at the finished picture.

## Where to start reading

The files `*_calc.h` in `drivers/maliwddm` are pure arithmetic with a test
each: `gpuclk_calc.h` and `tests/gpuclk-host/test.c` take ten minutes. Then
`command.c` from the top. Why the memory model is as it is:
[M5.2-PLAN](../M5.2-PLAN.md). All other pages: [docs](../README.md).
