# Pure helpers for scripts/qa/outputs-drill.ps1 (#443). Dot-source only.
#
# Everything here is side-effect free except the preference backup/patch/
# restore functions, which touch only the file path they are given (the tests
# run them against a temp file). The live orchestration lives in
# outputs-drill.ps1; the offline judging in outputs-drill-judge.py.

# No Set-StrictMode: snapshots legitimately omit keys (an older peer, a skipped
# output) and strict property access would turn absence into a throw.

# Slots and scene routes copied from the 2026-10-22 qualification harness
# (Prepare-LiveWorkload.ps1): remotes on 1-5,7-9, screen on 6, webcam on 10,
# Program = speaker-slides with the webcam and the screen.
$script:DrillRemoteSlots = @(1, 2, 3, 4, 5, 7, 8, 9)
$script:DrillScreenSlot = 6
$script:DrillWebcamSlot = 10
# -NoWebcam Program scene: the catalog's single-route `intro` (layout host-focus);
# its one route is `<sceneId>-1` (SceneRoutingService.GetStarterRoutes).
$script:DrillNoWebcamScene = 'intro'
$script:DrillScreenSourceId = 'capture:screen:0'
# -NoWebcam Program source (owner ruling 2026-10-30): a synthetic 1080p60 motion
# clip staged into the media bin (the drill's isolated one, COREVIDEO_MEDIA_BIN_DIR, a folder
# the shell scans at startup; MediaBinClassifier.cs) instead of a screen capture.
# Screen capture is event-driven: on 2026-10-30 a static display delivered one
# frame in 32 min (source health `stalled`, Program a held black frame, the
# drill's progress rule failed from the first sample), and a live display put
# the owner's own desktop into the evidence. A bin clip plays ONCE from Take
# (only a scene background loops), so the clip must outlast the run.
$script:DrillMediaSlot = 6
$script:DrillMediaRelativePath = 'qa/outputs-drill-motion.mp4'

# -GraphicsFtb (graphics 1.3.0 Task 6.5; owner ruling 2026-11-30 "the fade to
# black needs to be over everything"). Seconds after the measured interval
# starts (the 45 s settle): Show the title (and Tile names), FTB on, FTB off,
# Hide. The NDI captures start before the settle and run this long past Hide.
$script:DrillFtbTimeline = [ordered]@{ show = 10; ftbOn = 40; ftbOff = 70; hide = 100 }
$script:DrillFtbCaptureTailSeconds = 20
# The NDI captures start before the rest of the setup: their own first-frame
# waits (2 x 20 s), then the camera's device discovery (20 s) and first frame
# with its serving proof (35 s), plus 30 s for the receivers' own start.
$script:DrillFtbSetupAllowanceSeconds = 125
# Invoke-DrillFtbStep polls at most this long after an action.
$script:DrillFtbStepSeconds = 5
# Every receiver must run at least this long past what it is judged over.
$script:DrillReceiverMarginSeconds = 10
$script:DrillFtbMinimumSeconds = 120
$script:DrillFtbTitleRowId = 'drill-title'
$script:DrillFtbTileNamesRowId = 'drill-tile-names'
$script:DrillFtbTitleTemplateId = 'news-signal-lower-third'
$script:DrillFtbTitleText = 'Outputs drill'
# StudioViewModel.SetProgramBlackoutAsync always sends durationMs 300.
$script:DrillFtbRampMs = 300
# The snapshot's programFrame.frameNumber can trail the frame the compositor is
# rendering by the Program buffer (2 or 3 frames) plus one tick, so every frame
# bound read from a snapshot is widened by this many frames on the unsafe side.
$script:DrillFtbFrameMargin = 4
# graphics-ftb-verdict.py MAX_TRANSITION_SECONDS: a transition is never longer.
$script:DrillFtbTransitionSeconds = 0.5
# The Hide transition, when the title's exit is published (programExitMs): that exit
# plus this margin (graphics-ftb-verdict.py EXIT_MARGIN_SECONDS; the verdict refuses
# a longer one). A published exit over DrillFtbMaxExitSeconds (its
# MAX_PUBLISHED_EXIT_SECONDS) is a plan problem on the Hide alone, never clamped.
$script:DrillFtbExitMarginSeconds = 0.25
$script:DrillFtbMaxExitSeconds = 2.0
$script:DrillNdiDestinations = @('ndi', 'ndi-graphics')

function ConvertTo-DrillIdList {
  param([string[]]$Ids = @())
  return , @($Ids | ForEach-Object { "$_" -split '[,\s]+' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
}

function Test-DrillParameters {
  param([int]$Seconds, [string]$Out, [string[]]$RemoteIds = @(), [string]$MeetingUrl, [string]$WebcamSourceId, [int]$ProbeMaxSessions = 0, [bool]$NoWebcam = $false, [string]$MediaClip,
        [bool]$GraphicsFtb = $false)
  $errors = [System.Collections.Generic.List[string]]::new()
  if ($GraphicsFtb -and $Seconds -lt $script:DrillFtbMinimumSeconds) {
    $errors.Add("-GraphicsFtb needs -Seconds $($script:DrillFtbMinimumSeconds) or more: its timeline runs to +$($script:DrillFtbTimeline.hide) s after the settle and the NDI captures run $($script:DrillFtbCaptureTailSeconds) s past it.")
  }
  if ($NoWebcam -and -not $MediaClip) { $errors.Add('-NoWebcam needs -MediaClip <1080p60 motion clip> (scripts\qa\outputs-drill-clip.ps1 makes one); screen capture is not a drill source.') }
  if ($MediaClip -and -not $NoWebcam) { $errors.Add('-MediaClip is only used with -NoWebcam.') }
  if ($MediaClip -and -not (Test-Path -LiteralPath $MediaClip -PathType Leaf)) { $errors.Add("MediaClip not found: $MediaClip") }
  # 0 = not set. Otherwise the COREVIDEO_ENCODER_PROBE_MAX_SESSIONS QA override (discovery depth only).
  if ($ProbeMaxSessions -ne 0 -and ($ProbeMaxSessions -lt 1 -or $ProbeMaxSessions -gt 16)) { $errors.Add("ProbeMaxSessions must be between 1 and 16; got $ProbeMaxSessions.") }
  if ($Seconds -lt 60 -or $Seconds -gt 7200) { $errors.Add('Seconds must be between 60 and 7200 (the OS camera receiver caps at 7500 s including warmup).') }
  if ([string]::IsNullOrWhiteSpace($Out)) { $errors.Add('Out is required.') }
  elseif (-not [IO.Path]::IsPathRooted($Out) -or ([IO.Path]::GetPathRoot($Out)).TrimEnd('\', '/').ToUpperInvariant() -ne 'D:') {
    $errors.Add("Out must be an absolute path on D: (evidence is large); got '$Out'.")
  }
  $ids = @($RemoteIds | Where-Object { $_ -ne $null -and $_ -ne '' })
  if ($ids.Count -gt $script:DrillRemoteSlots.Count) { $errors.Add("At most $($script:DrillRemoteSlots.Count) remote ids are supported (slots 1-5,7-9).") }
  foreach ($id in $ids) { if ($id -notmatch '^[0-9]+$') { $errors.Add("Remote id '$id' must be a numeric Zoom participant id.") } }
  if (@($ids | Select-Object -Unique).Count -ne $ids.Count) { $errors.Add('Remote ids must be unique.') }
  if ($ids.Count -gt 0 -and [string]::IsNullOrWhiteSpace($MeetingUrl)) { $errors.Add('MeetingUrl (the full link with pwd) is required with RemoteIds.') }
  if ($WebcamSourceId -and $WebcamSourceId -notmatch '^capture:[0-9a-f]{16}$') { $errors.Add("WebcamSourceId must look like capture:<16 hex>; got '$WebcamSourceId'.") }
  if ($NoWebcam -and $WebcamSourceId) { $errors.Add('-NoWebcam and -WebcamSourceId exclude each other.') }
  return , $errors.ToArray()
}

function Resolve-DrillInstallRoot {
  # The Start-menu "CoreVideo Pro" shortcut targets <root>\StartCoreVideo.cmd.
  param([string]$ShortcutPath = (Join-Path $env:APPDATA 'Microsoft\Windows\Start Menu\Programs\CoreVideo Pro.lnk'))
  if (-not (Test-Path -LiteralPath $ShortcutPath)) { throw "Start-menu shortcut not found: $ShortcutPath. Pass -InstallRoot." }
  $link = (New-Object -ComObject WScript.Shell).CreateShortcut($ShortcutPath)
  if ([IO.Path]::GetFileName($link.TargetPath) -ne 'StartCoreVideo.cmd') { throw "Shortcut does not target StartCoreVideo.cmd: $($link.TargetPath)" }
  return (Split-Path -Parent $link.TargetPath)
}

function Test-DrillWebcamPresent {
  # The webcam named in the profile must be in the app's capture-device list,
  # or the shell never tries to connect it and the readiness loop waits its
  # full 300 s for a device that is not there (2026-10-25 shakeout: the
  # profile's webcam was unplugged). Returns the reasons; empty = present.
  param([Parameter(Mandatory)][string]$WebcamSourceId, [object[]]$Devices = @())
  $id = $WebcamSourceId -replace '^capture:', ''
  $match = @($Devices | Where-Object { $_.id -eq $id })
  if (-not $match.Count) {
    $cams = @($Devices | Where-Object { $_.vendor -eq 'uvc' } | ForEach-Object { "capture:$($_.id) ($($_.name))" })
    return @("Webcam $WebcamSourceId is not in the app's capture-device list (unplugged or renamed); UVC devices present: " + $(if ($cams.Count) { $cams -join ', ' } else { 'none' }) + '. Pass -WebcamSourceId or plug the camera in.')
  }
  return @()
}

function Get-DrillMediaBinRoot {
  # The media bin of the drill's isolated profile (COREVIDEO_MEDIA_BIN_DIR); never the owner's.
  param([Parameter(Mandatory)]$IsolatedProfile)
  return $IsolatedProfile.MediaBinRoot
}

function Get-DrillMediaAssetId {
  # MediaBinClassifier.cs: "media-" + first 12 lowercase hex chars of SHA-256
  # over the UTF-8 path relative to the media root with forward slashes.
  param([Parameter(Mandatory)][string]$RelativePath)
  $sha = [Security.Cryptography.SHA256]::Create()
  try { $hash = $sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($RelativePath.Replace('\', '/'))) } finally { $sha.Dispose() }
  return 'media-' + (($hash | ForEach-Object { $_.ToString('x2') }) -join '').Substring(0, 12)
}

function Install-DrillMediaClip {
  # Copies the clip to <root>\qa\outputs-drill-motion.mp4 BEFORE the app starts
  # (the bin is scanned at startup only). Refuses to overwrite. The root is the
  # drill's isolated media bin (Get-DrillMediaBinRoot), never the owner's. Returns the staged path; Remove-DrillMediaClip undoes it.
  param([Parameter(Mandatory)][string]$ClipPath, [Parameter(Mandatory)][string]$Root)
  $target = Join-Path $Root ($script:DrillMediaRelativePath.Replace('/', '\'))
  if (Test-Path -LiteralPath $target) { throw "A file is already staged at $target; remove it first (left by an aborted drill?)." }
  $null = New-Item -ItemType Directory -Path (Split-Path -Parent $target) -Force
  Copy-Item -LiteralPath $ClipPath -Destination $target
  return $target
}

function Remove-DrillMediaClip {
  param([Parameter(Mandatory)][string]$Path)
  if (Test-Path -LiteralPath $Path) { Remove-Item -LiteralPath $Path -Force }
  $dir = Split-Path -Parent $Path
  if ((Test-Path -LiteralPath $dir) -and -not @(Get-ChildItem -LiteralPath $dir -Force).Count) { Remove-Item -LiteralPath $dir -Force }
}

function Test-DrillMediaClipProbe {
  # Problems with a clip as ffprobe describes it (streams[0] + format): the drill
  # wants 1920x1080 at exactly 60 fps, H.264 (the Media Foundation decode path),
  # and a duration that outlasts settle + interval + receiver drain + the 300 s
  # readiness ceiling, because a bin clip plays once and then holds its last frame.
  param([Parameter(Mandatory)]$Probe, [Parameter(Mandatory)][int]$MinimumSeconds)
  $problems = @()
  $v = @($Probe.streams | Where-Object { $_.codec_type -eq 'video' }) | Select-Object -First 1
  if (-not $v) { return @('no video stream') }
  if ($v.codec_name -ne 'h264') { $problems += "codec $($v.codec_name) (want h264)" }
  if ([int]$v.width -ne 1920 -or [int]$v.height -ne 1080) { $problems += "$($v.width)x$($v.height) (want 1920x1080)" }
  if ([string]$v.r_frame_rate -notin @('60/1', '60')) { $problems += "frame rate $($v.r_frame_rate) (want 60/1)" }
  $duration = 0.0; [void][double]::TryParse([string]$Probe.format.duration, [Globalization.NumberStyles]::Float, [Globalization.CultureInfo]::InvariantCulture, [ref]$duration)
  if ($duration -lt $MinimumSeconds) { $problems += ('duration {0:F0} s (want at least {1} s: the clip plays once and must outlast the run)' -f $duration, $MinimumSeconds) }
  # Callers wrap in @(): `return , $problems` would hand back a one-element array holding the (empty) array.
  return $problems
}

function Test-DrillMediaClip {
  param([Parameter(Mandatory)][string]$ClipPath, [Parameter(Mandatory)][string]$Ffprobe, [Parameter(Mandatory)][int]$MinimumSeconds)
  $json = & $Ffprobe -v error -show_streams -show_format -of json $ClipPath 2>$null | Out-String
  if (-not $json.Trim()) { return @("ffprobe could not read $ClipPath") }
  return @(Test-DrillMediaClipProbe -Probe ($json | ConvertFrom-Json) -MinimumSeconds $MinimumSeconds)
}

function Get-DrillWorkloadPlan {
  # An empty -WebcamSourceId is the -NoWebcam plan (2026-10-26: the owner's camera
  # rig is off the bench, so the profile's webcam has no device). Program then
  # uses the single-route catalog scene `intro` (layout host-focus, route
  # `intro-1`) with the screen in it: cueing `speaker-slides` with its webcam
  # route null is accepted by scene.cueWithRoutes but the shell sends that route
  # with mode "none", the core logs "unsupported mode none" and marks Program
  # health degraded, and readiness never passes (2026-10-28 run 2, 300 s). A
  # local-only plan has no ISO at all (screen capture carries no QA ISO
  # identity). The webcam is reported as NOT EXERCISED, never silently dropped.
  # Without a webcam the plan needs the staged motion clip (MediaSourceId,
  # `media:<asset id>`): the clip alone is in Program, no screen is captured.
  param([string[]]$RemoteIds = @(), [string]$WebcamSourceId, [string]$MediaSourceId, [bool]$Stream = $true, [bool]$Camera = $true, [string]$RecordingFolder,
        [bool]$GraphicsFtb = $false)
  $ids = @($RemoteIds | Where-Object { $_ })
  $webcam = [bool]$WebcamSourceId
  if (-not $webcam -and -not $MediaSourceId) { throw 'A plan without a webcam needs MediaSourceId (the staged motion clip); screen capture is not a drill source.' }
  $assignments = @()
  for ($i = 0; $i -lt $ids.Count; $i++) { $assignments += [pscustomobject]@{ slot = $script:DrillRemoteSlots[$i]; source = 'zoom:' + $ids[$i] } }
  if ($webcam) {
    $assignments += [pscustomobject]@{ slot = $script:DrillScreenSlot; source = $script:DrillScreenSourceId }
    $assignments += [pscustomobject]@{ slot = $script:DrillWebcamSlot; source = $WebcamSourceId }
  } else {
    $assignments += [pscustomobject]@{ slot = $script:DrillMediaSlot; source = $MediaSourceId }
  }
  # ISO identity is stamped only by Zoom and UVC sources (QaIsoIdentity.h call
  # sites); screen capture has no QA ISO identity, so it is not ISO-recorded.
  # [string[]] keeps a one-ISO plan an array: assigning the output of an if
  # statement unrolls a single-element array, drill.json then carries a bare
  # string and the judge iterates its characters (seen 2026-10-25 shakeout).
  # Assigned explicitly: `$x = if (...) { @() }` yields $null in PS 5.1 (an empty
  # pipeline), and a one-element if-result unrolls to a scalar (2026-10-25).
  [string[]]$iso = @()
  if ($ids.Count) { $iso = [string[]]@($ids | ForEach-Object { 'zoom:' + $_ }) } elseif ($webcam) { $iso = [string[]]@($WebcamSourceId) }
  $local = $ids.Count -eq 0
  [string[]]$captures = @()
  if ($webcam) { $captures = [string[]]@($WebcamSourceId, $script:DrillScreenSourceId) }
  # Sources whose frame counter must keep advancing (sourceProgressThroughout).
  [string[]]$progress = if ($webcam) { $captures } else { [string[]]@($MediaSourceId) }
  $scene = if ($webcam) { 'speaker-slides' } else { $script:DrillNoWebcamScene }
  $routes = if ($webcam) { '{"speaker-slides-1":' + $script:DrillWebcamSlot + ',"speaker-slides-2":' + $script:DrillScreenSlot + '}' }
            else { '{"' + $script:DrillNoWebcamScene + '-1":' + $script:DrillMediaSlot + '}' }
  [pscustomobject]@{
    RemoteIds        = $ids
    LocalOnly        = $local
    Assignments      = $assignments
    Scene            = $scene
    Routes           = $routes
    ProgramSourceIds = @($progress | Sort-Object)
    CaptureSourceIds = $captures
    ProgressSourceIds = $progress
    MediaSourceId    = $(if ($webcam) { $null } else { $MediaSourceId })
    WebcamExercised  = $webcam
    IsoSourceIds     = $iso
    # The capture engine is the Zoom media engine: transport.engine.set is
    # refused (HTTP 422) outside a meeting, and local sources route to Program
    # without it (#1009). Only a remote-feed plan turns it on.
    EngineRequired   = ($ids.Count -gt 0)
    Stream           = $Stream
    Camera           = $Camera
    RecordingFolder  = $RecordingFolder
    # -GraphicsFtb: NDI Program and the NDI graphics key are outputs of the run.
    GraphicsFtb      = $GraphicsFtb
    Ndi              = $GraphicsFtb
    NdiDestinations  = $(if ($GraphicsFtb) { [string[]]$script:DrillNdiDestinations } else { [string[]]@() })
    Workload         = if ($local -and $webcam) { 'local sources only: webcam + screen capture in Program, webcam ISO; no remote Zoom feeds; media not included' }
                       elseif ($local) { 'local sources only: synthetic 1080p60 motion clip in Program (media bus), webcam not exercised, no screen capture, no ISO; no remote Zoom feeds' }
                       elseif ($webcam) { "$($ids.Count) remote Zoom feed(s) as ISOs + webcam and screen capture in Program; media not included" }
                       else { "$($ids.Count) remote Zoom feed(s) as ISOs + synthetic 1080p60 motion clip in Program, webcam not exercised, no screen capture" }
  }
}

function Set-DrillJsonProperty {
  param($Object, [string]$Name, $Value)
  if ($Object.PSObject.Properties[$Name]) { $Object.$Name = $Value }
  else { $Object | Add-Member -NotePropertyName $Name -NotePropertyValue $Value }
}

# The app's model (ProductionOutputPreferencesStore.cs) types these fields. A
# JSON number where the model has `string?` (StreamSrtPort, StreamSrtLatencyMs,
# StreamSrtKeyLength) makes System.Text.Json throw; the store then reports
# Corrupt, recovers from the .bak sidecar and re-saves it over the primary, so a
# wrongly typed patch is silently discarded (PR #1024 review). Every value the
# drill writes is therefore typed here, and Get-DrillJsonKindChanges refuses any
# patch that changes the JSON kind of an existing value.
$script:DrillPatchTypes = @{
  RecordingTargetFolder = 'string'; RecordingFilenamePrefix = 'string'; IsoRecordingEnabled = 'bool'
  IsoRecordingSourceIds = 'array'; StreamRtmpEnabled = 'bool'; StreamSrtEnabled = 'bool'
  StreamSrtMode = 'string'; StreamSrtHost = 'string'; StreamSrtPort = 'string'
  VirtualCameraFramerEnabled = 'bool'
  CanvasResolution = 'string'; StreamRenderResolution = 'string'; RecordingRenderResolution = 'string'
  StreamVideoCodec = 'string'; StreamTargetBitrateMbps = 'number'
}

function Get-DrillJsonKind($Value) {
  if ($null -eq $Value) { return 'null' }
  if ($Value -is [string]) { return 'string' }
  if ($Value -is [bool]) { return 'bool' }
  if ($Value -is [int] -or $Value -is [long] -or $Value -is [double] -or $Value -is [decimal]) { return 'number' }
  if ($Value -is [System.Collections.IList]) { return 'array' }
  return 'object'
}

function Get-DrillJsonKindChanges {
  # Recursive: every value present on both sides must keep its JSON kind.
  param($Before, $After, [string]$Path = '$')
  $kb = Get-DrillJsonKind $Before; $ka = Get-DrillJsonKind $After
  if ($kb -ne $ka -and $kb -ne 'null' -and $ka -ne 'null') { return @("$Path : $kb -> $ka") }
  $changes = @()
  if ($kb -eq 'object' -and $ka -eq 'object') {
    foreach ($p in $Before.PSObject.Properties) {
      if ($After.PSObject.Properties[$p.Name]) { $changes += Get-DrillJsonKindChanges $p.Value $After.($p.Name) "$Path.$($p.Name)" }
    }
  } elseif ($kb -eq 'array' -and $ka -eq 'array' -and $Before.Count -eq $After.Count) {
    for ($i = 0; $i -lt $Before.Count; $i++) { $changes += Get-DrillJsonKindChanges $Before[$i] $After[$i] "$Path[$i]" }
  }
  return $changes
}

function Get-DrillCameraServingProof {
  # Proves, from the serve log's recent lines, that the registered OS camera
  # source is served by the installed DLL and is doing retained reads: the
  # last "Serving module path=<expected DLL>" line names the serving pid, and a
  # later [vcam-delivery-v2] line of that pid shows historyReads > 0. Returns
  # the record for camera-serving-identity.json, or $null when not yet proven.
  #
  # The record holds PLAIN strings. Lines from Get-Content carry provider note
  # properties (PSDrive, PSProvider, ...); ConvertTo-Json -Depth 8 walks that
  # object graph and never returns, which wedged the 2026-10-29 and 2026-10-30
  # live drills right after "Outputs ready" at 100 % of one core, outputs left
  # live. The serving pid is captured once, outside Where-Object, because
  # -match inside the filter block overwrites $Matches for the next line.
  param([AllowEmptyCollection()][string[]]$ServeLines = @(), [Parameter(Mandatory)][string]$ExpectedDll)
  $module = [string](@($ServeLines | Where-Object { $_ -like ('*Serving module path=' + $ExpectedDll) }) | Select-Object -Last 1)
  if (-not $module -or $module -notmatch 'pid=(\d+)\]') { return $null }
  $servingPid = $Matches[1]
  $pattern = 'pid=' + $servingPid + '\] .*\[vcam-delivery-v2\]'
  $history = [string](@($ServeLines | Where-Object { $_ -match $pattern -and $_ -match 'historyReads=[1-9][0-9]*' }) | Select-Object -Last 1)
  if (-not $history) { return $null }
  [ordered]@{ expectedDll = [string]$ExpectedDll; servingPid = [int]$servingPid; moduleLine = $module; historyLine = $history; observedUtc = [DateTime]::UtcNow.ToString('o') }
}

function Set-DrillPreferences {
  # Points recording at the evidence folder and SRT at a loopback caller and
  # forces RTMP off. The stored RTMP key and URL are never changed; the key is
  # read only to prove the rewritten file still carries it unchanged.
  param([Parameter(Mandatory)][string]$Path, [Parameter(Mandatory)][string]$RecordingFolder,
        [AllowEmptyCollection()][string[]]$IsoSourceIds = @(), [int]$SrtPort, [switch]$Stream,
        # #1612 mismatch configurations: @{ canvas; stream; recording } as 'WxH' strings, or $null.
        $RenderSizes = $null)
  $raw = Get-Content -LiteralPath $Path -Raw -Encoding UTF8
  $prefs = $raw | ConvertFrom-Json
  $original = $raw | ConvertFrom-Json
  $values = [ordered]@{
    RecordingTargetFolder = [string]$RecordingFolder; RecordingFilenamePrefix = 'outputs-drill'
    # No ISO source (a -NoWebcam local-only plan) turns ISO off rather than arming an empty list.
    IsoRecordingEnabled = (@($IsoSourceIds).Count -gt 0); IsoRecordingSourceIds = [object[]]@($IsoSourceIds | ForEach-Object { [string]$_ })
    StreamRtmpEnabled = $false
    # The gate judges the CLEAN camera. The OH Framer (#839) composites its
    # built-in frame graphic over the edges, where the identity pattern lives,
    # so an owner's framer-on profile made every camera frame undecodable
    # (2026-11-12, v1.0.0 soak: light cells 126 instead of 235).
    VirtualCameraFramerEnabled = $false
  }
  if ($RenderSizes) {
    $values.CanvasResolution = [string]$RenderSizes.canvas
    $values.StreamRenderResolution = [string]$RenderSizes.stream
    $values.RecordingRenderResolution = [string]$RenderSizes.recording
    # #1612 incident config: the stream codec (h264 | hevc) and its target.
    if ($RenderSizes.Contains('streamCodec') -and $RenderSizes.streamCodec) { $values.StreamVideoCodec = [string]$RenderSizes.streamCodec }
    if ($RenderSizes.Contains('streamMbps') -and $RenderSizes.streamMbps) { $values.StreamTargetBitrateMbps = [double]$RenderSizes.streamMbps }
  }
  if ($Stream) {
    if ($SrtPort -lt 1024 -or $SrtPort -gt 65535) { throw "Invalid SRT port $SrtPort" }
    $values.StreamSrtEnabled = $true; $values.StreamSrtMode = 'caller'; $values.StreamSrtHost = '127.0.0.1'
    $values.StreamSrtPort = [string]$SrtPort   # string? in the model; a JSON number is rejected
  }
  foreach ($name in @($values.Keys)) {
    if ((Get-DrillJsonKind $values[$name]) -ne $script:DrillPatchTypes[$name]) { throw "Internal error: $name would be written as $(Get-DrillJsonKind $values[$name])" }
    Set-DrillJsonProperty $prefs $name $values[$name]
  }
  $json = $prefs | ConvertTo-Json -Depth 100
  $reparsed = $json | ConvertFrom-Json
  $changes = @(Get-DrillJsonKindChanges $original $reparsed)
  if ($changes.Count) { throw ('Refusing a preferences patch that changes JSON types (the app would discard it): ' + ($changes -join '; ')) }
  $keyBefore = if ($original.PSObject.Properties['StreamRtmpStreamKey']) { [string]$original.StreamRtmpStreamKey } else { $null }
  $keyAfter = if ($reparsed.PSObject.Properties['StreamRtmpStreamKey']) { [string]$reparsed.StreamRtmpStreamKey } else { $null }
  if ($keyAfter -cne $keyBefore) { throw 'Internal error: the stored RTMP key would change' }
  $json | Set-Content -LiteralPath $Path -Encoding UTF8
  return [pscustomobject]@{ Preferences = $reparsed; Expected = [pscustomobject]$values }
}

# #1612: the mismatch configurations (-CanvasResolution / -StreamRenderResolution /
# -RecordingRenderResolution). $null when none was given; otherwise every size, the
# unspecified ones at the profile's 1920x1080.
function Get-DrillRenderSizes {
  param([string]$Canvas, [string]$Stream, [string]$Recording)
  if (-not $Canvas -and -not $Stream -and -not $Recording) { return $null }
  $sizes = [ordered]@{ canvas = $Canvas; stream = $Stream; recording = $Recording }
  foreach ($key in @($sizes.Keys)) {
    if (-not $sizes[$key]) { $sizes[$key] = '1920x1080' }
    if ($sizes[$key] -notmatch '^\d{3,4}x\d{3,4}$') { throw "Invalid $key size '$($sizes[$key])'" }
  }
  return $sizes
}

# #1612 -LiveCanvasChange: the schedule (seconds into the measured interval -> canvas).
# From the run's canvas to the other of 1080p/4K at +60 s and back at +120 s.
function Get-DrillCanvasSwitchSchedule {
  param([Parameter(Mandatory)][string]$Canvas)
  $other = if ($Canvas -eq '3840x2160') { '1920x1080' } else { '3840x2160' }
  return @([ordered]@{ atSeconds = 60; canvas = $other }, [ordered]@{ atSeconds = 120; canvas = $Canvas })
}

# One snapshot's output counters, for the before/after of a live canvas switch.
function Get-DrillSwitchCounters {
  param($Snapshot)
  if ($null -eq $Snapshot) { return $null }
  $senders = [ordered]@{}
  foreach ($s in @($Snapshot.outputSenderSession.senders)) {
    if ($null -eq $s) { continue }
    $senders[[string]$s.destination] = [ordered]@{ framesSent = $s.framesSent; framesPacerRejected = $s.framesPacerRejected
      packets = $s.muxInputVideo.packets; picture = $s.videoPicture.state; encoderHeldFrames = $s.videoPicture.heldFrames; encoderAbsorbedFrames = $s.videoPicture.absorbedFrames; encode = "$($s.videoPicture.encodeWidth)x$($s.videoPicture.encodeHeight)"
      status = $s.status; health = $s.destinationHealth; resultCode = $s.lastResultCode }
  }
  $rec = $Snapshot.recording
  return [ordered]@{
    programFrame = [ordered]@{ number = $Snapshot.programFrame.frameNumber; size = "$($Snapshot.programFrame.width)x$($Snapshot.programFrame.height)"; health = $Snapshot.programFrame.health }
    programBuffer = $Snapshot.programBuffer
    compositorDropped = $Snapshot.compositor.droppedFrameCount
    renderDeadlineMisses = $Snapshot.compositor.renderDeadlineMisses
    recording = [ordered]@{ frames = $rec.totalFramesWritten; videoFrames = $rec.videoFrameCount; heldFrames = $rec.videoHeldFrameCount
      warning = $rec.warning; status = $rec.status; streams = @($rec.streams | ForEach-Object { [ordered]@{ kind = $_.kind; frames = $_.frames; heldFrames = $_.heldFrames } }) }
    senders = $senders
    virtualCamera = [ordered]@{ status = $Snapshot.virtualCamera.status; framesPublished = $Snapshot.virtualCamera.framesPublished; framesDropped = $Snapshot.virtualCamera.framesDropped }
  }
}

# #1612: what one snapshot says about the render sizes. Problems, never guesses:
# Program composed at a size other than the canvas, a stream sender encoding at a
# size other than the stream's render size, any sender whose encoded video carries
# no Program picture (videoPicture.state 'blank'), and the operator alert for it.
function Get-DrillRenderSizeProblems {
  param($Snapshot, [Parameter(Mandatory)]$Sizes)
  $problems = @()
  if ($null -eq $Snapshot) { return @('snapshot unavailable') }
  $frame = $Snapshot.programFrame
  if ($frame -and $frame.width -gt 0) {
    $composed = "$($frame.width)x$($frame.height)"
    if ($composed -ne $Sizes.canvas) { $problems += "Program composed $composed, canvas $($Sizes.canvas)" }
  }
  foreach ($sender in @($Snapshot.outputSenderSession.senders)) {
    if ($null -eq $sender -or $sender.destination -notin @('rtmp', 'srt', 'hls')) { continue }
    $picture = $sender.videoPicture
    if ($null -eq $picture) { continue }
    if ($picture.encodeWidth -gt 0) {
      $encoded = "$($picture.encodeWidth)x$($picture.encodeHeight)"
      if ($encoded -ne $Sizes.stream) { $problems += "stream $($sender.destination) encoded $encoded, render size $($Sizes.stream)" }
    }
    if ($picture.state -eq 'blank') { $problems += "stream $($sender.destination) encoded no Program picture ($([math]::Round([double]$picture.bytesPerFrame)) bytes a frame)" }
  }
  foreach ($row in @($Snapshot.operatorAlerts.outputsWithoutPicture)) {
    if ($row -and $row.destination) { $problems += "operator alert: no Program picture in $($row.destination)" }
  }
  return $problems
}

function Test-DrillPreferencesApplied {
  # After the app has loaded its profile the file must still hold the patch,
  # with the same types. Had the app rejected it, it would have recovered from
  # .bak and re-saved the owner's previous values over the primary.
  param([Parameter(Mandatory)][string]$Path, [Parameter(Mandatory)]$Expected)
  $problems = @()
  try { $now = Get-Content -LiteralPath $Path -Raw -Encoding UTF8 | ConvertFrom-Json } catch { return @("preferences unreadable: $($_.Exception.Message)") }
  foreach ($p in $Expected.PSObject.Properties) {
    if (-not $now.PSObject.Properties[$p.Name]) { $problems += "$($p.Name) missing"; continue }
    $actual = $now.($p.Name)
    if ((Get-DrillJsonKind $actual) -ne (Get-DrillJsonKind $p.Value)) { $problems += "$($p.Name) is a $(Get-DrillJsonKind $actual), expected $(Get-DrillJsonKind $p.Value)"; continue }
    $same = if ((Get-DrillJsonKind $actual) -eq 'array') { (@($actual) -join '|') -ceq (@($p.Value) -join '|') } else { $actual -ceq $p.Value }
    if (-not $same) { $problems += "$($p.Name) is '$actual', expected '$($p.Value)'" }
  }
  return $problems   # callers wrap in @()
}

function Test-DrillSafeToClose {
  # The shell's close guard (CloseGuardPolicy.cs) prompts "Stop outputs and
  # close?" and activates the window while recording or streaming is live or
  # finalizing. WM_CLOSE is sent only when this returns no reasons.
  param($State, $Snapshot)
  $reasons = @()
  if ($null -eq $State -or $null -eq $Snapshot) { return @('state or snapshot unavailable') }
  if ($State.recording) { $reasons += 'recording requested/observed' }
  if ($State.streaming) { $reasons += 'streaming requested/observed' }
  if ($State.engineOn) { $reasons += 'engine on' }
  $rec = if ($Snapshot.recording -and $Snapshot.recording.lifecycle) { $Snapshot.recording.lifecycle.state } else { $null }
  if ($null -ne $rec -and $rec -notin @('completed', 'failed', 'idle')) { $reasons += "recording lifecycle '$rec'" }
  if ($Snapshot.outputSenderSession) {
    if ([int]$Snapshot.outputSenderSession.activeSenderCount -ne 0) { $reasons += "activeSenderCount $($Snapshot.outputSenderSession.activeSenderCount)" }
    foreach ($sender in @($Snapshot.outputSenderSession.senders)) {
      $ls = if ($sender.PSObject.Properties['lifecycle'] -and $sender.lifecycle) { $sender.lifecycle.state } else { $null }
      if ($null -ne $ls -and $ls -notin @('completed', 'failed', 'idle')) { $reasons += "sender lifecycle '$ls'" }
    }
  }
  return $reasons   # callers wrap in @()
}

function Get-DrillFreeUdpPort {
  # SRT runs over UDP. Bind port 0 on loopback, read the OS choice, release it.
  $client = [System.Net.Sockets.UdpClient]::new([System.Net.IPEndPoint]::new([System.Net.IPAddress]::Loopback, 0))
  try { return $client.Client.LocalEndPoint.Port } finally { $client.Dispose() }
}

function New-DrillSrtSinkUrl {
  # Listener bound to loopback only; never a public interface.
  param([Parameter(Mandatory)][int]$Port, [int]$LatencyMs = 600, [int]$ListenTimeoutSeconds = 2400, [string]$Passphrase, [int]$KeyLength)
  $url = "srt://127.0.0.1:$Port`?mode=listener&transtype=live&latency=$($LatencyMs * 1000)&listen_timeout=$($ListenTimeoutSeconds * 1000000)"
  if ($Passphrase) {
    $url += '&passphrase=' + [Uri]::EscapeDataString($Passphrase)
    if ($KeyLength -gt 0) { $url += '&pbkeylen=' + $KeyLength }
  }
  return $url
}

# #1070: catalog scenes can be removed by the operator and the removal persists.
# Pure check over the `scene.list` reply: empty when the planned scene is on the
# rail, otherwise one problem naming the scenes that are.
function Get-DrillSceneProblems {
  param([string]$Scene, $Scenes)
  $ids = @($Scenes | ForEach-Object { $_.id } | Where-Object { $_ })
  if ($ids -contains $Scene) { return @() }
  $seen = if ($ids.Count) { $ids -join ', ' } else { 'none listed' }
  return @("Scene '$Scene' is not on the scene rail (scenes: $seen); a removed catalog scene stays removed until restored (#1070)")
}

# The drill runs from a clone against an INSTALLED app; an install that predates
# #1070 answers `scene.list` with HTTP 400 "Unknown action". That is "cannot
# check", not "scene missing": Invoke-DrillQuery's throw text carries the router
# body, and this tells that case apart from a real failure.
function Test-DrillUnknownActionError([string]$Message) {
  return [bool]($Message -match 'HTTP 400' -and $Message -match "Unknown action '")
}

function Test-DrillAdmissionsReady {
  param($Snapshot)
  $admissions = @($Snapshot.programSourceAdmission.sources)
  return ($Snapshot.programFrame.health -eq 'live' -and $Snapshot.programSourceAdmission.version -eq 1 -and $admissions.Count -gt 0 -and
    @($admissions | Where-Object { $_.state -ne 'ready' -or $null -eq $_.actualFrameId -or $_.actualEpoch -le 0 -or $_.actualCapture100ns -le 0 -or
      $_.actualEpoch -ne $_.requestedEpoch -or $_.actualFrameId -ne $_.requestedFrameId -or $_.actualCapture100ns -ne $_.requestedCapture100ns }).Count -eq 0)
}

function Test-DrillRemoteLive1080 {
  param($Snapshot, [string]$Id)
  $src = @($Snapshot.zoomSubscriptionChurn.sources | Where-Object { $_.kind -eq 'participant-video' -and $_.participantId -eq $Id })
  return ($src.Count -eq 1 -and $src[0].receivedWidth -eq 1920 -and $src[0].receivedHeight -eq 1080 -and $src[0].coreFramesIngested -gt 0 -and
    $null -ne $src[0].lastCoreFrameAgeMs -and $src[0].lastCoreFrameAgeMs -lt 1000)
}

# The stream's stop, the operator's way (#1707): after transport.stream.set false (the
# Stream button's path, TransportCoordinator.SetStreamingAsync), each stream sender
# (rtmp / srt / hls) that has published its stop record (lastStop: units written, drain,
# SRT hold, FFmpeg flush). Returns @() while none has stopped yet. Pure.
function Get-DrillStreamStopRecords {
  param($Snapshot)
  $records = @()
  foreach ($sender in @($Snapshot.outputSenderSession.senders)) {
    if ($null -eq $sender -or "$($sender.destination)" -notin @('rtmp', 'srt', 'hls')) { continue }
    if ($sender.status -in @('live', 'starting', 'warning') -or $null -eq $sender.lastStop) { continue }
    $records += [ordered]@{ destination = [string]$sender.destination; status = [string]$sender.status; lastStop = $sender.lastStop }
  }
  return $records
}

# What the drill keeps after the stream stop (stream-stop.json), and the warning it logs when
# no stop record arrived. Never a stop problem: a missing record must not turn a measured run
# into collection-failure.json (every row NOT JUDGED); the judge's note is its only effect.
function New-DrillStreamStopEvidence {
  param([object[]]$Records = @(), [bool]$Stopped, [long]$WaitedMs, [int]$WaitSeconds = 15)
  $warning = if ($Stopped) { $null } else { "WARNING: the stream sender published no stop record within $WaitSeconds s (stream-stop.json stopped=false; the judge notes it)" }
  return [ordered]@{ record = [ordered]@{ utc = [DateTime]::UtcNow.ToString('o'); waitedMs = $WaitedMs; stopped = $Stopped
      senders = @($Records) }; warning = $warning }
}

function Get-DrillStreamProblems {
  # Run-PictureDiagnostic.ps1: one sender, delivering, fps >= 55 when reported,
  # no retries, no warnings; plus: never an RTMP destination.
  # -ExcludeDestinations (a -GraphicsFtb run: 'ndi', 'ndi-graphics'): the NDI
  # senders share outputSenderSession with the stream, so the stream checks run
  # on the other senders, and exactly one of them must be live. Without it
  # the check is unchanged: the session must hold exactly one active sender.
  param($Snapshot, [string[]]$ExcludeDestinations = @())
  $problems = @()
  $session = $Snapshot.outputSenderSession
  $senders = @($session.senders)
  foreach ($sender in $senders) { if ("$($sender.destination)" -match '(?i)rtmp') { $problems += 'RTMP sender present' } }
  $excluded = @($ExcludeDestinations | Where-Object { $_ })
  $active = if ($null -eq $session) { 0 } else { $session.activeSenderCount }
  if ($excluded.Count) {
    $senders = @($senders | Where-Object { $excluded -notcontains [string]$_.destination })
    # Only 'live' counts here (as for the NDI senders): never looser than the
    # session's activeSenderCount, which also counts starting and warning.
    $active = @($senders | Where-Object { [string]$_.status -eq 'live' }).Count
  }
  if ($null -eq $session -or $active -ne 1 -or $senders.Count -ne 1 -or $senders[0].framesSent -le 0) { $problems += 'stream sender not delivering'; return $problems }
  if ($null -ne $senders[0].fps -and $senders[0].fps -lt 55) { $problems += "stream fps $($senders[0].fps) < 55" }
  if ($senders[0].retryCount -gt 0) { $problems += "stream retryCount $($senders[0].retryCount)" }
  if (@($session.warnings).Count) { $problems += 'stream warnings: ' + (@($session.warnings) -join '; ') }
  return $problems   # callers wrap in @()
}

function Test-DrillSameFolder([string]$A, [string]$B) {
  if (-not $A -or -not $B) { return $false }
  return $A.TrimEnd('\', '/').Equals($B.TrimEnd('\', '/'), [StringComparison]::OrdinalIgnoreCase)
}

function Test-DrillReadiness {
  # One readiness sample, as Wait-Ready-Refreshed.ps1 + Run-PictureDiagnostic.ps1
  # judged it, generalized to the plan. Returns Ready, Fatal and Reasons.
  param([Parameter(Mandatory)]$Envelope, [Parameter(Mandatory)]$Plan)
  $reasons = [System.Collections.Generic.List[string]]::new()
  $s = $Envelope.snapshot
  if (-not $Envelope.available -or $Envelope.ageMs -ge 1000) { $reasons.Add('snapshot unavailable or stale') }
  if ($null -eq $s) { return [pscustomobject]@{ Ready = $false; Fatal = $null; Reasons = @('no snapshot') } }
  foreach ($id in $Plan.RemoteIds) { if (-not (Test-DrillRemoteLive1080 $s $id)) { $reasons.Add("remote $id not live at 1920x1080") } }
  foreach ($id in $Plan.ProgressSourceIds) {
    $src = @($s.sources | Where-Object { $_.sourceId -eq $id })
    if ($src.Count -ne 1 -or -not $src[0].hasVideo -or [long]$src[0].framesIngested -le 0) { $reasons.Add("source $id not ingesting") }
  }
  if ($Plan.MediaSourceId) {
    # CoreStateCapture.cpp mediaSources[]: the clip's transport must be live on
    # Program (a cued, paused or ended clip holds one frame and reads `stalled`).
    $m = @($s.mediaSources | Where-Object { $_.sourceId -eq $Plan.MediaSourceId })
    if ($m.Count -ne 1 -or $m[0].state -ne 'live' -or -not $m[0].onProgram) {
      $reasons.Add('media clip not live on Program (' + $(if ($m.Count) { "state $($m[0].state), onProgram $($m[0].onProgram)" } else { 'no transport row; is the clip in the media bin?' }) + ')')
    }
  }
  $fatal = $null
  if ($s.recording.lifecycle.state -eq 'failed') { $fatal = 'Recording failed' }
  if ($s.recording.lifecycle.state -ne 'producing') { $reasons.Add('recording not producing') }
  if ($Plan.RecordingFolder -and $s.recording.targetFolder -and -not (Test-DrillSameFolder $s.recording.targetFolder $Plan.RecordingFolder)) {
    $fatal = "Recording is writing to '$($s.recording.targetFolder)', not the drill folder: the preferences patch was not applied"
  }
  $tracks = @($s.recording.streams | Where-Object { $_.kind -eq 'iso' })
  foreach ($id in $Plan.IsoSourceIds) {
    $t = @($tracks | Where-Object { $_.sourceId -eq $id })
    if ($t.Count -ne 1 -or $t[0].readiness -ne 'ready' -or $t[0].framesWritten -le 0) { $reasons.Add("ISO $id not writing") }
  }
  if (-not (Test-DrillAdmissionsReady $s)) { $reasons.Add('Program source admissions not ready') }
  $actual = (@($s.programSourceAdmission.sources | ForEach-Object { $_.sourceId }) | Sort-Object) -join '|'
  if ($actual -ne ($Plan.ProgramSourceIds -join '|')) { $reasons.Add("Program sources are '$actual'") }
  $stream = @(Get-DrillStreamProblems $s -ExcludeDestinations $Plan.NdiDestinations)
  if (@($stream | Where-Object { $_ -eq 'RTMP sender present' }).Count) { $fatal = 'An RTMP sender is active; the drill never streams to a public endpoint' }
  if ($Plan.Stream) {
    foreach ($p in $stream) { $reasons.Add($p) }
    if (@($stream | Where-Object { $_ -like 'stream retryCount*' }).Count) { $fatal = 'Stream to the local SRT sink retried before measurement' }
  }
  if ($Plan.Ndi) { foreach ($p in @(Get-DrillNdiProblems $s)) { $reasons.Add($p) } }
  return [pscustomobject]@{ Ready = ($reasons.Count -eq 0); Fatal = $fatal; Reasons = $reasons.ToArray() }
}

function Test-DrillInvariant {
  # Collection-time aborts from Collect-Identity.ps1. Returns $null or the break.
  param([Parameter(Mandatory)]$Envelope, [Parameter(Mandatory)]$Plan, $ExpectedEpoch)
  $s = $Envelope.snapshot
  if (-not $Envelope.available -or $Envelope.ageMs -gt 1000 -or $null -eq $s) { return 'Snapshot stale/unavailable' }
  if ($null -ne $ExpectedEpoch -and $s.graphics.coreEpoch -ne $ExpectedEpoch) { return 'Native core restarted' }
  if ($s.recording.lifecycle.state -ne 'producing') { return 'Recording stopped producing' }
  if ($Plan.MediaSourceId) {
    $m = @($s.mediaSources | Where-Object { $_.sourceId -eq $Plan.MediaSourceId })
    if ($m.Count -eq 1 -and $m[0].state -eq 'ended') { return 'Media clip ended before the run completed (the clip plays once; stage a longer one)' }
  }
  $actual = (@($s.programSourceAdmission.sources | ForEach-Object { $_.sourceId }) | Sort-Object) -join '|'
  if ($actual -ne ($Plan.ProgramSourceIds -join '|')) { return "Program source inventory changed to '$actual'" }
  $tracks = @($s.recording.streams | Where-Object { $_.kind -eq 'iso' -and $_.framesWritten -gt 0 })
  foreach ($id in $Plan.IsoSourceIds) { if (-not @($tracks | Where-Object { $_.sourceId -eq $id }).Count) { return "ISO writer for $id disappeared" } }
  if (@(Get-DrillStreamProblems $s -ExcludeDestinations $Plan.NdiDestinations | Where-Object { $_ -eq 'RTMP sender present' }).Count) { return 'An RTMP sender became active' }
  return $null
}

function New-DrillThroughout {
  # Throughout-flags of Collect-Identity.ps1 (lines 75-94), accumulated over the
  # declared interval and written to measurement.json; any false GATING flag
  # fails the drill. #935 (owner ruling D8): an ISO on the software encoder is a
  # note, so hardwareEncodersThroughout (Program AND every ISO on hardware) is a
  # recorded FACT that never fails the run; Program on the software encoder
  # stays a FAIL for RC through programEncoderHardwareThroughout. encoderPlacement
  # lists every encoderPath each ISO reported, and whether it ever changed.
  param([Parameter(Mandatory)]$Plan)
  $flags = [ordered]@{ samples = 0; hardwareEncodersThroughout = $true; programEncoderHardwareThroughout = $true
    remotes1080Throughout = $true; sourceProgressThroughout = $true; programSourcesAdmittedThroughout = $true
    encoderPlacement = @{}; firstFailures = @() }
  if ($Plan.Stream) { $flags.streamHealthyThroughout = $true }
  if ($Plan.Ndi) { $flags.ndiHealthyThroughout = $true }   # -GraphicsFtb: NDI Program and the key are outputs
  return $flags
}

# Facts recorded beside the throughout flags that never fail the run (#935, D8).
$script:DrillThroughoutFacts = @('hardwareEncodersThroughout')

function Update-DrillThroughout {
  # $Progress (hashtable) carries per-source last-advance times between calls.
  # $Measuring = $false only refreshes progress (settle period before the interval).
  param([Parameter(Mandatory)]$Throughout, [Parameter(Mandatory)]$Envelope, [Parameter(Mandatory)]$Plan,
        [Parameter(Mandatory)][hashtable]$Progress, [double]$ElapsedMs, [bool]$Measuring = $true)
  $s = $Envelope.snapshot
  $checks = [ordered]@{}
  $iso = @($s.recording.streams | Where-Object { $_.kind -eq 'iso' })
  # #935 B1: MEASURED. recording.encoder.encoderPath is read back from the encoder
  # MFT the Program writer instantiated; hardwareAccelerated/hardwareRequested
  # alone never prove hardware. Absent = not measured = not hardware.
  $programHardware = $null -ne $s.recording -and $null -ne $s.recording.encoder -and
    $s.recording.encoder.PSObject.Properties['encoderPath'] -and $s.recording.encoder.encoderPath -eq 'hardware'
  $checks.hardwareEncodersThroughout = $programHardware -and
    @($Plan.IsoSourceIds | Where-Object { $id = $_; -not @($iso | Where-Object { $_.sourceId -eq $id -and $_.encoderPath -eq 'hardware' -and $_.framesWritten -gt 0 }).Count }).Count -eq 0
  $checks.programEncoderHardwareThroughout = $programHardware
  $checks.remotes1080Throughout = @($Plan.RemoteIds | Where-Object { -not (Test-DrillRemoteLive1080 $s $_) }).Count -eq 0
  # Every Program source the plan expects to move (webcam + screen, or the
  # staged media clip) must present a new frame within 2 s at >= 1920x1080.
  $sourceOk = $true
  $progressRows = foreach ($id in $Plan.ProgressSourceIds) {
    $src = @($s.sources | Where-Object { $_.sourceId -eq $id })
    $count = if ($src.Count -eq 1) { [long]$src[0].framesIngested } else { 0 }
    if (-not $Progress.ContainsKey($id) -or $count -gt $Progress[$id].count) { $Progress[$id] = @{ count = $count; at = $ElapsedMs } }
    $age = $ElapsedMs - $Progress[$id].at
    $ready = $src.Count -eq 1 -and $count -gt 0 -and $src[0].width -ge 1920 -and $src[0].height -ge 1080 -and [bool]$src[0].hasVideo -and $age -lt 2000
    if (-not $ready) { $sourceOk = $false }
    [ordered]@{ id = $id; frames = $count; progressAgeMs = $age; ready = $ready }
  }
  $checks.sourceProgressThroughout = $sourceOk
  $checks.programSourcesAdmittedThroughout = Test-DrillAdmissionsReady $s
  if ($Plan.Stream) { $checks.streamHealthyThroughout = @(Get-DrillStreamProblems $s -ExcludeDestinations $Plan.NdiDestinations).Count -eq 0 }
  if ($Plan.Ndi) { $checks.ndiHealthyThroughout = @(Get-DrillNdiProblems $s).Count -eq 0 }
  if ($Measuring) {
    $Throughout.samples++
    foreach ($name in $checks.Keys) {
      if (-not $checks[$name] -and $Throughout[$name]) {
        $Throughout[$name] = $false
        if ($script:DrillThroughoutFacts -contains $name) { continue }
        if (@($Throughout.firstFailures).Count -lt 16) { $Throughout.firstFailures += [ordered]@{ flag = $name; utc = [DateTime]::UtcNow.ToString('o'); elapsedMs = $ElapsedMs } }
      }
    }
    if ($null -eq $Throughout.encoderPlacement) { $Throughout.encoderPlacement = @{} }
    foreach ($id in $Plan.IsoSourceIds) {
      $track = @($iso | Where-Object { $_.sourceId -eq $id }) | Select-Object -First 1
      $path = if ($track -and $track.PSObject.Properties['encoderPath'] -and $track.encoderPath) { [string]$track.encoderPath } else { 'not reported' }
      if (-not $Throughout.encoderPlacement.ContainsKey($id)) { $Throughout.encoderPlacement[$id] = [ordered]@{ paths = @(); changed = $false; notReportedSamples = 0 } }
      $entry = $Throughout.encoderPlacement[$id]
      if ($path -eq 'not reported') {
        # Lazy ISO opens report no path until the writer begins; count it, but it is not a path.
        $entry.notReportedSamples = [int]$entry.notReportedSamples + 1
      } elseif (@($entry.paths) -notcontains $path) {
        # Only a MEASURED path following another measured path is a change.
        if (@($entry.paths).Count) { $entry.changed = $true }
        $entry.paths = @($entry.paths) + $path
      }
    }
  }
  return [pscustomobject]@{ Checks = $checks; Sources = @($progressRows) }
}

function Get-DrillStreamNumber($Stream, [string]$Name) {
  # A counter the snapshot did not report is $null, never 0.
  if ($null -eq $Stream -or -not $Stream.PSObject.Properties[$Name] -or $null -eq $Stream.$Name) { return $null }
  $value = 0.0
  if ([double]::TryParse([string]$Stream.$Name, [Globalization.NumberStyles]::Float, [Globalization.CultureInfo]::InvariantCulture, [ref]$value)) { return $value }
  return $null
}

function Get-DrillEncoderCost {
  # #935: one interval of measured encoder cost, pure. Core CPU % is the core
  # process's CPU time delta over the wall delta, normalized to logical
  # processors. Each SOFTWARE ISO gets its cumulative mean encode work per muxed
  # frame (videoWorkUs / muxVideoFrameCount), the same per-interval mean, and its
  # droppedFrames. Anything not measurable from the two samples is $null, never 0.
  param($PreviousCpuMs, $CurrentCpuMs, $PreviousWallMs, $CurrentWallMs, [int]$LogicalProcessors,
        [object[]]$PreviousStreams = @(), [object[]]$CurrentStreams = @())
  $cpu = $null
  if ($null -ne $PreviousCpuMs -and $null -ne $CurrentCpuMs -and $null -ne $PreviousWallMs -and $null -ne $CurrentWallMs -and
      $LogicalProcessors -gt 0 -and [double]$CurrentWallMs -gt [double]$PreviousWallMs) {
    $cpu = 100.0 * ([double]$CurrentCpuMs - [double]$PreviousCpuMs) / (([double]$CurrentWallMs - [double]$PreviousWallMs) * $LogicalProcessors)
  }
  $software = @{}
  foreach ($stream in @($CurrentStreams | Where-Object { $_ -and $_.kind -eq 'iso' -and $_.encoderPath -eq 'software' })) {
    $work = Get-DrillStreamNumber $stream 'videoWorkUs'
    $frames = Get-DrillStreamNumber $stream 'muxVideoFrameCount'
    $mean = if ($null -ne $work -and $null -ne $frames -and $work -gt 0 -and $frames -gt 0) { $work / $frames } else { $null }
    $interval = $null
    $previous = @($PreviousStreams | Where-Object { $_ -and $_.sourceId -eq $stream.sourceId }) | Select-Object -First 1
    if ($previous) {
      $pw = Get-DrillStreamNumber $previous 'videoWorkUs'; $pf = Get-DrillStreamNumber $previous 'muxVideoFrameCount'
      if ($null -ne $work -and $null -ne $frames -and $null -ne $pw -and $null -ne $pf -and $frames -gt $pf -and $work -ge $pw) {
        $interval = ($work - $pw) / ($frames - $pf)
      }
    }
    $software[[string]$stream.sourceId] = [ordered]@{ isoIndex = $(Get-DrillStreamNumber $stream 'isoIndex'); meanVideoWorkUs = $mean
      intervalVideoWorkUs = $interval; droppedFrames = $(Get-DrillStreamNumber $stream 'droppedFrames'); frameRate = $(Get-DrillStreamNumber $stream 'frameRate') }
  }
  return [pscustomobject]@{ cpuPercent = $cpu; software = $software }
}

function New-DrillEncoderCostRecord {
  param([int]$LogicalProcessors)
  return @{ samples = 0; cpuSamples = 0; cpuSum = 0.0; cpuPeak = $null; logicalProcessors = $LogicalProcessors; software = @{} }
}

function Add-DrillEncoderCost {
  # Accumulates one Get-DrillEncoderCost interval into the run record.
  param([Parameter(Mandatory)]$Record, [Parameter(Mandatory)]$Interval)
  $Record.samples++
  if ($null -ne $Interval.cpuPercent) {
    $Record.cpuSamples++; $Record.cpuSum += [double]$Interval.cpuPercent
    if ($null -eq $Record.cpuPeak -or [double]$Interval.cpuPercent -gt $Record.cpuPeak) { $Record.cpuPeak = [double]$Interval.cpuPercent }
  }
  foreach ($id in @($Interval.software.Keys)) {
    $now = $Interval.software[$id]
    if (-not $Record.software.ContainsKey($id)) {
      $Record.software[$id] = [ordered]@{ isoIndex = $now.isoIndex; meanVideoWorkUs = $null; peakIntervalVideoWorkUs = $null
        droppedFramesStart = $now.droppedFrames; droppedFramesEnd = $now.droppedFrames; frameRate = $now.frameRate }
    }
    $entry = $Record.software[$id]
    if ($null -ne $now.isoIndex) { $entry.isoIndex = $now.isoIndex }
    if ($null -ne $now.frameRate) { $entry.frameRate = $now.frameRate }
    if ($null -ne $now.meanVideoWorkUs) { $entry.meanVideoWorkUs = $now.meanVideoWorkUs }
    if ($null -ne $now.intervalVideoWorkUs -and ($null -eq $entry.peakIntervalVideoWorkUs -or $now.intervalVideoWorkUs -gt $entry.peakIntervalVideoWorkUs)) {
      $entry.peakIntervalVideoWorkUs = $now.intervalVideoWorkUs
    }
    if ($null -eq $entry.droppedFramesStart) { $entry.droppedFramesStart = $now.droppedFrames }
    if ($null -ne $now.droppedFrames) { $entry.droppedFramesEnd = $now.droppedFrames }
  }
}

function ConvertTo-DrillEncoderCostJson {
  # measurement.json `encoderCost`: supplementary, explains a FAIL, never causes one.
  param([Parameter(Mandatory)]$Record)
  $mean = if ($Record.cpuSamples -gt 0) { [math]::Round($Record.cpuSum / $Record.cpuSamples, 1) } else { $null }
  $peak = if ($null -ne $Record.cpuPeak) { [math]::Round($Record.cpuPeak, 1) } else { $null }
  return [ordered]@{ samples = $Record.samples; cpuSamples = $Record.cpuSamples; logicalProcessors = $Record.logicalProcessors
    coreCpuPercent = [ordered]@{ mean = $mean; peak = $peak }; software = $Record.software }
}

function Get-DrillSampleRow {
  # A trimmed per-second row (the reference stored the whole snapshot each
  # second). `snapshot` keeps exactly what program-source-admission-capture.mjs
  # reads (programFrame + programSourceAdmission).
  param($Envelope, [double]$ElapsedMs, $Checks, $Sources)
  $s = $Envelope.snapshot
  [ordered]@{
    utc = [DateTime]::UtcNow.ToString('o'); qpc = [Diagnostics.Stopwatch]::GetTimestamp().ToString(); elapsedMs = $ElapsedMs
    ageMs = $Envelope.ageMs; coreEpoch = $s.graphics.coreEpoch; recording = $s.recording.lifecycle.state
    programBuffer = $s.programBuffer; programEncoderHardware = $s.recording.encoder.hardwareAccelerated
    programEncoderPath = $(if ($s.recording.encoder -and $s.recording.encoder.PSObject.Properties['encoderPath']) { $s.recording.encoder.encoderPath } else { $null })
    iso = @($s.recording.streams | ForEach-Object { [ordered]@{ kind = $_.kind; sourceId = $_.sourceId; framesWritten = $_.framesWritten; encoderPath = $_.encoderPath
        isoIndex = $_.isoIndex; videoWorkUs = $_.videoWorkUs; muxVideoFrameCount = $_.muxVideoFrameCount; droppedFrames = $_.droppedFrames } })
    senders = @($s.outputSenderSession.senders | ForEach-Object { [ordered]@{ destination = $_.destination; framesSent = $_.framesSent; programHeldFrames = $(if ($_.PSObject.Properties['programHeldFrames']) { $_.programHeldFrames } else { $null })
        lastFrameNumber = $(if ($_.PSObject.Properties['lastFrameNumber']) { $_.lastFrameNumber } else { $null }); fps = $_.fps; retryCount = $_.retryCount; status = $_.status
        # #1718: which call this destination's worker is in, and for how long.
        asyncWorker = $(if ($_.PSObject.Properties['asyncWorker'] -and $_.asyncWorker) { [ordered]@{ operation = $_.asyncWorker.operation; stage = $_.asyncWorker.stage
          operationAgeMs = $_.asyncWorker.operationAgeMs; queuedItems = $_.asyncWorker.queuedItems; pendingAudioMs = $_.asyncWorker.pendingAudioMs; behind = $_.asyncWorker.behind } } else { $null }) } })
    senderWarnings = @($s.outputSenderSession.warnings)
    virtualCamera = $(if ($s.PSObject.Properties['virtualCamera']) { [ordered]@{ status = $s.virtualCamera.status; framesPublished = $s.virtualCamera.framesPublished } } else { $null })
    sources = $Sources; checks = $Checks
    snapshot = [ordered]@{ programFrame = $s.programFrame; programSourceAdmission = $s.programSourceAdmission }
  }
}

# Allowlisted failure evidence: neither request nor response text is accepted.
function Format-DrillActionFailure([string]$Action, [int]$StatusCode = 0, [bool]$UnknownAction = $false) {
  $safeAction = if ($Action -cmatch '^[a-zA-Z][a-zA-Z0-9.]{0,79}$') { $Action } else { 'control action' }
  $status = if ($StatusCode -ge 100 -and $StatusCode -le 599) { "HTTP $StatusCode" } else { 'transport failure' }
  $classification = if ($StatusCode -eq 400 -and $UnknownAction) { "Unknown action '$safeAction'. " } else { '' }
  return "$safeAction failed ($status); ${classification}request and response details omitted from evidence."
}

function Get-DrillRemoteWarmupProblems($Envelope, $Plan) {
  if (-not $Plan.RemoteIds.Count) { return @() }
  if (-not $Envelope.available -or $Envelope.ageMs -ge 1000 -or $null -eq $Envelope.snapshot) { return @('remote snapshot unavailable or stale') }
  $problems = @()
  foreach ($id in $Plan.RemoteIds) {
    if (-not (Test-DrillRemoteLive1080 $Envelope.snapshot $id)) { $problems += "remote $id not live at 1920x1080 before Record" }
  }
  return $problems
}

# ---------------------------------------------------------------- isolated profile (final review I6)
# Owner rule: the drill never reads, patches, backs up or restores anything in the
# owner's %LOCALAPPDATA%\CoreVideoPro. The app is launched on a fresh profile
# inside the evidence folder, seeded from scripts\qa\outputs-drill-profile.
# LOCALAPPDATA / APPDATA / COREVIDEO_BROWSER_PROFILE_DIR cover the core and its
# children (they read the environment). The .NET shell resolves its folders with
# the Known Folder API, which ignores those variables, so the shell is pointed at
# the profile by COREVIDEO_APP_DATA_DIR (every store that defaults into the app
# folder: logs, recent meetings, crash watermark and folder, telemetry consent,
# update dismissal, OAuth relay, RTMP ingest, credentials, the Zoom
# token) plus the per-store overrides (fix round 2). Fix round 3: the drill never
# reads or uses the owner's Zoom token (a refresh spends Zoom's single-use refresh
# token, and the owner's next join would then fail and delete their sign-in). A
# meeting run (-RemoteIds) uses the drill's own sign-in file,
# D:\CoreVideo-QA\drill-credentials\zoom-oauth.json by default (-ZoomCredentialFolder),
# signed in once by the owner with -SignInZoom and refreshed in place like any
# token file. A local run needs no token.
$script:DrillProfileTemplate = Join-Path $PSScriptRoot 'outputs-drill-profile'
# The overrides an install must honour to run isolated (the shell binary names each one).
$script:DrillIsolationVariables = @('COREVIDEO_OUTPUT_PREFS_DIR', 'COREVIDEO_SHOW_INPUT_ROSTER_DIR', 'COREVIDEO_SOURCES_WORKSPACE_PREFS_PATH',
  'COREVIDEO_STUDIO_LAYOUT_PREFS_PATH', 'COREVIDEO_GRAPHICS_DOCUMENT_PATH', 'COREVIDEO_GRAPHICS_ASSET_ROOT', 'COREVIDEO_APP_DATA_DIR')
# Only with -RemoteIds: the drill's own Zoom sign-in file (the shell must honour the token path override).
$script:DrillZoomTokenVariables = @('COREVIDEO_ZOOM_TOKEN_PATH', 'COREVIDEO_OUTPUTS_DRILL')
# Where the drill keeps its own Zoom sign-in, across runs. Outside the owner's %LOCALAPPDATA%\CoreVideoPro and
# outside any evidence folder (evidence is shared; the token is DPAPI-protected but still a credential).
$script:DrillZoomCredentialFolder = 'D:\CoreVideo-QA\drill-credentials'
$script:DrillMediaBinVariable = 'COREVIDEO_MEDIA_BIN_DIR'

function Get-DrillZoomTokenPath {
  # The drill's own Zoom sign-in file (never the owner's).
  param([Parameter(Mandatory)][string]$CredentialFolder)
  return (Join-Path $CredentialFolder 'zoom-oauth.json')
}

function Test-DrillZoomSignIn {
  # True when the drill's sign-in file holds a refresh token. The app writes "{}"
  # after Zoom refuses the refresh (invalid_grant), which counts as signed out.
  param([Parameter(Mandatory)][string]$Path)
  if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { return $false }
  try { $json = [IO.File]::ReadAllText($Path) | ConvertFrom-Json } catch { return $false }
  return [bool]($json -and $json.PSObject.Properties['RefreshToken'] -and -not [string]::IsNullOrWhiteSpace([string]$json.RefreshToken))
}

function Get-DrillZoomSignInNeeded {
  # Null when the drill is signed in to Zoom; otherwise the one plain sentence naming the one-time step.
  param([Parameter(Mandatory)][string]$Path)
  if (Test-DrillZoomSignIn -Path $Path) { return $null }
  return "The drill is not signed in to Zoom (no usable sign-in at $Path): run scripts\qa\outputs-drill.ps1 -SignInZoom once, sign in with Zoom in the window that opens, and close the app."
}

function Get-DrillFileStamp {
  # 'missing', or "<last-write ticks>|<SHA-256>" of a drill-owned file (fix round 4: proves a run changed it).
  param([Parameter(Mandatory)][string]$Path)
  if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { return 'missing' }
  $item = Get-Item -LiteralPath $Path
  return [string]$item.LastWriteTimeUtc.Ticks + '|' + (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash
}

function Test-DrillZoomSignInSaved {
  # True only when THIS run saved a sign-in: the file changed since -Before and now holds a refresh token.
  param([Parameter(Mandatory)][string]$Path, [Parameter(Mandatory)][string]$Before)
  return (Test-DrillZoomSignIn -Path $Path) -and ((Get-DrillFileStamp -Path $Path) -ne $Before)
}

# ---------------------------------------------------------------- the drill's CoreVideo account (platform phase 2, Task 12)
# A licence build (one that honours COREVIDEO_ACCOUNT_DIR) decides its licence at launch, so the drill keeps its OWN signed-in
# account across runs: %LOCALAPPDATA%\CoreVideoPro-drill-account by default (-AccountFolder), signed in once with -SignInCoreVideo
# (the owner approves the drill machine at manage.corevideo.io/activate) and renewed in place by the app. Never the owner's
# %LOCALAPPDATA%\CoreVideoPro, never inside an evidence folder (evidence is shared; the folder holds a DPAPI-protected credential).
$script:DrillCoreVideoAccountVariables = @('COREVIDEO_ACCOUNT_DIR', 'COREVIDEO_PLATFORM_HTTP_PROXY')
$script:DrillPlatformOrigin = 'https://manage.corevideo.io'

function Get-DrillDefaultAccountFolder {
  param([Parameter(Mandatory)][string]$OwnerLocalAppData)
  return (Join-Path $OwnerLocalAppData 'CoreVideoPro-drill-account')
}

# Fix round 1: the guard compares canonical paths, so no spelling of the owner's folder gets past it. Windows PowerShell 5.1 has no
# ResolveLinkTarget, so the final path comes from GetFinalPathNameByHandle (it resolves junctions and symbolic links on the folder
# and every ancestor) and GetLongPathName (8.3 names).
if (-not ('CoreVideoDrill.PathNative' -as [type])) {
  Add-Type -Namespace CoreVideoDrill -Name PathNative -MemberDefinition @'
[DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
public static extern Microsoft.Win32.SafeHandles.SafeFileHandle CreateFileW(string name, uint access, uint share, IntPtr security, uint disposition, uint flags, IntPtr template);
[DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
public static extern uint GetFinalPathNameByHandleW(Microsoft.Win32.SafeHandles.SafeFileHandle handle, System.Text.StringBuilder path, uint size, uint flags);
[DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
public static extern uint GetLongPathNameW(string shortPath, System.Text.StringBuilder longPath, uint size);
'@
}

function Get-DrillFinalPath {
  # The final DOS path of an existing file or folder (links followed, long names), or $null when it cannot be opened.
  param([Parameter(Mandatory)][string]$Path)
  # No access rights (metadata only), every share mode, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS (needed to open a folder).
  $handle = [CoreVideoDrill.PathNative]::CreateFileW($Path, 0, 7, [IntPtr]::Zero, 3, 0x02000000, [IntPtr]::Zero)
  try {
    if ($handle.IsInvalid) { return $null }
    $buffer = New-Object System.Text.StringBuilder 32768
    if ([CoreVideoDrill.PathNative]::GetFinalPathNameByHandleW($handle, $buffer, 32768, 0) -eq 0) { return $null }
    $final = $buffer.ToString()
  } finally { if ($null -ne $handle) { $handle.Dispose() } }
  if ($final.StartsWith('\\?\UNC\', [StringComparison]::OrdinalIgnoreCase)) { $final = '\\' + $final.Substring(8) }
  elseif ($final.StartsWith('\\?\')) { $final = $final.Substring(4) }
  $long = New-Object System.Text.StringBuilder 32768
  if ([CoreVideoDrill.PathNative]::GetLongPathNameW($final, $long, 32768) -gt 0) { $final = $long.ToString() }
  return $final
}

function Resolve-DrillCanonicalPath {
  # The canonical form of a local drive path with a trailing '\': the deepest existing ancestor resolved by Get-DrillFinalPath,
  # then the part that does not exist yet appended as written. $null when the existing part cannot be resolved.
  param([Parameter(Mandatory)][string]$Path)
  $full = [IO.Path]::GetFullPath($Path)
  if ($full.Length -gt 3) { $full = $full.TrimEnd('\') }
  $existing = $full
  $tail = New-Object System.Collections.Generic.List[string]
  while ($existing -and -not ([IO.Directory]::Exists($existing) -or [IO.File]::Exists($existing))) {
    $tail.Insert(0, [IO.Path]::GetFileName($existing))
    $existing = [IO.Path]::GetDirectoryName($existing)
  }
  if ($existing) {
    $resolved = Get-DrillFinalPath -Path $existing
    if (-not $resolved) { return $null }
  } else { $resolved = $full.Substring(0, [Math]::Min(3, $full.Length)); $tail.Clear(); foreach ($part in $full.Substring($resolved.Length).Split('\')) { if ($part) { $tail.Add($part) } } }
  foreach ($part in $tail) { $resolved = Join-Path $resolved $part }
  return $resolved.TrimEnd('\') + '\'
}

function Test-DrillLocalDrivePath([string]$Value) {
  # A drive-qualified path (C:\...) and nothing else: \\?\, \\.\ and UNC spellings (\\server\share, \\localhost\C$) are refused,
  # because each can name the owner's folder without looking like it.
  if ([string]::IsNullOrWhiteSpace($Value)) { return $false }
  $v = $Value.Replace('/', '\')
  return $v -match '^[A-Za-z]:\\' -and -not $v.StartsWith('\\')
}

function Test-DrillAccountFolder {
  # The problems with an account folder for the drill; empty = usable. Refuses the owner's %LOCALAPPDATA%\CoreVideoPro, anything
  # inside it or holding it, and anything inside (or holding) the evidence folder -Out. Every side is compared in canonical form
  # (Resolve-DrillCanonicalPath), case-insensitively, with a trailing separator.
  param([AllowEmptyString()][string]$Path, [Parameter(Mandatory)][string]$OwnerLocalAppData, [string]$Out)
  if ([string]::IsNullOrWhiteSpace($Path) -or -not ($Path.StartsWith('\\') -or $Path.StartsWith('//') -or (Test-DrillAbsolutePath $Path))) {
    return @("the drill's account folder must be an absolute path, not '$Path'")
  }
  if (-not (Test-DrillLocalDrivePath $Path)) { return @("the drill's account folder must be a local drive path (C:\...), not a \\?\, device or UNC path: '$Path'") }
  $full = Resolve-DrillCanonicalPath -Path $Path
  $owner = Resolve-DrillCanonicalPath -Path (Join-Path $OwnerLocalAppData 'CoreVideoPro')
  if (-not $full) { return @("the account folder '$Path' could not be resolved to its final path, so it cannot be checked against the owner's folder") }
  if (-not $owner) { return @("the owner's CoreVideo folder could not be resolved to its final path, so the account folder cannot be checked against it") }
  $problems = @()
  if ($full.StartsWith($owner, [StringComparison]::OrdinalIgnoreCase)) {
    $problems += "the account folder $full is the owner's CoreVideo folder $owner or inside it: the drill never uses the owner's account"
  } elseif ($owner.StartsWith($full, [StringComparison]::OrdinalIgnoreCase)) {
    $problems += "the account folder $full holds the owner's CoreVideo folder ${owner}: the drill never uses the owner's account"
  }
  if ($Out) {
    $evidence = Resolve-DrillCanonicalPath -Path $Out
    # Fix round 2: an evidence folder that cannot be resolved fails the check; unresolved text is never compared.
    if (-not $evidence) { return $problems + @("the evidence folder '$Out' could not be resolved to its final path, so the account folder cannot be checked against it") }
    if ($full.StartsWith($evidence, [StringComparison]::OrdinalIgnoreCase) -or $evidence.StartsWith($full, [StringComparison]::OrdinalIgnoreCase)) {
      $problems += "the account folder $full overlaps the evidence folder ${evidence}: keep the drill's account outside any evidence folder"
    }
  }
  return $problems   # callers wrap in @()
}

function Get-DrillCoreVideoAccount {
  # The secret-free facts of the drill's account.json, or $null when there is none or it is unreadable. Never returns the
  # credential, the lease or the machine key's name.
  param([Parameter(Mandatory)][string]$Path)
  $file = Join-Path $Path 'account.json'
  if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { return $null }
  try { $json = [IO.File]::ReadAllText($file) | ConvertFrom-Json } catch { return $null }
  if (-not $json) { return $null }
  $value = { param($name) if ($json.PSObject.Properties[$name]) { $json.$name } else { $null } }
  $refresh = [string](& $value 'refresh')
  $org = & $value 'org'
  return [pscustomobject][ordered]@{
    Origin = [string](& $value 'origin')
    OrgName = $(if ($org -and $org.PSObject.Properties['name']) { [string]$org.name } else { $null })
    # Fix round 1 ruling: evidence keeps only the sign-in kind (device or enrolment), never the raw signed_in_by value.
    SignInKind = $(if (@('device', 'enrolment') -contains [string](& $value 'signed_in_by')) { [string](& $value 'signed_in_by') } else { $null })
    HasLease = -not [string]::IsNullOrWhiteSpace([string](& $value 'lease'))
    HasCredential = $refresh.StartsWith('dpapi:')
    SignedOutReason = [string](& $value 'signed_out_reason')
    PossiblySpent = [bool](& $value 'possibly_spent')
  }
}

function Get-DrillCoreVideoSignInNeeded {
  # Null when the drill's account is usable (production origin, a lease and a stored credential, not signed out); otherwise the
  # one plain sentence naming the one-time step.
  param([Parameter(Mandatory)][string]$Path)
  $account = Get-DrillCoreVideoAccount -Path $Path
  $why = if (-not $account) { 'no account' }
         elseif ($account.Origin -ne $script:DrillPlatformOrigin) { "an account for another origin ($($account.Origin))" }
         elseif ($account.SignedOutReason) { "signed out ($($account.SignedOutReason))" }
         elseif (-not $account.HasCredential) { 'signed out (no credential)' }
         elseif (-not $account.HasLease) { 'no lease' }
         else { $null }
  if (-not $why) { return $null }
  return "The drill is not signed in to CoreVideo ($why in $Path): run scripts\qa\outputs-drill.ps1 -SignInCoreVideo once, approve this PC at manage.corevideo.io/activate in the window that opens, and close the app."
}

function Test-DrillPlatformProxyUrl([string]$Value) {
  # The only value COREVIDEO_PLATFORM_HTTP_PROXY accepts (PlatformHttp.CreateHandler), with the loopback IP the proxy listens on.
  return $Value -match '^http://127\.0\.0\.1:([1-9][0-9]{0,4})/?$' -and [int]$Matches[1] -le 65535
}

# The platform outage (-PlatformOutage): one control renewal through the proxy in pass mode when the measured interval starts,
# the switch at minute 2 of the interval, then a renewal every 60 s until the interval ends.
$script:DrillOutageSwitchSeconds = 120
$script:DrillOutageRenewSeconds = 60
$script:DrillOutageMinimumSeconds = 180
# Outcomes a platform outage may give a renewal (account.lastRenewal.outcome). Anything that signs out, refuses or locks is a fail.
$script:DrillOutageAcceptedOutcomes = @('unreachable', 'failed', 'quarantined', 'busy')

function Get-DrillOutageSchedule {
  # [ordered] @{ at = seconds after the measured start; phase = control | outage }, plus the switch time.
  param([Parameter(Mandatory)][int]$Seconds)
  $renewals = @([pscustomobject]@{ at = 0; phase = 'control' })
  for ($at = $script:DrillOutageSwitchSeconds; $at -le $Seconds; $at += $script:DrillOutageRenewSeconds) { $renewals += [pscustomobject]@{ at = $at; phase = 'outage' } }
  return [pscustomobject]@{ switchAt = $script:DrillOutageSwitchSeconds; renewals = $renewals }
}

# Fix round 1: a renewal of the drill's is waited for while the app's own renewal runs (account.renew answers in-progress), up to
# 20 s (a renewal is bounded by 15 s), so the app's tick is never taken for the drill's request.
$script:DrillRenewalWaitSeconds = 20

function Test-DrillRenewalWait {
  # True when the drill should ask again in a second instead of recording this answer.
  param([bool]$Started, [AllowNull()][string]$Reason, [double]$Waited)
  return (-not $Started) -and $Reason -eq 'in-progress' -and $Waited -lt $script:DrillRenewalWaitSeconds
}

function Test-DrillRenewalResolved {
  # True when account.lastRenewal ($After) is the outcome of the renewal the drill sent at $SentUtc: the object (at and outcome)
  # differs from the one read just before sending ($Before), and its `at` is not before the second the request was sent. `at` has
  # 1 s resolution, so an outcome that changes within the same second still counts, and an older tick of the app's does not.
  param($Before, $After, [Parameter(Mandatory)][DateTime]$SentUtc)
  if (-not $After -or -not $After.at) { return $false }
  if ($Before -and ([string]$Before.at -eq [string]$After.at) -and ([string]$Before.outcome -eq [string]$After.outcome)) { return $false }
  try {
    $at = if ($After.at -is [DateTime]) { ([DateTime]$After.at).ToUniversalTime() }
          else { [DateTimeOffset]::Parse([string]$After.at, [Globalization.CultureInfo]::InvariantCulture).UtcDateTime }
  } catch { return $false }
  $sent = $SentUtc.ToUniversalTime()
  $sentSecond = $sent.AddTicks(-($sent.Ticks % [TimeSpan]::TicksPerSecond))
  return $at -ge $sentSecond
}

function Get-DrillOutageVerdict {
  # Judges the renewal records of a -PlatformOutage run. Records: { phase, started, reason, outcome, account { signedIn, runningTier,
  # watermark } }. Passes when the control renewal renewed (the tunnel and the account work), every outage renewal started and
  # ended without renewing and without a sign-out, at least two outage renewals ended, and the running tier and the core's
  # watermark never changed (an outage changes no output).
  param([Parameter(Mandatory)][string]$Mode, [AllowEmptyCollection()][object[]]$Records = @(), $StartAccount)
  $problems = @()
  $control = @($Records | Where-Object { $_.phase -eq 'control' })
  $outage = @($Records | Where-Object { $_.phase -eq 'outage' })
  if (-not $control.Count) { $problems += 'no control renewal was recorded' }
  elseif ($control[0].outcome -ne 'renewed') { $problems += "the control renewal (pass mode) ended '$($control[0].outcome)', not 'renewed': the run proves nothing about an outage" }
  $ended = @($outage | Where-Object { $_.outcome })
  if ($ended.Count -lt 2) { $problems += "only $($ended.Count) renewal(s) during the $Mode outage ended with an outcome; at least 2 are needed" }
  foreach ($r in $outage) {
    if (-not $r.started) { $problems += "a renewal at +$($r.at) s did not start ($($r.reason))"; continue }
    if (-not $r.outcome) { $problems += "a renewal at +$($r.at) s reported no outcome" }
    elseif ($r.outcome -eq 'renewed') { $problems += "a renewal at +$($r.at) s renewed during the $Mode outage: the proxy did not cut the platform off" }
    elseif ($script:DrillOutageAcceptedOutcomes -notcontains $r.outcome) { $problems += "a renewal at +$($r.at) s ended '$($r.outcome)': an outage must never sign out, refuse or lock" }
  }
  if ($StartAccount) {
    foreach ($r in $Records) {
      if (-not $r.account) { continue }
      if ($r.account.signedIn -ne $true) { $problems += "signed out at +$($r.at) s" }
      if ($r.account.runningTier -ne $StartAccount.runningTier) { $problems += "the running tier changed at +$($r.at) s ($($StartAccount.runningTier) -> $($r.account.runningTier))" }
      if ($r.account.watermark -ne $StartAccount.watermark) { $problems += "the core's watermark changed at +$($r.at) s ($($StartAccount.watermark) -> $($r.account.watermark))" }
    }
  } else { $problems += 'the account node at the start was not recorded' }
  return [pscustomobject][ordered]@{ mode = $Mode; passed = ($problems.Count -eq 0); problems = $problems }
}

function Get-DrillWatermarkExpectation {
  # What every output must show, from the account node at the start: the core's fact 'on' -> marked, 'off' -> clean; anything
  # else (no fact, unsupported, unavailable) is not judged.
  param($Account)
  if (-not $Account) { return $null }
  switch ([string]$Account.watermark) { 'on' { return 'marked' } 'off' { return 'clean' } default { return $null } }
}

# Landing L3 I-1: the owner ruled the trial mark is on every recording and ISO, the stream, the virtual camera (and so the Zoom send),
# NDI Program and the NDI key. Each is named here, so a watermark verdict can say which it judged and which it could not.
$script:DrillWatermarkOutputs = [ordered]@{
  recordings = 'Program recording and ISO'
  stream     = 'Stream'
  vcam       = 'Virtual camera (and so the Zoom send)'
  ndiProgram = 'NDI Program'
  ndiKey     = 'NDI key'
}

function Get-DrillWatermarkInputs {
  # What the watermark verdict can read for each owner-ruled output, and the outputs it cannot (named, with the reason): a run never
  # passes on the recordings alone. RecordingFolder: every .mp4/.mov/.mkv/.ts under it. StreamCapture: stream-received.ts (pass it only
  # when the run streamed). VcamVerdict: the JSON the live read of the vcam mapping wrote (watermark-verdict.py on the .shm while the OS
  # camera receiver ran). NdiProgramCapture / NdiKeyCapture: ndi-receive.py's sampled <stem>.watermark.bgra (-GraphicsFtb).
  param([string]$RecordingFolder, [string]$StreamCapture, [string]$VcamVerdict, [string]$NdiProgramCapture, [string]$NdiKeyCapture)
  $files = @(); $keys = @(); $judged = @(); $notJudged = @()
  $names = $script:DrillWatermarkOutputs
  $recordings = @(if ($RecordingFolder -and (Test-Path -LiteralPath $RecordingFolder)) {
      Get-ChildItem -LiteralPath $RecordingFolder -Recurse -File | Where-Object { $_.Extension -in '.mp4', '.mov', '.mkv', '.ts' } | ForEach-Object { $_.FullName } })
  if ($recordings.Count) { $files += $recordings; $judged += $names.recordings } else { $notJudged += "$($names.recordings): no recording in the evidence" }
  if ($StreamCapture -and (Test-Path -LiteralPath $StreamCapture)) { $files += $StreamCapture; $judged += $names.stream }
  else { $notJudged += "$($names.stream): no stream capture (-SkipStream, or the SRT sink wrote nothing)" }
  $vcam = $null
  if ($VcamVerdict -and (Test-Path -LiteralPath $VcamVerdict)) { $vcam = $VcamVerdict; $judged += $names.vcam }
  else { $notJudged += "$($names.vcam): its mapping was not read while the OS camera received frames (-SkipVirtualCamera, or the read did not finish)" }
  if ($NdiProgramCapture -and (Test-Path -LiteralPath $NdiProgramCapture)) { $files += $NdiProgramCapture; $judged += $names.ndiProgram }
  else { $notJudged += "$($names.ndiProgram): no sampled NDI capture (run with -GraphicsFtb)" }
  if ($NdiKeyCapture -and (Test-Path -LiteralPath $NdiKeyCapture)) { $keys += $NdiKeyCapture; $judged += $names.ndiKey }
  else { $notJudged += "$($names.ndiKey): no sampled NDI capture (run with -GraphicsFtb)" }
  return [pscustomobject][ordered]@{ Files = $files; KeyFiles = $keys; VcamVerdict = $vcam; Judged = $judged; NotJudged = $notJudged }
}

function Get-DrillNdiWatermarkCaptures {
  # The sampled captures ndi-receive.py --watermark-every wrote, from graphics\captures.json (folder and the two source names);
  # nulls when there is no captures.json (no -GraphicsFtb).
  param([Parameter(Mandatory)][string]$CapturesJson)
  if (-not (Test-Path -LiteralPath $CapturesJson)) { return [pscustomobject]@{ Program = $null; Key = $null } }
  $c = Get-Content -LiteralPath $CapturesJson -Raw | ConvertFrom-Json
  $at = { param($source) if ($c.folder -and $source) { Join-Path $c.folder ((Get-DrillNdiFileStem ([string]$source)) + '.watermark.bgra') } else { $null } }
  return [pscustomobject]@{ Program = (& $at $c.program); Key = (& $at $c.key) }
}

function Get-DrillNdiWatermarkEvery {
  # Every Nth NDI frame kept for the watermark verdict: about 60 frames over the capture at 60 fps and never more than one a second
  # (a 1080p BGRA frame is 8.3 MB), so the verdict covers the whole run without a --raw capture.
  param([Parameter(Mandatory)][int]$Seconds)
  return [int][Math]::Max(60, [Math]::Ceiling($Seconds * 60 / 60.0))
}

function Get-DrillVcamMappingPath {
  # The vcam mapping the camera DLL serves (native/src/modules/VirtualCameraShm.h): COREVIDEO_VCAM_SHM_DIR (test isolation only), else
  # %ProgramData%\CoreVideoPro. Read-only: watermark-verdict.py never writes or unlinks it.
  param([string]$ShmDir = $env:COREVIDEO_VCAM_SHM_DIR, [string]$ProgramData = $env:ProgramData)
  $dir = if ($ShmDir) { $ShmDir } else { Join-Path $(if ($ProgramData) { $ProgramData } else { 'C:\ProgramData' }) 'CoreVideoPro' }
  return Join-Path $dir 'vcam-frame.shm'
}

function Get-DrillWatermarkSection {
  # The licence section's watermark verdict. Exits: watermark-verdict.py's exit per part (files, key, vcam; $null = not run). PASS only
  # when the core reported on or off, every owner-ruled output was judged and every part passed; FAIL when any part failed; else NOT
  # JUDGED, naming the outputs that were not. NOT JUDGED fails the run like FAIL: it is never a pass.
  param([string]$Expect, [string]$Fact, [Parameter(Mandatory)]$Inputs, [hashtable]$Exits = @{})
  $problems = @()
  if (-not $Expect) {
    return [pscustomobject][ordered]@{ status = 'NOT JUDGED'; passed = $false; expect = $null; judged = @(); notJudged = @($script:DrillWatermarkOutputs.Values)
      problems = @("the core reported '$(if ($Fact) { $Fact } else { 'nothing' })' at the start (neither on nor off)") }
  }
  foreach ($part in 'files', 'key', 'vcam') {
    if (-not $Exits.ContainsKey($part) -or $null -eq $Exits[$part]) { continue }
    if ([int]$Exits[$part] -ne 0) { $problems += "$part verdict exit $($Exits[$part]) (expected $Expect)" }
  }
  if (@($Inputs.Files).Count -and -not ($Exits.ContainsKey('files') -and $null -ne $Exits.files)) { $problems += 'the files were not judged' }
  if (@($Inputs.KeyFiles).Count -and -not ($Exits.ContainsKey('key') -and $null -ne $Exits.key)) { $problems += 'the NDI key was not judged' }
  if ($Inputs.VcamVerdict -and -not ($Exits.ContainsKey('vcam') -and $null -ne $Exits.vcam)) { $problems += 'the vcam read has no exit code' }
  $status = if ($problems.Count) { 'FAIL' } elseif (@($Inputs.NotJudged).Count) { 'NOT JUDGED' } else { 'PASS' }
  return [pscustomobject][ordered]@{ status = $status; passed = ($status -eq 'PASS'); expect = $Expect; judged = @($Inputs.Judged)
    notJudged = @($Inputs.NotJudged); problems = $problems }
}

function Get-DrillExpectedEnforcement {
  # #1573: the release launch gate is set once, in native-shell\LicenceGate.props. off ships 'dormant' (no gate, licensing dormant,
  # every output clean), on ships 'enforced'. Anything else is a broken checkout, named.
  param([string]$PropsPath = (Join-Path $PSScriptRoot '..\..\native-shell\LicenceGate.props'))
  [xml]$props = Get-Content -LiteralPath $PropsPath -Raw -Encoding UTF8
  $gate = "$($props.Project.PropertyGroup.CoreVideoLicenceGate)".Trim()
  switch ($gate) {
    'on' { return 'enforced' }
    'off' { return 'dormant' }
    default { throw "native-shell\LicenceGate.props sets CoreVideoLicenceGate to '$gate'; it must be on or off." }
  }
}

function Get-DrillLicenceEnforcementProblem {
  # Landing L3 I-2: a licence build is found by the account variables in its assemblies (Test-DrillLicenceSupport), which a dev build
  # has too. Only the app's own account.enforcement says what this build does: anything but the release gate's value
  # (Get-DrillExpectedEnforcement) fails the licence section, named.
  param($StartAccount, [string]$Expected = (Get-DrillExpectedEnforcement))
  if (-not $StartAccount) { return 'the account node was not read at the start: this build''s enforcement is unknown' }
  $e = [string]$StartAccount.enforcement
  if ($e -ne $Expected) { return "this build reports enforcement '$(if ($e) { $e } else { 'nothing' })', not '$Expected' (native-shell\LicenceGate.props): a dev or mismatched build proves nothing about the licence" }
  return $null
}

function Get-DrillOwnerCrashFolder {
  # Where Windows writes CoreVideo crash dumps (the installer's WER LocalDumps folder,
  # REG_EXPAND_SZ %LOCALAPPDATA%\CoreVideoPro\crashes; WerFault very likely expands it in the user's own environment,
  # not the drill's launch, which is unverified).
  param([Parameter(Mandatory)][string]$OwnerLocalAppData)
  return [IO.Path]::Combine($OwnerLocalAppData, 'CoreVideoPro', 'crashes')
}

function Get-DrillFolderListing {
  # Metadata only (relative path, size, last-write ticks), never contents. A missing folder lists nothing.
  param([Parameter(Mandatory)][string]$Path)
  if (-not (Test-Path -LiteralPath $Path -PathType Container)) { return @() }
  $root = (Resolve-Path -LiteralPath $Path).Path.TrimEnd('\') + '\'
  return @(Get-ChildItem -LiteralPath $Path -Recurse -File -Force -ErrorAction SilentlyContinue | ForEach-Object {
      $_.FullName.Substring($root.Length) + '|' + $_.Length + '|' + $_.LastWriteTimeUtc.Ticks } | Sort-Object)
}

function Compare-DrillFolderListing {
  # "added <name>", "removed <name>" or "changed <name>" per entry that differs.
  param([AllowEmptyCollection()][string[]]$Before = @(), [AllowEmptyCollection()][string[]]$After = @())
  $b = @{}; foreach ($line in $Before) { $b[$line.Split('|')[0]] = $line }
  $a = @{}; foreach ($line in $After) { $a[$line.Split('|')[0]] = $line }
  $changes = @()
  foreach ($name in @($a.Keys | Sort-Object)) {
    if (-not $b.ContainsKey($name)) { $changes += "added $name ($($a[$name].Split('|')[1]) bytes)" }
    elseif ($b[$name] -ne $a[$name]) { $changes += "changed $name" }
  }
  foreach ($name in @($b.Keys | Sort-Object)) { if (-not $a.ContainsKey($name)) { $changes += "removed $name" } }
  return $changes   # callers wrap in @()
}

function Test-DrillAbsolutePath([string]$Value) {
  # A drive-qualified (C:\...) or UNC (\\server\...) path; blank, relative and drive-relative are not.
  return -not [string]::IsNullOrWhiteSpace($Value) -and ($Value -match '^[A-Za-z]:\\' -or $Value -match '^\\\\[^\\]')
}

function New-DrillIsolatedProfile {
  # Creates <Out>\profile and seeds it from the template. Returns every path the
  # launch environment points at. Refuses to reuse a non-empty profile folder.
  param([Parameter(Mandatory)][string]$Out, [string]$TemplateDirectory = $script:DrillProfileTemplate)
  $root = Join-Path ([IO.Path]::GetFullPath($Out)) 'profile'
  if ((Test-Path -LiteralPath $root) -and @(Get-ChildItem -LiteralPath $root -Force).Count) { throw "Refusing to reuse a non-empty drill profile: $root" }
  $template = Join-Path $TemplateDirectory 'production-output-preferences.json'
  if (-not (Test-Path -LiteralPath $template)) { throw "Drill profile template not found: $template" }
  $local = Join-Path $root 'LocalAppData'
  $app = Join-Path $local 'CoreVideoPro'
  $isolated = [pscustomobject][ordered]@{
    Root = $root; Template = $TemplateDirectory
    LocalAppData = $local; AppData = (Join-Path $root 'RoamingAppData'); BrowserProfile = (Join-Path $app 'browser-host')
    PreferencesFolder = $app; PreferencesPath = (Join-Path $app 'production-output-preferences.json')
    RosterFolder = $app; MediaBinRoot = (Join-Path $app 'media'); AppDataRoot = $app
    SourcesWorkspacePath = (Join-Path $app 'sources-workspace.json'); StudioLayoutPath = (Join-Path $app 'studio-layout.json')
    GraphicsDocument = (Join-Path $app 'graphics\default.json'); GraphicsAssetRoot = (Join-Path $app 'graphics\assets')
  }
  foreach ($dir in $app, $isolated.AppData, $isolated.MediaBinRoot, (Split-Path -Parent $isolated.GraphicsDocument)) { $null = New-Item -ItemType Directory -Path $dir -Force }
  Copy-Item -LiteralPath $template -Destination $isolated.PreferencesPath
  return $isolated
}

function Test-DrillOwnerDataIsolation {
  # Mirrors the acceptance probe's OwnerDataGuard: every profile path in the
  # launch environment must be inside the evidence folder and must not overlap
  # the owner's CoreVideoPro folder. Returns the problems; empty = isolated.
  param([Parameter(Mandatory)]$Environment, [Parameter(Mandatory)][string]$Out, [string]$OwnerLocalAppData, [string]$OwnerAppData)
  $root = [IO.Path]::GetFullPath($Out).TrimEnd('\') + '\'
  $owner = if ($OwnerLocalAppData) { [IO.Path]::GetFullPath((Join-Path $OwnerLocalAppData 'CoreVideoPro')).TrimEnd('\') + '\' } else { $null }
  $problems = @()
  # Fix round 3: the Zoom token is the drill's own file, never the owner's. It may live outside the evidence folder
  # (the drill-credentials folder persists across runs) but never in the owner's CoreVideoPro or roaming folder.
  if ($Environment.Contains('COREVIDEO_ZOOM_TOKEN_PATH')) {
    $raw = [string]$Environment['COREVIDEO_ZOOM_TOKEN_PATH']
    if (-not (Test-DrillAbsolutePath $raw)) { $problems += "COREVIDEO_ZOOM_TOKEN_PATH must be an absolute path, not '$raw'" }
    else {
      $token = [IO.Path]::GetFullPath($raw)
      $roaming = if ($OwnerAppData) { [IO.Path]::GetFullPath($OwnerAppData).TrimEnd('\') + '\' } else { $null }
      if (($owner -and $token.StartsWith($owner, [StringComparison]::OrdinalIgnoreCase)) -or ($roaming -and $token.StartsWith($roaming, [StringComparison]::OrdinalIgnoreCase))) {
        $problems += "COREVIDEO_ZOOM_TOKEN_PATH is ${token}, inside the owner's folder: the drill must use its own Zoom sign-in, never the owner's"
      }
    }
  }
  # Task 12: the drill's own CoreVideo account, outside the owner's folder and outside the evidence folder; the platform proxy only on
  # loopback; never another platform origin or an enrolment token (a drill never enrols a machine).
  if ($Environment.Contains('COREVIDEO_ACCOUNT_DIR')) {
    if ($OwnerLocalAppData) { $problems += @(Test-DrillAccountFolder -Path ([string]$Environment['COREVIDEO_ACCOUNT_DIR']) -OwnerLocalAppData $OwnerLocalAppData -Out $Out | ForEach-Object { "COREVIDEO_ACCOUNT_DIR: $_" }) }
    elseif (-not (Test-DrillAbsolutePath ([string]$Environment['COREVIDEO_ACCOUNT_DIR']))) { $problems += "COREVIDEO_ACCOUNT_DIR must be an absolute path, not '$($Environment['COREVIDEO_ACCOUNT_DIR'])'" }
  }
  if ($Environment.Contains('COREVIDEO_PLATFORM_HTTP_PROXY') -and -not (Test-DrillPlatformProxyUrl ([string]$Environment['COREVIDEO_PLATFORM_HTTP_PROXY']))) {
    $problems += "COREVIDEO_PLATFORM_HTTP_PROXY must be http://127.0.0.1:<port>, not '$($Environment['COREVIDEO_PLATFORM_HTTP_PROXY'])'"
  }
  foreach ($name in 'COREVIDEO_PLATFORM_URL', 'COREVIDEO_ENROLMENT_TOKEN') { if ($Environment.Contains($name)) { $problems += "$name is never set by the drill (production origin only; no enrolment)" } }
  if ($Environment.Contains('COREVIDEO_ZOOM_TOKEN_READ_ONLY')) { $problems += 'COREVIDEO_ZOOM_TOKEN_READ_ONLY is not a drill variable any more (fix round 3); the owner''s token is never borrowed' }
  foreach ($name in @('LOCALAPPDATA', 'APPDATA', 'COREVIDEO_BROWSER_PROFILE_DIR', $script:DrillMediaBinVariable) + $script:DrillIsolationVariables) {
    if (-not $Environment.Contains($name) -or [string]::IsNullOrWhiteSpace([string]$Environment[$name])) { $problems += "$name is not set for the launch, so the app would use the owner's folder"; continue }
    if (-not (Test-DrillAbsolutePath ([string]$Environment[$name]))) { $problems += "$name must be an absolute path, not '$($Environment[$name])'"; continue }
    $full = [IO.Path]::GetFullPath([string]$Environment[$name]).TrimEnd('\') + '\'
    if (-not $full.StartsWith($root, [StringComparison]::OrdinalIgnoreCase)) { $problems += "$name resolves to $full, outside the evidence folder $root" }
    elseif ($owner -and ($full.StartsWith($owner, [StringComparison]::OrdinalIgnoreCase) -or $owner.StartsWith($full, [StringComparison]::OrdinalIgnoreCase))) { $problems += "$name resolves to $full, which overlaps the owner's $owner" }
  }
  # The browser host reads COREVIDEO_APP_DATA_DIR (else LOCALAPPDATA) at any length; the browser profile folder it derives
  # must stay under MAX_PATH for Chromium. Check that folder, naming the variable it came from (mirrors OwnerDataGuard).
  $hostRoot = if ($Environment.Contains('COREVIDEO_APP_DATA_DIR') -and -not [string]::IsNullOrWhiteSpace([string]$Environment['COREVIDEO_APP_DATA_DIR'])) { @('COREVIDEO_APP_DATA_DIR', ([string]$Environment['COREVIDEO_APP_DATA_DIR'] + '\browser-host')) }
              elseif ($Environment.Contains('LOCALAPPDATA')) { @('LOCALAPPDATA', ([string]$Environment['LOCALAPPDATA'] + '\CoreVideoPro\browser-host')) } else { $null }
  if ($hostRoot -and $hostRoot[1].Length -ge 248) { $problems += "the browser host's profile folder $($hostRoot[1]) (from $($hostRoot[0])) is $($hostRoot[1].Length) characters, over 247. Use a shorter evidence folder." }
  return $problems   # callers wrap in @()
}

function Test-DrillIsolationSupport {
  # The installed shell must honour every override the isolated launch relies
  # on; an older build would silently use the owner's profile. .NET keeps string
  # literals as UTF-16LE in the assembly, so each variable name is searched for
  # there. Returns the names the shell does not contain; empty = supported.
  param([Parameter(Mandatory)][string]$ShellDll, [switch]$MediaBin, [switch]$ZoomToken)
  if (-not (Test-Path -LiteralPath $ShellDll)) { return @("shell assembly not found: $ShellDll") }
  # The shell and its MediaCore assembly (beside it) between them hold every override.
  # A UTF-16LE literal can start at an odd byte offset, so each assembly is decoded at both alignments.
  $text = Get-DrillAssemblyText -ShellDll $ShellDll
  $names = @($script:DrillIsolationVariables) + $(if ($MediaBin) { @($script:DrillMediaBinVariable) } else { @() }) + $(if ($ZoomToken) { $script:DrillZoomTokenVariables } else { @() })
  return @($names | Where-Object { $text.IndexOf($_, [StringComparison]::Ordinal) -lt 0 })   # callers wrap in @()
}

function Get-DrillAssemblyText {
  # The shell assembly and the ones beside it that read overrides (MediaCore: the app folders; Licensing: the platform proxy), as
  # UTF-16LE text at both byte alignments (a literal can start at an odd offset).
  param([Parameter(Mandatory)][string]$ShellDll)
  $decode = { param([byte[]]$b) [Text.Encoding]::Unicode.GetString($b) + "`n" + $(if ($b.Length -gt 1) { [Text.Encoding]::Unicode.GetString($b, 1, $b.Length - 1) } else { '' }) }
  $text = & $decode ([IO.File]::ReadAllBytes($ShellDll))
  foreach ($name in 'CoreVideoPro.MediaCore.dll', 'CoreVideoPro.Licensing.dll') {
    $path = Join-Path (Split-Path -Parent $ShellDll) $name
    if (Test-Path -LiteralPath $path) { $text += "`n" + (& $decode ([IO.File]::ReadAllBytes($path))) }
  }
  return $text
}

function Test-DrillLicenceSupport {
  # The CoreVideo account variables (Task 12) this install does NOT honour. Both missing = a build from before the licence (no
  # account needed); none missing = a licence build (the drill's own account is required); one missing = refused by the caller.
  param([Parameter(Mandatory)][string]$ShellDll)
  if (-not (Test-Path -LiteralPath $ShellDll)) { return @($script:DrillCoreVideoAccountVariables) }
  $text = Get-DrillAssemblyText -ShellDll $ShellDll
  return @($script:DrillCoreVideoAccountVariables | Where-Object { $text.IndexOf($_, [StringComparison]::Ordinal) -lt 0 })   # callers wrap in @()
}

# ---------------------------------------------------------------- -GraphicsFtb (graphics 1.3.0 Task 6.5)

# Every variable the drill may set for the launch. Each is cleared, then set
# from Get-DrillLaunchEnvironment, and put back exactly once the app is found
# (Invoke-DrillWithEnvironment), so nothing outlives the launch.
$script:DrillLaunchEnvironmentNames = @('COREVIDEO_QA_ISO_COUNTER', 'COREVIDEO_QA_PROGRAM_COUNTER', 'COREVIDEO_DELIVERY_TRACE',
  'COREVIDEO_DELIVERY_TRACE_STAGES', 'COREVIDEO_DELIVERY_TRACE_PATH', 'COREVIDEO_GPU_CAPTURE', 'COREVIDEO_PREPARE_PROGRAM_WITHIN_BUDGET',
  'COREVIDEO_NATIVE_MONITOR_DLL_PATH', 'COREVIDEO_ZOOM_ENGINE_PATH', 'COREVIDEO_FFMPEG_BIN_DIR', 'COREVIDEO_MONITOR_DIAGNOSTICS',
  'COREVIDEO_ENCODER_PROBE_MAX_SESSIONS', 'COREVIDEO_GRAPHICS_DOCUMENT_PATH', 'COREVIDEO_GRAPHICS_ASSET_ROOT',
  # QA switches the drill never sets: cleared for the launch so a stray value cannot reach it.
  'COREVIDEO_QA_FORCE_COMMIT_FREE_MB', 'COREVIDEO_QA_RECORDING_STALL_MS',
  # Final review I6: the isolated profile.
  'LOCALAPPDATA', 'APPDATA', 'COREVIDEO_BROWSER_PROFILE_DIR', 'COREVIDEO_OUTPUT_PREFS_DIR', 'COREVIDEO_SHOW_INPUT_ROSTER_DIR',
  'COREVIDEO_MEDIA_BIN_DIR', 'COREVIDEO_SOURCES_WORKSPACE_PREFS_PATH', 'COREVIDEO_STUDIO_LAYOUT_PREFS_PATH',
  # Fix rounds 2 and 3: the shell's whole app folder, and the drill's own Zoom sign-in for a meeting join.
  'COREVIDEO_APP_DATA_DIR', 'COREVIDEO_ZOOM_TOKEN_PATH',
  # Fix round 4: marks the drill's own app (the isolated-primary marker for the sign-in callback); only this script sets it.
  'COREVIDEO_OUTPUTS_DRILL',
  # Task 12: the drill's own CoreVideo account and the outage proxy. COREVIDEO_PLATFORM_URL and COREVIDEO_ENROLMENT_TOKEN are only
  # ever cleared for the launch, never set: a stray value in the drill's shell would point the app at another origin or enrol it.
  'COREVIDEO_ACCOUNT_DIR', 'COREVIDEO_PLATFORM_HTTP_PROXY', 'COREVIDEO_PLATFORM_URL', 'COREVIDEO_ENROLMENT_TOKEN',
  # #1674: QA-only render stall at each live canvas switch (-ForceSwitchStallMs).
  'COREVIDEO_QA_SWITCH_STALL_MS')

function Get-DrillLaunchEnvironment {
  # The variables the installed app is launched with (all fixed at launch): the
  # QA counters, and the isolated profile (New-DrillIsolatedProfile) for every
  # store, so no owner file is read or written. With -GraphicsFtb the graphics
  # document and asset cache point into <Out>\graphics instead of the profile's.
  param([Parameter(Mandatory)][string]$Out, [Parameter(Mandatory)]$IsolatedProfile, [int]$ProbeMaxSessions = 0, [switch]$GraphicsFtb,
        [string]$ZoomTokenPath, [string]$AccountFolder, [string]$PlatformProxy, [int]$ForceSwitchStallMs = 0)
  $values = [ordered]@{ COREVIDEO_QA_ISO_COUNTER = '1'; COREVIDEO_QA_PROGRAM_COUNTER = '1'; COREVIDEO_DELIVERY_TRACE = '1'
    COREVIDEO_DELIVERY_TRACE_STAGES = 'all'; COREVIDEO_DELIVERY_TRACE_PATH = (Join-Path $Out 'arrival-trace.bin') }
  if ($ProbeMaxSessions -gt 0) { $values.COREVIDEO_ENCODER_PROBE_MAX_SESSIONS = [string]$ProbeMaxSessions }
  $values.LOCALAPPDATA = $IsolatedProfile.LocalAppData
  $values.APPDATA = $IsolatedProfile.AppData
  $values.COREVIDEO_BROWSER_PROFILE_DIR = $IsolatedProfile.BrowserProfile
  $values.COREVIDEO_OUTPUT_PREFS_DIR = $IsolatedProfile.PreferencesFolder
  $values.COREVIDEO_SHOW_INPUT_ROSTER_DIR = $IsolatedProfile.RosterFolder
  $values.COREVIDEO_MEDIA_BIN_DIR = $IsolatedProfile.MediaBinRoot
  $values.COREVIDEO_SOURCES_WORKSPACE_PREFS_PATH = $IsolatedProfile.SourcesWorkspacePath
  $values.COREVIDEO_STUDIO_LAYOUT_PREFS_PATH = $IsolatedProfile.StudioLayoutPath
  $values.COREVIDEO_APP_DATA_DIR = $IsolatedProfile.AppDataRoot
  $values.COREVIDEO_OUTPUTS_DRILL = '1'
  # Without -ZoomTokenPath the token follows COREVIDEO_APP_DATA_DIR (the fresh profile has none). With it (a meeting run, or
  # -SignInZoom), the drill's own sign-in file, written back normally when Zoom rotates the token.
  if ($ZoomTokenPath) { $values.COREVIDEO_ZOOM_TOKEN_PATH = $ZoomTokenPath }
  # Task 12: a licence build reads the drill's own account (never the evidence profile's empty default); -PlatformOutage routes the
  # platform through the outage proxy.
  if ($AccountFolder) { $values.COREVIDEO_ACCOUNT_DIR = $AccountFolder }
  if ($PlatformProxy) { $values.COREVIDEO_PLATFORM_HTTP_PROXY = $PlatformProxy }
  # #1674: stall the render thread once at each live canvas switch, so the held-repeat path runs live.
  if ($ForceSwitchStallMs -gt 0) { $values.COREVIDEO_QA_SWITCH_STALL_MS = [string]$ForceSwitchStallMs }
  if ($GraphicsFtb) {
    $values.COREVIDEO_GRAPHICS_DOCUMENT_PATH = Join-Path $Out 'graphics\drill-show.json'
    $values.COREVIDEO_GRAPHICS_ASSET_ROOT = Join-Path $Out 'graphics\assets'
  } else {
    $values.COREVIDEO_GRAPHICS_DOCUMENT_PATH = $IsolatedProfile.GraphicsDocument
    $values.COREVIDEO_GRAPHICS_ASSET_ROOT = $IsolatedProfile.GraphicsAssetRoot
  }
  return $values
}

function Invoke-DrillWithEnvironment {
  # Clears every name, sets $Values, runs $Action and returns its output; then
  # restores every name exactly (an unset one stays unset), also on a throw.
  param([Parameter(Mandatory)][string[]]$Names, [Parameter(Mandatory)]$Values, [Parameter(Mandatory)][scriptblock]$Action)
  $saved = @{}
  foreach ($name in $Names) { $saved[$name] = [Environment]::GetEnvironmentVariable($name, 'Process') }
  try {
    foreach ($name in $Names) { [Environment]::SetEnvironmentVariable($name, $null, 'Process') }
    foreach ($key in @($Values.Keys)) {
      if ($Names -notcontains $key) { throw "Internal error: launch variable $key is not in the restore list" }
      [Environment]::SetEnvironmentVariable($key, [string]$Values[$key], 'Process')
    }
    & $Action
  } finally {
    foreach ($name in $Names) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
  }
}

function Read-DrillTitleTemplate {
  # The installed news-signal lower third (packs\ beside the core), read as plain
  # text: its version pins the drill's Title row, and its bounds and default
  # placement give the graphic's box on Program.
  param([Parameter(Mandatory)][string]$Path)
  if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { throw "The installed app has no $($script:DrillFtbTitleTemplateId) template at $Path (the news-signal pack rides beside the core in packs\)." }
  $t = [IO.File]::ReadAllText($Path) | ConvertFrom-Json
  $p = $t.defaultPlacement
  if ($t.templateId -ne $script:DrillFtbTitleTemplateId -or [int]$t.templateVersion -lt 1 -or [double]$t.bounds.width -le 0 -or [double]$t.bounds.height -le 0 -or
      $null -eq $p -or -not $p.anchor -or $null -eq $p.x -or $null -eq $p.y -or [double]$p.scale -le 0) {
    throw "$Path is not a usable $($script:DrillFtbTitleTemplateId) template (templateId, templateVersion, bounds, defaultPlacement)."
  }
  [pscustomobject]@{ Path = $Path; TemplateId = [string]$t.templateId; TemplateVersion = [int]$t.templateVersion
    BoundsWidth = [double]$t.bounds.width; BoundsHeight = [double]$t.bounds.height
    Anchor = [string]$p.anchor; X = [double]$p.x; Y = [double]$p.y; Scale = [double]$p.scale }
}

function Get-DrillGraphicBox {
  # The pixel box of a template at its default placement on a Width x Height
  # Program, by the core's own rule (GraphicsInstances::revisionRect, reference
  # pixels at 1920x1080): h = boundsH / 1080, w = boundsW * H / (1080 * W), both
  # times scale; x = ax * (1 - w) + px / 1920, y = ay * (1 - h) + py / 1080 with
  # ax, ay = 0 / 0.5 / 1 from the anchor. Rounded outward and clipped to the frame.
  param([Parameter(Mandatory)]$Template, [Parameter(Mandatory)][int]$Width, [Parameter(Mandatory)][int]$Height)
  if ($Width -le 0 -or $Height -le 0) { throw "Program size ${Width}x${Height} is not usable" }
  $h = $Template.BoundsHeight / 1080.0 * $Template.Scale
  $w = $Template.BoundsWidth * $Height / (1080.0 * $Width) * $Template.Scale
  $ax = if ($Template.Anchor -match 'right') { 1.0 } elseif ($Template.Anchor -match 'left') { 0.0 } else { 0.5 }
  $ay = if ($Template.Anchor -match 'upper') { 0.0 } elseif ($Template.Anchor -match 'lower') { 1.0 } else { 0.5 }
  $x = $ax * (1 - $w) + $Template.X / 1920.0
  $y = $ay * (1 - $h) + $Template.Y / 1080.0
  $x0 = [Math]::Max(0, [int][Math]::Floor([Math]::Round($x * $Width, 6)))
  $y0 = [Math]::Max(0, [int][Math]::Floor([Math]::Round($y * $Height, 6)))
  $x1 = [Math]::Min($Width, [int][Math]::Ceiling([Math]::Round(($x + $w) * $Width, 6)))
  $y1 = [Math]::Min($Height, [int][Math]::Ceiling([Math]::Round(($y + $h) * $Height, 6)))
  if ($x1 -le $x0 -or $y1 -le $y0) { throw 'The graphic box lies off the Program frame' }
  return [ordered]@{ x = $x0; y = $y0; width = $x1 - $x0; height = $y1 - $y0 }
}

function New-DrillGraphicsShow {
  # <Out>\graphics\drill-show.json (schema 3): a Title row on the news-signal
  # lower third reading "Outputs drill", and a Tile names row with no scene tie
  # (shown and hidden only by the drill). The migration flags are set so the
  # app leaves the two rows as written.
  param([Parameter(Mandatory)][int]$TitleTemplateVersion)
  $style = [ordered]@{ version = 1; preset = 'compact-solid'; anchor = 'lower-left'; fontFamily = 'Segoe UI'; nameSize = 42; titleSize = 28
    nameColor = '#F4F7FA'; titleColor = '#44C1A1'; backgroundColor = '#0C1118'; accentColor = '#44C1A1'; backgroundOpacity = 0.9
    padding = 20; width = 0.6; cornerRadius = 8; safeOffsetX = 0.05; safeOffsetY = 0.06; showLogo = $true; logoScale = 1; isValid = $true }
  $row = {
    param($Id, $Kind, $Name, $TemplateId, $Version, $Fields)
    [ordered]@{ id = $Id; kind = $Kind; name = $Name; hotkey = ''; playOutAfterMs = 0; templateId = $TemplateId; templateVersion = $Version
      fields = $Fields; style = $style; imagePath = $null; image = $null; followSources = $false; dataBinding = $null
      sourceMappings = [ordered]@{}; showClock = $false; motion = $null; variants = @(); placement = $null; clock = $null }
  }
  $title = & $row $script:DrillFtbTitleRowId 'title' 'Outputs drill title' $script:DrillFtbTitleTemplateId $TitleTemplateVersion ([ordered]@{ name = $script:DrillFtbTitleText })
  $tiles = & $row $script:DrillFtbTileNamesRowId 'tileNames' 'Tile names' 'minimal-line-tile-name' 2 ([ordered]@{})
  return [ordered]@{ schemaVersion = 3; showId = 'outputs-drill'; authority = 'legacy'; cues = @(); templates = @(); studioLowerThird = $null
    stylePresets = [ordered]@{}; templateStyles = [ordered]@{}; brand = $null; sourceOverrides = $null; automationRules = @()
    playlist = @($title, $tiles); shotLayouts = @(); designs = @(); dataSources = @(); feeds = @(); sourceColumns = @()
    tileNamesMigrated = $true; nameEachTileMigrated = $true; tileNamesRepaired = $true; tileNamesPlacementNormalized = $true
    soloNamesMigrated = $true; soloNamesMigrated2 = $true }
}

function Write-DrillJsonFile {
  # UTF-8 without a BOM (System.Text.Json readers), from values the drill built.
  param([Parameter(Mandatory)][string]$Path, [Parameter(Mandatory)]$Value, [int]$Depth = 12)
  $null = New-Item -ItemType Directory -Path (Split-Path -Parent $Path) -Force
  # -InputObject: piping would unroll a one-element list into a bare object.
  [IO.File]::WriteAllText($Path, (ConvertTo-Json -InputObject $Value -Depth $Depth), [Text.UTF8Encoding]::new($false))
}

function Get-DrillNdiFileStem {
  # ndi-receive.py file_stem: characters Windows forbids in file names (and
  # control characters) become '_'; dots and spaces are kept.
  param([Parameter(Mandatory)][string]$Source)
  $forbidden = '<>:"/\|?*'
  return -join ($Source.ToCharArray() | ForEach-Object { if ($forbidden.IndexOf($_) -ge 0 -or [int]$_ -lt 32) { '_' } else { $_ } })
}

function Get-DrillNdiProgramName {
  # The program part of the name a sender advertises, from its snapshot
  # runtimeDetail (`program="<name>"`); $null when the sender is absent.
  param($Snapshot, [Parameter(Mandatory)][string]$Destination)
  $senders = @($Snapshot.outputSenderSession.senders | Where-Object { [string]$_.destination -eq $Destination })
  if ($senders.Count -ne 1) { return $null }
  if ([string]$senders[0].runtimeDetail -match 'program="([^"]*)"') { return $Matches[1] }
  return $null
}

function Select-DrillNdiSourceName {
  # libNDI advertises "<MACHINE> (<program name>)", the machine part being the
  # host name in capitals. Exact match first; otherwise the one source whose
  # machine part starts with this host's name (COMPUTERNAME is the 15-character
  # NetBIOS form). Anything else is refused with what was found.
  param([string[]]$Found = @(), [Parameter(Mandatory)][string]$ProgramName, [Parameter(Mandatory)][string]$Machine)
  $names = @($Found | Where-Object { $_ })
  $exact = $Machine.ToUpperInvariant() + ' (' + $ProgramName + ')'
  if ($names -ccontains $exact) { return $exact }
  $suffix = ' (' + $ProgramName + ')'
  $near = @($names | Where-Object { $_.EndsWith($suffix, [StringComparison]::Ordinal) -and
    $_.Substring(0, $_.Length - $suffix.Length).StartsWith($Machine, [StringComparison]::OrdinalIgnoreCase) })
  if ($near.Count -eq 1) { return [string]$near[0] }
  throw ("NDI source '$exact' not found on this PC (found: " + $(if ($names.Count) { $names -join ', ' } else { 'none' }) + ')')
}

function Get-DrillNdiProblems {
  # Readiness and ndiHealthyThroughout for a -GraphicsFtb run: the NDI Program
  # sender carries the full Program picture and the key sender carries the
  # graphics key, each live with frames sent. Returns the reasons; empty = ok.
  param($Snapshot)
  $problems = @()
  foreach ($destination in $script:DrillNdiDestinations) {
    $label = if ($destination -eq 'ndi') { 'NDI Program' } else { 'NDI key' }
    $senders = @($Snapshot.outputSenderSession.senders | Where-Object { [string]$_.destination -eq $destination })
    if ($senders.Count -ne 1) { $problems += "$label sender missing"; continue }
    $s = $senders[0]
    if ([string]$s.status -ne 'live') { $problems += "$label sender is '$($s.status)'" }
    if ([double]$s.framesSent -le 0) { $problems += "$label sender has sent no frames" }
    $want = if ($destination -eq 'ndi') { 'video=program-' } else { 'video=graphics-key-bgra' }
    if ([string]$s.runtimeDetail -notmatch [regex]::Escape($want)) { $problems += "$label is not sending its picture ($want expected in runtimeDetail)" }
  }
  return $problems   # callers wrap in @()
}

function Get-DrillFtbInstance {
  # A playlist row's native instance in the snapshot (GraphicsPlayoutService.InstanceIdFor: "playlist-" + row id).
  param($Snapshot, [Parameter(Mandatory)][string]$RowId)
  return @($Snapshot.graphics.instances | Where-Object { [string]$_.instanceId -eq ('playlist-' + $RowId) }) | Select-Object -First 1
}

function Test-DrillFtbInstanceOnProgram {
  # On Program from the first composed frame until the exit has finished:
  # `exiting` (and `suspended`) deliberately count, so Hide's goneFrame is the
  # end of the exit, not its start.
  param($Instance)
  return ($null -ne $Instance -and [double]$Instance.programRevision -gt 0 -and [string]$Instance.visibility -ne 'hidden')
}

function Get-DrillNdiCaptureSeconds {
  # How long each NDI capture runs from its start: the setup after it, the
  # 45 s settle, the whole measured interval (which holds the timeline: Seconds
  # is at least DrillFtbMinimumSeconds, past Hide) and the tail. It scales with
  # -Seconds, so NDI Program is judged over the same run as the other outputs.
  param([Parameter(Mandatory)][int]$Seconds)
  return 45 + [Math]::Max($Seconds, $script:DrillFtbTimeline.hide) + $script:DrillFtbCaptureTailSeconds + $script:DrillFtbSetupAllowanceSeconds
}

function Get-DrillCollectionDeadlineUtc {
  # When the collection loop gives up waiting: 60 s after the latest planned end
  # of any receiver ({StartedUtc, Seconds}), and never earlier than the original
  # 45 + Seconds + 55 + 60 s from the collection start.
  param([object[]]$Receivers = @(), [Parameter(Mandatory)][DateTime]$CollectionStartUtc, [Parameter(Mandatory)][int]$Seconds)
  $latest = $CollectionStartUtc.AddSeconds(45 + $Seconds + 55)
  foreach ($r in @($Receivers | Where-Object { $_ })) {
    $end = ([DateTime]$r.StartedUtc).AddSeconds([double]$r.Seconds)
    if ($end -gt $latest) { $latest = $end }
  }
  return $latest.AddSeconds(60)
}

function Get-DrillFtbTimelineEndUtc {
  # The latest the graphics timeline can end: the settle, Hide, its transition
  # (at most DrillFtbMaxExitSeconds plus the margin when sized from the published
  # exit) and the step's own polling.
  param([Parameter(Mandatory)][DateTime]$CollectionStartUtc)
  return $CollectionStartUtc.AddSeconds(45 + $script:DrillFtbTimeline.hide + $script:DrillFtbMaxExitSeconds + $script:DrillFtbExitMarginSeconds + $script:DrillFtbStepSeconds)
}

function Get-DrillReceiverCoverageProblems {
  # Each receiver ({Name, StartedUtc, Seconds}; StartedUtc is a lower bound of
  # its own start, so StartedUtc + Seconds is a lower bound of its end) must
  # run at least DrillReceiverMarginSeconds past RequiredEndUtc. Returns the
  # reasons; empty = covered.
  param([object[]]$Receivers = @(), [Parameter(Mandatory)][DateTime]$RequiredEndUtc, [Parameter(Mandatory)][string]$Covering)
  $problems = @()
  foreach ($r in @($Receivers | Where-Object { $_ })) {
    $end = ([DateTime]$r.StartedUtc).AddSeconds([double]$r.Seconds)
    $short = ($RequiredEndUtc.AddSeconds($script:DrillReceiverMarginSeconds) - $end).TotalSeconds
    if ($short -gt 0) {
      $problems += ('{0} ends at {1:HH:mm:ss.f}Z ({2} s from its start), {3:F1} s short of {4} s past {5} ({6:HH:mm:ss.f}Z)' -f
        $r.Name, $end, $r.Seconds, $short, $script:DrillReceiverMarginSeconds, $Covering, $RequiredEndUtc)
    }
  }
  return $problems   # callers wrap in @()
}

function New-DrillFtbIntervals {
  # graphics/intervals.json for graphics-ftb-verdict.py (schema
  # graphics-ftb-intervals-v1) from what the drill observed around each action.
  # Timeline second = compositor frame number / fps: the clock of
  # programFrame.timestampMs and of the QA counter every Program output carries,
  # so the judge places each output on it from its own pixels (offsets).
  #
  # Each action holds utc (wall time) and frameBefore (programFrame.frameNumber
  # read just before it was sent); then:
  #   show    firstDrawFrame: the title's firstDrawSubmittedFrame (exact);
  #   ftbOn   seenFrame/seenOpacity: the first snapshot with the fade under way,
  #           oneFrame: the first snapshot reading programBlackoutOpacity 1;
  #   ftbOff  seenFrame/seenOpacity: the first snapshot with the fade back under way;
  #   hide    lastOnAirFrame: the last snapshot with the title on air and not
  #           exiting (#1689; the exit starts after it, so the Hide edge sits there
  #           when it is later than frameBefore); goneFrame: the first snapshot
  #           with no drill graphic on Program.
  # A snapshot frame may trail the rendered frame by up to DrillFtbFrameMargin.
  # Windows (half-open, frame edges at half frames):
  #   graphicOn [Show, FTB on) and [FTB off, Hide), with the title's box;
  #   ftbSteady from 300 ms after the frame where opacity read 1 (plus the
  #     margin) to the last frame rendered before FTB off was sent;
  #   one 0.5 s transition from each edge (the verdict's cap).
  # When a fade or exit cannot be proven to fit its 0.5 s transition, or an
  # observation is missing, the reason goes to planProblems: the judge then
  # holds the key NOT JUDGED (never PASS); a missing window leaves the verdict
  # nothing to judge, which is NOT JUDGED too.
  param([Parameter(Mandatory)]$Actions, [Parameter(Mandatory)][int]$Fps, [Parameter(Mandatory)]$Bounds, [string[]]$Outputs = @())
  $k = $script:DrillFtbFrameMargin
  $ramp = [int][Math]::Ceiling($script:DrillFtbRampMs * $Fps / 1000.0)
  $cap = $script:DrillFtbTransitionSeconds
  $problems = [System.Collections.Generic.List[string]]::new()
  $edges = [System.Collections.Generic.List[object]]::new()
  $transitions = [System.Collections.Generic.List[object]]::new()
  $graphicOn = [System.Collections.Generic.List[object]]::new()
  $ftbSteady = [System.Collections.Generic.List[object]]::new()
  $sec = { param([double]$Frame) [Math]::Round($Frame / $Fps, 6) }
  $edge = { param([double]$At, [string]$Kind, [double]$Length = $cap, $ExitMs = $null)
    $edges.Add([ordered]@{ at = $At; kind = $Kind })
    $window = [ordered]@{ start = $At; end = [Math]::Round($At + $Length, 6) }
    if ($null -ne $ExitMs) { $window.publishedExitMs = [double]$ExitMs }
    $transitions.Add($window) }
  $has = { param($Action, [string]$Name) $null -ne $Action -and $null -ne $Action[$Name] }

  $showEdge = $null
  $show = $Actions['show']
  if (-not (& $has $show 'frameBefore')) { $problems.Add('Show: not performed') }
  elseif (-not (& $has $show 'firstDrawFrame') -or [long]$show.firstDrawFrame -le 0) { $problems.Add('Show: the title never reported its first composed frame (firstDrawSubmittedFrame)') }
  elseif ([long]$show.firstDrawFrame -le [long]$show.frameBefore) { $problems.Add("Show: first composed frame $($show.firstDrawFrame) is not after frame $($show.frameBefore) read before the Show; the frame numbers disagree") }
  else { $showEdge = & $sec ([long]$show.firstDrawFrame - 0.5); & $edge $showEdge 'show' }

  $onEdge = $null; $steadyStart = $null
  $on = $Actions['ftbOn']
  if (-not (& $has $on 'frameBefore')) { $problems.Add('FTB on: not performed') }
  else {
    $startLo = [long]$on.frameBefore + 1
    $blackHi = if (& $has $on 'oneFrame') { [long]$on.oneFrame + $k } else { $null }
    if ((& $has $on 'seenFrame') -and (& $has $on 'seenOpacity')) {
      $o = [double]$on.seenOpacity
      if ($o -gt 0 -and $o -lt 1) {
        $startLo = [Math]::Max($startLo, [long]$on.seenFrame - [long][Math]::Ceiling($o * $ramp) - 1)
        $estimate = [long]$on.seenFrame + $k + [long][Math]::Ceiling((1 - $o) * $ramp) + 1
        $blackHi = if ($null -eq $blackHi) { $estimate } else { [Math]::Min($blackHi, $estimate) }
      }
    }
    if (& $has $on 'changeFrame') {
      # #1703 review: anchored on the core: the fade starts on the first frame rendered after the
      # change and is black by that frame plus the ramp. No snapshot bound, no slack.
      if ([long]$on.changeFrame -le [long]$on.frameBefore) {
        $problems.Add("FTB on: change frame $($on.changeFrame) is not after frame $($on.frameBefore) read before the request; the frame numbers disagree")
      }
      $startLo = [long]$on.changeFrame
      $blackHi = [long]$on.changeFrame + $ramp + 1
    }
    $onEdge = & $sec ($startLo - 0.5); & $edge $onEdge 'ftbOn'
    if (& $has $on 'changeFrame') { $steadyStart = [Math]::Round((& $sec ($blackHi + 0.5)) + 0.3, 6) }
    elseif (-not (& $has $on 'oneFrame')) { $problems.Add('FTB on: programBlackoutOpacity never read 1, so no FTB-steady window starts') }
    else { $steadyStart = [Math]::Round((& $sec ([long]$on.oneFrame + $k + 0.5)) + 0.3, 6) }
    if ($null -ne $blackHi -and ($blackHi - 1) / $Fps -ge $onEdge + $cap) {
      $problems.Add("FTB on: the fade may outlast the $cap s key transition (it starts at frame >= $startLo and is black by frame <= $blackHi)")
    }
  }

  $offEdge = $null
  $off = $Actions['ftbOff']
  if (-not (& $has $off 'frameBefore')) { $problems.Add('FTB off: not performed') }
  else {
    $offEdge = & $sec ([long]$off.frameBefore + 0.5)
    # #1703 review: the core's change frame is where the fade back starts.
    if (& $has $off 'changeFrame') {
      if ([long]$off.changeFrame -le [long]$off.frameBefore) {
        $problems.Add("FTB off: change frame $($off.changeFrame) is not after frame $($off.frameBefore) read before the request; the frame numbers disagree")
      } else { $offEdge = & $sec ([long]$off.changeFrame - 0.5) }
    }
    & $edge $offEdge 'ftbOff'
    if ($null -ne $steadyStart) {
      if ($offEdge -gt $steadyStart) { $ftbSteady.Add([ordered]@{ start = $steadyStart; end = $offEdge }) }
      else { $problems.Add("FTB off was sent before the FTB-steady window could start ($steadyStart s)") }
    }
    $onsetHi = $null
    if (& $has $off 'changeFrame') { $onsetHi = [long]$off.changeFrame + 1 }
    elseif ((& $has $off 'seenFrame') -and (& $has $off 'seenOpacity')) {
      $o = [double]$off.seenOpacity
      $onsetHi = [long]$off.seenFrame + $k
      if ($o -gt 0 -and $o -lt 1) { $onsetHi = [Math]::Min($onsetHi, [long]$off.seenFrame + $k - [long][Math]::Floor((1 - $o) * $ramp) + 1) }
      elseif ($o -le 0) { $onsetHi = [Math]::Min($onsetHi, [long]$off.seenFrame + $k - $ramp + 1) }
    }
    if ($null -eq $onsetHi) { $problems.Add('FTB off: the fade back never showed in a snapshot') }
    elseif (($onsetHi - 1) / $Fps -ge $offEdge + $cap) { $problems.Add("FTB off: the picture may stay black past the $cap s key transition (fade back starts by frame <= $onsetHi)") }
  }

  $hideEdge = $null
  $hide = $Actions['hide']
  if (-not (& $has $hide 'frameBefore')) { $problems.Add('Hide: not performed') }
  else {
    $hideFrom = [long]$hide.frameBefore
    if ((& $has $hide 'lastOnAirFrame') -and [long]$hide.lastOnAirFrame -gt $hideFrom) { $hideFrom = [long]$hide.lastOnAirFrame }
    $hideEdge = & $sec ($hideFrom + 0.5)
    # #1703 review: the core says which Program frame the exit was first drawn on
    # (programExitStartFrame), so the Hide edge sits exactly there: the request's own
    # round trip is not part of the window, and no slack is added for it.
    if (& $has $hide 'exitStartFrame') {
      if ([long]$hide.exitStartFrame -le [long]$hide.frameBefore) {
        $problems.Add("Hide: exit start frame $($hide.exitStartFrame) is not after frame $($hide.frameBefore) read before the Hide; the frame numbers disagree")
      } else {
        $hideEdge = & $sec ([long]$hide.exitStartFrame - 0.5)
      }
    }
    # Option 1 (#1689 follow-up): the Hide transition is the title's own published exit
    # (programExitMs) plus the snapshot margin, so a layered exit (about 0.75 s) is judged
    # as long as the core says it is; with none published it stays the fixed cap.
    $hideCap = $cap; $exitMs = $null
    if ((& $has $hide 'exitMs') -and [double]$hide.exitMs -gt 0) {
      if ([double]$hide.exitMs -gt 1000 * $script:DrillFtbMaxExitSeconds) {
        # Review of #1703: never clamp it (the window would end before the exit does) and never pass it
        # on (the verdict would refuse the whole document): it holds the Hide, and so the key row, alone.
        $problems.Add("Hide: published exit $([double]$hide.exitMs) ms exceeds the $($script:DrillFtbMaxExitSeconds) s drill cap")
      } else {
        $exitMs = [double]$hide.exitMs
        $hideCap = [Math]::Max($cap, [Math]::Round($exitMs / 1000 + $script:DrillFtbExitMarginSeconds, 6))
      }
    }
    & $edge $hideEdge 'hide' $hideCap $exitMs
    if (-not (& $has $hide 'goneFrame')) { $problems.Add('Hide: the drill graphics never read hidden in a snapshot') }
    elseif (([long]$hide.goneFrame + $k - 1) / $Fps -ge $hideEdge + $hideCap) {
      $what = if ($null -ne $exitMs) { "its published $exitMs ms exit plus $($script:DrillFtbExitMarginSeconds) s ($hideCap s)" } else { "the $cap s key transition" }
      $problems.Add("Hide: the exit may outlast $what (gone by frame <= $([long]$hide.goneFrame + $k))")
    }
  }

  foreach ($window in @(@($showEdge, $onEdge, 'Show', 'FTB on'), @($offEdge, $hideEdge, 'FTB off', 'Hide'))) {
    if ($null -eq $window[0] -or $null -eq $window[1]) { continue }
    if ($window[1] -gt $window[0]) { $graphicOn.Add([ordered]@{ start = $window[0]; end = $window[1]; bounds = $Bounds }) }
    else { $problems.Add("$($window[3]) came before $($window[2]): no graphic-on window between them") }
  }
  $ordered = [ordered]@{}
  foreach ($name in 'show', 'ftbOn', 'ftbOff', 'hide') { if ($null -ne $Actions[$name]) { $ordered[$name] = $Actions[$name] } }
  return [ordered]@{
    schema = 'graphics-ftb-intervals-v1'
    timeline = 'seconds = compositor frame number / fps (programFrame.timestampMs and the Program QA counter)'
    fps = $Fps; frameMargin = $k; rampMs = $script:DrillFtbRampMs
    ftbSteady = $ftbSteady.ToArray(); graphicOn = $graphicOn.ToArray()
    edges = $edges.ToArray(); transitions = $transitions.ToArray()
    offsets = [ordered]@{}   # filled offline by outputs-drill-judge.py from each output's QA counter
    outputs = @($Outputs | ForEach-Object { [ordered]@{ name = $_; fps = "$Fps/1" } })
    bounds = $Bounds; actions = $ordered; planProblems = $problems.ToArray()
  }
}

# The receiver's --picture-points limit (tools/shared-camera-receiver.cpp): at most
# 256 points, each inside its 1920x1080 frame.
$script:DrillVcamMaxPoints = 256
$script:DrillVcamBoxGrid = @(24, 4)     # columns x rows inside the graphic box: 96 points
$script:DrillVcamFrameGrid = @(16, 10)  # the rest of the budget across the frame: 160 points

function New-DrillVcamSamplePoints {
  # -GraphicsFtb, vcam SAMPLED (coordinator ruling, Task 6.5 fix round 0): the
  # points corevideo-shared-camera-receiver samples on every vcam frame. A
  # 24 x 4 grid inside the graphic's box (the box the key is judged in), then a
  # 16 x 10 grid across the frame outside the 32 px counter rows; 256 in all,
  # the receiver's limit. Returns Points ([x, y] pairs, box grid first) and InBox.
  param([Parameter(Mandatory)]$Box, [int]$Width = 1920, [int]$Height = 1080)
  $seen = @{}
  $points = [System.Collections.Generic.List[object]]::new()
  $add = { param([int]$X, [int]$Y)
    $X = [Math]::Min($Width - 1, [Math]::Max(0, $X)); $Y = [Math]::Min($Height - 33, [Math]::Max(32, $Y))
    if (-not $seen.ContainsKey("$X,$Y") -and $points.Count -lt $script:DrillVcamMaxPoints) { $seen["$X,$Y"] = $true; $points.Add(@($X, $Y)) } }
  $columns, $rows = $script:DrillVcamBoxGrid
  for ($r = 0; $r -lt $rows; $r++) { for ($c = 0; $c -lt $columns; $c++) {
    & $add ($Box.x + [Math]::Floor(($c + 0.5) * $Box.width / $columns)) ($Box.y + [Math]::Floor(($r + 0.5) * $Box.height / $rows)) } }
  $columns, $rows = $script:DrillVcamFrameGrid
  for ($r = 0; $r -lt $rows; $r++) { for ($c = 0; $c -lt $columns; $c++) {
    & $add ([Math]::Floor(($c + 0.5) * $Width / $columns)) (32 + [Math]::Floor(($r + 0.5) * ($Height - 64) / $rows)) } }
  $inBox = @($points | Where-Object { $_[0] -ge $Box.x -and $_[0] -lt $Box.x + $Box.width -and $_[1] -ge $Box.y -and $_[1] -lt $Box.y + $Box.height }).Count
  return [pscustomobject]@{ Points = $points.ToArray(); InBox = $inBox }
}

function Write-DrillVcamSamplePoints {
  # The receiver reads whitespace-separated "x y" integers with an ifstream:
  # plain ASCII, no BOM (a BOM would end the read at the first token).
  param([Parameter(Mandatory)][string]$Path, [Parameter(Mandatory)][object[]]$Points)
  $null = New-Item -ItemType Directory -Path (Split-Path -Parent $Path) -Force
  [IO.File]::WriteAllText($Path, (($Points | ForEach-Object { "$($_[0]) $($_[1])" }) -join "`n") + "`n", [Text.Encoding]::ASCII)
}
