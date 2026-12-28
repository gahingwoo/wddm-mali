# Third-party code

This repository is GPL-2.0 ([LICENSE](LICENSE)). The driver package also
holds the code below. The texts are in [LICENSES.txt](LICENSES.txt).

| In the package | Contains | Licence |
|---|---|---|
| `maliwddm.sys` | written here; register sequences from mainline Linux | GPL-2.0 |
| `maliumd_*.dll`, `maligl_*.dll`, `malivk_arm64.dll`, `malicl_arm64.dll` | Mesa 26.2.0 with `mesa-patches`, `mesa-patches/vulkan` or `mesa-patches-cl` | MIT, a few files under other permissive licences (each file's SPDX line) |
| the same DLLs | `win32-compat`, `include` | GPL-2.0, written here |
| `maliumd_*.dll` | Direct3D 9: `src/gallium/frontends/d3d10umd/D3D9*` of [virtio-win-mesa](https://github.com/arehnman/virtio-win-mesa) at 76c095bb (Mesa patch 0190), its shader translator from Mesa's former Gallium Nine | MIT |
| `maliumd_*.dll` | `video`: Rockchip MPP, mainline Linux and Alliance for Open Media parts | see [video/README.md](video/README.md) |
| `malicl_arm64.dll` | LLVM and Clang 20, libclc | Apache-2.0 with LLVM exceptions |
| `malicl_arm64.dll` | SPIRV-Tools | Apache-2.0 |
| `malicl_arm64.dll` | SPIRV-LLVM-Translator | University of Illinois/NCSA |
| `malicl_arm64.dll` | the Rust standard library | MIT OR Apache-2.0 |
| `OpenCL.dll` | Khronos OpenCL ICD Loader | Apache-2.0 |
| `opencl/clinfo.exe` | Oblomov/clinfo | CC0-1.0 |

`.github/workflows/mesa.yml` and `opencl.yml` name the exact version of each
and build them. The source of a package is this repository at the commit in
its `INSTALL.txt`.

## Firmware

The Mali-G610 needs Arm's `mali_csffw.bin`. It is not in this repository or
the package. linux-firmware has it under `LICENCE.mali-csffw-vpu`, which
allows redistribution of the whole with a copy of the licence.
