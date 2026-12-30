# Pester-free tests for scripts/qa/outputs-drill.ps1 (#443), pure parts only.
# Never launches the app and never touches the real preferences files: the
# patch runs on temp copies with fake secrets, and the isolated-profile checks
# run in temp folders (final review I6: the drill itself no longer reads,
# patches, backs up or restores the owner's files). Also runs:
#  - the app's OWN serializer (outputs-drill-prefs-probe, loaded from the
#    installed app by reflection) over the patched fixture, when dotnet and an
#    installed app are present (skipped with a note otherwise);
#  - the Python verdict tests (test_outputs_drill.py).
# Exits non-zero on any failure.
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File scripts\qa\outputs-drill.test.ps1
param([switch]$SkipPython, [switch]$SkipAppSerializer, [string]$InstallRoot)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'outputs-drill-lib.ps1')

$script:failures = 0; $script:cases = 0; $script:skipped = @()
function Check([string]$Name, [scriptblock]$Body) {
  $script:cases++
  try { & $Body; Write-Host "PASS  $Name" }
  catch { $script:failures++; Write-Host "FAIL  $Name :: $($_.Exception.Message)" -ForegroundColor Red }
}
function Assert($Condition, [string]$Message) { if (-not $Condition) { throw $Message } }

Check 'credential-safe production query failures' { & (Join-Path $PSScriptRoot 'outputs-drill-errors.test.ps1') }

# ---------------------------------------------------------------- parameters
Check 'defaults are valid' { $e = Test-DrillParameters -Seconds 1800 -Out 'D:\CoreVideo-QA\drills\x'; Assert ($e.Count -eq 0) ($e -join ';') }
Check 'seconds below 60 and above 7200 are refused' {
  Assert ((Test-DrillParameters -Seconds 59 -Out 'D:\x').Count -eq 1) '59'
  Assert ((Test-DrillParameters -Seconds 7201 -Out 'D:\x').Count -eq 1) '7201'
  Assert ((Test-DrillParameters -Seconds 60 -Out 'D:\x').Count -eq 0) '60'
}
Check 'evidence folder must be absolute on D:' {
  Assert ((Test-DrillParameters -Seconds 60 -Out 'C:\temp\drill').Count -eq 1) 'C: accepted'
  Assert ((Test-DrillParameters -Seconds 60 -Out 'drills\x').Count -eq 1) 'relative accepted'
  Assert ((Test-DrillParameters -Seconds 60 -Out 'd:\lower').Count -eq 0) 'lower-case d: refused'
}
Check 'remote ids: numeric, unique, at most eight, and need a meeting url' {
  Assert ((Test-DrillParameters -Seconds 60 -Out 'D:\x' -RemoteIds @('1', '2') -MeetingUrl 'https://example.invalid/j/1?pwd=x').Count -eq 0) 'valid refused'
  Assert ((Test-DrillParameters -Seconds 60 -Out 'D:\x' -RemoteIds @('1')).Count -eq 1) 'missing url accepted'
  Assert ((Test-DrillParameters -Seconds 60 -Out 'D:\x' -RemoteIds @('1', 'abc') -MeetingUrl 'u').Count -eq 1) 'non-numeric accepted'
  Assert ((Test-DrillParameters -Seconds 60 -Out 'D:\x' -RemoteIds @('1', '1') -MeetingUrl 'u').Count -eq 1) 'duplicate accepted'
  Assert ((Test-DrillParameters -Seconds 60 -Out 'D:\x' -RemoteIds (1..9 | ForEach-Object { "$_" }) -MeetingUrl 'u').Count -eq 1) 'nine accepted'
}
Check 'webcam id shape' {
  Assert ((Test-DrillParameters -Seconds 60 -Out 'D:\x' -WebcamSourceId 'capture:f4978a7f6d614c0d').Count -eq 0) 'valid refused'
  Assert ((Test-DrillParameters -Seconds 60 -Out 'D:\x' -WebcamSourceId 'capture:screen:0').Count -eq 1) 'screen accepted as webcam'
}
Check 'id list normalization accepts -File style "1,2 3"' {
  $ids = ConvertTo-DrillIdList @('16778240,16783360', '16784384')
  Assert (($ids -join '|') -eq '16778240|16783360|16784384') ($ids -join '|')
  Assert ((ConvertTo-DrillIdList @()).Count -eq 0) 'empty'
}

# ---------------------------------------------------------------- workload plan
Check 'local-only plan: webcam + screen in Program, webcam ISO only' {
  $p = Get-DrillWorkloadPlan -WebcamSourceId 'capture:f4978a7f6d614c0d'
  Assert $p.LocalOnly 'not local'
  Assert (($p.IsoSourceIds -join '|') -eq 'capture:f4978a7f6d614c0d') ($p.IsoSourceIds -join '|')
  Assert (($p.ProgramSourceIds -join '|') -eq 'capture:f4978a7f6d614c0d|capture:screen:0') ($p.ProgramSourceIds -join '|')
  Assert ($p.Routes -eq '{"speaker-slides-1":10,"speaker-slides-2":6}') $p.Routes
  Assert ($p.Workload -match 'local sources only') $p.Workload
}
Check 'remote plan: harness slots 1-5,7-9 and zoom ISOs' {
  $p = Get-DrillWorkloadPlan -RemoteIds @('11', '22', '33') -WebcamSourceId 'capture:f4978a7f6d614c0d'
  Assert (-not $p.LocalOnly) 'local'
  Assert ((($p.Assignments | ForEach-Object { "$($_.slot)=$($_.source)" }) -join ',') -eq '1=zoom:11,2=zoom:22,3=zoom:33,6=capture:screen:0,10=capture:f4978a7f6d614c0d') 'slots'
  Assert (($p.IsoSourceIds -join '|') -eq 'zoom:11|zoom:22|zoom:33') 'iso'
}
# ---------------------------------------------------------------- preferences
# A v14-shaped profile: every top-level key of the app's current file, with the
# app model's JSON kinds (StreamSrtPort/LatencyMs/KeyLength are strings) and
# fake values. StreamRtmpStreamKey mimics the DPAPI at-rest form.
$v14 = @'
{
  "ProgramBufferFrames": 2, "Version": 14, "OhgShowEnabled": false, "FfmpegBinDirectory": "C:\\ffmpeg\\bin",
  "StreamRtmpEnabled": true, "StreamNdiEnabled": false, "StreamSrtEnabled": false, "StreamHlsEnabled": false,
  "StreamHlsPlaylistUrl": "", "StreamRtmpProtocol": "rtmp", "StreamRtmpServerUrl": "rtmp://a.example.invalid/live2",
  "StreamRtmpStreamKey": "dpapi:ZmFrZS1rZXktXHUwMGU5LWRvLW5vdC1sZWFr", "StreamNdiProgramName": "CoreVideo Pro Program",
  "StreamNdiGroupName": "public", "StreamSrtMode": "listener", "StreamSrtHost": "0.0.0.0", "StreamSrtPort": "50413",
  "StreamSrtLatencyMs": "600", "StreamSrtStreamId": "", "StreamSrtKeyLength": "0", "StreamSrtPassphrase": "",
  "CanvasResolution": "1920x1080", "CanvasFps": "60", "LocalAudioSourceEnabled": false,
  "SelectedLocalAudioCaptureDeviceId": "3580c06a493f401f", "AudioMonitoringEnabled": false,
  "SelectedAudioMonitorDeviceId": "default-render-output", "AudioMonitorVolume": 0.75,
  "StreamRenderResolution": "1920x1080", "StreamRenderFps": "60", "StreamVideoCodec": "h265",
  "StreamTargetBitrateMbps": 10, "StreamAudioBitrateKbps": 128, "StreamEncoderMode": "nvenc",
  "StreamPlatformProfileId": "custom", "StreamKeyframeIntervalSeconds": 2, "StreamRateControl": "cbr",
  "StreamH264Profile": "high", "StreamBFrames": 2, "StreamAllowEnhancedRtmp": true,
  "RecordingRenderResolution": "1920x1080", "RecordingRenderFps": "60", "RecordingVideoCodec": "h264",
  "RecordingTargetBitrateMbps": 8.2, "RecordingAudioBitrateKbps": 192, "RecordingTargetFolder": "C:\\Users\\someone\\Videos",
  "RecordingWriteQueueDepth": 6, "RecordingFilenamePrefix": "show", "RecordingFormat": "mp4", "RecordingQuality": "high",
  "LowerThirdPosition": "lower-left", "LowerThirdBuildInMs": 700, "LowerThirdBuildOutMs": 550,
  "LowerThirdAppearance": null, "LowerThirdPresets": {}, "BrandDefaultOverlayBehavior": "all-off",
  "VirtualCameraEnabled": false, "VirtualCameraMirror": false, "VirtualCameraFramerEnabled": true, "VirtualCameraName": null,
  "MultiviewLayoutMode": "pgmPvwTop", "MultiviewTileCount": 10, "MultiviewShowLabels": true, "MultiviewShowTally": true,
  "MultiviewShowMeters": false, "MultiviewShowClock": true,
  "SceneBackgroundAssetIds": { "custom-74d5e390": "media-5f953bd23617" },
  "SourceDisplayNames": { "capture:screen:0": "Display \u2014 \u00fc", "capture:f4978a7f6d614c0d": "Presenter" },
  "SourceSecondaryLines": { "capture:f4978a7f6d614c0d": "Host" }, "SourceDropoutPolicies": {}, "VstInsertStates": {},
  "IsoRecordingEnabled": false, "IsoRecordingSourceIds": ["zoom:16778240"], "ZoomAudioMode": "perGuestIso",
  "ZoomCameraMaxResolution": "1080p", "ZoomCameraMaxFps": 60,
  "CustomScenes": [ { "Id": "custom-1", "Name": "One", "Slots": [ { "X": 0.5, "Y": 0, "Routes": [ 1 ] } ] } ],
  "SourceGrades": { "zoom-person:02464A58": null }, "ScopeRegions": { "capture:f4978a7f6d614c0d": null },
  "MasteringCurrent": { "Enabled": false, "TargetIndex": 0, "GlueAmount": 0.5000000074505806, "CeilingDbfs": -1.3, "GlueRatio": 2 },
  "MasteringCompareA": { "Enabled": false, "TargetIndex": 0 }, "MasteringCompareB": { "Enabled": true, "TargetIndex": 0 },
  "MasteringCompareSlot": "A", "MasteringUserPresets": []
}
'@
$temp = Join-Path ([IO.Path]::GetTempPath()) ('outputs-drill-test-' + [Guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path $temp
try {
  $prefsDir = Join-Path $temp 'CoreVideoPro'; $null = New-Item -ItemType Directory -Path $prefsDir
  $prefsPath = Join-Path $prefsDir 'production-output-preferences.json'
  $sidecar = $prefsPath + '.bak'
  $backupDir = Join-Path $temp 'outside-evidence\backup'
  [IO.File]::WriteAllText($prefsPath, $v14, [Text.UTF8Encoding]::new($false))
  [IO.File]::WriteAllText($sidecar, $v14.Replace('"show"', '"previous"'), [Text.UTF8Encoding]::new($false))
  $originalBytes = [IO.File]::ReadAllBytes($prefsPath); $sidecarBytes = [IO.File]::ReadAllBytes($sidecar)

  Check 'patch writes StreamSrtPort as a JSON string ("50999"), as the app model requires' {
    $script:patch = Set-DrillPreferences -Path $prefsPath -RecordingFolder 'D:\CoreVideo-QA\drills\t\recordings' -IsoSourceIds @('capture:f4978a7f6d614c0d') -SrtPort 50999 -Stream
    $raw = [IO.File]::ReadAllText($prefsPath)
    Assert ($raw -match '"StreamSrtPort":\s*"50999"') 'StreamSrtPort is not the string "50999"'
    Assert ($raw -notmatch '"StreamSrtPort":\s*50999') 'StreamSrtPort written as a number'
    Assert ($raw -match '"StreamSrtLatencyMs":\s*"600"' -and $raw -match '"StreamSrtKeyLength":\s*"0"') 'other SRT strings changed kind'
    Assert ($raw -match '"IsoRecordingSourceIds":\s*\[') 'ISO list must stay a JSON array'
  }
  Check 'patch: recording + ISO + loopback SRT, RTMP forced off, RTMP key/url and passphrase untouched' {
    $p = Get-Content $prefsPath -Raw -Encoding UTF8 | ConvertFrom-Json
    Assert ($p.RecordingTargetFolder -eq 'D:\CoreVideo-QA\drills\t\recordings') 'folder'
    Assert ($p.StreamRtmpEnabled -eq $false) 'RTMP still enabled'
    Assert ($p.VirtualCameraFramerEnabled -eq $false) 'OH Framer still decorates the judged camera'
    Assert ($p.StreamRtmpStreamKey -ceq 'dpapi:ZmFrZS1rZXktXHUwMGU5LWRvLW5vdC1sZWFr') 'RTMP key changed'
    Assert ($p.StreamRtmpServerUrl -eq 'rtmp://a.example.invalid/live2') 'RTMP url changed'
    Assert ($p.StreamSrtEnabled -and $p.StreamSrtMode -eq 'caller' -and $p.StreamSrtHost -eq '127.0.0.1' -and $p.StreamSrtPort -ceq '50999') 'SRT'
    Assert ($p.StreamSrtPassphrase -eq '') 'passphrase changed'
    Assert ($p.SourceDisplayNames.'capture:screen:0' -eq "Display $([char]0x2014) $([char]0xfc)") 'non-ASCII text mangled (encoding)'
  }
  Check 'every value in the patched v14 profile keeps its JSON kind' {
    $changes = @(Get-DrillJsonKindChanges ($v14 | ConvertFrom-Json) (Get-Content $prefsPath -Raw -Encoding UTF8 | ConvertFrom-Json))
    Assert ($changes.Count -eq 0) ($changes -join '; ')
  }
  Check 'the kind check catches the original bug (port as a number)' {
    $bad = $v14 | ConvertFrom-Json; $bad.StreamSrtPort = 50999
    $changes = @(Get-DrillJsonKindChanges ($v14 | ConvertFrom-Json) $bad)
    Assert ($changes.Count -eq 1 -and $changes[0] -match 'StreamSrtPort : string -> number') ($changes -join '; ')
  }
  Check 'applied-check passes on the patched file' {
    $problems = @(Test-DrillPreferencesApplied -Path $prefsPath -Expected $script:patch.Expected)
    Assert ($problems.Count -eq 0) ($problems -join '; ')
  }
  Check 'applied-check refuses when the app recovered from .bak (owner values back in place)' {
    $saved = [IO.File]::ReadAllBytes($prefsPath)
    [IO.File]::WriteAllBytes($prefsPath, $sidecarBytes)   # what the store's recovery re-save leaves behind
    $problems = @(Test-DrillPreferencesApplied -Path $prefsPath -Expected $script:patch.Expected)
    Assert (@($problems | Where-Object { $_ -match '^RecordingTargetFolder' }).Count -and @($problems | Where-Object { $_ -match '^StreamRtmpEnabled' }).Count -and @($problems | Where-Object { $_ -match '^StreamSrtPort' }).Count) ($problems -join '; ')
    # Same values but the port as a number: the kind mismatch alone is refused.
    [IO.File]::WriteAllBytes($prefsPath, $saved)
    $j = Get-Content $prefsPath -Raw -Encoding UTF8 | ConvertFrom-Json; $j.StreamSrtPort = 50999
    $j | ConvertTo-Json -Depth 100 | Set-Content $prefsPath -Encoding UTF8
    $problems = @(Test-DrillPreferencesApplied -Path $prefsPath -Expected $script:patch.Expected)
    Assert ($problems.Count -eq 1 -and $problems[0] -match 'StreamSrtPort is a number, expected string') ($problems -join '; ')
    [IO.File]::WriteAllBytes($prefsPath, $saved)
  }

  # The app's own serializer, from the installed build (optional).
  $root = $InstallRoot
  if (-not $root -and -not $SkipAppSerializer) { try { $root = Resolve-DrillInstallRoot } catch { $root = $null } }
  $dotnet = (Get-Command dotnet -ErrorAction SilentlyContinue).Source
  if ($SkipAppSerializer -or -not $root -or -not $dotnet -or -not (Test-Path (Join-Path $root 'CoreVideoPro.WinUI.dll'))) {
    $script:skipped += 'app serializer probe (needs dotnet and an installed CoreVideoPro.WinUI.dll)'
  } else {
    Check "the installed app's serializer loads the patched profile and rejects a numeric port ($root)" {
      $probeSrc = Join-Path $temp 'probe'; $null = New-Item -ItemType Directory -Path $probeSrc
      Copy-Item (Join-Path $PSScriptRoot 'outputs-drill-prefs-probe\*') $probeSrc
      $ErrorActionPreference = 'Continue'
      $build = & $dotnet build (Join-Path $probeSrc 'outputs-drill-prefs-probe.csproj') -c Release -nologo -v q -o (Join-Path $probeSrc 'out') 2>&1 | Out-String
      if ($LASTEXITCODE -ne 0) { throw "probe build failed: $build" }
      $numeric = Join-Path $temp 'numeric-port.json'
      $j = Get-Content $prefsPath -Raw -Encoding UTF8 | ConvertFrom-Json; $j.StreamSrtPort = 50999
      $j | ConvertTo-Json -Depth 100 | Set-Content $numeric -Encoding UTF8
      $lines = @(& $dotnet (Join-Path $probeSrc 'out\outputs-drill-prefs-probe.dll') $root $prefsPath $numeric 2>&1 | ForEach-Object { "$_" })
      if ($LASTEXITCODE -ne 0) { throw ($lines -join "`n") }
      $good = $lines[0] | ConvertFrom-Json; $bad = $lines[1] | ConvertFrom-Json
      Assert ($good.loaded -and $good.recordingTargetFolder -eq 'D:\CoreVideo-QA\drills\t\recordings' -and $good.streamRtmpEnabled -eq $false -and $good.streamSrtPort -eq '50999' -and $good.streamSrtHost -eq '127.0.0.1' -and $good.isoSourceCount -eq 1) "patched profile: $($lines[0])"
      Assert (-not $bad.loaded) "numeric port was accepted: $($lines[1])"
    }
  }

  Check 'patch with -Stream off leaves SRT alone but still forces RTMP off' {
    $other = Join-Path $temp 'nostream.json'; [IO.File]::WriteAllBytes($other, $originalBytes)
    $null = Set-DrillPreferences -Path $other -RecordingFolder 'D:\r' -IsoSourceIds @('zoom:1', 'zoom:2')
    $p = Get-Content $other -Raw -Encoding UTF8 | ConvertFrom-Json
    Assert ($p.StreamRtmpEnabled -eq $false -and $p.StreamSrtMode -eq 'listener' -and $p.StreamSrtPort -ceq '50413') 'SRT touched'
    Assert (@($p.IsoRecordingSourceIds).Count -eq 2) 'iso'
  }
  Check 'patch adds missing keys on an older profile with the model types' {
    $old = Join-Path $temp 'old.json'
    [IO.File]::WriteAllText($old, '{"Version": 7}', [Text.UTF8Encoding]::new($false))
    $null = Set-DrillPreferences -Path $old -RecordingFolder 'D:\r' -IsoSourceIds @('zoom:1') -SrtPort 40000 -Stream
    $raw = [IO.File]::ReadAllText($old)
    Assert ($raw -match '"StreamSrtPort":\s*"40000"' -and $raw -match '"StreamRtmpEnabled":\s*false' -and $raw -match '"IsoRecordingSourceIds":\s*\[') $raw
  }
} finally { Remove-Item -LiteralPath $temp -Recurse -Force -ErrorAction SilentlyContinue }

# ---------------------------------------------------------------- sink + port
Check 'sink URL is a loopback listener with escaped passphrase' {
  $u = New-DrillSrtSinkUrl -Port 50999 -LatencyMs 600 -ListenTimeoutSeconds 10 -Passphrase 'a b&c' -KeyLength 16
  Assert ($u.StartsWith('srt://127.0.0.1:50999?mode=listener&')) $u
  Assert ($u -match 'latency=600000' -and $u -match 'listen_timeout=10000000' -and $u -match 'passphrase=a%20b%26c' -and $u -match 'pbkeylen=16') $u
  Assert (-not ((New-DrillSrtSinkUrl -Port 5000) -match 'passphrase')) 'passphrase without one'
}
Check 'free UDP port is in the dynamic range and bindable' {
  $port = Get-DrillFreeUdpPort
  Assert ($port -ge 1024 -and $port -le 65535) "$port"
  $c = [System.Net.Sockets.UdpClient]::new([System.Net.IPEndPoint]::new([System.Net.IPAddress]::Loopback, $port)); $c.Dispose()
}

# ---------------------------------------------------------------- readiness, invariants, throughout
function New-Envelope([switch]$Stale, [string]$Recording = 'producing', [int]$IsoFrames = 10, [int]$Sent = 5, [int]$Retry = 0,
                      [string]$Webcam = 'capture:f4978a7f6d614c0d', [long]$WebcamFrames = 100, [int]$WebcamWidth = 1920, [long]$ScreenFrames = -1,
                      $Fps = 60, [string[]]$Warnings = @(), [string]$Destination = 'srt', [string]$EncoderPath = 'hardware',
                      [bool]$ProgramHardware = $true, [string]$TargetFolder = 'D:\CoreVideo-QA\drills\t\recordings',
                      [string]$Media = '', [long]$MediaFrames = 100, [string]$MediaState = 'live', [bool]$MediaOnProgram = $true) {
  $adm = { param($id) [pscustomobject]@{ sourceId = $id; state = 'ready'; actualFrameId = 9; requestedFrameId = 9; actualEpoch = 1; requestedEpoch = 1; actualCapture100ns = 5; requestedCapture100ns = 5 } }
  $sources = @([pscustomobject]@{ sourceId = $Webcam; hasVideo = $true; framesIngested = $WebcamFrames; width = $WebcamWidth; height = 1080 },
               [pscustomobject]@{ sourceId = 'capture:screen:0'; hasVideo = $true; framesIngested = $(if ($ScreenFrames -ge 0) { $ScreenFrames } else { $WebcamFrames }); width = 2560; height = 1440 })
  $admissions = @((& $adm 'capture:screen:0'), (& $adm $Webcam))
  $mediaRows = @()
  if ($Media) {
    # A -NoWebcam envelope: the staged clip alone in Program (sources[] kind media, mediaSources[] transport row).
    $sources = @([pscustomobject]@{ sourceId = $Media; kind = 'media'; hasVideo = $true; framesIngested = $MediaFrames; width = 1920; height = 1080 })
    $admissions = @((& $adm $Media))
    $mediaRows = @([pscustomobject]@{ sourceId = $Media; mediaAssetId = $Media.Substring(6); state = $MediaState; loop = $false; onProgram = $MediaOnProgram; onPreview = $false; positionMs = 1000; durationMs = 2400000 })
  }
  [pscustomobject]@{ available = $true; ageMs = $(if ($Stale) { 2000 } else { 40 }); snapshot = [pscustomobject]@{
      graphics = [pscustomobject]@{ coreEpoch = 3 }
      recording = [pscustomobject]@{ targetFolder = $TargetFolder; lifecycle = [pscustomobject]@{ state = $Recording }
        encoder = [pscustomobject]@{ hardwareAccelerated = $ProgramHardware; hardwareRequested = $true; encoderPath = $(if ($ProgramHardware) { 'hardware' } else { 'software' }) }; streams = @(
          [pscustomobject]@{ kind = 'program'; framesWritten = 10 },
          [pscustomobject]@{ kind = 'iso'; sourceId = 'capture:f4978a7f6d614c0d'; readiness = 'ready'; framesWritten = $IsoFrames; encoderPath = $EncoderPath }) }
      sources = $sources
      mediaSources = $mediaRows
      programFrame = [pscustomobject]@{ health = 'live'; videoSources = @() }
      programSourceAdmission = [pscustomobject]@{ version = 1; sources = $admissions }
      outputSenderSession = [pscustomobject]@{ activeSenderCount = 1; warnings = $Warnings
        senders = @([pscustomobject]@{ destination = $Destination; framesSent = $Sent; retryCount = $Retry; fps = $Fps }) }
      zoomSubscriptionChurn = [pscustomobject]@{ sources = @() } } }
}
$plan = Get-DrillWorkloadPlan -WebcamSourceId 'capture:f4978a7f6d614c0d' -RecordingFolder 'D:\CoreVideo-QA\drills\t\recordings'
Check 'remote pre-record warmup rejects a delayed eighth source, stale or sub-resolution delivery' {
  $remotePlan = [pscustomobject]@{RemoteIds=@(1..8 | ForEach-Object { [string]$_ })}
  $e=New-Envelope
  $e.snapshot.zoomSubscriptionChurn.sources = @(1..7 | ForEach-Object { [pscustomobject]@{kind='participant-video';participantId=[string]$_;receivedWidth=1920;receivedHeight=1080;coreFramesIngested=100;lastCoreFrameAgeMs=10} })
  $problems=@(Get-DrillRemoteWarmupProblems $e $remotePlan)
  Assert ($problems.Count -eq 1 -and $problems[0] -match 'remote 8 ') 'missing last source not isolated'
  $last=[pscustomobject]@{kind='participant-video';participantId='8';receivedWidth=1280;receivedHeight=720;coreFramesIngested=100;lastCoreFrameAgeMs=10}
  $e.snapshot.zoomSubscriptionChurn.sources += $last
  Assert (@(Get-DrillRemoteWarmupProblems $e $remotePlan).Count -eq 1) 'sub-resolution accepted'
  $last.receivedWidth=1920;$last.receivedHeight=1080;$last.lastCoreFrameAgeMs=1000
  Assert (@(Get-DrillRemoteWarmupProblems $e $remotePlan).Count -eq 1) 'stale source accepted'
  $last.lastCoreFrameAgeMs=10
  Assert (@(Get-DrillRemoteWarmupProblems $e $remotePlan).Count -eq 0) 'all-ready refused'
  $e.ageMs=1000
  Assert (@(Get-DrillRemoteWarmupProblems $e $remotePlan).Count -eq 1) 'stale envelope accepted'
  Assert (@(Get-DrillRemoteWarmupProblems $null $remotePlan).Count -eq 1) 'missing envelope accepted'
  Assert (@(Get-DrillRemoteWarmupProblems $null ([pscustomobject]@{RemoteIds=@()})).Count -eq 0) 'local-only run waits for remote'
}

Check 'readiness: a healthy local workload is ready' { $r = Test-DrillReadiness -Envelope (New-Envelope) -Plan $plan; Assert $r.Ready ($r.Reasons -join ';') }
Check 'readiness: stale snapshot, idle ISO, silent/slow/warning stream, missing webcam are not ready' {
  Assert (-not (Test-DrillReadiness -Envelope (New-Envelope -Stale) -Plan $plan).Ready) 'stale'
  Assert (-not (Test-DrillReadiness -Envelope (New-Envelope -IsoFrames 0) -Plan $plan).Ready) 'iso'
  Assert (-not (Test-DrillReadiness -Envelope (New-Envelope -Sent 0) -Plan $plan).Ready) 'stream'
  Assert (-not (Test-DrillReadiness -Envelope (New-Envelope -Fps 50) -Plan $plan).Ready) 'fps 50 accepted'
  Assert (-not (Test-DrillReadiness -Envelope (New-Envelope -Warnings @('encoder spill')) -Plan $plan).Ready) 'warnings accepted'
  Assert (Test-DrillReadiness -Envelope (New-Envelope -Fps $null) -Plan $plan).Ready 'unreported fps refused'
  Assert (-not (Test-DrillReadiness -Envelope (New-Envelope -Webcam 'capture:0000000000000000') -Plan $plan).Ready) 'webcam'
}
Check 'readiness fatal: failed recording, stream retry, RTMP sender, recording outside the drill folder' {
  Assert ((Test-DrillReadiness -Envelope (New-Envelope -Recording failed) -Plan $plan).Fatal -eq 'Recording failed') 'failed'
  Assert ((Test-DrillReadiness -Envelope (New-Envelope -Retry 1) -Plan $plan).Fatal) 'retry'
  Assert ((Test-DrillReadiness -Envelope (New-Envelope -Destination 'rtmp') -Plan $plan).Fatal -match 'RTMP') 'rtmp'
  $noStream = Get-DrillWorkloadPlan -WebcamSourceId 'capture:f4978a7f6d614c0d' -Stream $false
  Assert ((Test-DrillReadiness -Envelope (New-Envelope -Destination 'rtmp') -Plan $noStream).Fatal -match 'RTMP') 'rtmp with -SkipStream'
  Assert ((Test-DrillReadiness -Envelope (New-Envelope -TargetFolder 'C:\Users\someone\Videos') -Plan $plan).Fatal -match 'not applied') 'folder'
  Assert (Test-DrillReadiness -Envelope (New-Envelope -TargetFolder 'd:\corevideo-qa\drills\t\recordings\') -Plan $plan).Ready 'same folder, other case'
}
Check 'readiness: stream ignored when skipped' {
  $noStream = Get-DrillWorkloadPlan -WebcamSourceId 'capture:f4978a7f6d614c0d' -Stream $false
  Assert (Test-DrillReadiness -Envelope (New-Envelope -Sent 0) -Plan $noStream).Ready 'skipped stream still required'
}
Check 'readiness: a remote that is not live at 1080p blocks' {
  $remote = Get-DrillWorkloadPlan -RemoteIds @('77') -WebcamSourceId 'capture:f4978a7f6d614c0d'
  $e = New-Envelope
  $e.snapshot.zoomSubscriptionChurn.sources = @([pscustomobject]@{ kind = 'participant-video'; participantId = '77'; receivedWidth = 1280; receivedHeight = 720; coreFramesIngested = 9; lastCoreFrameAgeMs = 10 })
  Assert (-not (Test-DrillReadiness -Envelope $e -Plan $remote).Ready) '720p accepted'
}
Check 'invariants: healthy is null; core restart, stopped recording, changed Program, RTMP break' {
  Assert ($null -eq (Test-DrillInvariant -Envelope (New-Envelope) -Plan $plan -ExpectedEpoch 3)) 'healthy'
  Assert ((Test-DrillInvariant -Envelope (New-Envelope) -Plan $plan -ExpectedEpoch 4) -eq 'Native core restarted') 'epoch'
  Assert ((Test-DrillInvariant -Envelope (New-Envelope -Recording finalizing) -Plan $plan -ExpectedEpoch 3) -eq 'Recording stopped producing') 'recording'
  $e = New-Envelope; $e.snapshot.programSourceAdmission.sources = @($e.snapshot.programSourceAdmission.sources[0])
  Assert ((Test-DrillInvariant -Envelope $e -Plan $plan -ExpectedEpoch 3) -match 'Program source inventory changed') 'program'
  Assert ((Test-DrillInvariant -Envelope (New-Envelope -Destination 'rtmp') -Plan $plan -ExpectedEpoch 3) -match 'RTMP') 'rtmp'
}
Check 'throughout: a healthy interval keeps every flag true' {
  $t = New-DrillThroughout -Plan $plan; $progress = @{}
  for ($i = 0; $i -lt 5; $i++) { $null = Update-DrillThroughout -Throughout $t -Envelope (New-Envelope -WebcamFrames (100 + $i * 60)) -Plan $plan -Progress $progress -ElapsedMs ($i * 1000) }
  Assert ($t.samples -eq 5) "$($t.samples)"
  foreach ($k in 'hardwareEncodersThroughout', 'programEncoderHardwareThroughout', 'remotes1080Throughout', 'sourceProgressThroughout', 'programSourcesAdmittedThroughout', 'streamHealthyThroughout') { Assert $t[$k] "$k went false" }
}
Check 'throughout: a frozen webcam fails capture progress after 2 s' {
  $t = New-DrillThroughout -Plan $plan; $progress = @{}
  foreach ($ms in 0, 1000, 1900) { $null = Update-DrillThroughout -Throughout $t -Envelope (New-Envelope -WebcamFrames 100) -Plan $plan -Progress $progress -ElapsedMs $ms }
  Assert $t.sourceProgressThroughout 'failed before 2 s'
  $null = Update-DrillThroughout -Throughout $t -Envelope (New-Envelope -WebcamFrames 100) -Plan $plan -Progress $progress -ElapsedMs 2100
  Assert (-not $t.sourceProgressThroughout) 'frozen webcam passed'
  Assert ($t.firstFailures[0].flag -eq 'sourceProgressThroughout') 'first failure not recorded'
}
Check 'throughout: sub-1080 capture, 720p remote, software encoder, slow stream each fail their flag' {
  $t = New-DrillThroughout -Plan $plan; $null = Update-DrillThroughout -Throughout $t -Envelope (New-Envelope -WebcamWidth 1280) -Plan $plan -Progress @{} -ElapsedMs 0
  Assert (-not $t.sourceProgressThroughout) '1280 webcam passed'
  $remote = Get-DrillWorkloadPlan -RemoteIds @('77') -WebcamSourceId 'capture:f4978a7f6d614c0d'
  $e = New-Envelope; $e.snapshot.zoomSubscriptionChurn.sources = @([pscustomobject]@{ kind = 'participant-video'; participantId = '77'; receivedWidth = 1280; receivedHeight = 720; coreFramesIngested = 9; lastCoreFrameAgeMs = 10 })
  $t = New-DrillThroughout -Plan $remote; $null = Update-DrillThroughout -Throughout $t -Envelope $e -Plan $remote -Progress @{} -ElapsedMs 0
  Assert (-not $t.remotes1080Throughout) '720p remote passed'
  $t = New-DrillThroughout -Plan $plan; $null = Update-DrillThroughout -Throughout $t -Envelope (New-Envelope -ProgramHardware $false) -Plan $plan -Progress @{} -ElapsedMs 0
  Assert (-not $t.hardwareEncodersThroughout) 'software Program not recorded as a fact'
  Assert (-not $t.programEncoderHardwareThroughout) 'software Program passed (D8: Program on software is a FAIL for RC)'
  Assert (@($t.firstFailures | Where-Object { $_.flag -eq 'programEncoderHardwareThroughout' }).Count -eq 1) 'software Program not a first failure'
  $t = New-DrillThroughout -Plan $plan; $null = Update-DrillThroughout -Throughout $t -Envelope (New-Envelope -Fps 40) -Plan $plan -Progress @{} -ElapsedMs 0
  Assert (-not $t.streamHealthyThroughout) 'slow stream passed'
}
Check 'throughout: a software ISO is a recorded fact, never a gating failure (#935, D8)' {
  $t = New-DrillThroughout -Plan $plan; $null = Update-DrillThroughout -Throughout $t -Envelope (New-Envelope -EncoderPath 'software') -Plan $plan -Progress @{} -ElapsedMs 0
  Assert (-not $t.hardwareEncodersThroughout) 'software ISO not recorded as a fact'
  Assert ((@($t.encoderPlacement['capture:f4978a7f6d614c0d'].paths) -join ',') -eq 'software') 'placement not recorded'
  Assert (-not $t.encoderPlacement['capture:f4978a7f6d614c0d'].changed) 'one sample reported as a change'
  foreach ($k in 'programEncoderHardwareThroughout', 'remotes1080Throughout', 'sourceProgressThroughout', 'programSourcesAdmittedThroughout', 'streamHealthyThroughout') { Assert $t[$k] "$k failed on a placement-only difference" }
  Assert (@($t.firstFailures).Count -eq 0) ('placement became a first failure: ' + (@($t.firstFailures | ForEach-Object { $_.flag }) -join ','))
}
Check 'throughout: Program hardware is judged on the MEASURED encoderPath, never the request flag (#935 B1)' {
  $e = New-Envelope; $e.snapshot.recording.encoder = [pscustomobject]@{ hardwareAccelerated = $true; hardwareRequested = $true }
  $t = New-DrillThroughout -Plan $plan; $null = Update-DrillThroughout -Throughout $t -Envelope $e -Plan $plan -Progress @{} -ElapsedMs 0
  Assert (-not $t.programEncoderHardwareThroughout) 'unmeasured Program encoder passed as hardware'
  $e = New-Envelope; $e.snapshot.recording.encoder = [pscustomobject]@{ hardwareAccelerated = $false; hardwareRequested = $true; encoderPath = 'software' }
  $t = New-DrillThroughout -Plan $plan; $null = Update-DrillThroughout -Throughout $t -Envelope $e -Plan $plan -Progress @{} -ElapsedMs 0
  Assert (-not $t.programEncoderHardwareThroughout) 'hardware requested but software MFT measured passed'
}
Check 'throughout: an ISO whose encoder path changes between samples is reported as changed' {
  $t = New-DrillThroughout -Plan $plan
  $null = Update-DrillThroughout -Throughout $t -Envelope (New-Envelope) -Plan $plan -Progress @{} -ElapsedMs 0
  Assert (-not $t.encoderPlacement['capture:f4978a7f6d614c0d'].changed) 'stable path reported as changed'
  $null = Update-DrillThroughout -Throughout $t -Envelope (New-Envelope -EncoderPath 'software') -Plan $plan -Progress @{} -ElapsedMs 1000
  Assert $t.encoderPlacement['capture:f4978a7f6d614c0d'].changed 'change not reported'
  Assert ((@($t.encoderPlacement['capture:f4978a7f6d614c0d'].paths) -join ',') -eq 'hardware,software') 'paths not accumulated'
}
Check 'throughout: an ISO that reports no path before its lazy open is a first observation, not a change' {
  $t = New-DrillThroughout -Plan $plan
  $e = New-Envelope
  foreach ($s in @($e.snapshot.recording.streams)) { if ($s.sourceId -eq 'capture:f4978a7f6d614c0d') { $s.encoderPath = $null } }
  $null = Update-DrillThroughout -Throughout $t -Envelope $e -Plan $plan -Progress @{} -ElapsedMs 0
  $null = Update-DrillThroughout -Throughout $t -Envelope (New-Envelope) -Plan $plan -Progress @{} -ElapsedMs 1000
  $entry = $t.encoderPlacement['capture:f4978a7f6d614c0d']
  Assert (-not $entry.changed) 'lazy open reported as an encoder change'
  Assert ((@($entry.paths) -join ',') -eq 'hardware') "paths: $(@($entry.paths) -join ',')"
  Assert ($entry.notReportedSamples -eq 1) "notReportedSamples: $($entry.notReportedSamples)"
}
function New-CostStream([string]$Path = 'software', $Work = 9400000, $Mux = 1000, $Dropped = 0, $Index = 1) {
  [pscustomobject]@{ kind = 'iso'; sourceId = 'zoom:8'; isoIndex = $Index; encoderPath = $Path; videoWorkUs = $Work; muxVideoFrameCount = $Mux; droppedFrames = $Dropped; frameRate = 60 }
}
Check 'encoder cost: measured from deltas, absent is null, never zero' {
  $c = Get-DrillEncoderCost -PreviousCpuMs 1000 -CurrentCpuMs 1700 -PreviousWallMs 0 -CurrentWallMs 1000 -LogicalProcessors 28 `
    -PreviousStreams @(New-CostStream -Work 9400000 -Mux 1000) -CurrentStreams @(New-CostStream -Work 10000000 -Mux 1060 -Dropped 2)
  Assert ([math]::Abs($c.cpuPercent - 2.5) -lt 0.001) "cpu $($c.cpuPercent)"
  $sw = $c.software['zoom:8']
  Assert ($sw.isoIndex -eq 1 -and [math]::Abs($sw.meanVideoWorkUs - 10000000 / 1060) -lt 0.001) "mean $($sw.meanVideoWorkUs)"
  Assert ($sw.intervalVideoWorkUs -eq 10000) "interval $($sw.intervalVideoWorkUs)"
  Assert ($sw.droppedFrames -eq 2 -and $sw.frameRate -eq 60) 'dropped/fps'
  $none = Get-DrillEncoderCost -PreviousCpuMs $null -CurrentCpuMs 1700 -PreviousWallMs $null -CurrentWallMs 1000 -LogicalProcessors 28 `
    -PreviousStreams @() -CurrentStreams @(New-CostStream -Work 0 -Mux 0)
  Assert ($null -eq $none.cpuPercent) 'cpu without a previous sample must be null'
  Assert ($null -eq $none.software['zoom:8'].meanVideoWorkUs) 'zero frames gave a mean'
  Assert ($null -eq $none.software['zoom:8'].intervalVideoWorkUs) 'no previous sample gave an interval cost'
  $missing = Get-DrillEncoderCost -PreviousCpuMs 1 -CurrentCpuMs 2 -PreviousWallMs 0 -CurrentWallMs 1000 -LogicalProcessors 28 `
    -PreviousStreams @() -CurrentStreams @([pscustomobject]@{ kind = 'iso'; sourceId = 'zoom:8'; encoderPath = 'software' })
  Assert ($null -eq $missing.software['zoom:8'].meanVideoWorkUs -and $null -eq $missing.software['zoom:8'].droppedFrames) 'absent counters became numbers'
  $hw = Get-DrillEncoderCost -PreviousCpuMs 1 -CurrentCpuMs 2 -PreviousWallMs 0 -CurrentWallMs 1000 -LogicalProcessors 28 -PreviousStreams @() -CurrentStreams @(New-CostStream -Path 'hardware')
  Assert ($hw.software.Count -eq 0) 'hardware ISO costed as software'
}
Check 'encoder cost record: mean and peak over intervals, start and end drops' {
  $acc = New-DrillEncoderCostRecord -LogicalProcessors 28
  Add-DrillEncoderCost -Record $acc -Interval ([pscustomobject]@{ cpuPercent = $null; software = @{ 'zoom:8' = [ordered]@{ isoIndex = 8; meanVideoWorkUs = $null; intervalVideoWorkUs = $null; droppedFrames = 0; frameRate = 60 } } })
  Add-DrillEncoderCost -Record $acc -Interval ([pscustomobject]@{ cpuPercent = 20.0; software = @{ 'zoom:8' = [ordered]@{ isoIndex = 8; meanVideoWorkUs = 9000.0; intervalVideoWorkUs = 9000.0; droppedFrames = 0; frameRate = 60 } } })
  Add-DrillEncoderCost -Record $acc -Interval ([pscustomobject]@{ cpuPercent = 40.0; software = @{ 'zoom:8' = [ordered]@{ isoIndex = 8; meanVideoWorkUs = 9500.0; intervalVideoWorkUs = 14000.0; droppedFrames = 1; frameRate = 60 } } })
  $r = ConvertTo-DrillEncoderCostJson -Record $acc
  Assert ($r.samples -eq 3 -and $r.cpuSamples -eq 2 -and $r.logicalProcessors -eq 28) 'counts'
  Assert ($r.coreCpuPercent.mean -eq 30.0 -and $r.coreCpuPercent.peak -eq 40.0) "cpu $($r.coreCpuPercent | ConvertTo-Json -Compress)"
  $sw = $r.software['zoom:8']
  Assert ($sw.isoIndex -eq 8 -and $sw.meanVideoWorkUs -eq 9500.0 -and $sw.peakIntervalVideoWorkUs -eq 14000.0) 'software cost'
  Assert ($sw.droppedFramesStart -eq 0 -and $sw.droppedFramesEnd -eq 1 -and $sw.frameRate -eq 60) 'drops'
  $empty = ConvertTo-DrillEncoderCostJson -Record (New-DrillEncoderCostRecord -LogicalProcessors 28)
  Assert ($null -eq $empty.coreCpuPercent.mean -and $null -eq $empty.coreCpuPercent.peak) 'no CPU samples must be null, not zero'
}
Check 'parameters: -ProbeMaxSessions is optional and limited to 1..16' {
  Assert ((Test-DrillParameters -Seconds 60 -Out 'D:\x' -ProbeMaxSessions 0).Count -eq 0) 'unset (0) refused'
  Assert ((Test-DrillParameters -Seconds 60 -Out 'D:\x' -ProbeMaxSessions 8).Count -eq 0) '8 refused'
  Assert ((Test-DrillParameters -Seconds 60 -Out 'D:\x' -ProbeMaxSessions 17).Count -eq 1) '17 accepted'
  Assert ((Test-DrillParameters -Seconds 60 -Out 'D:\x' -ProbeMaxSessions -1).Count -eq 1) '-1 accepted'
}
Check 'throughout: samples outside the interval only refresh progress' {
  $t = New-DrillThroughout -Plan $plan
  $null = Update-DrillThroughout -Throughout $t -Envelope (New-Envelope -WebcamWidth 1280) -Plan $plan -Progress @{} -ElapsedMs 0 -Measuring $false
  Assert ($t.samples -eq 0 -and $t.sourceProgressThroughout) 'settle sample counted'
}
Check 'sample row is compact, carries the QPC and the admission evidence the judge needs' {
  $s = Update-DrillThroughout -Throughout (New-DrillThroughout -Plan $plan) -Envelope (New-Envelope) -Plan $plan -Progress @{} -ElapsedMs 0
  $row = Get-DrillSampleRow -Envelope (New-Envelope) -ElapsedMs 1.5 -Checks $s.Checks -Sources $s.Sources
  Assert ($row.qpc -match '^[0-9]+$' -and $row.coreEpoch -eq 3 -and @($row.iso).Count -eq 2) 'row'
  $json = $row | ConvertTo-Json -Depth 12 -Compress | ConvertFrom-Json
  Assert ($json.snapshot.programSourceAdmission.version -eq 1 -and @($json.snapshot.programSourceAdmission.sources).Count -eq 2) 'admissions missing from row'
  Assert ($json.checks.sourceProgressThroughout -eq $true -and @($json.sources).Count -eq 2) 'checks/sources missing'
}

# ---------------------------------------------------------------- close guard
Check 'safe to close only when nothing is recording, streaming or finalizing and the engine is off' {
  $idle = [pscustomobject]@{ recording = [pscustomobject]@{ lifecycle = [pscustomobject]@{ state = 'completed'; finalized = $true } }
    outputSenderSession = [pscustomobject]@{ activeSenderCount = 0; senders = @([pscustomobject]@{ lifecycle = [pscustomobject]@{ state = 'completed' } }) } }
  $off = [pscustomobject]@{ recording = $false; streaming = $false; engineOn = $false }
  Assert (@(Test-DrillSafeToClose $off $idle).Count -eq 0) (@(Test-DrillSafeToClose $off $idle) -join ';')
  Assert (@(Test-DrillSafeToClose ([pscustomobject]@{ recording = $true; streaming = $false; engineOn = $false }) $idle).Count -eq 1) 'recording flag ignored'
  Assert (@(Test-DrillSafeToClose ([pscustomobject]@{ recording = $false; streaming = $false; engineOn = $true }) $idle).Count -eq 1) 'engine ignored'
  $finalizing = [pscustomobject]@{ recording = [pscustomobject]@{ lifecycle = [pscustomobject]@{ state = 'finalizing' } }; outputSenderSession = $idle.outputSenderSession }
  Assert (@(Test-DrillSafeToClose $off $finalizing) -match 'finalizing').Count 'finalizing ignored'
  $stopping = [pscustomobject]@{ recording = $idle.recording; outputSenderSession = [pscustomobject]@{ activeSenderCount = 1; senders = @([pscustomobject]@{ lifecycle = [pscustomobject]@{ state = 'stopping' } }) } }
  Assert (@(Test-DrillSafeToClose $off $stopping).Count -eq 2) 'stopping sender ignored'
  Assert (@(Test-DrillSafeToClose $null $idle).Count -eq 1) 'missing state treated as safe'
  $never = [pscustomobject]@{ recording = [pscustomobject]@{ lifecycle = $null }; outputSenderSession = [pscustomobject]@{ activeSenderCount = 0; senders = @() } }
  Assert (@(Test-DrillSafeToClose $off $never).Count -eq 0) 'never-started outputs blocked'
}

# ---------------------------------------------------------------- 2026-10-25 shakeout defects
Check 'a one-ISO local plan keeps IsoSourceIds an array through JSON and needs no Zoom engine' {
  $p = Get-DrillWorkloadPlan -WebcamSourceId 'capture:f4978a7f6d614c0d'
  Assert ($p.IsoSourceIds -is [array]) 'IsoSourceIds unrolled to a scalar'
  Assert ($p.IsoSourceIds.Count -eq 1 -and $p.IsoSourceIds[0] -eq 'capture:f4978a7f6d614c0d') 'wrong ISO list'
  $json = [ordered]@{ program = $true; iso = @($p.IsoSourceIds) } | ConvertTo-Json -Compress
  Assert ($json.Contains('"iso":["capture:f4978a7f6d614c0d"]')) "drill.json would carry a string: $json"
  Assert (-not $p.EngineRequired) 'local-only plan must not call transport.engine.set (refused with 422 outside a meeting)'
  $remote = Get-DrillWorkloadPlan -RemoteIds @('77') -WebcamSourceId 'capture:f4978a7f6d614c0d'
  Assert ($remote.EngineRequired) 'remote plan must turn the engine on'
}

Check 'a webcam missing from the capture-device list is refused before any output starts' {
  $devices = @([pscustomobject]@{ id = 'ddc344995cb38b42'; name = 'NDI Webcam Video 1'; vendor = 'uvc' }, [pscustomobject]@{ id = 'screen:0'; name = 'DISPLAY1'; vendor = 'Windows Graphics Capture' })
  $r = @(Test-DrillWebcamPresent -WebcamSourceId 'capture:f4978a7f6d614c0d' -Devices $devices)
  Assert ($r.Count -eq 1 -and $r[0] -match 'not in the app' -and $r[0] -match 'NDI Webcam Video 1') "unexpected: $r"
  Assert (@(Test-DrillWebcamPresent -WebcamSourceId 'capture:ddc344995cb38b42' -Devices $devices).Count -eq 0) 'present webcam refused'
  Assert (@(Test-DrillWebcamPresent -WebcamSourceId 'capture:x' -Devices @()).Count -eq 1) 'empty device list accepted'
}

# ---------------------------------------------------------------- 2026-10-26: webcam optional (camera rig off the bench)
# 2026-10-30 owner ruling: the -NoWebcam Program source is a staged motion clip, never a screen capture.
$clipId = 'media:' + (Get-DrillMediaAssetId $script:DrillMediaRelativePath)
Check 'media asset id matches MediaBinClassifier (sha256 of the forward-slash relative path, 12 hex)' {
  Assert ((Get-DrillMediaAssetId 'qa/outputs-drill-motion.mp4') -eq 'media-63a585ec7312') (Get-DrillMediaAssetId 'qa/outputs-drill-motion.mp4')
  Assert ((Get-DrillMediaAssetId 'qa\outputs-drill-motion.mp4') -eq 'media-63a585ec7312') 'backslash path hashed differently'
  Assert ($clipId -eq 'media:media-63a585ec7312') $clipId
}
Check 'a plan without a webcam and without a clip is refused; -NoWebcam needs -MediaClip' {
  $threw = $false; try { $null = Get-DrillWorkloadPlan -WebcamSourceId '' } catch { $threw = $true }
  Assert $threw 'screen-only plan still allowed'
  Assert ((Test-DrillParameters -Seconds 60 -Out 'D:\x' -NoWebcam $true).Count -eq 1) '-NoWebcam without a clip accepted'
  Assert ((Test-DrillParameters -Seconds 60 -Out 'D:\x' -NoWebcam $true -MediaClip 'D:\nope\missing.mp4').Count -eq 1) 'missing clip accepted'
  Assert ((Test-DrillParameters -Seconds 60 -Out 'D:\x' -MediaClip $PSCommandPath).Count -eq 1) '-MediaClip without -NoWebcam accepted'
  Assert ((Test-DrillParameters -Seconds 60 -Out 'D:\x' -NoWebcam $true -MediaClip $PSCommandPath).Count -eq 0) 'valid -NoWebcam -MediaClip refused'
}
Check 'clip probe: 1920x1080 h264 at 60/1 and long enough; anything else is named' {
  $probe = { param($w, $h, $r, $d, $c = 'h264') [pscustomobject]@{ streams = @([pscustomobject]@{ codec_type = 'video'; codec_name = $c; width = $w; height = $h; r_frame_rate = $r }); format = [pscustomobject]@{ duration = "$d" } } }
  Assert (@(Test-DrillMediaClipProbe -Probe (& $probe 1920 1080 '60/1' 2400.5) -MinimumSeconds 2260).Count -eq 0) 'good clip refused'
  Assert ((@(Test-DrillMediaClipProbe -Probe (& $probe 1920 1080 '60/1' 60.0) -MinimumSeconds 2260) -join ';') -match 'duration 60 s') 'short clip accepted'
  Assert ((@(Test-DrillMediaClipProbe -Probe (& $probe 1280 720 '60/1' 2400) -MinimumSeconds 2260) -join ';') -match '1280x720') '720p accepted'
  Assert ((@(Test-DrillMediaClipProbe -Probe (& $probe 1920 1080 '30/1' 2400) -MinimumSeconds 2260) -join ';') -match 'frame rate 30/1') '30 fps accepted'
  Assert ((@(Test-DrillMediaClipProbe -Probe (& $probe 1920 1080 '60/1' 2400 'prores') -MinimumSeconds 2260) -join ';') -match 'codec prores') 'prores accepted'
  Assert (((Test-DrillMediaClipProbe -Probe ([pscustomobject]@{ streams = @(); format = $null }) -MinimumSeconds 1) -join ';') -eq 'no video stream') 'no stream'
}
Check 'staging copies the clip under <root>\qa, refuses to overwrite, and removal leaves the root as found' {
  $root = Join-Path $temp 'media-root'; $null = New-Item -ItemType Directory -Path $root -Force
  $clip = Join-Path $temp 'clip.mp4'; [IO.File]::WriteAllBytes($clip, [byte[]](1..64))
  $staged = Install-DrillMediaClip -ClipPath $clip -Root $root
  Assert ($staged -eq (Join-Path $root 'qa\outputs-drill-motion.mp4') -and (Test-Path $staged)) "staged at $staged"
  $threw = $false; try { $null = Install-DrillMediaClip -ClipPath $clip -Root $root } catch { $threw = $true }
  Assert $threw 'overwrote a staged clip'
  Remove-DrillMediaClip -Path $staged
  Assert (-not (Test-Path (Join-Path $root 'qa'))) 'qa folder left behind'
  Assert (Test-Path $root) 'media root removed'
}
Check 'isolated profile: seeded from the template inside the evidence folder, refuses reuse' {
  $out = Join-Path $temp 'drill-out'
  $iso = New-DrillIsolatedProfile -Out $out
  $root = [IO.Path]::GetFullPath($out) + '\'
  foreach ($name in 'Root', 'LocalAppData', 'AppData', 'BrowserProfile', 'PreferencesPath', 'RosterFolder', 'MediaBinRoot', 'SourcesWorkspacePath', 'StudioLayoutPath', 'GraphicsDocument', 'GraphicsAssetRoot') {
    Assert ([string]$iso.$name).StartsWith($root, [StringComparison]::OrdinalIgnoreCase) "$name is outside the evidence folder: $($iso.$name)"
  }
  $template = Join-Path $PSScriptRoot 'outputs-drill-profile\production-output-preferences.json'
  Assert ((Get-FileHash $iso.PreferencesPath).Hash -eq (Get-FileHash $template).Hash) 'preferences not seeded from the template'
  Assert (Test-Path $iso.MediaBinRoot) 'media bin not created'
  Assert ($iso.BrowserProfile -eq (Join-Path $iso.LocalAppData 'CoreVideoPro\browser-host')) 'browser profile folder is not the browser host''s own rule'
  $threw = $false; try { $null = New-DrillIsolatedProfile -Out $out } catch { $threw = $true }
  Assert $threw 'a non-empty profile was reused'
}
Check 'the drill template is a 1080p60 profile the patch accepts with every JSON kind kept' {
  $template = Join-Path $PSScriptRoot 'outputs-drill-profile\production-output-preferences.json'
  $t = Get-Content $template -Raw -Encoding UTF8 | ConvertFrom-Json
  Assert ($t.CanvasResolution -eq '1920x1080' -and $t.CanvasFps -eq '60' -and $t.RecordingRenderFps -eq '60' -and $t.StreamRenderFps -eq '60') 'not 1080p60'
  Assert ($t.StreamRtmpEnabled -eq $false -and $t.VirtualCameraFramerEnabled -eq $false -and $t.StreamSrtPassphrase -eq '') 'unsafe template'
  $copy = Join-Path $temp 'template-copy.json'; Copy-Item $template $copy
  $patch = Set-DrillPreferences -Path $copy -RecordingFolder 'D:\CoreVideo-QA\drills\t\recordings' -IsoSourceIds @('capture:f4978a7f6d614c0d') -SrtPort 50999 -Stream
  $changes = @(Get-DrillJsonKindChanges $t (Get-Content $copy -Raw -Encoding UTF8 | ConvertFrom-Json))
  Assert ($changes.Count -eq 0) ($changes -join '; ')
  $problems = @(Test-DrillPreferencesApplied -Path $copy -Expected $patch.Expected)
  Assert ($problems.Count -eq 0) ($problems -join '; ')
}
Check 'launch environment: every profile path is in the evidence folder; the owner-data guard catches a leak' {
  $out = Join-Path $temp 'drill-env'
  $iso = New-DrillIsolatedProfile -Out $out
  $ownerLocal = Join-Path $temp 'owner-local'; $ownerRoaming = Join-Path $temp 'owner-roaming'
  foreach ($graphics in $false, $true) {
    $env1 = Get-DrillLaunchEnvironment -Out $out -IsolatedProfile $iso -GraphicsFtb:$graphics
    foreach ($key in $env1.Keys) { Assert ($script:DrillLaunchEnvironmentNames -contains $key) "$key is not restored after the launch" }
    Assert ($env1.LOCALAPPDATA -eq $iso.LocalAppData -and $env1.APPDATA -eq $iso.AppData -and $env1.COREVIDEO_OUTPUT_PREFS_DIR -eq $iso.PreferencesFolder) 'profile not used'
    Assert ($env1.COREVIDEO_SHOW_INPUT_ROSTER_DIR -eq $iso.RosterFolder -and $env1.COREVIDEO_MEDIA_BIN_DIR -eq $iso.MediaBinRoot) 'roster / media bin not isolated'
    $problems = @(Test-DrillOwnerDataIsolation -Environment $env1 -Out $out -OwnerLocalAppData $ownerLocal -OwnerAppData $ownerRoaming)
    Assert ($problems.Count -eq 0) ($problems -join '; ')
  }
  $leak = Get-DrillLaunchEnvironment -Out $out -IsolatedProfile $iso
  $leak.COREVIDEO_SHOW_INPUT_ROSTER_DIR = Join-Path $ownerLocal 'CoreVideoPro'
  $problems = @(Test-DrillOwnerDataIsolation -Environment $leak -Out $out -OwnerLocalAppData $ownerLocal -OwnerAppData $ownerRoaming)
  Assert (@($problems | Where-Object { $_ -match 'COREVIDEO_SHOW_INPUT_ROSTER_DIR' -and $_ -match 'outside the evidence folder' }).Count -eq 1) ($problems -join '; ')
  $leak = Get-DrillLaunchEnvironment -Out $out -IsolatedProfile $iso; $leak.Remove('LOCALAPPDATA')
  $problems = @(Test-DrillOwnerDataIsolation -Environment $leak -Out $out -OwnerLocalAppData $ownerLocal -OwnerAppData $ownerRoaming)
  Assert (@($problems | Where-Object { $_ -match '^LOCALAPPDATA is not set' }).Count -eq 1) ($problems -join '; ')
  # The evidence folder inside the owner's CoreVideoPro folder is an overlap, not isolation.
  $inside = Join-Path $ownerLocal 'CoreVideoPro\drill'
  $iso2 = New-DrillIsolatedProfile -Out $inside
  $problems = @(Test-DrillOwnerDataIsolation -Environment (Get-DrillLaunchEnvironment -Out $inside -IsolatedProfile $iso2) -Out $inside -OwnerLocalAppData $ownerLocal -OwnerAppData $ownerRoaming)
  Assert (@($problems | Where-Object { $_ -match 'overlaps the owner' }).Count -gt 0) ($problems -join '; ')
}
Check 'isolation support: an install whose shell lacks an override is refused' {
  $dir = Join-Path $temp 'install'; $null = New-Item -ItemType Directory -Path $dir -Force
  $dll = Join-Path $dir 'CoreVideoPro.WinUI.dll'
  $all = @($script:DrillIsolationVariables) -join ' '
  [IO.File]::WriteAllBytes($dll, [Text.Encoding]::Unicode.GetBytes("MZ $all"))
  Assert (@(Test-DrillIsolationSupport -ShellDll $dll).Count -eq 0) 'a supporting shell was refused'
  $missing = @(Test-DrillIsolationSupport -ShellDll $dll -MediaBin)
  Assert (($missing -join ',') -eq 'COREVIDEO_MEDIA_BIN_DIR') "media bin: $($missing -join ',')"
  [IO.File]::WriteAllBytes((Join-Path $dir 'CoreVideoPro.MediaCore.dll'), [Text.Encoding]::Unicode.GetBytes('COREVIDEO_MEDIA_BIN_DIR'))
  Assert (@(Test-DrillIsolationSupport -ShellDll $dll -MediaBin).Count -eq 0) 'the media bin override in MediaCore was not found'
  [IO.File]::WriteAllBytes($dll, [Text.Encoding]::Unicode.GetBytes('MZ COREVIDEO_OUTPUT_PREFS_DIR'))
  $missing = @(Test-DrillIsolationSupport -ShellDll $dll)
  Assert ($missing -contains 'COREVIDEO_SHOW_INPUT_ROSTER_DIR' -and $missing -notcontains 'COREVIDEO_OUTPUT_PREFS_DIR') ($missing -join ',')
  # ASCII is not how .NET stores the literal: an ASCII-only match must not count.
  [IO.File]::WriteAllBytes($dll, [Text.Encoding]::ASCII.GetBytes($all))
  Assert (@(Test-DrillIsolationSupport -ShellDll $dll).Count -eq $script:DrillIsolationVariables.Count) 'ASCII names were accepted'
  Assert (@(Test-DrillIsolationSupport -ShellDll (Join-Path $dir 'nope.dll')).Count -eq 1) 'a missing shell was accepted'
  # A real assembly can hold a UTF-16LE literal at an odd byte offset (the installed 8a460df build did): it must still count.
  [IO.File]::WriteAllBytes($dll, [byte[]](@(0x4D) + [Text.Encoding]::Unicode.GetBytes(" $all")))
  Assert (@(Test-DrillIsolationSupport -ShellDll $dll).Count -eq 0) 'a name at an odd byte offset was refused'
  # The same holds for the media bin override found only in MediaCore at an odd offset.
  [IO.File]::WriteAllBytes($dll, [Text.Encoding]::Unicode.GetBytes("MZ $all".Replace('COREVIDEO_MEDIA_BIN_DIR', '')))
  [IO.File]::WriteAllBytes((Join-Path $dir 'CoreVideoPro.MediaCore.dll'), [byte[]](@(0x4D) + [Text.Encoding]::Unicode.GetBytes(' COREVIDEO_MEDIA_BIN_DIR')))
  Assert (@(Test-DrillIsolationSupport -ShellDll $dll -MediaBin).Count -eq 0) 'the media bin override at an odd offset in MediaCore was refused'
}
Check 'fix round 2: the shell''s whole app folder is redirected, and the guard asserts it' {
  $out = Join-Path $temp 'drill-appdata'
  $iso = New-DrillIsolatedProfile -Out $out
  $ownerLocal = Join-Path $temp 'owner-local2'; $ownerRoaming = Join-Path $temp 'owner-roaming2'
  $env1 = Get-DrillLaunchEnvironment -Out $out -IsolatedProfile $iso
  Assert ($env1.COREVIDEO_APP_DATA_DIR -eq $iso.AppDataRoot) "app data dir is '$($env1.COREVIDEO_APP_DATA_DIR)'"
  Assert ($iso.AppDataRoot.StartsWith(([IO.Path]::GetFullPath($out) + '\'), [StringComparison]::OrdinalIgnoreCase)) 'app data root outside the evidence folder'
  Assert (-not $env1.Contains('COREVIDEO_ZOOM_TOKEN_PATH')) 'a local run names a token'
  foreach ($key in $env1.Keys) { Assert ($script:DrillLaunchEnvironmentNames -contains $key) "$key is not restored after the launch" }
  Assert (@(Test-DrillOwnerDataIsolation -Environment $env1 -Out $out -OwnerLocalAppData $ownerLocal -OwnerAppData $ownerRoaming).Count -eq 0) 'clean launch refused'
  $leak = Get-DrillLaunchEnvironment -Out $out -IsolatedProfile $iso; $leak.COREVIDEO_APP_DATA_DIR = Join-Path $ownerLocal 'CoreVideoPro'
  $p = @(Test-DrillOwnerDataIsolation -Environment $leak -Out $out -OwnerLocalAppData $ownerLocal -OwnerAppData $ownerRoaming)
  Assert (@($p | Where-Object { $_ -match 'COREVIDEO_APP_DATA_DIR' }).Count -eq 1) ($p -join '; ')
  $leak.Remove('COREVIDEO_APP_DATA_DIR')
  $p = @(Test-DrillOwnerDataIsolation -Environment $leak -Out $out -OwnerLocalAppData $ownerLocal -OwnerAppData $ownerRoaming)
  Assert (@($p | Where-Object { $_ -match '^COREVIDEO_APP_DATA_DIR is not set' }).Count -eq 1) ($p -join '; ')
}
Check 'fix round 3: a meeting run uses the drill''s own Zoom sign-in, never the owner''s; the guard refuses any owner token' {
  $out = Join-Path $temp 'drill-token'
  $iso = New-DrillIsolatedProfile -Out $out
  $ownerLocal = Join-Path $temp 'owner-local3'; $ownerRoaming = Join-Path $temp 'owner-roaming3'
  $credentials = Join-Path $temp 'drill-credentials'
  $token = Get-DrillZoomTokenPath -CredentialFolder $credentials
  Assert ($token -eq (Join-Path $credentials 'zoom-oauth.json')) $token
  Assert ($script:DrillZoomCredentialFolder -eq 'D:\CoreVideo-QA\drill-credentials') "default credential folder $($script:DrillZoomCredentialFolder)"
  $env1 = Get-DrillLaunchEnvironment -Out $out -IsolatedProfile $iso -ZoomTokenPath $token
  Assert ($env1.COREVIDEO_ZOOM_TOKEN_PATH -eq $token -and -not $env1.Contains('COREVIDEO_ZOOM_TOKEN_READ_ONLY')) 'drill token not set, or a read-only mode is still sent'
  Assert ($script:DrillLaunchEnvironmentNames -notcontains 'COREVIDEO_ZOOM_TOKEN_READ_ONLY') 'the read-only variable is still in the launch list'
  Assert (@(Test-DrillOwnerDataIsolation -Environment $env1 -Out $out -OwnerLocalAppData $ownerLocal -OwnerAppData $ownerRoaming).Count -eq 0) 'the drill''s own token was refused'
  foreach ($owned in @([IO.Path]::Combine($ownerLocal, 'CoreVideoPro', 'zoom-oauth.json'), [IO.Path]::Combine($ownerRoaming, 'tokens', 'zoom-oauth.json'))) {
    $bad = Get-DrillLaunchEnvironment -Out $out -IsolatedProfile $iso -ZoomTokenPath $owned
    $p = @(Test-DrillOwnerDataIsolation -Environment $bad -Out $out -OwnerLocalAppData $ownerLocal -OwnerAppData $ownerRoaming)
    Assert (@($p | Where-Object { $_ -match 'COREVIDEO_ZOOM_TOKEN_PATH' }).Count -eq 1) "an owner token ($owned) was accepted: $($p -join '; ')"
  }
  $relative = Get-DrillLaunchEnvironment -Out $out -IsolatedProfile $iso -ZoomTokenPath 'zoom-oauth.json'
  Assert (@(Test-DrillOwnerDataIsolation -Environment $relative -Out $out -OwnerLocalAppData $ownerLocal -OwnerAppData $ownerRoaming | Where-Object { $_ -match 'COREVIDEO_ZOOM_TOKEN_PATH' -and $_ -match 'absolute' }).Count -eq 1) 'a relative token path was accepted'
  Assert (-not (Get-Command Get-DrillOwnerZoomTokenPath -ErrorAction SilentlyContinue)) 'the owner-token helper still exists'
}
Check 'fix round 3: every override must be an absolute, non-blank path' {
  $out = Join-Path $temp 'drill-abs'
  $iso = New-DrillIsolatedProfile -Out $out
  foreach ($bad in '   ', 'relative\app', '\rooted-no-drive') {
    $e = Get-DrillLaunchEnvironment -Out $out -IsolatedProfile $iso; $e.COREVIDEO_APP_DATA_DIR = $bad
    $p = @(Test-DrillOwnerDataIsolation -Environment $e -Out $out -OwnerLocalAppData (Join-Path $temp 'ol') -OwnerAppData (Join-Path $temp 'or'))
    Assert (@($p | Where-Object { $_ -match '^COREVIDEO_APP_DATA_DIR' }).Count -ge 1) "'$bad' accepted: $($p -join '; ')"
  }
}
Check 'fix round 3: the drill''s sign-in is judged from its own file; missing, cleared or damaged means sign in again' {
  $dir = Join-Path $temp 'signin'; $null = New-Item -ItemType Directory -Path $dir -Force
  $file = Join-Path $dir 'zoom-oauth.json'
  Assert (-not (Test-DrillZoomSignIn -Path $file)) 'a missing file counted as signed in'
  [IO.File]::WriteAllText($file, '{}')   # what the app leaves after invalid_grant (ClearAsync)
  Assert (-not (Test-DrillZoomSignIn -Path $file)) 'a cleared file counted as signed in'
  [IO.File]::WriteAllText($file, 'not json')
  Assert (-not (Test-DrillZoomSignIn -Path $file)) 'a damaged file counted as signed in'
  [IO.File]::WriteAllText($file, '{"AccessToken":"dpapi:a","RefreshToken":"dpapi:r","ExpiresAt":1}')
  Assert (Test-DrillZoomSignIn -Path $file) 'a signed-in file was refused'
  Assert ((Get-DrillZoomSignInNeeded -Path $file) -eq $null) 'a signed-in file needs sign-in'
  Remove-Item $file
  $msg = Get-DrillZoomSignInNeeded -Path $file
  Assert ($msg -match '-SignInZoom' -and $msg -match [regex]::Escape($file)) "message: $msg"
}
Check 'fix round 3: the owner''s crashes listing is compared by metadata only; a change is reported, nothing deleted' {
  $crashes = Join-Path $temp 'owner-crashes'
  Assert (@(Get-DrillFolderListing -Path $crashes).Count -eq 0) 'a missing folder lists entries'
  $null = New-Item -ItemType Directory -Path $crashes -Force
  [IO.File]::WriteAllBytes((Join-Path $crashes 'old.dmp'), [byte[]](1..4))
  $before = @(Get-DrillFolderListing -Path $crashes)
  Assert (@(Compare-DrillFolderListing -Before $before -After @(Get-DrillFolderListing -Path $crashes)).Count -eq 0) 'an unchanged folder reported a change'
  [IO.File]::WriteAllBytes((Join-Path $crashes 'CoreVideoPro.WinUI.exe.1234.dmp'), [byte[]](1..8))
  $changes = @(Compare-DrillFolderListing -Before $before -After @(Get-DrillFolderListing -Path $crashes))
  Assert ($changes.Count -eq 1 -and $changes[0] -match '^added CoreVideoPro\.WinUI\.exe\.1234\.dmp') ($changes -join '; ')
  Assert (Test-Path (Join-Path $crashes 'CoreVideoPro.WinUI.exe.1234.dmp')) 'the new dump was deleted'
  Assert ((Get-DrillOwnerCrashFolder -OwnerLocalAppData 'C:\Users\x\AppData\Local') -eq 'C:\Users\x\AppData\Local\CoreVideoPro\crashes') 'owner crash folder path'
}
Check 'fix round 3: the shell must know the app-folder override, and the token override for a meeting run' {
  $dir = Join-Path $temp 'install2'; $null = New-Item -ItemType Directory -Path $dir -Force
  $dll = Join-Path $dir 'CoreVideoPro.WinUI.dll'
  $old = @($script:DrillIsolationVariables | Where-Object { $_ -ne 'COREVIDEO_APP_DATA_DIR' }) -join ' '
  [IO.File]::WriteAllBytes($dll, [Text.Encoding]::Unicode.GetBytes("MZ $old"))
  Assert ((@(Test-DrillIsolationSupport -ShellDll $dll) -join ',') -eq 'COREVIDEO_APP_DATA_DIR') 'a shell without the app-folder override was accepted'
  [IO.File]::WriteAllBytes((Join-Path $dir 'CoreVideoPro.MediaCore.dll'), [Text.Encoding]::Unicode.GetBytes('COREVIDEO_APP_DATA_DIR'))
  Assert (@(Test-DrillIsolationSupport -ShellDll $dll).Count -eq 0) 'the override in MediaCore was not found'
  Assert ((@(Test-DrillIsolationSupport -ShellDll $dll -ZoomToken) -join ',') -eq 'COREVIDEO_ZOOM_TOKEN_PATH,COREVIDEO_OUTPUTS_DRILL') 'a meeting run without the token override (or, fix round 4, the drill marker) was accepted'
}
Check 'fix round 4: only the drill''s launch carries COREVIDEO_OUTPUTS_DRILL=1, restored after the launch' {
  $out = Join-Path $temp 'drill-marker'
  $iso = New-DrillIsolatedProfile -Out $out
  $e = Get-DrillLaunchEnvironment -Out $out -IsolatedProfile $iso
  Assert ($e.COREVIDEO_OUTPUTS_DRILL -eq '1') 'the drill launch does not raise the drill variable'
  Assert ($script:DrillLaunchEnvironmentNames -contains 'COREVIDEO_OUTPUTS_DRILL') 'the drill variable is not restored after the launch'
  Assert ($script:DrillZoomTokenVariables -contains 'COREVIDEO_OUTPUTS_DRILL') 'a meeting or sign-in run does not require a shell that knows the drill variable'
}
Check 'fix round 4: -SignInZoom proves THIS run saved the token (unchanged file fails)' {
  $dir = Join-Path $temp 'signin4'; $null = New-Item -ItemType Directory -Path $dir -Force
  $file = Join-Path $dir 'zoom-oauth.json'
  $missing = Get-DrillFileStamp -Path $file
  Assert ($missing -eq 'missing') "stamp of a missing file: $missing"
  [IO.File]::WriteAllText($file, '{"AccessToken":"dpapi:a","RefreshToken":"dpapi:r1","ExpiresAt":1}')
  Assert (Test-DrillZoomSignInSaved -Path $file -Before $missing) 'a new sign-in was refused'
  $before = Get-DrillFileStamp -Path $file
  Assert (-not (Test-DrillZoomSignInSaved -Path $file -Before $before)) 'an untouched old sign-in counted as saved by this run'
  Start-Sleep -Milliseconds 20
  [IO.File]::WriteAllText($file, '{"AccessToken":"dpapi:b","RefreshToken":"dpapi:r2","ExpiresAt":2}')
  Assert (Test-DrillZoomSignInSaved -Path $file -Before $before) 'a re-sign-in over an old file was refused'
  $before = Get-DrillFileStamp -Path $file
  [IO.File]::WriteAllText($file, '{}')
  Assert (-not (Test-DrillZoomSignInSaved -Path $file -Before $before)) 'a changed but signed-out file counted as saved'
}
Check 'fix round 4: crash and WerFault wording is honest; the after-listing records whether the app had exited' {
  $docs = [IO.File]::ReadAllText((Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) 'docs\qa\outputs-drill.md'))
  $lib = [IO.File]::ReadAllText((Join-Path $PSScriptRoot 'outputs-drill-lib.ps1'))
  $drillText = [IO.File]::ReadAllText((Join-Path $PSScriptRoot 'outputs-drill.ps1'))
  Assert ($docs -notmatch 'which WerFault expands in the user''s own environment, not the') 'the docs state the WerFault expansion as fact'
  Assert ($lib -notmatch 'expanded by WerFault, not by the drill''s launch') 'the lib states the WerFault expansion as fact'
  Assert ($drillText -match 'appExited') 'ownerCrashCheck does not record whether the app had exited'
}
Check 'fix round 5: the -SignInZoom failure names both logs, the isolated app''s and the browser-launched copy''s' {
  $drillText = [IO.File]::ReadAllText((Join-Path $PSScriptRoot 'outputs-drill.ps1'))
  $line = @($drillText -split "`n" | Where-Object { $_ -match 'This run did not save a Zoom sign-in' })
  Assert ($line.Count -eq 1) 'the sign-in failure message is missing'
  Assert ($line[0] -match 'CoreVideoPro-drill-signin-callback' -and $line[0] -match 'LocalAppData') "the message does not name both logs: $($line[0])"
}
Check 'the drill never names a file in the owner''s CoreVideoPro folder' {
  foreach ($file in 'outputs-drill.ps1', 'outputs-drill-lib.ps1') {
    $text = [IO.File]::ReadAllText((Join-Path $PSScriptRoot $file))
    $code = ($text -split "`n" | Where-Object { $_.TrimStart() -notmatch '^#' }) -join "`n"
    Assert ($code -notmatch '\$env:LOCALAPPDATA\s+''CoreVideoPro') "$file joins a path under the owner's %LOCALAPPDATA%\CoreVideoPro"
    Assert ($code -notmatch 'outputs-drill-backups|Backup-DrillPreferenceFiles|Restore-DrillPreferenceFiles|preferences-restore-pending') "$file still backs up or restores owner files"
  }
}
Check '-NoWebcam local plan: single-route intro scene with the motion clip, no screen, no ISO, reported not exercised' {
  $p = Get-DrillWorkloadPlan -WebcamSourceId '' -MediaSourceId $clipId
  Assert ($p.LocalOnly -and -not $p.WebcamExercised) 'plan still thinks the webcam is exercised'
  Assert ((($p.Assignments | ForEach-Object { "$($_.slot)=$($_.source)" }) -join ',') -eq "6=$clipId") 'assignments'
  # Not speaker-slides with a null route: the shell sends mode "none", the core
  # degrades Program and readiness never passes (2026-10-28 live run 2).
  Assert ($p.Scene -eq 'intro') "scene $($p.Scene)"
  Assert ($p.Routes -eq '{"intro-1":6}') $p.Routes
  Assert (($p.ProgramSourceIds -join '|') -eq $clipId) ($p.ProgramSourceIds -join '|')
  Assert (@($p.CaptureSourceIds).Count -eq 0) 'a screen is still captured'
  Assert (($p.ProgressSourceIds -join '|') -eq $clipId -and $p.MediaSourceId -eq $clipId) 'progress/media source'
  Assert ($p.Workload -match 'motion clip' -and $p.Workload -match 'no screen capture') $p.Workload
  Assert ($p.IsoSourceIds -is [array] -and $p.IsoSourceIds.Count -eq 0) 'a -NoWebcam local plan must have no ISO'
  Assert ($p.Workload -match 'webcam not exercised' -and $p.Workload -match 'no ISO') $p.Workload
  Assert (-not $p.EngineRequired) 'engine'
  $webcamPlan = Get-DrillWorkloadPlan -WebcamSourceId 'capture:f4978a7f6d614c0d'
  Assert ($null -eq $webcamPlan.MediaSourceId -and (($webcamPlan.ProgressSourceIds | Sort-Object) -join '|') -eq 'capture:f4978a7f6d614c0d|capture:screen:0') 'webcam plan progress sources changed'
  $json = [ordered]@{ program = $true; iso = @($p.IsoSourceIds) } | ConvertTo-Json -Compress
  Assert ($json.Contains('"iso":[]')) "drill.json would not carry an empty ISO array: $json"
}
Check 'planned scene is verified on the rail before cueing; a removed catalog scene is a named problem (#1070)' {
  $rail = @([pscustomobject]@{ id = 'interview'; name = 'Interview' }, [pscustomobject]@{ id = 'custom-1a2b3c4d'; name = 'Mine' })
  $p = @(Get-DrillSceneProblems -Scene 'intro' -Scenes $rail)
  Assert ($p.Count -eq 1 -and $p[0] -match "Scene 'intro' is not on the scene rail" -and $p[0] -match 'interview, custom-1a2b3c4d') ($p -join ';')
  Assert (@(Get-DrillSceneProblems -Scene 'interview' -Scenes $rail).Count -eq 0) 'present scene reported missing'
  Assert (@(Get-DrillSceneProblems -Scene 'speaker-slides' -Scenes @()).Count -eq 1) 'empty rail must be a problem'
  Assert ((Get-DrillSceneProblems -Scene 'speaker-slides' -Scenes $null) -match 'none listed') 'null rail text'
  # An install that predates scene.list answers HTTP 400 Unknown action: skip the check, not the run.
  Assert (Test-DrillUnknownActionError "scene.list {""action"":""scene.list"",""args"":[]} failed: HTTP 400: {""ok"":false,""error"":""Unknown action 'scene.list'.""}") 'unknown-action 400 not recognised'
  Assert (-not (Test-DrillUnknownActionError "scene.list failed: HTTP 422: {""ok"":false,""error"":""Unknown scene 'intro'.""}")) 'a 422 refusal must not be treated as unsupported'
  Assert (-not (Test-DrillUnknownActionError "scene.list failed: Unable to connect to the remote server")) 'a transport error must not be treated as unsupported'
  # The plan's scenes are the catalog ids the drill cues, so the check guards both modes.
  Assert ((Get-DrillWorkloadPlan -WebcamSourceId 'capture:f4978a7f6d614c0d').Scene -eq 'speaker-slides') 'webcam plan scene'
  Assert ((Get-DrillWorkloadPlan -WebcamSourceId '' -MediaSourceId $clipId).Scene -eq 'intro') 'no-webcam plan scene'
}
Check '-NoWebcam remote plan keeps the Zoom ISOs and drops only the webcam' {
  $p = Get-DrillWorkloadPlan -RemoteIds @('11', '22') -WebcamSourceId '' -MediaSourceId $clipId
  Assert ((($p.Assignments | ForEach-Object { "$($_.slot)=$($_.source)" }) -join ',') -eq "1=zoom:11,2=zoom:22,6=$clipId") 'slots'
  Assert (($p.IsoSourceIds -join '|') -eq 'zoom:11|zoom:22') 'iso'
  Assert ($p.EngineRequired -and -not $p.WebcamExercised) 'engine / exercised'
  Assert ($p.Scene -eq 'intro' -and $p.Routes -eq '{"intro-1":6}') "remote -NoWebcam scene/routes: $($p.Scene) $($p.Routes)"
  Assert ($p.Workload -match '2 remote Zoom feed\(s\)' -and $p.Workload -match 'webcam not exercised') $p.Workload
}
Check '-NoWebcam and -WebcamSourceId exclude each other; the plan with a webcam is unchanged' {
  Assert ((Test-DrillParameters -Seconds 60 -Out 'D:\x' -NoWebcam $true -MediaClip $PSCommandPath).Count -eq 0) 'NoWebcam with a clip refused'
  Assert ((Test-DrillParameters -Seconds 60 -Out 'D:\x' -NoWebcam $true -MediaClip $PSCommandPath -WebcamSourceId 'capture:f4978a7f6d614c0d').Count -eq 1) 'both accepted'
  $p = Get-DrillWorkloadPlan -WebcamSourceId 'capture:f4978a7f6d614c0d'
  Assert ($p.WebcamExercised -and $p.Scene -eq 'speaker-slides' -and $p.Routes -eq '{"speaker-slides-1":10,"speaker-slides-2":6}') 'webcam plan changed'
}
Check '-NoWebcam readiness and throughout judge the clip alone: live on Program and advancing; cued, ended or absent transports are not ready' {
  $noCam = Get-DrillWorkloadPlan -WebcamSourceId '' -MediaSourceId $clipId -RecordingFolder 'D:\CoreVideo-QA\drills\t\recordings'
  $envelope = New-Envelope -Media $clipId
  $envelope.snapshot.recording.streams = @($envelope.snapshot.recording.streams | Where-Object { $_.kind -ne 'iso' })
  $r = Test-DrillReadiness -Envelope $envelope -Plan $noCam
  Assert $r.Ready ("not ready: " + ($r.Reasons -join '; '))
  foreach ($case in @(@{ MediaState = 'cued' }, @{ MediaState = 'ended' }, @{ MediaOnProgram = $false }, @{ MediaFrames = 0 })) {
    $e = New-Envelope -Media $clipId @case
    $e.snapshot.recording.streams = @($e.snapshot.recording.streams | Where-Object { $_.kind -ne 'iso' })
    Assert (-not (Test-DrillReadiness -Envelope $e -Plan $noCam).Ready) ("ready with " + ($case.Keys -join ','))
  }
  $e = New-Envelope -Media $clipId; $e.snapshot.mediaSources = @()
  Assert (((Test-DrillReadiness -Envelope $e -Plan $noCam).Reasons -join ';') -match 'no transport row') 'missing transport row not named'
  Assert ((Test-DrillInvariant -Envelope (New-Envelope -Media $clipId -MediaState 'ended') -Plan $noCam -ExpectedEpoch 3) -match 'clip ended') 'ended clip did not break the run'
  Assert ($null -eq (Test-DrillInvariant -Envelope (New-Envelope -Media $clipId) -Plan $noCam -ExpectedEpoch 3)) 'live clip broke the run'
  $t = New-DrillThroughout -Plan $noCam; $progress = @{}
  for ($i = 0; $i -lt 5; $i++) { $null = Update-DrillThroughout -Throughout $t -Envelope (New-Envelope -Media $clipId -MediaFrames (100 + $i * 60)) -Plan $noCam -Progress $progress -ElapsedMs ($i * 1000) }
  Assert $t.sourceProgressThroughout 'clip progress failed'
  Assert $t.hardwareEncodersThroughout 'no ISO must not fail the hardware fact'
  foreach ($ms in 0, 1000, 2100) { $null = Update-DrillThroughout -Throughout $t -Envelope (New-Envelope -Media $clipId -MediaFrames 500) -Plan $noCam -Progress $progress -ElapsedMs (5000 + $ms) }
  Assert (-not $t.sourceProgressThroughout) 'a held clip (same frameId for 2 s) passed'
}
Check 'patch with no ISO source turns ISO recording off instead of arming an empty list' {
  $noIso = Join-Path $temp 'no-iso\production-output-preferences.json'
  $null = New-Item -ItemType Directory -Path (Split-Path $noIso) -Force
  [IO.File]::WriteAllText($noIso, $v14, [Text.UTF8Encoding]::new($false))
  $null = Set-DrillPreferences -Path $noIso -RecordingFolder 'D:\r' -IsoSourceIds @() -SrtPort 40000 -Stream
  $p = Get-Content $noIso -Raw -Encoding UTF8 | ConvertFrom-Json
  Assert ($p.IsoRecordingEnabled -eq $false) 'ISO armed with no sources'
  Assert (@($p.IsoRecordingSourceIds).Count -eq 0) 'ISO list not emptied'
  Assert ([IO.File]::ReadAllText($noIso) -match '"IsoRecordingSourceIds":\s*\[\s*\]') 'ISO list must stay a JSON array'
}

# ---------------------------------------------------------------- 2026-10-30: camera serving proof must serialize (live wedge)
Check 'camera serving proof from Get-Content lines serializes at depth 8 and names the serving pid' {
  $dll = 'C:\Program Files\Common Files\CoreVideoProCamera\abc\corevideo-virtualcam.dll'
  $serveLog = Join-Path $temp 'vcam-serve.log'
  @(
    '[07:27:11.244 pid=52512] Serving module path=' + $dll
    '[07:27:11.326 pid=37984] Serving module path=' + $dll
    '[07:27:49.617 pid=37984] [vcam-delivery-v2] stream=1 run=1 emitted=1 fresh=1 historyReads=0 contended=0'
    '[07:27:50.618 pid=52512] [vcam-delivery-v2] stream=2 run=1 emitted=61 fresh=61 historyReads=9 contended=0'
    '[07:27:50.618 pid=37984] [vcam-delivery-v2] stream=1 run=1 emitted=61 fresh=61 historyReads=12 contended=0'
    '[07:27:51.618 pid=37984] [vcam-delivery-v2] stream=1 run=1 emitted=121 fresh=121 historyReads=30 contended=0'
  ) | Set-Content -LiteralPath $serveLog -Encoding UTF8
  $lines = @(Get-Content -LiteralPath $serveLog -Tail 3000)   # carries PSDrive/PSProvider note properties, as in the drill
  $proof = Get-DrillCameraServingProof -ServeLines $lines -ExpectedDll $dll
  Assert ($null -ne $proof) 'proof not found'
  Assert ($proof.servingPid -eq 37984) "serving pid $($proof.servingPid)"
  Assert ($proof.historyLine -like '*historyReads=30*') "took the wrong history line: $($proof.historyLine)"
  $sw = [Diagnostics.Stopwatch]::StartNew()
  $json = $proof | ConvertTo-Json -Depth 8
  Assert ($sw.Elapsed.TotalSeconds -lt 5) "serialization took $($sw.Elapsed.TotalSeconds) s"
  Assert ($json -notmatch 'PSDrive|PSProvider|PSPath') 'provider note properties leaked into the JSON'
  Assert ((($json | ConvertFrom-Json).moduleLine) -eq ('[07:27:11.326 pid=37984] Serving module path=' + $dll)) 'module line'
  Assert ($null -eq (Get-DrillCameraServingProof -ServeLines $lines[0..3] -ExpectedDll $dll)) 'proof claimed before the serving pid showed retained reads'
  Assert ($null -eq (Get-DrillCameraServingProof -ServeLines @() -ExpectedDll $dll)) 'proof from no lines'
}

# ---------------------------------------------------------------- -GraphicsFtb (graphics 1.3.0 Task 6.5)
$ftbTemp = Join-Path ([IO.Path]::GetTempPath()) ('outputs-drill-ftb-test-' + [Guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path $ftbTemp
Check 'GraphicsFtb sets the graphics env only for the launch' {
  $names = $script:DrillLaunchEnvironmentNames
  $iso = [pscustomobject]@{ LocalAppData = 'D:\CoreVideo-QA\drills\t\profile\LocalAppData'; AppData = 'D:\CoreVideo-QA\drills\t\profile\RoamingAppData'
    BrowserProfile = 'D:\CoreVideo-QA\drills\t\profile\LocalAppData\CoreVideoPro\browser-host'; PreferencesFolder = 'D:\CoreVideo-QA\drills\t\profile\LocalAppData\CoreVideoPro'
    RosterFolder = 'D:\CoreVideo-QA\drills\t\profile\LocalAppData\CoreVideoPro'; MediaBinRoot = 'D:\CoreVideo-QA\drills\t\profile\LocalAppData\CoreVideoPro\media'
    SourcesWorkspacePath = 'D:\CoreVideo-QA\drills\t\profile\sw.json'; StudioLayoutPath = 'D:\CoreVideo-QA\drills\t\profile\sl.json'
    GraphicsDocument = 'D:\CoreVideo-QA\drills\t\profile\LocalAppData\CoreVideoPro\graphics\default.json'; GraphicsAssetRoot = 'D:\CoreVideo-QA\drills\t\profile\LocalAppData\CoreVideoPro\graphics\assets' }
  $plain = Get-DrillLaunchEnvironment -Out 'D:\CoreVideo-QA\drills\t' -IsolatedProfile $iso
  Assert ($plain.COREVIDEO_GRAPHICS_DOCUMENT_PATH -eq $iso.GraphicsDocument -and $plain.COREVIDEO_GRAPHICS_ASSET_ROOT -eq $iso.GraphicsAssetRoot) 'a plain launch does not use the isolated graphics document'
  Assert ($plain.COREVIDEO_QA_PROGRAM_COUNTER -eq '1' -and $plain.COREVIDEO_DELIVERY_TRACE_PATH -eq 'D:\CoreVideo-QA\drills\t\arrival-trace.bin') 'QA counters lost'
  $ftb = Get-DrillLaunchEnvironment -Out 'D:\CoreVideo-QA\drills\t' -IsolatedProfile $iso -GraphicsFtb -ProbeMaxSessions 8
  Assert ($ftb.COREVIDEO_GRAPHICS_DOCUMENT_PATH -eq 'D:\CoreVideo-QA\drills\t\graphics\drill-show.json') $ftb.COREVIDEO_GRAPHICS_DOCUMENT_PATH
  Assert ($ftb.COREVIDEO_GRAPHICS_ASSET_ROOT -eq 'D:\CoreVideo-QA\drills\t\graphics\assets') $ftb.COREVIDEO_GRAPHICS_ASSET_ROOT
  Assert ($ftb.COREVIDEO_ENCODER_PROBE_MAX_SESSIONS -eq '8') 'probe sessions'
  foreach ($key in $ftb.Keys) { Assert ($names -contains $key) "$key is not restored after the launch" }
  $saved = @{}; foreach ($n in $names) { $saved[$n] = [Environment]::GetEnvironmentVariable($n, 'Process') }
  try {
    [Environment]::SetEnvironmentVariable('COREVIDEO_GRAPHICS_DOCUMENT_PATH', 'C:\owner\graphics\default.json', 'Process')
    [Environment]::SetEnvironmentVariable('COREVIDEO_GRAPHICS_ASSET_ROOT', $null, 'Process')
    $seen = Invoke-DrillWithEnvironment -Names $names -Values $ftb -Action {
      [ordered]@{ doc = $env:COREVIDEO_GRAPHICS_DOCUMENT_PATH; assets = $env:COREVIDEO_GRAPHICS_ASSET_ROOT; counter = $env:COREVIDEO_QA_PROGRAM_COUNTER }
    }
    Assert ($seen.doc -eq $ftb.COREVIDEO_GRAPHICS_DOCUMENT_PATH -and $seen.assets -eq $ftb.COREVIDEO_GRAPHICS_ASSET_ROOT -and $seen.counter -eq '1') "launch saw $($seen.doc) / $($seen.assets)"
    Assert ($env:COREVIDEO_GRAPHICS_DOCUMENT_PATH -eq 'C:\owner\graphics\default.json') 'document path not restored after the launch'
    Assert ($null -eq [Environment]::GetEnvironmentVariable('COREVIDEO_GRAPHICS_ASSET_ROOT', 'Process')) 'asset root left set after the launch'
    Assert ($null -eq [Environment]::GetEnvironmentVariable('COREVIDEO_QA_PROGRAM_COUNTER', 'Process') -or $saved['COREVIDEO_QA_PROGRAM_COUNTER']) 'QA counter leaked'
    $inherited = Invoke-DrillWithEnvironment -Names $names -Values $plain -Action { $env:COREVIDEO_GRAPHICS_DOCUMENT_PATH }
    Assert ($inherited -eq $iso.GraphicsDocument) 'a plain launch inherited the outer graphics document path'
    $ownerLocal = $env:LOCALAPPDATA
    $seenLocal = Invoke-DrillWithEnvironment -Names $names -Values $plain -Action { $env:LOCALAPPDATA }
    Assert ($seenLocal -eq $iso.LocalAppData -and $env:LOCALAPPDATA -eq $ownerLocal) 'LOCALAPPDATA not redirected for the launch only'
    $threw = $false
    try { Invoke-DrillWithEnvironment -Names $names -Values $ftb -Action { throw 'launch failed' } } catch { $threw = $true }
    Assert ($threw -and $env:COREVIDEO_GRAPHICS_DOCUMENT_PATH -eq 'C:\owner\graphics\default.json') 'not restored after a failed launch'
    $refused = $false
    try { Invoke-DrillWithEnvironment -Names @('A') -Values ([ordered]@{ B = '1' }) -Action { } } catch { $refused = $true }
    Assert $refused 'a variable outside the restore list was accepted'
  } finally { foreach ($n in $names) { [Environment]::SetEnvironmentVariable($n, $saved[$n], 'Process') } }
}
Check 'GraphicsFtb needs 120 s or more and puts NDI in the plan' {
  Assert ((Test-DrillParameters -Seconds 119 -Out 'D:\x' -GraphicsFtb $true).Count -eq 1) '119 accepted'
  Assert ((Test-DrillParameters -Seconds 120 -Out 'D:\x' -GraphicsFtb $true).Count -eq 0) '120 refused'
  Assert ((Test-DrillParameters -Seconds 60 -Out 'D:\x').Count -eq 0) 'plain 60 refused'
  $p = Get-DrillWorkloadPlan -WebcamSourceId 'capture:f4978a7f6d614c0d' -GraphicsFtb $true
  Assert ($p.Ndi -and (($p.NdiDestinations -join '|') -eq 'ndi|ndi-graphics')) 'NDI not in the plan'
  $q = Get-DrillWorkloadPlan -WebcamSourceId 'capture:f4978a7f6d614c0d'
  Assert (-not $q.Ndi -and @($q.NdiDestinations | Where-Object { $_ }).Count -eq 0) 'NDI in a plain plan'
}
Check 'GraphicsFtb show document: Title row on the news-signal lower third and a Tile names row' {
  $path = Join-Path $ftbTemp 'ftb\graphics\drill-show.json'
  Write-DrillJsonFile -Path $path -Value (New-DrillGraphicsShow -TitleTemplateVersion 1)
  $bytes = [IO.File]::ReadAllBytes($path)
  Assert (-not ($bytes[0] -eq 0xEF -and $bytes[1] -eq 0xBB)) 'BOM written'
  $doc = [IO.File]::ReadAllText($path) | ConvertFrom-Json
  Assert ($doc.schemaVersion -eq 3 -and $doc.showId -eq 'outputs-drill') 'schema/showId'
  Assert ((@($doc.playlist | ForEach-Object { $_.id }) -join '|') -eq 'drill-title|drill-tile-names') 'rows'
  $title = $doc.playlist[0]
  Assert ($title.kind -eq 'title' -and $title.templateId -eq 'news-signal-lower-third' -and $title.templateVersion -eq 1 -and $title.fields.name -eq 'Outputs drill') 'title row'
  Assert ($doc.playlist[1].kind -eq 'tileNames' -and $null -eq $doc.playlist[1].PSObject.Properties['sceneTies']) 'tile names row (no scene tie)'
  Assert ([IO.File]::ReadAllText($path) -match '"cues":\s*\[\s*\]' -and [IO.File]::ReadAllText($path) -match '"variants":\s*\[\s*\]') 'empty lists must stay JSON arrays'
  Assert ($doc.soloNamesMigrated2 -and $doc.tileNamesMigrated) 'migration flags'
}
Check 'graphic box from the installed template follows the core placement rule' {
  $repoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
  $t = Read-DrillTitleTemplate (Join-Path $repoRoot 'native\resources\graphics-packs\news-signal\templates\lower-third.json')
  Assert ($t.TemplateVersion -ge 1 -and $t.Anchor -eq 'lower-left') "template $($t.TemplateVersion) $($t.Anchor)"
  $box = Get-DrillGraphicBox -Template $t -Width 1920 -Height 1080
  Assert ((($box.x, $box.y, $box.width, $box.height) -join ',') -eq '96,920,1080,96') (($box.Values) -join ',')
  $uhd = Get-DrillGraphicBox -Template $t -Width 3840 -Height 2160
  Assert ((($uhd.x, $uhd.y, $uhd.width, $uhd.height) -join ',') -eq '192,1840,2160,192') (($uhd.Values) -join ',')
  $right = [pscustomobject]@{ BoundsWidth = 192; BoundsHeight = 192; Anchor = 'upper-right'; X = -64; Y = 48; Scale = 1 }
  $bug = Get-DrillGraphicBox -Template $right -Width 1920 -Height 1080
  Assert ((($bug.x, $bug.y, $bug.width, $bug.height) -join ',') -eq '1664,48,192,192') (($bug.Values) -join ',')
  $missing = $false; try { $null = Read-DrillTitleTemplate (Join-Path $ftbTemp 'no-pack.json') } catch { $missing = $_.Exception.Message -match 'packs' }
  Assert $missing 'a missing pack template was not refused by name'
}
function New-FtbActions {
  @{
    show   = @{ utc = '2026-12-02T10:00:10.000Z'; frameBefore = 1000; firstDrawFrame = 1006 }
    ftbOn  = @{ utc = '2026-12-02T10:00:40.000Z'; frameBefore = 2800; seenFrame = 2812; seenOpacity = 0.5; oneFrame = 2825 }
    ftbOff = @{ utc = '2026-12-02T10:01:10.000Z'; frameBefore = 4600; seenFrame = 4610; seenOpacity = 0.6 }
    hide   = @{ utc = '2026-12-02T10:01:40.000Z'; frameBefore = 6400; goneFrame = 6420 }
  }
}
$ftbBox = [ordered]@{ x = 96; y = 920; width = 1080; height = 96 }
Check 'GraphicsFtb timeline writes intervals.json with frame numbers' {
  $doc = New-DrillFtbIntervals -Actions (New-FtbActions) -Fps 60 -Bounds $ftbBox -Outputs @('Program recording', 'NDI Program', 'NDI key')
  Assert (@($doc.planProblems).Count -eq 0) ('plan problems: ' + (@($doc.planProblems) -join '; '))
  $show = 1005.5 / 60; $on = 2801.5 / 60; $off = 4600.5 / 60; $hide = 6400.5 / 60
  $near = { param($a, $b) [Math]::Abs([double]$a - [double]$b) -lt 1e-6 }
  Assert (@($doc.graphicOn).Count -eq 2) 'two graphic-on windows'
  Assert ((& $near $doc.graphicOn[0].start $show) -and (& $near $doc.graphicOn[0].end $on)) 'graphic-on 1'
  Assert ((& $near $doc.graphicOn[1].start $off) -and (& $near $doc.graphicOn[1].end $hide)) 'graphic-on 2'
  Assert ($doc.graphicOn[0].bounds.y -eq 920) 'bounds'
  # Steady: 300 ms after the frame where opacity read 1 (2825) plus the 4-frame margin, to the frame before FTB off.
  Assert (@($doc.ftbSteady).Count -eq 1 -and (& $near $doc.ftbSteady[0].start (2829.5 / 60 + 0.3)) -and (& $near $doc.ftbSteady[0].end $off)) "steady $($doc.ftbSteady[0].start)..$($doc.ftbSteady[0].end)"
  Assert ((@($doc.edges | ForEach-Object { $_.kind }) -join '|') -eq 'show|ftbOn|ftbOff|hide') 'edges'
  Assert (@($doc.transitions | Where-Object { [Math]::Abs(($_.end - $_.start) - 0.5) -gt 1e-6 }).Count -eq 0) 'every transition is 0.5 s'
  Assert ($doc.actions.ftbOn.frameBefore -eq 2800 -and $doc.actions.show.utc -eq '2026-12-02T10:00:10.000Z' -and $doc.actions.hide.goneFrame -eq 6420) 'actions keep wall time and frame numbers'
  Assert ((@($doc.outputs | ForEach-Object { "$($_.name)=$($_.fps)" }) -join '|') -eq 'Program recording=60/1|NDI Program=60/1|NDI key=60/1') 'outputs fps'
  $path = Join-Path $ftbTemp 'ftb\graphics\intervals.json'
  Write-DrillJsonFile -Path $path -Value $doc
  if (-not $SkipPython) {
    $python = (Get-Command python -ErrorAction Stop).Source
    $verdictScript = (Join-Path $PSScriptRoot 'graphics-ftb-verdict.py').Replace('\', '/')
    $code = "import importlib.util,json,sys;s=importlib.util.spec_from_file_location('v',r'$verdictScript');m=importlib.util.module_from_spec(s);s.loader.exec_module(m);" +
            "p=m.parse_intervals(json.load(open(sys.argv[1],encoding='utf-8')));print(json.dumps([p['transitionSeconds'],len(p['ftbSteady']),len(p['graphicOn']),str(p['fps']['NDI key'])]))"
    $out = & $python -c $code $path
    Assert ($LASTEXITCODE -eq 0) "graphics-ftb-verdict.py refused the drill's intervals.json: $out"
    Assert (([string]$out).Trim() -eq '[2.0, 1, 2, "60"]') "verdict parse (transition s, steady, graphic-on, key fps): $out"
  }
}
Check 'GraphicsFtb Hide edge sits at the last on-air snapshot when the action lands late (#1689)' {
  # The drill read frame 6400 before the request; the title was still on air (not exiting) at
  # snapshot frame 6436 and gone by 6456: the edge moves to 6436.5, and the exit fits its 0.5 s.
  $a = New-FtbActions; $a.hide.lastOnAirFrame = 6436; $a.hide.goneFrame = 6456
  $doc = New-DrillFtbIntervals -Actions $a -Fps 60 -Bounds $ftbBox
  $hideEdge = @($doc.edges | Where-Object { $_.kind -eq 'hide' })[0].at
  Assert ([Math]::Abs($hideEdge - [Math]::Round(6436.5 / 60, 6)) -lt 1e-6) "hide edge at the last on-air snapshot: $hideEdge"
  Assert (@($doc.planProblems | Where-Object { $_ -match 'exit may outlast' }).Count -eq 0) 'a late Hide that fits is not a plan problem'
  Assert ([Math]::Abs(@($doc.graphicOn)[-1].end - $hideEdge) -lt 1e-6) 'the graphic-on window runs to the Hide edge'
  # Without that frame (or an earlier one), the edge stays at frameBefore and a slow exit is reported.
  $a = New-FtbActions; $a.hide.lastOnAirFrame = 6390; $a.hide.goneFrame = 6456
  Assert (@((New-DrillFtbIntervals -Actions $a -Fps 60 -Bounds $ftbBox).planProblems) -match 'exit may outlast') 'an earlier on-air frame does not move the edge'
}
Check 'GraphicsFtb Hide transition is sized from the title''s published exit (option 1)' {
  # programExitMs 750: the Hide transition is 0.75 s + 0.25 s margin = 1.0 s and carries the exit;
  # an exit gone by frame 6456 (+4 margin) fits it, so it is not a plan problem.
  $a = New-FtbActions; $a.hide.exitMs = 750; $a.hide.goneFrame = 6456
  $doc = New-DrillFtbIntervals -Actions $a -Fps 60 -Bounds $ftbBox
  $hideEdge = @($doc.edges | Where-Object { $_.kind -eq 'hide' })[0].at
  $t = @($doc.transitions | Where-Object { [Math]::Abs($_.start - $hideEdge) -lt 1e-6 })[0]
  Assert ([Math]::Abs(($t.end - $t.start) - 1.0) -lt 1e-6 -and $t.publishedExitMs -eq 750) "hide transition from the published exit: $($t | ConvertTo-Json -Compress)"
  Assert (@($doc.planProblems | Where-Object { $_ -match 'exit may outlast' }).Count -eq 0) 'a published exit that fits is not a plan problem'
  Assert (@($doc.transitions | Where-Object { $null -ne $_['publishedExitMs'] }).Count -eq 1) 'only the Hide transition carries the exit'
  # Gone later than the published exit plus its margin: a plan problem naming the published exit.
  $a = New-FtbActions; $a.hide.exitMs = 750; $a.hide.goneFrame = 6470
  Assert (@((New-DrillFtbIntervals -Actions $a -Fps 60 -Bounds $ftbBox).planProblems) -match 'published 750 ms exit') 'an exit past its published length is reported'
  # Review of #1703: an exit over the 2 s drill cap is a plan problem on the Hide alone, never clamped
  # and never passed on: the Hide keeps the fixed cap with no publishedExitMs, every other window stays.
  $a = New-FtbActions; $a.hide.exitMs = 3000
  $doc = New-DrillFtbIntervals -Actions $a -Fps 60 -Bounds $ftbBox
  Assert (@($doc.planProblems) -match 'published exit 3000 ms exceeds the 2 s drill cap') "over-cap exit reported: $(@($doc.planProblems) -join '; ')"
  Assert (@($doc.transitions | Where-Object { $null -ne $_['publishedExitMs'] }).Count -eq 0) 'an over-cap exit is never passed to the verdict'
  $t = @($doc.transitions)[-1]
  Assert ([Math]::Abs(($t.end - $t.start) - 0.5) -lt 1e-6) 'the Hide keeps the fixed cap'
  Assert (@($doc.graphicOn).Count -eq 2 -and @($doc.ftbSteady).Count -eq 1 -and @($doc.transitions).Count -eq 4) 'every other window is still planned'
  # A 2000 ms exit is the full exit plus the margin (2.25 s), not clamped.
  $a = New-FtbActions; $a.hide.exitMs = 2000; $a.hide.goneFrame = 6450
  $t = @((New-DrillFtbIntervals -Actions $a -Fps 60 -Bounds $ftbBox).transitions)[-1]
  Assert ([Math]::Abs(($t.end - $t.start) - 2.25) -lt 1e-6 -and $t.publishedExitMs -eq 2000) "2000 ms exit window: $($t | ConvertTo-Json -Compress)"
  # Review of #1703: the core's exit start frame anchors the Hide edge (the request's round trip is
  # not in the window); the window is the published exit plus 0.25 s from there.
  $a = New-FtbActions; $a.hide.exitMs = 313.333; $a.hide.exitStartFrame = 6424; $a.hide.goneFrame = 6445
  $doc = New-DrillFtbIntervals -Actions $a -Fps 60 -Bounds $ftbBox
  $hideEdge = @($doc.edges | Where-Object { $_.kind -eq 'hide' })[0].at
  Assert ([Math]::Abs($hideEdge - [Math]::Round(6423.5 / 60, 6)) -lt 1e-6) "hide edge at the exit start frame: $hideEdge"
  $t = @($doc.transitions)[-1]
  Assert ([Math]::Abs($t.start - $hideEdge) -lt 1e-6 -and [Math]::Abs(($t.end - $t.start) - 0.563333) -lt 1e-5) "window from the exit start: $($t | ConvertTo-Json -Compress)"
  Assert (@($doc.planProblems | Where-Object { $_ -match 'Hide' }).Count -eq 0) 'an exit inside its window is not a plan problem'
  Assert ([Math]::Abs(@($doc.graphicOn)[-1].end - $hideEdge) -lt 1e-6) 'the graphic-on window runs to the exit start'
  $a = New-FtbActions; $a.hide.exitMs = 313.333; $a.hide.exitStartFrame = 6400; $a.hide.goneFrame = 6445
  Assert (@((New-DrillFtbIntervals -Actions $a -Fps 60 -Bounds $ftbBox).planProblems) -match 'exit start frame 6400 is not after') 'an exit start at or before the Hide is refused'
  # A tiny published exit keeps the fixed 0.5 s floor; nothing published keeps the fixed cap.
  $a = New-FtbActions; $a.hide.exitMs = 100
  $t = @((New-DrillFtbIntervals -Actions $a -Fps 60 -Bounds $ftbBox).transitions)[-1]
  Assert ([Math]::Abs(($t.end - $t.start) - 0.5) -lt 1e-6) 'never shorter than the fixed cap'
}
Check 'GraphicsFtb FTB on/off edges sit on the core''s change frame (#1703 review)' {
  # The drill read frame 2800 / 4600 before the requests from a stale snapshot; the core rendered the
  # changes first on frames 2826 and 4627: the edges sit there, and nothing is a plan problem.
  $a = New-FtbActions; $a.ftbOn.changeFrame = 2826; $a.ftbOff.changeFrame = 4627
  $doc = New-DrillFtbIntervals -Actions $a -Fps 60 -Bounds $ftbBox
  $on = @($doc.edges | Where-Object { $_.kind -eq 'ftbOn' })[0].at; $off = @($doc.edges | Where-Object { $_.kind -eq 'ftbOff' })[0].at
  Assert ([Math]::Abs($on - [Math]::Round(2825.5 / 60, 6)) -lt 1e-6) "ftbOn edge at the change frame: $on"
  Assert ([Math]::Abs($off - [Math]::Round(4626.5 / 60, 6)) -lt 1e-6) "ftbOff edge at the change frame: $off"
  $steady = @($doc.ftbSteady)[0]
  Assert ([Math]::Abs($steady.start - [Math]::Round((2826 + 18 + 1 + 0.5) / 60 + 0.3, 6)) -lt 1e-6 -and [Math]::Abs($steady.end - $off) -lt 1e-6) "steady from black to the off edge: $($steady | ConvertTo-Json -Compress)"
  Assert (@($doc.planProblems | Where-Object { $_ -match 'FTB' }).Count -eq 0) "no FTB plan problem: $(@($doc.planProblems) -join '; ')"
  # A change frame at or before the request disagrees with the frame numbers: a plan problem.
  $a = New-FtbActions; $a.ftbOff.changeFrame = 4500
  Assert (@((New-DrillFtbIntervals -Actions $a -Fps 60 -Bounds $ftbBox).planProblems) -match 'FTB off: change frame 4500 is not after') 'an off change before the request is refused'
}
Check 'GraphicsFtb plan problems hold the key, never PASS it' {
  $a = New-FtbActions; $a.hide.goneFrame = 6440
  Assert (@((New-DrillFtbIntervals -Actions $a -Fps 60 -Bounds $ftbBox).planProblems) -match 'exit may outlast') 'slow exit not reported'
  $a = New-FtbActions; $a.ftbOn.Remove('seenFrame'); $a.ftbOn.Remove('seenOpacity'); $a.ftbOn.oneFrame = 2830
  Assert (@((New-DrillFtbIntervals -Actions $a -Fps 60 -Bounds $ftbBox).planProblems) -match 'fade may outlast') 'unproven fade not reported'
  $a = New-FtbActions; $a.ftbOn.Remove('oneFrame')
  $doc = New-DrillFtbIntervals -Actions $a -Fps 60 -Bounds $ftbBox
  Assert (@($doc.ftbSteady).Count -eq 0 -and (@($doc.planProblems) -match 'never read 1')) 'steady window without opacity 1'
  $a = New-FtbActions; $a.show.firstDrawFrame = 990
  $doc = New-DrillFtbIntervals -Actions $a -Fps 60 -Bounds $ftbBox
  Assert (@($doc.graphicOn).Count -eq 1 -and (@($doc.planProblems) -match 'frame numbers disagree')) 'first draw before the Show accepted'
  $a = New-FtbActions; $a.ftbOff.seenOpacity = 1.0; $a.ftbOff.seenFrame = 4640
  Assert (@((New-DrillFtbIntervals -Actions $a -Fps 60 -Bounds $ftbBox).planProblems) -match 'stay black') 'late fade back not reported'
  $a = New-FtbActions; $a.Remove('hide')
  $doc = New-DrillFtbIntervals -Actions $a -Fps 60 -Bounds $ftbBox
  Assert (@($doc.graphicOn).Count -eq 1 -and (@($doc.planProblems) -match 'Hide: not performed')) 'missing hide'
}
Check 'NDI source names: exact host match, NetBIOS prefix, otherwise refused' {
  Assert ((Select-DrillNdiSourceName -Found @('OTHER (Program)', 'STUDIO-PC (Program)') -ProgramName 'Program' -Machine 'studio-pc') -eq 'STUDIO-PC (Program)') 'exact'
  Assert ((Select-DrillNdiSourceName -Found @('STUDIO-WORKSTATION-01 (Program Graphics)') -ProgramName 'Program Graphics' -Machine 'STUDIO-WORKSTAT') -eq 'STUDIO-WORKSTATION-01 (Program Graphics)') 'netbios prefix'
  $refused = $false; try { $null = Select-DrillNdiSourceName -Found @('OTHER (Program)') -ProgramName 'Program' -Machine 'STUDIO-PC' } catch { $refused = $_.Exception.Message -match 'OTHER \(Program\)' }
  Assert $refused 'another machine''s source accepted'
  $s = [pscustomobject]@{ outputSenderSession = [pscustomobject]@{ senders = @([pscustomobject]@{ destination = 'ndi-graphics'; runtimeDetail = 'ndi connections=0 program="Program Graphics" groups="" instance=1 video=graphics-key-bgra-straight-alpha' }) } }
  Assert ((Get-DrillNdiProgramName $s 'ndi-graphics') -eq 'Program Graphics') 'program name from runtimeDetail'
  Assert ($null -eq (Get-DrillNdiProgramName $s 'ndi')) 'absent sender'
}
function Add-NdiSenders($Envelope, [string]$KeyStatus = 'live', [string]$ProgramVideo = 'program-nv12', [switch]$NoKey) {
  $e = $Envelope
  $e.snapshot.outputSenderSession.senders[0] | Add-Member -NotePropertyName status -NotePropertyValue 'live' -Force
  $e.snapshot.outputSenderSession.senders += [pscustomobject]@{ destination = 'ndi'; status = 'live'; framesSent = 900; retryCount = 0; fps = 60; runtimeDetail = "ndi program=""Program"" video=$ProgramVideo" }
  if (-not $NoKey) { $e.snapshot.outputSenderSession.senders += [pscustomobject]@{ destination = 'ndi-graphics'; status = $KeyStatus; framesSent = 900; retryCount = 0; fps = 60; runtimeDetail = 'ndi program="Program Graphics" video=graphics-key-bgra-straight-alpha' } }
  $e.snapshot.outputSenderSession.activeSenderCount = @($e.snapshot.outputSenderSession.senders).Count
  return $e
}
Check 'GraphicsFtb readiness: the stream is judged apart from the NDI senders, which must be live' {
  $ftbPlan = Get-DrillWorkloadPlan -WebcamSourceId 'capture:f4978a7f6d614c0d' -RecordingFolder 'D:\CoreVideo-QA\drills\t\recordings' -GraphicsFtb $true
  $r = Test-DrillReadiness -Envelope (Add-NdiSenders (New-Envelope)) -Plan $ftbPlan
  Assert $r.Ready ('not ready: ' + ($r.Reasons -join '; '))
  Assert (-not (Test-DrillReadiness -Envelope (Add-NdiSenders (New-Envelope)) -Plan $plan).Ready) 'a plain plan accepted three senders (its stream check changed)'
  foreach ($case in @(@{ KeyStatus = 'warning' }, @{ ProgramVideo = 'PREVIEW-THUMBNAIL' }, @{ NoKey = $true })) {
    $r = Test-DrillReadiness -Envelope (Add-NdiSenders (New-Envelope) @case) -Plan $ftbPlan
    Assert (-not $r.Ready -and ($r.Reasons -join ';') -match 'NDI') ("ready with " + ($case.Keys -join ','))
  }
  $slow = Add-NdiSenders (New-Envelope -Fps 50)
  Assert ((((Test-DrillReadiness -Envelope $slow -Plan $ftbPlan).Reasons) -join ';') -match 'stream fps 50') 'slow stream hidden behind NDI'
  $t = New-DrillThroughout -Plan $ftbPlan; $progress = @{}
  Assert ($t.Contains('ndiHealthyThroughout') -and -not (New-DrillThroughout -Plan $plan).Contains('ndiHealthyThroughout')) 'ndi flag presence'
  $null = Update-DrillThroughout -Throughout $t -Envelope (Add-NdiSenders (New-Envelope) -KeyStatus 'failed') -Plan $ftbPlan -Progress $progress -ElapsedMs 0
  Assert (-not $t.ndiHealthyThroughout -and $t.streamHealthyThroughout) 'a failed key sender did not fail ndiHealthyThroughout alone'
}
Check 'GraphicsFtb finds the drill graphics in the snapshot' {
  $s = [pscustomobject]@{ graphics = [pscustomobject]@{ instances = @(
        [pscustomobject]@{ instanceId = 'playlist-drill-title'; programRevision = 3; visibility = 'on-air'; firstDrawSubmittedFrame = 1006 },
        [pscustomobject]@{ instanceId = 'playlist-drill-tile-names'; programRevision = 0; visibility = 'hidden'; firstDrawSubmittedFrame = 0 }) } }
  $title = Get-DrillFtbInstance $s 'drill-title'
  Assert ($title.firstDrawSubmittedFrame -eq 1006 -and (Test-DrillFtbInstanceOnProgram $title)) 'title on Program'
  Assert (-not (Test-DrillFtbInstanceOnProgram (Get-DrillFtbInstance $s 'drill-tile-names'))) 'hidden tile names on Program'
  Assert (-not (Test-DrillFtbInstanceOnProgram (Get-DrillFtbInstance $s 'absent'))) 'absent row on Program'
}
Check 'GraphicsFtb vcam sample points: a 96-point grid in the title box, 256 in all, none in the counter rows' {
  $v = New-DrillVcamSamplePoints -Box $ftbBox
  $points = @($v.Points)
  Assert ($points.Count -eq 256) "$($points.Count) points (the receiver takes at most 256)"
  Assert ($v.InBox -ge 96) "in-box $($v.InBox)"   # the 96-point box grid, plus frame-grid points that land in the box
  Assert (@($points | Where-Object { $_[0] -lt 0 -or $_[0] -ge 1920 -or $_[1] -lt 32 -or $_[1] -ge 1048 }).Count -eq 0) 'a point off the frame or in the counter rows'
  Assert (@($points | ForEach-Object { "$($_[0]),$($_[1])" } | Select-Object -Unique).Count -eq 256) 'duplicate points'
  $first = $points[0]
  Assert ($first[0] -ge 96 -and $first[0] -lt 1176 -and $first[1] -ge 920 -and $first[1] -lt 1016) "box grid first: $($first -join ',')"
  $file = Join-Path $ftbTemp 'os-camera\picture-points.txt'
  Write-DrillVcamSamplePoints -Path $file -Points $points
  $bytes = [IO.File]::ReadAllBytes($file)
  Assert ($bytes[0] -ne 0xEF) 'BOM in the points file'
  $lines = @([IO.File]::ReadAllLines($file))
  Assert ($lines.Count -eq 256 -and $lines[0] -eq "$($first[0]) $($first[1])") "points file: $($lines[0])"
  $json = Join-Path $ftbTemp 'graphics\vcam-sampling.json'
  Write-DrillJsonFile -Path $json -Value ([ordered]@{ box = $ftbBox; points = $points })
  $back = [IO.File]::ReadAllText($json) | ConvertFrom-Json
  Assert (@($back.points).Count -eq 256 -and @($back.points[0]).Count -eq 2) 'points must stay [x, y] pairs in JSON'
}
Check 'GraphicsFtb receiver coverage: a slow NDI setup is refused before any graphics action' {
  $t0 = [DateTime]::new(2026, 12, 2, 10, 0, 0, [DateTimeKind]::Utc)
  $ndi = Get-DrillNdiCaptureSeconds -Seconds 120
  $receivers = { param([DateTime]$CollectionStart, [DateTime]$CameraStart)
    @([pscustomobject]@{ Name = 'NDI program receiver'; StartedUtc = $t0; Seconds = $ndi },
      [pscustomobject]@{ Name = 'NDI key receiver'; StartedUtc = $t0.AddSeconds(1); Seconds = $ndi },
      [pscustomobject]@{ Name = 'OS camera receiver'; StartedUtc = $CameraStart; Seconds = 45 + 120 + 55 }) }
  # Worst case the allowance names: NDI first frames 40 s, then camera discovery 20 s and first frame 35 s.
  $collection = $t0.AddSeconds(95)
  $p = @(Get-DrillReceiverCoverageProblems -Receivers (& $receivers $collection $t0.AddSeconds(60)) -RequiredEndUtc (Get-DrillFtbTimelineEndUtc -CollectionStartUtc $collection) -Covering 'the graphics timeline')
  Assert ($p.Count -eq 0) ('worst-case setup refused: ' + ($p -join '; '))
  # A slow NDI setup (find retries, a late first frame): the collection starts 200 s after the captures.
  $slow = $t0.AddSeconds(200)
  $p = @(Get-DrillReceiverCoverageProblems -Receivers (& $receivers $slow $slow.AddSeconds(-35)) -RequiredEndUtc (Get-DrillFtbTimelineEndUtc -CollectionStartUtc $slow) -Covering 'the graphics timeline')
  Assert ($p.Count -eq 2 -and ($p -join ';') -match 'NDI program receiver' -and ($p -join ';') -match 'NDI key receiver' -and ($p -join ';') -notmatch 'OS camera') ('slow setup: ' + ($p -join '; '))
  Assert (($p -join ';') -match 'short of 10 s past the graphics timeline') $p[0]
  # The camera starts after the NDI setup, so its own 55 s tail still covers the measured interval end + 10 s ...
  $camera = @([pscustomobject]@{ Name = 'OS camera receiver'; StartedUtc = $slow.AddSeconds(-35); Seconds = 45 + 120 + 55 })
  Assert (@(Get-DrillReceiverCoverageProblems -Receivers $camera -RequiredEndUtc $slow.AddSeconds(45 + 120) -Covering 'the measured interval').Count -eq 0) 'camera refused'
  # ... and a camera started long before the collection (the old order: NDI setup after it) is refused.
  $early = @([pscustomobject]@{ Name = 'OS camera receiver'; StartedUtc = $slow.AddSeconds(-110); Seconds = 45 + 120 + 55 })
  Assert ((@(Get-DrillReceiverCoverageProblems -Receivers $early -RequiredEndUtc $slow.AddSeconds(45 + 120) -Covering 'the measured interval') -join ';') -match 'OS camera receiver') 'early camera accepted'
  # The drill starts the NDI captures before the camera receiver, and checks coverage before the collection loop.
  $drillText = [IO.File]::ReadAllText((Join-Path $PSScriptRoot 'outputs-drill.ps1'))
  $ndiAt = $drillText.IndexOf("ndi-receive.py')"); $cameraAt = $drillText.IndexOf('$receiver = Start-Process -FilePath $CameraReceiver')
  $checkAt = $drillText.IndexOf('Get-DrillReceiverCoverageProblems'); $loopAt = $drillText.IndexOf('$samples = [IO.StreamWriter]')
  Assert ($ndiAt -gt 0 -and $ndiAt -lt $cameraAt -and $cameraAt -lt $checkAt -and $checkAt -lt $loopAt) "order: ndi $ndiAt camera $cameraAt check $checkAt loop $loopAt"
}
Check 'GraphicsFtb collection deadline outlasts every receiver, at the minimum and a large -Seconds' {
  $t0 = [DateTime]::new(2026, 12, 2, 10, 0, 0, [DateTimeKind]::Utc)
  Assert ((Get-DrillNdiCaptureSeconds -Seconds 7200) - (Get-DrillNdiCaptureSeconds -Seconds 120) -eq 7080) 'NDI capture length does not scale with -Seconds'
  foreach ($seconds in $script:DrillFtbMinimumSeconds, 7200) {
    # A fast setup: the NDI captures start, the camera 3 s later, the collection 5 s after them.
    $ndi = Get-DrillNdiCaptureSeconds -Seconds $seconds
    $camera = 45 + $seconds + 55
    $collection = $t0.AddSeconds(5)
    $receivers = @([pscustomobject]@{ Name = 'NDI program receiver'; StartedUtc = $t0; Seconds = $ndi },
                   [pscustomobject]@{ Name = 'NDI key receiver'; StartedUtc = $t0; Seconds = $ndi },
                   [pscustomobject]@{ Name = 'OS camera receiver'; StartedUtc = $t0.AddSeconds(3); Seconds = $camera })
    $deadline = Get-DrillCollectionDeadlineUtc -Receivers $receivers -CollectionStartUtc $collection -Seconds $seconds
    # Each NDI capture counts from its own connect (up to 30 s after its start), and must still exit before the deadline.
    $ndiExit = $t0.AddSeconds($ndi + 30)
    Assert ($deadline -gt $ndiExit) "Seconds ${seconds}: the loop gives up at $($deadline.ToString('o')) before the NDI captures exit at $($ndiExit.ToString('o'))"
    Assert ($deadline -gt $t0.AddSeconds(3 + $camera)) "Seconds ${seconds}: deadline before the camera end"
    Assert ($deadline -ge $collection.AddSeconds(45 + $seconds + 55 + 60)) "Seconds ${seconds}: deadline earlier than the original 45 + Seconds + 115"
    # The captures cover the measured interval (NDI Program is judged over the run) and the timeline, with the margin.
    Assert ($t0.AddSeconds($ndi) -ge $collection.AddSeconds(45 + $seconds + 10)) "Seconds ${seconds}: NDI capture ends inside the measured interval"
    $p = @(Get-DrillReceiverCoverageProblems -Receivers $receivers -RequiredEndUtc (Get-DrillFtbTimelineEndUtc -CollectionStartUtc $collection) -Covering 'the graphics timeline') +
         @(Get-DrillReceiverCoverageProblems -Receivers @($receivers[2]) -RequiredEndUtc $collection.AddSeconds(45 + $seconds) -Covering 'the measured interval')
    Assert ($p.Count -eq 0) ("Seconds ${seconds}: " + ($p -join '; '))
  }
  # No receivers (plain run, no camera): the original deadline.
  Assert ((Get-DrillCollectionDeadlineUtc -CollectionStartUtc $t0 -Seconds 600) -eq $t0.AddSeconds(45 + 600 + 55 + 60)) 'plain deadline changed'
  $drillText = [IO.File]::ReadAllText((Join-Path $PSScriptRoot 'outputs-drill.ps1'))
  Assert ($drillText -notmatch 'receiverSeconds \+ 60') 'the loop still gives up at the camera duration + 60 s'
}
Remove-Item -LiteralPath $ftbTemp -Recurse -Force -ErrorAction SilentlyContinue

# ---------------------------------------------------------------- licence section (landing L3 I-1, I-2)
$markTemp = Join-Path ([IO.Path]::GetTempPath()) ('drill-mark-' + [guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path (Join-Path $markTemp 'recordings\iso') -Force
Set-Content -LiteralPath (Join-Path $markTemp 'recordings\program.mp4') -Value 'x'
Set-Content -LiteralPath (Join-Path $markTemp 'recordings\iso\cam.mkv') -Value 'x'
Set-Content -LiteralPath (Join-Path $markTemp 'recordings\notes.txt') -Value 'x'
foreach ($n in 'stream-received.ts', 'vcam-verdict.json', 'p.watermark.bgra', 'k.watermark.bgra') { Set-Content -LiteralPath (Join-Path $markTemp $n) -Value 'x' }
Check 'watermark: a run with only recordings names every output it did not judge, and is NOT JUDGED' {
  $in = Get-DrillWatermarkInputs -RecordingFolder (Join-Path $markTemp 'recordings')
  Assert (@($in.Files).Count -eq 2) ('files: ' + ($in.Files -join ', '))
  Assert (@($in.KeyFiles).Count -eq 0 -and -not $in.VcamVerdict) 'key or vcam judged from nothing'
  $missing = $in.NotJudged -join ' | '
  foreach ($name in 'Stream', 'Virtual camera (and so the Zoom send)', 'NDI Program', 'NDI key') { Assert ($missing -like "*$name*") "not named: $name ($missing)" }
  Assert (@($in.NotJudged).Count -eq 4) $missing
  $v = Get-DrillWatermarkSection -Expect 'marked' -Fact 'on' -Inputs $in -Exits @{ files = 0 }
  Assert ($v.status -eq 'NOT JUDGED' -and -not $v.passed) "status $($v.status) passed $($v.passed)"
  Assert (@($v.notJudged).Count -eq 4) 'the section does not carry the names'
}
Check 'watermark: every output judged and passing is PASS; a failing vcam, key or file is FAIL' {
  $in = Get-DrillWatermarkInputs -RecordingFolder (Join-Path $markTemp 'recordings') -StreamCapture (Join-Path $markTemp 'stream-received.ts') `
    -VcamVerdict (Join-Path $markTemp 'vcam-verdict.json') -NdiProgramCapture (Join-Path $markTemp 'p.watermark.bgra') -NdiKeyCapture (Join-Path $markTemp 'k.watermark.bgra')
  Assert (@($in.NotJudged).Count -eq 0) ($in.NotJudged -join ' | ')
  Assert (@($in.Files).Count -eq 4 -and @($in.KeyFiles).Count -eq 1) "files $(@($in.Files).Count) keys $(@($in.KeyFiles).Count)"
  Assert (@($in.Files) -notcontains (Join-Path $markTemp 'k.watermark.bgra')) 'the key is judged as a video output'
  Assert ((Get-DrillWatermarkSection -Expect 'clean' -Fact 'off' -Inputs $in -Exits @{ files = 0; key = 0; vcam = 0 }).status -eq 'PASS') 'all passing is not PASS'
  foreach ($part in 'files', 'key', 'vcam') {
    $exits = @{ files = 0; key = 0; vcam = 0 }; $exits[$part] = 1
    $v = Get-DrillWatermarkSection -Expect 'marked' -Fact 'on' -Inputs $in -Exits $exits
    Assert ($v.status -eq 'FAIL' -and -not $v.passed) "$part failing gives $($v.status)"
  }
  $v = Get-DrillWatermarkSection -Expect 'marked' -Fact 'on' -Inputs $in -Exits @{ files = 0; vcam = 0 }
  Assert ($v.status -eq 'FAIL') 'a key capture that was never judged passed'
  $v = Get-DrillWatermarkSection -Expect $null -Fact 'unsupported' -Inputs $in -Exits @{}
  Assert ($v.status -eq 'NOT JUDGED' -and ($v.problems -join ';') -like "*unsupported*") 'no expectation is not NOT JUDGED'
}
Check 'watermark: NDI captures from captures.json, vcam mapping path, NDI sampling' {
  $captures = Join-Path $markTemp 'captures.json'
  Set-Content -LiteralPath $captures -Value (@{ folder = 'D:\ev\ndi'; program = 'PC (CoreVideo Pro)'; key = 'PC (CoreVideo Pro Key)' } | ConvertTo-Json)
  $c = Get-DrillNdiWatermarkCaptures -CapturesJson $captures
  Assert ($c.Program -eq 'D:\ev\ndi\PC (CoreVideo Pro).watermark.bgra' -and $c.Key -eq 'D:\ev\ndi\PC (CoreVideo Pro Key).watermark.bgra') "$($c.Program) / $($c.Key)"
  $none = Get-DrillNdiWatermarkCaptures -CapturesJson (Join-Path $markTemp 'none.json')
  Assert ($null -eq $none.Program -and $null -eq $none.Key) 'captures from nothing'
  Assert ((Get-DrillVcamMappingPath -ShmDir '' -ProgramData 'C:\ProgramData') -eq 'C:\ProgramData\CoreVideoPro\vcam-frame.shm') 'default mapping'
  Assert ((Get-DrillVcamMappingPath -ShmDir 'D:\qa\shm' -ProgramData 'C:\ProgramData') -eq 'D:\qa\shm\vcam-frame.shm') 'override mapping'
  Assert ((Get-DrillNdiWatermarkEvery -Seconds 30) -eq 60 -and (Get-DrillNdiWatermarkEvery -Seconds 600) -eq 600) 'NDI sampling'
}
Check 'licence: only the release gate''s enforcement passes; a dev or mismatched build is named' {
  foreach ($expected in 'enforced', 'dormant') {
    Assert ($null -eq (Get-DrillLicenceEnforcementProblem ([pscustomobject]@{ enforcement = $expected }) -Expected $expected)) "$expected refused"
    foreach ($e in @('dev', 'mismatch', $null) + @(@('enforced', 'dormant') | Where-Object { $_ -ne $expected })) {
      $p = Get-DrillLicenceEnforcementProblem ([pscustomobject]@{ enforcement = $e }) -Expected $expected
      Assert ($p -and $p -like "*not '$expected'*") "enforcement '$e' accepted for '$expected': $p"
    }
  }
  Assert ((Get-DrillLicenceEnforcementProblem $null -Expected 'enforced') -like '*unknown*') 'no account node accepted'
  Assert ((Get-DrillExpectedEnforcement) -in 'enforced', 'dormant') 'LicenceGate.props names neither on nor off'
}
Check 'licence: the drill judges every owner-ruled output and requires enforcement' {
  $drill = [IO.File]::ReadAllText((Join-Path $PSScriptRoot 'outputs-drill.ps1'))
  foreach ($needle in 'Get-DrillWatermarkInputs', 'Get-DrillWatermarkSection', 'Get-DrillLicenceEnforcementProblem', 'Get-DrillVcamMappingPath',
      "'--watermark-every'", "'--key'", 'Get-DrillNdiWatermarkCaptures', 'licence-verdict.json') {
    Assert ($drill.Contains($needle)) "outputs-drill.ps1 does not use $needle"
  }
  Assert ($drill -notmatch '\$markFiles') 'the recordings-only watermark verdict is still there'
}
Remove-Item -LiteralPath $markTemp -Recurse -Force -ErrorAction SilentlyContinue

# ---------------------------------------------------------------- #1612 render-size mismatch configurations
Check 'no render-size parameter keeps the historical drill (no sizes)' {
  Assert ($null -eq (Get-DrillRenderSizes -Canvas '' -Stream '' -Recording '')) 'sizes without parameters'
}
Check 'one render-size parameter fills the others at 1080p' {
  $s = Get-DrillRenderSizes -Canvas '' -Stream '3840x2160' -Recording ''
  Assert ($s.canvas -eq '1920x1080' -and $s.stream -eq '3840x2160' -and $s.recording -eq '1920x1080') ($s | ConvertTo-Json -Compress)
}
Check 'render-size evidence: a clean mismatch snapshot has no problems' {
  $sizes = Get-DrillRenderSizes -Canvas '1920x1080' -Stream '3840x2160' -Recording '1280x720'
  $snap = [pscustomobject]@{ programFrame = [pscustomobject]@{ width = 1920; height = 1080 }
    outputSenderSession = [pscustomobject]@{ senders = @([pscustomobject]@{ destination = 'srt'
      videoPicture = [pscustomobject]@{ state = 'ok'; encodeWidth = 3840; encodeHeight = 2160; bytesPerFrame = 16000 } }) }
    operatorAlerts = [pscustomobject]@{ outputsWithoutPicture = @() } }
  $p = @(Get-DrillRenderSizeProblems -Snapshot $snap -Sizes $sizes)
  Assert ($p.Count -eq 0) ($p -join '; ')
}
Check 'render-size evidence: the incident (Program 4K, 1080p encode of no picture) is four problems' {
  $sizes = Get-DrillRenderSizes -Canvas '1920x1080' -Stream '3840x2160' -Recording '1920x1080'
  $snap = [pscustomobject]@{ programFrame = [pscustomobject]@{ width = 3840; height = 2160 }
    outputSenderSession = [pscustomobject]@{ senders = @([pscustomobject]@{ destination = 'rtmp'
      videoPicture = [pscustomobject]@{ state = 'blank'; encodeWidth = 1920; encodeHeight = 1080; bytesPerFrame = 84 } }) }
    operatorAlerts = [pscustomobject]@{ outputsWithoutPicture = @([pscustomobject]@{ destination = 'rtmp' }) } }
  $p = @(Get-DrillRenderSizeProblems -Snapshot $snap -Sizes $sizes)
  Assert ($p.Count -eq 4) ($p -join '; ')
  Assert (($p -join ' ') -match 'no Program picture') ($p -join '; ')
}
Check 'stream stop: only a stopped stream sender with a stop record is reported' {
  $live = [pscustomobject]@{ outputSenderSession = [pscustomobject]@{ senders = @(
        [pscustomobject]@{ destination = 'srt'; status = 'live'; lastStop = $null },
        [pscustomobject]@{ destination = 'ndi'; status = 'stopped'; lastStop = [pscustomobject]@{ holdMs = 0 } }) } }
  Assert (@(Get-DrillStreamStopRecords $live).Count -eq 0) 'a live SRT sender (or NDI) reported as stopped'
  $done = [pscustomobject]@{ outputSenderSession = [pscustomobject]@{ senders = @(
        [pscustomobject]@{ destination = 'srt'; status = 'stopped'; lastStop = [pscustomobject]@{ videoUnitsWritten = 24822; holdMs = 750; stopMs = 1310 } },
        [pscustomobject]@{ destination = 'ndi'; status = 'stopped'; lastStop = $null }) } }
  $records = @(Get-DrillStreamStopRecords $done)
  Assert ($records.Count -eq 1 -and $records[0].destination -eq 'srt' -and $records[0].lastStop.holdMs -eq 750) "stop record not read: $($records | ConvertTo-Json -Compress)"
  $stale = [pscustomobject]@{ outputSenderSession = [pscustomobject]@{ senders = @([pscustomobject]@{ destination = 'srt'; status = 'stopped'; lastStop = $null }) } }
  Assert (@(Get-DrillStreamStopRecords $stale).Count -eq 0) 'a stopped sender with no stop record yet was reported'
}

Check 'stream stop: a missing stop record is a warning and stopped=false, never a stop problem' {
  $none = New-DrillStreamStopEvidence -Records @() -Stopped $false -WaitedMs 15012
  Assert ($none.record.stopped -eq $false -and @($none.record.senders).Count -eq 0 -and $none.record.waitedMs -eq 15012) 'stream-stop.json record wrong'
  Assert ($none.warning -match 'no stop record') 'no warning for a missing stop record'
  $ok = New-DrillStreamStopEvidence -Records @([ordered]@{ destination = 'srt'; lastStop = @{ holdMs = 750 } }) -Stopped $true -WaitedMs 771
  Assert ($ok.record.stopped -and $null -eq $ok.warning) 'a stopped stream warned'
  # The drill never turns it into a stop problem (that would write collection-failure.json: every row NOT JUDGED).
  $drill = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'outputs-drill.ps1') -Raw
  Assert ($drill -notmatch 'stopProblems \+= [^\r\n]*stop record') 'the drill adds a missing stop record to $stopProblems'
  Assert ($drill -match 'New-DrillStreamStopEvidence') 'the drill does not use New-DrillStreamStopEvidence'
}

Check 'render sizes are patched into the isolated preferences as strings' {
  $tmp = Join-Path ([IO.Path]::GetTempPath()) ("drill-sizes-" + [guid]::NewGuid())
  New-Item -ItemType Directory -Path $tmp | Out-Null
  try {
    $prefs = Join-Path $tmp 'production-output-preferences.json'
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'outputs-drill-profile\production-output-preferences.json') -Destination $prefs
    $sizes = Get-DrillRenderSizes -Canvas '3840x2160' -Stream '1920x1080' -Recording '1280x720'
    $r = Set-DrillPreferences -Path $prefs -RecordingFolder $tmp -RenderSizes $sizes
    $now = Get-Content -LiteralPath $prefs -Raw | ConvertFrom-Json
    Assert ($now.CanvasResolution -eq '3840x2160' -and $now.StreamRenderResolution -eq '1920x1080' -and $now.RecordingRenderResolution -eq '1280x720') 'sizes not written'
    Assert (@(Test-DrillPreferencesApplied -Path $prefs -Expected $r.Expected).Count -eq 0) 'applied check'
  } finally { Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue }
}

# ---------------------------------------------------------------- -TileNamesOwnerCopy (its own file, sharing Check / Assert)
. (Join-Path $PSScriptRoot 'outputs-drill-tilenames.test.ps1')

# ---------------------------------------------------------------- verdict aggregation (Python)
if (-not $SkipPython) {
  Check 'verdict aggregation + offline judge orchestration (test_outputs_drill.py)' {
    $python = (Get-Command python -ErrorAction Stop).Source
    $ErrorActionPreference = 'Continue'   # unittest reports on stderr; 5.1 would wrap it as an error
    $output = & $python -W ignore (Join-Path $PSScriptRoot 'test_outputs_drill.py') 2>&1 | Out-String
    if ($LASTEXITCODE -ne 0) { throw $output }
    Write-Host ($output.Trim() -split "`n" | Select-Object -Last 3 | Out-String).Trim()
  }
}

foreach ($s in $script:skipped) { Write-Host "SKIP  $s" -ForegroundColor Yellow }
Write-Host "`n$($script:cases - $script:failures)/$($script:cases) passed$(if ($script:skipped.Count) { ", $($script:skipped.Count) skipped" })"
if ($script:failures) { exit 1 }
exit 0
