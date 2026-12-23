# OpenGL 3.3 / 4.0 上板测试（10 分钟以内）

说明见 [OPENGL-4.md](OPENGL-4.md)。先做 TaishanPi 4M（G610）。
**不装驱动，不改注册表，不重启。** 只在一个窗口里设环境变量，关掉窗口就恢复原样。

## 0. 准备（1 分钟）

把 `mesa-wgl-panfrost-arm64` 解压到板子的 `C:\gl40`，里面有 `gl40test.exe`、`opengl32.dll`、`libgallium_wgl.dll`。
在板子的桌面上打开命令提示符（不要用 SSH，SSH 里没有桌面）：

```
cd /d C:\gl40
set GL=C:\gl40\opengl32.dll
```

## 1. 版本（1 分钟）

```
gl40test.exe %GL% --info > 1-info31.txt
set PAN_MESA_DEBUG=gl40
gl40test.exe %GL% --info > 2-info40.txt
findstr "GL_ NO" 1-info31.txt 2-info40.txt
```

通过：`GL_RENDERER` 里有 Mali；`1-info31.txt` 是 3.1（默认没变），`2-info40.txt` 是 4.0。
`2-info40.txt` 里 3.2 到 4.0 的行不能有 `NO`（4.1 的行有 `NO` 是正常的）。
如果 `GL_RENDERER` 是 softpipe，就是没用上 GPU，停在这里。

## 2. 3.3 和 4.0 的功能（4 分钟）

```
set PAN_MESA_DEBUG=gl33
gl40test.exe %GL% > 3-gl33.txt
set PAN_MESA_DEBUG=gl40
gl40test.exe %GL% > 4-gl40.txt
findstr "FAIL SPEED passed" 3-gl33.txt 4-gl40.txt
```

通过：`3-gl33.txt` 是 `11 passed, 0 failed, 13 skipped, OpenGL 3.3`；
`4-gl40.txt` 是 `24 passed, 0 failed, 0 skipped, OpenGL 4.0`。
2 分钟没有新输出就算卡死：按 Ctrl+C，记下文件的最后一行。

## 3. 看得见的曲面细分（1 分钟）

```
gl40test.exe %GL% --demo 20
```

窗口里是一个转动的彩色球，表面有白色网格线。20 秒里网格从很粗（八面体）变到很细，再变回来，标题栏显示细分级别和帧率。
通过：球一直是完整的，没有破洞、没有乱飞的三角形，没有闪烁。拍一张照片。

## 4. 只在有 FAIL 时做（2 分钟）

```
set PAN_MESA_DEBUG=gl40,sync
gl40test.exe %GL% --no-speed > 5-sync.txt
```

3M（G52）再加一次 `set PAN_MESA_DEBUG=gl40,geomflush`，存成 `6-flush.txt`。

## 5. 收尾（1 分钟）

```
set PAN_MESA_DEBUG=
powershell -c "Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='Display'; StartTime=(Get-Date).AddMinutes(-15)} -EA 0 | ft TimeCreated,Id,Message -Wrap" > 7-tdr.txt
```

通过：`7-tdr.txt` 是空的（4101 = 显卡超时重置过）。把 `C:\gl40\*.txt` 拷回来，删掉 `C:\gl40`。

## 判定

| 结果 | 结论 |
|---|---|
| 1、2、3 都通过，没有 4101 | 这块板上 4.0 功能正确 |
| 只有 4.0 的项目 FAIL | 3.3 可用，4.0 不可用 |
| `SPEED` 里几何着色器那行比第一行慢 10 倍以上 | 功能对，但太慢，不改默认 |
| 有 FAIL、卡死、破洞或 4101 | 默认保持 3.1，把 txt 和照片给我 |

全部通过也不马上改默认版本：还要跑几个真实程序再决定。
