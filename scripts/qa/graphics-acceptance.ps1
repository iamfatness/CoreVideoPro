<#
.SYNOPSIS
  Headless graphics acceptance (W6): the operator's plain path for every graphic kind against the probe's own core.

.DESCRIPTION
  Runs the Release WinUI shell as `--verify-graphics-acceptance <native.exe> <report.json>`. The probe starts its own
  corevideo-native.exe with the synthetic Zoom engine beside it (it refuses without one: it never joins real Zoom), builds a
  Studio view model over isolated preferences (VerificationIsolation points every store at the report folder) and drives each
  kind through the control surface. It never launches, closes or drives the operator's CoreVideo Pro.

  Before and after the run it records a metadata-only listing (relative path, size, last-write time; never file contents) of
  %LOCALAPPDATA%\CoreVideoPro and fails when anything there changed. A missing folder is recorded and passes.

  Exit 0 = every case passed (unverified steps are listed, never counted as passes); 1 = a case failed, the owner data changed,
  the report is missing or the 600 s deadline passed.

.EXAMPLE
  powershell -NoProfile -File scripts/qa/graphics-acceptance.ps1 -NativeExe native/build-dev/corevideo-native.exe -ReportDirectory artifacts/test-results/gfx-acceptance-owner-20261202 -OwnerShape

.EXAMPLE
  powershell -NoProfile -File scripts/qa/graphics-acceptance.ps1 -NativeExe native/build-dev/corevideo-native.exe -ReportDirectory artifacts/test-results/gfx-acceptance-20261202-0100
#>
param(
    [Parameter(Mandatory = $true)][string]$NativeExe,
    [Parameter(Mandatory = $true)][string]$ReportDirectory,
    [int]$DeadlineSeconds = 600,
    # W6 Task 6.2 fix round 1: iterations of names:hide-holds-stress (default 15 in the probe). Give a longer -DeadlineSeconds for 30+.
    [int]$HoldStressIterations = 0,
    # Owner defect 2026-12-02: start on the sanitized owner-shaped show (native-shell/CoreVideoPro.WinUI.Tests/Fixtures/owner-shaped-show)
    # and run only the owner:* cases (the upgrade keeps the Tiles wall named, a cut to it brings plates, the live names switch there).
    [switch]$OwnerShape
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$out = [IO.Path]::GetFullPath((Join-Path $repo $ReportDirectory))
if (Test-Path -LiteralPath $out) { throw "Use a fresh report directory; $out already exists (stale reports are not evidence)." }
New-Item -ItemType Directory -Force -Path $out | Out-Null
$native = (Resolve-Path -LiteralPath (Join-Path $repo $NativeExe) -ErrorAction SilentlyContinue)
if (-not $native) { $native = Resolve-Path -LiteralPath $NativeExe }
$native = $native.Path
$fake = Join-Path (Split-Path -Parent $native) 'corevideo-zoom-engine-fake.exe'
if (-not (Test-Path -LiteralPath $fake)) { throw "Synthetic engine required; this probe must never join real Zoom ($fake is missing)." }
$ui = Join-Path $repo 'native-shell/CoreVideoPro.WinUI/bin/x64/Release/net9.0-windows10.0.19041.0/win-x64/CoreVideoPro.WinUI.exe'
if (-not (Test-Path -LiteralPath $ui)) { throw "Build the Release shell first: $ui is missing." }
$report = Join-Path $out 'graphics-acceptance-report.json'

# Owner data: metadata only, never contents (owner rule: nothing under %LOCALAPPDATA%\CoreVideoPro is read).
$ownerRoot = Join-Path $env:LOCALAPPDATA 'CoreVideoPro'
function OwnerListing {
    if (-not (Test-Path -LiteralPath $ownerRoot)) { return @() }
    @(Get-ChildItem -LiteralPath $ownerRoot -Recurse -Force -File -ErrorAction SilentlyContinue | Sort-Object FullName | ForEach-Object {
        '{0}|{1}|{2}' -f $_.FullName.Substring($ownerRoot.Length).TrimStart('\'), $_.Length, $_.LastWriteTimeUtc.ToString('o')
    })
}
$ownerBefore = OwnerListing
$ownerExisted = Test-Path -LiteralPath $ownerRoot
$ownerBefore | Set-Content -LiteralPath (Join-Path $out 'owner-data-before.txt') -Encoding utf8

$binaries = @($native, $fake, $ui) | ForEach-Object { [ordered]@{ path = $_; bytes = (Get-Item -LiteralPath $_).Length; sha256 = (Get-FileHash -LiteralPath $_ -Algorithm SHA256).Hash } }
$started = Get-Date
if ($HoldStressIterations -gt 0) { $env:COREVIDEO_GRAPHICS_ACCEPTANCE_HOLD_STRESS = [string]$HoldStressIterations }
if ($OwnerShape) {
    $fixture = Join-Path $repo 'native-shell/CoreVideoPro.WinUI.Tests/Fixtures/owner-shaped-show'
    if (-not (Test-Path -LiteralPath (Join-Path $fixture 'graphics-default.pre-solo-names.json'))) { throw "The owner-shaped fixture is missing: $fixture" }
    $env:COREVIDEO_GRAPHICS_ACCEPTANCE_OWNER_FIXTURE = $fixture
} else { Remove-Item Env:COREVIDEO_GRAPHICS_ACCEPTANCE_OWNER_FIXTURE -ErrorAction SilentlyContinue }
$process = Start-Process -FilePath $ui -ArgumentList @('--verify-graphics-acceptance', ('"{0}"' -f $native), ('"{0}"' -f $report)) -PassThru -WindowStyle Hidden
$timedOut = -not $process.WaitForExit($DeadlineSeconds * 1000)

# Only the processes this run started: the probe and its descendants (its core and the synthetic engine), by parent id.
function Descendants([int]$ParentId) {
    @(Get-CimInstance Win32_Process -Filter "ParentProcessId = $ParentId" -ErrorAction SilentlyContinue | ForEach-Object { $_; Descendants $_.ProcessId })
}
$leftovers = @(Descendants $process.Id | Where-Object { $_.CreationDate -ge $started })
if ($timedOut) { try { $process.Kill() } catch { } }
foreach ($child in $leftovers) { try { Stop-Process -Id $child.ProcessId -Force -ErrorAction Stop } catch { } }

$ownerAfter = OwnerListing
$ownerAfter | Set-Content -LiteralPath (Join-Path $out 'owner-data-after.txt') -Encoding utf8
$ownerChanges = @(Compare-Object -ReferenceObject $ownerBefore -DifferenceObject $ownerAfter -ErrorAction SilentlyContinue | ForEach-Object { '{0} {1}' -f $_.SideIndicator, $_.InputObject })

$failures = @()
if ($timedOut) { $failures += "the probe did not finish within $DeadlineSeconds s (killed)" }
if (-not (Test-Path -LiteralPath $report)) { $failures += 'no report was written' }
$result = $null
if (Test-Path -LiteralPath $report) {
    $result = Get-Content -LiteralPath $report -Raw | ConvertFrom-Json
    $failed = @($result.cases | Where-Object { -not $_.passed })
    foreach ($case in $failed) { $failures += "FAIL $($case.id): $($case.detail)" }
    if ($result.error) { $failures += "probe error: $($result.error)" }
}
if ($ownerChanges.Count -gt 0) { $failures += "files under %LOCALAPPDATA%\CoreVideoPro changed: $($ownerChanges -join '; ')" }

[ordered]@{
    passed = ($failures.Count -eq 0); report = $report; exitCode = $(if ($timedOut) { $null } else { $process.ExitCode })
    seconds = [Math]::Round(((Get-Date) - $started).TotalSeconds, 1); binaries = $binaries
    ownerData = [ordered]@{ folderExisted = $ownerExisted; filesBefore = $ownerBefore.Count; filesAfter = $ownerAfter.Count; changed = $ownerChanges; method = 'relative path, size, last-write time only; contents never read' }
    leftoverProcessesStopped = @($leftovers | ForEach-Object { "$($_.Name) $($_.ProcessId)" })
    failures = $failures
} | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $out 'graphics-acceptance-summary.json') -Encoding utf8

if ($result) {
    $passedCount = @($result.cases | Where-Object { $_.passed }).Count
    Write-Host ("cases: {0} passed, {1} failed, {2} unverified" -f $passedCount, @($result.cases | Where-Object { -not $_.passed }).Count, @($result.unverified).Count)
    foreach ($item in $result.unverified) { Write-Host "UNVERIFIED $($item.id): $($item.reason)" }
}
foreach ($line in $failures) { Write-Host $line }
Write-Host ("owner data: {0}" -f $(if (-not $ownerExisted) { 'folder absent (pass)' } elseif ($ownerChanges.Count -eq 0) { "unchanged ($($ownerBefore.Count) files, metadata only)" } else { 'CHANGED' }))
if ($failures.Count -gt 0) { exit 1 }
exit 0
