<#
.SYNOPSIS
  Outputs drill -TileNamesOwnerCopy: the owner's Tile names steps, live, on a COPY of the owner's show, with screenshots of the
  real NDI Program output. Normally started through outputs-drill.ps1 -TileNamesOwnerCopy.

.DESCRIPTION
  Owner requirement 2026-12-03, after the 1.3.0 beta failed the owner's first try (cut to the Tiles scene "CoreVideo Tiles 2",
  press Tile names, nothing appeared) although every headless case passed on fake shows: before any installer, a separate,
  isolated copy of the NEW build (a worktree build's staged app folder, never the installed app) runs on a copy of the owner's
  show, joins the CVP Soak test meeting with the drill's own Zoom sign-in, and goes through the owner's steps:

    upgrade   the pre-upgrade graphics document is upgraded live; the decision is read from the isolated launch.log and the
              upgraded document must tie Tile names to the Tiles scene
    cut       Preview = the Tiles scene, Take; names must be drawn (they follow the cut)
    press 1   graphics.row.toggle on the Tile names row (the rail button's own action): names must be gone
    press 2   the same press again: names must be drawn again (Tile names is a toggle; ruling 2026-12-03). The state before
              each press is recorded in the step's detail.
    names off / names on   scene.tiles.names.set false / true ("Name people on screen" for the scene on Program, live)
    FTB on    transport.ftb.set true: black over everything, tile names included
    FTB off   transport.ftb.set false: the names return

  After each step: an NDI Program screenshot (screenshots\NN-step.png, ndi-snapshot.py), the plates' core state
  (tile-plates.ndjson: state, variant, scale, drawn), the snapshot's graphics section (steps\NN-step.graphics.json), and a
  PASS / FAIL / NOT JUDGED with the reason; summary.md and tilenames-result.json at the end. A step with nobody to name (no
  camera-on participant other than the drill's own, whose self-view never gets a plate) is NOT JUDGED, never a pass.

  Owner data: the owner's files are read only (Get-TnCopyPlan / Copy-TnOwnerShow) and hashed before and after with a few
  sentinels (graphics\default.json, zoom-oauth.json, recent-meetings.json, launch.log, roster, preferences); any change fails
  the run loudly. The app runs on the drill's isolated profile (Test-DrillOwnerDataIsolation refuses otherwise) and refuses to
  start while CoreVideo Pro is running. Control API only (no input injection); the app is closed with WM_CLOSE once nothing is
  live. The owner's crashes folder listing (metadata only) is compared before and after, as in the outputs drill.

  -DryRun stops after the copy, the patch, the hashes and the isolation guard: nothing is launched and no meeting is joined.

  -FillWallWithTestPatterns N (coordinator ruling 2026-12-03, default 0, at most 8) fills the wall to its 8 tiles at the owner's
  real 9:16 geometry when only one or two people are in the meeting. "Tile Test 1".."N" are in-show RTMP ingest inputs added
  to free slots of the COPIED roster only, named in the copied Sources names. Each listens on 127.0.0.1:19351.. with no
  passphrase (the URL, rtmp://127.0.0.1:<port>/drill/tileN, is written to the isolated profile's rtmp-ingest-sources.json).
  Each is fed a moving testsrc2 by an ffmpeg this script starts; it stops exactly those PIDs on every exit path. RTMP,
  not SRT: SRT ingest sources are not persisted and the control API cannot add them, so N loopback SRT inputs would need input
  injection (outputs-drill-tilenames-lib.ps1). Zoom people are seated on the wall before local inputs. Plates are marked
  [Zoom person] or [test pattern], and summary.md lists the test-pattern tiles as not people. The names steps are judged
  on every drawn tile, with the Zoom-person tiles counted separately.

.EXAMPLE
  powershell -NoProfile -ExecutionPolicy Bypass -File scripts\qa\outputs-drill.ps1 -TileNamesOwnerCopy -DryRun
.EXAMPLE
  powershell -NoProfile -ExecutionPolicy Bypass -File scripts\qa\outputs-drill.ps1 -TileNamesOwnerCopy -InstallRoot C:\Users\walla\cvp-gfx-operate\artifacts\releases\beta-2026-12-03-abc1234\CoreVideoPro-Beta
#>
param(
  [string]$Out = (Join-Path 'D:\CoreVideo-QA\drills' ('tilenames-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))),
  [string]$InstallRoot,
  [string]$MeetingUrl,
  [string]$ZoomCredentialFolder = 'D:\CoreVideo-QA\drill-credentials',
  [string]$OwnerGraphicsBackup,
  [string]$SceneId,
  # How long to wait in the meeting for camera-on participants (other than the drill) before the steps start anyway.
  [int]$ParticipantWaitSeconds = 180,
  [int]$MinimumEligible = 1,
  # Up to 8 moving test patterns as extra wall tiles ("Tile Test 1".."N"): RTMP ingest listeners on 127.0.0.1 in the COPIED
  # roster only, published by ffmpeg processes this script starts and stops (outputs-drill-tilenames-lib.ps1 says why RTMP, not SRT).
  [ValidateRange(0, 8)][int]$FillWallWithTestPatterns = 0,
  # Optional previously verified bot roster (people.json) for the Zoom scene checks.
  [string]$ZoomSceneBotRoster,
  [switch]$DryRun
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'outputs-drill-lib.ps1')
. (Join-Path $PSScriptRoot 'outputs-drill-tilenames-lib.ps1')
if (-not $MeetingUrl) { $MeetingUrl = $script:TnMeetingUrl }
if (-not $OwnerGraphicsBackup) { $OwnerGraphicsBackup = $script:TnOwnerGraphicsBackup }
if (-not $SceneId) { $SceneId = $script:TnSceneId }
$api = 'http://127.0.0.1:8011'

function Invoke-TnAction([string]$Action, [object[]]$Arguments = @()) {
  $body = @{ action = $Action; args = $Arguments } | ConvertTo-Json -Depth 8 -Compress
  try { Invoke-RestMethod "$api/invoke" -Method Post -ContentType application/json -Body $body -TimeoutSec 30 }
  catch {
    # Arguments (the meeting link) and server text can carry credentials: keep the action and the HTTP status only.
    $status = 0; try { $status = [int]$_.Exception.Response.StatusCode } catch { }
    throw (Format-DrillActionFailure -Action $Action -StatusCode $status)
  }
}
function Get-TnEnvelope { Invoke-RestMethod "$api/snapshot" -TimeoutSec 5 }
function Get-TnState { Invoke-RestMethod "$api/state" -TimeoutSec 5 }
function Write-TnLog([string]$Message) {
  $line = '[' + [DateTime]::UtcNow.ToString('o') + '] ' + $Message
  Write-Host $line
  for ($attempt = 0; $attempt -lt 20; $attempt++) {
    try { Add-Content -LiteralPath (Join-Path $Out 'drill.log') -Value $line -Encoding UTF8 -ErrorAction Stop; return } catch [System.IO.IOException] { Start-Sleep -Milliseconds 100 }
  }
}
function Wait-TnUntil([double]$Seconds, [scriptblock]$Condition) {
  $deadline = [DateTime]::UtcNow.AddSeconds($Seconds)
  do { try { if (& $Condition) { return $true } } catch { }; if ([DateTime]::UtcNow -gt $deadline) { return $false }; Start-Sleep -Milliseconds 250 } while ($true)
}
function Add-TnStep([string]$Name, [string]$Result, [string]$Detail, [string]$Screenshot = $null) {
  $script:steps += [pscustomobject][ordered]@{ name = $Name; result = $Result; detail = $Detail; screenshot = $Screenshot; utc = [DateTime]::UtcNow.ToString('o') }
  Write-TnLog "STEP $Name : $Result : $Detail"
}
function Stop-TnPatternProcesses {
  # Stops the ffmpeg publishers this script started, by the PID it recorded for each, and nothing else; idempotent. A Ctrl-C
  # reaches the finally block that calls it.
  foreach ($entry in @($script:patternProcesses)) {
    try { if (-not $entry.Process.HasExited) { Stop-Process -Id $entry.Process.Id -Force -ErrorAction Stop; $null = $entry.Process.WaitForExit(5000) } }
    catch { Write-TnLog "WARNING: test pattern $($entry.Number) (pid $($entry.Process.Id)) could not be stopped: $($_.Exception.Message)" }
  }
  $left = @($script:patternProcesses | Where-Object { -not $_.Process.HasExited })
  if (@($script:patternProcesses).Count) { Write-TnLog "Test-pattern publishers stopped: $(@($script:patternProcesses).Count) started, $($left.Count) still running" }
  if ($left.Count) { $script:context.notes += "Test-pattern publisher(s) still running after stop: pid $(($left | ForEach-Object { $_.Process.Id }) -join ', ')" }
  $script:patternProcesses = @($left)
}
function Save-TnResult {
  $ownerUnchanged = $script:ownerChecked -and -not $script:ownerChanges.Count
  $script:overall = Get-TnOverall -Steps $script:steps -OwnerUnchanged $ownerUnchanged
  $result = [ordered]@{ schema = 'outputs-drill-tilenames-v1'; overall = $script:overall; context = $script:context; steps = $script:steps
    ownerCheck = [ordered]@{ checked = $script:ownerChecked; unchanged = $ownerUnchanged; changes = $script:ownerChanges }
    ownerCrashCheck = $script:crashCheck; failure = $script:failure }
  Write-DrillJsonFile -Path (Join-Path $Out 'tilenames-result.json') -Value $result -Depth 12
  [IO.File]::WriteAllText((Join-Path $Out 'summary.md'), (New-TnSummaryMarkdown -Context $script:context -Steps $script:steps -OwnerChanges $script:ownerChanges -Overall $script:overall), [Text.UTF8Encoding]::new($false))
}

# ---------------------------------------------------------------- preflight (nothing written yet)
$problems = @(Test-TnParameters -Out $Out -InstallRoot $InstallRoot -MeetingUrl $MeetingUrl -OwnerLocalAppData $env:LOCALAPPDATA -DryRun ([bool]$DryRun))
if ($problems.Count) { throw ('Invalid parameters: ' + ($problems -join ' ')) }
# The owner's own app must not be running: the drill owns the launch, and the owner's files must be at rest while they are hashed.
$running = @(Get-Process CoreVideoPro.WinUI, corevideo-native, corevideo-zoom-engine -ErrorAction SilentlyContinue)
if ($running.Count) { throw ('CoreVideo Pro is running (' + (($running | ForEach-Object { "$($_.ProcessName) $($_.Id)" }) -join ', ') + '); the run never closes it. Close it first.') }
$notes = @()
$shellExe = $null; $launcher = $null; $python = $null; $ndiRuntime = $null
$zoomTokenPath = Get-DrillZoomTokenPath -CredentialFolder $ZoomCredentialFolder
if ($InstallRoot) {
  $InstallRoot = (Resolve-Path -LiteralPath $InstallRoot).Path
  $launcher = Join-Path $InstallRoot 'StartCoreVideo.cmd'; $shellExe = Join-Path $InstallRoot 'CoreVideoPro.WinUI.exe'
  foreach ($required in $launcher, $shellExe, (Join-Path $InstallRoot 'corevideo-native.exe')) { if (-not (Test-Path -LiteralPath $required)) { throw "Not a staged app folder (missing $required). Stage the worktree build with scripts\package-alpha.ps1." } }
  $isolationMissing = @(Test-DrillIsolationSupport -ShellDll (Join-Path $InstallRoot 'CoreVideoPro.WinUI.dll') -MediaBin -ZoomToken)
  if ($isolationMissing.Count) { throw ('This build cannot run on an isolated profile (it does not honour: ' + ($isolationMissing -join ', ') + '); nothing was started.') }
  $runtimeProblems = @(Get-TnStageMediaRuntimeProblems -InstallRoot $InstallRoot)
  if ($runtimeProblems.Count) { if ($DryRun) { $notes += $runtimeProblems } else { throw ($runtimeProblems -join ' ') } }
} elseif ($DryRun) { $notes += 'No -InstallRoot: the build checks (isolation support, media runtime) were not run.' }
if (-not $DryRun) {
  $listening = $false; try { $null = Invoke-RestMethod "$api/snapshot" -TimeoutSec 2; $listening = $true } catch { }
  if ($listening) { throw 'Something already answers on 127.0.0.1:8011.' }
  if ($needed = Get-DrillZoomSignInNeeded -Path $zoomTokenPath) { throw $needed }
  $python = (Get-Command python -ErrorAction Stop).Source
  $ErrorActionPreference = 'Continue'; $null = & $python -c 'import numpy' 2>$null; $numpyExit = $LASTEXITCODE; $ErrorActionPreference = 'Stop'
  if ($numpyExit -ne 0) { throw 'The screenshots need numpy: python -m pip install numpy' }
  foreach ($variable in 'NDI_RUNTIME_DIR_V6', 'NDI_RUNTIME_DIR_V5') {
    $folder = [Environment]::GetEnvironmentVariable($variable)
    if ($folder -and (Test-Path -LiteralPath (Join-Path $folder 'Processing.NDI.Lib.x64.dll'))) { $ndiRuntime = Join-Path $folder 'Processing.NDI.Lib.x64.dll'; break }
  }
  if (-not $ndiRuntime) { throw 'The screenshots need the NDI runtime (NDI_RUNTIME_DIR_V6 or _V5 with Processing.NDI.Lib.x64.dll); install NDI Tools.' }
}
$patternFfmpeg = $null
if ($FillWallWithTestPatterns -gt 0) {
  $busy = @(1..$FillWallWithTestPatterns | ForEach-Object { $script:TnPatternPortBase + $_ - 1 } | Where-Object { -not (Test-TnLoopbackPortFree -Port $_) })
  if ($busy.Count) { throw "Test-pattern loopback port(s) in use: $($busy -join ', '). Free them (something else listens there) and run again." }
  foreach ($candidate in @((Get-Command ffmpeg -ErrorAction SilentlyContinue).Source, $(if ($InstallRoot) { Join-Path $InstallRoot 'ffmpeg.exe' }))) {
    if (-not $candidate -or -not (Test-Path -LiteralPath $candidate)) { continue }
    $ErrorActionPreference = 'Continue'; $encoders = & $candidate -hide_banner -encoders 2>$null | Out-String; $filters = & $candidate -hide_banner -filters 2>$null | Out-String; $ErrorActionPreference = 'Stop'
    if ($encoders -match '\blibx264\b' -and $filters -match '\btestsrc2\b') { $patternFfmpeg = $candidate; break }
  }
  if (-not $patternFfmpeg) { if ($DryRun) { $notes += 'No ffmpeg with libx264 and testsrc2 was found for the test patterns (a live run refuses).' } else { throw 'The test patterns need an ffmpeg with libx264 and the testsrc2 source (on PATH or in the staged folder).' } }
}
if ((Test-Path -LiteralPath $Out) -and @(Get-ChildItem -LiteralPath $Out -Force).Count) { throw "Evidence folder is not empty: $Out" }
$null = New-Item -ItemType Directory -Path $Out -Force
$Out = (Resolve-Path -LiteralPath $Out).Path

$script:patternProcesses = @(); $script:patternStarts = @(); $patterns = @()
$script:steps = @(); $script:ownerChanges = @(); $script:ownerChecked = $false; $script:crashCheck = $null; $script:failure = $null; $script:overall = $null
$ownerPaths = Get-TnOwnerPaths -OwnerLocalAppData $env:LOCALAPPDATA -GraphicsBackupName $OwnerGraphicsBackup
$script:context = [ordered]@{ mode = $(if ($DryRun) { 'dry run (copy, patch, hashes, isolation guard; no launch, no meeting)' } else { 'live' })
  startedUtc = [DateTime]::UtcNow.ToString('o'); out = $Out; installRoot = $(if ($InstallRoot) { $InstallRoot } else { '(none)' }); shellSha256 = $null; nativeSha256 = $null
  graphicsSource = $ownerPaths.GraphicsBackup; sceneId = $SceneId; sceneName = $script:TnSceneName
  meeting = $(if ($DryRun) { '(not joined: dry run)' } else { ($MeetingUrl -replace '\?pwd=[^#&]*', '?pwd=<redacted>') })
  ownerFilesChecked = 0; upgrade = $null; people = $null; wall = $null; notes = $notes; operator = [Security.Principal.WindowsIdentity]::GetCurrent().Name }
if ($InstallRoot) {
  $script:context.shellSha256 = (Get-FileHash -LiteralPath (Join-Path $InstallRoot 'CoreVideoPro.WinUI.dll')).Hash
  $script:context.nativeSha256 = (Get-FileHash -LiteralPath (Join-Path $InstallRoot 'corevideo-native.exe')).Hash
}
Write-TnLog "Tile names on the owner's show ($($script:context.mode)); evidence $Out"

# ---------------------------------------------------------------- the owner's show, copied
$ownerBefore = $null; $app = $null; $isolatedProfile = $null
$ownerCrashFolder = Get-DrillOwnerCrashFolder -OwnerLocalAppData $env:LOCALAPPDATA
$crashBefore = @(); $crashListed = $false
try {
  $isolatedProfile = New-DrillIsolatedProfile -Out $Out
  $ownerPreferences = (Read-TnSharedText -Path $ownerPaths.Preferences) | ConvertFrom-Json
  $plan = @(Get-TnCopyPlan -OwnerPaths $ownerPaths -IsolatedProfile $isolatedProfile -OwnerPreferences $ownerPreferences -SceneId $SceneId)
  $scene = Get-TnScene -Preferences $ownerPreferences -SceneId $SceneId
  $script:context.sceneName = [string]$scene.Name
  $wall = $scene.DynamicGallery
  $script:context.wall = [ordered]@{ layout = [string]$scene.Layout; membershipMode = [string]$wall.MembershipMode; autoFill = [bool]$wall.AutoFill; maxTiles = [int]$wall.MaxTiles
    tileAspect = [string]$wall.TileAspect; boundMeetingId = [string]$wall.BoundMeetingId; omitted = @($wall.OmittedSourceIds); excluded = @($wall.ExcludedSourceIds)
    manualSlots = @($wall.ManualSlots); nameEachTile = [bool]$wall.NameEachTile }
  Write-TnLog "Hashing $(@($plan).Count) owner files and $(@($script:TnOwnerSentinels).Count) sentinels (read-only)"
  $ownerBefore = Get-TnOwnerStamps -Plan $plan -OwnerApp $ownerPaths.App
  $script:context.ownerFilesChecked = $ownerBefore.Count
  $patterns = @()
  if ($FillWallWithTestPatterns -gt 0) {
    $rosterRow = $plan | Where-Object { $_.Role -eq 'show input roster' }
    $patternPlan = Get-TnPatternPlan -Roster ((Read-TnSharedText -Path $rosterRow.Source).TrimStart([char]0xFEFF) | ConvertFrom-Json) -Count $FillWallWithTestPatterns
    $patterns = @($patternPlan.Patterns)
    if ($patternPlan.Note) { $script:context.notes += $patternPlan.Note }
  }
  $copy = Copy-TnOwnerShow -Plan $plan -Stamps $ownerBefore -RecordingFolder (Join-Path $Out 'recordings') -Out $Out -Patterns $patterns
  if ($ZoomSceneBotRoster) {
    . (Join-Path $PSScriptRoot 'zoom-scene-drill.ps1')
    Add-ZoomDrillScene -CopiedPreferences $isolatedProfile.PreferencesPath
  }
  if ($patterns.Count) {
    $rtmpStore = Join-Path $isolatedProfile.AppDataRoot 'rtmp-ingest-sources.json'
    [IO.File]::WriteAllText($rtmpStore, (New-TnRtmpIngestStoreJson -Patterns $patterns), [Text.UTF8Encoding]::new($false))
    foreach ($p in $patterns) { $p | Add-Member -NotePropertyName Online -NotePropertyValue 'not started' -Force }
    $script:context.patterns = $patterns
  }
  $copiedDocument = [IO.File]::ReadAllText($isolatedProfile.GraphicsDocument) | ConvertFrom-Json
  $tileRow = Get-TnTileNamesRow -Document $copiedDocument
  if (-not $tileRow) { throw "The owner's pre-upgrade show has no Tile names row; nothing to press." }
  $rowId = [string]$tileRow.id
  $launchEnvironment = Get-TnLaunchEnvironment -Out $Out -IsolatedProfile $isolatedProfile -ZoomTokenPath $zoomTokenPath
  $isolationProblems = @(Test-DrillOwnerDataIsolation -Environment $launchEnvironment -Out $Out -OwnerLocalAppData $env:LOCALAPPDATA -OwnerAppData $env:APPDATA)
  Write-DrillJsonFile -Path (Join-Path $Out 'tilenames-setup.json') -Value ([ordered]@{ profile = $isolatedProfile; copies = $copy.Records; ownerStampsBefore = $ownerBefore
      launchEnvironment = $launchEnvironment; isolationProblems = $isolationProblems; tileNamesRowId = $rowId
      preUpgradeSceneTies = $(if ($tileRow.PSObject.Properties['sceneTies']) { $tileRow.sceneTies } else { $null })
      preUpgradeFlags = [ordered]@{ soloNamesMigrated = $copiedDocument.soloNamesMigrated; soloNamesMigrated2 = $copiedDocument.soloNamesMigrated2 } }) -Depth 10
  if ($isolationProblems.Count) { throw ('Owner-data guard: the launch would not be isolated; nothing was started: ' + ($isolationProblems -join '; ')) }
  $scrubbed = @($copy.Patch.Scrubbed)
  Add-TnStep 'owner show copied' 'PASS' ("$(@($copy.Records).Count) files copied read-only into the isolated profile (copies hash-identical; preferences patched: outputs off, NDI as '$($script:TnNdiProgramName)'" +
    $(if ($scrubbed.Count) { ', ' + ($scrubbed -join ' and ') + ' blanked' } else { '' }) + "); Tile names row '$rowId'; Tiles scene '$($scene.Name)': $($wall.MembershipMode), max $($wall.MaxTiles) tiles, $($wall.TileAspect)")
  Add-TnStep 'isolation guard' 'PASS' 'every profile path is inside the evidence folder and outside the owner''s CoreVideoPro folder; the Zoom sign-in is the drill''s own'
  if ($patterns.Count) {
    Add-TnStep 'test-pattern tiles planned' 'PASS' ("$($patterns.Count) of $FillWallWithTestPatterns in the copied roster only (RTMP ingest on 127.0.0.1, no passphrase): " +
      (($patterns | ForEach-Object { "slot $($_.Slot) $($_.Name) port $($_.Port)" }) -join '; ') + '. Only free slots are used (Zoom and local slots are never taken), and the wall seats Zoom people before local inputs.')
  }

  if (-not $DryRun) {
    # ------------------------------------------------------------ launch the staged build on the copy
    $crashBefore = @(Get-DrillFolderListing -Path $ownerCrashFolder); $crashListed = $true
    $app = Invoke-DrillWithEnvironment -Names $script:DrillLaunchEnvironmentNames -Values $launchEnvironment -Action {
      $null = Start-Process -FilePath $launcher -WorkingDirectory $InstallRoot -WindowStyle Hidden -PassThru
      $deadline = [DateTime]::UtcNow.AddSeconds(90)
      do {
        $found = @(Get-Process CoreVideoPro.WinUI -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $shellExe })
        if ($found.Count -eq 1) { return $found[0] }
        if ([DateTime]::UtcNow -gt $deadline) { throw 'StartCoreVideo.cmd did not start the staged app' }
        Start-Sleep -Milliseconds 300
      } while ($true)
    }
    $null = $app.Handle
    Write-DrillJsonFile -Path (Join-Path $Out 'launch.json') -Value ([ordered]@{ appPid = $app.Id; shellPath = $app.Path; launcher = $launcher; shellSha256 = $script:context.shellSha256
        nativeSha256 = $script:context.nativeSha256; nativeBytes = (Get-Item (Join-Path $InstallRoot 'corevideo-native.exe')).Length; startedUtc = [DateTime]::UtcNow.ToString('o') })
    Write-TnLog "Staged app started (pid $($app.Id)) from $InstallRoot"
    if (-not (Wait-TnUntil 90 { $e = Get-TnEnvelope; $e.available -and $e.ageMs -lt 1000 })) { throw 'Control API did not become ready within 90 s' }
    $notApplied = @(Test-DrillPreferencesApplied -Path $isolatedProfile.PreferencesPath -Expected $copy.Patch.Expected)
    if ($notApplied.Count) { throw ('The app is not running on the patched copy of the owner''s preferences: ' + ($notApplied -join '; ')) }

    # ------------------------------------------------------------ test patterns: publish to the app's loopback RTMP listeners
    if ($patterns.Count) {
      $patternDir = Join-Path $Out 'test-patterns'; $null = New-Item -ItemType Directory -Path $patternDir -Force
      $startPattern = {
        param($p)
        $arguments = @(Get-TnPatternFfmpegArguments -Pattern $p | ForEach-Object { if ($_ -match '[\s=:;,]') { '"' + $_ + '"' } else { $_ } })
        $proc = Start-Process -FilePath $patternFfmpeg -ArgumentList $arguments -WindowStyle Hidden -PassThru -RedirectStandardError (Join-Path $patternDir ("tile-$($p.Number)-$($script:patternStarts.Count).stderr.log"))
        $null = $proc.Handle
        $script:patternProcesses += [pscustomobject]@{ Number = $p.Number; Process = $proc; StartedUtc = [DateTime]::UtcNow.ToString('o') }
        $script:patternStarts += [pscustomobject]@{ number = $p.Number; pid = $proc.Id; utc = [DateTime]::UtcNow.ToString('o') }
        return $proc
      }
      # The listeners come up with the core's capture sessions; a publisher that finds no listener exits and is started again.
      $live = @{}; $restarts = @{}
      foreach ($p in $patterns) { $live[$p.Number] = & $startPattern $p; $restarts[$p.Number] = 0 }
      $deadline = [DateTime]::UtcNow.AddSeconds(90)
      do {
        $devices = @((Get-TnEnvelope).snapshot.captureDevices)
        $pending = @()
        foreach ($p in $patterns) {
          $d = @($devices | Where-Object { [string]$_.id -eq $p.DeviceId }) | Select-Object -First 1
          $p.Online = if ($d -and $d.signalPresent -eq $true) { 'yes' } elseif ($d) { "no signal ($($d.connectionState))" } else { 'not in the core' }
          if ($p.Online -ne 'yes') { $pending += $p }
          if ($live[$p.Number].HasExited -and $restarts[$p.Number] -lt 20) { $restarts[$p.Number]++; $live[$p.Number] = & $startPattern $p }
        }
        if (-not $pending.Count) { break }
        Start-Sleep -Seconds 2
      } while ([DateTime]::UtcNow -lt $deadline)
      Write-DrillJsonFile -Path (Join-Path $patternDir 'publishers.json') -Value ([ordered]@{ ffmpeg = $patternFfmpeg; starts = @($script:patternStarts)
          patterns = @($patterns | ForEach-Object { [ordered]@{ name = $_.Name; slot = $_.Slot; sourceId = $_.SourceId; url = $_.Url; online = $_.Online } }) })
      $offline = @($patterns | Where-Object { $_.Online -ne 'yes' })
      if ($offline.Count) { Add-TnStep 'test patterns online' 'FAIL' ("$($offline.Count) of $($patterns.Count) test pattern(s) have no signal after 90 s: " + (($offline | ForEach-Object { "$($_.Name) $($_.Online)" }) -join '; ')) }
      else { Add-TnStep 'test patterns online' 'PASS' "$($patterns.Count) moving test pattern(s) received by the core with signal" }
    }

    # ------------------------------------------------------------ the upgrade, live
    $launchLog = Join-Path $isolatedProfile.AppDataRoot 'launch.log'
    $null = Wait-TnUntil 90 { (Get-TnUpgradeDecision (Read-TnSharedText $launchLog)).SoloNamesRan }
    $tied = $false
    $null = Wait-TnUntil 20 { $script:upgradedDocument = [IO.File]::ReadAllText($isolatedProfile.GraphicsDocument) | ConvertFrom-Json; $script:tied = Test-TnSceneTied -Document $script:upgradedDocument -SceneId $SceneId; $script:tied }
    if (-not $script:upgradedDocument) { $script:upgradedDocument = [IO.File]::ReadAllText($isolatedProfile.GraphicsDocument) | ConvertFrom-Json }
    $upgrade = Get-TnUpgradeDecision (Read-TnSharedText $launchLog)
    $script:context.upgrade = $upgrade
    [IO.File]::WriteAllLines((Join-Path $Out 'upgrade-decision.txt'), [string[]]@($upgrade.Lines), [Text.UTF8Encoding]::new($false))
    $upgradedRow = Get-TnTileNamesRow -Document $script:upgradedDocument
    $tieText = if ($upgradedRow -and $upgradedRow.PSObject.Properties['sceneTies'] -and $upgradedRow.sceneTies) { "$($upgradedRow.sceneTies.mode) [" + ((@($upgradedRow.sceneTies.scenes) | ForEach-Object { $_.sceneName }) -join ', ') + ']' } else { 'no ties' }
    $upgradeProblems = @()
    if (-not $upgrade.SoloNamesRan) { $upgradeProblems += 'no "graphics: solo names:" line in launch.log within 90 s' }
    if (@($upgrade.Problems).Count) { $upgradeProblems += 'launch.log reports: ' + (@($upgrade.Problems) -join ' / ') }
    if (-not $script:tied) { $upgradeProblems += "the upgraded show does not enter Tile names on a cut into '$($scene.Name)' (Tile names ties: $tieText)" }
    if ($upgradeProblems.Count) { Add-TnStep 'upgrade' 'FAIL' ($upgradeProblems -join '; ') } else { Add-TnStep 'upgrade' 'PASS' "$(@($upgrade.Lines).Count) upgrade line(s) logged; Tile names ties: $tieText (names on for '$($scene.Name)')" }

    # ------------------------------------------------------------ the meeting
    $joinRefused = $null
    try { $null = Invoke-TnAction 'zoom.join' @($MeetingUrl) } catch { $joinRefused = $_.Exception.Message }
    if ($joinRefused) { Add-TnStep 'join' 'FAIL' "zoom.join refused ($joinRefused). $(if ($n = Get-DrillZoomSignInNeeded -Path $zoomTokenPath) { $n })"; throw 'The meeting join was refused.' }
    if (-not (Wait-TnUntil 120 { (Get-TnEnvelope).snapshot.meetingState -eq 'in_meeting' })) { Add-TnStep 'join' 'FAIL' 'not in the meeting within 120 s'; throw 'Meeting join timed out.' }
    Add-TnStep 'join' 'PASS' 'in the CVP Soak test meeting with the drill''s own Zoom sign-in'
    $null = Invoke-TnAction 'transport.engine.set' @($true)
    $ParticipantWaitSeconds = Get-TnParticipantWaitSeconds -Requested $ParticipantWaitSeconds -Explicit $PSBoundParameters.ContainsKey('ParticipantWaitSeconds') -PatternCount $patterns.Count
    Write-TnLog "Waiting up to $ParticipantWaitSeconds s for $MinimumEligible camera-on participant(s) other than the drill$(if ($patterns.Count) { ' (optional: test patterns fill the wall)' })"
    $people = @(); $lastLog = [DateTime]::MinValue
    $null = Wait-TnUntil $ParticipantWaitSeconds {
      $script:people = @(Get-TnPeople (Get-TnEnvelope).snapshot)
      $eligibleNow = @(Get-TnEligiblePeople $script:people).Count
      if (([DateTime]::UtcNow - $script:lastLog).TotalSeconds -ge 15) { $script:lastLog = [DateTime]::UtcNow; Write-TnLog "In the meeting: $($script:people.Count) participant(s), $eligibleNow eligible" }
      $eligibleNow -ge $MinimumEligible
    }
    if ($ZoomSceneBotRoster) {
      $allowedBots = @((Get-Content -Raw -LiteralPath $ZoomSceneBotRoster | ConvertFrom-Json) | Where-Object { !$_.isMe -and $_.videoOn } | ForEach-Object { $_.name })
      Assert-ZoomDrillBots $script:people $allowedBots
    }
    $script:context.people = $script:people
    Write-DrillJsonFile -Path (Join-Path $Out 'people.json') -Value @($script:people)
    $eligible = @(Get-TnEligiblePeople $script:people)
    $participants = Get-TnParticipantsOutcome -Eligible $eligible -MinimumEligible $MinimumEligible -PatternCount $patterns.Count -WaitSeconds $ParticipantWaitSeconds -InMeeting $script:people.Count
    $script:context.zoomPathExercised = $participants.ZoomPathExercised
    if ($participants.Step) { Add-TnStep 'participants' $participants.Step.Result $participants.Step.Detail }
    else { Write-TnLog "Participants: $($script:TnNoZoomPersonSentence) ($($script:people.Count) in the meeting after $ParticipantWaitSeconds s); the names steps are judged on the test-pattern tiles" }

    # ------------------------------------------------------------ NDI Program, for the screenshots
    $null = Invoke-TnAction 'transport.ndi.set' @($true)
    $programName = $null
    if (-not (Wait-TnUntil 20 { $script:programName = Get-DrillNdiProgramName (Get-TnEnvelope).snapshot 'ndi'; [bool]$script:programName })) { throw 'The NDI Program sender did not appear in the snapshot within 20 s' }
    $ndiSource = $null; $found = @()
    for ($attempt = 0; $attempt -lt 5 -and -not $ndiSource; $attempt++) {
      $ErrorActionPreference = 'Continue'; $listing = & $python (Join-Path $PSScriptRoot 'ndi-find.py') --runtime $ndiRuntime --seconds 5 2>$null | Out-String; $ErrorActionPreference = 'Stop'
      try { $found = @(($listing | ConvertFrom-Json).PSObject.Properties | ForEach-Object { [string]$_.Name }) } catch { $found = @() }
      try { $ndiSource = Select-DrillNdiSourceName -Found $found -ProgramName $script:programName -Machine $env:COMPUTERNAME } catch { $ndiSource = $null }
    }
    if (-not $ndiSource) { throw ("NDI source '$($script:programName)' not found after 5 searches (found: " + $(if ($found.Count) { $found -join ', ' } else { 'none' }) + ')') }
    Write-TnLog "Screenshots from NDI Program '$ndiSource'"
    $null = New-Item -ItemType Directory -Path (Join-Path $Out 'screenshots'), (Join-Path $Out 'steps') -Force
    $script:shotIndex = 0
    $capture = {
      param([string]$Name)
      if ($ZoomSceneBotRoster) { Assert-ZoomDrillBots @(Get-TnPeople (Get-TnEnvelope).snapshot) $allowedBots }
      $stem = '{0:D2}-{1}' -f $script:shotIndex, $Name; $script:shotIndex++
      $relative = "screenshots\$stem.png"
      $ErrorActionPreference = 'Continue'
      $json = & $python (Join-Path $PSScriptRoot 'ndi-snapshot.py') --source $ndiSource --out (Join-Path $Out $relative) --settle $script:TnStepSettleSeconds --timeout 15 --runtime $ndiRuntime 2>$null | Out-String
      $ErrorActionPreference = 'Stop'
      $shot = $null; try { $shot = $json | ConvertFrom-Json } catch { $shot = [pscustomobject]@{ error = "ndi-snapshot.py printed no JSON: $json"; maxLuma = $null } }
      $e = Get-TnEnvelope; $state = Get-TnState
      $plates = @(Add-TnPlateKinds -Plates @(Get-TnPlates $e.snapshot $rowId) -PatternSourceIds @($patterns | ForEach-Object { $_.SourceId }))
      $peopleNow = @(Get-TnPeople $e.snapshot)
      # Tiles that can be named: camera-on Zoom people (not the drill) plus the test patterns that have signal.
      $zoomEligible = @(Get-TnEligiblePeople $peopleNow).Count
      $patternsOnline = @($patterns | Where-Object { $_.Online -eq 'yes' }).Count
      $line = [ordered]@{ step = $stem; utc = [DateTime]::UtcNow.ToString('o'); programSceneId = [string]$state.nativeActiveSceneId
        programBlackout = $e.snapshot.programBlackout; programBlackoutOpacity = $e.snapshot.programBlackoutOpacity
        eligible = $zoomEligible + $patternsOnline; eligibleZoomPeople = $zoomEligible; eligibleTestPatterns = $patternsOnline
        people = $peopleNow; plates = $plates; screenshot = $shot }
      Add-Content -LiteralPath (Join-Path $Out 'tile-plates.ndjson') -Value ($line | ConvertTo-Json -Depth 8 -Compress) -Encoding UTF8
      $e.snapshot.graphics | ConvertTo-Json -Depth 30 -Compress | Set-Content -LiteralPath (Join-Path $Out "steps\$stem.graphics.json") -Encoding UTF8
      [pscustomobject]@{ Snapshot = $e.snapshot; State = $state; Plates = $plates; Eligible = $line.eligible; Shot = $shot
        Screenshot = $(if ($shot -and $shot.png) { $relative } else { $null }) }
    }
    $waitPlates = {
      param([string]$Expect, [double]$Seconds)
      $null = Wait-TnUntil $Seconds {
        $drawnNow = @(Get-TnPlates (Get-TnEnvelope).snapshot $rowId | Where-Object { $_.drawn }).Count
        if ($Expect -eq 'shown') { $drawnNow -gt 0 } else { $drawnNow -eq 0 }
      }
    }
    $judge = {
      param([string]$Name, [string]$Expect, $Captured, [string]$Prefix = '')
      $v = Get-TnPlatesVerdict -Plates $Captured.Plates -Expect $Expect -EligibleCount $Captured.Eligible
      $shotNote = if ($Captured.Screenshot) { '' } else { " (no screenshot: $($Captured.Shot.error))" }
      $result = if (-not $Captured.Screenshot -and $v.Result -eq 'PASS') { 'FAIL' } else { $v.Result }
      Add-TnStep $Name $result ($Prefix + $v.Detail + $shotNote) $Captured.Screenshot
    }
    $baseline = & $capture 'before-cut'
    $script:context.notes += "Baseline before the cut: $($baseline.Screenshot) (Program scene '$($baseline.State.nativeActiveSceneId)')."

    if ($ZoomSceneBotRoster) {
      Test-ZoomDrillScene -Allowed $allowedBots -Capture $capture
    }

    # ------------------------------------------------------------ the owner's steps
    $action = $null
    # 1. Cut to the Tiles scene: Preview, then Take.
    try {
      $null = Invoke-TnAction 'scene.select' @($SceneId)
      if (-not (Wait-TnUntil 15 { $s = Get-TnState; $s.canTake -or $s.nativeActiveSceneId -eq $SceneId })) { throw 'Take did not become available within 15 s' }
      if ((Get-TnState).nativeActiveSceneId -ne $SceneId) { $null = Invoke-TnAction 'transport.take' @() }
      $onProgram = Wait-TnUntil 20 { (Get-TnState).nativeActiveSceneId -eq $SceneId }
      Start-Sleep -Milliseconds 1500   # the wall's 750 ms layout animation
      & $waitPlates 'shown' 20
      $c = & $capture 'cut'
      if (-not $onProgram) { Add-TnStep 'cut to the Tiles scene' 'FAIL' "Program is '$($c.State.nativeActiveSceneId)', not '$SceneId', 20 s after Take" $c.Screenshot }
      else { & $judge 'cut to the Tiles scene (names follow the cut)' 'shown' $c "'$($scene.Name)' on Program; " }
    } catch { Add-TnStep 'cut to the Tiles scene' 'FAIL' $_.Exception.Message }

    # 2-3. Tile names is a toggle (coordinator ruling 2026-12-03): with names up from the cut, the first press must hide them and
    # the second must bring them back. The state before each press goes into the step's detail, so the owner sees what each did.
    foreach ($press in @(@('press-1-hide', 'hidden', 'press Tile names (1st: hides)'), @('press-2-show', 'shown', 'press Tile names (2nd: shows again)'))) {
      try {
        $before = @(Get-TnPlates (Get-TnEnvelope).snapshot $rowId)
        $prefix = "before the press: $(Format-TnPlatesState $before); "
        $null = Invoke-TnAction 'graphics.row.toggle' @($rowId)
        & $waitPlates $press[1] $(if ($press[1] -eq 'shown') { 20 } else { $script:TnStepWaitSeconds })
        $c = & $capture $press[0]
        & $judge $press[2] $press[1] $c $prefix
      } catch { Add-TnStep $press[2] 'FAIL' $_.Exception.Message }
    }

    # 4-5. Names off and on for the scene on Program (live switch).
    foreach ($pair in @(@('names-off', $false, 'hidden', 'names off (Name people on screen, live)'), @('names-on', $true, 'shown', 'names on (Name people on screen, live)'))) {
      try {
        $null = Invoke-TnAction 'scene.tiles.names.set' @($pair[1])
        & $waitPlates $pair[2] $script:TnStepWaitSeconds
        $c = & $capture $pair[0]
        & $judge $pair[3] $pair[2] $c
      } catch { Add-TnStep $pair[3] 'FAIL' $_.Exception.Message }
    }

    # 6. Fade to black over everything, tile names included.
    try {
      $drawnBefore = @(Get-TnPlates (Get-TnEnvelope).snapshot $rowId | Where-Object { $_.drawn }).Count
      $null = Invoke-TnAction 'transport.ftb.set' @($true)
      $null = Wait-TnUntil $script:TnStepWaitSeconds { $s = (Get-TnEnvelope).snapshot; $s.programBlackout -eq $true -and [double]$s.programBlackoutOpacity -ge 1 }
      Start-Sleep -Milliseconds 500
      $c = & $capture 'ftb-on'
      $v = Get-TnFtbVerdict -Snapshot $c.Snapshot -Shot $c.Shot -PlatesDrawnBefore $drawnBefore
      Add-TnStep 'Fade to black (over the tile names)' $v.Result $v.Detail $c.Screenshot
    } catch { Add-TnStep 'Fade to black (over the tile names)' 'FAIL' $_.Exception.Message }

    # 7. Fade to black off: the picture and the names return.
    try {
      $null = Invoke-TnAction 'transport.ftb.set' @($false)
      $null = Wait-TnUntil $script:TnStepWaitSeconds { $s = (Get-TnEnvelope).snapshot; $s.programBlackout -eq $false -and [double]$s.programBlackoutOpacity -le 0 }
      & $waitPlates 'shown' $script:TnStepWaitSeconds
      $c = & $capture 'ftb-off'
      if ($c.Snapshot.programBlackout -ne $false -or [double]$c.Snapshot.programBlackoutOpacity -gt 0) { Add-TnStep 'Fade to black off' 'FAIL' "blackout still on (opacity $($c.Snapshot.programBlackoutOpacity))" $c.Screenshot }
      else { & $judge 'Fade to black off (names return)' 'shown' $c 'Program back; ' }
    } catch { Add-TnStep 'Fade to black off' 'FAIL' $_.Exception.Message }
  }
} catch {
  $script:failure = $_.Exception.Message
  Write-TnLog "RUN STOPPED: $($script:failure)"
  if (-not @($script:steps | Where-Object { $_.result -eq 'FAIL' }).Count) { Add-TnStep 'run' 'FAIL' $script:failure }
} finally {
  # The test-pattern publishers: only the PIDs this script started, on every exit path (before the app closes, so the listeners
  # see an orderly disconnect).
  Stop-TnPatternProcesses
  if ($app -and -not $app.HasExited) {
    $stopProblems = @()
    foreach ($a in @(@('transport.ftb.set', $false), @('transport.ndi.set', $false), @('transport.engine.set', $false))) {
      try { $null = Invoke-TnAction $a[0] @($a[1]) } catch { $stopProblems += "$($a[0]) failed: $($_.Exception.Message)" }
    }
    try { if ((Get-TnEnvelope).snapshot.meetingState -eq 'in_meeting') { $null = Invoke-TnAction 'zoom.leave' @() } } catch { $stopProblems += 'zoom.leave failed' }
    $script:closeReasons = @('not evaluated')
    $safe = Wait-TnUntil 60 { $script:closeReasons = @(Test-DrillSafeToClose (Get-TnState) (Get-TnEnvelope).snapshot); $script:closeReasons.Count -eq 0 }
    if ($safe) { $null = $app.CloseMainWindow(); $null = $app.WaitForExit(45000) }
    else { Write-TnLog ('NOT sending WM_CLOSE: ' + ($script:closeReasons -join '; ')) }
    if ($stopProblems.Count) { Write-TnLog ('Stop problems: ' + ($stopProblems -join '; ')) }
    if (-not $app.HasExited) { Write-TnLog 'Waiting up to 10 min for the app to exit (close it yourself if it asked a question)'; $null = $app.WaitForExit(600000) }
  }
  if ($crashListed) {
    $crashChanges = @(Compare-DrillFolderListing -Before $crashBefore -After @(Get-DrillFolderListing -Path $ownerCrashFolder))
    $script:crashCheck = [ordered]@{ folder = $ownerCrashFolder; unchanged = ($crashChanges.Count -eq 0); changes = $crashChanges; appExited = (-not $app -or $app.HasExited) }
    if ($crashChanges.Count) { Write-TnLog ('!!! OWNER CRASHES FOLDER CHANGED during the run (nothing deleted): ' + ($crashChanges -join '; ')); $script:context.notes += 'A crash dump from this run is in the owner''s crashes folder (nothing deleted): ' + ($crashChanges -join '; ') }
  }
  if ($ownerBefore) {
    $script:ownerChanges = @(Compare-TnOwnerStamps -Before $ownerBefore -After (Get-TnOwnerStamps -Plan $plan -OwnerApp $ownerPaths.App))
    $script:ownerChecked = $true
    if ($script:ownerChanges.Count) {
      Write-TnLog ('!!! OWNER FILES CHANGED during the run (nothing restored): ' + ($script:ownerChanges -join '; '))
      Write-Host "!!! The owner's files changed during the run: $($script:ownerChanges -join '; ')" -ForegroundColor Red
    } else { Write-TnLog "Owner files unchanged ($($ownerBefore.Count) hashed before and after)" }
  }
  Save-TnResult
  Write-TnLog "Overall: $($script:overall) (summary.md)"
}
if ($script:overall -eq 'PASS') { exit 0 }
exit 1
