<#
.SYNOPSIS
  Pack motion demo reel (#1420 Task 17, spec 7.6): one Program recording per graphics pack, recorded from the real WinUI app.

.DESCRIPTION
  For EACH pack the script launches the Release WinUI shell (a worktree publish folder, never the installed app) on its own
  fresh, isolated profile under -Out\profiles\<pack>, with the synthetic Zoom engine (COREVIDEO_ZOOM_ENGINE_PATH +
  COREVIDEO_SYNTHETIC_ZOOM_JOIN=1, nothing swapped) and -Participants fake participants, records, and closes it with WM_CLOSE.
  A fresh app per pack means no instance, row or Tile names look of a previous pack can reach the next reel (the 2026-12-16
  run kept one app for all nine packs, and removed rows left their instances behind: the oh2 run listed news-signal's lower
  third and ticker). Each reel also checks it: every playlist instance in the final snapshot must be on its own pack's
  templates, or the pack fails ("foreign instances").
  Everything is driven through the control API at 127.0.0.1:8011; there is no mouse or keyboard input injection.

  Isolation: LOCALAPPDATA, APPDATA, COREVIDEO_BROWSER_PROFILE_DIR, COREVIDEO_APP_DATA_DIR and COREVIDEO_OUTPUT_PREFS_DIR all point
  under the pack's profile, so nothing is written under the owner's %LOCALAPPDATA%\CoreVideoPro. A metadata-only listing
  (relative path, size, last-write time) of that folder is taken before and after the whole run and the run fails if it
  changed. The script refuses to start (and refuses each launch) while any CoreVideo Pro process (installed or not) is
  running, and never stops one it did not start.

  Show: two Tiles scenes made with scene.dynamicGallery.create, a 2-up wall (every member but the first two excluded) and a
  wall of every participant (9-up with 9 participants). Rows on the pack's own templates are written with
  graphics.playlist.row.set: the lower third (one line, the reel's "Avery Quinn"), the Q&A on the ohg.question feed, played twice
  (a one-line question and a long one, -LongQuestion), and the crawl; Tile names takes the show's pack, as the shell decides it.
  Rows play with no Motion set, i.e. Pack motion (or, for a template with authored layer motion such as Office Hours', its own).

  Per pack, one recording (transport.record.set) holding, in order:
    Tile names in and out on the 2-up wall; a cut to the 9-up wall; Tile names in and out there; then over the 9-up wall the
    lower third, the short Q&A, the long Q&A and the crawl, each in, held, and out (graphics.row.toggle show / hide).
  A pack with no lower third or crawl template skips that segment and the result says so. Each file is copied to
  -Out\<pack>.mp4 and judged with recording-pixel-verdict.py (COREVIDEO_QA_PROGRAM_COUNTER=1 paints the QA counter in the top
  and bottom pixel rows of Program for that): no frame dropped, repeated or reordered.

.EXAMPLE
  powershell -NoProfile -ExecutionPolicy Bypass -File scripts\qa\pack-motion-reel.ps1 -Out D:\dev\_qa\pack-motion-reel
#>
param(
  [string]$Out = 'D:\dev\_qa\pack-motion-reel',
  [string]$AppExe,
  [string]$Packs,
  [string[]]$PackIds = @('corporate-clarity', 'esports-neon', 'minimal-line', 'news-signal', 'oh2', 'sports-kinetic', 'studio-hour', 'talk-studio', 'worship-grace'),
  [int]$Participants = 9,
  [double]$HoldSeconds = 2.5,
  [double]$CrawlHoldSeconds = 5,
  [double]$GapSeconds = 1.5,
  [string]$ShortQuestion = 'How do you plan the opening shot?',
  [string]$LongQuestion = 'We run a weekly two-hour call-in show with four remote guests on unreliable home connections; when one of them drops mid-answer, what is your routine for covering the gap on air without the audience noticing, and how do you rehearse it?',
  [string]$Python = 'python'
)
$ErrorActionPreference = 'Stop'
# powershell -File passes "-PackIds a,b" as one string: accept commas as well as an array.
$PackIds = @($PackIds | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
$repo = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
if (-not $AppExe) { $AppExe = Join-Path $repo 'native-shell\CoreVideoPro.WinUI\bin\Release\net9.0-windows10.0.19041.0\win-x64\publish\CoreVideoPro.WinUI.exe' }
if (-not $Packs) { $Packs = Join-Path $repo 'native\resources\graphics-packs' }
if (-not (Test-Path -LiteralPath $AppExe)) { throw "Publish the Release shell first (scripts\launch-native.ps1 publishes it): $AppExe is missing." }
$appDir = Split-Path -Parent $AppExe
$fake = Join-Path $appDir 'corevideo-zoom-engine-fake.exe'
$core = Join-Path $appDir 'corevideo-native.exe'
foreach ($f in @($fake, $core)) { if (-not (Test-Path -LiteralPath $f)) { throw "Stage the native core beside the shell: $f is missing." } }
$api = 'http://127.0.0.1:8011'

function Get-CoreVideoProcesses { @(Get-Process | Where-Object { $_.ProcessName -match '^(CoreVideoPro\.WinUI|corevideo-native|corevideo-zoom-engine.*)$' }) }
function Assert-NoCoreVideo([string]$When) {
  $running = Get-CoreVideoProcesses
  if ($running.Count -gt 0) {
    throw ("CoreVideo Pro is running {0} ({1}). This script never stops a CoreVideo Pro it did not start; close it and run again." -f $When, (($running | ForEach-Object { "$($_.ProcessName) $($_.Id)" }) -join ', '))
  }
}
Assert-NoCoreVideo 'before the run'

$ownerRoot = Join-Path $env:LOCALAPPDATA 'CoreVideoPro'
function OwnerListing {
  if (-not (Test-Path -LiteralPath $ownerRoot)) { return @() }
  @(Get-ChildItem -LiteralPath $ownerRoot -Recurse -Force -File -ErrorAction SilentlyContinue | Sort-Object FullName | ForEach-Object {
      '{0}|{1}|{2}' -f $_.FullName.Substring($ownerRoot.Length).TrimStart('\'), $_.Length, $_.LastWriteTimeUtc.ToString('o') })
}
$ownerBefore = OwnerListing
New-Item -ItemType Directory -Force -Path $Out | Out-Null

function Invoke-Reel([string]$Action, [object[]]$Arguments = @()) {
  $body = @{ action = $Action; args = $Arguments } | ConvertTo-Json -Depth 8 -Compress
  try { $r = Invoke-RestMethod "$api/invoke" -Method Post -ContentType application/json -Body $body -TimeoutSec 60 }
  catch { throw "$Action failed: $($_.Exception.Message) $($_.ErrorDetails.Message)" }
  if (-not $r.ok) { throw "$Action refused: $($r.error)" }
  return $r
}
function Get-Core { (Invoke-RestMethod "$api/snapshot" -TimeoutSec 10).snapshot }
function Wait-Until([scriptblock]$Condition, [int]$Seconds, [string]$What) {
  $until = (Get-Date).AddSeconds($Seconds)
  while ((Get-Date) -lt $until) { try { if (& $Condition) { return } } catch { }; Start-Sleep -Milliseconds 250 }
  throw "Timed out after $Seconds s waiting for $What"
}
function Template([string]$Pack, [string]$Name) {
  $path = Join-Path $Packs "$Pack\templates\$Name.json"
  if (-not (Test-Path -LiteralPath $path)) { return $null }
  return ([IO.File]::ReadAllText($path) | ConvertFrom-Json)
}
function Field-Defaults($Template) {
  $f = [ordered]@{}
  foreach ($field in $Template.fields) { if ($null -ne $field.default) { $f[$field.id] = [string]$field.default } }
  return $f
}
function Set-Row([string]$Id, [string]$Name, $Template, $Fields, [string]$Feed = '') {
  $row = [ordered]@{ id = $Id; kind = 'title'; name = $Name; hotkey = ''; templateId = $Template.templateId; templateVersion = [int]$Template.templateVersion; fields = $Fields }
  if ($Feed) { $row.feed = $Feed }
  Invoke-Reel 'graphics.playlist.row.set' @(($row | ConvertTo-Json -Depth 5 -Compress)) | Out-Null
}

# One pack: a fresh profile and app, the show, the recording, WM_CLOSE. Returns the result row; throws on a run error.
function Invoke-PackReel([string]$Pack) {
  Assert-NoCoreVideo "before the $Pack reel"
  $profileRoot = Join-Path $Out "profiles\$Pack"
  if (Test-Path -LiteralPath $profileRoot) { Remove-Item -LiteralPath $profileRoot -Recurse -Force }
  $p = [ordered]@{ local = "$profileRoot\Local"; roam = "$profileRoot\Roaming"; web = "$profileRoot\WebView"; app = "$profileRoot\appdata"; prefs = "$profileRoot\prefs"; rec = "$profileRoot\recordings" }
  foreach ($dir in $p.Values) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
  [ordered]@{ RecordingTargetFolder = $p.rec; RecordingFilenamePrefix = 'reel' } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $p.prefs 'production-output-preferences.json') -Encoding utf8
  $launchEnv = [ordered]@{
    LOCALAPPDATA = $p.local; APPDATA = $p.roam; COREVIDEO_BROWSER_PROFILE_DIR = $p.web
    COREVIDEO_APP_DATA_DIR = $p.app; COREVIDEO_OUTPUT_PREFS_DIR = $p.prefs
    COREVIDEO_ZOOM_ENGINE_PATH = $fake; COREVIDEO_SYNTHETIC_ZOOM_JOIN = '1'
    COREVIDEO_FAKE_ENGINE_PARTICIPANTS = [string]$Participants; COREVIDEO_FAKE_NO_CHURN = '1'
    COREVIDEO_GRAPHICS_PACKS_DIR = $Packs; COREVIDEO_QA_PROGRAM_COUNTER = '1'
  }
  $saved = @{}
  foreach ($k in $launchEnv.Keys) { $saved[$k] = [Environment]::GetEnvironmentVariable($k, 'Process'); [Environment]::SetEnvironmentVariable($k, [string]$launchEnv[$k], 'Process') }
  try { $app = Start-Process -FilePath $AppExe -PassThru }
  finally { foreach ($k in $launchEnv.Keys) { [Environment]::SetEnvironmentVariable($k, $saved[$k], 'Process') } }
  $closeFailure = $null
  try {
    Wait-Until { (Invoke-RestMethod "$api/snapshot" -TimeoutSec 3).available } 90 'the control API'
    Invoke-Reel 'zoom.join' @('1234567890', 'Pack motion reel') | Out-Null
    Wait-Until { @((Get-Core).graphics.sources).Count -ge 2 } 60 'fake participants'
    Invoke-Reel 'scene.dynamicGallery.create' | Out-Null
    $all = (Invoke-Reel 'scene.list').data.previewSceneId
    Invoke-Reel 'scene.dynamicGallery.create' | Out-Null
    $two = (Invoke-Reel 'scene.list').data.previewSceneId
    foreach ($m in 3..$Participants) { Invoke-Reel 'scene.tiles.exclusion.set' @(('zoom:{0}' -f (100 + $m)), $true) | Out-Null }

    $lt = Template $Pack 'lower-third'; $qa = Template $Pack 'qa-question'
    $crawl = Template $Pack 'crawl'; if (-not $crawl) { $crawl = Template $Pack 'ticker' }
    $segments = [ordered]@{ tileNames2 = $true; tileNames9 = $true; lowerThird = [bool]$lt; qaShort = [bool]$qa; qaLong = [bool]$qa; crawl = [bool]$crawl }
    if ($lt) {
      $fields = Field-Defaults $lt; $fields['name'] = 'Avery Quinn'; if ($fields.Contains('title')) { $fields['title'] = 'Head of Production' }
      Set-Row 'reel-lower' 'Lower third' $lt $fields
    }
    # One Q&A row (a playlist holds one row per feed): its question is rewritten between the short and the long play.
    $qaFields = {
      param([string]$Text)
      $fields = Field-Defaults $qa; $fields['name'] = $Text
      if ($fields.Contains('asker')) { $fields['asker'] = 'Avery Quinn' }
      if ($fields.Contains('title')) { $fields['title'] = 'from Avery Quinn' }
      return $fields
    }
    if ($qa) { Set-Row 'reel-qa' 'Q&A' $qa (& $qaFields $ShortQuestion) 'ohg.question' }
    if ($crawl) { Set-Row 'reel-crawl' 'Crawl' $crawl (Field-Defaults $crawl) }

    # Start on the 2-up wall with the names down.
    Invoke-Reel 'scene.select' @($two) | Out-Null
    if ((Get-Core).onAirSceneId -ne $two) { Invoke-Reel 'transport.take' | Out-Null; Wait-Until { (Get-Core).onAirSceneId -eq $two } 15 'the 2-up wall on Program' }
    Invoke-Reel 'scene.select' @($all) | Out-Null
    Invoke-Reel 'graphics.row.toggle' @('tile-names', '', 'hide') | Out-Null
    Start-Sleep -Seconds 2
    Invoke-Reel 'transport.record.set' @($true) | Out-Null
    Wait-Until { (Get-Core).recording.active } 20 'the recording'
    Start-Sleep -Seconds $GapSeconds
    $log = @()
    $step = {
      param($row, $hold)
      Invoke-Reel 'graphics.row.toggle' @($row, '', 'show') | Out-Null; Start-Sleep -Seconds $hold
      Invoke-Reel 'graphics.row.toggle' @($row, '', 'hide') | Out-Null; Start-Sleep -Seconds $GapSeconds
    }
    & $step 'tile-names' $HoldSeconds; $log += 'tile-names 2-up'
    Invoke-Reel 'transport.take' | Out-Null
    Wait-Until { (Get-Core).onAirSceneId -eq $all } 15 'the 9-up wall on Program'
    Start-Sleep -Seconds $GapSeconds
    & $step 'tile-names' $HoldSeconds; $log += 'tile-names 9-up'
    if ($lt) { & $step 'reel-lower' $HoldSeconds; $log += 'lower third' }
    if ($qa) {
      & $step 'reel-qa' $HoldSeconds; $log += 'Q&A short'
      Set-Row 'reel-qa' 'Q&A' $qa (& $qaFields $LongQuestion) 'ohg.question'
      & $step 'reel-qa' $HoldSeconds; $log += 'Q&A long'
    }
    if ($crawl) { & $step 'reel-crawl' $CrawlHoldSeconds; $log += 'crawl' }
    $snap = Get-Core
    $instances = @($snap.graphics.instances | Where-Object { $_.instanceId -like 'playlist-*' })
    $styles = @($instances | ForEach-Object { "$($_.templateId)@$($_.templateVersion):$($_.motionStyle)" } | Sort-Object -Unique)
    $foreign = @($instances | Where-Object { -not ([string]$_.templateId).StartsWith("$Pack-") } | ForEach-Object { "$($_.instanceId)=$($_.templateId)" })
    $warnings = @($snap.programFrame.warnings)
    Invoke-Reel 'transport.record.set' @($false) | Out-Null
    Wait-Until { -not (Get-Core).recording.active } 30 'the recording to stop'
    Start-Sleep -Seconds 3
    $file = @(Get-ChildItem -LiteralPath $p.rec -Recurse -Filter 'Program.mp4' | Sort-Object LastWriteTime | Select-Object -Last 1)
    if ($file.Count -eq 0) { throw "$Pack : no Program.mp4 was written" }
    $dest = Join-Path $Out "$Pack.mp4"
    Copy-Item -LiteralPath $file[0].FullName -Destination $dest -Force
    return [ordered]@{ pack = $Pack; file = $dest; source = $file[0].FullName; segments = $segments; played = $log; instances = $styles
      foreignInstances = $foreign; programWarningsAtEnd = $warnings }
  } finally {
    try { Invoke-Reel 'transport.record.set' @($false) | Out-Null } catch { }
    try { Invoke-Reel 'zoom.leave' | Out-Null } catch { }
    Start-Sleep -Seconds 2
    if ($app -and -not $app.HasExited) {
      [void]$app.CloseMainWindow()   # WM_CLOSE, never input injection
      if (-not $app.WaitForExit(60000)) { $closeFailure = "the app did not close within 60 s of WM_CLOSE (pid $($app.Id))" }
    }
    # The core and engine are the app's children; give them a moment to leave before the next pack's launch check.
    $until = (Get-Date).AddSeconds(30)
    while ((Get-CoreVideoProcesses).Count -gt 0 -and (Get-Date) -lt $until) { Start-Sleep -Milliseconds 500 }
    if ($closeFailure) { throw $closeFailure }
  }
}

$results = @()
$failures = @()
foreach ($pack in $PackIds) {
  try {
    $row = Invoke-PackReel $pack
    $verdictPath = Join-Path $Out "$pack.verdict.json"
    $verdictText = & $Python (Join-Path $repo 'scripts\qa\recording-pixel-verdict.py') $row.file --minimum-seconds 10 2>&1
    ($verdictText -join "`n") | Set-Content -LiteralPath $verdictPath -Encoding utf8
    $verdict = $null; try { $verdict = ($verdictText -join "`n") | ConvertFrom-Json } catch { }
    $passed = [bool]($verdict -and $verdict.recordedPixelContinuityPassed)
    if (-not $passed) { $failures += "$pack : recording-pixel-verdict did not pass ($verdictPath)" }
    if ($row.foreignInstances.Count -gt 0) { $failures += "$pack : foreign instances in its reel: $($row.foreignInstances -join ', ')" }
    $row.pixelVerdictPassed = $passed
    foreach ($k in 'decoded', 'missing', 'repeated', 'reordered', 'invalid') { $row[$k] = $(if ($verdict) { $verdict.$k } else { $null }) }
    $results += $row
    Write-Host ("{0}: {1} ({2}) pixel verdict {3}; instances {4}" -f $pack, $row.file, ($row.played -join ', '), $(if ($passed) { 'PASS' } else { 'FAIL' }), ($row.instances -join ' '))
  } catch {
    $failures += "$pack : run error: $($_.Exception.Message)"
    if ((Get-CoreVideoProcesses).Count -gt 0) { $failures += "stopping: a CoreVideo Pro process is still running after the $pack reel"; break }
  }
}
$ownerAfter = OwnerListing
$ownerChanges = @(Compare-Object -ReferenceObject $ownerBefore -DifferenceObject $ownerAfter -ErrorAction SilentlyContinue | ForEach-Object { '{0} {1}' -f $_.SideIndicator, $_.InputObject })
if ($ownerChanges.Count -gt 0) { $failures += "files under %LOCALAPPDATA%\CoreVideoPro changed: $($ownerChanges -join '; ')" }
$binaries = @($AppExe, $core, $fake) | ForEach-Object { [ordered]@{ path = $_; bytes = (Get-Item -LiteralPath $_).Length; sha256 = (Get-FileHash -LiteralPath $_ -Algorithm SHA256).Hash } }
[ordered]@{ passed = ($failures.Count -eq 0); binaries = $binaries; packsDir = $Packs; participants = $Participants; packs = $results; failures = $failures
  ownerData = [ordered]@{ filesBefore = $ownerBefore.Count; filesAfter = $ownerAfter.Count; changed = $ownerChanges; method = 'relative path, size, last-write time only' }
} | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $Out 'reel-result.json') -Encoding utf8
foreach ($line in $failures) { Write-Host "FAIL $line" }
if ($failures.Count -gt 0) { exit 1 }
exit 0
