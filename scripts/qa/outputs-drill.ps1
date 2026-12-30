<#
.SYNOPSIS
  The release-gate outputs drill (#443): record + ISO + stream + registered OS
  virtual camera against an already-installed CoreVideo Pro, judged per frame.

.DESCRIPTION
  Owner ruling 2026-10-22: outputs are the release gate. Program recording, every
  ISO, the registered OS virtual camera and the stream must deliver every frame
  exactly once over the run. On-screen Studio cells are NOT judged here.

  Turned from the one-off harness that passed the 2026-10-22 30-minute soak
  (artifacts/qualification-1008-25: Launch-InstalledShortcut, Prepare-LiveWorkload,
  Start-LocalSrtSink, Wait-Ready-Refreshed, Collect-Identity,
  Finalize-DeclaredInterval). The judging logic is the existing scripts/qa
  modules, unchanged; see outputs-drill-judge.py and docs/qa/outputs-drill.md.

  Safety: refuses if the app or its core is already running; drives the app only
  through the control API on 127.0.0.1:8011; streams only to a loopback SRT sink
  it starts itself; no SendKeys, no elevation, no PresentMon. Outputs are stopped
  and finalized before WM_CLOSE (the shell's close guard would otherwise prompt
  and activate its window).

  Owner data (final review I6, fix rounds 2 and 3, owner rule "probes and
  tests never touch real settings"): neither the drill nor the app it launches
  reads or writes the owner's settings, logs, meetings or Zoom sign-in in
  %LOCALAPPDATA%\CoreVideoPro. A meeting run (-RemoteIds) uses the drill's own
  Zoom sign-in (D:\CoreVideo-QA\drill-credentials\zoom-oauth.json by default,
  -ZoomCredentialFolder), created once with -SignInZoom and refreshed in place;
  without it a meeting run refuses before launch. The one exception the drill
  cannot redirect: a crash dump Windows writes during the run lands in the
  owner's crashes folder (the installer's WER LocalDumps), so the drill compares
  that folder's listing (metadata only) before and after and reports any change
  loudly in drill.json; it never deletes. It launches the app on a fresh profile
  in <Out>\profile, seeded from scripts\qa\outputs-drill-profile
  (New-DrillIsolatedProfile): LOCALAPPDATA, APPDATA and COREVIDEO_BROWSER_PROFILE_DIR
  point there for the core and its children, and the shell's own stores
  (COREVIDEO_APP_DATA_DIR: logs, recent meetings, crash watermark and folder,
  telemetry consent, update dismissal, OAuth relay, RTMP ingest,
  credentials; plus output preferences, Input roster, media bin, Sources
  workspace, Studio layout, graphics document and assets) are redirected by
  their overrides, because the
  .NET shell resolves its folders through the Known Folder API, which ignores
  LOCALAPPDATA. The launch is refused, before anything starts, when the
  installed shell lacks any of those overrides (an older build would fall back
  to the owner's profile) or a path would land outside the evidence folder.
  The patch (recording into the evidence folder, RTMP off, SRT to the loopback
  sink, ISO list, OH Framer off) is written into the isolated preferences, and
  no output starts unless the app is running on them. Zoom, the registered
  virtual camera and NDI use their real paths, which need no owner file. An
  output that cannot run isolated is NOT JUDGED with the reason; today every
  output runs isolated. With no webcam in a fresh profile, -WebcamSourceId (or
  -NoWebcam) is required.

  #935 (owner ruling D8): an ISO on the software encoder is a NOTE and its row
  passes on frame identity alone; Program on the software encoder stays a FAIL.
  -ProbeMaxSessions sets COREVIDEO_ENCODER_PROBE_MAX_SESSIONS for the launch
  (discovery depth only; it does not change probe semantics), which is how a
  software-ISO spill is forced on a GPU with spare sessions. Each second the
  collector also measures the core process CPU % and every software ISO's
  encode work per frame (measurement.json `encoderCost`, supplementary).

  -GraphicsFtb (graphics 1.3.0 Task 6.5; owner ruling 2026-11-30 "the fade to
  black needs to be over everything"): before launch it writes
  <Out>\graphics\drill-show.json (a Title row on news-signal-lower-third reading
  "Outputs drill", plus a Tile names row) and points COREVIDEO_GRAPHICS_DOCUMENT_PATH
  and COREVIDEO_GRAPHICS_ASSET_ROOT at <Out>\graphics for the launch only, so the
  owner's graphics document is never read or written. It turns NDI output and
  the NDI graphics key on, captures both with ndi-receive.py (per-frame
  summaries, the key measured in the title's box), and after the settle runs:
  +10 s Show the title, +40 s FTB on, +70 s FTB off, +100 s Hide. Each action's
  wall time and frame numbers go to <Out>\graphics\intervals.json. NDI Program
  joins the per-frame identity judgment, and every output is judged under
  Fade to black by graphics-ftb-verdict.py (outputs-drill-judge.py).

  -ShowLatencyPresses N (#1716, with -GraphicsFtb; measurement only, never judged):
  after the measured interval and the NDI captures have ended (outputs still
  running, nothing judged sees them), N Show/Hide presses of the drill title.
  -ShowLatencyNewRevision saves the title row with its name alternating
  "Outputs drill." / "Outputs drill" before each Show, so every Show plays a new
  draft revision (its cue is prepared afresh, as after an edit); N must be even
  so the row ends as it started. Each press records the client time just before
  graphics.row.toggle, its round trip, and the core's programEntryTiming (the
  Show request's receipt, its first drawn Program frame and that frame's
  delivery, steady ms plus the receipt's UTC) to
  <Out>\graphics\show-latency.json with clickToDeliveredMs per press. The
  judged timeline and every capture are unchanged.

  CoreVideo account (platform phase 2, Task 12): a licence build (one that
  honours COREVIDEO_ACCOUNT_DIR) decides its licence at launch, so the drill runs
  it on its OWN signed-in account, -AccountFolder (default
  %LOCALAPPDATA%\CoreVideoPro-drill-account, outside any evidence folder),
  created once with -SignInCoreVideo (the isolated app opens; the owner approves
  the drill machine at manage.corevideo.io/activate; the app closes) and renewed
  in place by the app. The drill refuses an account folder equal to, inside or
  holding the owner's %LOCALAPPDATA%\CoreVideoPro, and a run without a usable
  account refuses before launch, naming the one-time step. COREVIDEO_PLATFORM_URL
  and COREVIDEO_ENROLMENT_TOKEN are cleared for the launch, never set. The
  account node at the start goes to account-start.json. On a licence build an
  enforcement other than the release gate's (native-shell\LicenceGate.props:
  'dormant' with the gate off, 'enforced' with it on) fails the run, and every output the owner
  ruled carries the mark is judged for the watermark the core reported
  (watermark-verdict.py: 'on' -> marked, 'off' -> clean): the recordings, ISO
  files and stream capture, NDI Program and the NDI key (-GraphicsFtb, sampled
  captures), and the vcam mapping read while the OS camera receives frames.
  licence-verdict.json names any output not judged; FAIL and NOT JUDGED both
  fail the run.

  -PlatformOutage none|hang|reset|503 (default none) starts
  platform-outage-proxy.mjs (a CONNECT proxy that tunnels only to
  manage.corevideo.io:443; TLS stays end to end) and points
  COREVIDEO_PLATFORM_HTTP_PROXY at it. When the measured interval starts the
  drill invokes account.renew once in pass mode (the control: it must renew);
  at minute 2 of the interval the proxy switches to the mode, and from then on
  the drill invokes account.renew every 60 s. Every renewal and its outcome
  (account.lastRenewal) goes to platform-outage\renewals.ndjson and the verdict
  to platform-outage\verdict.json: the control renewed, every outage renewal
  ended without renewing or signing out, and the running tier and the core's
  watermark never changed. Needs -Seconds 180 or more. A failed outage verdict
  fails the run.

  -TileNamesOwnerCopy (owner requirement 2026-12-03) is a separate mode, run by
  outputs-drill-tilenames.ps1: a worktree build's staged app folder (-InstallRoot,
  never the installed app) on a read-only COPY of the owner's show (the
  pre-upgrade graphics document, scenes, Show Inputs, names, the Tiles scene's
  background), hashed before and after, joins the CVP Soak test meeting with the
  drill's own Zoom sign-in and goes through the owner's Tile names steps with an
  NDI Program screenshot and a PASS / FAIL / NOT JUDGED per step (summary.md).
  -DryRun stops after the copy, hashes and isolation guard. No output is
  recorded or streamed and nothing is judged per frame in that mode.

.EXAMPLE
  powershell -NoProfile -ExecutionPolicy Bypass -File scripts\qa\outputs-drill.ps1 -Seconds 1800
#>
param(
  [string]$InstallRoot,
  [int]$Seconds = 1800,
  [string]$Out = (Join-Path 'D:\CoreVideo-QA\drills' (Get-Date -Format 'yyyyMMdd-HHmmss')),
  [string[]]$RemoteIds = @(),
  [string]$MeetingUrl,
  [string]$WebcamSourceId,
  [switch]$NoWebcam,
  [string]$MediaClip,
  [string]$CameraReceiver,
  [switch]$SkipStream,
  [switch]$SkipVirtualCamera,
  [int]$ProbeMaxSessions = 0,
  [switch]$GraphicsFtb,
  # #1716: Show/Hide presses before the measured interval, timed to the first delivered Program frame (needs -GraphicsFtb).
  [ValidateRange(0, 50)][int]$ShowLatencyPresses = 0,
  [switch]$ShowLatencyNewRevision,
  # Fix round 3: the drill's own Zoom sign-in (never the owner's). -SignInZoom opens the isolated app once so the
  # owner can sign the drill in to Zoom by hand; no output starts and nothing is judged.
  [switch]$SignInZoom,
  [string]$ZoomCredentialFolder = 'D:\CoreVideo-QA\drill-credentials',
  # The owner's Tile names steps on a copy of the owner's show (outputs-drill-tilenames.ps1); -DryRun only with it.
  [switch]$TileNamesOwnerCopy,
  [switch]$DryRun,
  [int]$FillWallWithTestPatterns = 0,
  # Task 12: the drill's own CoreVideo account (never the owner's) and the platform outage proxy.
  [switch]$SignInCoreVideo,
  # Default: %LOCALAPPDATA%\CoreVideoPro-drill-account (Get-DrillDefaultAccountFolder, set once the lib is loaded).
  [string]$AccountFolder,
  [ValidateSet('none', 'hang', 'reset', '503')][string]$PlatformOutage = 'none',
  # #1612 mismatch configurations: the canvas, the stream's and the recording's render sizes (default 1920x1080
  # each). Every output is judged at its own size, its counter scaled from the canvas, plus a Render sizes row.
  [ValidateSet('1280x720', '1920x1080', '2560x1440', '3840x2160')][string]$CanvasResolution,
  [ValidateSet('1280x720', '1920x1080', '2560x1440', '3840x2160')][string]$StreamRenderResolution,
  [ValidateSet('1280x720', '1920x1080', '2560x1440', '3840x2160')][string]$RecordingRenderResolution,
  # #1612: change the canvas live while every output runs (1080p <-> 4K at +60 s and back at +120 s of the
  # measured interval, through output.canvas.set). Each switch's counters and the time Program took to reach the
  # new size go to canvas-switches.json; outputs are decoded per frame across both canvas widths. Needs -Seconds 180+.
  [switch]$LiveCanvasChange,
  # #1674: with -LiveCanvasChange, stall the render thread this many ms (1-500) once at each switch
  # (COREVIDEO_QA_SWITCH_STALL_MS), so missed slots happen and the counted held-repeat path is proven live.
  [ValidateRange(0, 500)][int]$ForceSwitchStallMs = 0,
  # #1612: the stream codec for the render-size runs (the incident streamed HEVC GPU-direct) and its target bitrate.
  [ValidateSet('h264', 'hevc')][string]$StreamCodec,
  [double]$StreamMbps = 0
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'outputs-drill-lib.ps1')
if (-not $PSBoundParameters.ContainsKey('AccountFolder')) { $AccountFolder = Get-DrillDefaultAccountFolder -OwnerLocalAppData $env:LOCALAPPDATA }
if ($DryRun -and -not $TileNamesOwnerCopy) { throw '-DryRun is only used with -TileNamesOwnerCopy.' }
if ($SignInCoreVideo -and $SignInZoom) { throw 'Run -SignInZoom and -SignInCoreVideo separately.' }
if ($FillWallWithTestPatterns -and -not $TileNamesOwnerCopy) { throw '-FillWallWithTestPatterns is only used with -TileNamesOwnerCopy.' }
if ($TileNamesOwnerCopy) {
  # Its own flow end to end: none of the outputs drill's recording, ISO, stream or camera steps run.
  $tileNamesArgs = @{ ZoomCredentialFolder = $ZoomCredentialFolder; DryRun = $DryRun; FillWallWithTestPatterns = $FillWallWithTestPatterns }
  if ($PSBoundParameters.ContainsKey('Out')) { $tileNamesArgs.Out = $Out }
  if ($InstallRoot) { $tileNamesArgs.InstallRoot = $InstallRoot }
  if ($MeetingUrl) { $tileNamesArgs.MeetingUrl = $MeetingUrl }
  & (Join-Path $PSScriptRoot 'outputs-drill-tilenames.ps1') @tileNamesArgs
  exit $LASTEXITCODE
}
$repoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$api = 'http://127.0.0.1:8011'

function Invoke-DrillAction([string]$Action, [object[]]$Arguments = @()) { $null = Invoke-DrillQuery $Action $Arguments }
# Read actions (scene.list) answer { ok, data }; the caller reads .data.
function Invoke-DrillQuery([string]$Action, [object[]]$Arguments = @()) {
  $body = @{ action = $Action; args = $Arguments } | ConvertTo-Json -Depth 8 -Compress
  try {
    Invoke-RestMethod "$api/invoke" -Method Post -ContentType application/json -Body $body -TimeoutSec 30
  } catch {
    # Request arguments and server errors can both contain meeting credentials.
    # Evidence retains only the action and HTTP status, never arbitrary text.
    $status = 0
    try { $status = [int]$_.Exception.Response.StatusCode } catch { }
    # Preserve the old-app capability fallback without copying arbitrary errors.
    $unknownAction = $false
    if ($status -eq 400) {
      $detail = [string]$_.ErrorDetails.Message
      try { $reader = New-Object IO.StreamReader($_.Exception.Response.GetResponseStream()); $detail = $reader.ReadToEnd(); $reader.Dispose() } catch { }
      $unknownAction = $detail -match "Unknown action '"
    }
    throw (Format-DrillActionFailure -Action $Action -StatusCode $status -UnknownAction $unknownAction)
  }
}
function Get-DrillEnvelope { Invoke-RestMethod "$api/snapshot" -TimeoutSec 5 }
function Get-DrillState { Invoke-RestMethod "$api/state" -TimeoutSec 5 }
function Write-DrillJson($Value, [string]$Name, [int]$Depth = 8) {
  $Value | ConvertTo-Json -Depth $Depth | Set-Content -LiteralPath (Join-Path $Out $Name) -Encoding UTF8
}
function Write-DrillLog([string]$Message) {
  # The log is evidence, never a dependency: a reader holding drill.log open
  # (2026-10-28: a `tail -F` on it) made Add-Content throw a sharing violation
  # at "Outputs ready", and the throw inside `finally` left the app running on
  # patched preferences. Retry briefly, then keep going with the console line.
  $line = '[' + [DateTime]::UtcNow.ToString('o') + '] ' + $Message
  Write-Host $line
  for ($attempt = 0; $attempt -lt 20; $attempt++) {
    try { Add-Content -LiteralPath (Join-Path $Out 'drill.log') -Value $line -Encoding UTF8 -ErrorAction Stop; return }
    catch [System.IO.IOException] { Start-Sleep -Milliseconds 100 }
  }
  Write-Host "WARNING: drill.log could not be written (held open by another process?): $Message"
}
function Wait-DrillUntil([int]$Seconds, [scriptblock]$Condition) {
  $deadline = [DateTime]::UtcNow.AddSeconds($Seconds)
  do { try { if (& $Condition) { return $true } } catch { }; if ([DateTime]::UtcNow -gt $deadline) { return $false }; Start-Sleep -Milliseconds 500 } while ($true)
}
# -GraphicsFtb: one timeline action. Reads the frame number just before sending
# it, then polls the snapshot every 20 ms (5 s at most) for what
# New-DrillFtbIntervals needs; anything not seen stays absent, and the planner
# turns that into a plan problem (NOT JUDGED), never a guess.
# The snapshot's programBlackoutChangeFrame (the first Program frame rendered after the last FTB
# change), or $null on a core that does not publish it.
function Get-DrillBlackoutChangeFrame($Snapshot) {
  if ($Snapshot -and $Snapshot.PSObject.Properties['programBlackoutChangeFrame']) { return [long]$Snapshot.programBlackoutChangeFrame }
  return $null
}
# #1716 -ShowLatencyPresses: one Show/Hide press of the drill title, timed from the client's request (just before
# graphics.row.toggle) to the first Program frame the core delivered with the title drawn (programEntryTiming).
# clickToDeliveredMs puts the core's steady times on the client's clock through the Show request's receipt
# (requestReceivedUtcMs, the same machine's clock). Measurement only: nothing here is judged.
function Invoke-DrillShowLatencyPress([int]$Index, $Row) {
  $title = Get-DrillFtbInstance (Get-DrillEnvelope).snapshot $script:DrillFtbTitleRowId
  if ($title -and (Test-DrillFtbInstanceOnProgram $title)) { throw "Show latency press ${Index}: the drill title is already on Program." }
  $press = [ordered]@{ index = $Index }
  if ($Row) {
    # A new draft revision for this Show (its cue is prepared afresh, as after an edit): odd presses add a full stop.
    $Row.fields.name = 'Outputs drill' + $(if ($Index % 2) { '.' } else { '' })
    Invoke-DrillAction 'graphics.playlist.row.set' @(($Row | ConvertTo-Json -Depth 30 -Compress))
    $press.name = $Row.fields.name
  }
  $clickUtc = [DateTime]::UtcNow
  $press.clickUtc = $clickUtc.ToString('o')
  $requestClock = [Diagnostics.Stopwatch]::StartNew()
  Invoke-DrillAction 'graphics.row.toggle' @($script:DrillFtbTitleRowId, '', 'show')
  $press.requestMs = [Math]::Round($requestClock.Elapsed.TotalMilliseconds, 2)
  $deadline = [DateTime]::UtcNow.AddSeconds(5)
  do {
    $title = Get-DrillFtbInstance (Get-DrillEnvelope).snapshot $script:DrillFtbTitleRowId
    $timing = if ($title -and $title.PSObject.Properties['programEntryTiming']) { $title.programEntryTiming } else { $null }
    if ($timing -and [double]$timing.firstDrawDeliveredMs -gt 0) { break }
    Start-Sleep -Milliseconds 10
  } while ([DateTime]::UtcNow -lt $deadline)
  if ($timing -and [double]$timing.firstDrawDeliveredMs -gt 0) {
    $entry = [ordered]@{}
    foreach ($p in $timing.PSObject.Properties) { $entry[$p.Name] = $p.Value }
    $press.entryTiming = $entry
    $received = [double]$timing.requestReceivedMs
    $clickMs = ($clickUtc - [DateTime]::new(1970, 1, 1, 0, 0, 0, [DateTimeKind]::Utc)).TotalMilliseconds
    $press.clickToShowReceivedMs = [Math]::Round([double]$timing.requestReceivedUtcMs - $clickMs, 2)
    $press.showReceivedToRenderedMs = [Math]::Round([double]$timing.firstDrawRenderedMs - $received, 2)
    $press.showReceivedToDeliveredMs = [Math]::Round([double]$timing.firstDrawDeliveredMs - $received, 2)
    $press.clickToDeliveredMs = [Math]::Round($press.clickToShowReceivedMs + $press.showReceivedToDeliveredMs, 2)
  } else { $press.problem = 'no programEntryTiming with a delivered first frame within 5 s' }
  Invoke-DrillAction 'graphics.row.toggle' @($script:DrillFtbTitleRowId, '', 'hide')
  $deadline = [DateTime]::UtcNow.AddSeconds(5)
  do {
    $left = @((Get-DrillEnvelope).snapshot.graphics.instances | Where-Object { ([string]$_.instanceId).StartsWith('playlist-drill-') -and (Test-DrillFtbInstanceOnProgram $_) })
    if (-not $left.Count) { break }
    Start-Sleep -Milliseconds 50
  } while ([DateTime]::UtcNow -lt $deadline)
  if ($left.Count) { throw "Show latency press ${Index}: the drill title is still on Program 5 s after its Hide." }
  return $press
}

function Invoke-DrillShowLatencyPresses([int]$Count, [switch]$NewRevision) {
  $row = $null
  if ($NewRevision) {
    $document = Get-Content -Raw -Encoding UTF8 (Join-Path $Out 'graphics\drill-show.json') | ConvertFrom-Json
    $row = @($document.playlist | Where-Object { $_.id -eq $script:DrillFtbTitleRowId })[0]
    if (-not $row) { throw "the drill document has no $($script:DrillFtbTitleRowId) row" }
  }
  $presses = @()
  for ($i = 1; $i -le $Count; $i++) {
    $presses += Invoke-DrillShowLatencyPress $i $row
    Start-Sleep -Milliseconds 700   # the exit has ended; Program settles before the next press
  }
  $measured = @($presses | Where-Object { $_.Contains('clickToDeliveredMs') } | ForEach-Object { [double]$_.clickToDeliveredMs } | Sort-Object)
  $summary = [ordered]@{ presses = $Count; measured = $measured.Count; newRevisionEachShow = [bool]$NewRevision }
  if ($measured.Count) {
    $summary.clickToDeliveredMinMs = $measured[0]; $summary.clickToDeliveredMaxMs = $measured[-1]
    $summary.clickToDeliveredMedianMs = $measured[[int][Math]::Floor(($measured.Count - 1) / 2)]
    $summary.clickToDeliveredMeanMs = [Math]::Round(($measured | Measure-Object -Average).Average, 2)
  }
  Write-DrillJsonFile -Path (Join-Path $Out 'graphics\show-latency.json') -Value ([ordered]@{ summary = $summary; presses = $presses })
  Write-DrillLog ("Show latency (#1716): $($summary.measured) of $Count presses timed; click to first delivered frame " +
    $(if ($measured.Count) { "median $($summary.clickToDeliveredMedianMs) ms, min $($summary.clickToDeliveredMinMs), max $($summary.clickToDeliveredMaxMs)" } else { 'not measured' }) +
    ' (graphics\show-latency.json)')
}

function Invoke-DrillFtbStep([string]$Kind) {
  $before = (Get-DrillEnvelope).snapshot
  $obs = @{ utc = [DateTime]::UtcNow.ToString('o'); frameBefore = [long]$before.programFrame.frameNumber }
  switch ($Kind) {
    'show' { Invoke-DrillAction 'graphics.row.toggle' @($script:DrillFtbTitleRowId) }
    'ftbOn' { $changeBefore = Get-DrillBlackoutChangeFrame $before; Invoke-DrillAction 'transport.ftb.set' @($true) }
    'ftbOff' { $changeBefore = Get-DrillBlackoutChangeFrame $before; Invoke-DrillAction 'transport.ftb.set' @($false) }
    'hide' {
      # A toggle on a row that is not on Program would SHOW it; refuse instead.
      $titleBefore = Get-DrillFtbInstance $before $script:DrillFtbTitleRowId
      if (-not (Test-DrillFtbInstanceOnProgram $titleBefore)) { throw 'The drill title is not on Program at Hide time.' }
      # The exit its Program revision plays, as the core publishes it (sizes the Hide transition).
      if ($titleBefore.PSObject.Properties['programExitMs'] -and [double]$titleBefore.programExitMs -gt 0) { $obs.exitMs = [double]$titleBefore.programExitMs }
      # Latency evidence (Hide request -> exit drawn): how long the request took to come back
      # through the control API and the shell, and the first snapshot frame after it did.
      $requestClock = [Diagnostics.Stopwatch]::StartNew()
      Invoke-DrillAction 'graphics.row.toggle' @($script:DrillFtbTitleRowId)
      $obs.requestMs = [Math]::Round($requestClock.Elapsed.TotalMilliseconds, 1)
      $obs.requestReturnedUtc = [DateTime]::UtcNow.ToString('o')
    }
  }
  $deadline = [DateTime]::UtcNow.AddSeconds(5)
  do {
    $s = (Get-DrillEnvelope).snapshot
    $frame = [long]$s.programFrame.frameNumber
    $opacity = [double]$s.programBlackoutOpacity
    $done = $false
    switch ($Kind) {
      'show' {
        $title = Get-DrillFtbInstance $s $script:DrillFtbTitleRowId
        if ($title -and [long]$title.firstDrawSubmittedFrame -gt 0) { $obs.firstDrawFrame = [long]$title.firstDrawSubmittedFrame; $done = $true }
      }
      'ftbOn' {
        # #1703 review: the core says which Program frame first rendered the change.
        $change = Get-DrillBlackoutChangeFrame $s
        if ($null -ne $change -and $change -gt $changeBefore) { $obs.changeFrame = $change }
        if ($s.programBlackout -eq $true) {
          if (-not $obs.ContainsKey('seenFrame') -and $opacity -gt 0) { $obs.seenFrame = $frame; $obs.seenOpacity = $opacity }
          if ($opacity -ge 1) { $obs.oneFrame = $frame; $done = $true }
        }
      }
      'ftbOff' {
        $change = Get-DrillBlackoutChangeFrame $s
        if ($null -ne $change -and $change -gt $changeBefore) { $obs.changeFrame = $change }
        if ($s.programBlackout -eq $false -and $opacity -lt 1 -and ($null -eq $change -or $obs.ContainsKey('changeFrame'))) { $obs.seenFrame = $frame; $obs.seenOpacity = $opacity; $done = $true }
      }
      'hide' {
        # #1689: the last snapshot frame with the title still on air and not exiting.
        # Its exit starts after that frame, so it anchors the Hide edge (frameBefore is
        # read before the request and also carries the action's round trip).
        $title = Get-DrillFtbInstance $s $script:DrillFtbTitleRowId
        if ($title -and (Test-DrillFtbInstanceOnProgram $title) -and [string]$title.visibility -ne 'exiting') { $obs.lastOnAirFrame = $frame }
        # The Program frame the core drew the title's exit from (programExitStartFrame): it is
        # published only while the exit runs, so it is caught here, before the title is gone.
        if ($title -and $title.PSObject.Properties['programExitStartFrame'] -and [double]$title.programExitStartFrame -gt 0) { $obs.exitStartFrame = [long]$title.programExitStartFrame }
        # #1705: the core's latency trace of this Hide (kept from the last snapshot that has it:
        # it clears with the Program revision when the exit ends).
        if ($title -and $title.PSObject.Properties['programExitTiming'] -and $null -ne $title.programExitTiming) {
          $timing = [ordered]@{}
          foreach ($p in $title.programExitTiming.PSObject.Properties) { $timing[$p.Name] = $p.Value }
          $obs.exitTiming = $timing
        }
        if (-not $obs.ContainsKey('frameAfter')) { $obs.frameAfter = $frame }
        # Every drill graphic, by instance id prefix, so a Tile names plate is counted too.
        $left = @($s.graphics.instances | Where-Object { ([string]$_.instanceId).StartsWith('playlist-drill-') -and (Test-DrillFtbInstanceOnProgram $_) })
        if (-not $left.Count) { $obs.goneFrame = $frame; $done = $true }
      }
    }
    if ($done) { break }
    Start-Sleep -Milliseconds 20
  } while ([DateTime]::UtcNow -lt $deadline)
  return $obs
}

# -PlatformOutage (Task 12): called once per collection sample with the seconds since the measured start. Sends the due renewal or the
# proxy switch, and reads account.lastRenewal for a renewal still waiting for its outcome. Each call makes a few short requests.
function Invoke-DrillOutageStep([double]$SinceStart) {
  if ($outage.Pending) { Resolve-DrillOutagePending }
  if (-not $outage.Switched -and $SinceStart -ge $outage.Schedule.switchAt) {
    # The renewal due at the same moment goes after the switch (below), so it already meets the outage.
    $answer = Invoke-RestMethod "$proxyUrl/__mode" -Method Post -Body (@{ mode = $PlatformOutage } | ConvertTo-Json -Compress) -ContentType application/json -TimeoutSec 5
    $outage.Switched = $true
    Add-Content -LiteralPath (Join-Path $outageDir 'renewals.ndjson') -Value (([ordered]@{ utc = [DateTime]::UtcNow.ToString('o'); at = [math]::Round($SinceStart, 1); proxyMode = $answer.mode }) | ConvertTo-Json -Compress) -Encoding UTF8
    Write-DrillLog "Platform outage: proxy switched to $($answer.mode) at +$([math]::Round($SinceStart)) s"
  }
  $renewals = @($outage.Schedule.renewals)
  if ($outage.Next -lt $renewals.Count -and $SinceStart -ge $renewals[$outage.Next].at) {
    $due = $renewals[$outage.Next]
    if ($outage.Pending) { Resolve-DrillOutagePending -Force }
    $before = (Get-DrillState).account.lastRenewal
    $sentUtc = [DateTime]::UtcNow
    $record = [ordered]@{ phase = $due.phase; at = $due.at; utc = $sentUtc.ToString('o'); proxyMode = $(if ($outage.Switched) { $PlatformOutage } else { 'pass' })
      started = $false; reason = $null; outcome = $null; outcomeAt = $null; seconds = $null; account = $null; waitedForAppRenewal = $null
      beforeAt = $(if ($before) { $before.at } else { $null }) }
    try { $data = (Invoke-DrillQuery 'account.renew' @()).data; $record.started = [bool]$data.started; $record.reason = $data.reason }
    catch { $record.reason = $_.Exception.Message }
    if ($null -eq $outage.WaitSince) { $outage.WaitSince = [DateTime]::UtcNow }
    $waited = ([DateTime]::UtcNow - $outage.WaitSince).TotalSeconds
    if (Test-DrillRenewalWait -Started $record.started -Reason $record.reason -Waited $waited) {
      # The app's own renewal is running (launch or its 5-minute tick): ask again next second, so the outcome recorded is ours.
      return
    }
    $record.waitedForAppRenewal = [math]::Round($waited, 1)
    $outage.WaitSince = $null
    $outage.Next++
    $outage.Pending = [pscustomobject]@{ Record = $record; Before = $before; SentUtc = $sentUtc; Clock = [Diagnostics.Stopwatch]::StartNew() }
    Write-DrillLog ("Platform outage: account.renew ($($due.phase)) at +$($due.at) s: " + $(if ($record.started) { 'started' } else { "not started ($($record.reason))" }))
    if (-not $record.started) { Resolve-DrillOutagePending -Force }
  }
}
# Records the pending renewal once account.lastRenewal is its outcome (Test-DrillRenewalResolved: the object changed since just
# before the request, and its time is not before the request's second), or at once with -Force, or after 45 s (three times the
# renewal's 15 s bound), with the account node's secret-free facts.
function Resolve-DrillOutagePending([switch]$Force) {
  $pending = $outage.Pending
  $account = (Get-DrillState).account
  $last = $account.lastRenewal
  $moved = Test-DrillRenewalResolved -Before $pending.Before -After $last -SentUtc $pending.SentUtc
  if (-not ($moved -or $Force -or $pending.Clock.Elapsed.TotalSeconds -ge 45)) { return }
  if ($moved -and $pending.Record.started) { $pending.Record.outcome = $last.outcome; $pending.Record.outcomeAt = $last.at }
  $pending.Record.seconds = [math]::Round($pending.Clock.Elapsed.TotalSeconds, 1)
  $pending.Record.account = [ordered]@{ signedIn = $account.signedIn; tier = $account.tier; runningTier = $account.runningTier; watermark = $account.watermark
    leaseExpires = $account.leaseExpires; renewAfter = $account.renewAfter }
  $null = $outage.Records.Add([pscustomobject]$pending.Record)
  Add-Content -LiteralPath (Join-Path $outageDir 'renewals.ndjson') -Value ($pending.Record | ConvertTo-Json -Compress -Depth 4) -Encoding UTF8
  Write-DrillLog "Platform outage: renewal ($($pending.Record.phase), +$($pending.Record.at) s) outcome $(if ($pending.Record.outcome) { $pending.Record.outcome } else { 'none' }) after $($pending.Record.seconds) s"
  $outage.Pending = $null
}

# ---------------------------------------------------------------- preflight
$RemoteIds = ConvertTo-DrillIdList $RemoteIds   # -File passes '1,2,3' as one string
$problems = Test-DrillParameters -Seconds $Seconds -Out $Out -RemoteIds $RemoteIds -MeetingUrl $MeetingUrl -WebcamSourceId $WebcamSourceId -ProbeMaxSessions $ProbeMaxSessions -NoWebcam ([bool]$NoWebcam) -MediaClip $MediaClip -GraphicsFtb ([bool]$GraphicsFtb)
$renderSizes = Get-DrillRenderSizes -Canvas $CanvasResolution -Stream $StreamRenderResolution -Recording $RecordingRenderResolution
if (($StreamCodec -or $StreamMbps -gt 0) -and -not $renderSizes) { $renderSizes = Get-DrillRenderSizes -Canvas '1920x1080' -Stream '' -Recording '' }
if ($renderSizes) { $renderSizes.streamCodec = $StreamCodec; $renderSizes.streamMbps = $(if ($StreamMbps -gt 0) { $StreamMbps } else { $null }) }
if ($LiveCanvasChange) {
  if ($Seconds -lt 180) { throw '-LiveCanvasChange needs -Seconds 180 or more.' }
  if (-not $renderSizes) { $renderSizes = Get-DrillRenderSizes -Canvas '1920x1080' -Stream '' -Recording '' }
  $renderSizes.liveCanvasChange = @(Get-DrillCanvasSwitchSchedule -Canvas $renderSizes.canvas)
}
$canvasSwitches = @(); $canvasNext = 0; $currentCanvas = $(if ($renderSizes) { $renderSizes.canvas } else { $null }); $lastSwitchElapsed = -100
if ($ShowLatencyPresses -gt 0 -and -not $GraphicsFtb) { $problems = @($problems) + '-ShowLatencyPresses needs -GraphicsFtb (its presses Show and Hide the drill title).' }
if ($ShowLatencyNewRevision -and ($ShowLatencyPresses -eq 0 -or $ShowLatencyPresses % 2)) { $problems = @($problems) + '-ShowLatencyNewRevision needs an even -ShowLatencyPresses (the title row ends as it started).' }
if ($problems.Count) { throw ('Invalid parameters: ' + ($problems -join ' ')) }
# #1716: the presses run after the measured interval and the NDI captures, before collection stops: the collection
# deadline allows for them (6 s a press; a press normally takes about 2 s).
$showLatencySeconds = 6 * $ShowLatencyPresses
$running = @(Get-Process CoreVideoPro.WinUI, corevideo-native, corevideo-zoom-engine -ErrorAction SilentlyContinue)
if ($running.Count) { throw ('CoreVideo Pro is already running (' + (($running | ForEach-Object { "$($_.ProcessName) $($_.Id)" }) -join ', ') + '); close it first (the drill must own the launch).') }
$listening = $false; try { $null = Invoke-RestMethod "$api/snapshot" -TimeoutSec 2; $listening = $true } catch { }
if ($listening) { throw 'Something already answers on 127.0.0.1:8011.' }
if (-not $InstallRoot) { $InstallRoot = Resolve-DrillInstallRoot }
$InstallRoot = (Resolve-Path -LiteralPath $InstallRoot).Path
$launcher = Join-Path $InstallRoot 'StartCoreVideo.cmd'
$shellExe = Join-Path $InstallRoot 'CoreVideoPro.WinUI.exe'
foreach ($required in $launcher, $shellExe) { if (-not (Test-Path -LiteralPath $required)) { throw "Not an installed app folder (missing $required)" } }
$zoomTokenPath = Get-DrillZoomTokenPath -CredentialFolder $ZoomCredentialFolder
if ($SignInZoom) {
  # One-time sign-in (fix round 3): the isolated app opens in a normal window with the drill's token file; the owner signs in
  # with Zoom by hand and closes the app. The browser's callback reaches this isolated instance by redirected activation.
  $signInMissing = @(Test-DrillIsolationSupport -ShellDll (Join-Path $InstallRoot 'CoreVideoPro.WinUI.dll') -ZoomToken)
  if ($signInMissing.Count) { throw ('This install cannot sign the drill in on an isolated profile (it does not honour: ' + ($signInMissing -join ', ') + ').') }
  $null = New-Item -ItemType Directory -Path $ZoomCredentialFolder -Force
  $signInOut = Join-Path $ZoomCredentialFolder ('signin-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
  $signInProfile = New-DrillIsolatedProfile -Out $signInOut
  $signInEnvironment = Get-DrillLaunchEnvironment -Out $signInOut -IsolatedProfile $signInProfile -ZoomTokenPath $zoomTokenPath
  $signInProblems = @(Test-DrillOwnerDataIsolation -Environment $signInEnvironment -Out $signInOut -OwnerLocalAppData $env:LOCALAPPDATA -OwnerAppData $env:APPDATA)
  if ($signInProblems.Count) { throw ('Owner-data guard: the sign-in launch would not be isolated; nothing was started: ' + ($signInProblems -join '; ')) }
  # Fix round 4: prove THIS run saved the sign-in (stamp before), and watch the owner's crashes folder (metadata only) here too.
  $signInBefore = Get-DrillFileStamp -Path $zoomTokenPath
  $signInCrashFolder = Get-DrillOwnerCrashFolder -OwnerLocalAppData $env:LOCALAPPDATA
  $signInCrashBefore = @(Get-DrillFolderListing -Path $signInCrashFolder)
  $signInApp = Invoke-DrillWithEnvironment -Names $script:DrillLaunchEnvironmentNames -Values $signInEnvironment -Action {
    $null = Start-Process -FilePath $launcher -WorkingDirectory $InstallRoot -PassThru
    $deadline = [DateTime]::UtcNow.AddSeconds(90)
    do {
      $found = @(Get-Process CoreVideoPro.WinUI -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $shellExe })
      if ($found.Count -eq 1) { return $found[0] }
      if ([DateTime]::UtcNow -gt $deadline) { throw 'StartCoreVideo.cmd did not start the installed app' }
      Start-Sleep -Milliseconds 300
    } while ($true)
  }
  Write-Host "Sign the drill in to Zoom: in the CoreVideo Pro window that opened, open Zoom and press Sign in with Zoom, finish in the browser, then close the app. The sign-in is saved to $zoomTokenPath (never your own sign-in)."
  $null = $signInApp.WaitForExit(1800000)
  $signInExited = $signInApp.HasExited
  $signInCrashChanges = @(Compare-DrillFolderListing -Before $signInCrashBefore -After @(Get-DrillFolderListing -Path $signInCrashFolder))
  $signInRecord = [ordered]@{ utc = [DateTime]::UtcNow.ToString('o'); tokenPath = $zoomTokenPath; appExited = $signInExited
    ownerCrashCheck = [ordered]@{ folder = $signInCrashFolder; unchanged = ($signInCrashChanges.Count -eq 0); changes = $signInCrashChanges; appExited = $signInExited } }
  try { $signInRecord | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $signInOut 'signin.json') -Encoding UTF8 } catch { }
  if ($signInCrashChanges.Count) { Write-Host "!!! The owner's crashes folder changed during the sign-in (nothing deleted): $($signInCrashChanges -join '; ')" -ForegroundColor Red }
  if (-not $signInExited) { throw 'The sign-in app is still open after 30 minutes; close it and run -SignInZoom again.' }
  if (-not (Test-DrillZoomSignInSaved -Path $zoomTokenPath -Before $signInBefore)) {
    throw ("This run did not save a Zoom sign-in to $zoomTokenPath (the file is " + $(if ((Get-DrillFileStamp -Path $zoomTokenPath) -eq $signInBefore) { 'unchanged' } else { 'not signed in' }) + "). Run -SignInZoom again and finish Sign in with Zoom in the browser before closing the app; the app's log is in $signInOut\profile\LocalAppData\CoreVideoPro\launch.log and the browser-launched copy's log is in $(Join-Path ([IO.Path]::GetTempPath()) 'CoreVideoPro-drill-signin-callback')\launch.log.")
  }
  Write-Host "The drill is signed in to Zoom ($zoomTokenPath). Meeting runs (-RemoteIds) will use it."
  exit 0
}
# Task 12: the drill's own CoreVideo account. A licence build honours both account variables; an older build honours neither and
# needs no account (and cannot sign in or run an outage).
$licenceMissing = @(Test-DrillLicenceSupport -ShellDll (Join-Path $InstallRoot 'CoreVideoPro.WinUI.dll'))
if ($licenceMissing.Count -eq 1) { throw ('This install honours only part of the CoreVideo account overrides (missing ' + ($licenceMissing -join ', ') + '); the drill refuses it.') }
$licenceBuild = $licenceMissing.Count -eq 0
if (($SignInCoreVideo -or $PlatformOutage -ne 'none') -and -not $licenceBuild) { throw 'This install has no CoreVideo sign-in (it does not honour COREVIDEO_ACCOUNT_DIR and COREVIDEO_PLATFORM_HTTP_PROXY); -SignInCoreVideo and -PlatformOutage need a licence build.' }
if ($PlatformOutage -ne 'none' -and $Seconds -lt $script:DrillOutageMinimumSeconds) { throw "-PlatformOutage needs -Seconds $($script:DrillOutageMinimumSeconds) or more (the outage starts at minute 2 of the measured interval and renews every 60 s)." }
if ($licenceBuild) {
  $accountProblems = @(Test-DrillAccountFolder -Path $AccountFolder -OwnerLocalAppData $env:LOCALAPPDATA -Out $Out)
  if ($accountProblems.Count) { throw ('Owner-data guard: ' + ($accountProblems -join '; ')) }
  $AccountFolder = [IO.Path]::GetFullPath($AccountFolder)
}
if ($SignInCoreVideo) {
  # One-time sign-in (Task 12), mirroring -SignInZoom: the isolated app opens in a normal window on the drill's account folder; the
  # licence gate shows the sign-in window; the owner approves this PC at manage.corevideo.io/activate (and chooses Start trial on a
  # seatless org), then closes the app. Nothing else starts and nothing is judged. <Out> holds the sign-in's isolated profile.
  $signInMissing = @(Test-DrillIsolationSupport -ShellDll (Join-Path $InstallRoot 'CoreVideoPro.WinUI.dll'))
  if ($signInMissing.Count) { throw ('This install cannot sign the drill in on an isolated profile (it does not honour: ' + ($signInMissing -join ', ') + ').') }
  if (-not (Get-DrillCoreVideoSignInNeeded -Path $AccountFolder)) {
    $existing = Get-DrillCoreVideoAccount -Path $AccountFolder
    Write-Host "The drill is already signed in to CoreVideo ($($existing.OrgName), $AccountFolder); nothing to do. To sign in again, sign this PC out in Settings > Account during a drill run first."
    exit 0
  }
  if ((Test-Path -LiteralPath $Out) -and @(Get-ChildItem -LiteralPath $Out -Force).Count) { throw "Evidence folder is not empty: $Out" }
  $null = New-Item -ItemType Directory -Path $Out -Force
  $Out = (Resolve-Path -LiteralPath $Out).Path
  $null = New-Item -ItemType Directory -Path $AccountFolder -Force
  $signInProfile = New-DrillIsolatedProfile -Out $Out
  $signInEnvironment = Get-DrillLaunchEnvironment -Out $Out -IsolatedProfile $signInProfile -AccountFolder $AccountFolder
  $signInProblems = @(Test-DrillOwnerDataIsolation -Environment $signInEnvironment -Out $Out -OwnerLocalAppData $env:LOCALAPPDATA -OwnerAppData $env:APPDATA)
  if ($signInProblems.Count) { throw ('Owner-data guard: the sign-in launch would not be isolated; nothing was started: ' + ($signInProblems -join '; ')) }
  $accountFile = Join-Path $AccountFolder 'account.json'
  $signInBefore = Get-DrillFileStamp -Path $accountFile
  $signInCrashFolder = Get-DrillOwnerCrashFolder -OwnerLocalAppData $env:LOCALAPPDATA
  $signInCrashBefore = @(Get-DrillFolderListing -Path $signInCrashFolder)
  $signInApp = Invoke-DrillWithEnvironment -Names $script:DrillLaunchEnvironmentNames -Values $signInEnvironment -Action {
    $null = Start-Process -FilePath $launcher -WorkingDirectory $InstallRoot -PassThru
    $deadline = [DateTime]::UtcNow.AddSeconds(90)
    do {
      $found = @(Get-Process CoreVideoPro.WinUI -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $shellExe })
      if ($found.Count -eq 1) { return $found[0] }
      if ([DateTime]::UtcNow -gt $deadline) { throw 'StartCoreVideo.cmd did not start the installed app' }
      Start-Sleep -Milliseconds 300
    } while ($true)
  }
  Write-Host "Sign the drill in to CoreVideo: in the 'Sign in to CoreVideo' window that opened, open manage.corevideo.io/activate (or scan the code) and approve this PC for the drill's org; choose Start trial if it offers one; then close the app. The account is kept in $AccountFolder (never your own)."
  $null = $signInApp.WaitForExit(1800000)
  $signInExited = $signInApp.HasExited
  $signInCrashChanges = @(Compare-DrillFolderListing -Before $signInCrashBefore -After @(Get-DrillFolderListing -Path $signInCrashFolder))
  $signedIn = Get-DrillCoreVideoAccount -Path $AccountFolder
  $signInRecord = [ordered]@{ utc = [DateTime]::UtcNow.ToString('o'); accountFolder = $AccountFolder; appExited = $signInExited
    account = $(if ($signedIn) { [ordered]@{ origin = $signedIn.Origin; org = $signedIn.OrgName; signInKind = $signedIn.SignInKind; hasLease = $signedIn.HasLease; hasCredential = $signedIn.HasCredential } } else { $null })
    ownerCrashCheck = [ordered]@{ folder = $signInCrashFolder; unchanged = ($signInCrashChanges.Count -eq 0); changes = $signInCrashChanges; appExited = $signInExited } }
  try { $signInRecord | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $Out 'corevideo-signin.json') -Encoding UTF8 } catch { }
  if ($signInCrashChanges.Count) { Write-Host "!!! The owner's crashes folder changed during the sign-in (nothing deleted): $($signInCrashChanges -join '; ')" -ForegroundColor Red }
  if (-not $signInExited) { throw 'The sign-in app is still open after 30 minutes; close it and run -SignInCoreVideo again.' }
  if ((Get-DrillCoreVideoSignInNeeded -Path $AccountFolder) -or (Get-DrillFileStamp -Path $accountFile) -eq $signInBefore) {
    throw ("This run did not save a CoreVideo sign-in to $AccountFolder. Run -SignInCoreVideo again and approve this PC at manage.corevideo.io/activate before closing the app; the app's log is $(Join-Path $signInProfile.AppDataRoot 'launch.log').")
  }
  Write-Host "The drill is signed in to CoreVideo ($($signedIn.OrgName); $AccountFolder). Drill runs on this install will use it."
  exit 0
}
if ($licenceBuild -and ($needed = Get-DrillCoreVideoSignInNeeded -Path $AccountFolder)) { throw $needed }
if ($RemoteIds.Count -and ($needed = Get-DrillZoomSignInNeeded -Path $zoomTokenPath)) { throw $needed }
$python = (Get-Command python -ErrorAction Stop).Source
$node = (Get-Command node -ErrorAction Stop).Source
$ffprobe = (Get-Command ffprobe -ErrorAction Stop).Source
$decodeFfmpeg = if (Test-Path (Join-Path $InstallRoot 'ffmpeg.exe')) { Join-Path $InstallRoot 'ffmpeg.exe' } else { (Get-Command ffmpeg -ErrorAction Stop).Source }
# The drill never reads the owner's profile: an installed shell that cannot be
# pointed at the isolated one is refused before anything starts.
$isolationMissing = @(Test-DrillIsolationSupport -ShellDll (Join-Path $InstallRoot 'CoreVideoPro.WinUI.dll') -MediaBin:$NoWebcam -ZoomToken:([bool]$RemoteIds.Count))
if ($isolationMissing.Count) {
  throw ('This install cannot run the drill on an isolated profile (it does not honour: ' + ($isolationMissing -join ', ') + '). The drill never runs against the owner''s settings; install a build with drill isolation (graphics 1.3.0 or later).')
}
if (-not $NoWebcam -and -not $WebcamSourceId) {
  throw 'Pass -WebcamSourceId capture:<id> (or -NoWebcam -MediaClip <clip>): the drill runs on a fresh profile and no longer reads the owner''s preferences to find the webcam.'
}
$sinkFfmpeg = $null
if (-not $SkipStream) {
  foreach ($candidate in @((Get-Command ffmpeg -ErrorAction SilentlyContinue).Source, (Join-Path $InstallRoot 'ffmpeg.exe'))) {
    if ($candidate -and (Test-Path -LiteralPath $candidate) -and ((& $candidate -hide_banner -protocols 2>$null) -match '^\s*srt$')) { $sinkFfmpeg = $candidate; break }
  }
  if (-not $sinkFfmpeg) { throw 'No ffmpeg with the srt protocol for the local sink; install one on PATH or pass -SkipStream.' }
}
if (-not $SkipVirtualCamera) {
  if (-not $CameraReceiver) { $CameraReceiver = Join-Path $repoRoot 'native\build-dev\corevideo-shared-camera-receiver.exe' }
  if (-not (Test-Path -LiteralPath $CameraReceiver)) {
    throw "OS camera receiver not found at $CameraReceiver. Build target corevideo-shared-camera-receiver (native/CMakeLists.txt) and pass -CameraReceiver, or pass -SkipVirtualCamera."
  }
  $CameraReceiver = (Resolve-Path -LiteralPath $CameraReceiver).Path
}
$titleTemplate = $null; $ndiRuntime = $null
if ($GraphicsFtb) {
  # The title's template comes from the INSTALLED pack: its version pins the row
  # and its bounds + default placement give the box the key is judged in.
  $titleTemplate = Read-DrillTitleTemplate (Join-Path $InstallRoot 'packs\news-signal\templates\lower-third.json')
  foreach ($variable in 'NDI_RUNTIME_DIR_V6', 'NDI_RUNTIME_DIR_V5') {
    $folder = [Environment]::GetEnvironmentVariable($variable)
    if ($folder -and (Test-Path -LiteralPath (Join-Path $folder 'Processing.NDI.Lib.x64.dll'))) { $ndiRuntime = Join-Path $folder 'Processing.NDI.Lib.x64.dll'; break }
  }
  if (-not $ndiRuntime) { throw '-GraphicsFtb needs the NDI runtime (NDI_RUNTIME_DIR_V6 or _V5 with Processing.NDI.Lib.x64.dll); install NDI Tools.' }
  $ErrorActionPreference = 'Continue'; $null = & $python -c 'import numpy' 2>$null; $numpyExit = $LASTEXITCODE; $ErrorActionPreference = 'Stop'
  if ($numpyExit -ne 0) { throw '-GraphicsFtb needs numpy for ndi-receive.py: python -m pip install numpy' }
}
if ((Test-Path -LiteralPath $Out) -and @(Get-ChildItem -LiteralPath $Out -Force).Count) { throw "Evidence folder is not empty: $Out" }
$null = New-Item -ItemType Directory -Path $Out -Force
$Out = (Resolve-Path -LiteralPath $Out).Path
# The app's whole profile for this run, seeded from the drill template (final review I6).
$isolatedProfile = New-DrillIsolatedProfile -Out $Out
# A meeting join uses the drill's own Zoom sign-in (fix round 3); a local run names no token.
$drillZoomToken = if ($RemoteIds.Count) { $zoomTokenPath } else { $null }
$drillAccountFolder = if ($licenceBuild) { $AccountFolder } else { $null }
# The proxy's real port is known only once it listens; this guard checks the same shape with a placeholder port, and the launch
# environment is checked again with the real one.
$guardProxy = if ($PlatformOutage -ne 'none') { 'http://127.0.0.1:65535' } else { $null }
$isolationProblems = @(Test-DrillOwnerDataIsolation -Environment (Get-DrillLaunchEnvironment -Out $Out -IsolatedProfile $isolatedProfile -ProbeMaxSessions $ProbeMaxSessions -GraphicsFtb:$GraphicsFtb -ZoomTokenPath $drillZoomToken -AccountFolder $drillAccountFolder -PlatformProxy $guardProxy) -Out $Out -OwnerLocalAppData $env:LOCALAPPDATA -OwnerAppData $env:APPDATA)
if ($isolationProblems.Count) { throw ('Owner-data guard: the launch would not be isolated; nothing was started: ' + ($isolationProblems -join '; ')) }
if ($GraphicsFtb) {
  # The drill's own graphics document and asset cache; the launch points the app here (Get-DrillLaunchEnvironment).
  $launchGraphics = Get-DrillLaunchEnvironment -Out $Out -IsolatedProfile $isolatedProfile -GraphicsFtb
  Write-DrillJsonFile -Path $launchGraphics.COREVIDEO_GRAPHICS_DOCUMENT_PATH -Value (New-DrillGraphicsShow -TitleTemplateVersion $titleTemplate.TemplateVersion)
  $null = New-Item -ItemType Directory -Path $launchGraphics.COREVIDEO_GRAPHICS_ASSET_ROOT -Force
}
$mediaSourceId = $null
if ($NoWebcam) {
  $WebcamSourceId = ''
  # The clip plays once: it must outlast settle + interval + receiver drain and
  # the 300 s readiness ceiling. Its bin id is a function of the staged path.
  $MediaClip = (Resolve-Path -LiteralPath $MediaClip).Path
  $clipProblems = @(Test-DrillMediaClip -ClipPath $MediaClip -Ffprobe $ffprobe -MinimumSeconds (45 + $Seconds + 55 + 300 + 60))
  if ($clipProblems.Count) { throw ("MediaClip $MediaClip is not usable: " + ($clipProblems -join '; ') + '. Make one with scripts\qa\outputs-drill-clip.ps1.') }
  $mediaSourceId = 'media:' + (Get-DrillMediaAssetId $script:DrillMediaRelativePath)
}
$plan = Get-DrillWorkloadPlan -RemoteIds $RemoteIds -WebcamSourceId $WebcamSourceId -MediaSourceId $mediaSourceId -Stream (-not $SkipStream) -Camera (-not $SkipVirtualCamera) -RecordingFolder (Join-Path $Out 'recordings') -GraphicsFtb ([bool]$GraphicsFtb)
$notes = @()
if ($plan.LocalOnly) { $notes += 'Local sources only: no remote Zoom feeds were requested (-RemoteIds), so no Zoom ISO was judged.' }
if (-not $plan.WebcamExercised) { $notes += "Webcam NOT EXERCISED (-NoWebcam): Program is the single-route scene '$($plan.Scene)' with the synthetic motion clip alone and no webcam ISO was recorded; this run proves nothing about UVC capture." }
if ($plan.MediaSourceId) { $notes += "Program source is a synthetic 1080p60 motion clip staged into the media bin as $($plan.MediaSourceId) from $MediaClip; it plays once (bin clips do not loop) and is removed after the run. No screen was captured." }
if ($plan.LocalOnly -and -not $plan.WebcamExercised) { $notes += 'No ISO in this run: a media clip carries no QA ISO identity.' }
if ($plan.CaptureSourceIds -contains $script:DrillScreenSourceId) { $notes += 'Screen capture is in Program but has no QA ISO identity stamp, so it is not ISO-recorded.' }
$workload = $plan.Workload
if ($ProbeMaxSessions -gt 0) {
  $workload += "; encoder probe limited to $ProbeMaxSessions sessions (COREVIDEO_ENCODER_PROBE_MAX_SESSIONS)"
  $notes += "Encoder capacity discovery was limited to $ProbeMaxSessions sessions for this run (COREVIDEO_ENCODER_PROBE_MAX_SESSIONS); ISO placement follows from that."
}
$ndiSeconds = 0
if ($GraphicsFtb) {
  $workload += '; graphics on air and Fade to black (-GraphicsFtb), NDI Program and NDI graphics key captured'
  # Started before the camera receiver; they run the whole measured interval
  # plus the worst-case setup after them and the tail (Get-DrillNdiCaptureSeconds),
  # so they cover the timeline at any -Seconds.
  $ndiSeconds = Get-DrillNdiCaptureSeconds -Seconds $Seconds
  if ($plan.Camera) { $notes += 'Fade to black on the OS virtual camera is judged SAMPLED, not full-frame: the receiver records the luma at 256 fixed points per frame (at least 96 in the title''s box), so a leak between the points is not seen.' }
}
$drill = [ordered]@{
  schema = 'outputs-drill-v2'; seconds = $Seconds; installRoot = $InstallRoot; workload = $workload
  probeMaxSessions = $(if ($ProbeMaxSessions -gt 0) { $ProbeMaxSessions } else { $null })
  remoteIds = $plan.RemoteIds; webcamSourceId = $(if ($plan.WebcamExercised) { $WebcamSourceId } else { $null }); webcamExercised = $plan.WebcamExercised
  programSourceIds = $plan.ProgramSourceIds
  mediaClip = $(if ($plan.MediaSourceId) { $MediaClip } else { $null }); mediaSourceId = $plan.MediaSourceId
  outputs = [ordered]@{ program = $true; iso = @($plan.IsoSourceIds); stream = $plan.Stream; camera = $plan.Camera; ndi = [bool]$plan.Ndi }
  graphicsFtb = $(if ($GraphicsFtb) { [ordered]@{ enabled = $true; document = $launchGraphics.COREVIDEO_GRAPHICS_DOCUMENT_PATH
      assetRoot = $launchGraphics.COREVIDEO_GRAPHICS_ASSET_ROOT; titleRowId = $script:DrillFtbTitleRowId; tileNamesRowId = $script:DrillFtbTileNamesRowId
      titleTemplate = [ordered]@{ path = $titleTemplate.Path; templateId = $titleTemplate.TemplateId; templateVersion = $titleTemplate.TemplateVersion }
      timelineSeconds = $script:DrillFtbTimeline; ndiCaptureSeconds = $ndiSeconds; setupAllowanceSeconds = $script:DrillFtbSetupAllowanceSeconds; ndiRuntime = $ndiRuntime
      boundsSource = 'installed template bounds and defaultPlacement, placed by the GraphicsInstances::revisionRect rule at the Program size read from the snapshot' } } else { $null })
  tools = [ordered]@{ python = $python; node = $node; ffmpeg = $decodeFfmpeg; ffprobe = $ffprobe; sinkFfmpeg = $sinkFfmpeg; cameraReceiver = $CameraReceiver }
  isolation = [ordered]@{ profile = $isolatedProfile.Root; template = $isolatedProfile.Template; localAppData = $isolatedProfile.LocalAppData
    appData = $isolatedProfile.AppData; preferences = $isolatedProfile.PreferencesPath; mediaBin = $isolatedProfile.MediaBinRoot
    appDataRoot = $isolatedProfile.AppDataRoot; drillZoomToken = $drillZoomToken
    ownerCrashFolder = (Get-DrillOwnerCrashFolder -OwnerLocalAppData $env:LOCALAPPDATA)
    rule = 'The app runs on a fresh profile in the evidence folder (COREVIDEO_APP_DATA_DIR and the per-store overrides): neither the drill nor the app reads or writes the owner''s settings, logs, meetings or Zoom sign-in in %LOCALAPPDATA%\CoreVideoPro.' +
      $(if ($drillZoomToken) { ' The meeting join uses the drill''s own Zoom sign-in (drillZoomToken), never the owner''s.' } else { ' No Zoom sign-in is used.' }) +
      ' Exception: a crash dump Windows writes during the run lands in the owner''s crashes folder (installer WER LocalDumps); its listing (metadata only) is compared before and after, see ownerCrashCheck.' }
  coreVideoAccount = $(if ($licenceBuild) { $a = Get-DrillCoreVideoAccount -Path $AccountFolder; [ordered]@{ licenceBuild = $true; folder = $AccountFolder; origin = $a.Origin; org = $a.OrgName; signInKind = $a.SignInKind
      rule = 'The drill''s own CoreVideo account (COREVIDEO_ACCOUNT_DIR), never the owner''s %LOCALAPPDATA%\CoreVideoPro; COREVIDEO_PLATFORM_URL and COREVIDEO_ENROLMENT_TOKEN cleared for the launch.' } } else { [ordered]@{ licenceBuild = $false; note = 'This install predates the CoreVideo licence: no account was used.' } })
  platformOutage = $(if ($PlatformOutage -ne 'none') { [ordered]@{ mode = $PlatformOutage; switchAtSeconds = $script:DrillOutageSwitchSeconds; renewEverySeconds = $script:DrillOutageRenewSeconds
      schedule = @((Get-DrillOutageSchedule -Seconds $Seconds).renewals); proxy = 'scripts\qa\platform-outage-proxy.mjs (CONNECT to manage.corevideo.io:443 only; TLS end to end; logs mode, count and outcome only)' } } else { $null })
  notes = $notes; startedUtc = [DateTime]::UtcNow.ToString('o')
  operator = [Security.Principal.WindowsIdentity]::GetCurrent().Name
  renderSizes = $renderSizes
}
Write-DrillJson $drill 'drill.json'
Write-DrillLog "Outputs drill: $Seconds s, $workload; evidence $Out"

# ---------------------------------------------------------------- live run
# The drill's input.assign calls persist into the isolated profile's roster
# (COREVIDEO_SHOW_INPUT_ROSTER_DIR), never the owner's (2026-10-30: a drill's
# screen slot was left in the owner's roster).
Write-DrillLog "App profile: $($isolatedProfile.Root) (seeded from $($isolatedProfile.Template))"
$savedEnv = @{}
$envNames = $script:DrillLaunchEnvironmentNames
foreach ($name in $envNames) { $savedEnv[$name] = [Environment]::GetEnvironmentVariable($name, 'Process') }
$self = [Diagnostics.Process]::GetCurrentProcess()
$savedPriority = $self.PriorityClass
$app = $null; $sink = $null; $receiver = $null; $stagedClip = $null; $ndiReceivers = @(); $vcamMark = $null; $vcamExit = $null; $expectMark = $null
$proxy = $null; $proxyUrl = $null; $outageDir = Join-Path $Out 'platform-outage'; $outage = $null; $outageVerdict = $null; $startAccount = $null
$measured = $false; $failure = $null; $safe = $false; $ownerCrashListed = $false; $ownerCrashBefore = @()
Add-Type 'using System;using System.Runtime.InteropServices; public static class DrillPowerRequest { [DllImport("kernel32.dll")] public static extern uint SetThreadExecutionState(uint flags); }'
try {
  # Children inherit IDLE/BELOW_NORMAL from their parent, so the drill runs at
  # Normal for the whole live phase: app, SRT sink and camera receiver all
  # start at Normal (the reference ran the receiver from a Normal task).
  $self.PriorityClass = 'Normal'

  $srtPort = 0
  if ($plan.Stream) { $srtPort = Get-DrillFreeUdpPort }
  $patch = Set-DrillPreferences -Path $isolatedProfile.PreferencesPath -RecordingFolder $plan.RecordingFolder -IsoSourceIds $plan.IsoSourceIds -SrtPort $srtPort -Stream:$plan.Stream -RenderSizes $renderSizes
  if ($renderSizes) { Write-DrillLog "Render sizes (#1612): canvas $($renderSizes.canvas), stream $($renderSizes.stream), recording $($renderSizes.recording)" }
  Write-DrillLog "Isolated preferences patched (recording -> evidence folder, RTMP off$(if ($plan.Stream) { ", SRT caller -> 127.0.0.1:$srtPort" }))"
  if ($plan.MediaSourceId) {
    $stagedClip = Install-DrillMediaClip -ClipPath $MediaClip -Root (Get-DrillMediaBinRoot -IsolatedProfile $isolatedProfile)
    Write-DrillLog "Motion clip staged into the isolated media bin as $($plan.MediaSourceId) ($stagedClip); the app scans the bin at startup"
  }

  # Local SRT sink (Start-LocalSrtSink.ps1), bound right after the port is chosen.
  if ($plan.Stream) {
    $received = Join-Path $Out 'stream-received.ts'
    $p = $patch.Preferences
    $passphrase = if ($p.PSObject.Properties['StreamSrtPassphrase']) { [string]$p.StreamSrtPassphrase } else { '' }
    $keyLength = 0; if ($p.PSObject.Properties['StreamSrtKeyLength']) { [void][int]::TryParse([string]$p.StreamSrtKeyLength, [ref]$keyLength) }
    $latency = 600; if ($p.PSObject.Properties['StreamSrtLatencyMs']) { [void][int]::TryParse([string]$p.StreamSrtLatencyMs, [ref]$latency) }
    $url = New-DrillSrtSinkUrl -Port $srtPort -LatencyMs $latency -ListenTimeoutSeconds ($Seconds + 1200) -Passphrase $passphrase -KeyLength $keyLength
    $sinkErr = Join-Path $Out 'srt-sink.err.log'
    $sink = Start-Process -FilePath $sinkFfmpeg -ArgumentList @('-hide_banner', '-loglevel', 'warning', '-nostdin', '-y', '-i', ('"' + $url + '"'), '-c', 'copy', '-f', 'mpegts', ('"' + $received + '"')) `
      -RedirectStandardError $sinkErr -WindowStyle Hidden -PassThru
    $null = $sink.Handle
    Start-Sleep -Seconds 2
    if ($sink.HasExited) { throw ('SRT sink exited before the stream started: ' + (Get-Content $sinkErr -Tail 1)) }
    if ($sink.PriorityClass -ne 'Normal') { throw "SRT sink is not at Normal priority ($($sink.PriorityClass))" }
    # Never write the passphrase into evidence.
    Write-DrillJson ([ordered]@{ pid = $sink.Id; port = $srtPort; latencyMs = $latency; encrypted = [bool]$passphrase; priorityClass = $sink.PriorityClass.ToString(); received = $received; startedUtc = [DateTime]::UtcNow.ToString('o') }) 'srt-sink.json'
  }

  # Launch through StartCoreVideo.cmd with the QA counters, the trace path and
  # the isolated profile, plus the drill's graphics document with -GraphicsFtb
  # (all fixed at launch, and put back as soon as the app is found).
  # The owner's crashes folder, metadata only, before the launch (a crash dump Windows writes there is the one thing the drill
  # cannot redirect; it is reported after the app exits, never deleted).
  $ownerCrashBefore = @(Get-DrillFolderListing -Path (Get-DrillOwnerCrashFolder -OwnerLocalAppData $env:LOCALAPPDATA))
  $ownerCrashListed = $true
  if ($PlatformOutage -ne 'none') {
    # The outage proxy (Task 12), in pass mode until minute 2 of the measured interval. Its stdout is its whole log: mode, connection
    # count and outcome, never a byte of the tunnel.
    $null = New-Item -ItemType Directory -Path $outageDir -Force
    $proxyLog = Join-Path $outageDir 'proxy.ndjson'
    $proxy = Start-Process -FilePath $node -ArgumentList @(('"' + (Join-Path $PSScriptRoot 'platform-outage-proxy.mjs') + '"'), '--port', '0', '--mode', 'pass') `
      -WindowStyle Hidden -PassThru -RedirectStandardOutput $proxyLog -RedirectStandardError (Join-Path $outageDir 'proxy.stderr.log')
    $null = $proxy.Handle
    $script:proxyPort = 0
    $proxyListening = Wait-DrillUntil 15 {
      $first = @(Get-Content -LiteralPath $proxyLog -TotalCount 1 -ErrorAction Stop)
      if ($first.Count) { $proxyEvent = $first[0] | ConvertFrom-Json; if ($proxyEvent.event -eq 'listening') { $script:proxyPort = [int]$proxyEvent.port } }
      $script:proxyPort -gt 0
    }
    if (-not $proxyListening) { throw 'The platform outage proxy did not start listening within 15 s (see platform-outage\proxy.stderr.log)' }
    $proxyUrl = "http://127.0.0.1:$($script:proxyPort)"
    $outage = [pscustomobject]@{ Schedule = (Get-DrillOutageSchedule -Seconds $Seconds); Next = 0; Switched = $false; Pending = $null; WaitSince = $null; Records = New-Object System.Collections.ArrayList }
    Write-DrillLog "Platform outage proxy listening on $proxyUrl (pass); it switches to $PlatformOutage at +$($script:DrillOutageSwitchSeconds) s of the measured interval"
  }
  $launchEnvironment = Get-DrillLaunchEnvironment -Out $Out -IsolatedProfile $isolatedProfile -ProbeMaxSessions $ProbeMaxSessions -GraphicsFtb:$GraphicsFtb -ZoomTokenPath $drillZoomToken -AccountFolder $drillAccountFolder -PlatformProxy $proxyUrl -ForceSwitchStallMs $ForceSwitchStallMs
  $launchProblems = @(Test-DrillOwnerDataIsolation -Environment $launchEnvironment -Out $Out -OwnerLocalAppData $env:LOCALAPPDATA -OwnerAppData $env:APPDATA)
  if ($launchProblems.Count) { throw ('Owner-data guard: the launch would not be isolated; nothing was started: ' + ($launchProblems -join '; ')) }
  $app = Invoke-DrillWithEnvironment -Names $envNames -Values $launchEnvironment -Action {
    $null = Start-Process -FilePath $launcher -WorkingDirectory $InstallRoot -WindowStyle Hidden -PassThru
    $deadline = [DateTime]::UtcNow.AddSeconds(90)
    do {
      $found = @(Get-Process CoreVideoPro.WinUI -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $shellExe })
      if ($found.Count -eq 1) { return $found[0] }
      if ([DateTime]::UtcNow -gt $deadline) { throw 'StartCoreVideo.cmd did not start the installed app' }
      Start-Sleep -Milliseconds 300
    } while ($true)
  }
  $null = $app.Handle
  if ($app.PriorityClass -ne 'Normal') { throw "Installed app is not at Normal priority ($($app.PriorityClass))" }
  $principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
  Write-DrillJson ([ordered]@{ appPid = $app.Id; shellPath = $app.Path; launcher = $launcher; priorityClass = $app.PriorityClass.ToString()
      elevated = $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator); qaCounters = $true; traceSelection = 'all'
      profile = $isolatedProfile.Root
      graphicsDocument = $(if ($launchEnvironment.Contains('COREVIDEO_GRAPHICS_DOCUMENT_PATH')) { $launchEnvironment.COREVIDEO_GRAPHICS_DOCUMENT_PATH } else { $null })
      nativeSha256 = (Get-FileHash (Join-Path $InstallRoot 'corevideo-native.exe')).Hash
      cameraSha256 = $(if (Test-Path (Join-Path $InstallRoot 'corevideo-virtualcam.dll')) { (Get-FileHash (Join-Path $InstallRoot 'corevideo-virtualcam.dll')).Hash } else { $null })
      startedUtc = [DateTime]::UtcNow.ToString('o') }) 'launch.json'
  Write-DrillLog "App started (pid $($app.Id))"

  $e = $null
  if (-not (Wait-DrillUntil 90 { $script:e = Get-DrillEnvelope; $script:e.available -and $script:e.ageMs -lt 1000 })) { throw 'Control API did not become ready' }
  # The app has loaded the isolated profile by now. A rejected patch would have
  # been replaced by the .bak recovery; refuse to start any output in that case.
  if ($licenceBuild) {
    # The account node as the app runs (Task 12): the running tier, the core's watermark fact and this build's enforcement.
    $null = Wait-DrillUntil 30 { $script:startAccount = (Get-DrillState).account; $script:startAccount -and $script:startAccount.watermark }
    Write-DrillJson ([ordered]@{ utc = [DateTime]::UtcNow.ToString('o'); account = $startAccount }) 'account-start.json'
    Write-DrillLog ("CoreVideo account: tier $($startAccount.tier), running $($startAccount.runningTier), core watermark $($startAccount.watermark), enforcement $($startAccount.enforcement)")
    # What every output must show (landing L3 I-1): fixed at the start, so the live vcam read and the NDI sampling know it.
    $expectMark = Get-DrillWatermarkExpectation $startAccount
  }
  $notApplied = @(Test-DrillPreferencesApplied -Path $isolatedProfile.PreferencesPath -Expected $patch.Expected)
  Write-DrillJson ([ordered]@{ utc = [DateTime]::UtcNow.ToString('o'); applied = ($notApplied.Count -eq 0); problems = $notApplied }) 'preferences-applied.json'
  if ($notApplied.Count) { throw ('The app is not running on the patched isolated preferences; no output started: ' + ($notApplied -join '; ')) }
  # UVC discovery can return nothing at startup until the adapter's 2 s refresh,
  # so settle for up to 10 s before refusing (a false refusal of a gate run).
  $webcamMissing = @()
  if ($plan.WebcamExercised) { $null = Wait-DrillUntil 10 { $script:webcamMissing = @(Test-DrillWebcamPresent -WebcamSourceId $WebcamSourceId -Devices @((Get-DrillEnvelope).snapshot.captureDevices)); $script:webcamMissing.Count -eq 0 } }
  else { Write-DrillLog "Webcam not exercised (-NoWebcam): no device check; Program scene '$($plan.Scene)' with the motion clip alone" }
  if ($webcamMissing.Count) { throw ($webcamMissing -join '; ') }

  # Workload (Prepare-LiveWorkload.ps1).
  if ($plan.RemoteIds.Count -and $e.snapshot.meetingState -ne 'in_meeting') {
    # A refused join is most often an expired or revoked drill sign-in (the app clears it after invalid_grant): say the one step.
    try { Invoke-DrillAction 'zoom.join' @($MeetingUrl) }
    catch { throw ("The meeting join was refused ($($_.Exception.Message)). " + $(if ($needed = Get-DrillZoomSignInNeeded -Path $zoomTokenPath) { $needed } else { "If the drill's Zoom sign-in has expired, run scripts\qa\outputs-drill.ps1 -SignInZoom once." })) }
    Write-DrillLog 'Joining the meeting'
  }
  # Scene auto-take is disabled by the first-release policy; no legacy command is advertised.
  Invoke-DrillAction 'automation.autoAssignInputs.set' @($false)
  if ($plan.EngineRequired) { Invoke-DrillAction 'transport.engine.set' @($true) }
  else { Write-DrillLog 'Local sources only: the Zoom capture engine stays off (transport.engine.set is refused outside a meeting)' }
  foreach ($a in $plan.Assignments) { Invoke-DrillAction 'input.assign' @($a.slot, $a.source) }
  # #1070: catalog scenes (intro, speaker-slides) are deletable and the removal
  # persists in the profile, so the planned scene is verified on the rail before
  # it is cued. A missing one is restored once (scene.restoreStarters re-seeds
  # the catalog scene with its starter routes, so the `<scene>-1` route ids the
  # plan names exist again); still missing after that is a hard stop.
  $sceneRail = $null
  try { $sceneRail = @((Invoke-DrillQuery 'scene.list').data.scenes) }
  catch {
    if (-not (Test-DrillUnknownActionError $_.Exception.Message)) { throw }
    # Installed app predates scene.list: nothing to compare against, so the cue
    # itself stays the check (an unknown scene is still a refused cueWithRoutes).
    Write-DrillLog "scene.list is not supported by this install (predates #1070); scene check skipped, cueWithRoutes will refuse an unknown scene"
    $notes += "Installed app does not support scene.list (predates #1070); the planned scene '$($plan.Scene)' was not verified before cueing."
    $drill.notes = $notes; Write-DrillJson $drill 'drill.json'
  }
  $sceneProblems = @(if ($null -ne $sceneRail) { Get-DrillSceneProblems -Scene $plan.Scene -Scenes $sceneRail })
  if ($sceneProblems.Count) {
    Write-DrillLog "$($sceneProblems -join '; '); restoring starter scenes before cueing"
    Invoke-DrillAction 'scene.restoreStarters' @()
    $sceneProblems = @(Get-DrillSceneProblems -Scene $plan.Scene -Scenes @((Invoke-DrillQuery 'scene.list').data.scenes))
    if ($sceneProblems.Count) { throw ('Program scene unavailable after scene.restoreStarters; no output started: ' + ($sceneProblems -join '; ')) }
    # drill.json was written before the live phase; carry the restore into its notes.
    $notes += "Catalog scene '$($plan.Scene)' was missing from the profile (removed by the operator, #1070) and was restored by the drill before cueing."
    $drill.notes = $notes; Write-DrillJson $drill 'drill.json'
    Write-DrillLog "Scene '$($plan.Scene)' restored"
  }
  Invoke-DrillAction 'scene.cueWithRoutes' @($plan.Scene, $plan.Routes)
  $deadline = [DateTime]::UtcNow.AddSeconds(45)
  do {
    $state = Get-DrillState
    $routed = (@($state.nativeProgramVideoSources | ForEach-Object { $_.sourceId }) | Sort-Object) -join '|'
    $alreadyLive = $state.nativeActiveSceneId -eq $plan.Scene -and $routed -eq ($plan.ProgramSourceIds -join '|')
    if ($state.canTake -or $alreadyLive) { break }
    if ([DateTime]::UtcNow -gt $deadline) { throw 'Cue did not become ready to Take' }
    Start-Sleep -Milliseconds 200
  } while ($true)
  if (-not $alreadyLive) { Invoke-DrillAction 'transport.take' @() }
  if ($plan.RemoteIds.Count) {
    $sourceWarm = [IO.StreamWriter]::new((Join-Path $Out 'source-warmup.ndjson'), $false, [Text.UTF8Encoding]::new($false))
    $sourceClock = [Diagnostics.Stopwatch]::StartNew(); $sourceStable = $null
    try {
      do {
        $sourceProblems = @(Get-DrillRemoteWarmupProblems (Get-DrillEnvelope) $plan)
        $sourceWarm.WriteLine((@{ utc = [DateTime]::UtcNow.ToString('o'); reasons = $sourceProblems } | ConvertTo-Json -Compress)); $sourceWarm.Flush()
        if (-not $sourceProblems.Count) {
          if ($null -eq $sourceStable) { $sourceStable = $sourceClock.Elapsed.TotalSeconds }
          if ($sourceClock.Elapsed.TotalSeconds - $sourceStable -ge 30) { break }
        } else { $sourceStable = $null }
        if ($sourceClock.Elapsed.TotalSeconds -gt 300) { throw ('Remote sources not ready before Record: ' + ($sourceProblems -join '; ')) }
        Start-Sleep -Seconds 1
      } while ($true)
    } finally { $sourceWarm.Dispose() }
    Write-DrillLog 'All requested remotes ready before Record (30 s stable)'
  }
  if ($GraphicsFtb) {
    # NDI Program and the graphics key are outputs of this run: on before the
    # readiness wait, so both senders are part of every readiness sample.
    $titleState = Get-DrillFtbInstance (Get-DrillEnvelope).snapshot $script:DrillFtbTitleRowId
    if (Test-DrillFtbInstanceOnProgram $titleState) { throw 'The drill title is already on Program before the timeline; graphics.row.toggle would hide it.' }
    Invoke-DrillAction 'transport.ndi.set' @($true)
    Invoke-DrillAction 'transport.ndi.graphicsKey.set' @($true)
    Write-DrillLog 'NDI output and the NDI graphics key turned on'
  }
  Write-DrillLog 'Program routed; starting outputs'
  Invoke-DrillAction 'transport.record.set' @($true)
  if ($plan.Stream) { Invoke-DrillAction 'transport.stream.set' @($true) }

  # Readiness (Wait-Ready-Refreshed.ps1 + Run-PictureDiagnostic.ps1): every check true for 30 s, max 300 s.
  $warm = [IO.StreamWriter]::new((Join-Path $Out 'warmup.ndjson'), $false, [Text.UTF8Encoding]::new($false))
  $clock = [Diagnostics.Stopwatch]::StartNew(); $stable = $null
  try {
    do {
      $e = Get-DrillEnvelope
      $r = Test-DrillReadiness -Envelope $e -Plan $plan
      $warm.WriteLine((@{ utc = [DateTime]::UtcNow.ToString('o'); ready = $r.Ready; reasons = $r.Reasons } | ConvertTo-Json -Compress)); $warm.Flush()
      if ($r.Fatal) { throw $r.Fatal }
      if ($plan.Stream -and $sink.HasExited) { throw 'SRT sink died after stream start' }
      if ($r.Ready -and $plan.Stream -and -not ((Test-Path $received) -and (Get-Item $received).Length -gt 0)) { $r = [pscustomobject]@{ Ready = $false; Reasons = @('loopback sink has received nothing yet') } }
      if ($r.Ready) { if ($null -eq $stable) { $stable = $clock.Elapsed.TotalSeconds }; if ($clock.Elapsed.TotalSeconds - $stable -ge 30) { break } } else { $stable = $null }
      if ($clock.Elapsed.TotalSeconds -gt 300) { throw ('Outputs did not stabilize: ' + ($r.Reasons -join '; ')) }
      Start-Sleep -Seconds 1
    } while ($true)
  } finally { $warm.Dispose() }
  Write-DrillJson @{ utc = [DateTime]::UtcNow.ToString('o'); stableSeconds = 30; snapshot = $e.snapshot } 'recording-ready.json' 64
  Write-DrillLog 'Outputs ready (30 s stable)'

  # Collection (Collect-Identity.ps1).
  $null = [DrillPowerRequest]::SetThreadExecutionState(2147483651)
  $expectedEpoch = $e.snapshot.graphics.coreEpoch
  $ftbSteps = @('show', 'ftbOn', 'ftbOff', 'hide'); $ftbNext = 0; $ftbActions = @{}; $ftbFps = 0; $ftbBox = $null; $ndiEarlyExit = $false
  if ($GraphicsFtb) {
    # The key receiver measures alpha in the title's box. intervals.json is
    # written after the timeline, so the box is passed directly: the installed
    # template's bounds and default placement at the Program size (snapshot).
    $e = Get-DrillEnvelope
    $ftbFps = [int]$e.snapshot.programFrame.fps
    if ($ftbFps -le 0) { throw 'Program frame rate unavailable in the snapshot (programFrame.fps)' }
    $ftbBox = Get-DrillGraphicBox -Template $titleTemplate -Width ([int]$e.snapshot.programFrame.width) -Height ([int]$e.snapshot.programFrame.height)
    $graphicsDir = Join-Path $Out 'graphics'
    $boundsFile = Join-Path $graphicsDir 'key-bounds.json'
    Write-DrillJsonFile -Path $boundsFile -Value @(, $ftbBox)
    # NDI names: "<MACHINE> (<program name>)"; the program names come from the senders' runtimeDetail.
    $programName = Get-DrillNdiProgramName $e.snapshot 'ndi'
    $keyName = Get-DrillNdiProgramName $e.snapshot 'ndi-graphics'
    if (-not $programName -or -not $keyName) { throw 'NDI Program or key sender has no program name in the snapshot (runtimeDetail program="...")' }
    $found = @(); $sources = @{}
    for ($attempt = 0; $attempt -lt 5 -and $sources.Count -lt 2; $attempt++) {
      $ErrorActionPreference = 'Continue'
      $listing = & $python (Join-Path $PSScriptRoot 'ndi-find.py') --runtime $ndiRuntime --seconds 5 2>$null | Out-String
      $ErrorActionPreference = 'Stop'
      try { $found = @(($listing | ConvertFrom-Json).PSObject.Properties | ForEach-Object { [string]$_.Name }) } catch { $found = @() }
      $sources = @{}
      try { $sources.program = Select-DrillNdiSourceName -Found $found -ProgramName $programName -Machine $env:COMPUTERNAME; $sources.key = Select-DrillNdiSourceName -Found $found -ProgramName $keyName -Machine $env:COMPUTERNAME } catch { $sources = @{} }
    }
    if ($sources.Count -lt 2) {
      throw ("NDI sources '$programName' and '$keyName' of $env:COMPUTERNAME not both found after 5 searches (found: " + $(if ($found.Count) { $found -join ', ' } else { 'none' }) + ')')
    }
    $ndiDir = Join-Path $Out 'ndi'
    $null = New-Item -ItemType Directory -Path $ndiDir -Force
    foreach ($role in 'program', 'key') {
      $arguments = @(('"' + (Join-Path $PSScriptRoot 'ndi-receive.py') + '"'), '--source', ('"' + $sources[$role] + '"'), '--seconds', [string]$ndiSeconds,
        '--out', ('"' + $ndiDir + '"'), '--runtime', ('"' + $ndiRuntime + '"'))
      if ($role -eq 'key') { $arguments += @('--bounds', ('"' + $boundsFile + '"')) }
      # Landing L3 I-1: a licence build judges NDI Program and the NDI key for the watermark from every Nth frame.
      if ($licenceBuild) { $arguments += @('--watermark-every', [string](Get-DrillNdiWatermarkEvery -Seconds $ndiSeconds)) }
      $receiverStartUtc = [DateTime]::UtcNow   # before Start-Process: a lower bound of the receiver's own start
      $process = Start-Process -FilePath $python -ArgumentList $arguments -WindowStyle Hidden -PassThru `
        -RedirectStandardOutput (Join-Path $ndiDir "$role.stdout.json") -RedirectStandardError (Join-Path $ndiDir "$role.stderr.log")
      $null = $process.Handle
      if ($process.PriorityClass -ne 'Normal') { throw "NDI $role receiver is not at Normal priority ($($process.PriorityClass))" }
      $ndiReceivers += [pscustomobject]@{ Role = $role; Source = $sources[$role]; Process = $process; StartedUtc = $receiverStartUtc }
    }
    Write-DrillJsonFile -Path (Join-Path $graphicsDir 'captures.json') -Value ([ordered]@{ folder = $ndiDir; program = $sources.program; key = $sources.key
        programName = $programName; keyName = $keyName; seconds = $ndiSeconds; bounds = $ftbBox; fps = $ftbFps; startedUtc = [DateTime]::UtcNow.ToString('o')
        pids = [ordered]@{ program = $ndiReceivers[0].Process.Id; key = $ndiReceivers[1].Process.Id } })
    # First frame from each, so a capture that never connected stops the run before any graphic goes on air.
    foreach ($r in $ndiReceivers) {
      $index = Join-Path $ndiDir ((Get-DrillNdiFileStem $r.Source) + '.ndjson')
      if (-not (Wait-DrillUntil 20 { (Test-Path -LiteralPath $index) -and (Get-Item -LiteralPath $index).Length -gt 0 })) {
        throw "NDI $($r.Role) receiver got no frame from '$($r.Source)' within 20 s (see ndi\$($r.Role).stderr.log)"
      }
    }
    Write-DrillLog "NDI captures running: '$($sources.program)' and '$($sources.key)' (key box $($ftbBox.x),$($ftbBox.y) $($ftbBox.width)x$($ftbBox.height)), $ndiSeconds s"
  }
  $receiverDir = Join-Path $Out 'os-camera'
  $receiverSeconds = 45 + $Seconds + 55
  if ($plan.Camera) {
    $null = New-Item -ItemType Directory -Path $receiverDir
    Invoke-DrillAction 'transport.virtualcam.set' @($true)
    $deadline = [DateTime]::UtcNow.AddSeconds(20)
    do {
      $e = Get-DrillEnvelope
      $cameras = @($e.snapshot.captureDevices | Where-Object { $_.name -like 'CoreVideo Pro Camera*' })
      if ($e.available -and $cameras.Count -eq 1 -and $cameras[0].PSObject.Properties['nativeDeviceId'] -and $cameras[0].nativeDeviceId) { break }
      if ([DateTime]::UtcNow -gt $deadline) { throw 'Registered Windows camera did not appear in device discovery within 20 s' }
      Start-Sleep -Milliseconds 300
    } while ($true)
    $device = $cameras[0].nativeDeviceId
    $cameraArguments = @(('"' + $device + '"'), [string]$receiverSeconds)
    if ($GraphicsFtb) {
      # vcam SAMPLED (no full-frame capture exists): the receiver also records the
      # luma at fixed points of every frame, at least 96 inside the title's box at
      # the vcam's 1920x1080. The judge reads graphics\vcam-sampling.json.
      $vcamBox = Get-DrillGraphicBox -Template $titleTemplate -Width 1920 -Height 1080
      $vcamPoints = New-DrillVcamSamplePoints -Box $vcamBox
      $pointsFile = Join-Path $receiverDir 'picture-points.txt'
      Write-DrillVcamSamplePoints -Path $pointsFile -Points $vcamPoints.Points
      Write-DrillJsonFile -Path (Join-Path $Out 'graphics\vcam-sampling.json') -Value ([ordered]@{ box = $vcamBox; inBox = $vcamPoints.InBox
          points = $vcamPoints.Points; pointsFile = $pointsFile; note = 'SAMPLED, not full-frame: a leak between the points is not seen' })
      $cameraArguments += @('--picture-points', ('"' + $pointsFile + '"'))
    }
    $cameraStartedUtc = [DateTime]::UtcNow   # before Start-Process: a lower bound of the receiver's own start
    $receiver = Start-Process -FilePath $CameraReceiver -ArgumentList $cameraArguments -WindowStyle Hidden -PassThru `
      -RedirectStandardOutput (Join-Path $receiverDir 'receiver.ndjson') -RedirectStandardError (Join-Path $receiverDir 'receiver.stderr.log')
    $null = $receiver.Handle
    if ($receiver.PriorityClass -ne 'Normal') { throw "OS camera receiver is not at Normal priority ($($receiver.PriorityClass))" }
    Write-DrillJson ([ordered]@{ startedUtc = [DateTime]::UtcNow.ToString('o'); deviceId = $device; requestedSeconds = $receiverSeconds; receiverPid = $receiver.Id
        priorityClass = $receiver.PriorityClass.ToString(); receiverSha256 = (Get-FileHash $CameraReceiver).Hash }) 'os-camera\identity.json'
    # First frame, then prove the registered source serves the installed DLL.
    $launchInfo = Get-Content (Join-Path $Out 'launch.json') -Raw | ConvertFrom-Json
    $expectedDll = if ($launchInfo.cameraSha256) { 'C:\Program Files\Common Files\CoreVideoProCamera\' + $launchInfo.cameraSha256.ToLowerInvariant() + '\corevideo-virtualcam.dll' } else { $null }
    $deadline = [DateTime]::UtcNow.AddSeconds(35); $firstFrame = $false
    do {
      if ($receiver.HasExited) { throw "OS camera receiver exited before capture (exit $($receiver.ExitCode))" }
      $stderr = Join-Path $receiverDir 'receiver.stderr.log'
      if (-not $firstFrame -and (Test-Path $stderr) -and (Get-Content $stderr -Raw) -match '\[receiver\] first-frame identity=[0-9]+') {
        $header = Get-Content (Join-Path $receiverDir 'receiver.ndjson') -TotalCount 1 | ConvertFrom-Json
        if ($header.receiverMode -ne 'os-camera' -or $header.width -ne 1920 -or $header.height -ne 1080 -or $header.fpsNumerator -ne 60 -or $header.fpsDenominator -ne 1) { throw 'OS receiver negotiated the wrong format/cadence' }
        $firstFrame = $true
      }
      if ($firstFrame -and $expectedDll) {
        # Plain strings only: see Get-DrillCameraServingProof for the wedge this avoids.
        $serve = [string[]]@(Get-Content 'C:\ProgramData\CoreVideoPro\vcam-serve.log' -Tail 3000 -ErrorAction SilentlyContinue)
        $proof = Get-DrillCameraServingProof -ServeLines $serve -ExpectedDll $expectedDll
        if ($proof) { Write-DrillJson $proof 'camera-serving-identity.json'; break }
      }
      if ([DateTime]::UtcNow -gt $deadline) {
        if (-not $firstFrame) { throw 'OS camera receiver produced no first frame within 35 s' }
        Write-DrillJson ([ordered]@{ expectedDll = $expectedDll; error = 'Registered OS source did not prove the expected DLL and active retained reads'; utc = [DateTime]::UtcNow.ToString('o') }) 'camera-serving-identity-failure.json'
        Write-DrillLog 'WARNING: camera serving module not proven; the OS camera will be NOT JUDGED'
        break
      }
      Start-Sleep -Milliseconds 250
    } while ($true)
    Write-DrillLog 'OS camera receiver capturing'
  }

  # Every capture must outlast what it is judged over by 10 s, checked before
  # any graphics action on Program: the NDI captures and the camera past the
  # graphics timeline's end, the camera also past the measured interval's end.
  $collectionStartUtc = [DateTime]::UtcNow
  $planned = @()
  if ($plan.Camera) { $planned += [pscustomobject]@{ Name = 'OS camera receiver'; StartedUtc = $cameraStartedUtc; Seconds = $receiverSeconds } }
  foreach ($r in $ndiReceivers) { $planned += [pscustomobject]@{ Name = "NDI $($r.Role) receiver"; StartedUtc = $r.StartedUtc; Seconds = $ndiSeconds } }
  $coverageProblems = @()
  if ($GraphicsFtb) { $coverageProblems += @(Get-DrillReceiverCoverageProblems -Receivers $planned -RequiredEndUtc (Get-DrillFtbTimelineEndUtc -CollectionStartUtc $collectionStartUtc) -Covering 'the graphics timeline') }
  if ($plan.Camera) { $coverageProblems += @(Get-DrillReceiverCoverageProblems -Receivers @($planned[0]) -RequiredEndUtc $collectionStartUtc.AddSeconds(45 + $Seconds) -Covering 'the measured interval') }
  Write-DrillJsonFile -Path (Join-Path $Out 'receiver-coverage.json') -Value ([ordered]@{ collectionStartUtc = $collectionStartUtc.ToString('o')
      receivers = @($planned | ForEach-Object { [ordered]@{ name = $_.Name; startedUtc = $_.StartedUtc.ToString('o'); seconds = $_.Seconds } }); problems = $coverageProblems })
  if ($coverageProblems.Count) { throw ('Receiver coverage too short; no graphics action was sent: ' + ($coverageProblems -join '; ')) }
  # The loop waits for every receiver, so it gives up only 60 s after the latest planned end of any of them.
  $collectionDeadlineUtc = Get-DrillCollectionDeadlineUtc -Receivers $planned -CollectionStartUtc $collectionStartUtc -Seconds ($Seconds + $showLatencySeconds)
  $samples = [IO.StreamWriter]::new((Join-Path $Out 'samples.ndjson'), $false, [Text.UTF8Encoding]::new($false))
  $throughout = New-DrillThroughout -Plan $plan
  $progress = @{}
  # #935: measured encoder cost (supplementary). The core is the installed
  # corevideo-native.exe the shell spawned; if it cannot be found, CPU is null.
  $costRecord = New-DrillEncoderCostRecord -LogicalProcessors ([Environment]::ProcessorCount)
  $coreExe = Join-Path $InstallRoot 'corevideo-native.exe'
  $coreProcess = @(Get-Process corevideo-native -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $coreExe }) | Select-Object -First 1
  if (-not $coreProcess) { Write-DrillLog 'WARNING: installed corevideo-native.exe not found; core CPU will be reported as not measured' }
  $lastCpuMs = $null; $lastWallMs = $null; $lastStreams = @()
  $clock = [Diagnostics.Stopwatch]::StartNew(); $start = $null; $end = $null; $startElapsed = $null; $showLatencyDone = $false
  $renderSizeProblems = [ordered]@{}; $renderSizeSamples = 0
  try {
    do {
      $e = Get-DrillEnvelope
      $broken = Test-DrillInvariant -Envelope $e -Plan $plan -ExpectedEpoch $expectedEpoch
      if ($broken) { throw $broken }
      if ($plan.Stream -and $sink.HasExited) { throw 'SRT sink exited during measurement' }
      if ($plan.Camera -and $receiver.HasExited -and -not $end) { throw "OS camera receiver exited during measurement (exit $($receiver.ExitCode))" }
      $elapsedMs = $clock.Elapsed.TotalMilliseconds
      $inInterval = $null -ne $start -and $null -eq $end
      $sample = Update-DrillThroughout -Throughout $throughout -Envelope $e -Plan $plan -Progress $progress -ElapsedMs $elapsedMs -Measuring $inInterval
      $cpuMs = $null
      if ($coreProcess) { try { $coreProcess.Refresh(); if (-not $coreProcess.HasExited) { $cpuMs = $coreProcess.TotalProcessorTime.TotalMilliseconds } } catch { $cpuMs = $null } }
      $streamsNow = @($e.snapshot.recording.streams)
      if ($inInterval) {
        $cost = Get-DrillEncoderCost -PreviousCpuMs $lastCpuMs -CurrentCpuMs $cpuMs -PreviousWallMs $lastWallMs -CurrentWallMs $elapsedMs `
          -LogicalProcessors ([Environment]::ProcessorCount) -PreviousStreams $lastStreams -CurrentStreams $streamsNow
        Add-DrillEncoderCost -Record $costRecord -Interval $cost
      }
      $lastCpuMs = $cpuMs; $lastWallMs = $elapsedMs; $lastStreams = $streamsNow
      if ($LiveCanvasChange -and $inInterval -and $canvasNext -lt @($renderSizes.liveCanvasChange).Count -and
          $clock.Elapsed.TotalSeconds -ge $startElapsed + $renderSizes.liveCanvasChange[$canvasNext].atSeconds) {
        # The switch: counters just before, the action, then every snapshot for 3 s (50 ms apart).
        $target = [string]$renderSizes.liveCanvasChange[$canvasNext].canvas
        $before = Get-DrillSwitchCounters $e.snapshot
        $sentUtc = [DateTime]::UtcNow
        $refusal = $null
        try { Invoke-DrillAction 'output.canvas.set' @($target) } catch { $refusal = $_.Exception.Message }
        $trace = @(); $reachedMs = $null; $switchWatch = [Diagnostics.Stopwatch]::StartNew()
        while ($switchWatch.Elapsed.TotalMilliseconds -lt 3000) {
          try {
            $burst = Get-DrillEnvelope
            $switchRow = Get-DrillSwitchCounters $burst.snapshot
            $trace += [ordered]@{ ms = [math]::Round($switchWatch.Elapsed.TotalMilliseconds); counters = $switchRow }
            if ($null -eq $reachedMs -and $switchRow.programFrame.size -eq $target) { $reachedMs = [math]::Round($switchWatch.Elapsed.TotalMilliseconds) }
          } catch { }
          Start-Sleep -Milliseconds 50
        }
        $canvasSwitches += [ordered]@{ from = $currentCanvas; to = $target; sentUtc = $sentUtc.ToString('o'); refusal = $refusal
          programReachedTargetMs = $reachedMs; before = $before; after = $(if ($trace.Count) { $trace[-1].counters } else { $null }); trace = $trace }
        Write-DrillLog "Live canvas change: $currentCanvas -> $target$(if ($refusal) { " REFUSED: $refusal" } else { "; Program at $target after $reachedMs ms" })"
        $currentCanvas = $target; $renderSizes.canvas = $target; $canvasNext++; $lastSwitchElapsed = $clock.Elapsed.TotalSeconds
        Write-DrillJsonFile -Path (Join-Path $Out 'canvas-switches.json') -Value @($canvasSwitches)
        $e = Get-DrillEnvelope
      }
      if ($renderSizes -and $inInterval -and $clock.Elapsed.TotalSeconds -ge $lastSwitchElapsed + 2) {
        foreach ($problem in @(Get-DrillRenderSizeProblems -Snapshot $e.snapshot -Sizes $renderSizes)) {
          if (-not $renderSizeProblems.Contains($problem)) { $renderSizeProblems[$problem] = $row.utc; Write-DrillLog "Render sizes: $problem" }
        }
        $renderSizeSamples++
      }
      $row = Get-DrillSampleRow -Envelope $e -ElapsedMs $elapsedMs -Checks $sample.Checks -Sources $sample.Sources
      $samples.WriteLine(($row | ConvertTo-Json -Depth 12 -Compress)); $samples.Flush()
      if ($null -eq $start -and $clock.Elapsed.TotalSeconds -ge 45) { $start = @{ utc = $row.utc; qpc = $row.qpc }; $startElapsed = $clock.Elapsed.TotalSeconds; Write-DrillLog 'Measured interval started' }
      if ($outage -and $null -ne $startElapsed) {
        # A failed renewal request or state read is evidence, never a reason to stop collecting the outputs.
        try { Invoke-DrillOutageStep -SinceStart ($clock.Elapsed.TotalSeconds - $startElapsed) } catch { Write-DrillLog "WARNING: platform outage step failed: $($_.Exception.Message)" }
      }
      if ($GraphicsFtb -and $null -ne $startElapsed -and $ftbNext -lt $ftbSteps.Count -and
          $clock.Elapsed.TotalSeconds -ge $startElapsed + $script:DrillFtbTimeline[$ftbSteps[$ftbNext]]) {
        $step = $ftbSteps[$ftbNext]
        $ftbActions[$step] = Invoke-DrillFtbStep $step
        Write-DrillLog ("Graphics timeline: $step sent after frame $($ftbActions[$step].frameBefore); observed " +
          (($ftbActions[$step].Keys | Where-Object { $_ -notin @('utc', 'frameBefore') } | Sort-Object | ForEach-Object { "$_=$($ftbActions[$step][$_])" }) -join ' '))
        $ftbNext++
        if ($ftbNext -eq $ftbSteps.Count) {
          [string[]]$ftbOutputs = @('Program recording')
          if ($plan.Stream) { $ftbOutputs += 'Stream' }
          $ftbOutputs += @('NDI Program', 'NDI key')
          $intervals = New-DrillFtbIntervals -Actions $ftbActions -Fps $ftbFps -Bounds $ftbBox -Outputs $ftbOutputs
          Write-DrillJsonFile -Path (Join-Path $Out 'graphics\intervals.json') -Value $intervals
          Write-DrillLog ('Graphics timeline complete; intervals.json written' + $(if (@($intervals.planProblems).Count) { ' with plan problems: ' + (@($intervals.planProblems) -join '; ') } else { '' }))
        }
      }
      if ($GraphicsFtb -and -not $ndiEarlyExit -and $ftbNext -lt $ftbSteps.Count -and @($ndiReceivers | Where-Object { $_.Process.HasExited }).Count) {
        $ndiEarlyExit = $true
        Write-DrillLog 'WARNING: an NDI receiver exited before the graphics timeline finished; its FTB rows will be NOT JUDGED'
      }
      if ($licenceBuild -and $expectMark -and $plan.Camera -and -not $vcamMark -and $null -ne $startElapsed -and $clock.Elapsed.TotalSeconds -ge $startElapsed + 30) {
        # Landing L3 I-1: the vcam (and so the Zoom send) is judged from the mapping the camera DLL serves, read 10 times 1 s apart
        # (read-only, seqlock-safe) while the OS camera receiver takes frames; in the background, so collection never waits on it.
        $vcamDir = Join-Path $Out 'os-camera'
        $vcamMark = Start-Process -FilePath $python -WindowStyle Hidden -PassThru -ArgumentList @(('"' + (Join-Path $PSScriptRoot 'watermark-verdict.py') + '"'),
            '--expect', $expectMark, '--shm-reads', '10', '--shm-interval', '1', '--quiet-frames', '--json', ('"' + (Join-Path $vcamDir 'watermark-vcam.json') + '"'),
            ('"' + (Get-DrillVcamMappingPath) + '"')) -RedirectStandardOutput (Join-Path $vcamDir 'watermark-vcam.stdout.json') -RedirectStandardError (Join-Path $vcamDir 'watermark-vcam.stderr.log')
        $null = $vcamMark.Handle
        Write-DrillLog "Watermark: reading the vcam mapping ($(Get-DrillVcamMappingPath)) for '$expectMark', 10 reads 1 s apart"
      }
      if ($null -eq $end -and $null -ne $startElapsed -and $clock.Elapsed.TotalSeconds -ge $startElapsed + $Seconds) {
        $end = @{ utc = $row.utc; qpc = $row.qpc }
        $m = [ordered]@{ start = $start; end = $end; qpcFrequency = [Diagnostics.Stopwatch]::Frequency; minimumSeconds = $Seconds
          expectedRemoteIds = $plan.RemoteIds; expectedProgramSourceIds = $plan.ProgramSourceIds }
        foreach ($k in $throughout.Keys) { $m[$k] = $throughout[$k] }
        $m.encoderCost = ConvertTo-DrillEncoderCostJson -Record $costRecord
        Write-DrillJson $m 'measurement.json'
        if ($renderSizes) {
          $sizeProblems = @($renderSizeProblems.Keys | ForEach-Object { [string]$_ })
          if ($renderSizeSamples -eq 0) { $sizeProblems += 'no snapshot sampled in the measured interval' }
          Write-DrillJson ([ordered]@{ sizes = $renderSizes; samples = $renderSizeSamples; problems = $sizeProblems
              firstSeenUtc = $renderSizeProblems }) 'render-sizes.json'
        }
        Write-DrillLog 'Measured interval complete'
      }
      $ndiDone = -not $GraphicsFtb -or ($ftbNext -eq $ftbSteps.Count -and -not @($ndiReceivers | Where-Object { -not $_.Process.HasExited }).Count)
      # -PlatformOutage: the last renewal (due at the end of the interval) gets its outcome before collection stops (at most 45 s).
      if ($end -and (-not $plan.Camera -or $receiver.HasExited) -and $ndiDone -and -not ($outage -and $outage.Pending)) {
        # #1716: the Show latency presses, once nothing judged can see them (the measured interval is over and the NDI captures,
        # which judge the key over their whole length, have ended). Outputs are still running, so every press is delivered.
        if ($ShowLatencyPresses -gt 0 -and -not $showLatencyDone) {
          $showLatencyDone = $true
          try { Invoke-DrillShowLatencyPresses $ShowLatencyPresses -NewRevision:$ShowLatencyNewRevision }
          catch { Write-DrillLog "WARNING: Show latency presses stopped: $($_.Exception.Message)" }
        }
        break
      }
      if ([DateTime]::UtcNow -gt $collectionDeadlineUtc) { throw "Receivers did not complete normally by $($collectionDeadlineUtc.ToString('o')) (OS camera and NDI captures)" }
      Start-Sleep -Seconds 1
    } while ($true)
  } finally { $samples.Dispose() }
  if ($vcamMark) {
    if (-not $vcamMark.WaitForExit(60000)) { Stop-Process -Id $vcamMark.Id -ErrorAction SilentlyContinue; Write-DrillLog 'WARNING: the vcam watermark read did not finish in 60 s; it is NOT JUDGED' }
    else { $vcamMark.Refresh(); $vcamExit = $vcamMark.ExitCode; Write-DrillLog "Watermark: vcam read exit $vcamExit (os-camera\watermark-vcam.json)" }
  }
  if ($plan.Camera) {
    $receiver.WaitForExit(); $receiver.Refresh()
    Write-DrillJson ([ordered]@{ pid = $receiver.Id; exitCode = $receiver.ExitCode; completedUtc = [DateTime]::UtcNow.ToString('o') }) 'os-camera\result.json'
    $receiver = $null
  }
  if ($ndiReceivers.Count) {
    foreach ($r in $ndiReceivers) { $r.Process.WaitForExit(); $r.Process.Refresh() }
    Write-DrillJsonFile -Path (Join-Path $Out 'graphics\ndi-receivers.json') -Value @($ndiReceivers | ForEach-Object { [ordered]@{ role = $_.Role; source = $_.Source; pid = $_.Process.Id; exitCode = $_.Process.ExitCode } })
    $ndiReceivers = @()
  }
  $e.snapshot | ConvertTo-Json -Depth 64 -Compress | Set-Content -LiteralPath (Join-Path $Out 'pre-stop.json') -Encoding UTF8
  $measured = $true
} catch {
  $failure = $_.Exception.Message
  Write-DrillLog "COLLECTION FAILED: $failure"
  Write-DrillJson ([ordered]@{ utc = [DateTime]::UtcNow.ToString('o'); error = $failure; at = $_.InvocationInfo.PositionMessage }) 'collection-failure.json'
} finally {
  # Runs on success, on failure and on Ctrl-C. Order: stop outputs and wait for
  # them to finalize, stop the sink, close the app only once the close guard has
  # nothing to ask. Nothing of the owner's is restored: nothing was touched.
  $null = [DrillPowerRequest]::SetThreadExecutionState(2147483648)
  foreach ($name in $envNames) { [Environment]::SetEnvironmentVariable($name, $savedEnv[$name], 'Process') }
  if ($outage) {
    # A renewal still waiting for its outcome gets one last read; then the proxy goes back to pass so the app can close cleanly.
    try { if ($outage.Pending) { Resolve-DrillOutagePending -Force } } catch { }
    try { $null = Invoke-RestMethod "$proxyUrl/__mode" -Method Post -Body '{"mode":"pass"}' -ContentType application/json -TimeoutSec 5 } catch { }
    $outageVerdict = Get-DrillOutageVerdict -Mode $PlatformOutage -Records @($outage.Records) -StartAccount $startAccount
    try { Write-DrillJsonFile -Path (Join-Path $outageDir 'verdict.json') -Value $outageVerdict } catch { }
    Write-DrillLog ("Platform outage ($PlatformOutage): " + $(if ($outageVerdict.passed) { 'PASS' } else { 'FAIL: ' + ($outageVerdict.problems -join '; ') }))
  }
  if ($receiver -and -not $receiver.HasExited) {
    Write-DrillJson @{ utc = [DateTime]::UtcNow.ToString('o'); receiverPid = $receiver.Id; reason = 'Drill stopped early; receiver cancelled, not a completed capture' } 'os-camera\cancelled.json'
    Stop-Process -Id $receiver.Id -ErrorAction SilentlyContinue
  }
  $running = @($ndiReceivers | Where-Object { -not $_.Process.HasExited })
  if ($running.Count) {
    try { Write-DrillJsonFile -Path (Join-Path $Out 'graphics\ndi-cancelled.json') -Value ([ordered]@{ utc = [DateTime]::UtcNow.ToString('o'); pids = @($running | ForEach-Object { $_.Process.Id })
          reason = 'Drill stopped early; NDI receivers cancelled, not completed captures' }) } catch { }
    foreach ($r in $running) { Stop-Process -Id $r.Process.Id -ErrorAction SilentlyContinue }
  }
  $stopProblems = @()
  if ($app -and -not $app.HasExited) {
    # Collect-Identity order: stream, record (finalize), trace, camera, engine.
    # The stream stops alone and first, the operator's way: transport.stream.set false is the Stream
    # button's path (a graceful stop: drain, and on SRT the #1707 hold for the receiver). Its stop
    # record is kept (stream-stop.json) before anything else stops, so the judge can read the drain
    # and the hold the receiver actually got.
    $streamStopWatch = [Diagnostics.Stopwatch]::StartNew()
    try { Invoke-DrillAction 'transport.stream.set' @($false) } catch { $stopProblems += "transport.stream.set failed: $($_.Exception.Message)" }
    if ($plan.Stream) {
      $script:streamStops = @()
      $stopped = Wait-DrillUntil 15 { $script:streamStops = @(Get-DrillStreamStopRecords (Get-DrillEnvelope).snapshot); $script:streamStops.Count -gt 0 }
      $streamStopEvidence = New-DrillStreamStopEvidence -Records @($script:streamStops) -Stopped ([bool]$stopped) -WaitedMs $streamStopWatch.ElapsedMilliseconds
      Write-DrillJson $streamStopEvidence.record 'stream-stop.json'
      if ($streamStopEvidence.warning) { Write-DrillLog $streamStopEvidence.warning }   # a note for the judge, never a stop problem
      else { Write-DrillLog ('Stream stopped: ' + (@($script:streamStops | ForEach-Object { "$($_.destination) units=$($_.lastStop.videoUnitsWritten) holdMs=$($_.lastStop.holdMs) ffmpegTerminated=$($_.lastStop.ffmpegTerminated) stopMs=$($_.lastStop.stopMs)" }) -join '; ')) }
    }
    try { Invoke-DrillAction 'transport.record.set' @($false) } catch { $stopProblems += "transport.record.set failed: $($_.Exception.Message)" }
    $finalized = Wait-DrillUntil 90 {
      $r = (Get-DrillEnvelope).snapshot.recording
      $null -eq $r -or $null -eq $r.lifecycle -or $r.lifecycle.finalized -or $r.lifecycle.state -in @('completed', 'failed', 'idle')
    }
    if (-not $finalized) { $stopProblems += 'recording did not finalize within 90 s' }
    try {
      $evidence = (Get-DrillEnvelope).snapshot.deliveryEvidence
      if ($evidence.enabled -and -not $evidence.captureComplete -and $evidence.stopEvent) {
        $stopEvent = [Threading.EventWaitHandle]::OpenExisting($evidence.stopEvent); $null = $stopEvent.Set(); $stopEvent.Dispose()
      }
    } catch { $stopProblems += "trace stop failed: $($_.Exception.Message)" }
    # transport.engine.set false on an engine that is already off answers ok (RunTransportSet short-circuits on current == target).
    foreach ($action in 'transport.virtualcam.set', 'transport.engine.set') { try { Invoke-DrillAction $action @($false) } catch { $stopProblems += "$action failed: $($_.Exception.Message)" } }
    if ($GraphicsFtb) {
      # Fade to black off (a run stopped mid-timeline), then the key before NDI
      # itself (the key refuses a change while NDI is off): the close guard
      # counts the NDI senders as live outputs.
      foreach ($action in 'transport.ftb.set', 'transport.ndi.graphicsKey.set', 'transport.ndi.set') { try { Invoke-DrillAction $action @($false) } catch { $stopProblems += "$action failed: $($_.Exception.Message)" } }
    }
    if (-not (Wait-DrillUntil 30 { $d = (Get-DrillEnvelope).snapshot.deliveryEvidence; -not $d.enabled -or $d.captureComplete })) { $stopProblems += 'trace did not finalize within 30 s' }
    try { if ((Get-DrillEnvelope).snapshot.meetingState -eq 'in_meeting') { Invoke-DrillAction 'zoom.leave' @() } } catch { }
    $script:closeReasons = @('not evaluated')
    $safe = Wait-DrillUntil 60 { $script:closeReasons = @(Test-DrillSafeToClose (Get-DrillState) (Get-DrillEnvelope).snapshot); $script:closeReasons.Count -eq 0 }
    try { (Get-DrillEnvelope).snapshot | ConvertTo-Json -Depth 64 -Compress | Set-Content -LiteralPath (Join-Path $Out $(if ($measured -and -not $stopProblems.Count) { 'finalized.json' } else { 'stopped.json' })) -Encoding UTF8 } catch { }
    if ($stopProblems.Count -and $measured) {
      $failure = 'Stop/finalize failed: ' + ($stopProblems -join '; ')
      Write-DrillJson ([ordered]@{ utc = [DateTime]::UtcNow.ToString('o'); error = $failure }) 'collection-failure.json'
    }
    Write-DrillLog $(if ($stopProblems.Count) { 'Outputs stop problems: ' + ($stopProblems -join '; ') } else { 'Outputs stopped; recording and trace finalized' })
  }
  if ($sink) {
    # The sink ends by itself at EOF: the sender's stop closes the SRT connection and the sink's
    # FFmpeg finishes its last packet and exits. Only a sink still running after 20 s is ended, and
    # that is recorded (its last packet may then be cut short).
    $sinkWatch = [Diagnostics.Stopwatch]::StartNew()
    $atEof = $sink.WaitForExit(20000)
    if (-not $atEof) {
      Write-DrillLog 'WARNING: the SRT sink did not reach EOF within 20 s of the stop; ending it (its last packet may be cut short)'
      Stop-Process -Id $sink.Id -ErrorAction SilentlyContinue; $null = $sink.WaitForExit(10000)
    }
    $bytes = if (Test-Path (Join-Path $Out 'stream-received.ts')) { (Get-Item (Join-Path $Out 'stream-received.ts')).Length } else { 0 }
    $sinkExit = $null; try { $sinkExit = $sink.ExitCode } catch { }
    Write-DrillJson ([ordered]@{ bytes = $bytes; stoppedUtc = [DateTime]::UtcNow.ToString('o'); exitedAtEof = $atEof; killed = (-not $atEof)
        exitCode = $sinkExit; waitedMs = $sinkWatch.ElapsedMilliseconds }) 'srt-sink-stopped.json'
  }
  if ($app -and -not $app.HasExited) {
    if ($safe) {
      $null = $app.CloseMainWindow()   # WM_CLOSE: the guard has nothing to ask now
      $null = $app.WaitForExit(45000)
    } else {
      Write-DrillLog ('NOT sending WM_CLOSE: outputs still live (' + ($script:closeReasons -join '; ') + '); it would raise the close prompt')
    }
  }
  if ($app -and -not $app.HasExited) {
    Write-DrillLog 'Waiting up to 10 min for the app to exit (close it yourself if it asked a question)'
    $null = $app.WaitForExit(600000)
  }
  if ($ownerCrashListed) {
    # Metadata only; nothing is deleted. A change means Windows wrote a crash dump of this run into the owner's folder.
    $ownerCrashChanges = @(Compare-DrillFolderListing -Before $ownerCrashBefore -After @(Get-DrillFolderListing -Path (Get-DrillOwnerCrashFolder -OwnerLocalAppData $env:LOCALAPPDATA)))
    # appExited false: the listing was taken with the app still running after the 10-minute wait, so a later crash is not covered.
    $appExited = -not $app -or $app.HasExited
    $drill.ownerCrashCheck = [ordered]@{ folder = (Get-DrillOwnerCrashFolder -OwnerLocalAppData $env:LOCALAPPDATA); unchanged = ($ownerCrashChanges.Count -eq 0)
      changes = $ownerCrashChanges; checkedUtc = [DateTime]::UtcNow.ToString('o'); appExited = $appExited
      when = $(if ($appExited) { 'after the app exited' } else { 'with the app still running (it did not exit within 10 minutes): a later crash is not covered' })
      note = $(if ($ownerCrashChanges.Count) { 'OWNER FOLDER CHANGED: a crash dump from this run is in the owner''s crashes folder. Nothing was deleted; the owner decides.' } else { 'unchanged' }) }
    try { Write-DrillJson $drill 'drill.json' } catch { }
    if ($ownerCrashChanges.Count) {
      Write-DrillLog ('!!! OWNER CRASHES FOLDER CHANGED during the run (nothing deleted): ' + ($ownerCrashChanges -join '; '))
      Write-Host "!!! The owner's crashes folder changed during the drill: $($ownerCrashChanges -join '; ')" -ForegroundColor Red
    } else { Write-DrillLog "Owner crashes folder unchanged (metadata only)" }
  }
  if ($proxy -and -not $proxy.HasExited) { Stop-Process -Id $proxy.Id -ErrorAction SilentlyContinue }
  if ($vcamMark -and -not $vcamMark.HasExited) { Stop-Process -Id $vcamMark.Id -ErrorAction SilentlyContinue }
  if ($stagedClip) {
    try { Remove-DrillMediaClip -Path $stagedClip; Write-DrillLog 'Motion clip removed from the isolated media bin' }
    catch { Write-DrillLog "WARNING: staged clip NOT removed from the isolated media bin ($stagedClip): $($_.Exception.Message)" }
  }
  try { $self.PriorityClass = $savedPriority } catch { }
}

# ---------------------------------------------------------------- offline verdict
Write-DrillLog 'Judging outputs offline'
& $python (Join-Path $PSScriptRoot 'outputs-drill-judge.py') $Out
$judgeExit = $LASTEXITCODE
if (-not (Test-Path (Join-Path $Out 'verdict.json'))) { throw 'Judge did not write verdict.json' }
Write-DrillLog "Verdict: $((Get-Content (Join-Path $Out 'verdict.json') -Raw | ConvertFrom-Json).overall) (see summary.txt)"
$licenceExit = 0
$enforcementProblem = $null
if ($licenceBuild) {
  # Landing L3 I-2: the assemblies say this is a licence build (a dev build carries the same variables); only the app's own
  # account.enforcement says it enforces.
  $enforcementProblem = Get-DrillLicenceEnforcementProblem $startAccount
  if ($enforcementProblem) { Write-DrillLog "Licence FAIL: $enforcementProblem"; $licenceExit = 1 }
}
if ($licenceBuild -and $measured) {
  # Task 12, landing L3 I-1: every owner-ruled output carries exactly the watermark the core reported at the start: the recordings and
  # ISO files, the stream capture, the vcam (and so the Zoom send), NDI Program and the NDI key. An output this run did not judge is
  # named NOT JUDGED, and NOT JUDGED fails the run: it never passes on the recordings alone.
  $ndiMark = Get-DrillNdiWatermarkCaptures -CapturesJson (Join-Path $Out 'graphics\captures.json')
  $vcamJson = Join-Path $Out 'os-camera\watermark-vcam.json'
  $markInputs = Get-DrillWatermarkInputs -RecordingFolder $plan.RecordingFolder `
    -StreamCapture $(if ($plan.Stream) { Join-Path $Out 'stream-received.ts' } else { $null }) `
    -VcamVerdict $(if ($null -ne $vcamExit) { $vcamJson } else { $null }) -NdiProgramCapture $ndiMark.Program -NdiKeyCapture $ndiMark.Key
  $markExits = @{}
  if ($expectMark) {
    $ErrorActionPreference = 'Continue'
    if (@($markInputs.Files).Count) {
      $null = & $python (Join-Path $PSScriptRoot 'watermark-verdict.py') --expect $expectMark --every 60 --quiet-frames --json (Join-Path $Out 'watermark-verdict.json') @($markInputs.Files)
      $markExits.files = $LASTEXITCODE
    }
    if (@($markInputs.KeyFiles).Count) {
      # The NDI key: straight alpha, whose clean corner is transparent (watermark-verdict.py --key).
      $null = & $python (Join-Path $PSScriptRoot 'watermark-verdict.py') --expect $expectMark '--key' --quiet-frames --json (Join-Path $Out 'watermark-verdict-key.json') @($markInputs.KeyFiles)
      $markExits.key = $LASTEXITCODE
    }
    $ErrorActionPreference = 'Stop'
    if ($markInputs.VcamVerdict) { $markExits.vcam = $vcamExit }
  }
  $markSection = Get-DrillWatermarkSection -Expect $expectMark -Fact $(if ($startAccount) { [string]$startAccount.watermark } else { $null }) -Inputs $markInputs -Exits $markExits
  Write-DrillJson ([ordered]@{ utc = [DateTime]::UtcNow.ToString('o'); enforcement = $(if ($startAccount) { $startAccount.enforcement } else { $null })
      enforcementProblem = $enforcementProblem; watermark = $markSection; exits = $markExits
      files = [ordered]@{ video = @($markInputs.Files); key = @($markInputs.KeyFiles); vcam = $markInputs.VcamVerdict } }) 'licence-verdict.json'
  Write-DrillLog ("Watermark ($(if ($expectMark) { $expectMark } else { 'no expectation' })): $($markSection.status); judged: " +
    $(if (@($markSection.judged).Count) { @($markSection.judged) -join ', ' } else { 'nothing' }) +
    $(if (@($markSection.notJudged).Count) { '; NOT JUDGED: ' + (@($markSection.notJudged) -join '; ') } else { '' }) +
    $(if (@($markSection.problems).Count) { '; ' + (@($markSection.problems) -join '; ') } else { '' }) + ' (licence-verdict.json)')
  if (-not $markSection.passed) { $licenceExit = 1 }
} elseif ($licenceBuild) {
  Write-DrillJson ([ordered]@{ utc = [DateTime]::UtcNow.ToString('o'); enforcement = $(if ($startAccount) { $startAccount.enforcement } else { $null })
      enforcementProblem = $enforcementProblem; watermark = [ordered]@{ status = 'NOT JUDGED'; passed = $false; problems = @('the measured interval did not complete') } }) 'licence-verdict.json'
}
if ($outage -and -not ($outageVerdict -and $outageVerdict.passed)) { $licenceExit = 1 }
if ($judgeExit -eq 0 -and $licenceExit -ne 0) { exit 1 }
exit $judgeExit
