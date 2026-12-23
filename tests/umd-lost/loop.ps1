# SPDX-License-Identifier: GPL-2.0-only
# A test program over the emulated Mali (MALIKM_FAKE), once for each request
# to the kernel driver at which its device is lost, or a request fails:
#
#   loop.ps1 -Var MALIKM_FAKE_LOST -Tag tri-g610 -Exe triangle.exe -Argl '...'
#
# The first run counts the requests. At most -Runs are then tried: the first
# ones all, the later ones spread out. A program that crashes or hangs fails;
# one that reports an error does not. A crash is run again under cdb. With
# -Report nothing fails: the crashes are listed.
param(
  [Parameter(Mandatory)] [string] $Tag,
  [Parameter(Mandatory)] [string] $Exe,
  [string] $Argl = ' ',
  [string] $Var = 'MALIKM_FAKE_LOST',
  [string] $Suffix = '',
  [int] $Runs = 80,
  [int] $Seconds = 60,
  [string] $Symbols = 'out',
  [switch] $Report
)
$cdb = (Get-ChildItem 'C:\Program Files (x86)\Windows Kits\10\Debuggers' -Recurse -Filter cdb.exe -ErrorAction SilentlyContinue |
          Where-Object { $_.FullName -match '\\arm64\\' } | Select-Object -First 1).FullName
$path = (Resolve-Path $Exe).Path

function One([string] $value) {
  Set-Item "Env:$Var" $value
  $p = Start-Process -FilePath $path -ArgumentList $Argl -NoNewWindow -PassThru `
         -RedirectStandardOutput "lost-$Tag.out" -RedirectStandardError "lost-$Tag.err"
  $null = $p.Handle
  if (-not $p.WaitForExit($Seconds * 1000)) {
    if ($cdb) { & $cdb -p $p.Id -y $Symbols -c '.lines -e; ~*kn 30; q' 2>&1 | Out-File "lost-$Tag-$value-hang.txt" }
    Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue
    return 'hang'
  }
  return $p.ExitCode
}

$sw = [Diagnostics.Stopwatch]::StartNew()
$r = One '1000000000'
$m = Select-String -Path "lost-$Tag.err" -Pattern 'malikm-fake: (\d+) requests' | Select-Object -Last 1
if (-not $m) { Get-Content "lost-$Tag.out", "lost-$Tag.err" | Select-Object -Last 40 | Out-Host; throw "${Tag}: no request count (exit $r)" }
$n = [int]$m.Matches[0].Groups[1].Value
$at = @()
$first = [Math]::Min($n, [int]($Runs / 2))
for ($i = 1; $i -le $first; $i++) { $at += $i }
$left = $Runs - $first
for ($i = 1; $i -le $left -and $n -gt $first; $i++) { $at += $first + [int][Math]::Floor(($n - $first) * $i / $left) }
$at = @($at | Sort-Object -Unique)

$bad = @()
$codes = @{}
foreach ($i in $at) {
  $c = One "$i$Suffix"
  $codes["$c"] = 1 + $codes["$c"]
  if ($c -eq 'hang' -or $c -lt 0) {
    $bad += "$i$Suffix"
    Write-Host "${Tag}: $Var=$i$Suffix -> $c"
    Get-Content "lost-$Tag.err" -ErrorAction SilentlyContinue | Select-String -NotMatch 'ioctl|  ->' | Select-Object -Last 8 | Out-Host
    if ($c -ne 'hang' -and $cdb -and $bad.Count -le 6) {
      $a = @([regex]::Matches($Argl, '"([^"]*)"|(\S+)') | ForEach-Object { $_.Groups[1].Value + $_.Groups[2].Value })
      & $cdb -g -G -y $Symbols -c '.lines -e; kn 30; r; q' $path @a 2>&1 | Out-File "lost-$Tag-$i-crash.txt"
      Get-Content "lost-$Tag-$i-crash.txt" | Select-String -Pattern '^ *[0-9a-f]{2} |^\(.*c0000|x\d+=.*x\d+=' | Select-Object -First 34 | Out-Host
    }
    if ($c -eq 'hang') { Get-Content "lost-$Tag-$i$Suffix-hang.txt" -ErrorAction SilentlyContinue | Select-String -NotMatch 'NatVis|ModLoad' | Select-Object -Last 60 | Out-Host }
    if ($bad.Count -ge 12) { break }
  }
}
Remove-Item "Env:$Var"
$s = ($codes.Keys | Sort-Object | ForEach-Object { "exit $_ x$($codes[$_])" }) -join ', '
Write-Host "== ${Tag}: $Var, $n requests, $($at.Count) of them tried in $([int]$sw.Elapsed.TotalSeconds) s: $s; $($bad.Count) bad"
if ($bad.Count -and -not $Report) { throw "${Tag}: crashed or hung with $Var at $($bad -join ' ')" }
