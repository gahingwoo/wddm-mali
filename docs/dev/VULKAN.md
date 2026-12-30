# Vulkan under Windows: panvk on maliwddm

Sections 1 to 10 are about the Mali-G52. The Mali-G610 of the RK3588 is
section 11: off by default.

Study and plan, 2026-11-25; merged to `main` 2026-11-26 after a board run
(section 10). Sources are Mesa 26.2.0 (the tag the rest of the UMD is built
from), read in `src/panfrost/vulkan`, `src/vulkan/runtime` and
`src/vulkan/wsi`, the Vulkan-Loader's `docs/LoaderDriverInterface.md`, and
this repository.

## 1. The verdict

A minimal Vulkan driver is feasible and cheap, because almost everything it
needs below Mesa already exists: panvk talks to the kernel through the same
`pan_kmod` panfrost backend as the Gallium driver, and our shim
(`win32-compat/malikm_drm.c`) already turns that backend's DRM calls into
maliwddm calls through D3DKMT, the way the OpenGL ICD uses it. No new kernel
interface and no KMD change is needed for a first triangle.

What it will be, and what it will not:

- **Vulkan 1.0, non-conformant, behind an opt-in.** That is what Mesa's
  panvk offers the G52 (Bifrost v7) on Linux too: `get_api_version()`
  returns 1.4 only for `PAN_ARCH >= 10` and 1.0 otherwise
  (`panvk_vX_physical_device.c:767`), the conformance version is 0.0.0.0
  for everything but v10, and `panvk_physical_device_init` refuses v6, v7
  and v14 unless `PAN_I_WANT_A_BROKEN_VULKAN_DRIVER` is set
  (`panvk_physical_device.c:399`). Mesa's `docs/drivers/panfrost.rst` lists
  "G31, G52, G76, Bifrost (v7), Vulkan 1.0". Mesa's `docs/features.txt` has panvk
  under Vulkan 1.0 and only `panvk/v10+` under 1.1.
- **Enough for vulkaninfo, vkcube-class programs and simple compute.** A
  window gets its frames by the WSI's CPU path (section 4): a GPU copy into a
  host-visible buffer, then GDI. The same cost the OpenGL ICD pays today.
- **Not enough for DXVK, VKD3D-Proton or modern Vulkan games** (section 7).
  Minecraft's Vulkan renderer and the like want 1.2 or newer.

What it took, once built (section 8): about 280 added lines of Mesa
patches, about 400 in the shim, a CI job, an INF entry and an 850-line test
tool; four CI rounds from the first build to green. The estimate before
starting was: Mesa patches of about 300 to 500 lines
(Windows enumeration, build-id, a few POSIX calls, the build files), about
250 lines in the shim (the libdrm calls panvk adds, and syncobjs that keep
their own state), a CI job, an INF change and a test tool. The unknown is
how many POSIX-isms the Windows compiler finds in panvk's 60-odd files; CI
lists them all in one run (`ninja -k 0`). The work is days, not weeks;
the board test is where the real risk is (section 9).

## 2. panvk on Bifrost v7 in Mesa 26.2

What v7 gets, read from `panvk_vX_physical_device.c` (features with
`PAN_ARCH >= 10` or `>= 9` are off on the G52):

| | v7 (G52) | v10 (G610) |
|---|---|---|
| API version | 1.0 | 1.4 |
| Conformance | none | 1.4.1.2 |
| Gate | `PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1` | none |
| Queue | one GPU queue (JM, `jm/panvk_vX_gpu_queue.c`) | two (CSF) |
| `geometryShader`, `tessellationShader` | no | no |
| transform feedback | no | no |
| `shaderFloat16`, `multiDrawIndirect`, `drawIndirectCount` | no | yes |
| `robustness2`, `nullDescriptor` | no | yes |
| descriptor indexing | no | from v9 |
| `samplerFilterMinmax`, `conditionalRendering` | no | yes |
| timeline semaphores | yes, emulated on binary syncobjs (`vk_sync_timeline`) | native |
| dynamic rendering, synchronization2 | yes (extensions) | yes |
| BC textures | if the GPU has them (`has_texture_compression_bc`) | same |

So the extensions that make up Vulkan 1.1 and 1.2 are mostly there as
extensions on v7, but the version stays 1.0 because some 1.1/1.2 core
features are missing (`has_vk1_1 = PAN_ARCH >= 10`). Programs that only check
`apiVersion` will refuse it; `MESA_VK_VERSION_OVERRIDE` can lie about it for
experiments, as on Linux.

The memory model panvk uses on v7: one VM per device with kernel-assigned
addresses (`PAN_KMOD_VM_FLAG_AUTO_VA` for `PAN_ARCH < 10`,
`panvk_vX_device.c:416`). That is exactly what maliwddm gives: a fixed GPU
VA per allocation, assigned at creation. No VM_BIND is needed.

## 3. How a Vulkan ICD is found for a WDDM adapter

From the loader's `LoaderDriverInterface.md`, "Driver Discovery on Windows":

- The loader enumerates DXGI adapters and, for each, reads values from the
  adapter's registry key (the one an INF writes with `HKR`):
  `VulkanDriverName` for 64-bit processes and `VulkanDriverNameWow` for
  32-bit ones on 64-bit Windows. `REG_SZ` or `REG_MULTI_SZ`.
- Each value is "a full absolute path to a JSON manifest file". In an INF:
  `HKR,,VulkanDriverName,%REG_MULTI_SZ%,%13%\malivk.json`; `%13%` is the
  driver store directory the package lands in, so the manifest and the DLL
  never have to be copied to System32.
- In the manifest, a relative `library_path` "is relative to the path of the
  JSON manifest file". `library_arch` ("32" or "64") lets a loader skip a
  driver of the wrong width without loading it.
- `vk_icdEnumerateAdapterPhysicalDevices(instance, LUID, ...)` (required
  from loader interface version 7, Windows only) is how the loader matches
  physical devices to adapters for ordering. Mesa's runtime implements it
  (`vk_instance.c:504`) by comparing `deviceLUID`, so panvk has to report the
  maliwddm adapter's LUID with `deviceLUIDValid`. The shim has the adapter
  handle; `D3DKMTEnumAdapters2` gives its LUID.

The document names no ARM64-specific value. An x64 program on ARM64 runs an
x64 loader, which reads `VulkanDriverName` too. The value is a list, so it
names an ARM64 and an x64 build; see "x64 and x86 programs" in section 11.

For CI and for trying a build by hand, `VK_DRIVER_FILES` (or
`VK_ICD_FILENAMES`) pointing at the manifest bypasses the registry. The test
tool in this branch goes further and loads the ICD itself through
`vk_icdGetInstanceProcAddr`, so it needs no `vulkan-1.dll`. Which Windows has
one: section 11, "The loader".

## 4. WSI: getting a frame into a window

Mesa's Windows WSI (`wsi_common_win32.cpp`) has two swap chains:

- **DXGI**: images are D3D12 resources of a DXGI composition swap chain.
  Chosen only when the driver supplies `win32.get_d3d12_command_queue`
  (`supports_dxgi`, line 963). Only dozen does. Not for us: there is no
  D3D12 on this adapter.
- **CPU ("sw")**: each swap chain image is rendered as usual, then the WSI
  records a copy to a host-visible linear buffer (`WSI_SWAPCHAIN_BUFFER_BLIT`,
  `wsi_configure_cpu_image`, chosen because `wants_linear` is false), maps
  it, copies the rows into a DIB section and `StretchBlt`s it into the
  window's DC (`wsi_win32_queue_present`, line 810). DWM composes the window
  like any GDI window.

The CPU path works for any driver with a host-visible memory type and a
graphics or compute queue, so panvk gets `VK_KHR_win32_surface` and
`VK_KHR_swapchain` for free. Its cost is what the OpenGL ICD pays today
(`0060`, `wgl_panfrost_present`): one GPU copy out of the tiled/AFBC image,
one CPU read of the frame from uncached memory, one GDI blit. At 1024x640
that is fine; at 2560x1440 it is the same wall the GL ICD hits.

panvk passes `sw_device = false` on Linux. On Windows the patch passes
`true`, and it has to: only a "sw" WSI device waits for the copy's fence
before the present reads the buffer (`wsi_common.c:2882`); without it the
CPU would copy a frame the GPU has not finished writing. The same flag keeps
the WSI from asking for `vkGetMemoryFdKHR` and skips the DXGI factory and
DirectComposition device the CPU path never uses.

A faster present later: render into a shared resource the D3D UMD can open
and present (the path DWM's own buffers take, `0034`, `0035`), which is
what Mesa's DXGI swap chain does with D3D12. That needs a Vulkan
external-memory type backed by a runtime resource, and it is not small.

## 5. Memory types

maliwddm has one aperture segment (1 to 2 GB, `segment_calc.h`), every
allocation `CpuVisible`, `Cached` not set, `CacheCoherent` FALSE
(`memory.c`). VidMm therefore maps a `Lock` write-combined, and the shim
keeps that lock for the BO's life (`IOCTL_MALIKM_MAP`). The Mali on the
RK3576 is not IO-coherent.

panvk derives its memory types from the kmod properties
(`get_device_heaps`): `is_io_coherent` and `PAN_KMOD_BO_FLAG_WB_MMAP` need
panfrost uAPI 1.6, and the shim says 1.1. So panvk exposes exactly:

| Type | Flags | Backing |
|---|---|---|
| 0 | DEVICE_LOCAL | an allocation never mapped (imported buffers are meant to land here) |
| 1 | DEVICE_LOCAL, HOST_VISIBLE, HOST_COHERENT | an allocation, write-combined CPU mapping |

One heap, `DEVICE_LOCAL`. On Linux it is sized by `os_get_gpu_heap_size`
from system memory (12280 MiB on the CI runner); the Windows patch caps it
at 1 GB, the smallest size of maliwddm's one aperture segment, which DWM shares.
The memory types are honest for this KMD: no HOST_CACHED type, so CPU reads of
GPU results (the WSI's readback included) are uncached reads. A cached type
would need cached CPU mappings plus cache maintenance the KMD does not
offer.

Two limits panvk does not know about:

- **1 to 2 GB resident for the whole machine** (the segment's commit limit), and
  every BO of the device is listed in every submission (the shim's residency
  rule, `wsubmit`). A Vulkan program that allocates more than what is left
  next to DWM gets allocation failures, not paging.
- **256 allocations per submission** (`walloc_size`): the shim lists the
  BOs a job names first, then as many other live BOs as fit. panvk uses
  fewer, larger BOs than a D3D program (pools), so this matters less.

panvk's tiler heap on v7 is 128 MB grow-on-fault on Linux
(`panvk_vX_device.c:493`). maliwddm has no grow-on-fault, so the shim
creates it whole; the Windows patch makes it 32 MB, the size the D3D and GL
paths settled on (`0053`).

## 6. Synchronisation

On Linux panvk's JM queue uses DRM syncobjs: one `queue->sync` that every
submission signals, semaphores and fences as `vk_drm_syncobj`, VkEvent as a
syncobj, and the binary-to-binary transfer by export/import of a sync file
(`panvk_queue_transfer_sync`). Timeline semaphores are emulated on top
(`vk_sync_timeline`), because panfrost syncobjs have no timeline.

What the shim does today on the WDDM path (`wddm_drm`): syncobjs are
numbers with no state. Create returns a handle, signal and reset do nothing,
and a wait waits for the device's whole queue to go idle
(`D3DKMTWaitForIdle` in a process with no runtime device). That is right for
Gallium Panfrost, which only ever waits on fences it has submitted, and the
KMD runs one in-order queue, so GPU-side waits on earlier work always hold.

For Vulkan it is wrong in ways a program sees: `vkGetFenceStatus` and
`vkGetEventStatus` on something never submitted or reset say "signalled",
and a host-signalled event or a reset fence reads the same as a done one.
So the shim gets per-syncobj state, used only when the Vulkan driver asks
for it (`malikm_syncobj_state(1)`), so that the D3D UMD and the GL ICD keep
today's behaviour bit for bit:

- each syncobj is unsignalled, signalled, or pending on a submission number
  (the shim's `wseq`);
- `SUBMIT` with an `out_sync` makes it pending on that submission; signal
  and reset set the state; the sync-file export/import carries the
  submission number across (as it does today for Gallium);
- a wait is done when every handle (or any, without `WAIT_ALL`) is
  signalled or pending on a submission known complete. A submission is
  known complete after a `WaitForIdle`, or when the KMD's statistics escape
  says nothing is queued or running. A zero timeout never blocks; a nonzero
  one waits for idle, as today. An unsignalled syncobj with no submission
  behind it returns `ETIME` at once, and with `WAIT_FOR_SUBMIT` and a
  timeout it is polled until something submits it or the time runs out.

At WDDM 2.0 the KMD could give each submission a monitored fence that a
process waits on with `D3DKMTWaitForSynchronizationObjectFromCpu`, which
would make waits per submission instead of per device. Not needed for the
minimal path, and it is the same work the D3D UMD's waits want
(WDDM2.md 5.3), so it should be done once for both.

## 7. DXVK and the rest

DXVK 2.x requires a Vulkan 1.3 device and, for any D3D11 feature level of
10_0 and up, `geometryShader` and transform feedback (stream output); 11_0
adds tessellation. panvk sets `geometryShader = false` and
`tessellationShader = false` on every architecture, has no
`EXT_transform_feedback`, and on v7 is a 1.0 device without `robustness2` or
`nullDescriptor`, which DXVK also requires. So DXVK will not create a device
on the G52, at any feature level, and nothing short of geometry and
tessellation shaders in panvk (Mali has no hardware stages for either; they
would be emulated in compute, as Asahi's Honeykrisp does, months of work)
changes that. VKD3D-Proton needs far more. Zink (OpenGL on Vulkan) would
work in principle but gives nothing over the GL ICD we already run on
Panfrost directly.

Said plainly: Vulkan on this GPU is for Vulkan programs that ask for little
(samples, simple engines, compute, `vulkaninfo`), not a way to D3D11 FL 11_0
or to D3D12 games.

## 8. What was built on `vulkan-panvk`

- `mesa-patches/vulkan/` (applied only by the Vulkan job in `mesa.yml`, after the shared
  series; see section 10 for why not in `mesa-patches/`):
  - building panvk for Windows: the exports from `vulkan_api.def`,
    `vk_drm_syncobj.c` and the libdrm sync provider compiled into it, the
    POSIX calls the compiler found;
  - Windows enumeration: one physical device on the fd `malikm_open()`
    returns (maliwddm through D3DKMT; `MALIKM_FAKE` in CI), no
    `drmGetDevices2`, the adapter's LUID reported;
  - a build ID from the Mesa version where there is no ELF note;
  - a 32 MB tiler heap and a heap of at most 1 GB on Windows;
  - the device's libdrm sync provider (`vk_device_set_drm_fd` is an inline
    that finds no libdrm in files built without `HAVE_LIBDRM`);
  - `VK_KHR_surface`, `VK_KHR_win32_surface` and `VK_KHR_swapchain`, and the
    WSI's CPU swap chain as a "sw" device.
- `win32-compat/`: `drmGetCap`, `drmGetDevice2`, `drmFreeDevice`,
  `drmSyncobjQuery2`, `drmSyncobjTimelineSignal`, a minimal `drmDevice`,
  `sched.h`; per-syncobj state behind `malikm_syncobj_state()`; the
  adapter's LUID (`malikm_adapter_luid()`). Default behaviour unchanged.
- `mesa.yml`, job "Vulkan ICD, panvk (ARM64)": the ARM64 build (the GL ICD's
  configuration plus `-Dvulkan-drivers=panfrost`), the manifest, and the
  test tool against the emulated driver.
- `tools/windows/vkprobe.cpp`: loads the ICD directly, prints what
  `vulkaninfo` would (version, limits, memory types, queues, formats,
  extensions), then creates a device, a buffer, a fill and a copy, a render
  pass clearing an image, and with `--window` a Win32 surface and swap chain
  that presents a few cleared frames.
- `drivers/maliwddm/maliwddm.inf`: `VulkanDriverName` pointing at
  `%13%\malivk.json` next to `malivk_arm64.dll`. Only on this branch.

### What CI shows (emulated kernel driver, 2026-11-25)

`mesa.yml`, job "Vulkan ICD, panvk (ARM64)", run 45549976958 on `8a4c5fa`,
green. `malivk_arm64.dll` is an ARM64 DLL that imports only KERNEL32,
USER32, GDI32 and an api-ms-win-core set, and exports the three
`vk_icd*` entry points. vkprobe against it:

- No Mali and no emulation: the instance is created and reports 0 physical
  devices (exit 2), with the shim's "cannot open \\.\MaliG52, and no
  maliwddm adapter".
- With `MALIKM_FAKE=1`: one device, "Mali-G52 r1 MC3", apiVersion 1.0.354,
  driver "panvk, Mesa 26.2.0", conformance 0.0.0.0; 130 device extensions;
  `geometryShader` 0, `tessellationShader` 0, BC/ETC2/ASTC 0 (the emulated
  GPU reports none; the board's answer may differ); two memory types as
  in section 5; one queue family (graphics, compute, transfer), no
  timestamps.
- Every fence and event answer right: a new fence is not ready and a wait
  of 0 or 20 ms times out, a signalled one is ready and not after a reset,
  an event reads reset, set, reset; a submitted fence signals.
- 61 job chains submitted through the shim for the fill, copy, clear and
  the presents. Their results are not judged: nothing executes them.
- The window: a Win32 surface (3 formats), a 640x480 swap chain of two
  B8G8R8A8 images, 8791 frames presented in 3 s through the CPU path.
  That rate means nothing for the board (no GPU work, no wait); it shows
  the acquire, submit, fence and blit loop does not stall or leak.

What CI cannot show: that the jobs panvk builds run correctly on the G52,
that the shim's waits on maliwddm (D3DKMTWaitForIdle, the statistics
escape) answer as the emulated ones do, and the speed of the readback.

## 9. Board test plan

JLCLab (LCKFB) TaishanPi 3M on HDMI, Windows 11 23H2. Use the `wddm-mali-g52-driver-arm64`
artifact of this branch's CI run (the `vulkan-panvk` PR lists it). It is the
normal maliwddm package plus `malivk_arm64.dll`, `malivk.json` and
`vkprobe.exe`.

1. Install the package the usual way (INSTALL.txt in the artifact), then
   reboot. Check the registry entry and the file it names:

   ```
   reg query "HKLM\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}" /s /v VulkanDriverName
   dir C:\Windows\System32\DriverStore\FileRepository\maliwddm.inf_arm64_*\malivk*
   ```

2. Run `vkprobe.exe` from the artifact folder. With no argument it loads
   `malivk_arm64.dll` from beside itself and sets
   `PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1` for itself. Expect "Mali-G52",
   apiVersion 1.0, two memory types and one queue family. The fill, copy
   and 256x256 clear must read back as written. This is the first GPU
   work through panvk. A wrong value or a TDR here is a kernel-interface
   problem, not a WSI one.
3. `vkprobe.exe --window 10`: a window cycling colours for ten seconds,
   then the frame rate.
4. Through the real loader. Windows 11 23H2, the newest this
   chip runs, has no `vulkan-1.dll`: install LunarG's Vulkan runtime for
   ARM64 first (`VulkanRT-ARM64-<version>-Installer.exe`). Then set
   the variable for every program and sign out and back in:

   ```
   setx /M PAN_I_WANT_A_BROKEN_VULKAN_DRIVER 1
   vkprobe.exe loader
   vulkaninfo --summary
   vkcube
   ```

   `vkprobe.exe loader` must find the same device as step 2. If it finds
   none, the loader did not take `VulkanDriverName`. In that case, set
   `VK_DRIVER_FILES` to the `malivk.json` path from step 1 and run it again
   to tell the registry apart from the ICD.
5. On failure, collect the vkprobe output, a run with `MALIKM_TRACE=1`,
   `C:\mali\` logs and System events 4101 (TDR).
6. Regression: the desktop, FurMark (OpenGL) and a D3D11 program behave as
   on `main`.

Back out: install a package from `main`, which has no `VulkanDriverName`,
and `reg delete "HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\Environment" /v PAN_I_WANT_A_BROKEN_VULKAN_DRIVER /f`.

## 10. Board results, 2026-11-26

Windows 11 23H2, package from CI run 45785802923 (maliwddm 8.45.21.568).

| Check | TaishanPi 3M | ROCK 4D (12 GB) |
|---|---|---|
| `vkprobe.exe`: device, sync, fill+copy, 256x256 clear | all correct | not run |
| `vkprobe.exe --window 10` | 63 frames in 10.09 s (6.2/s) | not run |
| LunarG SDK 1.4.363.1 loader, `vulkaninfo --summary` | not run (no disk space) | GPU0 panvk, apiVersion 1.0.354 |
| `vkcube --c 300` | not run | 300 frames in 50.1 s (about 6/s), exit 0 |
| TDR (event 4101), dwm crashes, D3D (`d3dprobe`) | none, D3D unaffected | none |

The loader finds the ICD through `VulkanDriverName` with no
`VK_DRIVER_FILES`. Programs still need `PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1`
(`setx /M`, then sign out and in). The frame rate is the WSI's CPU path
(section 4), not the GPU.

## 11. The Mali-G610 (RK3588)

On by default. `G610Vulkan` 0 and a restart switch it off (one line,
administrator prompt):

```
reg add "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7410\0\Device Parameters" /v G610Vulkan /t REG_DWORD /d 0 /f
```

Then a program sees no Vulkan device. No update writes the value, so a 0 or
1 of your own stays. The variable `PAN_I_WANT_A_BROKEN_VULKAN_DRIVER` is only
needed on the G52: Mesa asks for it on v7 on every system, and on the G610 on
none.

What a program gets: Vulkan 1.4, without conformance (panvk's G610 results
are from Linux), one graphics and compute family with two queues, timeline
semaphores, buffer device address. No sparse binding, no capture and replay of
addresses, no geometry or tessellation shaders, so no DXVK. Windows are drawn
by the CPU copy of section 4.

### What was missing, and what was done

panvk's CSF backend (Mesa `src/panfrost/vulkan/csf`) expects what Linux
panthor gives. Before this branch maliwddm had one VM, one group and one
queue for everyone.

| panvk wants | maliwddm and the shim had | Now |
|---|---|---|
| a group with three queues: vertex/tiler, fragment, compute | one queue | GROUP_CREATE with 2 to 4 queues (unless `G610Vulkan` is 0) makes a real group in the KMD, in the shared VM |
| waits between submits on different queues | dxgkrnl's order on one queue | the next stream after a wait is marked `MW_CSF_QUEUE_AFTER_ALL`, and the KMD starts it when everything the program had submitted before is done |
| timeline syncobjs, point 0 of one, a reset that empties it | point 0 and the reset only knew binary fences | as `drm_syncobj.c` |
| VM_BIND at addresses of its own | the KMD picks an address when a buffer is created | panvk takes the KMD's addresses, as on the G52 |
| the descriptor ring mapped twice in a row | one mapping per buffer | a buffer of twice the size: an allocation runs over the end instead of wrapping |
| buffers uncached for the GPU (events, query results) | everything cached | `MW_ALLOC_GPU_UNCACHED`, set when the buffer is created |
| CPU-cached buffers, with cache maintenance from user mode | WDDM maps them write-combined, and Windows traps the instructions | not offered: memory types as in section 5 |
| sparse binding | nothing to bind | not offered |
| tiler heaps | already there | unchanged |

The three queues cannot share one. A command buffer's vertex, fragment and
compute streams wait for each other in both directions (`SYNC_WAIT64` on
counters in memory), so the first in a single queue would wait for one
behind it. Each queue also keeps registers from one stream to the next.
For the same reason the streams of one command buffer always go in one DMA
buffer.

A command names its group and queue (`MW_CSF_COMMAND`); Render refuses a
group the device did not make. A GPU error in a Vulkan group ends that group
alone and the program gets `VK_ERROR_DEVICE_LOST`. An MMU fault still ends
every group: there is one address space, unless
[`G610ProcessAs`](GPU-PROCESS-AS.md) is 1 (not board-tested).

With the other settings of the G610:

- `G610Csg` 1: dwm's group has a higher priority than any Vulkan group, so
  its frames get the cores first. A Vulkan program cannot ask for that
  priority.
- `G610Csg` 2: no Vulkan groups. Its preemption hands back unfinished work,
  and a Vulkan group's cannot be taken up again.
- `CsfIsolate` 1: another program's GPU error leaves a Vulkan program
  running. A TDR ends every Vulkan group with work queued, whoever caused
  it, because that work cannot be run a second time; idle ones stay.
- `GpuDvfs`: Vulkan work counts as load like any other.

### What it costs when no program uses it

Nothing on the GPU. The setting only allows groups. A group, its tiler heap
and its buffers are made in `vkCreateDevice`, and go with the device or the
process. Until then dwm, the clock governor and the desktop's groups are as
with `G610Vulkan` 0; the driver's trace has five more counters.

A program that only looks (`vkEnumeratePhysicalDevices`) gets a kernel device
and context, as with Direct3D or OpenGL, and no GPU memory. `mesa.yml` checks
that with `vkprobe --enumerate`.

What does change without anybody asking: programs that prefer Vulkan where
they find it now use it. If one misbehaves, choose another renderer in it, or
switch Vulkan off.

### The loader

Programs load `vulkan-1.dll`, which finds this driver.

- **Windows 11 24H2 and later have one**, Microsoft's build of the Khronos
  loader (1.3.300 in build 26200), in System32 and SysWOW64. ARM64, x64 and
  x86 programs find panvk through it (`mesa.yml`, "Each program through the
  loader Windows has"). It being 1.3 does not matter: a program still gets a
  1.4 device.
- **Windows 11 23H2 and earlier have none.** Some programs bring one. For
  the others install LunarG's
  [Vulkan runtime for ARM64](https://vulkan.lunarg.com/sdk/home#windows).

The package brings none, on purpose. Tried with Windows' own pnputil on build
26200, with a file the INF copies with `COPYFLG_NO_OVERWRITE`:

| | Result |
|---|---|
| a file of that name is there first | it stays, also when our package is removed |
| ours is there, our package is updated, then removed | ours stays, then goes |
| ours is there, another installer replaces it, then our package is removed | **the other installer's file is deleted** |

The last one would take away a runtime the user installed. And the RK3588's
drivers are for 24H2 and later, where nothing is missing.

### Limits

- Four queues at once for the whole machine. Each `VkQueue` is one, so a
  program that asks for both of the family's queues takes two. The next
  `vkCreateDevice` gets `VK_ERROR_TOO_MANY_OBJECTS` and a line on stderr.
- 1 to 2 GB for all programs, and no protection between them, as on the G52.
  Every process shares one 4 GB GPU address range, so this cannot grow much
  past that, and what a program uses stays pinned in RAM.
- No pipeline cache on disk: Mesa's does not work on Windows, so a program
  compiles its shaders again at each start.
- One DMA buffer that runs longer than 2 s is a TDR, which every program
  sees. Compute programs must split their work.
- After a TDR or an update of the driver a program gets
  `VK_ERROR_DEVICE_LOST`. A new `VkDevice` on the same `VkInstance` works
  again; it is on a kernel device of its own. No board has shown it yet.
- dxgkrnl reports fences in order, so the desktop waits for a long Vulkan
  job, also with `G610Csg` 1.

### Is that worse than with Direct3D and OpenGL?

| | With Vulkan | Direct3D, OpenGL, OpenCL today |
|---|---|---|
| A wrong shader writes into another program's buffers | **Worse than Direct3D and OpenGL.** Shaders can use plain GPU addresses (`bufferDeviceAddress`), which nothing checks | Direct3D shaders check the size of a buffer; OpenGL 3.1 shaders cannot write to one. OpenCL kernels use plain addresses too, and OpenCL is on by default |
| A program reads another's memory on purpose | the same | the same: any program can hand the driver a command stream of its own ([GPU-ISOLATION.md](GPU-ISOLATION.md)) |
| Four queues for everybody | **only Vulkan has this limit.** It takes nothing from the others: they share a group of their own | no such limit |
| A job over 2 s | the same reset; more likely, because compute programs run on Vulkan | the same reset. OpenCL cuts long jobs into pieces |
| Who loses work in that reset | **worse for Vulkan programs:** all with work queued lose their device | programs other than the guilty one go on |
| Graphics memory runs out | the same pool; a language model fills it more easily than a game | the same pool |
| Suspend and hibernation | the same: not handled | the same: not handled |

For somebody who does nothing special: the driver alone changes nothing. A
program that uses Vulkan by itself can hit the first, third and fifth row.

### Getting a frame to the window

| | Copies on the GPU | Copies on the CPU |
|---|---|---|
| GDI, the default | 1: the tiled image into a linear buffer | 2, the first out of write-combined memory: into a bitmap, then into the window. The compositor's own upload comes on top |
| `MALI_VK_PRESENT=flip` | 2: into a shared Direct3D 11 texture, then into the back buffer of a flip-model swap chain | none |

`MALI_VK_PRESENT` is an environment variable of the program
([SETTINGS.md](SETTINGS.md)). It is off by default. On the board
(15.8.8.272) `vkprobe` presented 1450 frames a second with it, but `vkcube`
stopped twice after a GPU engine timeout. What was changed for that has not
been on a board yet. If Direct3D refuses, the program gets GDI and says so on
stderr.

FIFO (vsync) waits for the compositor. Before, it did not, so older frame
rates here are those of what is now `IMMEDIATE`. `MAILBOX` exists with `flip`
only.

The way to no copy at all, in two steps:

1. `IPresentationManager` (Windows 11) presents textures the program made
   itself, so the image of a swap chain can lie on what the compositor reads:
   one copy, tiled to linear. Direct3D 11's own swap chain cannot do that, it
   shows a program only its current back buffer. `vkprobe --presentation`
   says whether Windows allows it with our driver.
2. Rendering straight into that linear texture: no copy, but without tiling
   and AFBC the drawing itself is slower. To be measured, not assumed.

After that the compositor's frame is still copied to the screen by the CPU at
each flip ([G610-M4.md](G610-M4.md), "Present cost"); that is not Vulkan's.

### x64 and x86 programs

Windows runs them under emulation, and each loads a driver of its own
architecture. The package has panvk built for ARM64, x64 and x86, each with a
manifest. `VulkanDriverName` lists the two 64-bit ones: a loader goes on past
the DLL that is not for its process. `VulkanDriverNameWow` names the 32-bit
one. The driver's own code (the shader compiler first of all) then runs
emulated too; the GPU's work does not.

An ARM64X forwarder, as for Direct3D and OpenGL, is not needed here.

An ARM64EC build runs the driver as native code inside an x64 program.
`vulkan-arm64ec.yml` makes one: clang-cl needs two one-line changes in Mesa's
headers (clang defines `__x86_64__` for ARM64EC too) and `/machine:arm64ec`
for the archiver and the linker, and an x64 `vkprobe` ran on it over the
emulated G610. It is not in the package yet. It could take the place of the
x64 build, after a board has compared the two. There is no such thing for
x86.

### Open

1. Board time. What is new since the results below has run on emulated
   drivers only: recovery after a lost device, waits, `flip`, x64 and x86.
2. The one segment and the one address space. One program can fill the
   segment for everyone, dwm.exe included, and a shader with a wild pointer
   can write into another program's buffers. The second is what
   [`G610ProcessAs`](GPU-PROCESS-AS.md) ends (off until its board test);
   the first needs WDDM 2.0 GpuMmu ([WDDM2.md](WDDM2.md)).
3. A conformance run (Khronos CTS). None was made on Windows.
4. More than four queues. The GPU has eight group slots and the driver keeps
   two for the desktop and the other programs; more needs groups that take
   turns on a slot, which `G610ProcessAs` has.
5. A TDR ends every Vulkan program with work queued, also the innocent.
6. Shaders are compiled again at each start: no cache on disk.
7. Suspend and hibernation: the driver does not stop or restart the GPU's
   firmware around them, for any API. Not tested.

### Board results, 2026-12-22

TaishanPi 4M, Windows 11, `G610Vulkan` 1:

| Check | Result |
|---|---|
| `vkprobe.exe`, directly and through the system's Vulkan loader | every judged line ok: fences, fill+copy, clear tiled and linear, square, 32 chained compute submits |
| `vkprobe.exe --window` | about 365 frames a second, no faults |
| `vulkaninfo`, `vkcube --c 600` | exit 0 |
| llama.cpp b13595, Qwen2.5-0.5B Q4_0, `-b 2 -ub 2` | the text is the CPU's; 8.0 tokens a second, prompt 11.1 (`llama-bench`), about 9 s before the first token |

An older `vkprobe` said "clear 256x256: WRONG" here. That was the tool: it
copied the image without waiting for the render pass.

### Tests without a board

- `tests/g610-host` (`csf-wddm-host`): the KMD's groups on a simulated G610:
  streams that wait for each other, waits across queues and groups, errors,
  resets, late DMA buffers, and `CsfIsolate` with `G610Csg` 1.
- `tests/panthor-shim-host`: panvk's queue calls through the shim to that
  KMD, with one DMA buffer at a time on the GPU.
- `tests/umd-lost-host`: the device lost at each kernel call of a `VkDevice`,
  and the next one made after it.
- `tests/vulkan-host`: the default for each chip, and that the INF does not
  write the setting.
- `mesa.yml`, "Vulkan ICD, panvk": `vkprobe` on the emulated G610, for each
  architecture: with `G610Vulkan` not set, 0 and 1, only looking for devices,
  six devices at once, and the device lost at each request. "Vulkan through
  the loader": ARM64, x64 and x86 programs on ARM64 Windows, with a loader
  built from Khronos' source and with the one in Windows. Nothing executes
  the shaders there.

### Board test

TaishanPi 4M, `G610Vulkan` not set, `G610Csg` 1
and `CsfIsolate` 1. Stop at the
first failure and collect the program's output, a run with `MALIKM_TRACE=1`,
`C:\mali\log\*-vk.txt`, `reg export` of the `maliwddm` trace key and
Display events 4101.

1. With `G610Vulkan` 0: `vkprobe.exe` prints 0 physical devices, and the
   desktop is as before. Then delete the value.
2. `vkprobe.exe`: "Mali-G610", apiVersion 1.4, one queue family of two
   queues. "fill+copy", "compute, 32 chained submits" and the lines
   "clear 256x256", "clear, linear", "clear + square" and "shared memory" say
   ok, and the
   last line is `result: sync ok, gpu ok`. "clear, no dependency" may say
   WRONG: its copy does not wait for the pass, and on the G610 it runs on
   another queue. Of the others, wrong only in the "same command buffer" is
   a lost wait between queues; wrong "after the fence" too means the
   fragment job wrote nothing (only the square wrong: the vertex/tiler
   queue or the heap). Then look for `CsfCsFault`, `CsfCsFatal` and
   `CsfMmuFaultStatus` in the trace key.
3. `vkprobe.exe --window 10`: colours cycle for ten seconds.
4. `vulkaninfo --summary` through the loader: GPU0 is the Mali-G610 with
   driver panvk. A full `vulkaninfo` ends without an error.
5. `vkcube --c 600`: the cube turns, no torn or missing faces, exit 0.
6. llama.cpp's Vulkan backend, as in "Programs that are not ours" below.
7. `vkcube` next to FurMark and Edge for five minutes: no TDR, no black
   window.
8. `vkprobe.exe --devices 5`: four devices, `VK_ERROR_TOO_MANY_OBJECTS` for the
   fifth, `devices: ok`. Isolation: with `CsfHangTest` 1 and `vkcube` running, `m5test csf
   hangdev`. The screen stops for about 2 s; FurMark or Edge go on. `vkcube`
   may end with a lost device (`CsfClientsLost` 1); started again, it runs.
   Then `CsfHangTest` 0.
9. After a boot with only steps 2 to 7: `CsfRecoveries` and `CsfClientDropped` 0, `CsfResetsFull` 0, no
   event 4101. `d3d11diff` and FurMark's score as before. With `GpuDvfs` 1,
   `GpuDvfsMHz` goes up under `vkcube` and down after it.

Back out: `G610Vulkan` 0 and a reboot.

### Programs that are not ours

`vulkan-apps.yml` builds vkcube, vulkaninfo and llama.cpp for ARM64 (artifact
`vulkan-apps-arm64`). It is started by hand:
`gh workflow run vulkan-apps.yml --ref <branch>`.

Use this build of llama.cpp, not its own Windows ARM64 release: that one is
compiled for ARMv8.7, and the RK3588 is ARMv8.2.

llama.cpp on this driver needs two options:

- `-b 2 -ub 2`: the batch size that has run on a board. See "Batch size"
  below for others.
- `-fit off` (not in `llama-bench`). Otherwise llama.cpp keeps 1 GB free and
  puts nothing on the GPU.

```
llama-completion -m model.gguf -ngl 99 -fit off -c 512 -b 2 -ub 2 -n 48 --temp 0 --seed 1 -no-cnv -p "The capital of France is Paris. The capital of Germany is"
```

The same line with `-dev none` in place of `-ngl 99 -fit off` runs on the CPU.
The GPU's text must begin like the CPU's. `test-backend-ops` compares single
operations with the CPU, but it also says OK when only zeros come back, so it
does not replace the text.

#### Batch size

Measured without a board (Qwen2.5-0.5B Q4_0, one prompt batch, the shaders
compiled on the CI machine; memory is the whole process):

| `-b` and `-ub` | Compile time, all shaders | Memory, peak |
|---|---|---|
| 1 | 0.7 s | 671 MB |
| 2 | 2 s | 713 MB |
| 4 | 11 s | 910 MB |
| 8 | 167 s | 1265 MB |
| 16, 32, 64 | 3 s | 1115 to 1177 MB |
| 128 | 11 s | 1616 MB |

Do not use 8: Mesa's compiler takes 33 s for each of five shaders. The last
batch of a prompt can be smaller than `-ub`, so 5 to 7 left over tokens may be
slow too (not measured). 16 to 64 may not fit in the 1 GB heap; if the program runs out of device
memory, go back to 2.

#### Where the time goes

TaishanPi 4M, driver 4.28.34.635, GPU at 750 MHz and 100 % busy,
`llama-bench -m model.gguf -ngl 99 -b 2 -ub 2 -p 32 -n 32`:

| Setting | Prompt, tokens/s | Text, tokens/s |
|---|---|---|
| none | 11.1 | 8.0 |
| `GGML_VK_DISABLE_GRAPH_REPLAY=1` | 10.9 | 7.9 |
| `GGML_VK_DISABLE_F16=1` | 10.9 | 8.0 |
| `GGML_VK_FORCE_MMVQ=1` (integer dot product) | 9.9 | 6.8 |

Nearly all of it is `MUL_MAT_VEC` on the GPU (`GGML_VK_PERF_LOGGER=1` shows
the operations). Submits and the CPU are not the limit.

Leave `GGML_VK_MAX_NODES_PER_SUBMIT` alone: with 25 or less the program's
work got lost on that driver and the text was empty lines, with no error.
Newer drivers report a lost device instead ("group N is lost" on stderr).
