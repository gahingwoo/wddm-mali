# 10 位视频解码上板测试（泰山派 4M，10 分钟以内）

目的：看新的 GPU 路径对不对、快不快；同时量出现在的 CPU 路径，决定
`UmdVideo10Bit` 能不能默认打开。原理见 [VIDEO-DECODE.md](VIDEO-DECODE.md) 第 11 节。

## 事先准备（在 PC 上做，不算时间）

六个 10 秒的片子放进 `clips10` 文件夹：

```
ffmpeg -f lavfi -i testsrc2=s=1920x1080:r=60:d=10 -pix_fmt yuv420p10le -c:v libx265 -preset fast -b:v 12M h1080.mp4
ffmpeg -f lavfi -i testsrc2=s=3840x2160:r=60:d=10 -pix_fmt yuv420p10le -c:v libx265 -preset fast -b:v 40M h2160.mp4
ffmpeg -f lavfi -i testsrc2=s=1920x1080:r=60:d=10 -pix_fmt yuv420p10le -c:v libvpx-vp9 -profile:v 2 -cpu-used 5 -row-mt 1 -b:v 12M v1080.webm
ffmpeg -f lavfi -i testsrc2=s=3840x2160:r=60:d=10 -pix_fmt yuv420p10le -c:v libvpx-vp9 -profile:v 2 -cpu-used 5 -row-mt 1 -b:v 40M v2160.webm
ffmpeg -f lavfi -i testsrc2=s=1920x1080:r=60:d=10 -pix_fmt yuv420p10le -c:v libsvtav1 -preset 10 -b:v 12M a1080.mp4
ffmpeg -f lavfi -i testsrc2=s=3840x2160:r=60:d=10 -pix_fmt yuv420p10le -c:v libsvtav1 -preset 10 -b:v 40M a2160.mp4
```

板上：装好本分支的 maliwddm 包，固件里打开 "Video decoder"。管理员执行后重启：

```
reg add "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7410\0\Device Parameters" /v UmdVideo10Bit /t REG_DWORD /d 1 /f
```

`tenbit-bench.ps1` 在 `vdectest-arm64` 里。确认没有 `C:\mali\log` 文件夹（记日志会占 CPU）。

## 1. 速度和 CPU（约 3 分钟）

普通用户，桌面会话里：

```
powershell -ExecutionPolicy Bypass -File tenbit-bench.ps1 -Clips D:\clips10 -Ffmpeg D:\ffmpeg\bin\ffmpeg.exe -NoMd5 -Out speed.txt
```

每个片子两行：`cpu` 是现在的 CPU 路径，`gpu` 是新路径。

| 看什么 | 结论 |
|---|---|
| 1080p 的 `cpu` 行不到 90 fps，或超过 0.5 个核 | CPU 路径不够好，不能默认打开 |
| 4K 的 `cpu` 行不到 75 fps | 同上（预计就是这样） |
| `gpu` 行 1080p 和 4K 都在 75 fps 以上，且明显少占 CPU | 新路径可以考虑默认打开 |

## 2. 逐位一致（约 4 分钟）

```
powershell -ExecutionPolicy Bypass -File tenbit-bench.ps1 -Clips D:\clips10 -Ffmpeg D:\ffmpeg\bin\ffmpeg.exe -Out md5.txt
```

（会再量一次速度，然后每个片子比较 120 帧。）每行都要是 `cpu SAME  gpu SAME`。
太慢就只留三个 1080p 片子。

## 3. 确实走了 GPU（约 1 分钟）

```
mkdir C:\mali\log
D:\ffmpeg\bin\ffmpeg.exe -hwaccel d3d11va -hwaccel_output_format d3d11 -i D:\clips10\h2160.mp4 -an -f null -
D:\ffmpeg\bin\ffmpeg.exe -hwaccel d3d11va -hwaccel_output_format d3d11 -i D:\clips10\a2160.mp4 -an -f null -
findstr /c:"NV15" /c:"10-bit pictures" /c:"into the texture" /c:"refused import" C:\mali\log\ffmpeg*.txt
rmdir /s /q C:\mali\log
```

- `self test passed`；`FAILED` 说明 GPU 算得和 CPU 不一样，已自动改用 CPU。
- HEVC：`600 on the GPU ... 0 on the CPU`。后面的微秒数就是每帧时间。
- AV1：`600 frames, 0 errors, 600 into the texture`。

## 4. 看一眼（约 2 分钟）

1. 播 `h2160.mp4` 时另开窗口运行 `m5test mem`：不超过 1024 MB，桌面不卡。
2. 在 Edge 里播 `h1080.mp4` 和 `a1080.mp4`：颜色正常，没有花屏。
3. 再播一个平常的 8 位 H.264 视频：和以前一样。

## 出问题时

`reg add ... /v UmdVideo10Bit /t REG_DWORD /d 0 /f` 后重启，就回到没有 10 位解码。
请带回 `speed.txt`、`md5.txt` 和第 3 步的输出。
