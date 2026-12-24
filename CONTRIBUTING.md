# How to help

English | [简体中文](CONTRIBUTING.zh-CN.md)

A GPU driver sounds harder than it is: most of the logic here is plain C with
tests that run on Linux, without a GPU, without Windows.

A bug, or a board it runs on: open an
[issue](https://github.com/gahingwoo/wddm-mali/issues/new/choose). Another
RK3588 board: [RK3588-OTHER-BOARDS](docs/RK3588-OTHER-BOARDS.md). A page that
was wrong: the pencil on GitHub is enough.

## Get it and test it

On Linux (or WSL), with git, gcc, make and python3:

```sh
git clone https://github.com/gahingwoo/wddm-mali
cd wddm-mali
tools/checks/run.sh             # all quick tests, 1 minute
tools/checks/run.sh gpuclk      # only those with "gpuclk" in the name
```

## Build it, without a Windows computer

The driver is built by GitHub, in a pull request or in your own fork. In your
fork:

1. Open **Actions** and enable it. Push your branch.
2. Once per fork: **Mesa** > **Run workflow** > your branch. That is the part
   that runs inside programs, about 20 minutes.
3. **CI** > **Run workflow** > your branch, about 5 minutes. The run then has
   the artifact `wddm-mali-g52-driver-arm64`, test-signed.

After that a change of `drivers/` needs step 3 only, a change of
`mesa-patches/` both.

## Try it on a board

Test signing has to be on (`bcdedit /set testsigning on`, then a restart). On an
RK3588 install the released
[woa-rockchip](https://github.com/gahingwoo/woa-rockchip) driver package first:
it brings the GPU's firmware. Unpack the artifact, and as administrator:

```
install.cmd
```

It stages the driver and restarts; the new one starts with the restart. Do not
use `pnputil /add-driver ... /install`: that swaps the driver under the running
desktop, and the next shutdown can hang.

**The screen stays black:** nothing is broken for good. Hold the power off;
after a few failed starts Windows opens Automatic Repair. Troubleshoot >
Advanced options > Command Prompt, find the Windows drive (here `C:`), and
turn the driver off:

```
reg load HKLM\S C:\Windows\System32\config\SYSTEM
reg add HKLM\S\ControlSet001\Services\maliwddm /v Start /t REG_DWORD /d 4 /f
reg unload HKLM\S
```

Windows then draws with the CPU again, and you can install another build. Set
`Start` back to 3 before you do.

## Send a pull request

`git commit -s`, push, open it against `main`. One topic each; a draft with a
question is fine. Say whether it ran on a board: which one, which Windows
build, what you saw. "Not tested on a board" is a fine answer. Name the source
of code or register values from elsewhere (Linux, Mesa, a manual). A new
registry setting gets a line in [SETTINGS](docs/dev/SETTINGS.md); something that
could cost a person their picture starts switched off.

Three checks run by themselves: the quick tests and the repository rules, a
minute each, and the driver build when `drivers/` changed, 5 to 10 minutes.
When GitHub is busy they wait longer. Your first pull request waits for a
maintainer to start them; your own fork never waits for us.

`-s` adds a Signed-off-by line: you wrote this or may pass it on
([DCO](https://developercertificate.org/)). Forgot it?
`git rebase --signoff origin/main`. You stay the author of your commits.

## Where things are

| You want to change | Look in |
| --- | --- |
| Screens: hot-plug, sizes, rotation | `drivers/maliwddm/hpd.c`, `hdmi.c`, `display.c`, `rotate.h` |
| A setting | `drivers/maliwddm/maliwddm.h`, [SETTINGS](docs/dev/SETTINGS.md) |
| Temperature, clock | `drivers/maliwddm/perfdata_calc.h`, `gpuclk_calc.h` |
| Video decode | `video/vdec.c` |
| Direct3D, OpenGL, a game that draws wrong | `mesa-patches/` |
| Memory, submitting work | `drivers/maliwddm/memory.c`, `command.c` |

How the parts fit together: [overview](docs/dev/overview.md).
