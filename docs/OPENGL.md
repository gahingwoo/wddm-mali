# OpenGL versions

English | [简体中文](OPENGL.zh-CN.md)

Every program gets **3.1**, with the old functions (`glBegin` and so on).
3.3 and 4.0 are there to try. On the Mali-G610 (TaishanPi 4M) 4.0 passed its
own tests on 25 December 2026, but one benchmark (GiMark) reset the GPU. That
fix has not run on a board yet. On the Mali-G52 one test failed; the same goes
for its fix.

## Try 4.0

For one program, in the Command Prompt that starts it:
`set PAN_MESA_DEBUG=gl40` (or `gl33`, `gl31`).

For all programs, as in [settings](user-settings.md): `UmdGlVersion` 40, 33 or
31. Programs started afterwards use it.

With 40 a program gets:

| It asks for | It gets |
|---|---|
| no version, or up to 3.1 | 4.0 with the old functions |
| 3.2 to 4.0, core profile or no profile named | 4.0 core |
| 3.2 to 4.0, compatibility profile | 4.0 with the old functions |
| 4.1 or later | refused |

## Known limits

- Geometry and tessellation shaders run as compute shaders: slower than on a
  GPU that has them.
- `double` is computed in software, about 75 to 95 times slower than `float`.
- Primitives for different layers or viewports are drawn layer by layer.
- Quad strips and polygons drawn as lines show the lines between their
  triangles.
- It is not a conformant implementation. Test results:
  [OPENGL-4.md](dev/OPENGL-4.md).
