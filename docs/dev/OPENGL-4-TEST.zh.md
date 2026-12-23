# OpenGL 3.3 / 4.0 上板测试（最多 15 分钟）

说明见 [OPENGL-4.md](OPENGL-4.md)。先做 TaishanPi 4M（G610），3M（G52）以后再做。
**不装驱动，不改注册表，不重启。** 只在一个窗口里设环境变量，关掉窗口就恢复原样。

## 0. 准备（2 分钟）

1. 把测试包 `mesa-wgl-panfrost-arm64` 解压到板子的 `C:\gl40`。
   里面有 `gl40test.exe`、`opengl32.dll`、`libgallium_wgl.dll`。
2. 在板子的桌面上打开命令提示符（不要用 SSH，SSH 里没有桌面）：

```
cd /d C:\gl40
```

## 1. 默认没变（1 分钟）

```
gl40test.exe C:\gl40\opengl32.dll > 0-default.txt
type 0-default.txt
```

通过：`GL_RENDERER` 里有 Mali；最后一行是 `0 passed, 0 failed, 20 skipped, OpenGL 3.1`。
如果 `GL_RENDERER` 是 softpipe，就是没用上 GPU，停在这里。

## 2. OpenGL 3.3（3 分钟）

```
set PAN_MESA_DEBUG=gl33
gl40test.exe C:\gl40\opengl32.dll > 1-gl33.txt
type 1-gl33.txt
```

通过：最后一行是 `8 passed, 0 failed, 12 skipped, OpenGL 3.3`。

## 3. OpenGL 4.0（4 分钟）

```
set PAN_MESA_DEBUG=gl40
gl40test.exe C:\gl40\opengl32.dll > 2-gl40.txt
type 2-gl40.txt
```

通过：最后一行是 `20 passed, 0 failed, 0 skipped, OpenGL 4.0`。
2 分钟没有新输出就算卡死：按 Ctrl+C，记下最后一行。

## 4. 只在有 FAIL 时做（3 分钟）

```
set PAN_MESA_DEBUG=gl40,sync
gl40test.exe C:\gl40\opengl32.dll --no-speed > 3-sync.txt
type 3-sync.txt
```

只有 3M（G52）再加一次：

```
set PAN_MESA_DEBUG=gl40,geomflush
gl40test.exe C:\gl40\opengl32.dll --no-speed > 4-flush.txt
type 4-flush.txt
```

`geomflush` 能把 `FAIL` 变成 `PASS`，说明 G52 的计算任务之间需要刷缓存。

## 5. 收尾（1 分钟）

```
set PAN_MESA_DEBUG=
powershell -c "Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='Display'; StartTime=(Get-Date).AddMinutes(-20)} -EA 0 | ft TimeCreated,Id,Message -Wrap" > 5-tdr.txt
type 5-tdr.txt
```

通过：`5-tdr.txt` 是空的（4101 = 显卡超时重置过）。把 `C:\gl40\*.txt` 拷回来，删掉 `C:\gl40`。

## 判定

| 结果 | 结论 |
|---|---|
| 第 1、2 步通过，没有 4101 | 3.3 在这块板上功能正确 |
| 第 3 步也通过 | 4.0 在这块板上功能正确 |
| `SPEED` 里几何着色器那行比第一行慢 10 倍以上 | 功能对，但太慢，不改默认 |
| 有 FAIL、卡死或 4101 | 默认保持 3.1，把 txt 都给我 |

功能全对也不马上改默认版本：还要跑几个真实程序再决定。
