# 泰山派 4M：Direct3D 11 修正（111）无人值守测试

说明见 [D3D11-FL11.md](D3D11-FL11.md)。约 35 分钟，不用人看。RK3588 上这些修正现在默认打开；
普通程序仍是功能级别 10_1。

准备（都放到 `C:\mali`，程序不要改名）：

- CI 的 `maliwddm-arm64`：驱动包，装好后重启。
- `board-test`：脚本和短视频（`clips\web` 也要）。
- `d3d11-tests`：解压到 `C:\mali\d3d11`，里面是 `arm64`、`x64`、`x86` 三个文件夹。
- `m5test.exe`（`m3test-arm64`）、`ffmpeg.exe`、GpuTest：没有就跳过相应的步骤。
- 打开风扇，桌面保持登录、不锁屏，不要动鼠标。

运行（SSH 或管理员窗口都行，断线也会继续）：

```
powershell -ExecutionPolicy Bypass -File C:\mali\board-test.ps1 -Mode d3d11 -AllowBlackScreen
powershell -ExecutionPolicy Bypass -File C:\mali\board-test.ps1 -Status
```

**通过**：最后一行没有 FAIL。中间屏幕会黑几秒（重启显卡），也会有一次故意让 GPU 卡住。

- 先用 0、再用 111 播放四种视频并画 WebGL，`d11-on-*` 失败就是 111 比 0 差。
- 这个 Edge 不支持的编码会写明，不算失败。
- `d11-x64`、`d11-x86` 是模拟运行，比较慢。
- 测试结束会把设置改回原样。

退回原来的行为，只要一个值，新开的程序生效，不用重启：

```
reg add "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7410\0\Device Parameters" /v UmdD3D11Fixes /t REG_DWORD /d 0 /f
```

有 FAIL：带回 `C:\mali\board-test` 下最新文件夹里的 `result.txt` 和 `result.json`。

还要人看的：网页和视频画面对不对，平时用一小时 Edge 有没有异常。
