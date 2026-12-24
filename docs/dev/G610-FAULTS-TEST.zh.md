# G610 显存访问错误：板测（约 10 分钟，SSH）

分支 `g610-faults`（wddm-mali）。要装整包：内核驱动和这个分支自己编出的 `maliumd_arm64.dll`（修复在用户态驱动里）。
说明见 [G610-FAULTS.md](G610-FAULTS.md)。

## 准备（管理员）

```
wddm-probe set 1300
$k='HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7410\0\Device Parameters'
reg add $k /v CsfFaultLog /t REG_DWORD /d 1 /f
```

重启，登录到桌面。

读数命令（下面每一步都用它）：

```
$t=gp "HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7410\0\Device Parameters\maliwddm"
$t.PSObject.Properties | ? Name -match '^(CsfFl|CsfFaultLog|CsfMmuFaults|CsfJobsFailed|CsfMaps|CsfResetsGroup|WddmVersion|AllocListSize)' | sort Name | % { '{0}={1}' -f $_.Name,$_.Value }
$t.PSObject.Properties | ? Name -match '_(Pid|RunPid|ByPid)$' | % Value | sort -Unique | ? { $_ } | % { gps -Id $_ -ea 0 | % { '{0} {1}' -f $_.Id,$_.Name } }
```

## 步骤

| 步骤 | 应该看到 |
|---|---|
| 1. 重启后读数 | `WddmVersion=4864`（1.3），`CsfFaultLog=1` |
| 2. 桌面空着等 2 分钟，读数 | `CsfMmuFaults=0`（修复前这时约 320） |
| 3. 打开记事本、Edge、设置、触摸键盘，各看一眼，1 分钟后读数 | `CsfMmuFaults=0`，窗口内容都在 |
| 4. 对照：`mkdir C:\mali; ni C:\mali\csf-no-shared-list`，重启，重复第 2 步 | 错误回来（几百次），有 `CsfFl00_*`；`CsfFl_Never` 或 `CsfFl_EvictedOld` 最多，`CsfFl_Tmu` 接近 `CsfFl_N`。原样发回 |
| 5. `del C:\mali\csf-no-shared-list`，`wddm-probe default`，重启，读数 | `WddmVersion=8192`（2.0），`CsfMmuFaults=0` |

第 2、3 步有错误：把读数命令的全部输出原样发回，不用做第 4 步。

## 怎么看 `CsfFl_`

| 计数 | 意思 |
|---|---|
| `CsfFl_Never` | 这块显存从没被系统调入。`Pid` 和 `RunPid` 不同、或 `Flags` 含 2：窗口表面或主表面没被列进去；`CsfFl_ListMax=256`：列表满了，可试 `AllocListSize` 4096 |
| `CsfFl_Evicted`、`CsfFl_EvictedOld` | 调入过，后来被系统换出，任务还在用。`AgeUs` 是换出后多久出的错 |
| `CsfFl_Destroyed` | 已经释放的显存还在被用 |
| `CsfFl_PastEnd` | 读到了一块显存的末尾之后，`Past` 减 1 是超出的字节数 |
| `CsfFl_Mapped` | 页表里有，GPU 没看到：刷新或时序问题。记下 `Pte`、`AgeUs` |
| `CsfFl_Free`、`CsfFl_Outside` | 地址本身不对 |

`CsfFl_Tmu` 接近 `CsfFl_N`：都是着色器读纹理出的错。`Lanes` 的低 8 位是 1：出错的是 dwm 的任务。

## 还原

```
reg delete $k /v CsfFaultLog /f
wddm-probe default
```

重启。`ScaledModes` 如果还留着，测完一起删。
