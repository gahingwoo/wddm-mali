# SPDX-License-Identifier: GPL-2.0
# Direct3D 9 of a maliumd build against WARP, on a CI runner (tests/d3d9).
#   ci\d3d9-test.ps1 -Dll <maliumd or libgallium_d3d10.dll> -Out <dir> [-Panfrost]
# cl for the architecture of the DLL has to be on the path. The pictures and
# logs are left in Out. -Panfrost: the DLL has Panfrost, which then compiles
# and submits everything to the shim's stand-in for the kernel driver.
param([Parameter(Mandatory)][string]$Dll, [string]$Out = 'd3d9', [switch]$Panfrost)
$ErrorActionPreference = 'Stop'
$Dll = (Resolve-Path $Dll).Path
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
cl /nologo /W3 /O2 /EHsc /MT /Iinclude tests\d3d9\d3d9test.cpp "/Fo:$Out\d3d9test.obj" "/Fe:$Out\d3d9test.exe"
if ($LASTEXITCODE) { throw 'd3d9test build failed' }

# The driver's own log (C:\mali\log), one directory a run.
$log = 'C:\mali\log'
$bad = @()

function Run($name, $arguments, $vars = @{}, $allowed = @(0), $exe = "$Out\d3d9test.exe") {
  foreach ($k in $vars.Keys) { Set-Item "Env:$k" $vars[$k] }
  Remove-Item -Recurse -Force $log -ErrorAction SilentlyContinue
  New-Item -ItemType Directory -Force $log | Out-Null
  $w = [Diagnostics.Stopwatch]::StartNew()
  $p = Start-Process -FilePath $exe -ArgumentList $arguments -WorkingDirectory $Out -NoNewWindow -PassThru `
         -RedirectStandardOutput "$Out\$name.txt" -RedirectStandardError "$Out\$name.err"
  $null = $p.Handle
  if ($p.WaitForExit(300000)) { $code = $p.ExitCode } else { Stop-Process -Id $p.Id -Force; $code = 'hang' }
  foreach ($k in $vars.Keys) { Remove-Item "Env:$k" -ErrorAction SilentlyContinue }
  Get-ChildItem $log -Filter "$(Split-Path -Leaf $exe)-*" -ErrorAction SilentlyContinue | Get-Content | Set-Content "$Out\$name.log"
  $t = @(Get-Content "$Out\$name.txt" -ErrorAction SilentlyContinue)
  Write-Host "===== ${name}: exit $code after $([int]$w.Elapsed.TotalSeconds) s"
  $t | Out-Host
  if ($code -notin $allowed) {
    Write-Host "----- the driver's log, its end"
    Get-Content "$Out\$name.log" -Tail 40 -ErrorAction SilentlyContinue | Out-Host
    $script:bad += "$name ($code)"
  }
  $t
}

$sw = @{ GALLIUM_DRIVER = 'softpipe'; D3D10UMD_UMDD3D9 = '1' }
# The ARM64 runner has no desktop to look at: nothing drawn shows there.
$skip = if ($env:PROCESSOR_ARCHITECTURE -eq 'ARM64') { ' skip=on-screen' } else { '' }
$null = Run 'warp' "out=$Out\ref full$skip"
$null = Run 'warp-ex' "ex out=$Out\ref-ex full$skip"
$null = Run 'softpipe' "umd=$Dll ref=$Out\ref out=$Out\ours" $sw
$null = Run 'softpipe-ex' "umd=$Dll ref=$Out\ref-ex ex" $sw
# The alpha test as on a Mali, in the pixel shader.
$null = Run 'softpipe-as-mali' "umd=$Dll ref=$Out\ref" ($sw + @{ D3D10UMD_D3D9_ALPHA_SHADER = '1' })
# One frame written down (D3D9Trace.cpp), the way a board does it.
$dump = "$Out\dump"
New-Item -ItemType Directory -Force $dump | Out-Null
Set-Content "$dump\go" ''
$null = Run 'softpipe-dump' "umd=$Dll show=1500" ($sw + @{ D3D10UMD_D3D9_DUMP = $dump })
if ((Test-Path "$dump\go") -or -not (Select-String -Path "$dump\draws.txt" -Pattern '^draw 1: hr 0x00000000' -Quiet) -or
    -not (Select-String -Path "$dump\draws.txt" -Pattern '^end' -Quiet) -or -not (Test-Path "$dump\target-after-draw-*.raw")) { $bad += 'softpipe-dump (no frame)' }
# Off, the default: the runtime is to find what it finds with a driver that
# has no OpenAdapter at all, which is what maliumd was before.
$none = Run 'no-entry' "umd=$env:SystemRoot\System32\version.dll" @{} @(0, 1, 2)
$off = Run 'off' "umd=$Dll" @{ GALLIUM_DRIVER = 'softpipe' } @(0, 1, 2)
$same = @($none, $off) | ForEach-Object { (@($_) -match '^(PASS|FAIL|INFO CreateDevice)') -join "`n" }
if ($same[0] -ne $same[1]) { $bad += 'off (not the same as a driver without Direct3D 9)' }
if ($Panfrost) {
  # On the runtime's callbacks, as on a board, with a played kernel driver.
  $v = @{ GALLIUM_DRIVER = 'panfrost'; MALIKM_TRACE = '0' }
  $null = Run 'sim' "umd=$Dll kmd=sim nocheck full" $v
  $null = Run 'sim-ex' "umd=$Dll kmd=sim nocheck full ex" $v
  # A reset of the GPU (a job too long): the kernel gives the device state 2 or
  # 3, and a program mends that with TestCooperativeLevel and Reset. State 4 is
  # the adapter's stop, where the runtime allows no Reset, with WARP neither:
  # it takes a new IDirect3D9.
  foreach ($x in '', ' ex') {
    foreach ($l in 2, 3, 4) {
      $n = "sim-lost-$l$($x.Trim())"
      $t = Run $n "umd=$Dll kmd=sim show=$(if ($l -eq 4) { 13000 } else { 4000 }) lose=$l$x" $v
      if ($l -ne 4 -and -not ($t -match '^PASS show-reset')) { $bad += "$n (Reset did not mend it)" }
    }
  }
  foreach ($gpu in 'g52', 'g610') {
    $v = @{ GALLIUM_DRIVER = 'panfrost'; D3D10UMD_UMDD3D9 = '1'; MALIKM_FAKE = '1'; MALIKM_FAKE_GPU = $gpu }
    $null = Run "panfrost-$gpu" "umd=$Dll nocheck" $v
    if (-not (Select-String -Path "$Out\panfrost-$gpu.err", "$Out\panfrost-$gpu.txt" -Pattern 'malikm-fake: submit' -Quiet)) { $bad += "panfrost-$gpu (nothing submitted)" }
    # Nothing runs the shader here, so its code says it: an integer element
    # (SHORT4) is to come as a float, not as its bits (LD_ATTR .auto).
    foreach ($k in $v.Keys) { Set-Item "Env:$k" $v[$k] }
    $env:BIFROST_MESA_DEBUG = 'shaders'
    & "$Out\d3d9test.exe" "umd=$Dll" nocheck only=vertex-types *> "$Out\attributes-$gpu.txt"
    foreach ($k in @($v.Keys) + 'BIFROST_MESA_DEBUG') { Remove-Item "Env:$k" }
    # (Mesa's own shaders for clears are in there too, with .auto: theirs are
    # floats already.)
    foreach ($n in 0, 1) {
      if (-not (Select-String -Path "$Out\attributes-$gpu.txt" -Pattern "load_input.*dest_type=float32.*VERT_ATTRIB_GENERIC$n\b" -Quiet)) { $bad += "attributes-$gpu (element $n is not loaded as a float)" }
    }
    # The adapter goes away at one of the driver's requests to it: the program
    # is told, and neither crashes nor waits for good.
    foreach ($n in 40, 120, 400) {
      $t = Run "lost-$gpu-$n" "umd=$Dll show=1500" ($v + @{ MALIKM_FAKE_LOST = "$n" }) @(0, 1, 2)
      if (-not ($t -match 'device lost: 0x8876|CreateDevice: 0x8')) { $bad += "lost-$gpu-$n (the program was not told)" }
    }
  }
}
# A WPF program: with WARP, and with this driver. WPF picks Direct3D 9Ex and
# its own shaders, and needs what no picture above asks for.
Copy-Item tests\d3d9\wpf.ps1 $Out
cl /nologo /W3 /O2 /EHsc /MT /LD /Iinclude tests\d3d9\umdhook.cpp "/Fo:$Out\umdhook.obj" "/Fe:$Out\umdhook.dll"
if ($LASTEXITCODE) { throw 'umdhook build failed' }
$ps = if ($env:VSCMD_ARG_TGT_ARCH -eq 'x86') { "$env:SystemRoot\SysWOW64\WindowsPowerShell\v1.0\powershell.exe" } else { 'powershell.exe' }
$runs = @(@('wpf', '', @{}), @('wpf-softpipe', "-Umd `"$Dll`"", ($sw + @{ D3D10UMD_D3D9_FRAME = "$Out\wpf-softpipe-frame.bmp" })))
if ($Panfrost) { $runs += , @('wpf-sim', "-Umd `"$Dll`" -Sim", @{ GALLIUM_DRIVER = 'panfrost' }) }
foreach ($r in $runs) {
  Run $r[0] "-NoProfile -ExecutionPolicy Bypass -File `"$Out\wpf.ps1`" -Seconds 4 -Shot `"$Out\$($r[0]).png`" $($r[1])" $r[2] @(0) $ps | Out-Null
}
foreach ($n in @($runs | Select-Object -Skip 1 | ForEach-Object { $_[0] })) {
  if (-not (Select-String -Path "$Out\$n.txt" -Pattern 'tier 2,.*libgallium' -Quiet)) { $bad += "$n (not tier 2 on this driver)" }
}
if ($bad) { throw "Direct3D 9: $($bad -join ', ')" }
