# Helpers for latency-harness.ps1 (#1572). Dot-sourced by the harness and by latency-harness.test.ps1;
# defines functions only. Method and scope: docs/reference/latency-measurement.md.

# The fake engine's loopback participant (native/zoom-engine/fake/fake-feed-loopback.h).
$script:LatencyLoopbackName = 'CVP latency loopback'
$script:LatencyMainName = 'CVP latency main'
# Never time a Debug core (CLAUDE.md): a Debug build imports the debug C runtime. Its size is no longer a tell
# (a Release core is 8.2 MB in 2026-12).
$script:LatencyDebugRuntime = 'ucrtbased.dll|vcruntime140d.dll|msvcp140d.dll'

function Import-LatencyProbe {
  # Compile latency-probe.cs once per PowerShell session.
  if ('CvpLatency.Recorder' -as [type]) { return }
  $source = [IO.File]::ReadAllText((Join-Path $PSScriptRoot 'latency-probe.cs'))
  Add-Type -TypeDefinition $source -ReferencedAssemblies 'System.Core', 'System.Web.Extensions' -Language CSharp
}

function Get-LatencyIsoRingName {
  # The engine's ISO arrival ring for one participant (ipc_shm_prefix + "participant-video-<id>-camera" + "-iso").
  param([Parameter(Mandatory)][string]$Token, [Parameter(Mandatory)][string]$ParticipantId)
  return "ZoomObsPlugin_${Token}_participant-video-$ParticipantId-camera-iso"
}

function Get-LatencyEngineTokens {
  # {main, feed} IPC tokens from the command lines of the core's engine children (CommandLine strings).
  param([string[]]$CommandLines)
  $tokens = @{}
  foreach ($line in $CommandLines) {
    if ($line -match '--ipc-token[ =]"?([^"\s]+)"?') {
      $tokens[$(if ($line -match '(^|\s)--feed(\s|$)') { 'feed' } else { 'main' })] = $Matches[1]
    }
  }
  return $tokens
}

function Get-LatencyRoster {
  # [pscustomobject]@{ Id; Name } for every roster entry in a parsed core snapshot (nested dictionaries).
  param($Node)
  $found = [Collections.Generic.List[object]]::new()
  $visit = {
    param($n)
    if ($n -is [Collections.IDictionary]) {
      foreach ($key in @($n.Keys)) {
        $value = $n[$key]
        if ($key -in 'participants', 'roster' -and $value -is [Collections.IEnumerable] -and $value -isnot [string]) {
          foreach ($entry in $value) {
            if ($entry -isnot [Collections.IDictionary]) { continue }
            $id = foreach ($k in 'participantId', 'id', 'userId') { if ($null -ne $entry[$k]) { $entry[$k]; break } }
            $name = foreach ($k in 'displayName', 'name', 'userName') { if ($null -ne $entry[$k]) { $entry[$k]; break } }
            if ($null -ne $id -and $null -ne $name) { $found.Add([pscustomobject]@{ Id = [string]$id; Name = [string]$name }) }
          }
        } else { & $visit $value }
      }
    } elseif ($n -is [Collections.IEnumerable] -and $n -isnot [string]) {
      foreach ($item in $n) { & $visit $item }
    }
  }
  & $visit $Node
  $seen = @{}
  return @($found | Where-Object { $k = "$($_.Id)|$($_.Name)"; if ($seen[$k]) { $false } else { $seen[$k] = $true; $true } })
}

function Select-LatencyParticipants {
  # The feed participant (by name) and the Program guest: the named one, else the first other camera.
  param([Parameter(Mandatory)][object[]]$Roster, [Parameter(Mandatory)][string]$FeedName, [string]$ProgramName,
        [string[]]$Exclude = @())
  $feed = @($Roster | Where-Object Name -eq $FeedName)
  if (-not $feed.Count) { return $null }
  $others = @($Roster | Where-Object { $_.Name -ne $FeedName -and $_.Name -notin $Exclude -and $_.Id -ne $feed[0].Id })
  if ($ProgramName) { $others = @($others | Where-Object Name -eq $ProgramName) }
  if (-not $others.Count) { return $null }
  return [pscustomobject]@{ Feed = $feed[0]; Program = $others[0] }
}

function Test-LatencyCore {
  # Null when the core binary is fit to time; else the reason.
  param([Parameter(Mandatory)][string]$Path)
  if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { return "No media core at $Path (npm run build:native-dev)." }
  $text = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($Path))
  if ($text -match "(?i)$script:LatencyDebugRuntime") {
    return "$Path imports the debug C runtime ($($Matches[0])): a Debug build. Rebuild with cmake --build native\build-dev --config Release."
  }
  return $null
}

function Get-LatencyEnvironment {
  # The core's environment: the QA counter, the delivery trace, the private camera slot and the engine.
  param([Parameter(Mandatory)][string]$Out, [Parameter(Mandatory)][string]$Engine, [int]$ProgramBufferFrames = 3,
        [switch]$Fake, [string]$RunId, [int]$LoopbackDelayMs = 0)
  $env = [ordered]@{
    COREVIDEO_QA_PROGRAM_COUNTER = '1'
    COREVIDEO_DELIVERY_TRACE = '1'
    COREVIDEO_DELIVERY_TRACE_PATH = (Join-Path $Out 'delivery-trace.bin')
    COREVIDEO_QA_VCAM_SHM_ONLY = '1'
    COREVIDEO_VCAM_SHM_DIR = (Join-Path $Out 'vcam')
    COREVIDEO_PROGRAM_BUFFER_FRAMES = [string]$ProgramBufferFrames
    COREVIDEO_ZOOM_ENGINE_PATH = $Engine
    TEMP = (Join-Path $Out 'tmp')
    TMP = (Join-Path $Out 'tmp')
  }
  if ($Fake) {
    $env.COREVIDEO_FAKE_FEED_LOOPBACK = $RunId
    $env.COREVIDEO_FAKE_FEED_LOOPBACK_DELAY_MS = [string]$LoopbackDelayMs
    $env.COREVIDEO_FAKE_ENGINE_PARTICIPANTS = '1'
    $env.COREVIDEO_FAKE_ENGINE_FPS = '60'  # the loopback is polled per tick: 16.7 ms granularity
    $env.COREVIDEO_FAKE_NO_CHURN = '1'
    $env.COREVIDEO_FAKE_ENGINE_LOG = (Join-Path $Out 'fake-engine.log')
  }
  return $env
}

function Set-LatencyPrivateFolderAcl {
  # Current user FullControl, inherited by files and folders, no inherited entries.
  param([Parameter(Mandatory)][string]$Path)
  $acl = New-Object Security.AccessControl.DirectorySecurity
  $acl.SetAccessRuleProtection($true, $false)
  $user = [Security.Principal.WindowsIdentity]::GetCurrent().User
  $acl.AddAccessRule((New-Object Security.AccessControl.FileSystemAccessRule($user, 'FullControl', 'ContainerInherit, ObjectInherit', 'None', 'Allow')))
  Set-Acl -LiteralPath $Path -AclObject $acl
}

function ConvertTo-LatencyRequest {
  param([Parameter(Mandatory)][Collections.IDictionary]$Body)
  return ($Body | ConvertTo-Json -Compress -Depth 20)
}

function Invoke-LatencyCore {
  # One request to the harness's core; throws with the core's own message on a refusal.
  param([Parameter(Mandatory)]$Client, [Parameter(Mandatory)][Collections.IDictionary]$Body, [int]$TimeoutMs = 15000)
  $reply = $Client.Request((ConvertTo-LatencyRequest $Body), $TimeoutMs)
  if ($reply -is [Collections.IDictionary] -and $reply['ok'] -eq $false) {
    $err = $reply['error']
    $message = if ($err -is [Collections.IDictionary]) { "$($err['code']): $($err['message'])" } else { [string]$err }
    throw "$($Body.type) refused: $message"
  }
  return $reply
}

function Wait-Latency {
  param([Parameter(Mandatory)][scriptblock]$Condition, [int]$Seconds = 60, [Parameter(Mandatory)][string]$What)
  $deadline = [DateTime]::UtcNow.AddSeconds($Seconds)
  while ([DateTime]::UtcNow -lt $deadline) {
    $value = & $Condition
    if ($value) { return $value }
    Start-Sleep -Milliseconds 250
  }
  throw "Timed out after $Seconds s waiting for $What."
}
