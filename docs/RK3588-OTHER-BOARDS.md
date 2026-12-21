# maliwddm on another RK3588 board

English | [简体中文](RK3588-OTHER-BOARDS.zh-CN.md)

For owners of an RK3588 or RK3588S board (Orange Pi 5, ROCK 5B, NanoPC-T6
and so on). You do not have to edit any firmware source. RK3588 support is a
work in progress. We test it only on the TaishanPi 4M (Windows 11 26H2). The
Orange Pi 5 Pro was added to the firmware by a contributor, who reports it
working on Windows 11 25H2. Keep a backup and a way to reflash the firmware.

## 1. What the firmware must provide

| For | Needed | Without it |
|---|---|---|
| GPU (required) | Setup option "GPU for Windows (experimental)": powers and clocks the GPU at boot and describes it in ACPI (`\_SB.GPU0`, `_HID` `RKCP7410`) | Windows has no device for the driver |
| Display (required) | A picture from the firmware when Windows starts, on one HDMI port | On USB-C DisplayPort there is no HDMI hot-plug or mode change |
| GPU temperature | The firmware starts the TSADC; the GPU option also arms a hardware reset at 110 C | The driver cannot lower its 750 MHz clock when the GPU gets hot |
| Video decoder (optional) | `\_SB.VDEC` (`RKCP0381`) and `\_SB.AV1D` (`RKCP0981`), setup option "Video decoder (experimental)" | Video decodes on the CPU |
| NPU (optional) | `\_SB.NPU0` (`RKCP3588`), setup option "NPU (experimental)" | No NPU. This driver does not use it; [woa-rockchip-npu](https://github.com/gahingwoo/woa-rockchip-npu) does |

[gahingwoo/edk2-rk3588](https://github.com/gahingwoo/edk2-rk3588) has the GPU
option on every board in its `configs/`: on by default for the TaishanPi 4M
and the Orange Pi 5 Pro, off for the others, where nobody has tried it yet.
The video decoder and NPU are set up for the TaishanPi 4M only. Upstream
pull requests
[#306](https://github.com/edk2-porting/edk2-rk3588/pull/306) (GPU) and
[#305](https://github.com/edk2-porting/edk2-rk3588/pull/305) (NPU) were still
open on 2026-12-22. They have neither this option, the video decoder nor the
TSADC code. On firmware without the TSADC code, set `GpuClkR88` to 0 (step 3).

## 2. Turn it on for your board

Your board needs a file in `configs/` of edk2-rk3588. Do not flash an image
made for another board: the voltages can differ. A board with no file there
needs its own port first.

Build with the name of that file, then flash `RK3588_NOR_FLASH.img` as the
edk2-rk3588 README says:

```
git clone --recursive https://github.com/gahingwoo/edk2-rk3588.git
cd edk2-rk3588
./build.sh --device rock-5b --release Release
```

In setup, *Device Manager* > *Rockchip Platform Configuration* >
*ACPI / Device Tree*:

- "Config Table Mode": "ACPI" or "Both" (the default).
- "GPU for Windows (experimental)": "Enabled".

Save and restart. Leave "Duplicate Primary Display" off: the driver takes
over one output.

With the option on, the firmware resets the board if a sensor on the chip
reaches 110 C. The driver runs the GPU at up to 750 MHz, so use a heatsink.
If the firmware cannot arm that reset, it leaves the GPU off and Windows does
not see it. If the board does not work with the option on, set it back to
"Disabled".

### Video decoder and NPU (optional)

These two still need changes to the board's files in
`edk2-rockchip/Platform/<vendor>/<board>/`. Compare with
`edk2-rockchip/Platform/LCKFB/TaishanPi4M/`, but do not copy its pins, I2C
lists or panel code.

**Video decoder.** In the board's `.dsc`, under `[PcdsFixedAtBuild.common]`:

```
gRK3588TokenSpaceGuid.PcdAcpiVdecSupported|TRUE
```

and in `AcpiTables/AcpiTables.inf`, under `[Sources]`:

```
$(RK_COMMON_ACPI_DIR)/Vdec.asl
```

**NPU.** Only when `vdd_npu_s0` in the board's mainline device
tree is an RK8602 at 0x42. The bus differs: I2C1 on the ROCK 5B, I2C2 on the
Orange Pi 5 and NanoPC-T6. With the wrong regulator you change some other
voltage, so check it.

- Add the regulator to the board's lists: `PcdI2cSlaveAddresses`,
  `PcdI2cSlaveBuses`, `PcdI2cSlaveBusesRuntimeSupport` (`FALSE`),
  `PcdRk860xRegulatorAddresses`, `PcdRk860xRegulatorBuses`, and
  `PcdRk860xRegulatorTags` with `$(SCMI_CLK_NPU)`.
- Check that `I2cIomux()` in `RockchipPlatformLib.c` sets that bus's pins.
- Set `gRK3588TokenSpaceGuid.PcdAcpiNpuSupported|TRUE` and add
  `$(RK_COMMON_ACPI_DIR)/Npu.asl` to `AcpiTables.inf`.

Build and flash again. Their options appear in the same setup menu, off by
default.

## 3. Install the driver

Needs Windows 11 on ARM64, Secure Boot off. Before you start, make sure you
can reach WinRE or boot a WinPE stick (step 6).

Take `rk3576-drivers-arm64.zip` from woa-rockchip's
[`ci` pre-release](https://github.com/gahingwoo/woa-rockchip/releases/tag/ci),
an untested build of `main`. Release 0.8.0 also has the GPU driver, but
without RK3588 HDMI hot-plug or video decode.

Do not run `install.cmd /online tspi4m`: that list is for the 4M's own
hardware. Install only the GPU driver, from an administrator command prompt
in the unpacked folder:

```
bcdedit /set testsigning on
shutdown /r /t 0
```

After the restart, with a network (the script downloads `mali_csffw.bin`,
the GPU's firmware):

```
powershell -ExecutionPolicy Bypass -File install-gpu-firmware.ps1
certutil -addstore -f Root certs\wddm-mali-g52.cer
certutil -addstore -f TrustedPublisher certs\wddm-mali-g52.cer
pnputil /add-driver drivers\maliwddm\maliwddm.inf /install
```

If the firmware has no TSADC code, keep the GPU at the firmware's 300 MHz:

```
reg add "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7410\0\Device Parameters" /v GpuClkR88 /t REG_DWORD /d 0 /f
```

Then `shutdown /r /t 0`.

Video decode, once the GPU works and the setup option is on: the same two
`certutil` lines with `certs\woa-rk3576.cer`, then
`pnputil /add-driver drivers\vdpu383\vdpu383.inf /install` and a restart.

## 4. Check

- Device Manager, Display adapters: "Rockchip RK3588 Mali-G610 (WDDM)",
  working properly. No such device: check the GPU option in setup (step 2).
- The driver's trace:

  ```
  reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7410\0\Device Parameters\maliwddm"
  ```

| Value | Good | Otherwise |
|---|---|---|
| `Started`, `GpuUp` | 1 | `GpuUp` holds the error code. Report it (step 5) |
| `CsfFirmwareOpen`, `CsfStart` | 0 | Check that `mali_csffw.bin` is in `C:\Windows\System32\drivers` |
| `CsfJobs` | rises while you move a window | The Mali is not drawing |
| `R88_Off` | absent | HDMI hot-plug is off: 3 is a firmware output that is not one HDMI port, the rest are in [HDMI-HPD.md](HDMI-HPD.md#rk3588-taishanpi-4m) |
| `TsadcMapped` | 1 | The driver has no GPU temperature: set `GpuClkR88` to 0 |

Then try: unplug and replug HDMI, change the resolution, play a video, run a
game or FurMark for a few minutes. All switches: [SETTINGS.md](SETTINGS.md),
[G610-M4.md](G610-M4.md#settings-and-trace).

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
Do this rather than keep restarting: after two or three failed starts the
driver falls back to WDDM 1.3, which has not been run on the RK3588.

To remove the driver, find its `oemNN.inf` and delete it:

```
pnputil /enum-drivers /class Display
pnputil /delete-driver oemNN.inf /uninstall
```

If there is no picture before Windows starts either, the firmware is the
problem: flash your old image back.
