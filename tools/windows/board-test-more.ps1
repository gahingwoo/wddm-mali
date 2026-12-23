# board-test-more.ps1 - two more modes of board-test.ps1, for what used to
# need somebody at the screen (docs/BOARD-TEST.md):
#
#   board-test.ps1 -Mode isolation -AllowBlackScreen    RK3588
#   board-test.ps1 -Mode tenbit -AllowBlackScreen       RK3588
#
# isolation: programs that draw known pictures and check every pixel, and
# the desktop's pace, while another program makes the GPU fail. The second
# half does it with G610ProcessAs 1, where no program may reach another's
# memory. tenbit: UmdVideo10Bit and Hdmi10Bit on, then decode, colours, the
# cable and the VOP2's window. Settings that need a restart of the adapter
# are held over several steps; the step "back" undoes them.
#
# board-test.ps1 loads this file; it does nothing by itself. Programs:
# siegetest.exe and isotest.exe, next to it.
#
# Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
# SPDX-License-Identifier: GPL-2.0-only

# each: seconds more for every round (-Rounds)
$script:Steps = @($script:Steps | Where-Object { -not $_.final }) + @(
    @{ name = 'iso-calm'; mode = 'isolation'; limit = 200; desk = $true }
    @{ name = 'iso-fault'; mode = 'isolation'; limit = 300; each = 15; desk = $true }
    @{ name = 'iso-badjob'; mode = 'isolation'; limit = 300; each = 15; desk = $true }
    @{ name = 'iso-endless'; mode = 'isolation'; limit = 300; each = 30; desk = $true }
    @{ name = 'iso-oom'; mode = 'isolation'; limit = 300; each = 25; desk = $true }
    @{ name = 'as-on'; mode = 'isolation'; limit = 400 }
    @{ name = 'as-memory'; mode = 'isolation'; limit = 150 }
    @{ name = 'as-many'; mode = 'isolation'; limit = 250; desk = $true }
    @{ name = 'as-fault'; mode = 'isolation'; limit = 300; each = 15; desk = $true }
    @{ name = 'as-endless'; mode = 'isolation'; limit = 300; each = 30; desk = $true }
    @{ name = 'ten-on'; mode = 'tenbit'; limit = 400 }
    @{ name = 'ten-decode'; mode = 'tenbit'; limit = 1200; desk = $true }
    @{ name = 'ten-colour'; mode = 'tenbit'; limit = 200; desk = $true }
    @{ name = 'ten-cable'; mode = 'tenbit'; limit = 90 }
    @{ name = 'ten-plane'; mode = 'tenbit'; limit = 90 }
    @{ name = 'ten-desktop'; mode = 'tenbit'; limit = 200; desk = $true }
    @{ name = 'back'; mode = @('isolation', 'tenbit'); limit = 400; final = $true }
) + @($script:Steps | Where-Object { $_.final })

function Get-Num($t, [string]$n) { if ($null -eq $t[$n]) { [long]0 } else { [long]$t[$n] -band 0xffffffffL } }
function Get-Match([string]$Text, [string]$Pattern) { if ($Text -match $Pattern) { $Matches } }

# ------------------------------------------------------------------ held settings

# Why the screens may not go dark, or ''.
function Get-DarkReason {
    if ($script:Cfg.black) { return '' }
    $s = Get-Screens
    if ($s.error) { return "cannot tell which screens would go dark: $($s.error) (-AllowBlackScreen)" }
    if (@($s.screens | Where-Object { -not $_.mali -and -not $_.virtual }).Count) { return '' }
    'needs a restart of the adapter, and every screen is on the Mali and would go dark (-AllowBlackScreen)'
}

# The adapter off and on, for the settings it reads when it starts. '' is success.
function Restart-Adapter([string]$Why) {
    $before = $(if ($script:User) { Get-Screens })
    $script:Found += @(Get-Health)      # the counters start again below
    Set-EnableTask $script:Dev
    Set-Mark "${Why}: turning the adapter off"
    Add-Journal 'adapter' @{ on = $false }
    $r = Set-AdapterState $script:Dev $false
    if ($r) { return "the adapter did not stop: $r" }
    Pause-Sec 2
    Set-Mark "${Why}: turning the adapter on"
    $r = Set-AdapterState $script:Dev $true
    if ($r) { return "the adapter did not start: $r" }
    Add-Journal 'adapter' @{ on = $true }
    Remove-EnableTask
    if (-not (Wait-For { (Read-Trace $script:Dev)['GpuUp'] -eq 1 } 20)) { return 'the GPU did not come up again' }
    Pause-Sec 8
    $script:Cursor.counters = [pscustomobject]@{}
    if ($before -and -not $before.error) {
        $a = Get-Screens
        if ($a.error -or @($a.screens).Count -ne @($before.screens).Count) { return "$(@($a.screens).Count) screen(s) afterwards, $(@($before.screens).Count) before $($a.error)" }
    }
    ''
}

# Settings that stay until "back", in effect. '' is success.
function Set-HeldSettings([hashtable]$Want, [string]$Why) {
    foreach ($n in @($Want.Keys | Sort-Object)) { Set-TestSetting (Get-DeviceKey $script:Dev) $n $Want[$n] -Hold }
    Add-Journal 'live' @{ on = $true }
    Restart-Adapter $Why
}

function Step-back {
    $left = Restore-All -Held
    if ($left.Count) { return Fail "not put back: $($left -join '; ')" }
    if (-not (Get-RunState $script:RunDir).live) { return Pass 'the driver was not started with other settings' }
    $r = Restart-Adapter 'the settings as before'
    if ($r) { return Fail "the settings are as before, but $r" }
    $t = Read-Trace $script:Dev; $bad = @()
    if ($script:Cfg.mode -eq 'isolation') {
        $want = [int]((Read-Setting 'G610ProcessAs' 0) -ne 0)
        if ((Get-Num $t 'G610ProcessAs') -ne $want) { $bad += "G610ProcessAs in effect $(Get-Num $t 'G610ProcessAs'), set $want" }
    } else {
        $want = [int](Read-Setting 'Hdmi10Bit' 0); if ($want -notin 0, 1, 2) { $want = 0 }
        if (((Get-Num $t 'Deep_Setting') -band 15) -ne $want) { $bad += "Hdmi10Bit in effect $((Get-Num $t 'Deep_Setting') -band 15), set $want" }
    }
    if ($bad.Count) { return Fail ($bad -join '; ') }
    Add-Journal 'live' @{ on = $false }
    Pass 'the driver runs with the settings from before the test'
}

# ------------------------------------------------------------------ the siege

# Must stay where they are whatever one program does: each means that
# everybody lost work, or that dwm was held up.
$script:Everybodys = @('CsfResetGen', 'CsfResetsFull', 'CsfResetFailures', 'TdrDesktopResets', 'CsfInRefusedDesktop', 'CsfSpaceReboots', 'CsfSpaceNoOwner')

# still: the longest the desktop and a victim may stand still, ms. An endless
# job is ended by Windows after TdrDelay, 2 s: until then the GPU is taken.
$script:Attacks = @{
    none    = @{ gap = 0; limit = 0; deskstill = 1500; still = 1500; expect = @() }
    fault   = @{ gap = 12; limit = 12; deskstill = 1500; still = 1500; expect = @('reset'); bite = @('CsfMmuFaults') }
    badjob  = @{ gap = 12; limit = 12; deskstill = 1500; still = 1500; expect = @('reset'); bite = @('CsfCsFatals', 'CsfCsFaults', 'CsfJobsFailed') }
    endless = @{ gap = 25; limit = 20; deskstill = 4000; still = 6000; expect = @('reset', 'tdr', 'livedump'); bite = @('TdrCount', 'CsfResetsEngine') }
    oom     = @{ gap = 20; limit = 25; deskstill = 1500; still = 3000; expect = @('reset') }
}

function Read-Victim([string]$Text) {
    $m = Get-Match $Text 'VICTIM seed=(\d+) kind=(\w+) frames=(\d+) bad=(\d+) lost=(\d) p50=([\d.]+) p99=([\d.]+) max=([\d.]+) reason=(0x[0-9a-f]+)'
    if (-not $m) { return }
    $d = { param($s) [double]::Parse($s, [Globalization.CultureInfo]::InvariantCulture) }
    [pscustomobject]@{ seed = [int]$m[1]; kind = $m[2]; frames = [int]$m[3]; bad = [int]$m[4]; lost = $m[5] -ne '0'; p50 = (& $d $m[6]); p99 = (& $d $m[7]); max = (& $d $m[8]); reason = $m[9] }
}

# What is wrong with the victims' reports, as a list. Not saying anything is wrong too.
function Get-VictimFaults($Texts, [int]$Count, [double]$Still) {
    $l = @($Texts)
    if ($l.Count -ne $Count) { "$($l.Count) of $Count victims reported" }
    foreach ($x in $l) {
        $v = Read-Victim "$x"
        if (-not $v) { "a victim ended without a report: $(@("$x" -split "`r?`n" | Where-Object { $_.Trim() } | Select-Object -Last 2) -join ' | ')"; continue }
        $who = "victim $($v.seed) ($($v.kind))"
        if ($v.lost) { "$who lost its device ($($v.reason))" }
        if ($v.bad) { "${who}: $($v.bad) of $($v.frames) pictures wrong" }
        if ($v.frames -lt 10 -and -not $v.lost) { "${who}: only $($v.frames) pictures$(if ("$x" -match 'the window is (covered by [^\r\n]*)') { ", $($Matches[1]): close it" })" }
        if ($v.max -gt $Still) { "$who stood still for $($v.max) ms" }
    }
}

# What is wrong with the attacker's own report: an attack that did not
# happen proves nothing.
function Get-AttackFaults([string]$Kind, [string]$Text, [int]$Rounds) {
    $m = Get-Match $Text 'ATTACKS rounds=(\d+) failed=(\d+) killed=(\d+)'
    if (-not $m) { return 'the attacker gave no report' }
    if ([int]$m[1] -ne $Rounds) { "$($m[1]) of $Rounds attacks" }
    if ([int]$m[2]) { "$($m[2]) attack(s) did not work: $(@($Text -split "`r?`n" | Where-Object { $_ -match 'code=[^0]|failed|0x8' } | Select-Object -First 1))" }
    if ([int]$m[3]) { "$($m[3]) attacker(s) did not end" }
    if ($Kind -eq 'endless') {
        $e = @([regex]::Matches($Text, 'ENDLESS ended=1 ms=(\d+)') | ForEach-Object { [int]$_.Groups[1].Value })
        if ($e.Count -ne $Rounds) { "$($e.Count) of $Rounds endless jobs were ended" }
        if (@($e | Where-Object { $_ -lt 500 }).Count) { 'an endless job ended at once: it was not one' }
    }
}

# Windows gives up on the driver (a blue screen) after 5 resets in 60 s.
function Get-TdrReason {
    $k = 'HKLM:\SYSTEM\CurrentControlSet\Control\GraphicsDrivers'
    foreach ($r in @(@('TdrLevel', 3, 3), @('TdrDelay', 1, 5), @('TdrLimitCount', 5, 1000), @('TdrLimitTime', 0, 60))) {
        $v = Read-RegValue $k $r[0]
        if ($null -ne $v -and ($v -lt $r[1] -or $v -gt $r[2])) { return "$($r[0]) is $v in this Windows: not safe" }
    }
    ''
}

function Read-ResetGen {
    $r = Invoke-Exe $script:Cfg.isotest '--state' 30
    $m = Get-Match "$($r.out)" 'STATE reset_gen=(\d+) up=1'
    if ($m) { [long]$m[1] } else { [long]-1 }
}

function Invoke-Siege([string]$Kind) {
    if ($script:Cfg.chip -ne 'RK3588') { return Skip "for the RK3588 only: the $($script:Cfg.chip)'s driver keeps no program's GPU errors apart" }
    if (-not $script:Cfg.siegetest) { return Skip 'siegetest.exe not found (artifact board-test)' }
    if (-not $script:Cfg.isotest) { return Skip 'isotest.exe not found (artifact board-test)' }
    $a = $script:Attacks[$Kind]; $rounds = $(if ($Kind -eq 'none') { 0 } else { [int]$script:Cfg.rounds })
    $t0 = Read-Trace $script:Dev
    if ($Kind -ne 'none' -and (Get-Num $t0 'CsfIsolate') -ne 1) { return Skip 'CsfIsolate is not in effect: every program would suffer, as expected' }
    if ($Kind -eq 'endless') { $w = Get-TdrReason; if ($w) { return Skip $w } }
    $n = $(if ($rounds) { 6 + $rounds * $a.gap } else { 15 })
    $g0 = Read-ResetGen
    Set-Mark "$rounds attack(s) of kind '$Kind' in $n s"
    $r = Invoke-Desk 'siege' @{ kind = $Kind; exe = $script:Cfg.siegetest; iso = $script:Cfg.isotest; rounds = $rounds; gap = $a.gap; limit = $a.limit; seconds = $n } ($n + 100)
    if ($r.error) { return Fail $r.error }
    # The driver writes its counters every 30 s.
    if ($rounds) { Set-Mark 'waiting for the counters'; Pause-Sec 35 }
    $t1 = Read-Trace $script:Dev; $g1 = Read-ResetGen
    $bad = @(); $w = Test-Pace $r 0.5 120 $a.deskstill
    if ($w) { $bad += "desktop: $w" }
    $bad += @(Get-VictimFaults $r.victims 4 $a.still)
    if ($g0 -lt 0 -or $g1 -lt 0) { $bad += 'the driver does not say how often everybody lost work' }
    elseif ($g0 -ne $g1) { $bad += "every program's GPU work was thrown away $($g1 - $g0) time(s)" }
    foreach ($c in $script:Everybodys) { if ((Get-Num $t0 $c) -ne (Get-Num $t1 $c)) { $bad += "$c $(Get-Num $t0 $c) -> $(Get-Num $t1 $c)" } }
    if ($rounds) {
        $bad += @(Get-AttackFaults $Kind "$($r.attack)" $rounds)
        if ($Kind -ne 'endless' -and (Get-Num $t0 'TdrCount') -ne (Get-Num $t1 'TdrCount')) { $bad += "$((Get-Num $t1 'TdrCount') - (Get-Num $t0 'TdrCount')) reset(s) by Windows" }
        if ($a.bite) {
            $moved = @($a.bite | Where-Object { (Get-Num $t1 $_) -gt (Get-Num $t0 $_) } | ForEach-Object { "$_ +$((Get-Num $t1 $_) - (Get-Num $t0 $_))" })
            if (-not $moved.Count) { $bad += "the driver counted no error ($($a.bite -join ', ')): nothing was tested" }
        }
        $bad += @(Get-VictimFaults $r.after 1 $a.still | ForEach-Object { "a program started afterwards: $_" })
    }
    $vs = @($r.victims | ForEach-Object { Read-Victim "$_" } | Where-Object { $_ })
    $m = Get-PaceMetrics $r
    if ($vs.Count) { $m['victim_p99'] = ($vs | Measure-Object p99 -Maximum).Maximum; $m['victim_max'] = ($vs | Measure-Object max -Maximum).Maximum }
    $e = @(@($r.victims) + @($r.attack) + @($r.after) | ForEach-Object { "$_" -split "`r?`n" } | Where-Object { $_.Trim() } | Select-Object -First 60)
    if ($moved) { $e += "counters: $($moved -join ', ')" }
    $what = "$(($vs | Measure-Object frames -Sum).Sum) pictures right, no device lost, victims at most $($m['victim_max']) ms; desktop $(Format-Pace $r)"
    if ($Kind -eq 'oom') { $o = @([regex]::Matches("$($r.attack)", 'most_mb=(\d+) stop=(\w+)') | ForEach-Object { "$($_.Groups[1].Value) MB, $($_.Groups[2].Value)" } | Select-Object -Unique); $what += "; memory taken: $($o -join '; ')" }
    $x = $(if ($bad.Count) { Fail "$($bad[0])$(if ($bad.Count -gt 1) { " and $($bad.Count - 1) more" })" $m ($bad + $e) } else { Pass $(if ($rounds) { "$rounds attacks: $what" } else { $what }) $m $e })
    $x.expect = $a.expect
    $x
}
function Step-iso-calm { Invoke-Siege 'none' }
function Step-iso-fault { Invoke-Siege 'fault' }
function Step-iso-badjob { Invoke-Siege 'badjob' }
function Step-iso-endless { Invoke-Siege 'endless' }
function Step-iso-oom { Invoke-Siege 'oom' }

function Read-Memory {
    $r = Invoke-Exe $script:Cfg.isotest '' 90
    $l = @("$($r.out)" -split "`r?`n" | Where-Object { $_.Trim() })
    [pscustomobject]@{ code = $r.code; out = "$($r.out)"; lines = $l; last = "$(@($l)[-1])".Trim() }
}

function Step-as-on {
    if ($script:Cfg.chip -ne 'RK3588') { return Skip 'G610ProcessAs is for the RK3588 only' }
    if (-not $script:Cfg.isotest) { return Skip 'isotest.exe not found (artifact board-test)' }
    $t = Read-Trace $script:Dev
    if ((Get-Num $t 'G610ProcessAs') -eq 1) { return Pass 'G610ProcessAs was on already' }
    if ((Get-Num $t 'G610Csg') -eq 2) { return Skip 'G610ProcessAs has no effect with G610Csg 2' }
    $w = Get-DarkReason
    if ($w) { return Skip $w }
    $o = Read-Memory      # as it is without the setting, for the record
    $r = Set-HeldSettings @{ G610ProcessAs = 1 } 'G610ProcessAs 1'
    if ($r) { return (Fail $r @{} $o.lines) }
    $t = Read-Trace $script:Dev
    if ((Get-Num $t 'G610ProcessAs') -ne 1 -or (Get-Num $t 'CsfProcessAsResult')) { return Fail "the driver did not take G610ProcessAs (result $($t['CsfProcessAsResult']))" @{} $o.lines }
    if (Get-Num $t 'CsfSpaceNoOwner') { return Fail "$($t['CsfSpaceNoOwner']) buffers of programs the driver does not know" @{} $o.lines }
    Pass "G610ProcessAs 1 in effect. Without it: $($o.last)" @{} $o.lines
}

function Get-SpaceReason {
    if (-not $script:Cfg.isotest) { return Skip 'isotest.exe not found (artifact board-test)' }
    if ((Get-Num (Read-Trace $script:Dev) 'G610ProcessAs') -eq 1 -and (Read-Setting 'G610ProcessAs' 0) -ne 0) { return }
    $o = $script:State.results['as-on']
    if ($o -and $o.status -eq 'SKIP') { return Skip 'G610ProcessAs is off (see as-on)' }
    Fail 'not run: G610ProcessAs is not in effect'
}

function Step-as-memory {
    $x = Get-SpaceReason; if ($x) { return $x }
    $r = Read-Memory
    if ($r.code -eq 0 -and $r.out -match 'OUT OF REACH' -and $r.out -match 'PASS: the programs are kept apart') {
        $x = Pass 'a program could neither read nor write another one''s GPU memory' @{} $r.lines
    } else { $x = Fail "isotest answered $($r.code): $($r.last)" @{} $r.lines }
    $x.expect = @('reset')      # the try is an MMU fault
    $x
}

function Step-as-many {
    $x = Get-SpaceReason; if ($x) { return $x }
    Set-Mark 'twelve programs for 30 s, two of them failing'
    $r = Invoke-Desk 'exec' @{ exe = $script:Cfg.isotest; arg = '--many 12 30 2'; seconds = 120 } 150
    $l = @("$($r.out)" -split "`r?`n" | Where-Object { $_.Trim() })
    if ($r.error) { return Fail $r.error }
    if ($r.timedout) { $x = Fail 'no end in 120 s' @{} $l }
    elseif ($r.code -ne 0) { $x = Fail "isotest answered $($r.code): $(@($l)[-1])" @{} $l }
    else { $x = Pass "ten good programs next to two failing ones: $((Get-Match "$($r.out)" '(\d+) right jobs')[1]) jobs, each right" @{} $l }
    Pause-Sec 35
    $x.expect = @('reset')
    $x
}
function Step-as-fault { $x = Get-SpaceReason; if ($x) { return $x }; Invoke-Siege 'fault' }
function Step-as-endless { $x = Get-SpaceReason; if ($x) { return $x }; Invoke-Siege 'endless' }

# ------------------------------------------------------------------ 10 bits

function Step-ten-on {
    if ($script:Cfg.chip -ne 'RK3588') { return Skip "10-bit video is for the RK3588 only (this is the $($script:Cfg.chip))" }
    $w = Get-DarkReason
    if ($w) { return Skip $w }
    $r = Set-HeldSettings @{ UmdVideo10Bit = 1; Hdmi10Bit = 1 } '10 bits'
    if ($r) { return Fail $r }
    $t = Read-Trace $script:Dev
    if (((Get-Num $t 'Deep_Setting') -band 15) -ne 1) { return Fail "the driver did not take Hdmi10Bit (Deep_Setting $($t['Deep_Setting']))" }
    Pass 'UmdVideo10Bit 1 and Hdmi10Bit 1 in effect'
}
function Get-TenReason {
    if ((Read-Setting 'UmdVideo10Bit' 0) -eq 1 -and ((Get-Num (Read-Trace $script:Dev) 'Deep_Setting') -band 15) -eq 1) { return }
    $o = $script:State.results['ten-on']
    if ($o -and $o.status -eq 'SKIP') { return Skip '10 bits are off (see ten-on)' }
    Fail 'not run: the 10-bit settings are not in effect'
}

function Step-ten-decode {
    $x = Get-TenReason; if ($x) { return $x }
    Step-decode '' $true
}

function Step-ten-colour {
    $x = Get-TenReason; if ($x) { return $x }
    if (-not $script:Cfg.siegetest) { return Skip 'siegetest.exe not found (artifact board-test)' }
    $r = Invoke-Desk 'execas' @{ exe = $script:Cfg.siegetest; name = 'd3dprobe.exe'; arg = 'ten'; seconds = 70 } 100
    if ($r.error) { return Fail $r.error }
    $l = @("$($r.out)" -split "`r?`n" | Where-Object { $_.Trim() }); $n = @($l | Where-Object { $_ -match '^TEN PASS' }).Count
    if ($r.timedout) { return Fail 'no end in 70 s' @{} $l }
    if ($r.code -eq 4) { return Fail 'the driver does not offer P010 although UmdVideo10Bit is 1' @{} $l }
    if ($r.code -ne 0 -or $n -ne 5) { return Fail "$(@($l | Where-Object { $_ -match 'FAIL|0x8' })[0]) ($n of 5 passed, exit $($r.code))" @{} $l }
    Pass 'all 1024 levels of Y, U and V arrive; RGB right at 10 bits and through the video processor' @{} $l
}

# From the driver's own record of the mode set, and the VOP2's registers
# read back where the driver does that (HDMI next to the panel, on VP0).
function Step-ten-cable {
    $x = Get-TenReason; if ($x) { return $x }
    [void](Wait-For { $null -ne (Read-Trace $script:Dev)['Mset_Bpc'] } 20)
    Pause-Sec 5
    $t = Read-Trace $script:Dev
    $e = @(foreach ($n in 'Edid_Deep', 'Deep_MaxKhz', 'Mset_Size', 'Mset_Clock', 'Mset_Status', 'Mset_Bpc', 'Mset_Tmds', 'Mset_BpcFellBack', 'R88Rb_Vp0Ctrl') { if ($null -ne $t[$n]) { '{0}=0x{1:x}' -f $n, (Get-Num $t $n) } })
    if ($null -eq $t['Edid_Deep']) { return Skip 'no HDMI monitor' }
    if (-not ((Get-Num $t 'Edid_Deep') -band 1)) { return Skip 'this monitor does not offer 10 bits' }
    if ($null -eq $t['Mset_Bpc']) { return Skip 'the driver has not set an HDMI mode' }
    if (Get-Num $t 'Mset_Status') { return Fail ('the HDMI mode set failed (0x{0:x8})' -f (Get-Num $t 'Mset_Status')) @{} $e }
    if (Get-Num $t 'Mset_BpcFellBack') { return Fail ('the 10-bit mode set failed (0x{0:x8}); 8 bits now' -f (Get-Num $t 'Mset_BpcFellBack')) @{} $e }
    $kHz = (Get-Num $t 'Mset_Clock') * 1.25; $max = [math]::Min(600000, (Get-Num $t 'Deep_MaxKhz'))
    if ((Get-Num $t 'Mset_Bpc') -ne 10) {
        if ($kHz -gt $max) { return Skip "this mode does not fit at 10 bits ($([int]($kHz / 1000)) MHz, at most $([int]($max / 1000)))" }
        return Fail "$(Get-Num $t 'Mset_Bpc') bits although the monitor and the rate allow 10" @{} $e
    }
    if ([math]::Abs((Get-Num $t 'Mset_Tmds') - $kHz) -gt 10) { return Fail "10 bits need $kHz kHz on the cable, set are $(Get-Num $t 'Mset_Tmds')" @{} $e }
    $seen = 'no register of this port is read back'
    if ($null -ne $t['R88Rb_Vp0Ctrl']) {
        $c = Get-Num $t 'R88Rb_Vp0Ctrl'
        if (($c -band 0x30000) -or ($c -band 15) -ne 15) { return Fail ('the VOP2 still cuts to 8 bits (VP0 DSP_CTRL 0x{0:x8})' -f $c) @{} $e }
        $seen = 'VP0 DSP_CTRL read back: no cut to 8 bits'
    }
    Pass "HDMI set to 10 bits, $([int]((Get-Num $t 'Mset_Tmds') / 1000)) MHz; $seen" @{} $e
}

# Does the window read 10-bit pixels? On the RK3588 the driver has no way to
# make it (docs/HDR10.md): the register says so, and that is a SKIP.
function Step-ten-plane {
    $x = Get-TenReason; if ($x) { return $x }
    $t = Read-Trace $script:Dev
    if ($null -eq $t['R88Rb_WRegion0']) { return Skip 'the window''s format cannot be read back here (only HDMI next to the panel); by its code the driver shows 8-bit pictures on the RK3588' }
    $v = Get-Num $t 'R88Rb_WRegion0'; $f = ($v -shr 1) -band 31; $e = @('R88Rb_WRegion0=0x{0:x8}, format {1}' -f $v, $f)
    if (-not ($v -band 1)) { return Fail 'the window is off' @{} $e }
    if ($f -eq 3) { return Pass 'the window reads 10-bit pixels (XRGB2101010)' @{} $e }
    if ($f -eq 0) { $r = Skip 'NOT 10 bits: the window reads 8-bit pixels (register). The RK3588''s driver has no 10-bit scan-out'; $r.evidence = $e; return $r }
    Fail "the window has the unknown format $f" @{} $e
}

function Step-ten-desktop { $x = Get-TenReason; if ($x) { return $x }; Invoke-Siege 'none' }

# ------------------------------------------------------------------ in the desktop session

function Start-Quiet([string]$Exe, [string]$Arg, [string]$Tag) {
    $o = Join-Path $Run "desk\$Id-$Tag"
    $p = Start-Process -FilePath $Exe -ArgumentList $Arg -PassThru -NoNewWindow -RedirectStandardOutput "$o.out" -RedirectStandardError "$o.err"
    [void]$p.Handle
    [pscustomobject]@{ p = $p; out = "$o.out"; exe = $Exe }
}
function Wait-Quiet($q, [int]$Sec) {
    if (-not $q.p.WaitForExit($Sec * 1000)) { Stop-Tree $q.p.Id; [void]$q.p.WaitForExit(5000); return "did not end in time`n$([IO.File]::ReadAllText($q.out))" }
    [IO.File]::ReadAllText($q.out)
}

# Three programs that check their memory, one that checks the screen, the
# desktop's pace, and an attacker (warp: on the runner, without a Mali).
function Desk-siege($p) {
    $w = $(if ($p.warp) { ' warp' } else { '' }); $n = [int]$p.seconds; $q = @(); $a = $null
    try {
        foreach ($i in 1, 2, 3) { $q += Start-Quiet $p.exe "victim $($n + 2) $i$w" "v$i" }
        $q += Start-Quiet $p.exe "victim $($n + 2) 4 window$w" 'v4'
        Start-Sleep 2
        if ($p.kind -ne 'none') {
            $c = @{ fault = "`"$($p.iso)`" --attack fault 6"; badjob = "`"$($p.iso)`" --attack badjob 6"; endless = "`"$($p.exe)`" endless$w"; oom = "`"$($p.exe)`" oom 12$w" }[$p.kind]
            if ($p.instead) { $c = $p.instead }
            $a = Start-Quiet $p.exe "attack $($p.rounds) $($p.gap) $($p.limit) $c" 'a'
        }
        $r = Measure-Pace 1 $n
        $r['victims'] = @(foreach ($x in $q) { Wait-Quiet $x 45 })
        if ($a) {
            $r['attack'] = Wait-Quiet $a 40
            $b = Start-Quiet $p.exe "victim 4 9$w" 'b'; $q += $b
            $r['after'] = @(Wait-Quiet $b 45)
        }
        $r
    } finally { foreach ($x in @($q) + @($a)) { if ($x -and -not $x.p.HasExited) { Stop-Tree $x.p.Id } } }
}

# A program under another name: the Direct3D driver goes by it.
function Desk-execas($p) {
    $d = Join-Path $Run "desk\$Id"
    [void](New-Item -ItemType Directory -Force $d)
    Copy-Item -LiteralPath $p.exe (Join-Path $d $p.name)
    Desk-exec @{ exe = (Join-Path $d $p.name); arg = $p.arg; seconds = $p.seconds }
}
