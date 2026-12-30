# maliwddm on another RK3588 board

English | [简体中文](RK3588-OTHER-BOARDS.zh-CN.md)

For owners of an RK3588 or RK3588S board (Orange Pi 5, ROCK 5B, NanoPC-T6
and so on). You need our firmware (step 2) and Windows 11. The driver
supports the RK3588's GPU; we test it only on the TaishanPi 4M (Windows 11
26H2). The Orange Pi 5 Pro was added to the firmware by a contributor, who
reports it working on Windows 11 25H2. Keep a backup and a way to write your
old firmware back.

## What to expect on your board

Read from the firmware's source and the drivers, not tested: only the
TaishanPi 4M has been run with all of this. If you try a board, a short
[board report](https://github.com/gahingwoo/wddm-mali/issues/new?template=board_report.yml)
helps, whether it works or not.

On every board edk2-rk3588 builds:

| Part | Driver |
|---|---|
| USB 3 | Windows itself |
| SATA | none. worproject lists that Windows hangs at the start with its own SATA driver on this chip |
| NVMe | Windows itself, but its driver can freeze on the RK3588, and step 3 installs no other. If Windows freezes, set "NVMe in Windows" to "Disabled" in the firmware's setup: it then starts without the drive |
| USB 2.0 ports | step 3, Windows 11 24H2 and later; before that, worproject's |
| SD, eMMC, GPIO, I2C | [worproject's](https://github.com/worproject/Rockchip-Windows-Drivers) |
| GPU | step 3 |
| Video decoder | step 3 |
| NPU | step 3, on the boards that step 2 names. It runs language models only |
| HDMI sound | the firmware offers it on the Orange Pi 5 Pro and TaishanPi 4M only |
| Wi-Fi, Bluetooth | the card maker's ARM64 driver, if there is one |
| Fan, keys, LEDs | no driver: the firmware does not describe them |

These differ. "worproject" is its driver; "PCIe chip" needs the chip maker's
ARM64 driver when Windows has none:

| Board | Ethernet | Analog sound |
|---|---|---|
| AIO-3588Q, H88K, Orange Pi 5, R58X, ROC-RK3588S-PC, Station M3 | worproject | worproject |
| ITX-3588J, NanoPi M6, R6C and R6S, PowerStation 6, R58 Mini | worproject | none |
| ROCK 5A | worproject | no driver (ES8316) |
| ROCK 5B, 5B+, 5 ITX | PCIe chip | no driver (ES8316) |
| Orange Pi 5 Plus, Indiedroid Nova | PCIe chip | worproject |
| Orange Pi 5 Pro, NanoPC-T6, CM3588 NAS, Blade 3 | PCIe chip | none |
| Edge2 | none | no driver (ES8316) |
| Fydetab Duo | none | worproject |

The Fydetab Duo's screen is a compressed (DSC) panel, which this driver has
never been run on. Have a way back (step 6) before you install it there.

## 1. What the firmware must provide

The images of step 2 have all of it. This is for other firmware.

| For | Needed | Without it |
|---|---|---|
| GPU (required) | ACPI device `GPU0`, `_HID` `RKCP7410`, and a GPU that is powered and clocked at boot; setup option "Windows graphics driver" | Windows has no device for the driver, or the GPU does not start |
| Display (required) | A picture from the firmware when Windows starts, on one HDMI port | On USB-C DisplayPort there is no HDMI hot-plug or mode change |
| GPU temperature | The firmware starts the TSADC | The GPU stays at the firmware's 300 MHz |
| Video decoder (optional) | `\_SB.VDEC` (`RKCP0381`) and `\_SB.AV1D` (`RKCP0981`), setup option "Video decoder (experimental)" | Video decodes on the CPU |
| NPU (optional) | `\_SB.NPU0` (`RKCP3588`), setup option "NPU (experimental)" | No NPU. This driver does not use it; [woa-rockchip-npu](https://github.com/gahingwoo/woa-rockchip-npu) does |

Upstream pull requests
[#306](https://github.com/edk2-porting/edk2-rk3588/pull/306) (GPU) and
[#305](https://github.com/edk2-porting/edk2-rk3588/pull/305) (NPU) were still
open on 2026-12-22. They have neither the video decoder nor the TSADC code.
On firmware without the TSADC code the driver keeps the firmware's GPU clock,
300 MHz. The driver of releases 0.8.0 and 0.8.1 does not: set `GpuClkR88` to 0 there.

## 2. Get the firmware for your board

[Ready images for Windows](https://github.com/gahingwoo/edk2-rk3588#ready-images-for-windows)
lists the boards, what each image has, where to download it and how to flash
it. Nothing has to be built or switched on.

- Take the image for your board only: voltages can differ. A board that is
  not in the list needs its own port first.
- We have not run the images of other boards than the TaishanPi 4M. Make sure
  that you can write your old firmware back before you flash.
- The NPU is on where the board's device tree in mainline Linux names its
  regulator. The table says for each other board why it is off.

In setup, *Device Manager* > *Rockchip Platform Configuration* >
*ACPI / Device Tree*, "Config Table Mode" must be "ACPI" or "Both" and the
options for the graphics driver, the video decoder and the NPU on. That is the
default. A setting you stored before stays, also "Off". Leave "Duplicate
Primary Display" off: the driver takes over one output.

### Build it yourself instead

```
git clone --recursive https://github.com/gahingwoo/edk2-rk3588.git
cd edk2-rk3588
./build.sh --device rock-5b --release Release
```

`--device` is the name of your board's file in `configs/`. Flash
`RK3588_NOR_FLASH.img` as the edk2-rk3588 README says.

To add the NPU to a board that does not have it, its regulator `vdd_npu_s0`
has to be known: with a wrong one you change some other voltage.
The end of [config.toml](https://github.com/gahingwoo/edk2-rk3588/blob/master/tests/fwcheck/config.toml)
says what is missing for each board, and [the tests](https://github.com/gahingwoo/edk2-rk3588/blob/master/tests/README.md)
check what you add.

## 3. Install the driver

Needs Windows 11 on ARM64, Secure Boot off. Before you start, make sure you
can reach WinRE or boot a WinPE stick (step 6).

Take the driver package from the
[newest woa-rockchip release](https://github.com/gahingwoo/woa-rockchip/releases/latest)
(0.9.0 or later). Unpack it, connect the board to a network
(the GPU's firmware is downloaded), and in an administrator command prompt in
that folder:

```
install.cmd /online rk3588
shutdown /r /t 0
```

It checks Windows and the firmware first. If something is missing, for
example test signing, it prints what to do and changes nothing; do that and
run it again. It installs the GPU, video decoder and NPU drivers and those of
the USB 2.0 ports (24H2 and later; before that only USB 1.1 devices work
there), and leaves worproject's drivers alone. A driver whose firmware option is off waits until
you turn it on.

Do not use the `tspi4m` board id: that list is for the 4M's own hardware.
[What is installed and why](https://github.com/gahingwoo/woa-rockchip/blob/main/tools/rk3576-drivers/README.md).

## 4. Check

- Device Manager, Display adapters: "Rockchip RK3588 Mali-G610 (WDDM)",
  working properly.
- The driver's trace:

  ```
  reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7410\0\Device Parameters\maliwddm"
  ```

| Value | Good | Otherwise |
|---|---|---|
| `Started`, `GpuUp` | 1 | `GpuUp` holds the error code. Check "Windows graphics driver" in the firmware's setup |
| `CsfFirmwareOpen`, `CsfStart` | 0 | Check that `mali_csffw.bin` is in `C:\Windows\System32\drivers` |
| `CsfJobs` | rises while you move a window | The Mali is not drawing |
| `R88_Off` | 0 | HDMI hot-plug is off: 3 means that the firmware lit neither HDMI nor a DSI panel, the rest are in [HDMI-HPD.md](dev/HDMI-HPD.md#rk3588-taishanpi-4m) |
| `TsadcMapped` | 1 | No GPU temperature: the driver keeps the firmware's GPU clock by itself |

Then try: unplug and replug HDMI, change the resolution, play a video, run a
game or FurMark for a few minutes. All switches: [SETTINGS.md](dev/SETTINGS.md),
[G610-M4.md](dev/G610-M4.md#settings-and-trace).

## 5. Report it

It works, or mostly: send a short
[board report](https://github.com/gahingwoo/wddm-mali/issues/new?template=board_report.yml),
no logs needed.

Something breaks: open a
[bug report](https://github.com/gahingwoo/wddm-mali/issues/new?template=bug_report.yml)
and attach the trace of the start that failed. The next start clears it:

```
reg export "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7410\0\Device Parameters\maliwddm" "%USERPROFILE%\Desktop\maliwddm-trace.txt" /y
```

Fixes: [CONTRIBUTING.md](../CONTRIBUTING.md). Firmware changes belong in
edk2-rk3588, not here.

## 6. If the screen stays black

Wait two minutes, then hold the power off. After a few failed starts Windows
opens Automatic Repair: Troubleshoot > Advanced options > Command Prompt. A
WinPE stick works too. Find the Windows drive (it may not be `C:`), save the
trace and turn the driver off:

```
reg load HKLM\S C:\Windows\System32\config\SYSTEM
reg export "HKLM\S\ControlSet001\Enum\ACPI\RKCP7410\0\Device Parameters\maliwddm" C:\maliwddm-trace.txt /y
reg add HKLM\S\ControlSet001\Services\maliwddm /v Start /t REG_DWORD /d 4 /f
reg unload HKLM\S
```

Restart. Windows shows the firmware's picture through Basic Display again.
Do this rather than keep restarting: on the RK3588 the driver does not
change anything by itself after failed starts.

To remove everything section 3 installed, from the same package, then
restart:

```
install.cmd /uninstall rk3588
```

Save your work first and restart at once. The driver goes away under the
running desktop, so this shutdown can hang: if "Restarting" stays for more than
ten minutes, press RESET or switch the power off and on.

If there is no picture before Windows starts either, the firmware is the
problem: flash your old image back.
