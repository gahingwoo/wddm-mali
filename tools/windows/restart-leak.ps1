# restart-leak.ps1 - turns the Mali off and on again and again and compares
# what is left each time (docs/RESTART-LEAK.md). Ends with PASS or FAIL.
#
#   powershell -ExecutionPolicy Bypass -File C:\mali\restart-leak.ps1 -AllowBlackScreen
#   ... -Rounds 50 -Load        more rounds, with the desktop drawing in between
#
# While the adapter is off nothing of the driver may be left: its pool (by
# its tags), the pages and register mappings it counts itself (LeftPages,
# LeftMaps in the trace). After the first rounds the numbers must be the
# same every time: any growth is a FAIL. Handles of the System process are
# other drivers' too, so there one more in every round is a FAIL, and a few
# more or fewer are not. What grew elsewhere in the kernel is a note.
# With somebody logged on, the screens and their sizes must be the same
# after the last round as before the first.
#
# Needs board-test.ps1 next to it (the same functions turn the adapter off
# and on, with the same task that turns it on again if this one dies), an
# administrator, and -AllowBlackScreen when every screen is on the Mali.
#
# Exit code: 0 PASS, 1 FAIL, 2 could not run.
#
# Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
# SPDX-License-Identifier: GPL-2.0-only

param(
    [ValidateRange(4, 1000)][int]$Rounds = 12,
    [ValidateRange(1, 20)][int]$Warm = 3,       # rounds before the comparison starts
    [ValidateRange(0, 120)][int]$Settle = 5,    # seconds after each change
    [switch]$Load,                              # a program draws between the restarts
    [switch]$AllowBlackScreen,
    [string]$Out = 'C:\mali\restart-leak',
    [string]$Mock = ''                          # tests/restart-leak: a file with a pretend board
)

$leak = @{ Rounds = $Rounds; Warm = $Warm; Settle = $Settle; Load = [bool]$Load; Black = [bool]$AllowBlackScreen; Out = $Out; Mock = $Mock }
. (Join-Path $PSScriptRoot 'board-test.ps1')
$ErrorActionPreference = 'Stop'

# The driver's pool tags, as poolmon shows them: maliwddm.h MW_TAG, csfgpu.c
# CSF_TAG, hitch.c HX_TAG, maligpu.c.
$script:OurTags = 'Mlwd', 'Mwcf', 'Mwhx', 'Mlmk'

# ------------------------------------------------------------------ what there is

if (-not ('MaliPool' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
public static class MaliPool {
    [DllImport("ntdll.dll")]
    static extern int NtQuerySystemInformation(int cls, IntPtr buf, int len, out int need);
    // SYSTEM_POOLTAG: tag, paged allocs, frees, bytes, non-paged allocs, frees, bytes.
    // Tag -> { live paged allocations, bytes, live non-paged allocations, bytes }.
    public static Dictionary<string, long[]> Read() {
        int len = 1 << 20, need, st;
        for (;;) {
            IntPtr p = Marshal.AllocHGlobal(len);
            try {
                st = NtQuerySystemInformation(22, p, len, out need);
                if (st == unchecked((int)0xC0000004)) { len = Math.Max(len * 2, need + 65536); continue; }
                if (st != 0) throw new Exception("NtQuerySystemInformation(SystemPoolTagInformation) 0x" + st.ToString("x8"));
                var d = new Dictionary<string, long[]>(StringComparer.Ordinal);
                int n = Marshal.ReadInt32(p), at = 8, i, k;
                for (i = 0; i < n; i++, at += 40) {
                    var t = new byte[4];
                    for (k = 0; k < 4; k++) { byte b = Marshal.ReadByte(p, at + k); t[k] = b >= 32 && b < 127 ? b : (byte)'.'; }
                    var v = new long[] {
                        (long)(uint)Marshal.ReadInt32(p, at + 4) - (uint)Marshal.ReadInt32(p, at + 8), Marshal.ReadInt64(p, at + 16),
                        (long)(uint)Marshal.ReadInt32(p, at + 24) - (uint)Marshal.ReadInt32(p, at + 28), Marshal.ReadInt64(p, at + 32) };
                    string s = Encoding.ASCII.GetString(t);
                    long[] old;
                    if (d.TryGetValue(s, out old)) for (k = 0; k < 4; k++) v[k] += old[k];
                    d[s] = v;
                }
                return d;
            } finally { Marshal.FreeHGlobal(p); }
        }
    }
}
'@
}

function Read-Pool { [MaliPool]::Read() }
function Read-SystemHandles { [long](Get-Process -Id 4).HandleCount }

# One look: { ours = "tag" -> live, bytes; other = tag -> live; handles; pages; maps;
# kept, lost: framebuffers left for the next start, and left for good (fbkeep.c) }.
function Get-Look([string]$DevId) {
    $p = Read-Pool; $ours = [ordered]@{}; $other = @{}
    foreach ($t in $script:OurTags) { $v = @(0, 0, 0, 0); if ($p.ContainsKey($t)) { $v = $p[$t] }; $ours[$t] = @([long]($v[0] + $v[2]), [long]($v[1] + $v[3])) }
    foreach ($t in $p.Keys) { if ($script:OurTags -notcontains $t) { $other[$t] = [long]($p[$t][0] + $p[$t][2]) } }
    $x = Read-Trace $DevId
    [pscustomobject]@{ ours = $ours; other = $other; handles = (Read-SystemHandles); pages = $x['LeftPages']; maps = $x['LeftMaps']; kept = $x['Fb_Kept']; lost = $x['Fb_Lost'] }
}

# The screens that are on and their sizes; nothing when nobody is logged on.
function Get-Shown {
    if (-not $script:User) { return '' }
    $r = Get-Screens
    if (-not $r -or $r.error) { return '' }
    @($r.screens | ForEach-Object { "$($_.width)x$($_.height)" } | Sort-Object) -join ', '
}

# Something to draw between two restarts: a window that moves for a while.
function Start-Work { if ($script:User) { [void](Invoke-Desk 'pace' @{ seconds = 5 } 60) } }

# ------------------------------------------------------------------ the verdict

function Get-Median($v) { $s = @($v | Sort-Object); if (-not $s.Count) { return 0 }; $s[[int][math]::Floor(($s.Count - 1) / 2)] }

# $Looks: one Get-Look per round, the adapter off. Returns the lines of the
# table and what is wrong.
function Get-Verdict($Looks, [int]$Skip) {
    $l = @($Looks); $bad = @(); $note = @(); $rows = @()
    if ($l.Count -lt $Skip + 2) { return @{ bad = @("only $($l.Count) rounds were seen"); note = @(); rows = @() } }
    $after = @($l[$Skip..($l.Count - 1)]); $first = $after[0]; $last = $after[-1]
    foreach ($t in $first.ours.Keys) {
        $n = @($after | ForEach-Object { $_.ours[$t][0] }); $b = @($after | ForEach-Object { $_.ours[$t][1] })
        $rows += "pool $t  live $($n -join ' ')  bytes $($b[0]) -> $($b[-1])"
        if ((($n | Measure-Object -Maximum).Maximum) -gt $n[0] -or (($b | Measure-Object -Maximum).Maximum) -gt $b[0]) { $bad += "pool ${t}: $($n[0]) -> $($n[-1]) allocations, $($b[0]) -> $($b[-1]) bytes with the adapter off" }
        elseif ($n[-1]) { $note += "pool ${t}: $($n[-1]) allocations stay with the adapter off, no more each time" }
    }
    foreach ($w in @('pages', 'pages (4 KiB) the driver still holds'), @('maps', 'register mappings the driver still has')) {
        $v = @($after | ForEach-Object { $_.($w[0]) })
        if (@($v | Where-Object { $null -eq $_ }).Count) { $bad += "$($w[1]): the trace has no Left* value (an older driver)"; continue }
        $rows += "$($w[1])  $($v -join ' ')"
        if ((($v | Measure-Object -Maximum).Maximum) -gt $v[0]) { $bad += "$($w[1]): $($v[0]) -> $($v[-1])" }
        elseif ($v[-1]) { $note += "$($w[1]): $($v[-1]) stay, no more each time" }
    }
    $f = @($after | ForEach-Object { $_.kept } | Where-Object { $null -ne $_ })
    if ($f.Count) { $rows += "framebuffers kept for the next start  $($f -join ' ')" }
    $f = @($l | ForEach-Object { $_.lost } | Where-Object { $_ })
    if ($f.Count) { $bad += "framebuffers left for good (Fb_Lost): $($f -join ' ')" }
    # Handles: the middle of the first third against the middle of the last.
    $h = @($after | ForEach-Object { $_.handles }); $k = [math]::Max(1, [int][math]::Floor($h.Count / 3))
    $grow = (Get-Median $h[($h.Count - $k)..($h.Count - 1)]) - (Get-Median $h[0..($k - 1)]); $over = [math]::Max(1, $h.Count - $k)
    $rows += "handles of System  $($h -join ' ')"
    if ($grow -ge $over) { $bad += "handles of the System process: +$grow in $over rounds" }
    elseif ($grow -gt 0) { $note += "handles of the System process: +$grow in $over rounds, less than one a round" }
    foreach ($t in @($last.other.Keys | Sort-Object)) {
        $v = @($after | ForEach-Object { [long]$_.other[$t] }); $up = $true
        for ($i = 1; $i -lt $v.Count; $i++) { if ($v[$i] -le $v[$i - 1]) { $up = $false; break } }
        if ($up) { $note += "pool $t (not ours) grew in every round: $($v[0]) -> $($v[-1]) allocations" }
    }
    @{ bad = $bad; note = $note; rows = $rows }
}

# ------------------------------------------------------------------ the rounds

if ($leak.Mock) { . $leak.Mock }

function Invoke-Rounds {
    $dev = Get-MaliDevice
    if (-not $dev) { Write-Host 'restart-leak: no Mali with maliwddm here'; return 2 }
    if (-not (Test-Admin)) { Write-Host 'restart-leak: run it as an administrator'; return 2 }
    if (-not $leak.Black) { Write-Host 'restart-leak: every screen on the Mali goes dark for a few seconds in each round; say -AllowBlackScreen'; return 2 }
    [void](New-Item -ItemType Directory -Force $leak.Out)
    $script:RunDir = $leak.Out; $log = Join-Path $leak.Out ('restart-leak-{0:yyyyMMdd-HHmmss}.txt' -f (Get-Date))
    $say = { param($t) Write-Host $t; [IO.File]::AppendAllText($log, "$t`r`n") }
    $drv = Get-DriverInfo $dev.id
    & $say "restart-leak: $($dev.chip), driver $($drv.version), Windows $(Get-WindowsInfo), $($leak.Rounds) rounds"
    New-RunDirectory $leak.Out; $script:User = Get-DesktopUser; $shown = Get-Shown
    $looks = @(); $stop = ''; $dwm = @(Get-DwmIds); $boot = Get-BootId
    for ($i = 1; $i -le $leak.Rounds -and -not $stop; $i++) {
        if ($leak.Load) { Start-Work }
        Set-EnableTask $dev.id
        $r = Set-AdapterState $dev.id $false
        if ($r) { $stop = "round ${i}: the adapter did not stop: $r" }
        else {
            Pause-Sec $leak.Settle
            $x = Get-Look $dev.id; $looks += $x
            & $say ("  {0,3}  ours {1,4} live  {2,9} bytes   pages {3,6}  maps {4,3}  kept {6}  handles {5}" -f $i, (@($x.ours.Values | ForEach-Object { $_[0] }) | Measure-Object -Sum).Sum, (@($x.ours.Values | ForEach-Object { $_[1] }) | Measure-Object -Sum).Sum, $x.pages, $x.maps, $x.handles, $x.kept)
        }
        $r = Set-AdapterState $dev.id $true
        if ($r -and -not $stop) { $stop = "round ${i}: the adapter did not start: $r" }
        if (-not $r) { Remove-EnableTask }
        if (-not $stop -and -not (Wait-For { (Read-Trace $dev.id)['GpuUp'] -eq 1 } 15)) { $stop = "round ${i}: the GPU did not come up" }
        Pause-Sec $leak.Settle
    }
    $v = Get-Verdict $looks $leak.Warm; $end = Get-Shown
    $bad = @($v.bad); if ($stop) { $bad = @($stop) + $bad }
    if ((Get-BootId) -ne $boot) { $bad += 'Windows restarted in between' }
    if ($shown -and $end -ne $shown) { $bad += "screens: $shown before, $(if ($end) { $end } else { 'none' }) now" }
    elseif ($shown) { $v.rows += "screens  $shown, before and after" }
    else { $v.note += 'the screens were not compared (nobody is logged on)' }
    $now = @(Get-DwmIds); $gone = @($dwm | Where-Object { $now -notcontains $_ })
    if ($gone.Count) { $v.note += "dwm.exe was replaced (board-test.ps1 looks into that)" }
    & $say ''
    foreach ($t in $v.rows) { & $say "  $t" }
    foreach ($t in $v.note) { & $say "  note: $t" }
    foreach ($t in $bad) { & $say "  GREW OR FAILED: $t" }
    & $say $(if ($bad.Count) { "FAIL: $($bad.Count) finding(s)" } else { "PASS: nothing grew after round $($leak.Warm)" })
    & $say "written to $log"
    if ($bad.Count) { 1 } else { 0 }
}

if ($MyInvocation.InvocationName -eq '.') { return }
try { $code = Invoke-Rounds } catch { Write-Host "restart-leak: $($_.Exception.Message)"; exit 2 }
exit ([int]@($code)[-1])
