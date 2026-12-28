# drops.ps1 - play one film in H.264, HEVC, VP9 and AV1, with and without
# sound, in Edge or Chrome, and write down dropped frames, stalls and decode
# times (drops.js says what each number is). In random order, several
# rounds, so that heat or a busy system does not fall on one codec.
#
#   powershell -ExecutionPolicy Bypass -File drops.ps1 -Clips C:\clips
#   ... -Match "1080p60" -Seconds 300 -Rounds 3 -Browser chrome -Note "sync-all"
#
# Clips: made by make-clips.sh, with its clips.json. Run it in the desktop
# session, in a console of its own, and leave the mouse alone: a browser
# window that is covered or minimised does not draw. The browser gets a
# profile of its own and the ones already open are not touched.
#
# Output, in -Out: results.jsonl (everything, one line for each playback),
# results.csv, summary.txt, umd-log.txt (what the driver said of its
# decoders, when C:\mali\log is there: how long the waits for queued
# pictures were).
#
# Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
# SPDX-License-Identifier: GPL-2.0-only

param([Parameter(Mandatory)][string]$Clips, [string]$Match = '.', [int]$Seconds = 300, [int]$Rounds = 1,
      [ValidateSet('edge', 'chrome')][string]$Browser = 'edge', [string]$Exe, [string]$Out, [string]$Note = '',
      [string]$ExtraArgs = '', [int]$Port = 9333, [int]$Seed = 0, [switch]$Raw, [switch]$FullScreen)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$Clips = (Resolve-Path $Clips).Path
if (-not $Out) { $Out = Join-Path (Get-Location) ('drops-' + (Get-Date -Format 'yyyyMMdd-HHmmss')) }
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
if (-not $Exe) {
  $places = if ($Browser -eq 'edge') { 'Microsoft\Edge\Application\msedge.exe' } else { 'Google\Chrome\Application\chrome.exe' }
  $Exe = @($env:ProgramFiles, ${env:ProgramFiles(x86)}, $env:LOCALAPPDATA) | Where-Object { $_ } |
         ForEach-Object { Join-Path $_ $places } | Where-Object { Test-Path $_ } | Select-Object -First 1
  if (-not $Exe) { throw "no $Browser here; name it with -Exe" }
}

# Windows PowerShell 5.1 unrolls a JSON array only when it is asked for by name.
$json = [IO.File]::ReadAllText((Join-Path $Clips 'clips.json')) | ConvertFrom-Json
$list = @($json | ForEach-Object { $_ } | Where-Object { $_.name -match $Match })
if (-not $list) { throw "no clip matches $Match" }
foreach ($c in $list) {
  if ($c.frames -lt $Seconds * $c.fps) { throw "$($c.name) has $($c.frames) frames, too few for $Seconds s; it would end or loop" }
}

# --- what the machine is set to, for the record
$head = @("drops.ps1 $(Get-Date -Format s) $Note", "browser: $Exe $((Get-Item $Exe).VersionInfo.ProductVersion) $ExtraArgs",
          "windows: $([Environment]::OSVersion.Version)", "clips: $Clips, $($list.Count) of $Seconds s, $Rounds round(s)")
foreach ($id in 'RKCP7410', 'RKCP7402') {
  $k = "HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI\$id\0\Device Parameters"
  if (Test-Path -LiteralPath $k) {
    $p = Get-ItemProperty -LiteralPath $k
    $v = $p.PSObject.Properties | Where-Object { $_.Name -match '^(UmdVideo|UmdReportFL11|UmdCompute|GpuDvfs|HwCursor)' } | Sort-Object Name |
         ForEach-Object { "$($_.Name)=$($_.Value)" }
    $head += "$id`: " + $(if ($v) { $v -join ' ' } else { 'defaults' })
  }
}
foreach ($f in 'vdec-sync-all', 'vdec-shared-copy', 'log') { if (Test-Path "C:\mali\$f") { $head += "C:\mali\$f is there" } }
$head | Tee-Object (Join-Path $Out 'summary.txt')

# --- the browser, over the DevTools protocol
$browserProfile = Join-Path $env:TEMP "video-drops-$PID"
$page = ([Uri](Join-Path $here 'drops.html')).AbsoluteUri
$arguments = "--user-data-dir=`"$browserProfile`" --remote-debugging-port=$Port --remote-allow-origins=* --no-first-run " +
             "--no-default-browser-check --autoplay-policy=no-user-gesture-required --allow-file-access-from-files " +
             "--disable-features=msEdgeSidebarV2,Translate --window-size=1600,900 $(if ($FullScreen) { '--start-fullscreen' }) $ExtraArgs `"$page`""
$proc = Start-Process -FilePath $Exe -ArgumentList $arguments -PassThru
$ct = [Threading.CancellationToken]::None
$buf = New-Object byte[] 1048576
$script:id = 0
$script:task = $null

function Connect-Page {
  for ($i = 0; $i -lt 60; $i++) {
    try {
      $t = (Invoke-RestMethod "http://127.0.0.1:$Port/json/list") | ForEach-Object { $_ } |
           Where-Object { $_.type -eq 'page' -and $_.url -like '*drops.html*' } | Select-Object -First 1
      if ($t) {
        $script:ws = New-Object System.Net.WebSockets.ClientWebSocket
        $script:ws.Options.KeepAliveInterval = [TimeSpan]::FromSeconds(20)
        $script:ws.ConnectAsync([Uri]$t.webSocketDebuggerUrl, $ct).Wait()
        return
      }
    } catch { }
    Start-Sleep 1
  }
  throw 'the browser did not open the page'
}

function Send-Command($method, $params) {
  $script:id++
  $b = [Text.Encoding]::UTF8.GetBytes((@{ id = $script:id; method = $method; params = $params } | ConvertTo-Json -Compress -Depth 6))
  $script:ws.SendAsync([ArraySegment[byte]]$b, 'Text', $true, $ct).Wait()
  $script:id
}

# Messages until the answer to $wanted, $null after $limit seconds; media
# properties on the way go into $script:media.
function Receive-Answer($wanted, $limit) {
  $end = (Get-Date).AddSeconds($limit)
  $sb = New-Object Text.StringBuilder
  while ($true) {
    if (-not $script:task) { $script:task = $script:ws.ReceiveAsync([ArraySegment[byte]]$buf, $ct) }
    $left = [int]($end - (Get-Date)).TotalMilliseconds
    if ($left -le 0 -or -not $script:task.Wait($left)) { return $null }
    $r = $script:task.Result
    $script:task = $null
    [void]$sb.Append([Text.Encoding]::UTF8.GetString($buf, 0, $r.Count))
    if (-not $r.EndOfMessage) { continue }
    $j = $sb.ToString() | ConvertFrom-Json
    [void]$sb.Clear()
    if ($j.method -eq 'Media.playerPropertiesChanged') { foreach ($p in $j.params.properties) { $script:media[$p.name] = $p.value } }
    if ($j.method -eq 'Media.playerErrorsRaised') { $script:media['error'] = ($j.params.errors | ConvertTo-Json -Compress -Depth 8) }
    if ($j.id -eq $wanted) { return $j }
  }
}

# The driver's log lines since the last call: what became of its decoders.
$seen = @{}
function Get-UmdLines {
  if (-not (Test-Path C:\mali\log)) { return @() }
  foreach ($f in Get-ChildItem C:\mali\log -File -ErrorAction SilentlyContinue |
                 Where-Object { $_.Name -match '^(msedge|chrome)' -and $_.LastWriteTime -gt $started }) {
    try {
      $s = [IO.File]::Open($f.FullName, 'Open', 'Read', 'ReadWrite, Delete')
      $from = if ($seen[$f.FullName]) { $seen[$f.FullName] } else { 0 }
      [void]$s.Seek($from, 'Begin')
      $rd = New-Object IO.StreamReader($s)
      $text = $rd.ReadToEnd()
      $seen[$f.FullName] = $s.Position
      $rd.Dispose()
      $text -split "`r?`n" | Where-Object { $_ -match 'video: .*(destroyed after|pictures queued|decoder .*created|failed|NV12 decoder textures)' }
    } catch { }
  }
}

$started = Get-Date
$rows = @()
$lines = New-Object IO.StreamWriter((Join-Path $Out 'results.jsonl'), $false)
$random = if ($Seed) { New-Object Random($Seed) } else { New-Object Random }
try {
  Connect-Page
  $script:media = @{}
  for ($i = 0; ; $i++) {                # the page's script has to be there
    $a = Receive-Answer (Send-Command 'Runtime.evaluate' @{ expression = 'typeof play'; returnByValue = $true }) 20
    if ($a -and $a.result.result.value -eq 'function') { break }
    if ($i -ge 50) { throw 'drops.html did not load its script' }
    Start-Sleep -Milliseconds 200
  }
  [void](Send-Command 'Media.enable' @{})
  [void](Get-UmdLines)
  for ($round = 1; $round -le $Rounds; $round++) {
    $order = @($list | Sort-Object { $random.Next() })
    foreach ($c in $order) {
      $spec = @{ name = $c.name; src = ([Uri](Join-Path $Clips $c.file)).AbsoluteUri; fps = $c.fps; seconds = $Seconds; raw = [bool]$Raw } |
              ConvertTo-Json -Compress
      $script:media = @{}
      $cpu0 = Get-CimInstance Win32_PerfRawData_PerfOS_Processor -Filter "Name='_Total'" -ErrorAction SilentlyContinue
      $n = Send-Command 'Runtime.evaluate' @{ expression = "play($spec).then(JSON.stringify)"; awaitPromise = $true; returnByValue = $true }
      $a = Receive-Answer $n ($Seconds + 60)
      $cpu1 = Get-CimInstance Win32_PerfRawData_PerfOS_Processor -Filter "Name='_Total'" -ErrorAction SilentlyContinue
      if (-not $a) { throw "$($c.name): no answer from the page after $($Seconds + 60) s" }
      if ($a.result.exceptionDetails) { throw "$($c.name): $($a.result.exceptionDetails | ConvertTo-Json -Compress -Depth 5)" }
      $r = $a.result.result.value | ConvertFrom-Json
      Start-Sleep 1
      $umd = @(Get-UmdLines)
      $busy = if ($cpu0 -and $cpu1 -and $cpu1.Timestamp_Sys100NS -ne $cpu0.Timestamp_Sys100NS) {
        [Math]::Round(100 * (1 - ($cpu1.PercentProcessorTime - $cpu0.PercentProcessorTime) / ($cpu1.Timestamp_Sys100NS - $cpu0.Timestamp_Sys100NS)), 1) }
      $r | Add-Member round $round
      $r | Add-Member note $Note
      $r | Add-Member codec $c.codec
      $r | Add-Member height $c.height
      $r | Add-Member fps $c.fps
      $r | Add-Member sound $c.sound
      $r | Add-Member cpu_percent $busy
      $r | Add-Member decoder $script:media['kVideoDecoderName']
      $r | Add-Member hardware $script:media['kIsPlatformVideoDecoder']
      $r | Add-Member media_error $script:media['error']
      $r | Add-Member umd $umd
      $lines.WriteLine(($r | ConvertTo-Json -Compress -Depth 8))
      $lines.Flush()
      if ($umd) { @("== round $round $($c.name)") + $umd | Add-Content (Join-Path $Out 'umd-log.txt') }
      $wait = @($umd | Where-Object { $_ -match 'longest (\d+) us' })[-1]
      $row = [pscustomobject][ordered]@{
        round = $round; clip = $c.name; decoder = $r.decoder; frames = $r.total; dropped = $r.dropped; per1000 = $r.per_1000
        missing = $r.missing; stalls = $r.stalls; stall_ms = $r.stall_ms; longest_ms = $r.longest_ms
        decode_p50 = $r.decode_ms.p50; decode_p99 = $r.decode_ms.p99; decode_max = $r.decode_ms.max; page_ms = $r.page_longest_ms
        cpu = $busy; speed = $r.speed; pass = $r.pass; error = $r.error
        waits = $(if ($wait -match '(\d+) waits for one, mean (\d+) us, 99% under (\d+) us, longest (\d+) us') { "$($Matches[1])x mean $($Matches[2]) p99 $($Matches[3]) max $($Matches[4]) us" })
      }
      $rows += $row
      $row | Export-Csv (Join-Path $Out 'results.csv') -NoTypeInformation -Append
      '{0:HH:mm:ss} {1} {2,-22} {3,-20} dropped {4}/{5} ({6} in 1000), stalls {7}, longest {8} ms, decode p99 {9} ms {10}' -f (Get-Date), $round,
        $c.name, $r.decoder, $r.dropped, $r.total, $r.per_1000, $r.stalls, $r.longest_ms, $r.decode_ms.p99, $(if ($r.pass) { 'ok' } else { 'BAD' })
    }
  }
} finally {
  $lines.Dispose()
  if ($script:ws) { try { [void](Send-Command 'Browser.close' @{}) } catch { } }
  Start-Sleep 2
  if (-not $proc.HasExited) { Stop-Process -Id $proc.Id -ErrorAction SilentlyContinue }
  Start-Sleep 1
  Remove-Item -Recurse -Force -LiteralPath $browserProfile -ErrorAction SilentlyContinue
}

# --- the table: each clip over its rounds, then what sound and codec do
$table = $rows | Group-Object clip | ForEach-Object {
  $g = $_.Group
  $t = ($g | Measure-Object frames -Sum).Sum
  $d = ($g | Measure-Object dropped -Sum).Sum
  [pscustomobject][ordered]@{
    clip = $_.Name; rounds = $g.Count; frames = $t; dropped = $d; per1000 = $(if ($t) { [Math]::Round(1000 * $d / $t, 2) })
    each = ($g | ForEach-Object { $_.dropped }) -join ' '; stalls = ($g | Measure-Object stalls -Sum).Sum
    longest_ms = ($g | Measure-Object longest_ms -Maximum).Maximum; decode_p99 = ($g | Measure-Object decode_p99 -Maximum).Maximum
    pass = @($g | Where-Object { -not $_.pass }).Count -eq 0
  }
} | Sort-Object clip
$table | Format-Table -AutoSize | Out-String -Width 200 | Tee-Object -Append (Join-Path $Out 'summary.txt')
$bad = @($table | Where-Object { -not $_.pass }).Count
"$($table.Count - $bad) of $($table.Count) clips pass (at most 1 frame in 1000 dropped, no stall); results in $Out" |
  Tee-Object -Append (Join-Path $Out 'summary.txt')
exit $(if ($bad) { 2 } else { 0 })
