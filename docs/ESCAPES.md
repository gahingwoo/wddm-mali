# What a program can ask the kernel drivers

Every `MW_ESCAPE_*` (maliwddm) and `MALIKM_NR_*` (malikm, malicsf) request:
who may send it, how its length is checked, what it does to the hardware.
`tests/kmd-fuzz` sends all of them; change both together.

Common to all:

- **The buffer.** dxgkrnl and `METHOD_BUFFERED` hand the driver a kernel
  copy, so another thread cannot change it. The driver itself can: an array
  or an answer may be placed over the header. Fields used after a write are
  read once, into locals.
- **Handles** of BOs, sync objects, VMs, groups and heaps count per open
  file (malikm, malicsf) or per WDDM device (maliwddm); allocation handles
  are dxgkrnl's, valid in the process that has them.
- **Arrays** are byte offsets into the message, checked with 64-bit
  arithmetic against its length (`csf_in_buf`, `Submit`).
- **GPU addresses** in jobs and streams are not checked: see
  [GPU-ISOLATION.md](GPU-ISOLATION.md).

## maliwddm escapes

"Anybody" is any process that can open the adapter, sandboxed ones too.

| Escape | Who | Length | Effect |
|---|---|---|---|
| `ALLOC_INFO` | anybody, with a device | whole struct | none; the allocation is pinned while it is read |
| `GPU_INFO` | anybody | whole struct | none |
| `STATS` | anybody; the registry trace for administrators | at least up to `Vsyncs`, each later block only if it fits | none. Names other processes' ids and counts |
| `SCANOUT` | reports: anybody; 0, 1, 2, 4, 5: administrators | whole struct | on and off write the display's IOMMU and a setting. A report acknowledges IOMMU faults. `FbPa` for administrators |
| `MEMORY` | anybody | whole struct | none. Names other processes' ids and sizes |
| `GPUCLK` | reports: anybody; the rest: administrators | 24, 48, 72 or 96 bytes: only what fits is filled | sets the GPU clock (RK3576) and a setting |
| `UMD` | anybody | whole struct | none; adds the sender's numbers to the statistics |
| `WDDM` | anybody | whole struct | none |
| `VDEC_EXPORT` | anybody, with a device | whole struct | none; the token works in the same process only |
| `VDEC_CALL` | anybody, with a device | whole struct, then the exact sizes of the call; copied once | decodes, in a session of the device with its own IOMMU directory; at most 32 sessions, 4 a process |
| `CSF` info, group | anybody | header, and `Size` behind it | none |
| `CSF` DRM | anybody, with a device for heaps and groups | header, `Size` behind it, then each request's own checks | makes and ends tiler heaps (32 a device) and Vulkan groups (4 in all) |
| `CSF` probe | administrators | header and struct | a GPU job writes one pixel of the screen |
| `CSF` hang | administrators, and only with `CsfHangTest` 1 | header | a job that never ends |
| `HITCH` read, mark | anybody | whole struct | none. Events name other processes' ids |
| `HITCH` set, clear | administrators | whole struct | the recorder's memory |
| `PERF` | anybody | whole struct | reads the clock and temperature registers |
| `AFBC` | anybody | whole struct | none: whether a primary of this size may be compressed |

## Panthor requests (malicsf; the ones marked * also through `CSF` DRM)

malicsf is a test driver; maliwddm carries only the starred ones.

| Request | Checked | Effect |
|---|---|---|
| `GET_CAP`, `DEV_QUERY` * | struct; the answer's place and size, read once | none |
| `VM_CREATE`, `VM_DESTROY`, `VM_GET_STATE` * | struct, handle; at most 32 VMs | page tables |
| `VM_BIND` | each op copied before it is checked and used; range, BO bounds, flags | page tables; may wait 10 s for fences |
| `BO_CREATE`, `GEM_CLOSE`, `BO_MMAP_OFFSET`, `BO_SET_LABEL`, `BO_QUERY_INFO` | struct, handle; 4 GB at most | memory |
| `BO_SYNC` | every op before the first is done | CPU cache maintenance inside the BO |
| `GROUP_CREATE` *, `GROUP_DESTROY` *, `GROUP_GET_STATE` * | masks, priorities, ring sizes, counts | a CSG slot (8) |
| `GROUP_SUBMIT` | all of it before any is done | jobs |
| `TILER_HEAP_CREATE` *, `TILER_HEAP_DESTROY` * | chunk size and counts; 256 MB at first, 1 GB in all | memory |
| `SET_USER_MMIO_OFFSET` | two values allowed | none |
| `SYNCOBJ_*`, `EXPORT_SEQ`, `IMPORT_SEQ` | arrays, handles; looked up again after every wait | none; a wait ends when its object goes |

## Panfrost requests (malikm)

| Request | Checked | Effect |
|---|---|---|
| `SUBMIT` | 40 bytes (the older struct) or 48; both arrays; handles | a job |
| `WAIT_BO`, `SYNCOBJ_WAIT` | struct, array, handle; negative times are over | none; sleeps, and ends with the thread |
| `CREATE_BO`, `GEM_CLOSE`, `MMAP_BO`, `GET_BO_OFFSET`, `MADVISE` | struct, handle, flags | memory, page tables |
| `GET_PARAM` | struct, parameter number | none |
| `SYNCOBJ_CREATE`, `_DESTROY`, `_RESET`, `_SIGNAL`, `EXPORT_SEQ`, `IMPORT_SEQ` | struct, array, handles | none |

## Known and left as they are

- `STATS`, `MEMORY` and `HITCH` show process ids and activity of other
  users' programs.
- malikm and malicsf limit neither the number of objects nor the memory of
  one program. They are test drivers; maliwddm's allocations are VidMm's.

## The fuzzers

```
make -C tests/kmd-fuzz test                       # fixed tests, any compiler
make -C tests/kmd-fuzz ci CC=clang RUNS=300000    # what CI runs
make -C tests/kmd-fuzz fuzz CC=clang SECS=3600    # by hand, an hour for each of the three
```

The Tests workflow, started by hand with `fuzz_seconds`, does the longer run
in CI.

An input that fails is left in `tests/kmd-fuzz` as `crash-*`;
`./esc-fuzz crash-...` (or `kmd-`, `jm-`) runs it again.
