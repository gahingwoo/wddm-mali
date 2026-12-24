# OpenGL 3.3 / 4.0 上板测试：Mali-G52（10 分钟以内）

说明见 [OPENGL-4.md](OPENGL-4.md)。Mali-G610 已经通过；这张单子给 TaishanPi 3M 或 ROCK 4D。
**不装驱动，不改注册表，不重启。** 只在一个窗口里设环境变量，关掉窗口就恢复原样。

## 0. 准备（1 分钟）

把 `mesa-wgl-panfrost-arm64` 解压到 `C:\gl40`。在板子的桌面上打开命令提示符（不要用 SSH）：

```
cd /d C:\gl40
set GL=C:\gl40\opengl32.dll
```

## 1. 默认版本（1 分钟）

```
gl40test.exe %GL% --contexts 31 > 1-contexts31.txt
```

通过：最后一行是 `contexts for OpenGL 3.1: 0 wrong`。
`GL_RENDERER` 要有 Mali；如果是 softpipe，就是没用上 GPU，停在这里。

## 2. 3.3 和 4.0（5 分钟）

```
set PAN_MESA_DEBUG=gl33
gl40test.exe %GL% > 2-gl33.txt
set PAN_MESA_DEBUG=gl40
gl40test.exe %GL% > 3-gl40.txt
gl40test.exe %GL% --contexts 40 > 4-contexts40.txt
```

通过：`11 passed, 0 failed`（3.3）；`24 passed, 0 failed`（4.0）；`contexts for OpenGL 4.0: 0 wrong`。
2 分钟没有新输出就算卡死：按 Ctrl+C，记下最后一行。

## 3. 球（1 分钟）

```
gl40test.exe %GL% --demo 20
```

通过：球一直是完整的，没有破洞、乱飞的三角形或闪烁。拍一张照片。

## 4. 只在 3.3 或 4.0 有 FAIL 时做（2 分钟）

```
set PAN_MESA_DEBUG=gl40,geomflush
gl40test.exe %GL% --no-speed > 5-flush.txt
set PAN_MESA_DEBUG=gl40,sync
gl40test.exe %GL% --no-speed > 6-sync.txt
```

只有 `5-flush.txt` 全过：G52 在两步计算之间需要刷新缓存，这就是修法。

## 5. 收尾

```
set PAN_MESA_DEBUG=
powershell -c "Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='Display'; StartTime=(Get-Date).AddMinutes(-15)} -EA 0 | ft TimeCreated,Id,Message -Wrap" > 7-tdr.txt
```

通过：`7-tdr.txt` 是空的。把 txt 拷回来，删掉 `C:\gl40`。
