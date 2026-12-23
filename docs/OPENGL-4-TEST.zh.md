# OpenGL 3.3 / 4.0 上板测试（最多 15 分钟）

说明见 [OPENGL-4.md](OPENGL-4.md)。不用装驱动，不改注册表，不重启。
4M（G610）和 3M（G52）各做一遍，先做 4M。每步写了应该看到什么。

## 0. 准备（2 分钟）

1. 从 CI 的 `Mesa` 工作流（分支 `gl40`）下载 `mesa-wgl-panfrost-arm64`，解压到板子的 `C:\gl40`。
   里面有 `gl40test.exe`、`opengl32.dll`、`libgallium_wgl.dll`。
2. 用键盘鼠标登录桌面，打开普通的命令提示符（不要用 SSH，SSH 里没有桌面窗口）：

```
cd /d C:\gl40
```

## 1. 默认版本没变（1 分钟）

```
gl40test.exe C:\gl40\opengl32.dll > 0-default.txt
type 0-default.txt
```

应该看到：`GL_RENDERER` 里有 Mali，`GL_VERSION: 3.1`，全部是 `SKIP`，最后一行 `0 passed, 0 failed, 20 skipped, OpenGL 3.1`。
如果 `GL_RENDERER` 是 softpipe，说明没用上 GPU，后面都不用测。

## 2. OpenGL 3.3（3 分钟）

```
set PAN_MESA_DEBUG=gl33
gl40test.exe C:\gl40\opengl32.dll > 1-gl33.txt
type 1-gl33.txt
```

应该看到：`GL_VERSION: 3.3`，8 个 `PASS`，12 个 `SKIP`，没有 `FAIL`；`SPEED` 有两行。

## 3. OpenGL 4.0（4 分钟）

```
set PAN_MESA_DEBUG=gl40
gl40test.exe C:\gl40\opengl32.dll > 2-gl40.txt
type 2-gl40.txt
```

应该看到：`GL_VERSION: 4.0`，20 个 `PASS`，没有 `FAIL`；`SPEED` 有五行。
程序超过 2 分钟没有新输出就算卡死：按 Ctrl+C，记下最后一行是哪个测试。

## 4. 有 FAIL 才做（2 分钟）

每个任务都等 GPU 做完再继续，用来区分“同步错”和“算错”：

```
set PAN_MESA_DEBUG=gl40,sync
gl40test.exe C:\gl40\opengl32.dll --no-speed > 3-sync.txt
type 3-sync.txt
```

原来 `FAIL` 的变成 `PASS`：是同步（屏障）问题。还是 `FAIL`：是着色器或描述符问题。

## 5. 收尾（1 分钟）

```
set PAN_MESA_DEBUG=
powershell -c "Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='Display'; StartTime=(Get-Date).AddMinutes(-20)} -EA 0 | ft TimeCreated,Id,Message -Wrap" > 4-tdr.txt
type 4-tdr.txt
```

`4-tdr.txt` 应该是空的（有 4101 就是显卡超时重置过，记下发生在哪一步）。
把 `C:\gl40\*.txt` 五个文件拷回来。

## 判定

| 结果 | 结论 |
|---|---|
| 第 1 步是 3.1，第 2 步没有 FAIL | 3.3 可以考虑设为默认 |
| 第 3 步也没有 FAIL，两块板都没有 4101 | 4.0 可以考虑设为默认；再看 `SPEED` |
| 几何着色器那行比“vertex shader only”慢 10 倍以上 | 功能算过，但不要设为默认 |
| 有 FAIL、卡死或 4101 | 默认保持 3.1，把五个文件给我 |
