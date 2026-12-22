# SPDX-License-Identifier: GPL-2.0
# Built inside Mesa's tree: CI copies this directory to src/gallium/geom-host
# and adds the subdir (see .github/workflows/geometry.yml).
prog_geom_glslang = find_program('glslangValidator', 'glslang', native : true)

geom_shaders = []
foreach s : ['draw.vert', 'draw.frag', 'tri.geom', 'invocations.geom',
             'quad.geom', 'twostrips.geom', 'dynamic.geom', 'cull.geom',
             'points.geom', 'widelines.geom', 'wireframe.geom',
             'linesadj.geom', 'triadj.geom']
  geom_shaders += custom_target(
    'geom_' + s.underscorify(),
    input : 'shaders' / s,
    output : s + '.h',
    command : [prog_geom_glslang, '-V', '--quiet', '--vn', s.underscorify(),
               '-o', '@OUTPUT@', '@INPUT@'],
  )
endforeach

executable(
  'geom-host',
  ['test.c', geom_shaders],
  include_directories : [inc_gallium, inc_gallium_aux, inc_include, inc_src,
                         inc_panfrost, inc_poly],
  link_with : [libpanfrost_geom, libpoly_nir, libllvmpipe, libws_null,
               libgallium],
  dependencies : [driver_panfrost, dep_llvm, dep_libdrm, dep_thread, dep_m,
                  idep_nir, idep_vtn, idep_mesautil],
)
