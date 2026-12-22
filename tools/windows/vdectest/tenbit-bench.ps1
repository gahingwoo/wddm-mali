# tenbit-bench.ps1 - 10-bit decode on the RK3588: the CPU path against the
# GPU one and against software decode (docs/VIDEO-DECODE.md, section 11).
#
#   powershell -ExecutionPolicy Bypass -File tenbit-bench.ps1 -Clips D:\clips10 [-Ffmpeg D:\ffmpeg\bin\ffmpeg.exe]
#
# For each clip in -Clips: decode to the texture, frames left on the GPU,
#   cpu  D3D10UMD_VDEC_ZEROCOPY=0: the CPU unpacks or copies each picture
#   gpu  the default: the decoder or the GPU writes the texture
# with frames a second and processor seconds a second of video at 60 fps
# (1.00: one core busy all the time), and then the MD5 of every frame, both
# ways, against software decode.
#
# Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
# SPDX-License-Identifier: GPL-2.0-only

param(
    [Parameter(Mandatory = $true)][string]$Clips,
    [string]$Ffmpeg = "ffmpeg.exe",
    [string]$Out = "tenbit.txt",
    [switch]$NoMd5
)

function Run([string]$zc, [string]$arguments) {
    if ($zc) { $env:D3D10UMD_VDEC_ZEROCOPY = $zc } else { Remove-Item Env:D3D10UMD_VDEC_ZEROCOPY -ErrorAction SilentlyContinue }
    $i = New-Object System.Diagnostics.ProcessStartInfo $Ffmpeg, "-hide_banner -nostdin -benchmark $arguments"
    $i.UseShellExecute = $false
    $i.RedirectStandardError = $true
    $i.RedirectStandardOutput = $true
    $p = [System.Diagnostics.Process]::Start($i)
    $e = $p.StandardError.ReadToEndAsync()
    $o = $p.StandardOutput.ReadToEnd()
    $p.WaitForExit()
    Remove-Item Env:D3D10UMD_VDEC_ZEROCOPY -ErrorAction SilentlyContinue
    $t = $e.Result + $o
    $r = @{ Exit = $p.ExitCode; Frames = 0; Cpu = 0.0; Wall = 0.0; Md5 = 'none'; Hw = $t -notmatch 'Failed setup for format d3d11|hwaccel initialisation returned error' }
    $m = [regex]::Matches($t, 'frame=\s*(\d+)')
    if ($m.Count) { $r.Frames = [int]$m[$m.Count - 1].Groups[1].Value }
    if ($t -match 'utime=([0-9.]+)s stime=([0-9.]+)s rtime=([0-9.]+)s') { $r.Cpu = [double]$Matches[1] + [double]$Matches[2]; $r.Wall = [double]$Matches[3] }
    if ($t -match 'MD5=([0-9a-f]{32})') { $r.Md5 = $Matches[1] }
    return $r
}

function Say([string]$s) { Write-Host $s; Add-Content -Path $Out -Value $s }

Say ("tenbit-bench {0}" -f (Get-Date -Format "yyyy-MM-dd HH:mm"))
foreach ($c in Get-ChildItem $Clips -File | Sort-Object Name) {
    foreach ($way in @(@('cpu', '0'), @('gpu', ''))) {
        $r = Run $way[1] "-hwaccel d3d11va -hwaccel_output_format d3d11 -i `"$($c.FullName)`" -an -f null -"
        if ($r.Exit -ne 0 -or -not $r.Frames -or -not $r.Wall -or -not $r.Hw) { Say ("{0,-20} {1}  FAILED or not the hardware (exit {2}, {3} frames)" -f $c.Name, $way[0], $r.Exit, $r.Frames); continue }
        Say ("{0,-20} {1}  {2,6:N1} fps  {3,5:N2} cores at 60 fps  ({4} frames)" -f $c.Name, $way[0], ($r.Frames / $r.Wall), ($r.Cpu / $r.Frames * 60), $r.Frames)
    }
    if (-not $NoMd5) {
        $n = '-frames:v 120 -an -pix_fmt yuv420p10le -f md5 -'
        $sw = Run '' "-i `"$($c.FullName)`" $n"
        $a = Run '0' "-hwaccel d3d11va -i `"$($c.FullName)`" $n"
        $b = Run '' "-hwaccel d3d11va -i `"$($c.FullName)`" $n"
        $ok = $sw.Md5 -ne 'none' -and $a.Hw -and $b.Hw
        Say ("{0,-20} md5  cpu {1}  gpu {2}" -f $c.Name, $(if ($ok -and $a.Md5 -eq $sw.Md5) { 'SAME' } else { 'DIFFERENT' }), $(if ($ok -and $b.Md5 -eq $sw.Md5) { 'SAME' } else { 'DIFFERENT' }))
    }
}
