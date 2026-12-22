# 10-bit HDMI output (Hdmi10Bit) and HDR10

`Hdmi10Bit` sends HDMI at 10 bits a component when the monitor's EDID
offers it and the rate fits, and at 8 otherwise. Off by default, not run
on a board. HDR10 is not implemented; what it needs is below. Code:
`drivers/maliwddm/deep_calc.h` (`tests/deep-host`), `hdmi.c`, `hpd.c`,
`scanout.c`, Mesa patch 0130.

## Turning it on

```
reg add "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7402\0\Device Parameters" /v Hdmi10Bit /t REG_DWORD /d 1 /f
```

(`RKCP7410` on the RK3588.) Reboot. Delete the value to go back. It needs
the driver's own mode sets (`HdmiHpd` 3).

| | RK3576 | RK3588 |
|---|---|---|
| 10 bits on the HDMI cable | yes | yes |
| 10-bit picture (A2B10G10R10 primaries) | yes, `Hdmi10Bit` 1 | no |

On the RK3588 the VOP2 reads 10-bit RGB only as AFBC, in a Cluster window
(mainline `rockchip_vop2_mod_supported`: "10bpc formats on 3588 are
AFBC-only"); this driver scans out linear primaries through Esmart
windows. So there the cable is 10-bit and the picture stays 8-bit; only
the gamma LUT (`VopGamma`) has 10-bit values to send.

What uses a 10-bit picture: a full-screen (exclusive) application with an
R10G10B10A2 swap chain. The desktop and windows stay 8-bit, because DWM
composes at 8 bits unless Advanced Color is on (Microsoft Learn, "Use
DirectX with Advanced Color").

## Which modes get 10 bits

The TMDS rate at 10 bits is the pixel clock x 1.25. It must be within the
monitor's limit (above 340 MHz only with `HdmiScrambling` and an HDMI 2.0
monitor) and 600 MHz:

| Mode | Rate at 10 bits | Result |
|---|---|---|
| 1920x1080 60 Hz | 185.6 MHz | 10 bits |
| 2560x1440 60 Hz | 302.1 MHz | 10 bits |
| 1920x1080 120 Hz, 3840x2160 30 Hz | 371.3 MHz | 10 bits with scrambling |
| 3840x2160 50 and 60 Hz | 742.5 MHz | 8 bits (needs FRL) |
| 640x480 | | always 8 bits (CTA-861-G) |

No mode disappears: one that cannot go out at 10 bits is offered at 8. A
10-bit mode set that fails is done again at 8 bits. The panel and USB-C
DP are always 8-bit.

## Trace values

Under `Device Parameters\maliwddm`:

| Name | Meaning |
|---|---|
| `Edid_Deep` | What the monitor offers, with `Hdmi10Bit` off too: 10-bit RGB in bit 0; HDR EOTFs in bits 7:4 (bit 6 is PQ, HDR10); static metadata in bit 8; BT.2020 in bits 15:12. |
| `Deep_Setting` | `Hdmi10Bit` as used; 0x10 added when 10-bit primaries are on. |
| `Deep_MaxKhz` | The TMDS limit used for 10 bits, 0 for none. |
| `Mset_Bpc`, `Mset_Tmds` | The last HDMI mode set: bits a component, rate on the cable in kHz. |
| `Mset_BpcFellBack` | 0, or the status a 10-bit mode set failed with. |
| `Chk1_Ten`, `Per_Ten` | RK3576: bit 0 the window reads a 10-bit primary now, the rest counts flips of 10-bit primaries. |
| `Fail_AddTenMode` | Windows refused the 10-bit source mode. |

## HDR10: what it needs

| Piece | WDDM version | Source |
|---|---|---|
| 10-bit output as above | 2.0, the driver's default | the source mode's format and the wire's depth are the driver's own |
| `WireFormatAndPreference` in target modes, `DxgkDdiSetTimingsFromVidPn` (the only call that carries BT.2020 PQ as the output colour space) | 2.2 | `d3dkmdt.h`, `dispmprt.h`, `DXGK_SET_TIMING_PATH_INFO` |
| `DxgkDdiUpdateMonitorLinkInfo` (wide and high colour) | 2.1 | `DXGK_MONITORLINKINFO` |
| `HdrARGB10ScanoutSupport` ("the display is HDR capable") | 2.5 | `DXGK_DISPLAY_DRIVERCAPS_EXTENSION` |
| `Hdr10MetadataSupport` | 2.7 | the same |

So HDR does not work at 2.0, and 2.4 is not enough: the caps it needs do
not exist there. Microsoft states WDDM 2.7 for HDR displays. The driver
fills `WireFormatAndPreference` already when `WddmProbe` reports 2.2 or
more and `Hdmi10Bit` is on.

Still to write for HDR10, on the RK3576: a `WddmProbe` 0x2700 boot that
confirms; the two DDIs and caps above; per-flip metadata, which comes with
`DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3`; the HDR static
metadata InfoFrame (`PKT_DRMI_CONTENTS0`, mainline `dw-hdmi-qp.c`) and
BT.2020 in the AVI InfoFrame. HDR on the RK3588 first needs 10-bit AFBC
primaries on a Cluster window.
