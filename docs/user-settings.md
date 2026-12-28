# Settings you may want to change

English | [简体中文](user-settings.zh-CN.md)

The defaults are right for most people. These are the settings with a reason
to change them.

| Setting | Value | `<id>` | What it does |
|---|---|---|---|
| `HdmiHpd` | 3 | `RKCP7402` | TaishanPi 3M with the DSI screen connected: a plugged-in HDMI monitor takes over the desktop, with sound |
| `HdmiDuplicate` | 1 | `RKCP7402`, `RKCP7410` | Win+P "Duplicate" with the DSI screen. TaishanPi 3M: set `HdmiHpd` 3 and `HdmiExtend` 1 too; not tested on that board. TaishanPi 4M: already on |
| `Displays4` | 0 | `RKCP7410` | TaishanPi 4M: back to one HDMI output at a time, if several displays make trouble |
| `UsbcDp` | 1 or 2 | `RKCP7410` | TaishanPi 4M: a monitor on USB-C; 1 plugged in before power-on, 2 at any time (needs firmware newer than v1.1-tspi4m.1) |
| `UmdVideo10Bit` | 1 | `RKCP7402`, `RKCP7410` | 10-bit HEVC, VP9 and AV1 video on the chip. Tested on the TaishanPi 4M, not on the RK3576 boards |
| `UmdVideoProcessor` | 1 | `RKCP7402`, `RKCP7410` | More exact colours where a browser or player lets the driver convert the video, and mpv's `d3d11vpp` filter. Not tested on a board |
| `UmdD3D9` | 1 | `RKCP7402`, `RKCP7410`, `RKCP6402` | Programs and games made with Direct3D 9, and WPF programs, draw on the GPU. On the TaishanPi 4M only test pictures and a WPF window were tried, no game. No restart needed: programs started afterwards have it |
| `GpuDvfsPreset` | 3 | `RKCP7410` | TaishanPi 4M: a cooler, slower GPU (594 MHz at most). Not tested on a board |

Set one in a Command Prompt opened as administrator, then restart:

    reg add "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\<id>\0\Device Parameters" /v <setting> /t REG_DWORD /d <value> /f

Back to the default, then restart:

    reg delete "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\<id>\0\Device Parameters" /v <setting> /f

The settings for the TaishanPi 4M need driver package 0.9.0 or later.
Everything else, for tests and development: [all settings](dev/SETTINGS.md).
