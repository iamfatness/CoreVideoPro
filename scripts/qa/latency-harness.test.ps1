# Pester-free tests for scripts/qa/latency-harness.ps1 (#1572): the helpers, and the probe (latency-probe.cs)
# against a synthetic camera slot and a synthetic engine ISO ring in this process. Starts no core, no engine,
# no meeting; touches only a fresh temp folder and a uniquely named section. Exits non-zero on any failure.
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File scripts\qa\latency-harness.test.ps1
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'latency-harness-lib.ps1')

$script:failures = 0; $script:cases = 0
function Check([string]$Name, [scriptblock]$Body) {
  $script:cases++
  try { & $Body; Write-Host "PASS  $Name" }
  catch { $script:failures++; Write-Host "FAIL  $Name :: $($_.Exception.Message)" -ForegroundColor Red }
}
function Assert($Condition, [string]$Message) { if (-not $Condition) { throw $Message } }

# The counter as the compositor paints it, for one row (top, or the complementary bottom).
function Get-CounterRow([uint32]$Identity, [int]$Width, [switch]$Bottom) {
  $row = New-Object byte[] $Width
  $cell = [int]([math]::Floor($Width / 36)) -band -bnot 1
  for ($c = 0; $c -lt 36; $c++) {
    $bit = if ($c -in 0, 35) { $true } elseif ($c -in 1, 34) { $false } else { (($Identity -shr ($c - 2)) -band 1) -eq 1 }
    if ($Bottom) { $bit = -not $bit }
    $value = if ($bit) { 235 } else { 16 }
    for ($x = $c * $cell; $x -lt ($c + 1) * $cell; $x++) { $row[$x] = $value }
  }
  return , $row
}

Check 'the ISO ring name matches the engine''s shm prefix and source uuid' {
  Assert ((Get-LatencyIsoRingName -Token 'abc123' -ParticipantId '190') -eq 'ZoomObsPlugin_abc123_participant-video-190-camera-iso') 'wrong ring name'
}

Check 'engine tokens come from the main and feed command lines' {
  $t = Get-LatencyEngineTokens -CommandLines @(
    '"D:\b\corevideo-zoom-engine.exe" --ipc-token 7f3a',
    '"D:\b\corevideo-zoom-engine.exe" --ipc-token 9b1c --feed',
    $null, 'unrelated.exe --flag')
  Assert ($t.main -eq '7f3a') "main token $($t.main)"
  Assert ($t.feed -eq '9b1c') "feed token $($t.feed)"
}

Check 'the roster is found wherever the snapshot keeps it, without duplicates' {
  $snapshot = @{ meetingState = 'in_meeting'; zoom = @{ participants = @(
    @{ participantId = '101'; displayName = 'mv1' }, @{ id = 190; name = 'CVP latency loopback' }, @{ participantId = '101'; displayName = 'mv1' }) } }
  $roster = Get-LatencyRoster $snapshot
  Assert ($roster.Count -eq 2) "found $($roster.Count)"
  Assert (($roster | Where-Object Id -eq '190').Name -eq 'CVP latency loopback') 'numeric id not read'
}

Check 'participants: the feed by name, Program the named guest or else the first other camera' {
  $roster = @([pscustomobject]@{ Id = '1'; Name = 'CVP latency main' }, [pscustomobject]@{ Id = '2'; Name = 'Guest A' },
              [pscustomobject]@{ Id = '3'; Name = 'CVP latency feed' }, [pscustomobject]@{ Id = '4'; Name = 'Guest B' })
  $pick = Select-LatencyParticipants -Roster $roster -FeedName 'CVP latency feed' -Exclude 'CVP latency main'
  Assert ($pick.Feed.Id -eq '3' -and $pick.Program.Id -eq '2') 'default pick'
  $pick = Select-LatencyParticipants -Roster $roster -FeedName 'CVP latency feed' -ProgramName 'Guest B' -Exclude 'CVP latency main'
  Assert ($pick.Program.Id -eq '4') 'named pick'
  Assert ($null -eq (Select-LatencyParticipants -Roster $roster -FeedName 'nobody')) 'missing feed must wait'
  Assert ($null -eq (Select-LatencyParticipants -Roster $roster -FeedName 'CVP latency feed' -ProgramName 'Absent')) 'missing guest must wait'
}

Check 'a Debug or missing core is refused' {
  $folder = Join-Path ([IO.Path]::GetTempPath()) ("cvp-latency-test-" + [guid]::NewGuid())
  New-Item -ItemType Directory -Path $folder | Out-Null
  try {
    $debug = Join-Path $folder 'corevideo-native.exe'
    [IO.File]::WriteAllBytes($debug, [Text.Encoding]::ASCII.GetBytes('MZ....VCRUNTIME140D.dll....ucrtbased.dll'))
    Assert ((Test-LatencyCore -Path $debug) -match 'Debug') 'Debug core accepted'
    Assert ((Test-LatencyCore -Path (Join-Path $folder 'missing.exe')) -match 'No media core') 'missing accepted'
    $release = Join-Path $folder 'release.exe'; [IO.File]::WriteAllBytes($release, [Text.Encoding]::ASCII.GetBytes('MZ....VCRUNTIME140.dll'))
    Assert ($null -eq (Test-LatencyCore -Path $release)) 'Release core refused'
  } finally { Remove-Item -LiteralPath $folder -Recurse -Force }
}

Check 'the core environment carries the QA counter, trace, private slot and (fake) loopback' {
  $env = Get-LatencyEnvironment -Out 'D:\x' -Engine 'D:\e.exe' -Fake -RunId 'r1' -LoopbackDelayMs 120
  Assert ($env.COREVIDEO_QA_PROGRAM_COUNTER -eq '1' -and $env.COREVIDEO_QA_VCAM_SHM_ONLY -eq '1') 'QA flags'
  Assert ($env.COREVIDEO_VCAM_SHM_DIR -eq 'D:\x\vcam' -and $env.COREVIDEO_DELIVERY_TRACE_PATH -eq 'D:\x\delivery-trace.bin') 'paths'
  Assert ($env.COREVIDEO_FAKE_FEED_LOOPBACK -eq 'r1' -and $env.COREVIDEO_FAKE_FEED_LOOPBACK_DELAY_MS -eq '120') 'loopback'
  $live = Get-LatencyEnvironment -Out 'D:\x' -Engine 'D:\e.exe'
  Assert (-not $live.Contains('COREVIDEO_FAKE_FEED_LOOPBACK')) 'live run has the loopback'
  Assert (-not ($live.Keys | Where-Object { $_ -match 'JWT|ZAK' })) 'credentials in the core environment'
}

Import-LatencyProbe

Check 'the probe reads a camera slot picture, its counter rows and the correlation sidecar' {
  $folder = Join-Path ([IO.Path]::GetTempPath()) ("cvp-latency-test-" + [guid]::NewGuid())
  New-Item -ItemType Directory -Path $folder | Out-Null
  try {
    $w = 1920; $h = 1080
    $slot = New-Object byte[] (32 + $w * $h * 3 / 2)
    [BitConverter]::GetBytes([uint32]0x43564643).CopyTo($slot, 0)
    [BitConverter]::GetBytes([uint32]6).CopyTo($slot, 4)            # even seq: complete
    [BitConverter]::GetBytes([int32]$w).CopyTo($slot, 8); [BitConverter]::GetBytes([int32]$h).CopyTo($slot, 12)
    [BitConverter]::GetBytes([int32]60).CopyTo($slot, 16); [BitConverter]::GetBytes([uint32]($w * $h * 3 / 2)).CopyTo($slot, 20)
    [BitConverter]::GetBytes([int64]41).CopyTo($slot, 24)
    (Get-CounterRow 4242 $w).CopyTo($slot, 32 + 16 * $w)
    (Get-CounterRow 4242 $w -Bottom).CopyTo($slot, 32 + 1063 * $w)
    [IO.File]::WriteAllBytes((Join-Path $folder 'vcam-frame.shm'), $slot)
    $side = New-Object byte[] 80
    [BitConverter]::GetBytes([uint32]0x43565431).CopyTo($side, 0); [BitConverter]::GetBytes([uint32]1).CopyTo($side, 4)
    [BitConverter]::GetBytes([uint32]2).CopyTo($side, 8); [BitConverter]::GetBytes([uint32]6).CopyTo($side, 12)
    [BitConverter]::GetBytes([int64]4242).CopyTo($side, 40); [BitConverter]::GetBytes([int64]111).CopyTo($side, 48)
    [BitConverter]::GetBytes([int64]222).CopyTo($side, 56)
    [IO.File]::WriteAllBytes((Join-Path $folder 'vcam-correlation-v1.shm'), $side)
    $samples = Join-Path $folder 'samples.bin'
    $recorder = New-Object CvpLatency.Recorder($folder, 'unused-ring', $samples)
    try {
      Assert ($recorder.PollVcam([CvpLatency.Qpc]::Now(), $true)) 'first picture not taken'
      Assert (-not $recorder.PollVcam([CvpLatency.Qpc]::Now(), $true)) 'the same picture taken twice'
      Assert ($recorder.VcamPictures -eq 1) "pictures $($recorder.VcamPictures)"
    } finally { $recorder.Dispose() }
    $decoded = & python -c "import sys; sys.path.insert(0, r'$PSScriptRoot'); import latency_judge as j; f, rows = j.read_samples_bin(r'$samples'); r = rows[0]; print(r['identity'], r['frameNumber'], r['sidecarSequence'], r['sidecarPublished100ns'])"
    Assert ($LASTEXITCODE -eq 0) 'the judge could not read samples.bin'
    Assert ($decoded -eq '4242 41 4242 222') "decoded '$decoded'"
  } finally { Remove-Item -LiteralPath $folder -Recurse -Force }
}

Check 'the probe reads each new ISO ring picture once, with the engine capture stamp' {
  $folder = Join-Path ([IO.Path]::GetTempPath()) ("cvp-latency-test-" + [guid]::NewGuid())
  New-Item -ItemType Directory -Path $folder | Out-Null
  $name = 'CvpLatencyTestRing_' + [guid]::NewGuid().ToString('N')
  $section = [IO.MemoryMappedFiles.MemoryMappedFile]::CreateNew($name, [CvpLatency.Recorder]::IsoBytes)
  $view = $section.CreateViewAccessor()
  try {
    $w = 1280; $h = 720
    $view.Write(0, [uint32]0x43564952); $view.Write(4, [uint32]1); $view.Write(8, [uint32]5); $view.Write(12, [uint32]4)
    $writeSlot = {
      param([int]$Index, [uint32]$Identity, [long]$Captured)
      $base = 24 + ($Index % 4) * [CvpLatency.Recorder]::IsoStride
      $view.Write($base, [uint32]($Index * 2 + 1))
      $view.Write($base + 8, [long]$Captured)
      $view.Write($base + 16, [uint32]2); $view.Write($base + 20, [uint32]$w); $view.Write($base + 24, [uint32]$h); $view.Write($base + 28, [uint32]($w * $h))
      $top = Get-CounterRow $Identity $w; $bottom = Get-CounterRow $Identity $w -Bottom
      $view.WriteArray($base + 32 + 10 * $w, $top, 0, $w)
      $view.WriteArray($base + 32 + 709 * $w, $bottom, 0, $w)
      $view.Write($base, [uint32]($Index * 2 + 2))
      $view.Write(16, [uint32]($Index + 1))
    }
    & $writeSlot 0 100 1000
    $samples = Join-Path $folder 'samples.bin'
    $recorder = New-Object CvpLatency.Recorder($folder, $name, $samples)
    try {
      Assert ($recorder.PollRing([CvpLatency.Qpc]::Now(), $true) -eq 0) 'a picture from before the reader attached was taken'
      Assert $recorder.RingOpen 'ring not opened'
      & $writeSlot 1 101 2000
      & $writeSlot 2 102 3000
      Assert ($recorder.PollRing([CvpLatency.Qpc]::Now(), $true) -eq 2) 'two new pictures expected'
      Assert ($recorder.PollRing([CvpLatency.Qpc]::Now(), $true) -eq 0) 'a picture taken twice'
    } finally { $recorder.Dispose() }
    $decoded = & python -c "import sys; sys.path.insert(0, r'$PSScriptRoot'); import latency_judge as j; f, rows = j.read_samples_bin(r'$samples'); print(';'.join(str(r['identity']) + ',' + str(r['captured100ns']) for r in rows))"
    Assert ($LASTEXITCODE -eq 0) 'the judge could not read samples.bin'
    Assert ($decoded -eq '101,2000;102,3000') "decoded '$decoded'"
  } finally { $view.Dispose(); $section.Dispose(); Remove-Item -LiteralPath $folder -Recurse -Force }
}

Write-Host "$($script:cases - $script:failures)/$script:cases passed"
if ($script:failures) { exit 1 }
