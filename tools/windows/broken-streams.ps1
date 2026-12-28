# broken-streams.ps1 - damaged video beside a good one, on the hardware
# decoder: -Count streams for each codec with bytes changed and packets
# missing (FFmpeg's noise bitstream filter), while a good film is decoded
# over and over in another process.
#
#   powershell -ExecutionPolicy Bypass -File broken-streams.ps1 -Clips C:\clips -Ffmpeg C:\ffmpeg\bin\ffmpeg.exe [-Count 125]
#
# -Clips: h264-, hevc-, vp9- and av1-1080p30-quiet.mp4 of
# tools/video-drops/make-clips.sh; the good one is h264-1080p60-quiet.mp4.
#
# Passes when the good film's MD5 is the software decoder's every time, no
# damaged stream takes longer than -Limit seconds, no player crashes and
# Windows reports no display driver event. That a damaged stream gives
# errors is what is wanted.
#
# Exit: 0 passed, 1 not, 2 could not run.
#
# Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
# SPDX-License-Identifier: GPL-2.0-only

param([Parameter(Mandatory)][string]$Clips, [string]$Ffmpeg = 'ffmpeg.exe', [int]$Count = 125, [int]$Limit = 60,
      [string]$Good = 'h264-1080p60-quiet.mp4', [string]$Out = '.\broken-streams')

$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$good = Join-Path $Clips $Good
if (-not (Test-Path $good)) { "no $good"; exit 2 }
$start = Get-Date

function Run-Ffmpeg([string]$arguments, [string]$log, [int]$limit) {
  $p = Start-Process -FilePath $Ffmpeg -ArgumentList "-hide_banner -nostdin -v error $arguments" -NoNewWindow -PassThru `
         -RedirectStandardError "$log.err" -RedirectStandardOutput "$log.txt"
  $null = $p.Handle                     # keeps the exit code
  if ($p.WaitForExit($limit * 1000)) { return $p.ExitCode }
  Stop-Process -Id $p.Id -Force
  return 'hang'
}

$md5 = "-t 20 -i `"$good`" -an -pix_fmt yuv420p -f md5 -"
if ((Run-Ffmpeg $md5 "$Out\good-sw" 600) -ne 0) { 'the software decode of the good film failed'; exit 2 }
$want = (Get-Content "$Out\good-sw.txt" -Raw).Trim()
"good film, software: $want"

# the good film, again and again, until the file is gone
$go = Join-Path $Out 'go'
Set-Content $go 1
$job = Start-Job -ArgumentList $Ffmpeg, $good, $go, "$Out\good-hw.txt" -ScriptBlock {
  param($ffmpeg, $good, $go, $to)
  while (Test-Path $go) {
    $r = (& $ffmpeg -hide_banner -nostdin -v error -hwaccel d3d11va -t 20 -i $good -an -pix_fmt yuv420p -f md5 - 2>$null | Out-String).Trim()
    Add-Content $to $r
  }
}

$bad = 0
try {
  foreach ($codec in 'h264', 'hevc', 'vp9', 'av1') {
    $clip = Join-Path $Clips "$codec-1080p30-quiet.mp4"
    if (-not (Test-Path $clip)) { "${codec}: no clip, left out"; continue }
    $said = 0; $crashed = 0; $hung = 0
    for ($i = 1; $i -le $Count; $i++) {
      $broken = Join-Path $Out 'broken.mkv'
      # from one byte in 200 changed to one in 100000, packets missing in every third
      $amount = [int](200 * [Math]::Pow(500, ($i % 11) / 10))
      $drop = if ($i % 3) { '0' } else { "eq(mod(n+$i\,$(20 + $i % 50))\,1)" }
      if ((Run-Ffmpeg "-y -ss $($i % 200) -t 4 -i `"$clip`" -an -c copy -bsf:v `"noise=amount=${amount}:drop='$drop'`" `"$broken`"" "$Out\make" 60) -ne 0) {
        "${codec} ${i}: not made: $(Get-Content "$Out\make.err" -First 1)"; exit 2
      }
      $c = Run-Ffmpeg "-hwaccel d3d11va -i `"$broken`" -an -f null -" "$Out\broken" $Limit
      if ($c -eq 'hang') { $hung++; Copy-Item $broken "$Out\hang-$codec-$i.mkv" }
      # an exception's code (0xC0000005 and its like); FFmpeg's own errors are others
      elseif ($c -ge -1073741824 -and $c -lt -1073676288) { $crashed++; Copy-Item $broken "$Out\crash-$codec-$i.mkv"; "${codec} ${i}: exit 0x$('{0:x8}' -f $c)" }
      if ((Get-Item "$Out\broken.err").Length) { $said++ }
    }
    "${codec}: $Count damaged streams, $said with errors in FFmpeg's log, $crashed crashed, $hung hung"
    $bad += $crashed + $hung
  }
} finally {
  Remove-Item $go -ErrorAction SilentlyContinue
  $null = Wait-Job $job -Timeout 120
  Remove-Job $job -Force
}

$got = @(Get-Content "$Out\good-hw.txt" -ErrorAction SilentlyContinue)
$wrong = @($got | Where-Object { $_ -ne $want }).Count
"good film beside them: $($got.Count) times, $wrong not as in software"
$events = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; StartTime = $start; Id = 4101 } -ErrorAction SilentlyContinue).Count
"display driver events (4101): $events"
if ($bad -or $wrong -or $events -or $got.Count -lt 2) { 'broken-streams: FAIL'; exit 1 }
'broken-streams: PASS'
exit 0
