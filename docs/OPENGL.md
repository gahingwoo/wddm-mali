# OpenGL versions

English | [简体中文](OPENGL.zh-CN.md)

| GPU | Highest version | State |
|---|---|---|
| Mali-G610 (RK3588) | **4.0** | board-tested on the TaishanPi 4M |
| Mali-G52 (RK3576, RK3566) | 3.1 | 3.3 and 4.0 are there to try (below) |

## What a program gets on the Mali-G610

| It asks for | It gets | Before |
|---|---|---|
| no version (older programs) | 3.1 with the old functions (`glBegin` and so on) | the same |
| up to 3.1 | 3.1 with the old functions | the same |
| 3.2 to 4.0, core profile or no profile named | 4.0 core | refused |
| 3.2 to 4.0, compatibility profile | 4.0 with the old functions | refused |
| 4.1 or later | refused | refused |

A program that asks for no version and then looks for 3.2 or later still finds
3.1. For such a program: `set PAN_MESA_DEBUG=glcompat`.

## Another version

For one program, in the Command Prompt that starts it: `set PAN_MESA_DEBUG=gl31`
(or `gl33`, `gl40`).

For all programs, as in [settings](user-settings.md): `UmdGlVersion` 31, 33 or
40. Programs started afterwards use it.

## Known limits

- Geometry and tessellation shaders run as compute shaders: right, but slower
  than on a GPU that has them.
- `double` is computed in software, about 75 to 95 times slower than `float`.
- Primitives for different layers or viewports are drawn layer by layer.
- Quads drawn as lines show the line between their two triangles.
- It is not a conformant implementation. Test results:
  [OPENGL-4.md](dev/OPENGL-4.md).
