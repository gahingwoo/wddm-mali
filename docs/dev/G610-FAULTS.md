# GPU memory faults on the G610: the fault log

Setting `CsfFaultLog` (default 0), RK3588 only. It finds out what a faulting
address was. It changes nothing else.

## What was seen

TaishanPi 4M, Windows 26100, no display connected: about 20 GPU memory
faults a second on the desktop, each one a group reset. The trace kept one
fault: `CsfMmuFaultStatus` 0xC002C3 at 0x4D70300.

| Field | Value | Meaning |
|---|---|---|
| bits 7:0 | 0xC3 | translation fault at level 3: no page there |
| bits 9:8 | 2 | a read |
| bits 31:16 | 0x00C0 | shader core 0, unit 12: a texture unit |
| address | 0x4D70300 | in the allocations' range (32 MB up), not at a page start |

So a shader sampled a texture whose pages were not mapped. That rules out
shader code, the tiler heap, sync objects, command streams and a render
target's writes for this fault. It does not say why the pages were missing.

## What can leave a texture unmapped

At WDDM 1.3 VidMm makes resident only what a render's allocation list
names, and the driver maps only what is resident.

| Cause | In the fault log |
|---|---|
| The list is full. The UMD names every buffer of its process and stops at the list's size (256): later buffers are never named. | `CsfFl_Never`, and `CsfFl_ListMax` equal to the list's size |
| The buffer is a runtime resource or a primary (a window's surface that dwm reads). The UMD of a CSF Mali never names those; they are resident only after a present or a flip. | `CsfFl_Never` or `CsfFl_EvictedOld`, `Pid` differs from `RunPid` or `Flags` has 2 (primary) |
| VidMm evicted it while a job still used it. | `CsfFl_Evicted`, small `AgeUs` |
| The buffer was destroyed while a job still used it. | `CsfFl_Destroyed`, small `AgeUs` |
| A read past the end of a buffer. | `CsfFl_PastEnd`, `Past` is 1 + the bytes past the end |
| The pages are mapped, the GPU did not see them (TLB, or mapped after the job began). | `CsfFl_Mapped`; `Pte` not 0, `AgeUs` says how long ago it was mapped |
| A stale or wrong address. | `CsfFl_Free`, `CsfFl_Outside` |

Linux panthor maps a buffer when the UMD binds it (`VM_BIND`) and keeps it
mapped until it is unbound, so none of the first four can happen there.

## Values

In the adapter's trace key (`...\Device Parameters\maliwddm`), written every
5 s while there are faults.

| Value | Meaning |
|---|---|
| `CsfFl_N` | faults looked up |
| `CsfFl_Mapped` ... `CsfFl_Outside` | faults of each kind (table above) |
| `CsfFl_Read`, `_Write`, `_Exec`, `_Atomic` | by access |
| `CsfFl_Tmu` | reads by a shader core's texture unit |
| `CsfFl_ListMax` | the most buffers any render named |
| `CsfFlNN_ByPid`, `CsfFlNN_ByPidN` | process whose job was running, and its faults (four processes) |
| `CsfFlNN_*` | fault NN (00 to 15: the first sixteen; 99: the last) |

Per fault: `Addr`, `AddrHi`, `Status`, `Kind` (1 mapped, 2 evicted,
3 destroyed, 4 never resident, 5 evicted long ago, 6 past an end, 7 free,
8 outside), `Va` and `Pages` (the buffer), `Flags` (`MW_ALLOC_*`), `WH`
(width << 16 | height, standard allocations only), `Maps` (times made
resident), `Pid` (who created it), `RunPid` (whose job ran), `Lanes`
(ended lanes << 8 | the job's lane; lane 1 is dwm's), `AgeUs` (since it was
mapped or unmapped), `Pte`, `PteHi`, `Past`, `Stream`, `InStream` (1: the
address is in the job's own command stream), `AtMs`.

The driver remembers the last 256 unmaps. Several faults in one round of
the worker count as one.

## `AllocListSize`

Default 256, up to 4096: the size of a context's allocation list. With
`CsfFl_ListMax` at 256, set it to 4096 and restart: if the faults stop, the
full list was the cause.

## Tests

`tests/g610-host` (`test_fault_log`): an address in nothing, one past an
end, one just unmapped, the device blamed, more faults than the log holds,
and nothing kept with the setting off. `tests/fault-host`: the kind of each
fault and the status decoding. Board:
[G610-FAULTS-TEST.zh.md](G610-FAULTS-TEST.zh.md).
