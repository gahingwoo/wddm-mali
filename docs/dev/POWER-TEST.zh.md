# 休眠恢复（PowerResume）上板测试

说明见 [POWER.md](POWER.md)。默认关，没上过板。先在 4M（eMMC 上的 Windows）做，再做 3M。
休眠本身的条件（FACS、eMMC 驱动、`power-states.ps1 -Hibernate On`）见 woa-rockchip 分支
`power-states` 的 `docs/dev/power-states.md`。全程开着 SSH 和串口记录。

```
$k='HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7410\0\Device Parameters'   # 3M: RKCP7402，1M: RKCP6402
reg query "$k\maliwddm" | findstr /i "PowerResume Pw_ CsfPower TdrCount GpuUp"
```

| 步 | 做什么 | 预期 |
|---|---|---|
| 1 | 装新驱动，不设 `PowerResume`，重启；关屏再开一次 | 和现在一样；`PowerResume 0`，没有 `Pw_Step` |
| 2 | `reg add $k /v PowerResume /t REG_DWORD /d 1 /f`，重启；再正常关机、开机一次 | 关机不卡；开机后桌面正常 |
| 3 | `shutdown /h`，断电 5 秒再上电 | 回到原桌面；`Pw_Step 15`、`Pw_GpuUp 1`、`Pw_GpuFails 0`；4M `CsfPowerUpResult 0`；FurMark 跑 30 秒，`TdrCount` 不涨 |
| 4 | `PowerResume` 改 3，重启；只接小屏，亮度调到 40%，再做第 3 步 | 画面回来，亮度还是 40%；`Pw_Fb 0` |
| 5 | 小屏 + HDMI 扩展，HDMI 设成非默认分辨率，再做第 3 步 | HDMI 黑约 2 秒后回来，分辨率不变，窗口回到原位；`Pw_Relit` 至少 1，`Pw_RelitFails 0` |
| 6 | 休眠后、上电前把 HDMI 换成另一台显示器；再做一次，这次拔掉不接 | 新显示器出画面、分辨率是它自己的；不接时只剩小屏，之后插上能亮 |
| 7 | 第 5 步连做 5 次 | 每次都回来；`Pw_GpuUps` 每次加 1；系统日志没有 4101、41 |
| 8 | 快速启动：`reg add "HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\Power" /v HiberbootEnabled /t REG_DWORD /d 1 /f`，关机、开机 | 桌面正常，`Pw_Step 15`。其他驱动出问题属预期，记下是哪个 |

任何一步不对：停下，导出整个 `$k\maliwddm` 键和串口日志，然后撤销。

撤销（SSH 里执行，屏幕黑着也可以；cmd 和 PowerShell 都能用，3M、1M 把 RKCP7410 换成自己的）：

```
reg delete "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7410\0\Device Parameters" /v PowerResume /f
reg add "HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\Power" /v HiberbootEnabled /t REG_DWORD /d 0 /f
powercfg /h off
shutdown /r /t 0
```

SSH 也连不上：断电再上电。恢复失败时 Windows 会问是否删除恢复数据，选删除，正常启动后再执行上面四行。

只有板子能回答：休眠后 PD_GPU 是否已经打开；固件恢复启动时是否照常点亮屏幕；dxgkrnl 在 D0 之后会不会自己再提交一次显示设置。
