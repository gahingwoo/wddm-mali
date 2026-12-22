# build.ps1 - build every kernel driver of this repository for the static
# analysis workflow (static-analysis.yml).
#
#   build.ps1 [-Analyze]
#
# Every drivers\**\*.vcxproj is built, so a new driver is checked without a
# line here: the ones of build\RockchipDrivers.sln with the solution, the
# others on their own, and .github\analysis\selftest first. -Analyze adds
# MSVC /analyze with the driver rules (analysis.props); without it the build
# is the plain one CodeQL traces.
#
# SPDX-License-Identifier: GPL-2.0-only
param([switch]$Analyze, [string]$Wdk = '10.0.26100.0')
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
Set-Location $repo

$common = @('/p:Configuration=Release', '/p:Platform=ARM64', '/p:SignMode=Off', '/p:EnableInf2cat=false',
            '/m', '/nologo', '/v:minimal')
if ($Analyze) {
    $rules = 'C:\Program Files (x86)\Windows Kits\10\CodeAnalysis\DriverRecommendedRules.ruleset'
    if (-not (Test-Path $rules)) {
        $rules = Get-ChildItem 'C:\Program Files (x86)\Windows Kits\10' -Recurse -Filter DriverRecommendedRules.ruleset -ErrorAction SilentlyContinue |
                 Select-Object -First 1 -ExpandProperty FullName
    }
    if (-not $rules) { throw 'no DriverRecommendedRules.ruleset in the WDK' }
    Write-Host "rules: $rules"
    # The WDK's set does not have the compiler's lock rules (a lock not
    # released on one path, released without being held): add them.
    $locks = 26110, 26111, 26112, 26115, 26116, 26117, 26130, 26135, 26140, 26160, 26165, 26166, 26167 |
             ForEach-Object { "    <Rule Id=`"C$_`" Action=`"Warning`" />" }
    $own = Join-Path $PSScriptRoot 'driver.ruleset'
    @('<?xml version="1.0" encoding="utf-8"?>', '<RuleSet Name="Drivers" ToolsVersion="17.0">',
      "  <Include Path=`"$rules`" Action=`"Default`" />",
      '  <Rules AnalyzerId="Microsoft.Analyzers.NativeCodeAnalysis" RuleNamespace="Microsoft.Rules.Native">',
      $locks, '  </Rules>', '</RuleSet>') | ForEach-Object { $_ } | Set-Content $own
    $rules = $own
    $common += "/p:ForceImportBeforeCppTargets=$PSScriptRoot\analysis.props", "/p:DriverRuleSet=$rules", '/p:RunCodeAnalysis=true'
}

$failed = @()
function Build([string]$what, [string[]]$more) {
    $t = Get-Date
    Write-Host "::group::$what"
    msbuild $what @common @more | Out-Host
    $rc = $LASTEXITCODE
    Write-Host '::endgroup::'
    Write-Host ('{0,5:n0} s  {1}  {2}' -f ((Get-Date) - $t).TotalSeconds, $(if ($rc) { 'FAILED' } else { 'ok' }), $what)
    if ($rc) { $script:failed += $what }
}

Build (Join-Path $PSScriptRoot 'selftest\selftest.vcxproj') "/p:WindowsTargetPlatformVersion=$Wdk"
if ($Analyze) {
    # the flags /analyze really ran with
    Get-ChildItem (Join-Path $PSScriptRoot 'selftest') -Recurse -Filter 'CL.command.1.tlog' | Get-Content | Out-Host
}
$inSln = ''
if (Test-Path build\RockchipDrivers.sln) {
    $inSln = Get-Content -Raw build\RockchipDrivers.sln
    Build 'build\RockchipDrivers.sln' @()
}
$all = @(Get-ChildItem drivers -Recurse -Filter *.vcxproj)
$refs = @($all | Get-Content | Select-String 'ProjectReference Include="([^"]+)"' |
          ForEach-Object { Split-Path $_.Matches[0].Groups[1].Value -Leaf })
foreach ($p in $all) {
    $rel = $p.FullName.Substring($repo.Length + 1)
    if ($inSln.Contains("..\$rel") -or $refs -contains $p.Name) { continue }
    Build $rel "/p:WindowsTargetPlatformVersion=$Wdk"
}
if ($failed) { throw "msbuild failed for: $($failed -join ', ')" }
$global:LASTEXITCODE = 0
