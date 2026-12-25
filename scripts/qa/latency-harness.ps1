<#
.SYNOPSIS
  Glass-to-glass latency harness (#1572): Program -> virtual camera, Zoom arrival -> virtual camera, and
  Program -> Zoom feed -> Zoom -> CVP receive, p50/p95/max in one QueryPerformanceCounter clock.

.DESCRIPTION
  Method, clock domain and what each number includes: docs/reference/latency-measurement.md.

  Runs its OWN headless media core from native\build-dev with a fresh evidence folder; never the owner's
  app, profile, camera registration or Zoom sign-in. The Program carries the QA frame counter
  (COREVIDEO_QA_PROGRAM_COUNTER=1); the camera slot is private and no OS camera is registered
  (COREVIDEO_QA_VCAM_SHM_ONLY=1). Two engines join one meeting: the main engine, and the Zoom feed sending
  Program as its camera. The feed participant is ISO-recorded on the main engine, never put on Program.

  -DryRunFakeEngine  the synthetic engine; its loopback stands in for Zoom (-LoopbackDelayMs injects delay).
  -JoinUrl           a live meeting. Credentials: the drill's own Zoom sign-in in -ZoomCredentialFolder
                     (scripts\qa\outputs-drill.ps1 -SignInZoom), read through scripts\qa\zoom-signed-in-validator
                     into this process's environment only. The meeting host must allow the main engine
                     ("CVP latency main") to record locally (raw video).

.EXAMPLE
  powershell -NoProfile -ExecutionPolicy Bypass -File scripts\qa\latency-harness.ps1 -DryRunFakeEngine
.EXAMPLE
  powershell -NoProfile -ExecutionPolicy Bypass -File scripts\qa\latency-harness.ps1 -JoinUrl 'https://zoom.us/j/123?pwd=abc' -ProgramParticipant 'Wallace'
#>
[CmdletBinding(DefaultParameterSetName = 'Fake')]
param(
  [Parameter(ParameterSetName = 'Fake', Mandatory)][switch]$DryRunFakeEngine,
  [Parameter(ParameterSetName = 'Fake')][ValidateRange(0, 500)][int]$LoopbackDelayMs = 0,
  [Parameter(ParameterSetName = 'Live', Mandatory)][string]$JoinUrl,
  [Parameter(ParameterSetName = 'Live')][string]$ProgramParticipant,
  [Parameter(ParameterSetName = 'Live')][string]$FeedName = 'CVP latency feed',
  [Parameter(ParameterSetName = 'Live')][string]$ZoomCredentialFolder = 'D:\CoreVideo-QA\drill-credentials',
  [ValidateRange(20, 1800)][int]$Seconds = 60,
  [ValidateRange(5, 120)][int]$WarmupSeconds = 10,
  [ValidateSet(2, 3)][int]$ProgramBufferFrames = 3,
  [string]$BuildDir,  # default: native\build-dev of this checkout
  [string]$Out,
  [string]$Python = 'python'
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'latency-harness-lib.ps1')

$live = $PSCmdlet.ParameterSetName -eq 'Live'
if ($live -and -not $env:COREVIDEO_ZOOM_SDK_JWT -and $env:COREVIDEO_LATENCY_SIGNED_IN -eq '1') {
  throw "The drill's Zoom sign-in gave no SDK JWT; the feed cannot join. Sign in again with scripts\qa\outputs-drill.ps1 -SignInZoom."
}
if ($live -and -not $env:COREVIDEO_ZOOM_SDK_JWT) {
  # Re-run this script under the signed-in launcher: it refreshes the drill's own Zoom sign-in and hands the
  # SDK JWT and ZAK to this script's child process environment only (never a file, never the command line).
  $token = Join-Path $ZoomCredentialFolder 'zoom-oauth.json'
  if (-not (Test-Path -LiteralPath $token -PathType Leaf)) {
    throw "No drill Zoom sign-in at $token. Run scripts\qa\outputs-drill.ps1 -SignInZoom once."
  }
  $forward = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $PSCommandPath)
  foreach ($pair in $PSBoundParameters.GetEnumerator()) {
    if ($pair.Value -is [switch]) { if ($pair.Value) { $forward += "-$($pair.Key)" } } else { $forward += "-$($pair.Key)"; $forward += [string]$pair.Value }
  }
  $previous = $env:COREVIDEO_ZOOM_TOKEN_PATH
  $env:COREVIDEO_ZOOM_TOKEN_PATH = $token  # the drill's file; the launcher refreshes it in place
  $env:COREVIDEO_LATENCY_SIGNED_IN = '1'   # the child must not relaunch again
  try {
    & dotnet run --project (Join-Path $PSScriptRoot 'zoom-signed-in-validator') -- --exec powershell @forward
    exit $LASTEXITCODE
  } finally { $env:COREVIDEO_ZOOM_TOKEN_PATH = $previous; Remove-Item Env:\COREVIDEO_LATENCY_SIGNED_IN -ErrorAction SilentlyContinue }
}

if (-not $BuildDir) { $BuildDir = Join-Path $PSScriptRoot '..\..\native\build-dev' }
$BuildDir = (Resolve-Path -LiteralPath $BuildDir).Path
$core = Join-Path $BuildDir 'corevideo-native.exe'
$engine = Join-Path $BuildDir $(if ($live) { 'corevideo-zoom-engine.exe' } else { 'corevideo-zoom-engine-fake.exe' })
if ($reason = Test-LatencyCore -Path $core) { throw $reason }
if (-not (Test-Path -LiteralPath $engine -PathType Leaf)) { throw "No engine at $engine (npm run build:native-dev)." }
$runId = [DateTime]::UtcNow.ToString("yyyyMMdd'T'HHmmss'Z'")
if (-not $Out) {
  $root = if (Test-Path -LiteralPath 'D:\CoreVideo-QA') { 'D:\CoreVideo-QA\latency' } else { Join-Path ([IO.Path]::GetTempPath()) 'cvp-latency' }
  $Out = Join-Path $root $runId
}
if (Test-Path -LiteralPath $Out) { throw "$Out exists; the harness writes only to a new folder." }
foreach ($folder in $Out, (Join-Path $Out 'vcam'), (Join-Path $Out 'tmp'), (Join-Path $Out 'recordings')) {
  New-Item -ItemType Directory -Path $folder | Out-Null
}
$Out = (Resolve-Path -LiteralPath $Out).Path
# The camera slot files carry the production DACL (read/write, no delete). A protected, inheritable
# current-user FullControl on their folder gives delete-child, so the evidence folder can be removed
# (docs/reference/virtual-camera.md, "Native fixture directory and cleanup").
Set-LatencyPrivateFolderAcl -Path (Join-Path $Out 'vcam')
Import-LatencyProbe

$coreEnv = Get-LatencyEnvironment -Out $Out -Engine $engine -ProgramBufferFrames $ProgramBufferFrames -Fake:(-not $live) -RunId $runId -LoopbackDelayMs $LoopbackDelayMs
$sdkJwt = if ($live) { $env:COREVIDEO_ZOOM_SDK_JWT } else { 'synthetic' }
$run = [ordered]@{
  runId = $runId; mode = $(if ($live) { 'live' } else { 'fake-engine' })
  sourceCommit = (& git -C $PSScriptRoot rev-parse HEAD 2>$null)
  dirty = [bool](& git -C $PSScriptRoot status --porcelain 2>$null)
  coreSha256 = (Get-FileHash -LiteralPath $core -Algorithm SHA256).Hash
  engineSha256 = (Get-FileHash -LiteralPath $engine -Algorithm SHA256).Hash
  host = [ordered]@{ computer = $env:COMPUTERNAME; cpu = (Get-CimInstance Win32_Processor | Select-Object -First 1).Name
                     gpu = @(Get-CimInstance Win32_VideoController | ForEach-Object Name); qpcFrequency = [CvpLatency.Qpc]::Frequency() }
  seconds = $Seconds; warmupSeconds = $WarmupSeconds; programBufferFrames = $ProgramBufferFrames
  loopbackDelayMs = $(if ($live) { $null } else { $LoopbackDelayMs })
  flags = [ordered]@{}
}
foreach ($k in $coreEnv.Keys) { if ($k -like 'COREVIDEO_*' -and $k -notlike '*PATH' -and $k -notlike '*DIR' -and $k -ne 'COREVIDEO_FAKE_ENGINE_LOG') { $run.flags[$k] = $coreEnv[$k] } }

$client = $null; $recorder = $null
$sw = [Diagnostics.Stopwatch]::StartNew()
function Sync-Core([object[]]$Commands) {
  Invoke-LatencyCore $client ([ordered]@{ type = 'media-core-sync'; elapsedMs = [int]$sw.ElapsedMilliseconds; commands = @($Commands) })
}
try {
  $envMap = New-Object 'Collections.Generic.Dictionary[string,string]'
  foreach ($k in $coreEnv.Keys) { $envMap[$k] = [string]$coreEnv[$k] }
  $client = New-Object CvpLatency.CoreClient($core, $envMap, (Join-Path $Out 'core.stderr.log'))
  Write-Host "Media core pid $($client.Pid), evidence $Out"
  Sync-Core @(@{ type = 'set-verbose-diagnostics'; enabled = $true }, @{ type = 'set-output-profile'; width = 1920; height = 1080; fps = 60 }) | Out-Null
  # A link for a live meeting; the synthetic meeting is a bare id (the core wants meetingNumber for that).
  $meeting = [ordered]@{}
  if ($live) { $meeting.meetingUrl = $JoinUrl } else { $meeting.meetingNumber = '1234567890' }
  $join = [ordered]@{ displayName = $script:LatencyMainName; sdkJwt = $sdkJwt }
  foreach ($k in $meeting.Keys) { $join[$k] = $meeting[$k] }
  if ($live -and $env:COREVIDEO_ZOOM_USER_ZAK) { $join.userZak = $env:COREVIDEO_ZOOM_USER_ZAK }
  $joined = Invoke-LatencyCore $client ([ordered]@{ type = 'zoom-join'; payload = $join }) 120000
  $zoomSnapshot = {
    $s = (Invoke-LatencyCore $client ([ordered]@{ type = 'zoom-snapshot' }))['snapshot']
    if ($s['meetingState'] -eq 'error') { throw "The main engine's join failed: $(@($s['warnings']) -join '; ')" }
    $s
  }
  if ($joined['snapshot'] -and $joined['snapshot']['meetingState'] -eq 'error') {
    throw "The main engine's join failed: $(@($joined['snapshot']['warnings']) -join '; ')"
  }
  Wait-Latency -Seconds 120 -What 'the main engine in the meeting' { (& $zoomSnapshot)['meetingState'] -eq 'in_meeting' } | Out-Null
  Write-Host 'Main engine in the meeting'

  $feed = [ordered]@{ displayName = $(if ($live) { $FeedName } else { 'CVP latency feed' }); returnBusId = 'ret-1'; sdkJwt = $sdkJwt }
  foreach ($k in $meeting.Keys) { $feed[$k] = $meeting[$k] }
  if ($live -and $env:COREVIDEO_LATENCY_FEED_USER_ZAK) { $feed.userZak = $env:COREVIDEO_LATENCY_FEED_USER_ZAK }
  Invoke-LatencyCore $client ([ordered]@{ type = 'zoom-feed-join'; payload = $feed }) 30000 | Out-Null
  $run.zoomFeed = Wait-Latency -Seconds 120 -What 'the Zoom feed live' {
    $state = (Sync-Core @())['snapshot']['zoomFeed']
    if ($state -and $state['status'] -eq 'error') { throw "Zoom feed error: $($state['error'])" }
    if ($state -and $state['status'] -eq 'live') { $state }
  }
  Write-Host 'Zoom feed live'

  $feedName = if ($live) { $FeedName } else { $script:LatencyLoopbackName }
  $picked = Wait-Latency -Seconds 90 -What "'$feedName' and a Program guest in the main meeting" {
    Select-LatencyParticipants -Roster (Get-LatencyRoster (& $zoomSnapshot)) -FeedName $feedName -ProgramName $ProgramParticipant -Exclude @($script:LatencyMainName)
  }
  $run.participants = [ordered]@{ program = [ordered]@{ id = $picked.Program.Id; name = $picked.Program.Name }; feed = [ordered]@{ id = $picked.Feed.Id; name = $picked.Feed.Name } }
  Write-Host "Program: $($picked.Program.Name) ($($picked.Program.Id)); feed participant: $($picked.Feed.Name) ($($picked.Feed.Id)), ISO only"
  $spine = [ordered]@{ type = 'zoom-media-spine-sync'; payload = [ordered]@{
      startCapture = $true; sourceParticipantIds = @($picked.Program.Id, $picked.Feed.Id)
      subscriptions = @([ordered]@{ participantId = $picked.Program.Id; kind = 'participant-video'; purpose = 'program' },
                        [ordered]@{ participantId = $picked.Feed.Id; kind = 'participant-video'; purpose = 'iso' }) } }
  $syncSpine = { $spine.elapsedMs = [int]$sw.ElapsedMilliseconds; Invoke-LatencyCore $client $spine | Out-Null }
  & $syncSpine
  $setup = Sync-Core @(
    [ordered]@{ type = 'load-scene-graph'; sceneId = 'latency-program'; routes = @([ordered]@{ routeId = 'program'; mode = 'fixed'; audioRole = 'mix'; participantId = $picked.Program.Id }) },
    [ordered]@{ type = 'sync-virtual-camera'; on = $true; mirror = $false; deviceName = 'CVP latency harness' },
    # The folder first: no recording may start anywhere but the evidence folder.
    [ordered]@{ type = 'set-recording-targets'; targetFolder = (Join-Path $Out 'recordings'); filenamePrefix = 'latency'; format = 'mp4'; quality = 'high'; isoSourceIds = @("zoom:$($picked.Feed.Id)") },
    [ordered]@{ type = 'start-program-output'; destinations = @('virtual-camera', 'recording'); isoSourceIds = @("zoom:$($picked.Feed.Id)") },
    [ordered]@{ type = 'start-recording-session'; sessionId = "latency-$runId" })
  $camera = $setup['snapshot']['virtualCamera']
  if ($camera -and $camera['status'] -eq 'failed') { throw "The camera slot failed: $($camera['warning'])" }

  $tokens = Wait-Latency -Seconds 30 -What "the main engine's IPC token" {
    $t = Get-LatencyEngineTokens -CommandLines @(Get-CimInstance Win32_Process -Filter "ParentProcessId=$($client.Pid)" | ForEach-Object CommandLine)
    if ($t.main) { $t }
  }
  $ring = Get-LatencyIsoRingName -Token $tokens.main -ParticipantId $picked.Feed.Id
  $run.isoRing = $ring
  $recorder = New-Object CvpLatency.Recorder((Join-Path $Out 'vcam'), $ring, (Join-Path $Out 'samples.bin'))

  Write-Host "Warm-up $WarmupSeconds s"
  for ($i = 0; $i -lt $WarmupSeconds; $i++) { $recorder.Run(1.0, $false); & $syncSpine; Sync-Core @() | Out-Null }
  if (-not $recorder.RingOpen) { throw "The engine's ISO ring $ring never appeared: the feed participant is not ISO-recorded." }
  $first = (Sync-Core @())['snapshot']

  Write-Host "Measuring $Seconds s"
  $run.window = [ordered]@{ startQpc = [CvpLatency.Qpc]::Now() }
  # One uninterrupted poll: no request to the core inside the window, so nothing here stalls the poll.
  $recorder.Run([double]$Seconds, $true)
  $run.window.endQpc = [CvpLatency.Qpc]::Now()
  $last = (Sync-Core @())['snapshot']
  $run.snapshots = [ordered]@{
    first = [ordered]@{ programBuffer = $first['programBuffer']; zoomFeed = $first['zoomFeed']; virtualCamera = $first['virtualCamera'] }
    last = [ordered]@{ programBuffer = $last['programBuffer']; zoomFeed = $last['zoomFeed']; virtualCamera = $last['virtualCamera'] } }
  $run.pictures = [ordered]@{ vcam = $recorder.VcamPictures; arrivals = $recorder.Arrivals }
  Write-Host "Recorded $($recorder.VcamPictures) camera pictures and $($recorder.Arrivals) feed arrivals"
  Sync-Core @(@{ type = 'stop-recording-session'; sessionId = "latency-$runId" }) | Out-Null
  Invoke-LatencyCore $client ([ordered]@{ type = 'zoom-feed-leave'; payload = @{} }) 30000 | Out-Null
  Invoke-LatencyCore $client ([ordered]@{ type = 'zoom-leave' }) 60000 | Out-Null
} finally {
  if ($recorder) { $recorder.WritePollGaps((Join-Path $Out 'poll-gaps.bin')); $recorder.Dispose() }
  if ($client) {
    # Stdin EOF: the core stops cleanly and finalizes the delivery trace.
    if (-not $client.Close(30000)) { Write-Warning 'The media core did not exit within 30 s and was stopped; its trace is not finalized.' }
  }
}

$run.scope = [ordered]@{
  expectRoundTrip = $true; mode = $run.mode
  roundTripIncludes = 'Program composed -> Program buffer -> NV12 tap -> Zoom feed writer (30 fps) -> feed engine (A/V aligner) -> ' +
    $(if ($live) { 'Zoom SDK send (encode) -> Zoom cloud -> main engine SDK (jitter buffer, decode)' }
      else { "synthetic loopback ring (+ $LoopbackDelayMs ms injected, + the main fake's 30 fps producer tick)" }) + ' -> onRawDataFrameReceived stamp'
}
$run | ConvertTo-Json -Depth 30 | Set-Content -LiteralPath (Join-Path $Out 'run.json') -Encoding UTF8
& $Python (Join-Path $PSScriptRoot 'latency_judge.py') $Out
exit $LASTEXITCODE
