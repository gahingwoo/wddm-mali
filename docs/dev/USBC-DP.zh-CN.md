# USB-C DisplayPort 输出（UsbcDp）

[English](USBC-DP.md) | 简体中文

2026-11-26 起在本仓库和 edk2-rk3576 的 `main` 上。RK3576 的 DisplayPort 控制器通过 USB-C 口（DisplayPort Alt Mode）驱动一台显示器，在 Windows 11 23H2 下作为 HDMI 旁边的第二块屏。只要 `rkusbcpd` 管着带 DisplayPort 的口（需要固件选项），驱动就默认打开（`UsbcDp` 2）。RK3576 上只板测过一种情况：TaishanPi 3M，一台显示器（AOC Q27B3S2，2560x1440 60 Hz），一根 USB-C 转 DP 线，只试了一个插入方向，开机前插好。RK3576 的其他情况，包括热插拔（`UsbcDp` 2），都没有板测；RK3588 部分（见下）已板测。

代码：`drivers/maliwddm/dp_calc.h`（算术部分，由 `tests/dp-host` 检查）、`dp.c`（硬件操作）、`hpd.c`（设置里的 `UsbcDp`、子设备、VidPN、`DpDualCommit`、`DpPoll`）、`scanout.c`（把 DP 的帧缓冲加进 VOP2 IOMMU）。固件部分见 edk2-rk3576 的 `docs/usbc-dp.md`。

## 用户能得到什么

- **开机前**插好的 USB-C 显示器、带 DP 或 HDMI 输出的 USB-C 扩展坞、USB-C 转 DP/HDMI 转接头，会作为 HDMI 旁边的扩展桌面出现。Windows 可以按它的 EDID 设置分辨率和刷新率，最高 2560x1600 60 Hz。
- 显示器关了再开，或者转接头后面的线拔了再插，大约两秒内会重新被认出来（驱动通过 AUX 询问接收端，见下面的"HPD"）。
- `UsbcDp` 设为 2 并装上 woa-rockchip 的 `rkusbcpd`：显示器可以随时插拔，正反都行（见下面"RK3576 的热插拔"）。
- 没接 HDMI 时固件画面显示在 USB-C 上：Windows 就从这台显示器启动，HDMI 在接上显示器之前算未连接。
- 不支持：通过这个口给板子供电的显示器，DP 音频。

## 板子

| 板子 | USB-C 是否接了 DP | 依据 |
|---|---|---|
| TaishanPi 3M | 是 | 立创 EDA 原理图 v1.4：`DP_TX_AUXP/N` 从 SoC 接到插座的 SBU1/SBU2；`TYPEC_DPTX_AUX_PUPDCTL1` 在 AL3 脚 = GPIO4_C4，`..._PUPDCTL2` 在 AK1 脚 = GPIO4_C5；四对 SuperSpeed 线（`USB3_OTG0_SSTX1/2`、`SSRX1/2`）都接到插座；FUSB302 U40 的 VCONN 脚 12/13 接 VCCA_3V3_S0 |
| ArmSoM CM5-IO | 是 | 底板原理图 V1.1：`TYPEC_AUXP/N` 在 SBU1/SBU2；主线 DTS：FUSB302 带 `altmodes { displayport { svid = 0xff01 } }`、`sbu1-dc-gpios = GPIO4_C4`、`sbu2-dc-gpios = GPIO4_C5`，USBDP PHY 作为方向开关和 DP alt mode 复用器 |
| ROCK 4D | 否 | 它的 USB-C 口只供电 |

两块板子用的是同样的引脚、同样的 PHY 和同样的 Type-C 控制器，所以固件代码是共用的；只有 FUSB302 所在的 I2C 总线（TaishanPi I2C2，CM5-IO I2C0）和 VBUS 开关（GPIO0_B6、GPIO2_B6）不同。

## 硬件

```
FUSB302 (I2C) --- CC ---+
                        USB-C 插座
USBDP PHY pad 0..3 -----+  SS 线对   （两条 DP lane + USB3，或四条 DP lane）
USBDP PHY AUX ----------+  SBU1/SBU2 （按插入方向由 GPIO4_C4/C5 偏置）
     ^ lane、AUX 极性、HPD：VO1_GRF_SOC_CON0
DW DP 控制器 DP0 0x27E40000 (PD_VO1) <-- VOP2 VP1 (DP0_IF_CTRL 0x18C)
```

- **DP 控制器**：Synopsys DW DP，主线里的 `rockchip,rk3576-dp`（Linux 的 `drivers/gpu/drm/bridge/synopsys/dw-dp.c`、`rockchip/dw_dp-rockchip.c`），RK3576 上是 dual pixel 模式，每条 lane 最高 8.1 Gb/s。在 PD_VO1 里；时钟为 pclk_dp0、clk_aux16mhz_0（GPLL / 74）、aclk_dp0。
- **PHY**：DRD0 后面的 USB/DP 组合 PHY（Linux 的 `drivers/phy/rockchip/phy-rockchip-usbdp.c`）。固件本来就在 ExitBootServices 时初始化它的 USB3 部分，两个 pad 复用给 USB、两个给 DP（主线默认的 Type-C 映射），所以加 DP 时不用复位 USB3。
- **VOP2**：任何一个 port 都能驱动 DP0。VP0 归 HDMI；HdmiExtend 下 VP2 归 TaishanPi 的屏；DP 用 **VP1**（最大 2560x1600，vendor 内核里 dclk 上限 300 MHz）、Esmart1（AXI 总线 0，已有的 scan-out IOMMU 设置覆盖它），dclk_vp1 来自 **VPLL**，别的东西都不用它（VP0 用 HDMI PHY 的 PLL，VP2 用 CPLL）。
- **HPD**：USB-C 上没有 HPD 线。对方通过 PD 消息（DP Status、Attention）报告 HPD。RK3576 上，只要 PHY 驱动这么设置，控制器的 HPD 输入就来自 VO1_GRF_SOC_CON0 的第 10/11 位。

## Windows 下由谁协商 Alt Mode：决定

考虑过的方案（来源见加入本文件的提交和 edk2 文档）：

| 方案 | 需要什么 | 结论 |
|---|---|---|
| UCSI（`UcmUcsiCx` + `UcmUcsiAcpiClient`） | 一个 PPM：在 EC 上跑 PD 和 alt mode 的固件。我们没有 EC；放在另一个 Windows 驱动里的 PPM 照样要装下整套 PD 协议栈，而且 UCSI 仍然没有把 HPD 交给显示驱动的通路 | 否 |
| `UcmTcpciCx` 客户端 | 微软的软件 PD 策略引擎，带 DisplayPort alt mode 事件（`IOCTL_UCMTCPCI_PORT_CONTROLLER_DISPLAYPORT_CONFIGURED`、`..._HPD_STATUS_CHANGED`），接口按 TCPCI 设计。FUSB302 不是 TCPCI（寄存器表和 FIFO token 都是自己的；Linux 也把 `fusb302.c` 和 `tcpci.c` 分开），所以客户端要把 TCPCI 语义映射到它上面。需要 woa-rockchip 的 I2C（`rk3xi2c`）和 GPIO（`rk3xgpio`）驱动以及 FUSB302 的 ACPI 设备；TaishanPi 上固件的 RTC 运行时服务也在用 I2C2 | 做**热插拔**的正路；第二阶段 |
| 自己写 KMDF 驱动（UcmCx 客户端或普通驱动） | 在 Windows 里自带 PD 和 alt mode 协议栈 | 代价等于固件那份再加上 Windows 的各种接口；只有在 23H2 arm64 上 UcmTcpciCx 不存在或不能用时才考虑 |
| **固件在开机时进入 Alt Mode** | 在 UEFI 里、ExitBootServices 时做一次 PD 合约和 VDM；Windows 看到的是一个线上已经有接收端的 DP 控制器 | **第一阶段选这个**：实现"开机前插好就有画面"最省事的路 |

固件方案在开机之后为什么还能用：

- 合约和模式建立后，PD 不需要周期性的消息；对方发来的东西 FUSB302 会继续确认（自动 GoodCRC）。
- 只要对方接受了配置，固件就把 HPD 强制拉高，本驱动改为通过 AUX 检查接收端是否存在（`MwDpSinkThere`：DPCD 有应答，而且转接头这类分支设备报告后面有接收端）。显示器关了再开、转接头另一头重新插拔，都能覆盖到。

没有 `rkusbcpd` 时，开机后插上的线拿不到 5 V、PD 和 alt mode，对方要求应答的请求也没人回。

## 两边怎么衔接

固件和驱动之间除了硬件状态，什么都不传：

| 固件留下的 | 驱动怎么读 |
|---|---|
| PD_VO1 打开，pclk_vo1_root 和 pclk_dp0 不门控 | `Powered()`；否则驱动绝不碰 DP0 和 VO1 GRF（访问会造成同步外部中止） |
| PMA `0x288` 低 4 位：两条 DP lane 的使能 | `MwDpLanePads()` 结合 GRF 的 lane 选择：哪个 PHY pad 承载 DP lane 0 和 1（正插 2 和 3；反插 0 和 1） |
| PMA `0x38C` 第 3 位 DP_INIT_RSTN | PHY 的 DP 部分已经出了初始化复位 |
| VO1_GRF_SOC_CON0 第 10/11 位置位 | 已进入 alt mode；否则 `Dp_Off` 为 3 |

## 驱动做了什么

启动（`MwDpStart`，HDMI 启动且 `HdmiHpd` 为 3 时由 `MwHpdStart` 调用）：上面的检查、关掉 `DEFAULT_FAST_LINK_TRAIN_EN`、读 DPCD 0x000..0x00F（以及 0x2200 的扩展能力）、通过 I2C-over-AUX 读 EDID（最多四块）、生成模式。如果接收端有应答，就报告两个 VidPN source 和两个子设备：子设备 0 是 HDMI，子设备 1 是 DisplayPort（`D3DKMDT_VOT_DISPLAYPORT_EXTERNAL`）。

设置模式（`MwDpModeSet`，由 `DpDualCommit` 调用）：

1. 关视频流，DP0 离开它的 port，VP1 进入 standby（DSP_HOLD_VALID），复位 DP 控制器，与主线每次关闭时的做法相同（`Dp_ResetHpd`）。
2. VPLL 设为像素时钟的偶数倍（`MwVpllFor`：有整数设置就用整数，没有就用 PLL 的 16 位小数，误差不到 0.1 ppm），dclk_vp1_src = VPLL / Div。如果别的输出也在用 VPLL（`MwVpllOthers`），就拒绝这次设置，什么都不改。
3. 叠加层（Esmart1 作为 VP1 的第 2 层、三个混合器、BG_DLY 16），Esmart1 指向 DP 自己的帧缓冲。
4. 在 STANDBY 置位的情况下写 VP1 时序，VP_DSP_CTRL 整个只写一次（AAAA）；DP0_IF_CTRL 写 MUX 1、PCLK_DIV、极性，不写 EN。然后 DP0_IF_CTRL 置 EN，VP1 退出 standby，与主线先开 CRTC 再开 bridge 的顺序相同：只有 VP1 的像素时钟送到 DP0 时，控制器的视频寄存器（0x300 到 0x330）才写得进去。
5. 链路：接收端进 D0，设置 PHY 的链路速率（DP_CMN_RSTN、TX_LINK_BW、ROPLL 锁定），两条 lane，时钟恢复（TPS1）和通道均衡（TPS4、TPS3 或 TPS2），把接收端要求的摆幅和预加重写进 PHY 的驱动寄存器；速率按 HBR2、HBR、RBR 逐级下降。
6. 复位 VP1 的像素时钟域（SRST_D_VP1）。DP0 以 VP1 时钟的一半每次取两个像素；复位使两者的相位固定；相位不对时部分像素有一个颜色出错（细竖线）。视频：时序、MSA、TU 和初始阈值（dual pixel）、HBLANK 间隔。写完回读 VIDEO_CONFIG1；和写入的不一致就全部再写一次，仍不一致时 `Dp_Status` 为错误。
7. 打开视频流；如果 TU 或像素时钟不对，`Dp_GenInt` 会显示视频 FIFO 溢出。

速率：最高 HBR2（5.4 Gb/s）。两条 HBR2 lane 是 8.64 Gb/s，超过 VP1 最大模式的需要（2560x1600 60 Hz 缩减消隐：268.5 MHz，6.44 Gb/s）。lane：不管引脚分配是什么，总是两条；为什么优先 D、以及 C 为什么同样可行，见 edk2 文档。

宽度：经 Esmart1（HDMI 启动）到 2560。和屏一起用时 DP 走 Esmart3，它只有 2K 行缓冲（TRM 第 2 部分 11.4.2.6），所以那时不提供宽于 2048 的模式。

## 设置

`HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7402\0\Device Parameters`：

| `UsbcDp` | 作用 |
|---|---|
| 0 | 关闭。不映射任何寄存器、不预留内存，驱动和以前一样。 |
| 1 | 启动时，在 HDMI 启动且 `HdmiHpd` 为 3（HDMI 的默认值）的情况下：预留 DP 的帧缓冲（16 MiB，VP1 最大模式），如果固件进入了 alt mode 且接收端有应答，DP 就是第二块屏。DSI 启动且 `HdmiExtend` 为 1 时，它是第三块屏（屏 VP2 用 Esmart1，HDMI VP0 用 Esmart0，DP VP1 用 Esmart3）；没有 `HdmiExtend` 时在 DSI 启动下忽略。 |
| 2 | 同 1，另加热插拔：只要固件给 PD_VO1 上了电，没插东西也报告 DP 子设备，插拔由 `rkusbcpd` 通知。`rkusbcpd` 上次启动时管着带 DisplayPort 的口（`Enum\ACPI\RKCP7302\0` 下 `Pd_HostOnly` 为 0），这就是默认值，否则默认 0。 |

固件那一半是设置选项"USB-C DisplayPort (experimental)"（设备管理器，RK3576 设置）。两边都要打开。

### RK3576 的热插拔（`UsbcDp` 2）

需要打开了该选项的 edk2-rk3576 固件（它用三个 `GpioIo` 把接口声明为 `RKCP7302`），以及 woa-rockchip 的 `rkusbcpd`（见其 `docs/dev/usbc-pd.md`）。还没有上过板。`usbcport.c` 的做法和 RK3588 一样（见下），不同之处：

- 拔掉显示器后立即停止视频流，即使 Windows 还保留着这条路径（`Dp_GoneParks`）；在此之前 `rkusbcpd` 拿不到 PHY。显示器插回来后恢复原来的模式。
- PD_VO1 没上电（选项关着）：没有 DP 子设备，`Dp_Off` 为 1。
- `rkusbcpd` 设置 PHY 期间，以及 PMA 处于复位时（PMU1CRU SOFTRST_CON00 位 12），这里不读 PMA。
- `Dp_WasScreen` 为 1：固件画面原来在 USB-C 显示器上（`Dp_IfAtStart`，DP0_IF_CTRL）。这时 HDMI 上没有显示器，就报告为未连接。
- 和 DSI 屏一起用时，DP 需要 `HdmiExtend` 1，与 `UsbcDp` 1 相同。

## 跟踪值

在 `Device Parameters\maliwddm` 下：

| 名称 | 含义 |
|---|---|
| `Dp_Setting`、`Dp_On`、`Dp_Connected` | 设置值；是否报告了 DP；接收端是否存在 |
| `Dp_Off` | 没开的原因：1 PD_VO1 关着或时钟门控，2 映射失败，3 固件没有进 alt mode（lane、HPD 位、DP_INIT_RSTN），4 单 lane 接收端 |
| `Dp_Fw` | PMA 0x288 << 16 \| VO1_GRF_SOC_CON0 低 16 位 |
| `Dp_Pads` | 找到的 lane 数 \| lane 0 的 pad << 8 \| lane 1 的 pad << 16 |
| `Dp_HpdStatus` | 控制器的 HPD_STATUS（bit 11:9 为 7 表示已插入） |
| `Dp_CapsStatus`、`Dp_Caps0`、`Dp_Caps5` | DPCD 读取状态；第 0..3 字节；第 5、6、0x0E 字节 |
| `Dp_EdidSize`、`Dp_EdidStatus`、`Dp_Modes`、`Dp_Mode0` | EDID 和由它得到的模式 |
| `Dp_Commits`、`Dp_Commit`、`Dp_CommitStatus`、`Dp_ModeSet` | commit 次数（source 0 的目标 << 24 \| source 1 的 << 16） |
| `Dp_Step` | 模式设置进行到哪一步：1 standby、2 时钟、3 窗口、4 时序、5 链路、6 视频、7 打开视频流 |
| `Dp_Vpll`、`Dp_VpllLock`、`Dp_Hold` | m \| p << 10 \| s << 16 \| div << 20；CON6；VP1 是否进了 standby |
| `Dp_VpllK`、`Dp_VpllUsers` | 小数 k（16 位补码，整数设置时为 0）；还有谁在用 VPLL：1 VP0，2 VP2，4 DSI 主机（不为 0 就拒绝） |
| `Dp_TrainStep`、`Dp_TrainRate`、`Dp_TrainStatus`、`Dp_TrainDrive`、`Dp_Ropll` | 训练：1 配置 2 CR 3 EQ 4 完成；速率（MHz）\| 状态 << 16；DPCD 0x202..0x205；每条 lane 的 vs/pe；失败时 ROPLL 的锁定位 |
| `Dp_Video5`、`Dp_IfCtrl`、`Dp_GenInt`、`Dp_Status` | VIDEO_CONFIG5；DP0_IF_CTRL；40 ms 后的 GENERAL_INTERRUPT（bit 6 = FIFO 溢出）；结果 |
| `Dp_VideoTries`、`Dp_VideoLost`、`Dp_VideoRb` | 视频寄存器写了几次才写进去（1；2 表示第二次才成功）；两次都没写进去的模式设置次数（没有这个值：没发生过）；当时 VIDEO_CONFIG1 的读数。此时 `Dp_Status` 为 0xC000003E，显示器没有信号 |
| `Dual_HandBack`、`Fb_NotHdmi`、`Dp_LeftOn` | 停止时交出 HDMI 的画面并关掉 DP：0 完成，2 不需要，或只有 DP 接着显示器（RK3588）；启动时 1：交来的画面不是 HDMI 的；1：VP1 还开着，已关掉 |
| `Dp_Changes`、`Dp_Indicate`、`Dp_ParkHold` | 接收端出现或消失；DxgkCbIndicateChildStatus；停用时 VP1 是否进了 standby |

### 每一步都返回 0，但显示器没有信号

只用于 RK3576。在 Device Parameters 里把 `DpTrace` 设为 1，重启驱动：每次设置模式约 2 秒后回读一次硬件，写到 `DpRb2_*`。2 还读 DP0_IF_CTRL 和 VP1 的时序寄存器；0（默认）不读。

| 名称 | 正常 | 否则 |
|---|---|---|
| `Vp1Frames` | 刷新率的一半（约 30） | 0：VP1 没在跑（时钟、standby）；别的数：时钟不对 |
| `Vp1Under`、`Vp1Bus` | 0 | VP1 缺像素；总线错误 |
| `Vp0Frames` | 任意 | 0：HDMI 的端口没有时钟 |
| `GenInt2` 位 6 | 0 | DP 控制器视频 FIFO 溢出：像素时钟或 TU 不对 |
| `Dpcd200` 位 31:16 | 0x7777 | 训练之后又丢了 lane |
| `Dpcd204` 位 7:0、位 8 | 0x81、1 | 没对齐；位 8 为 0：显示器没有和视频流同步 |
| `Dpcd210b` | 0x80008000 | 一秒内每条 lane 的符号错误数（`Dpcd210`：在此之前的，包括训练期间） |
| `PmaDrv0` 到 `PmaDrv3` | 两个 DP pad（`Dp_Pads`）的值相同 | 驱动强度写到了别的 pad 上 |
| `Dpcd600` | 1 | 显示器在睡眠 |
| `Vcfg1` | 有效宽度 << 16 \| 消隐 << 2 | 0x02800280（640x480）：视频寄存器没有写进去 |
| `Vsample` 位 5 | 1 | 视频流关着 |
| `N`、`Ms` | 递增 | 回读没有运行 |

## 规模

| 部分 | 行数 |
|---|---|
| `dp_calc.h`（AUX、能力、训练规则、驱动表、VPLL、视频、模式过滤） | 约 600 |
| `dp.c`（AUX、EDID、PHY 速率和驱动强度、训练、VP1、停用） | 约 700 |
| `hpd.c` 和 `scanout.c` 的集成（设置、预留、子设备、`DpDualCommit`、`DpPoll`、帧缓冲种类） | 约 350 |
| `tests/dp-host` | 约 250 |

固件部分（edk2）：PD 和 alt mode 约 760 行，PHY/时钟/电源约 150 行，选项和板级约 200 行。

## RK3588（JLCLab (LCKFB) TaishanPi 4M）

2026-12-20 在 TaishanPi 4M 上板测通过，默认关闭（`UsbcDp` 1）。开机前插好转接器，开机后重新插拔需要重启。固件：edk2-rk3588 fork 的 `master`（v1.1-tspi4m.1 起）开机进入 alt mode 并在 ExitBootServices 保留。
驱动：DP0（0xFDE50000，quad pixel）在 VP1 上经 Esmart1 输出，dclk 取 GPLL/CPLL 整数分频，lane 数取固件和显示器都支持的（pin C 为 4）。
HDMI 启动时是第二个源；DSI 启动且 HdmiExtend 时是第三个源（屏 VP2、HDMI VP0、DP VP1）。
细节和 trace 名见英文版 RK3588 一节，上板测试见 [USBC-DP-RK3588-TEST.zh.md](USBC-DP-RK3588-TEST.zh.md)。

**热插拔，`UsbcDp` 2**（`usbcport.c`，2026-12-21 上板测通过）：配合 woa-rockchip 的 `rkusbcpd`（见其 `docs/dev/usbc-pd.md`）管理 USB-C 口。开机没插也报告 DP 子设备；rkusbcpd 通过 `\Callback\RkUsbcPort0` 通知：alt mode 没了立即断开；PHY 重新设置后（`PHY_DONE`）或模式已配置但 DP 还没起来时，在轮询线程里重新 `MwDpStart`；PHY 设置期间 `PhyHeld` 挡住所有 PMA 访问。

板上结果：开机后再插转接器，不用重启就有画面；重插 DP 线、翻转转接头都能恢复画面。需要 woa-rockchip main eeffc33 或更新的 `rk3xi2c`（旧版在 rkusbcpd 通信下可能破坏内核内存，MEMORY_MANAGEMENT 0x1A），以及带“USB-C DisplayPort”选项的 edk2 固件。屏、HDMI、DP 三个可以同时扩展，重启后也还在（2026-12-26：屏 1280x800、DP 2560x1440、HDMI 接采集卡）。HDMI 和 DP 接在同一台显示器的两个输入口上不算测试：Windows 会看到同一台显示器两次，只用其中一路。

## 板上测试计划

需要：一块 TaishanPi 3M 或 CM5-IO，HDMI 接一台显示器；USB-C 上依次接第二台显示器：(1) USB-C 转 HDMI 或 DP 的转接线，(2) 一台带 USB-C 输入、不给对方充电的显示器，(3) 一个带 DP 或 HDMI 输出的扩展坞；串口。固件和驱动用 `main` 的 CI 产物；打开固件选项，`UsbcDp` 设为 1，重启。

1. **只测固件**（选项开，驱动设置为 0），每种对端设备、两个插入方向，各至少 3 次：串口显示 `DP alt mode: configured`，`pin D`（扩展坞）或 `pin C`（转接头），`UsbDpPhy DP: PD_VO1 on, lanes 0x..`。扩展坞上的 USB3 仍然是 SuperSpeed（设备管理器）。不接对端、以及接 USB 硬盘时，启动时间不变。
2. **驱动**：`Dp_On` 为 1，`Dp_Caps0` 合理，`Dp_Modes` 大于 2，Windows 显示两块屏；扩展能用；在 DP 屏上分别设 1920x1080、2560x1440、1280x720；每次 `Dp_TrainStep` 为 4，`Dp_GenInt` 第 6 位为 0。
   2560x1440 为 241.70 MHz 的显示器：`Dp_Mode0` 0x0A0005A0，`Dp_Vpll` 0x004204A1，`Dp_VpllK` 0x2222，`Dp_VpllUsers` 0，`Dp_Status` 0；旁边的 HDMI 开 2560x1440，画面不变，两边各放视频十分钟。
3. USB-C 插头**两个方向**都测。
4. **显示器关了再开**，转接头的 HDMI 线拔了再插：`Dp_Changes` 增加，画面回来。
5. **HDMI 不受影响**：`UsbcDp` 为 0 时，注册表跟踪值和 HDMI 的行为（改模式、热插拔）都和以前一样。
6. **关机和重启**干净（没有 WHEA：之前 XHC0 的 SError 就出在这个 PHY 的 USB3 部分）。

## 风险

- RK3576 上只跑过一台显示器、一根线、一个插入方向。扩展坞、HDMI 转接头、另一个方向、热插拔和 CM5-IO 都没有跑过。
- 引脚分配 C 只用两条 lane：对方的 lane 2 和 3 收到的是 USB3 发送端的信号。它们不参与训练（lane 数为 2），但坚持要四条 lane 的接收端不会出画面。
- 扩展坞如果在 Configure 之后发需要应答的 PD 消息，在 Windows 下没有 `rkusbcpd` 时就会复位 alt mode。
- DP 的模式列表由 `MwHdmiModes` 生成，所以 HDMI PHY 做不出的模式在 DP 列表里也没有（实际上很少）。
- 三块屏同时用（屏、HDMI、DP）是我们自己排的，这块板子上没有 Linux 这样跑过。RK3588 上同样三块时 HDMI 和 DP 是黑的，原因还不知道。
- primary 的刷新率按尺寸查（`MwDualSourceOf`，和 HdmiExtend 一样）：HDMI 和 DP 分辨率相同时，source 1 的 primary 报告的是 source 0 的刷新率。
