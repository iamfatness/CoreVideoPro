# CEF browser host rig acceptance (OGraf lane 1, Task 8, #1571). Wrapper for browser-acceptance.mjs.
#
# Builds an isolated profile in <Out>\profile with the outputs drill's helpers
# (New-DrillIsolatedProfile, Get-DrillLaunchEnvironment), refuses to start unless the drill's
# owner-data guard (Test-DrillOwnerDataIsolation) passes and the extra paths this rig sets
# (COREVIDEO_VCAM_SHM_DIR, TEMP, TMP) are inside <Out>, clears every inherited COREVIDEO_*
# variable, and starts the Node runner with only the isolated ones. The QA Program counter and the
# delivery trace are NOT set: the Program counter paints over the page's code at the top-left.
#
# While the runner works this script polls every 2 s for the owner's CoreVideo Pro (any process from
# %LOCALAPPDATA%\Programs\CoreVideoPro, or a CoreVideoPro.WinUI.exe anywhere except a dev worktree's
# build under D:\dev\cvp-*: other agents' headless shell checks run there; a shell whose path cannot be
# read still counts as the owner's). If it
# appears it writes <Out>\STOP, gives the runner 20 s to stop its own processes, then ends the
# runner's process tree (the runner, the core it started, that core's children). It never
# touches another process. It lists the owner's crash folder (names, sizes, times; read-only)
# before and after, like the outputs drill.
#
# Machine activity (#1609): the runner samples every other process's CPU for the whole run and,
# after the recording stops, reads the event logs and scheduled tasks for the run window
# (machine-activity.ps1; machine-activity.json / .txt / -samples.ndjson in <Out>). A run that
# overlaps Windows maintenance or other heavy load stays PASS when the recording passes (the load is
# listed), and ends TAINTED (exit 4) instead of FAIL when it fails.
# Exit codes: 0 PASS, 1 FAIL / errors, 3 stopped for the owner, 4 TAINTED.
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File scripts\qa\browser-acceptance.ps1 -Run A -Seconds 1800
#   ... -Run B2 -Browsers 4 -Zoom 8 -Buffer 2
#   ... -Run B4K -Browsers 4 -Canvas 3840x2160
#   ... -Run C -Kills host,renderer,gpu -KillAt 300,720,1140
param(
  [Parameter(Mandatory)][string]$Run,
  [int]$Seconds = 1800,
  [int]$Buffer = 2,
  [int]$Browsers = 1,
  [int]$Zoom = 0,
  [string]$Canvas = '1920x1080',
  [string]$Kills = '',
  [string]$KillAt = '',
  [int]$Warmup = 15,
  [string]$BuildDir = (Join-Path $PSScriptRoot '..\..\native\build-dev'),
  [string]$Out = ''
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'outputs-drill-lib.ps1')

$ownerLocal = [Environment]::GetFolderPath('LocalApplicationData')
$ownerRoaming = [Environment]::GetFolderPath('ApplicationData')
$ownerInstall = Join-Path $ownerLocal 'Programs\CoreVideoPro'
$ownerCrashes = Join-Path $ownerLocal 'CoreVideoPro\crashes'
$devWorktreePrefix = 'D:\dev\cvp-'

function Get-OwnerAppProcesses {
  # A process that exits while it is being read (the rig's own CEF subprocesses do, at every host
  # exit) must never end this guard: read each one on its own and skip what is gone.
  $found = @()
  foreach ($p in @(Get-Process -ErrorAction SilentlyContinue)) {
    try {
      $path = $null
      try { $path = $p.Path } catch { }
      if ($p.ProcessName -eq 'CoreVideoPro.WinUI') {
        # Another agent's dev build (a D:\dev\cvp-* worktree) is not the owner's app; an unreadable path is.
        if (-not ($path -and $path.StartsWith($devWorktreePrefix, [StringComparison]::OrdinalIgnoreCase))) { $found += $p }
        continue
      }
      if ($path -and $path.StartsWith($ownerInstall, [StringComparison]::OrdinalIgnoreCase)) { $found += $p }
    } catch { }
  }
  return $found
}
function Get-CrashListing {
  if (-not (Test-Path -LiteralPath $ownerCrashes)) { return @() }
  @(Get-ChildItem -LiteralPath $ownerCrashes -Force -ErrorAction SilentlyContinue | ForEach-Object { "$($_.Name)|$($_.Length)|$($_.LastWriteTimeUtc.ToString('o'))" })
}

if (-not $Out) { $Out = Join-Path 'D:\CoreVideo-QA\cef-acceptance' ((Get-Date -Format 'yyyyMMdd-HHmmss') + "-$Run") }
$Out = [IO.Path]::GetFullPath($Out)
if ((Test-Path -LiteralPath $Out) -and @(Get-ChildItem -LiteralPath $Out -Force).Count) { throw "Refusing a non-empty evidence folder: $Out" }
$null = New-Item -ItemType Directory -Path $Out -Force
$BuildDir = [IO.Path]::GetFullPath($BuildDir)
$core = Join-Path $BuildDir 'corevideo-native.exe'
$fake = Join-Path $BuildDir 'corevideo-zoom-engine-fake.exe'
foreach ($f in $core, (Join-Path $BuildDir 'corevideo-browser-host.exe'), (Join-Path $BuildDir 'corevideo-browser-host.dll'), (Join-Path $BuildDir 'libcef.dll')) {
  if (-not (Test-Path -LiteralPath $f)) { throw "Missing $f (build with npm run build:native-dev)" }
}

$owner = Get-OwnerAppProcesses
if ($owner.Count) { throw "The owner's CoreVideo Pro is running ($($owner | ForEach-Object { "$($_.ProcessName) $($_.Id)" })). Not starting." }

$isolated = New-DrillIsolatedProfile -Out $Out
$values = Get-DrillLaunchEnvironment -Out $Out -IsolatedProfile $isolated
$problems = @(Test-DrillOwnerDataIsolation -Environment $values -Out $Out -OwnerLocalAppData $ownerLocal -OwnerAppData $ownerRoaming)
# The rig's own extra paths: inside <Out>, never the owner's folder.
$extra = [ordered]@{ COREVIDEO_VCAM_SHM_DIR = (Join-Path $isolated.Root 'vcam-shm'); TEMP = (Join-Path $isolated.Root 'temp'); TMP = (Join-Path $isolated.Root 'temp') }
$root = $Out.TrimEnd('\') + '\'
foreach ($k in $extra.Keys) {
  $full = [IO.Path]::GetFullPath($extra[$k]).TrimEnd('\') + '\'
  if (-not $full.StartsWith($root, [StringComparison]::OrdinalIgnoreCase)) { $problems += "$k resolves outside the evidence folder" }
  if ($full.StartsWith((Join-Path $ownerLocal 'CoreVideoPro\'), [StringComparison]::OrdinalIgnoreCase)) { $problems += "$k is inside the owner's folder" }
  $null = New-Item -ItemType Directory -Path $extra[$k] -Force
}
if ($problems.Count) { throw ("Owner-data guard refused the launch:`n - " + ($problems -join "`n - ")) }

# What reaches the runner: the isolated paths only. No QA Program counter, no delivery trace.
$launch = [ordered]@{}
foreach ($k in $values.Keys) { if ($k -notmatch '^COREVIDEO_(QA_|DELIVERY_TRACE)') { $launch[$k] = $values[$k] } }
foreach ($k in $extra.Keys) { $launch[$k] = $extra[$k] }
$launch['CVP_ACCEPTANCE_WRAPPER'] = '1'
$launch['CVP_ACCEPTANCE_OWNER_INSTALL'] = $ownerInstall
foreach ($name in @([Environment]::GetEnvironmentVariables('Process').Keys | Where-Object { $_ -like 'COREVIDEO_*' })) { [Environment]::SetEnvironmentVariable($name, $null, 'Process') }
foreach ($k in $launch.Keys) { [Environment]::SetEnvironmentVariable($k, [string]$launch[$k], 'Process') }

$crashBefore = Get-CrashListing
$guard = [ordered]@{ ownerLocalAppData = $ownerLocal; ownerInstall = $ownerInstall; problems = @(); environment = $launch; crashListingBefore = $crashBefore }
Write-DrillJsonFile -Path (Join-Path $Out 'isolation.json') -Value $guard

$python = (Get-Command python -ErrorAction Stop).Source
$nodeArgs = @((Join-Path $PSScriptRoot 'browser-acceptance.mjs'), '--core', $core, '--out', $Out, '--run', $Run, '--seconds', $Seconds,
  '--buffer', $Buffer, '--browsers', $Browsers, '--zoom', $Zoom, '--canvas', $Canvas, '--warmup', $Warmup, '--python', $python)
if ($Zoom -gt 0) { $nodeArgs += @('--fake-engine', $fake) }
if ($Kills) { $nodeArgs += @('--kills', $Kills, '--kill-at', $KillAt) }
$node = Start-Process -FilePath 'node' -ArgumentList ($nodeArgs | ForEach-Object { if ("$_" -match '\s') { '"' + $_ + '"' } else { "$_" } }) `
  -RedirectStandardOutput (Join-Path $Out 'runner.out.log') -RedirectStandardError (Join-Path $Out 'runner.err.log') -WindowStyle Hidden -PassThru
$null = $node.Handle
"runner pid $($node.Id)" | Out-File -Encoding utf8 (Join-Path $Out 'wrapper.log')

$stopAt = $null
while (-not $node.HasExited) {
  Start-Sleep -Seconds 2
  $ownerNow = @(try { Get-OwnerAppProcesses } catch { })
  if (-not $stopAt -and $ownerNow.Count) {
    'owner app' | Out-File -Encoding utf8 (Join-Path $Out 'STOP')
    "$(Get-Date -Format o) owner's CoreVideo Pro started; STOP written" | Out-File -Append -Encoding utf8 (Join-Path $Out 'wrapper.log')
    $stopAt = Get-Date
  }
  if ($stopAt -and ((Get-Date) - $stopAt).TotalSeconds -gt 20 -and -not $node.HasExited) {
    # Only the runner's own tree: the runner, the core it started and that core's children.
    & taskkill /T /F /PID $node.Id | Out-Null
    "$(Get-Date -Format o) runner tree ended" | Out-File -Append -Encoding utf8 (Join-Path $Out 'wrapper.log')
  }
}
$crashAfter = Get-CrashListing
$changed = @(@($crashAfter | Where-Object { $crashBefore -notcontains $_ } | ForEach-Object { "added/changed $_" }) +
             @($crashBefore | Where-Object { $crashAfter -notcontains $_ } | ForEach-Object { "gone $_" }))
$crash = [ordered]@{ ownerCrashCheck = $(if ($changed.Count) { 'OWNER FOLDER CHANGED' } else { 'unchanged' }); changes = $changed; runnerExit = $node.ExitCode }
Write-DrillJsonFile -Path (Join-Path $Out 'owner-crash-check.json') -Value $crash
"$(Get-Date -Format o) runner exit $($node.ExitCode); owner crash folder $($crash.ownerCrashCheck)" | Out-File -Append -Encoding utf8 (Join-Path $Out 'wrapper.log')
exit $node.ExitCode
