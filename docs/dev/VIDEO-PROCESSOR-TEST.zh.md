# D3D11 视频处理器（UmdVideoProcessor）上板测试

说明见 [VIDEO-PROCESSOR.md](VIDEO-PROCESSOR.md)。默认关，还没在板子上跑过；通过后改成默认开。

## 一、不用人看（SSH，约 5 分钟）

驱动包 `maliwddm-arm64` 和 `vdectest-arm64` 要来自同一个提交。装好驱动、重启后，把 `vdectest.exe` 和
`vp-test.ps1` 放到板子的 `C:\mali`，然后只要一条命令：

```
ssh <板子> powershell -NoProfile -ExecutionPolicy Bypass -File C:\mali\vp-test.ps1
```

它自己打开 `UmdVideoProcessor` 和 `UmdVideo10Bit`，跑完一定改回原值，不用重启。
结果在 `C:\mali\vp-test\result.txt`。

**通过**：最后一行 `vp-test: PASS`，退出码 0。它包含：
- 默认设置没有变：`video processor tests: PASS`；
- 每个画面从 GPU 读回，和双精度参考值比：`video processor, new: PASS (0 failed, 88 blits checked, 0 cases left out)`。
  每行末尾是最差的采样和这一项的上限，单位是码值（含 0.5 的舍入）：不缩放 0.75，10 bit 1.0，缩放 1.75，
  10 bit 缩放 5.0，多层叠加再加 0.5 到 1；
- 速度跑完：旧、新处理器各一遍。`blit` 是单独转换，`copy and blit` 是先换一帧再转换，都包括前后两次等待；
- `TdrCount` 没有增加。

**速度够不够**（脚本只记录，不判失败）：`NV12 1080p to BGRA 1080p` 的 `copy and blit` 每秒 120 次以上，
`P010 4K to BGRA 4K` 每秒 60 次以上，而且 1080p 不比旧处理器慢 10% 以上，才适合默认打开。

中途断线：再跑一次会先把设置改回去；只想改回，加 `-Restore`。退出码 2 是没跑起来，看最后几行。

## 二、要人看（改成默认之前，约 15 分钟）

```
$k='HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7410\0\Device Parameters'
reg add $k /v UmdVideoProcessor /t REG_DWORD /d 1 /f        # 3M 是 RKCP7402
```

1. **Edge**，不带参数，播一段 1080p H.264（有人脸和红色物体），再加 `--disable-accelerated-video-decode`
   播同一段。通过：颜色一样，红色边缘不偏，底边没有绿线，不掉帧。
2. **mpv**：`mpv --hwdec=d3d11va --vf=d3d11vpp=scale=1.5 片子.mp4`。通过：画面正常，没有
   `Could not create ID3D11VideoProcessorOutputView`。
3. **媒体播放器**：`UmdVideo` 设 3，重启，播同一段。通过：有画面，颜色和第 1 步一样。做完改回原值。

退路：`reg delete $k /v UmdVideoProcessor /f`。

已知没有的：HDR 和 BT.2020 的色域、曲线转换，以后再做。
