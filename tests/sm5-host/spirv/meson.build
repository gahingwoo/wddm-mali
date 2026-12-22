# test.c with the compute shaders by way of SPIR-V (mesa-patches/0150), in
# Mesa's build: the "sm5-host" job of mesa.yml copies tests/sm5-host to
# src/gallium/sm5-host and adds both directories to src/gallium/meson.build.
executable(
  'sm5-host-spirv',
  files('../test.c'),
  c_args : ['-DSM5_SPIRV', '-w'],
  include_directories : [
    include_directories('../compat', '../tpf', '../../frontends/d3d10umd'),
    inc_include, inc_src, inc_gallium, inc_gallium_aux, inc_gallium_drivers, inc_gallium_winsys_sw,
  ],
  link_with : [dxbc_nir_libs, libgallium, libws_null],
  dependencies : [driver_softpipe, idep_nir, idep_vtn, idep_mesautil],
  build_by_default : false,
)
