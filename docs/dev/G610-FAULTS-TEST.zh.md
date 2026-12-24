# G610 显存访问错误：板测（约 10 分钟，SSH）

分支 `g610-faults`（wddm-mali）。只换 `maliwddm.sys`，用户态驱动不变。设置默认关闭。
说明见 [G610-FAULTS.md](G610-FAULTS.md)。

## 准备（管理员 PowerShell）

```
$k='HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7410\0\Device Parameters'
reg add $k /v CsfFaultLog /t REG_DWORD /d 1 /f
```

装上本分支的驱动包，重启，登录到桌面。

读数命令（下面每一步都用它）：

```
$t=gp "HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7410\0\Device Parameters\maliwddm"
$t.PSObject.Properties | ? Name -match '^(CsfFl|CsfFaultLog|CsfMmuFaults|CsfMaps|CsfResetsGroup|AllocListSize|CommitStatus)' | sort Name | % { '{0}={1}' -f $_.Name,$_.Value }
$t.PSObject.Properties | ? Name -match '_(Pid|RunPid|ByPid)$' | % Value | sort -Unique | ? { $_ } | % { gps -Id $_ -ea 0 | % { '{0} {1}' -f $_.Id,$_.Name } }
```

## 步骤

| 步骤 | 应该看到 |
|---|---|
| 1. 重启后读数 | `CsfFaultLog=1`。没有就是驱动没换上 |
| 2. 用上次出错的接法（不接屏；接屏也出错就接着屏），桌面空着等 2 分钟，读数 | `CsfMmuFaults` 在涨，`CsfFl_N` 跟它差不多；有 `CsfFl00_*` 到 `CsfFl15_*` |
| 3. 打开记事本和 Edge，等 1 分钟，读数 | 同上，数字更大。把第 2、3 步的全部输出原样发回 |
| 4. 只在 `CsfFl_Never` 最多而且 `CsfFl_ListMax=256` 时做：`reg add $k /v AllocListSize /t REG_DWORD /d 4096 /f`，重启，重复第 2、3 步 | `CsfMmuFaults` 为 0 或只有个位数：原因就是列表满了 |
| 5. 接上屏（或拔掉屏）再做一次第 2 步 | 记下有屏和没屏各自的 `CsfMmuFaults` |

## 怎么看

哪个 `CsfFl_` 计数最大，原因就是哪一行：

| 计数 | 意思 |
|---|---|
| `CsfFl_Never` | 这块显存从没被系统调入。`CsfFl_ListMax=256`：列表满了；否则看 `Pid` 和 `RunPid` 不同、或 `Flags` 含 2：别的进程的窗口表面或主表面没被列进去 |
| `CsfFl_Evicted`、`CsfFl_EvictedOld` | 系统把它换出去了，任务还在用。`AgeUs` 是换出后多久出的错 |
| `CsfFl_Destroyed` | 已经释放的显存还在被用 |
| `CsfFl_PastEnd` | 读到了一块显存的末尾之后，`Past` 减 1 是超出的字节数 |
| `CsfFl_Mapped` | 页表里有，GPU 没看到：刷新或时序问题。记下 `Pte`、`AgeUs` |
| `CsfFl_Free`、`CsfFl_Outside` | 地址本身不对 |

`CsfFl_Tmu` 接近 `CsfFl_N`：都是着色器读纹理出的错。`Lanes` 的低 8 位是 1：出错的是 dwm 的任务。

## 还原

```
reg delete $k /v CsfFaultLog /f
reg delete $k /v AllocListSize /f
```

重启。`ScaledModes` 如果还留着，测完一起删。
