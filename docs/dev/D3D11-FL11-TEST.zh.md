# 泰山派 4M：Direct3D 11 功能级别 11_0 上板测试

说明见 [D3D11-FL11.md](D3D11-FL11.md)。约 15 分钟。新功能默认全关，装上后不改设置就是原来的行为。

准备：CI 的 `maliwddm-arm64`（驱动包）、`cstest-arm64` 里的 `cstest.exe`、`d3d11gaps-arm64` 里的
`d3d11gaps.exe`、`board-test`。程序不要改名，放到 `C:\mali`。记下现在的驱动版本，用来退回。

```
$k='HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7410\0\Device Parameters'
reg query $k /v UmdCompute ; reg query $k /v UmdD3D11Fixes      # 记下原值，没有就是 0
```

1. **默认设置（5 分钟）**：装驱动，重启，`powershell -ExecutionPolicy Bypass -File C:\mali\board-test.ps1`。
   **通过**：没有 FAIL。有 FAIL 就停，退回旧驱动。
2. **打开（1 分钟）**：
   ```
   reg add $k /v UmdCompute /t REG_DWORD /d 1 /f
   reg add $k /v UmdD3D11Fixes /t REG_DWORD /d 111 /f
   ```
   不用重启，新开的程序生效。111 不含 16，普通程序仍是 10_1，只有这两个测试程序是 11_0。
3. **`cstest.exe hw all > cs.txt`（2 分钟）**。**通过**：最后一行 `done, 0 failed`。
4. **`d3d11gaps.exe hw formats "known=sample rate, the coverage read, 4x" > gaps.txt`（4 分钟）**。**通过**：最后一行 `done, 0 failed`，
   SKIP 只有 10 项：深度视图的 ClearView、几何着色器、16 视口、流输出、双流、曲面细分 5 项。
   `REQ` 行只是列表，不算失败。KNOWN 那一项是 GPU 的已知差别，不算失败。
   只重跑修过的几项（1 分钟，值仍是 111）：
   ```
   d3d11gaps.exe hw all only=occlusion "only=multisample load" "only=sample rate" "only=8 targets" "only=dual source" "known=sample rate, the coverage read, 4x" > gaps5.txt
   ```
   共 7 项：6 项 PASS，1 项 KNOWN。
5. **关掉并确认（2 分钟）**：两个值改回原值（原来没有就 `reg delete`），打开 Edge 放一段视频，
   画面和硬件解码与之前一样。
6. 拷出 `cs.txt`、`gaps.txt`、`C:\mali\log` 和 `reg query "$k\maliwddm" /s`。

第 3、4 步失败不影响默认设置，把文件带回来就行，不用当场查。黑屏、蓝屏或程序卡住 4 分钟以上：
记下是哪一步，把两个值改回 0；桌面起不来就进安全模式退回旧驱动。

只有板子能回答：Mali 算出来的结果对不对（CI 的假 GPU 不执行着色器），4x 多重采样，以及速度。
