# wddm-mali

[English](README.md) | 简体中文

瑞芯微 RK3588、RK3576、RK3566 的通用 Windows 显卡驱动。驱动按芯片写，不绑定某一块板子：只要板子能启动 Windows，并且 UEFI 固件把 GPU 提供给 Windows，就能安装。支持 RK3588 的 Mali-G610，以及 RK3576 和 RK3566 的 Mali-G52；桌面、3D 和浏览器都用 GPU 绘制，也负责驱动屏幕。

![RK3588，TaishanPi 4M：GpuTest FurMark 1024x640，60 秒 1112 分，旁边是任务管理器的 GPU 页](docs/imgs/tspi4m-2026-12-22-furmark.png)

## 轻松安装

TaishanPi 1M、3M、4M、CM5-IO 和 ROCK 4D 已经装好 Windows 的话：在板子上运行 [Rockchip Tools](https://github.com/gahingwoo/rockchip-tools/releases/latest) 的安装程序，打开**更新**，点**全部更新**，重启。不用命令行。其他 RK3588 板子看[这一页](docs/RK3588-OTHER-BOARDS.zh-CN.md)。

## 使用

驱动随 [woa-rockchip](https://github.com/gahingwoo/woa-rockchip/blob/main/README.zh-CN.md) 发布，和板子的其他驱动在同一个包里。给用户的页面在那边：

- [各板能用什么](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/status.zh-CN.md)
- [安装和更新](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/update.zh-CN.md)
- [显示和屏幕](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/display.zh-CN.md)
- [视频播放](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/video.zh-CN.md)
- [3D，以及哪些程序能跑](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/3d.zh-CN.md)
- [出问题了](https://github.com/gahingwoo/woa-rockchip/blob/main/docs/troubleshooting.zh-CN.md)

本仓库里有：[值得改的设置](docs/user-settings.zh-CN.md)，以及[其他 RK3588 板子](docs/RK3588-OTHER-BOARDS.zh-CN.md)（如 Orange Pi 5、ROCK 5B）。我们只在 TaishanPi 4M 上测试；有贡献者报告驱动在 Orange Pi 5 Pro 的 Windows 11 25H2 上能用。

## 开发

[开发文档](docs/dev/README.md)和 [CONTRIBUTING.md](CONTRIBUTING.md)（都是英文）。欢迎提交 PR，合并时保留你的作者署名。

## 许可证

GPL-2.0，见 [LICENSE](LICENSE)。取自 Mesa 的代码保留它自己的许可证，大多是 MIT。
