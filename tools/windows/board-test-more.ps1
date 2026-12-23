# board-test-more.ps1 - three more modes of board-test.ps1, for what used to
# need somebody at the screen (docs/dev/BOARD-TEST.md):
#
#   board-test.ps1 -Mode isolation -AllowBlackScreen    RK3588; the as- steps on the others
#   board-test.ps1 -Mode tenbit -AllowBlackScreen       RK3588, RK3576 on HDMI
#   board-test.ps1 -Mode d3d11 -AllowBlackScreen        UmdD3D11Fixes
#
# isolation: programs that draw known pictures and check every pixel, and
# the desktop's pace, while another program makes the GPU fail. The second
# half does it with G610ProcessAs 1, where no program may reach another's
# memory. tenbit: UmdVideo10Bit and Hdmi10Bit on, then decode, colours, the
# cable and the VOP2's window. Settings that need a restart of the adapter
# are held over several steps; the step "back" undoes them. d3d11: Edge plays
# four codecs and draws WebGL with UmdD3D11Fixes 0 and again with 111, the two
# compared; the Direct3D 11 test programs as ARM64, x64 and x86 processes; the
# quick test and a GPU hang, all with 111.
#
# board-test.ps1 loads this file; it does nothing by itself. Programs:
# siegetest.exe and isotest.exe, next to it.
#
# Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
# SPDX-License-Identifier: GPL-2.0-only

# each: seconds more for every round (-Rounds). The first of d3d11 go before
# the quick test's own, which then run with the setting.
$script:Lead = 'adapter', 'desktop'
$script:Steps = @($script:Steps | Where-Object { $_.name -in $script:Lead }) + @(
    @{ name = 'd11-off'; mode = 'd3d11'; limit = 120; desk = $true }
    @{ name = 'd11-off-video'; mode = 'd3d11'; limit = 420; desk = $true }
    @{ name = 'd11-off-webgl'; mode = 'd3d11'; limit = 300; desk = $true }
    @{ name = 'd11-on'; mode = 'd3d11'; limit = 120; desk = $true }
    @{ name = 'd11-on-video'; mode = 'd3d11'; limit = 420; desk = $true }
    @{ name = 'd11-on-webgl'; mode = 'd3d11'; limit = 300; desk = $true }
    @{ name = 'd11-arm64'; mode = 'd3d11'; limit = 1300; desk = $true }
    @{ name = 'd11-x64'; mode = 'd3d11'; limit = 2500; desk = $true }
    @{ name = 'd11-x86'; mode = 'd3d11'; limit = 2500; desk = $true }
) + @($script:Steps | Where-Object { -not $_.final -and $_.name -notin $script:Lead }) + @(
    @{ name = 'd11-hang'; mode = 'd3d11'; limit = 700; desk = $true }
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
    @{ name = 'back'; mode = @('isolation', 'tenbit', 'd3d11'); limit = 400; final = $true }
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

# The setting that gives each program an address space of its own.
function Get-AsName { if ($script:Cfg.chip -eq 'RK3588') { 'G610ProcessAs' } else { 'G52ProcessAs' } }

function Step-back {
    $left = Restore-All -Held
    if ($left.Count) { return Fail "not put back: $($left -join '; ')" }
    if (-not (Get-RunState $script:RunDir).live) { return Pass 'the driver was not started with other settings' }
    $r = Restart-Adapter 'the settings as before'
    if ($r) { return Fail "the settings are as before, but $r" }
    $t = Read-Trace $script:Dev; $bad = @()
    if ($script:Cfg.mode -eq 'isolation') {
        $as = Get-AsName
        $want = [int]((Read-Setting $as 0) -ne 0)
        if ((Get-Num $t $as) -ne $want) { $bad += "$as in effect $(Get-Num $t $as), set $want" }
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
    $as = Get-AsName
    if (-not $script:Cfg.isotest) { return Skip 'isotest.exe not found (artifact board-test)' }
    $t = Read-Trace $script:Dev
    if ((Get-Num $t $as) -eq 1) { return Pass "$as was on already" }
    if ((Get-Num $t 'G610Csg') -eq 2) { return Skip 'G610ProcessAs has no effect with G610Csg 2' }
    $w = Get-DarkReason
    if ($w) { return Skip $w }
    $o = Read-Memory      # as it is without the setting, for the record
    $r = Set-HeldSettings @{ $as = 1 } "$as 1"
    if ($r) { return (Fail $r @{} $o.lines) }
    $t = Read-Trace $script:Dev
    if ((Get-Num $t $as) -ne 1 -or (Get-Num $t 'CsfProcessAsResult')) { return Fail "the driver did not take $as (result $($t['CsfProcessAsResult']))" @{} $o.lines }
    $lost = (Get-Num $t 'CsfSpaceNoOwner') + (Get-Num $t 'JmSpaceNoOwner')
    if ($lost) { return Fail "$lost buffers of programs the driver does not know" @{} $o.lines }
    Pass "$as 1 in effect. Without it: $($o.last)" @{} $o.lines
}

function Get-SpaceReason {
    if (-not $script:Cfg.isotest) { return Skip 'isotest.exe not found (artifact board-test)' }
    if ((Get-Num (Read-Trace $script:Dev) (Get-AsName)) -eq 1 -and (Read-Setting (Get-AsName) 0) -ne 0) { return }
    $o = $script:State.results['as-on']
    if ($o -and $o.status -eq 'SKIP') { return Skip "$(Get-AsName) is off (see as-on)" }
    Fail "not run: $(Get-AsName) is not in effect"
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
    if ($script:Cfg.chip -notin 'RK3588', 'RK3576') { return Skip "no 10-bit video on the $($script:Cfg.chip)" }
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
    if ($script:Cfg.chip -eq 'RK3576') {
        # Per_Ten: bit 0 now, above it the flips of 10-bit primaries. The desktop's own are 8 bits.
        $v = Get-Num $t 'Per_Ten'; $e = @("Per_Ten=$v")
        if ($v -shr 1) { return Pass "the window has read 10-bit pixels ($($v -shr 1) pictures)" @{} $e }
        return Skip 'no full-screen program with 10-bit pictures has run'
    }
    if ($null -eq $t['R88Rb_WRegion0']) { return Skip 'the window''s format cannot be read back here (only HDMI next to the panel); by its code the driver shows 8-bit pictures on the RK3588' }
    $v = Get-Num $t 'R88Rb_WRegion0'; $f = ($v -shr 1) -band 31; $e = @('R88Rb_WRegion0=0x{0:x8}, format {1}' -f $v, $f)
    if (-not ($v -band 1)) { return Fail 'the window is off' @{} $e }
    if ($f -eq 3) { return Pass 'the window reads 10-bit pixels (XRGB2101010)' @{} $e }
    if ($f -eq 0) { $r = Skip 'NOT 10 bits: the window reads 8-bit pixels (register). The RK3588''s driver has no 10-bit scan-out'; $r.evidence = $e; return $r }
    Fail "the window has the unknown format $f" @{} $e
}

function Step-ten-desktop { $x = Get-TenReason; if ($x) { return $x }; Invoke-Siege 'none' }

# ------------------------------------------------------------------ Direct3D 11's corrections

# Read by the driver whenever a program starts: no restart of the adapter.
function Set-Corrections([int]$Mask) {
    $k = Get-DeviceKey $script:Dev
    Set-TestSetting $k 'UmdD3D11Fixes' $Mask -Hold
    Set-TestSetting $k 'UmdCompute' ([int]($Mask -ne 0)) -Hold
    $exe = Get-D3dTool 'arm64' 'd3d11gaps.exe'
    if (-not $exe) { return Pass "UmdD3D11Fixes $Mask is set; that programs get it is not checked (no d3d11gaps.exe)" }
    $r = Invoke-Desk 'exec' @{ exe = $exe; arg = '"hw" "only=event query"'; seconds = 60 } 90
    if ($r.error) { return Fail $r.error }
    $l = @("$($r.out)" -split "`r?`n" | Where-Object { $_.Trim() }); $want = $(if ($Mask) { 'feature level 11_0' } else { 'feature level 10_1' })
    if ("$($r.out)" -notmatch $want) { return Fail "UmdD3D11Fixes $Mask is not in effect: d3d11gaps.exe answered $($r.code), not '$want'" @{} $l }
    Pass "UmdD3D11Fixes $Mask in effect ($want in the test program)" @{} $l
}
function Get-D3dTool([string]$Arch, [string]$Name) {
    if (-not $script:Cfg.d3d11) { return '' }
    $f = Join-Path (Join-Path $script:Cfg.d3d11 $Arch) $Name
    if (Test-Path -LiteralPath $f) { $f } else { '' }
}
function Test-CorrectionsOn { (Read-Setting 'UmdD3D11Fixes' 0) -eq 111 }
function Step-d11-off { Set-Corrections 0 }
function Step-d11-on { Set-Corrections 111 }

# What Edge said of one clip, as numbers to compare. played: '' or why not.
function Get-VideoMetrics($c) {
    $n = "$($c.name)" -replace '^web-|\.\w+$'
    $m = [ordered]@{}
    $m["${n}_played"] = [int]("$($c.play)" -eq 'playing' -and -not $c.err -and [int]$c.frames -gt 0)
    foreach ($k in 'frames', 'dropped', 'p99', 'over100') { $m["${n}_$k"] = [double]$c.$k }
    $m["${n}_decoder"] = "$($c.decoder)"
    $m
}
function Format-Clip($c) { "$($c.name): $($c.play)$(if ($c.err) { ", error $($c.err)" }), $(if ($c.decoder) { $c.decoder } else { 'no decoder named' })$(if ($c.platform) { ' (hardware)' }), $($c.frames) frames, $($c.dropped) dropped; desktop $($c.fps) fps, p99 $($c.p99) ms, $($c.over100) over 100 ms" }

# $Before: the metrics of the same with 0. Without them only what is broken
# by itself counts.
function Get-VideoFaults($Clips, $Before) {
    $sec = 10
    foreach ($c in @($Clips)) {
        $m = Get-VideoMetrics $c; $n = "$($c.name)" -replace '^web-|\.\w+$'
        $b = @{}; if ($Before) { foreach ($k in $m.Keys) { $b[$k] = $Before.$k } }
        if (-not $m["${n}_played"]) {
            # An Edge without that codec says so both times.
            if (-not $Before) { if ("$($c.play)" -match 'NotSupported') { continue }; "${n} does not play: $($c.play) $($c.err)" }
            elseif ($b["${n}_played"]) { "${n} plays with 0 and not with 111: $($c.play) $($c.err)" }
            continue
        }
        if (-not $Before) { continue }
        if (-not $b["${n}_played"]) { continue }
        if ($m["${n}_decoder"] -ne "$($b["${n}_decoder"])") { "${n}: decoder $($m["${n}_decoder"]), with 0 $($b["${n}_decoder"])" }
        if ($m["${n}_frames"] -lt 0.8 * $b["${n}_frames"]) { "${n}: $($m["${n}_frames"]) frames, with 0 $($b["${n}_frames"])" }
        if ($m["${n}_dropped"] -gt $b["${n}_dropped"] + 1.5 * $sec) { "${n}: $($m["${n}_dropped"]) frames dropped, with 0 $($b["${n}_dropped"])" }
        if ($m["${n}_p99"] -gt 1.5 * $b["${n}_p99"] + 15) { "${n}: 1 % of the desktop's frames over $($m["${n}_p99"]) ms, with 0 $($b["${n}_p99"])" }
        if ($m["${n}_over100"] -gt $b["${n}_over100"] + 3) { "${n}: the desktop stood still $($m["${n}_over100"]) times for 100 ms, with 0 $($b["${n}_over100"])" }
    }
}
function Step-Video([string]$Before) {
    if (-not $script:Cfg.edge) { return Skip 'Microsoft Edge is not installed' }
    $d = $(if ($script:Cfg.clips) { Join-Path $script:Cfg.clips 'web' })
    $l = @(if ($d -and (Test-Path -LiteralPath $d)) { Get-ChildItem -LiteralPath $d -File -Filter 'web-*' | Sort-Object Name | ForEach-Object { $_.FullName } })
    if (-not $l.Count) { return Skip 'no clips\web (artifact board-test)' }
    $old = $null
    if ($Before) {
        $o = $script:State.results[$Before]
        if (-not $o -or $o.status -eq 'SKIP' -or -not $o.metrics) { return Skip "nothing to compare with (see $Before)" }
        if (-not (Test-CorrectionsOn)) { return Fail 'not run: UmdD3D11Fixes is not 111' }
        $old = $o.metrics
    }
    $r = Invoke-Desk 'edgevideo' @{ exe = $script:Cfg.edge; flags = $script:Cfg.edgeflags; clips = $l; seconds = 10 } 300
    if ($r.error) { return Fail $r.error }
    $c = @($r.clips); $m = [ordered]@{}
    foreach ($x in $c) { $y = Get-VideoMetrics $x; foreach ($k in $y.Keys) { $m[$k] = $y[$k] } }
    $e = @($c | ForEach-Object { Format-Clip $_; @($_.log) | ForEach-Object { "  $_" } })
    if ($c.Count -ne $l.Count) { return Fail "$($c.Count) of $($l.Count) clips answered" $m $e }
    $good = @($c | Where-Object { $m["$("$($_.name)" -replace '^web-|\.\w+$')_played"] })
    if (-not $good.Count) { return Fail 'Edge played none of them' $m $e }
    $bad = @(Get-VideoFaults $c $old)
    if ($bad.Count) { return Fail "$($bad[0])$(if ($bad.Count -gt 1) { " and $($bad.Count - 1) more" })" $m ($bad + $e) }
    $not = @($c | Where-Object { $good -notcontains $_ } | ForEach-Object { $_.name })
    Pass "$(@($good | ForEach-Object { "$("$($_.name)" -replace '^web-|\.\w+$') $(if ($_.platform) { 'in hardware' } else { 'in software' }), $($_.dropped) of $($_.frames) dropped" }) -join '; ')$(if ($not.Count) { "; Edge does not play $($not -join ', ')" })" $m $e
}
function Step-d11-off-video { Step-Video '' }
function Step-d11-on-video { Step-Video 'd11-off-video' }
function Step-d11-off-webgl { Step-webgl }
function Step-d11-on-webgl {
    $x = Step-webgl; $o = $script:State.results['d11-off-webgl']
    if ($x.status -ne 'PASS' -or -not $o -or $o.status -ne 'PASS') { return $x }
    $a = $x.metrics; $b = $o.metrics; $bad = @()
    if ($a.fps -lt 0.8 * $b.fps) { $bad += "$($a.fps) fps, with 0 $($b.fps)" }
    if ($a.edge_ms -gt 1.5 * $b.edge_ms + 2000) { $bad += "Edge drew after $($a.edge_ms) ms, with 0 after $($b.edge_ms)" }
    if ($bad.Count) { return Fail ($bad -join '; ') $a $x.evidence }
    Pass "$($x.detail) (with 0: $($b.fps)); Edge drew after $($a.edge_ms) ms ($($b.edge_ms))" $a $x.evidence
}

# The test programs of one kind of process. The coverage case is a known
# difference of the G610 (docs/dev/D3D11-FL11.md).
function Step-Programs([string]$Arch, [int]$Slow) {
    if (-not (Test-CorrectionsOn)) { return Fail 'not run: UmdD3D11Fixes is not 111' }
    $e = @(); $d = @(); $m = [ordered]@{}
    foreach ($t in @(@('cstest.exe', '"hw" "all"', 300), @('d3d11gaps.exe', '"hw" "known=sample rate, the coverage read, 4x"', 600))) {
        $exe = Get-D3dTool $Arch $t[0]
        if (-not $exe) { return Skip "no $Arch\$($t[0]) (artifact d3d11-tests, to C:\mali\d3d11)" }
        Set-Mark "$Arch $($t[0])"
        $s = $t[2] * $Slow
        $r = Invoke-Desk 'exec' @{ exe = $exe; arg = $t[1]; seconds = $s } ($s + 30)
        if ($r.error) { return Fail "$($t[0]): $($r.error)" $m $e }
        $l = @("$($r.out)" -split "`r?`n" | Where-Object { $_.Trim() })
        $e += @($l | Where-Object { $_ -match '^(FAIL|KNOWN|REFUSED|SKIP|done|adapter|feature)' } | ForEach-Object { "$($t[0]): $_" })
        if ($r.timedout) { return Fail "$($t[0]) did not end in $s s, last: $(@($l)[-1])" $m $e }
        if (-not ($l -match '^done, 0 failed')) { return Fail "$($t[0]): $(@(@($l -match '^FAIL') + "it answered $($r.code)")[0])" $m $e }
        $d += "$($t[0]) $(@($l -match '^PASS').Count) right, $(@($l -match '^SKIP').Count) skipped in $([int]($r.ms / 1000)) s"
    }
    Pass ($d -join '; ') $m $e
}
function Step-d11-arm64 { Step-Programs 'arm64' 1 }
function Step-d11-x64 { Step-Programs 'x64' 2 }
function Step-d11-x86 { Step-Programs 'x86' 2 }

# A job that never ends, and whether compute shaders are right afterwards.
function Step-d11-hang {
    if (-not (Test-CorrectionsOn)) { return Fail 'not run: UmdD3D11Fixes is not 111' }
    $x = Step-hang
    $exe = Get-D3dTool 'arm64' 'cstest.exe'
    if ($x.status -ne 'PASS' -or -not $exe) { return $x }
    Set-Mark 'cstest.exe after the hang'
    $r = Invoke-Desk 'exec' @{ exe = $exe; arg = '"hw" "all"'; seconds = 300 } 330
    if ($r.error -or $r.timedout -or "$($r.out)" -notmatch '(?m)^done, 0 failed') {
        $x.status = 'FAIL'; $x.detail += "; but cstest.exe afterwards: $(if ($r.error) { $r.error } elseif ($r.timedout) { 'no end' } else { "answered $($r.code)" })"
        $x.evidence += @("$($r.out)" -split "`r?`n" | Where-Object { $_ -match '^(FAIL|done)' })
    } else { $x.detail += '; compute shaders are right afterwards' }
    $x
}

# ------------------------------------------------------------------ in the desktop session

# Edge's DevTools: one page, one socket. Events come between the answers.
function Open-Cdp([string]$Url) {
    $script:Cdp = @{ ws = (New-Object Net.WebSockets.ClientWebSocket); buf = (New-Object byte[] 262144); mem = (New-Object IO.MemoryStream); task = $null; id = 0; answers = @{}; events = @() }
    if (-not $script:Cdp.ws.ConnectAsync([Uri]$Url, [Threading.CancellationToken]::None).Wait(15000)) { throw 'no connection to Edge' }
}
function Send-Cdp([string]$Method, $Params = @{}) {
    $script:Cdp.id++
    $b = [Text.Encoding]::UTF8.GetBytes((ConvertTo-Json @{ id = $script:Cdp.id; method = $Method; params = $Params } -Depth 6 -Compress))
    if (-not $script:Cdp.ws.SendAsync((New-Object 'ArraySegment[byte]' (, $b)), 'Text', $true, [Threading.CancellationToken]::None).Wait(10000)) { throw 'Edge does not take a command' }
    $script:Cdp.id
}
# Reads for $Sec seconds, or until the answer $Until is there.
function Read-Cdp([double]$Sec, [int]$Until = 0) {
    $c = $script:Cdp; $w = [Diagnostics.Stopwatch]::StartNew()
    while (-not ($Until -and $c.answers.ContainsKey($Until))) {
        $left = [int]($Sec * 1000 - $w.Elapsed.TotalMilliseconds)
        if ($left -le 0) { return }
        # One receive at a time: one that did not end yet is waited for again.
        if (-not $c.task) { $c.task = $c.ws.ReceiveAsync((New-Object 'ArraySegment[byte]' (, $c.buf)), [Threading.CancellationToken]::None) }
        if (-not $c.task.Wait($left)) { return }
        $r = $c.task.Result; $c.task = $null
        if ("$($r.MessageType)" -eq 'Close') { throw 'Edge closed the connection' }
        $c.mem.Write($c.buf, 0, $r.Count)
        if (-not $r.EndOfMessage) { continue }
        $t = [Text.Encoding]::UTF8.GetString($c.mem.ToArray()); $c.mem.SetLength(0)
        try { $j = ConvertFrom-Json $t } catch { continue }
        if ($j.id) { $c.answers[[int]$j.id] = $j } elseif ($j.method) { $c.events += $j }
    }
}
function Invoke-Js([string]$Code, [double]$Sec = 20) {
    $id = Send-Cdp 'Runtime.evaluate' @{ expression = $Code; awaitPromise = $true; returnByValue = $true; userGesture = $true }
    Read-Cdp $Sec $id
    $a = $script:Cdp.answers[$id]
    if (-not $a) { throw "the page gave no answer in $Sec s" }
    if ($a.error) { throw "Edge: $($a.error.message)" }
    if ($a.result.exceptionDetails) { throw "the page: $($a.result.exceptionDetails.exception.description)" }
    $a.result.result.value
}

$script:VideoPage = @'
<!DOCTYPE html><meta charset=utf-8><title>video</title><body style="margin:0;background:#000"><script>
var v=null;
async function play(u){if(v){v.pause();v.removeAttribute('src');v.load();v.remove()}
 v=document.createElement('video');v.muted=true;v.loop=true;v.style.width='100%';document.body.appendChild(v);v.src=u;
 try{await v.play()}catch(e){return e.name+': '+e.message}return 'playing'}
function say(){var q=v.getVideoPlaybackQuality();return JSON.stringify({t:v.currentTime,frames:q.totalVideoFrames,dropped:q.droppedVideoFrames,err:v.error?v.error.code+' '+v.error.message:'',w:v.videoWidth,h:v.videoHeight})}
</script>
'@

# Plays each clip in Edge and reads the numbers Edge keeps of it, while the
# desktop's frames are timed.
function Desk-edgevideo($p) {
    $prof = Join-Path $Run "desk\edge-board-test-$Id"; $html = Join-Path $Run "desk\video-$Id.html"
    [IO.File]::WriteAllText($html, $script:VideoPage)
    $a = "--remote-debugging-port=0 --remote-allow-origins=* `"--user-data-dir=$prof`" --no-first-run --no-default-browser-check --autoplay-policy=no-user-gesture-required --new-window $($p.flags) `"$(([Uri]$html).AbsoluteUri)`""
    $g = Start-Process $p.exe -ArgumentList $a -PassThru
    try {
        $port = Join-Path $prof 'DevToolsActivePort'
        if (-not (Wait-For { Test-Path -LiteralPath $port } 40)) { throw 'Edge did not start' }
        $script:Tab = $null
        $find = { try { $script:Tab = @(Invoke-RestMethod "http://127.0.0.1:$(@(Get-Content -LiteralPath $port)[0])/json" -TimeoutSec 5 | ForEach-Object { $_ } | Where-Object { $_.type -eq 'page' -and $_.url -like '*video-*.html' })[0] } catch { }; [bool]$script:Tab }
        if (-not (Wait-For $find 40 1)) { throw 'Edge did not open the page' }
        Open-Cdp $script:Tab.webSocketDebuggerUrl
        foreach ($m in 'Runtime.enable', 'Media.enable') { [void](Send-Cdp $m) }
        Read-Cdp 2
        $all = @(foreach ($f in @($p.clips)) {
            $script:Cdp.events = @()
            $o = [ordered]@{ name = (Split-Path $f -Leaf); play = ''; decoder = ''; platform = $false; frames = 0; dropped = 0; err = ''; fps = 0; p99 = 0; over100 = 0; log = @() }
            try {
                $o.play = "$(Invoke-Js "play($(ConvertTo-Json ([Uri]$f).AbsoluteUri))" 25)"
                if ($o.play -eq 'playing') {
                    if ($p.nopace) { Start-Sleep ([int]$p.seconds) }
                    else { $q = Measure-Pace 1 ([int]$p.seconds); foreach ($k in 'fps', 'p99', 'over100') { $o[$k] = $q[$k] } }
                }
                $s = ConvertFrom-Json (Invoke-Js 'say()')
                $o.frames = [int]$s.frames; $o.dropped = [int]$s.dropped; $o.err = "$($s.err)"
                if ($o.play -eq 'playing' -and -not $o.frames) { $o.err = "no frame was shown (at $($s.t) s)" }
            } catch { $o.err = "$($_.Exception.Message)" }
            Read-Cdp 1
            foreach ($e in $script:Cdp.events) {
                switch ($e.method) {
                    'Media.playerPropertiesChanged' { foreach ($x in @($e.params.properties)) { if ($x.name -eq 'kVideoDecoderName') { $o.decoder = "$($x.value)" } elseif ($x.name -eq 'kIsPlatformVideoDecoder') { $o.platform = "$($x.value)" -eq 'true' } } }
                    'Media.playerErrorsRaised' { foreach ($x in @($e.params.errors)) { $o.log += "$($x.errorType) $($x.code)" } }
                    'Media.playerMessagesLogged' { foreach ($x in @($e.params.messages)) { if ($x.level -in 'error', 'warning') { $o.log += "$($x.level): $($x.message)" } } }
                }
            }
            $o.log = @($o.log | Select-Object -First 8)
            [pscustomobject]$o
        })
        @{ clips = $all }
    } finally {
        if ($script:Cdp) { $script:Cdp.ws.Dispose() }
        Get-CimInstance Win32_Process -Filter "Name='msedge.exe'" -ErrorAction SilentlyContinue | Where-Object { $_.CommandLine -like "*edge-board-test-$Id*" } |
            ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
    }
}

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
