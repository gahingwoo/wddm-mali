# 参与进来

[English](CONTRIBUTING.md) | 简体中文

显卡驱动没有听上去那么难：这里大部分逻辑是普通的 C，测试在 Linux 上就能跑，不需要 GPU，也不需要 Windows。

发现问题，或者在某块板子上跑起来了：开一个 [issue](https://github.com/gahingwoo/wddm-mali/issues/new/choose)，中文也可以。其他 RK3588 板子看 [RK3588-OTHER-BOARDS](docs/RK3588-OTHER-BOARDS.zh-CN.md)。哪一页写错了，直接点 GitHub 上的铅笔图标。

## 下载和测试

在 Linux（或 WSL）上，需要 git、gcc、make 和 python3：

```sh
git clone https://github.com/gahingwoo/wddm-mali
cd wddm-mali
tools/checks/run.sh             # 全部快速测试，1 分钟
tools/checks/run.sh gpuclk      # 只跑名字里有 gpuclk 的
```

## 编译，不需要 Windows 电脑

驱动由 GitHub 编译，在 PR 里或者在你自己的 fork 里。在 fork 里这样做：

1. 打开 **Actions** 并启用，推送你的分支。
2. 每个 fork 只做一次：**Mesa** > **Run workflow** > 选你的分支。这是在程序内部运行的那一半，约 20 分钟。
3. **CI** > **Run workflow** > 选你的分支，约 5 分钟。那次运行里就有测试签名的 `wddm-mali-g52-driver-arm64`。

以后改 `drivers/` 只要做第 3 步，改 `mesa-patches/` 两步都要做。

## 在板子上试

测试签名要打开（`bcdedit /set testsigning on`，然后重启）。RK3588 请先装 [woa-rockchip](https://github.com/gahingwoo/woa-rockchip) 正式版的驱动包，GPU 固件由它带来。解压下载的文件，用管理员运行：

```
certutil -addstore -f Root wddm-mali-g52-test.cer
certutil -addstore -f TrustedPublisher wddm-mali-g52-test.cer
pnputil /add-driver driver\maliwddm.inf /install
shutdown /r /t 0
```

**黑屏了：**没有东西坏掉。长按电源关机，连续几次启动失败后 Windows 会进入自动修复。疑难解答 > 高级选项 > 命令提示符，找到 Windows 所在的盘（这里是 `C:`），关掉驱动：

```
reg load HKLM\S C:\Windows\System32\config\SYSTEM
reg add HKLM\S\ControlSet001\Services\maliwddm /v Start /t REG_DWORD /d 4 /f
reg unload HKLM\S
```

之后 Windows 重新用 CPU 画桌面，可以再装别的版本。装之前先把 `Start` 改回 3。

## 提交 PR

`git commit -s`，推送，向 `main` 开 PR。一个 PR 只做一件事；带着问题的草稿也可以。写明有没有在板子上跑过：哪块板、哪个 Windows 版本、看到了什么。“没有上板测试”也完全可以。代码或寄存器数值来自别处（Linux、Mesa、手册）的，写上出处。新的注册表设置在 [SETTINGS](docs/dev/SETTINGS.md) 里加一行；可能让人看不到画面的功能，默认关闭。

有三个自动检查：快速测试和仓库规则各约一分钟；改了 `drivers/` 还会编译驱动，5 到 10 分钟。GitHub 繁忙时要多等一会儿。第一次提 PR 要等维护者点一下才开始检查；在自己的 fork 里不用等我们。

`-s` 会加一行 Signed-off-by，意思是代码是你写的，或者你有权提交（[DCO](https://developercertificate.org/)）。忘了加？`git rebase --signoff origin/main`。提交的作者始终是你。

## 代码在哪里

| 想改什么 | 看哪里 |
| --- | --- |
| 屏幕：热插拔、分辨率、旋转 | `drivers/maliwddm/hpd.c`、`hdmi.c`、`display.c`、`rotate.h` |
| 某个设置 | `drivers/maliwddm/maliwddm.h`，[SETTINGS](docs/dev/SETTINGS.md) |
| 温度、频率 | `drivers/maliwddm/perfdata_calc.h`、`gpuclk_calc.h` |
| 视频解码 | `video/vdec.c` |
| Direct3D、OpenGL、某个游戏画面不对 | `mesa-patches/` |
| 内存、提交任务 | `drivers/maliwddm/memory.c`、`command.c` |

各部分怎样配合：[overview](docs/dev/overview.md)（英文）。
