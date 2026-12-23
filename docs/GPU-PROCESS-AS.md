# One GPU address space per process

Setting `G610ProcessAs` (default 0), RK3588 only. Not board-tested.
**(guess)** marks what is assumed, not read in code or measured.

## Today

- One Mali address space (AS) for every process. A command stream can read
  and write any resident allocation, ring, sync object or tiler heap, and
  an MMU fault ends every group.
- Allocation addresses come from one allocator (32 MB to 4 GB), so an
  address names one allocation in the whole system.
- One CS group per lane (`G610Csg`), and up to four Vulkan groups.

## Hardware

| | Address spaces | Used by |
|---|---|---|
| G610 (CSF) | 8 (`AS_PRESENT` 0xff, read on the 4M) | AS 0: the MCU; 1 to 7: groups |
| G52 (job manager) | 8 (`AS_PRESENT` 0xff) | AS 0 for all; the AS is chosen per job (`JS_CONFIG`) |

The G610 also has 8 CSG slots. A group needs a slot and an AS to run.

## Design

No GpuMmu: addresses stay unique, and each process sees part of the one
layout. A **space** is a VM (page tables) plus one CS group per lane, made
at the process's first GPU use.

- **Which process.** `CreateDevice` runs in the process that makes the
  device; its process id picks the space. Devices of one process share it.
- **What is mapped.** `OpenAllocation` adds an allocation to the device's
  space, `CloseAllocation` takes it out. A surface that two processes open
  (an application's and DWM's) is in both, at the same address.
  dxgkrnl also opens an allocation for the device that made it **(guess:
  true for every kind)**; if one is missed, its user faults alone.
- **Mapped nowhere else.** The firmware is in AS 0. Presents and scan-out
  use the CPU and the display's own IOMMU, never the GPU.
- **Order.** dxgkrnl expects one node to run its buffers in order. A lane
  changes space only when everything it started is done; later buffers wait
  in the driver. Each change costs one round of the worker thread.
- **Slots.** When a slot or an AS is needed, the group that has been idle
  longest is suspended and gives both back (Linux panthor does the same by
  LRU). A busy group is never evicted; if all are busy, the buffer waits.
  At most six groups are busy (two lanes, four Vulkan groups), so with 7
  address spaces and 8 slots one is always to be had.
- **Flushes.** Pages taken out of a live space: the region is locked, the
  caches are flushed, the unlock drops its TLB entries. An AS that changes
  owner is unmapped first, then the caches are flushed (the order of Linux
  7.4's panthor). If the GPU does not answer either, the MCU is rebooted
  (`CsfSpaceReboots`, `CsfMmuCmdFailures`).

## Faults, exit, reset, sleep

- **MMU fault:** the AS is disabled and the groups of that space end. The
  others keep running. The device whose job ran is told to start again. The
  trace names the process: `CsfMmuFaultPid`, `CsfMmuFaultAddress`.
- **Exit:** at the last `DestroyDevice` of a process its groups are
  terminated, its waiting buffers are dropped (their fences complete), then
  its page tables go. If the firmware does not answer, the space is kept
  until the MCU is rebooted.
- **TDR:** the groups of every space end. After an MCU reboot, page tables
  are built again from the driver's list at the next use.
- **Sleep:** the driver does not power the GPU off in `SetPowerState`, so
  nothing changes. If that is added, treat resume as an MCU reboot.

## Limits

- All processes still share 4 GB of addresses, 128 tiler heaps and four
  Vulkan groups.
- At most 127 processes that use the GPU. Work of one more is not run and
  its device starts again (`CsfSpaceRefused`).
- Counters in the adapter's trace: `G610ProcessAs` (1: in effect),
  `CsfSpaces`, `CsfSpaceSwitches`, `CsfSpaceEvicts`, `CsfSpaceNoOwner`
  and `CsfSpaceReboots` (both should stay 0).
- Not with `G610Csg` 2 (preemption by suspend): the setting is then off.
- It implies `CsfIsolate` 1. `G610Csg` 1 (dwm on a group of its own) and 3
  work with it.

## Tests

In CI, on a simulated G610 with a TLB and a write-back cache per page
(`tests/g610-host`): more processes than address spaces, shared surfaces
that move and close, two faults at once, an AS or a flush that hangs, engine
and adapter resets with two lanes and two nodes, exit with work running. On a
board: `isotest.exe` ([GPU-ISOLATION.md](GPU-ISOLATION.md)).

## Job manager (RK3566, RK3576): not implemented

The same split works: page tables per space with the same addresses, and
the space's AS in `JS_CONFIG` at job start. Linux panfrost keeps an LRU of
AS slots and disables a faulting one. Work needed: page tables out of
`MK_GPU` into a space, AS choice and LRU, fault registers and flushes per AS
instead of AS 0, the time-slice resume path, and simulator support for more
than one AS. The queue is already serial, so ordering needs nothing new.
