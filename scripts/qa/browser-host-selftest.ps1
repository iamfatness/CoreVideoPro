<#
.SYNOPSIS
  Self-test for the CEF browser host (OGraf lane 1, Task 4, #1571). No core, no app.

.DESCRIPTION
  Runs corevideo-browser-host.exe standalone against scripts/qa/assets/frame-counter.html and checks:

  Default run (three host runs, after checking that the Task 4 BGRA bridge's BR-1 spawn line, --fps
  and --shm, is refused with exit 1: plan Task 5 deleted the bridge and the core reads only the ring):
    1. Self-clocked (--free-run-fps 60, no ring): the BMP dump decodes, the page's rAF counter advanced by
       about one per begin frame, exit 0. While it runs, the CEF subprocesses are inspected: a renderer and a
       GPU process exist, none carries --no-sandbox (the Chromium sandbox is on), and the GPU process got
       --use-adapter-luid=<high>,<low> in decimal.
    2. Clocked ring (ring arguments on the adapter run 1 reported, still self-clocked): while it runs, this
       script maps the control block Local\CoreVideoPro.browser.<pid>.<n>.<gen>.ctl and checks magic,
       version, size and generation, that `latest` advances with Painted outcomes and a ring index 0..2, and
       that the host sets its steady flag after the settle (7 s, then 3 s with no late paint; #1608), read
       at 9.5 s.
    3. Doorbell-clocked: no host timer. This script plays the core (plan Task 5's tick order: sample the
       outcome for slot N-1 first, then write requestedSlot = N and ring the doorbell) at 60 Hz for 1200
       ticks (20 s) after the steady flag (waited for up to 15 s), and expects >= 99 % Fresh for the
       animating page and no late paint after steady (the host's final counters: latePaints ==
       latePaintsAtSteady, #1608). Then "quit" on stdin.
  -DeviceRemoved: COREVIDEO_BROWSER_TEST_REMOVE_DEVICE_AFTER_MS=5000. The hook SIMULATES the removal: the
    host's device check reports DXGI_ERROR_DEVICE_REMOVED and the host takes its real device-removed path
    (there is no D3D11 call that removes a device on demand). Expects exit 8 and the stderr line
    "browser-host: device removed, new generation <g+1>".
  -StaticPage: frame-counter.html?stopAfter=60 for 25 s. Expects few paints and many "no change" outcomes (a
    static page is held, not late), and that the page answers every paint-liveness probe (#1607: the host
    calls Invalidate after 1.5 s without a paint): probes >= 10, probeTimeouts = 0, stale = 0, exit 0. #1609: the
    end of the 60-frame animation is judged a hold ("animation ended"), with no missed frame after it.
  -GpuKill: #1607. For an animating page and then a static one, kills THIS run's own host's gpu-process child
    (found by parent pid; nothing else is touched) 10 s in. Chromium relaunches its GPU process but CEF never
    paints again, so the host must exit 9 within 8 s of the kill, and leave no CEF subprocess behind.
  -PaintsStop: #1607. COREVIDEO_BROWSER_TEST_DROP_PAINTS_AFTER_MS=10000 makes the host ignore every paint from
    10 s on (as after a lost GPU process); expects exit 9 within 8 s of that.
  -BusyPage: #1614 review. frame-counter.html?busyAt=600&busyMs=5000 blocks the page's main thread in a
    synchronous loop for 5 s about 10 s in, then animates again. A busy page is not a dead one: expects
    exit 0 (never judged dead), probeTimeouts = 0, and the counter past frame 900 at the dump.
  -LatePaint: the page stops at frame 60 and COREVIDEO_BROWSER_TEST_LATE_PAINT=60 makes that last paint land
    after the core's read of its slot (the slot answers NoChange). This script plays the core from the
    first tick and tracks the texture it would show; it must end on paint 60's ring (the host republishes
    Painted on the next unpainted slot), never on frame 59 forever.
  -SkipFrame: #1609. The page animates for 1800 frames, then stops. COREVIDEO_BROWSER_TEST_SKIP_PAINT_AFTER_MS=15000
    ignores the first paint 15 s in (after steady), as if Chromium never painted that frame: its slot answers
    NoChange. This script plays the core on the doorbell for 2100 ticks after steady. The host must count that
    slot as exactly one missed frame (a NoChange on an animating page that painted again: the core counts it
    Late), and when the animation ends later its NoChange slots must count held ("animation ended"), never
    missed.
  -Ograf: OGraf lane 2 Task 4. Harness mode (--ograf-harness): this script plays the core end of the framed
    control pipe (\\.\pipe\CoreVideoPro.ograf.<pid>.<n>.<g>), copies scripts/qa/assets/ograf/counter/ into a
    revision cache under -Out, waits for the harness's {"op":"ready"}, loads the counter graphic, shows and plays
    it, and dumps a BMP. Expects load and playAction results 200, 404 for an unknown instance, the counter past
    frame 60 at the dump, and exit 0 on "quit". Then closes the pipe on a second run and expects exit 10.
  -QuitAtStartup: stdin closed 1..1500 ms after spawn (before and after the browser exists). Each run must
    exit 0 without the shutdown watchdog and leave no CEF subprocess behind.

  Every run uses an isolated profile (COREVIDEO_BROWSER_PROFILE_DIR under -Out); the script refuses a
  profile folder inside the owner's %LOCALAPPDATA%\CoreVideoPro. Prints SELFTEST PASS or SELFTEST FAIL.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File scripts/qa/browser-host-selftest.ps1
  powershell -ExecutionPolicy Bypass -File scripts/qa/browser-host-selftest.ps1 -DeviceRemoved
#>
param(
  [string]$HostPath = (Join-Path $PSScriptRoot '..\..\native\build-dev\corevideo-browser-host.exe'),
  [string]$Out = (Join-Path ([System.IO.Path]::GetTempPath()) ('cvp-browser-selftest-' + [guid]::NewGuid().ToString('N').Substring(0, 8))),
  [switch]$DeviceRemoved,
  [switch]$StaticPage,
  [switch]$LatePaint,
  [switch]$QuitAtStartup,
  [switch]$GpuKill,
  [switch]$PaintsStop,
  [switch]$BusyPage,
  [switch]$SkipFrame,
  [switch]$Ograf,
  [int]$Width = 640,
  [int]$Height = 360
)

$ErrorActionPreference = 'Stop'
$HostPath = [System.IO.Path]::GetFullPath($HostPath)
$Out = [System.IO.Path]::GetFullPath($Out)
$page = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot 'assets\frame-counter.html'))
$pageUrl = 'file:///' + ($page -replace '\\', '/')
$profileDir = Join-Path $Out 'profile'
$failures = New-Object System.Collections.Generic.List[string]

function Fail([string]$why) { $script:failures.Add($why); Write-Host "  FAIL: $why" -ForegroundColor Red }
function Pass([string]$what) { Write-Host "  ok: $what" -ForegroundColor DarkGray }

if (-not (Test-Path -LiteralPath $HostPath)) { Write-Host "SELFTEST FAIL: host not found at $HostPath"; exit 1 }
$ownerFolder = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'CoreVideoPro'
if ($profileDir.StartsWith($ownerFolder, [StringComparison]::OrdinalIgnoreCase)) {
  Write-Host "SELFTEST FAIL: the profile folder $profileDir is inside the owner's $ownerFolder"; exit 1
}
New-Item -ItemType Directory -Force -Path $profileDir | Out-Null

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class CvpRing {
  [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
  static extern IntPtr OpenFileMappingW(uint access, bool inherit, string name);
  [DllImport("kernel32.dll", SetLastError = true)]
  static extern IntPtr MapViewOfFile(IntPtr mapping, uint access, uint high, uint low, UIntPtr bytes);
  [DllImport("kernel32.dll")] static extern bool UnmapViewOfFile(IntPtr view);
  [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);
  // Returns the 64-byte control block, or null when it does not exist (yet).
  public static byte[] Read(string name) {
    IntPtr mapping = OpenFileMappingW(0x0004 /*FILE_MAP_READ*/, false, name);
    if (mapping == IntPtr.Zero) return null;
    IntPtr view = MapViewOfFile(mapping, 0x0004, 0, 0, (UIntPtr)64);
    if (view == IntPtr.Zero) { CloseHandle(mapping); return null; }
    byte[] bytes = new byte[64];
    Marshal.Copy(view, bytes, 0, 64);
    UnmapViewOfFile(view);
    CloseHandle(mapping);
    return bytes;
  }

  [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
  static extern IntPtr OpenEventW(uint access, bool inherit, string name);
  [DllImport("kernel32.dll")] static extern bool SetEvent(IntPtr handle);
  [DllImport("winmm.dll")] static extern uint timeBeginPeriod(uint ms);
  [DllImport("winmm.dll")] static extern uint timeEndPeriod(uint ms);

  // Acts as the core (plan Task 5's tick order): every 1/60 s, sample the outcome for slot N-1 FIRST,
  // then write requestedSlot = N and ring the doorbell. Waits up to 15 s for the host's steady flag,
  // then counts `ticks` samples. Returns "fresh held late torn waitedMs", or an error string.
  public static string DriveLikeTheCore(string ctl, string bell, int ticks) {
    IntPtr mapping = OpenFileMappingW(0x0006 /*READ|WRITE*/, false, ctl);
    if (mapping == IntPtr.Zero) return "error: control block not found";
    IntPtr view = MapViewOfFile(mapping, 0x0006, 0, 0, (UIntPtr)64);
    IntPtr doorbell = OpenEventW(0x0002 /*EVENT_MODIFY_STATE*/, false, bell);
    if (view == IntPtr.Zero || doorbell == IntPtr.Zero) { CloseHandle(mapping); return "error: map or doorbell failed"; }
    timeBeginPeriod(1);
    var clock = System.Diagnostics.Stopwatch.StartNew();
    long fresh = 0, held = 0, late = 0, torn = 0, waited = -1;
    long counted = 0;
    for (long slot = 1; counted < ticks && clock.ElapsedMilliseconds < 70000; slot++) {
      long due = slot * 1000 / 60;
      while (clock.ElapsedMilliseconds < due) System.Threading.Thread.Sleep(1);
      bool steady = (Marshal.ReadInt32(view, 44) & 1) != 0;
      if (steady && waited < 0) waited = clock.ElapsedMilliseconds;
      if (!steady && clock.ElapsedMilliseconds > 15000) break;
      if (steady && slot > 1) {
        int s1 = Marshal.ReadInt32(view, 40);
        long begin = Marshal.ReadInt64(view, 48);
        int outcome = Marshal.ReadInt32(view, 56);
        int s2 = Marshal.ReadInt32(view, 40);
        if ((s1 & 1) != 0 || s1 != s2) torn++;
        else if (begin == slot - 1 && outcome == 1) fresh++;
        else if (begin == slot - 1 && outcome == 2) held++;
        else late++;
        counted++;
      }
      Marshal.WriteInt64(view, 24, slot);                         // requestedSlot
      Marshal.WriteInt64(view, 32, clock.ElapsedTicks);           // requestedTime (unused by the host)
      SetEvent(doorbell);
    }
    timeEndPeriod(1);
    UnmapViewOfFile(view);
    CloseHandle(doorbell);
    CloseHandle(mapping);
    if (waited < 0) return "error: the host never set its steady flag";
    return fresh + " " + held + " " + late + " " + torn + " " + waited;
  }

  // Also plays the core, from the first tick (no steady wait), and tracks the texture the core would
  // show: Fresh k -> k; Held / Late keep the shown one. Returns "shownRing fresh held late torn settledRing":
  // settledRing is the ring shown once the page has been Held for 30 ticks in a row (the picture of a page
  // that stopped, before the host's paint-liveness probe repaints it about 1.5 s later, #1607).
  public static string DriveAndTrack(string ctl, string bell, int ticks) {
    IntPtr mapping = OpenFileMappingW(0x0006, false, ctl);
    if (mapping == IntPtr.Zero) return "error: control block not found";
    IntPtr view = MapViewOfFile(mapping, 0x0006, 0, 0, (UIntPtr)64);
    IntPtr doorbell = OpenEventW(0x0002, false, bell);
    if (view == IntPtr.Zero || doorbell == IntPtr.Zero) { CloseHandle(mapping); return "error: map or doorbell failed"; }
    timeBeginPeriod(1);
    var clock = System.Diagnostics.Stopwatch.StartNew();
    long fresh = 0, held = 0, late = 0, torn = 0; int shown = -1; int settled = -1; int heldRun = 0;
    for (long slot = 1; slot <= ticks; slot++) {
      long due = slot * 1000 / 60;
      while (clock.ElapsedMilliseconds < due) System.Threading.Thread.Sleep(1);
      if (slot > 1) {
        int s1 = Marshal.ReadInt32(view, 40);
        long begin = Marshal.ReadInt64(view, 48);
        int outcome = Marshal.ReadInt32(view, 56);
        int ring = Marshal.ReadInt32(view, 60);
        int s2 = Marshal.ReadInt32(view, 40);
        if ((s1 & 1) != 0 || s1 != s2) torn++;
        else if (begin == slot - 1 && outcome == 1 && ring >= 0 && ring < 3) { fresh++; shown = ring; heldRun = 0; }
        else if (begin == slot - 1 && outcome == 2) { held++; if (++heldRun == 30 && settled < 0) settled = shown; }
        else late++;
      }
      Marshal.WriteInt64(view, 24, slot);
      Marshal.WriteInt64(view, 32, clock.ElapsedTicks);
      SetEvent(doorbell);
    }
    timeEndPeriod(1);
    UnmapViewOfFile(view);
    CloseHandle(doorbell);
    CloseHandle(mapping);
    return shown + " " + fresh + " " + held + " " + late + " " + torn + " " + settled;
  }
}
'@

Add-Type -TypeDefinition @'
using System;
using System.IO;
using System.Text;
public static class CvpOgrafPipe {
  static byte[] ReadExact(Stream s, int n, int timeoutMs) {
    var buffer = new byte[n]; int got = 0; var clock = System.Diagnostics.Stopwatch.StartNew();
    while (got < n) {
      var read = s.ReadAsync(buffer, got, n - got);
      int left = Math.Max(1, timeoutMs - (int)clock.ElapsedMilliseconds);
      if (!read.Wait(left)) return null;
      if (read.Result == 0) return null;
      got += read.Result;
    }
    return buffer;
  }
  // One frame (4-byte little-endian length + UTF-8 JSON), or null on timeout / EOF.
  public static string ReadFrame(Stream s, int timeoutMs) {
    byte[] header = ReadExact(s, 4, timeoutMs);
    if (header == null) return null;
    int length = BitConverter.ToInt32(header, 0);
    if (length < 0 || length > (1 << 20)) return null;
    if (length == 0) return "";
    byte[] body = ReadExact(s, length, timeoutMs);
    return body == null ? null : Encoding.UTF8.GetString(body);
  }
  public static void WriteFrame(Stream s, string json) {
    byte[] body = Encoding.UTF8.GetBytes(json);
    s.Write(BitConverter.GetBytes(body.Length), 0, 4);
    s.Write(body, 0, body.Length);
    s.Flush();
  }
}
'@

# Runs the host with stdin held open (EOF means quit) and stderr captured. $during runs once, $atMs after start.
function Invoke-Host([string[]]$arguments, [hashtable]$environment, [int]$timeoutMs, [int]$atMs = 0, [scriptblock]$during = $null) {
  $info = New-Object System.Diagnostics.ProcessStartInfo
  $info.FileName = $HostPath
  $info.Arguments = ($arguments | ForEach-Object { if ($_ -match '[\s"]') { '"' + ($_ -replace '"', '\"') + '"' } else { $_ } }) -join ' '
  $info.UseShellExecute = $false
  $info.RedirectStandardInput = $true
  $info.RedirectStandardError = $true
  $info.RedirectStandardOutput = $true
  $info.CreateNoWindow = $true
  $info.WorkingDirectory = Split-Path -Parent $HostPath
  $info.Environment['COREVIDEO_BROWSER_PROFILE_DIR'] = $profileDir
  foreach ($key in $environment.Keys) { $info.Environment[$key] = [string]$environment[$key] }
  $process = [System.Diagnostics.Process]::Start($info)
  $stderr = $process.StandardError.ReadToEndAsync()
  $stdout = $process.StandardOutput.ReadToEndAsync()
  $duringResult = $null
  if ($during -ne $null -and $atMs -gt 0) {
    if (-not $process.WaitForExit($atMs)) { $duringResult = & $during $process }
  }
  if (-not $process.WaitForExit($timeoutMs)) {
    try { $process.Kill() } catch { }
    $process.WaitForExit()
    Fail "the host did not exit within $timeoutMs ms (killed)"
  }
  $process.StandardInput.Close()
  [pscustomobject]@{ ExitCode = $process.ExitCode; Stderr = $stderr.Result + $stdout.Result; During = $duringResult; Pid = $process.Id;
    StartTime = $process.StartTime; ExitTime = $process.ExitTime }
}

# The CEF subprocesses still running whose parent is $hostPid (a host this script started).
function Get-Orphans([int]$hostPid) {
  @(Get-CimInstance Win32_Process -Filter "Name = 'corevideo-browser-host.exe'" | Where-Object { $_.ParentProcessId -eq $hostPid })
}

function Get-FinalCounter([string]$log, [string]$name) {
  $line = ($log -split "`n") | Where-Object { $_ -match 'final counters' } | Select-Object -Last 1
  if ($line -and $line -match "[ ]$name=(-?\d+)") { return [int64]$Matches[1] }
  $null
}

function Get-CefChildren([int]$hostPid) {
  $all = Get-CimInstance Win32_Process -Filter "Name = 'corevideo-browser-host.exe'"
  $tree = @{}; $tree[[uint32]$hostPid] = $true
  $changed = $true
  while ($changed) {
    $changed = $false
    foreach ($p in $all) { if ($tree.ContainsKey([uint32]$p.ParentProcessId) -and -not $tree.ContainsKey([uint32]$p.ProcessId)) { $tree[[uint32]$p.ProcessId] = $true; $changed = $true } }
  }
  @($all | Where-Object { $tree.ContainsKey([uint32]$_.ProcessId) -and $_.ProcessId -ne $hostPid })
}

function Read-Counter([string]$bmp) {
  $bytes = [System.IO.File]::ReadAllBytes($bmp)
  $offset = [BitConverter]::ToInt32($bytes, 10)
  $w = [BitConverter]::ToInt32($bytes, 18)
  $h = [BitConverter]::ToInt32($bytes, 22)
  if ($h -ge 0) { throw "expected a top-down BMP" }
  $px = { param($x, $y) $bytes[$offset + (($y * $w + $x) * 4) + 2] }  # red channel
  $value = [uint64]0
  for ($b = 0; $b -lt 32; $b++) {
    $valid = & $px ($b * 8 + 4) 12
    $expectWhite = ($b % 2) -eq 0
    if (($valid -gt 128) -ne $expectWhite) { return $null }
    if ((& $px ($b * 8 + 4) 4) -gt 128) { $value = $value -bor ([uint64]1 -shl $b) }
  }
  $value
}

function Get-DumpField([string]$log, [string]$name) {
  $line = ($log -split "`n") | Where-Object { $_ -match 'DUMP begins=' } | Select-Object -First 1
  if ($line -and $line -match "[ ]$name=(\d+)") { return [int64]$Matches[1] }
  $null
}

# The adapter the host picks by default, from a short self-clocked run (for the ring arguments).
function Get-HostLuid {
  $probe = Invoke-Host @('--url', $pageUrl, '--width', $Width, '--height', $Height, '--free-run-fps', '30',
      '--dump-bmp', (Join-Path $Out 'probe.bmp'), '--dump-after-ms', '60000', '--exit-after-ms', '2500') @{} 30000
  if ($probe.Stderr -match 'adapter luid (-?\d+),(\d+)') { return "$($Matches[1]):$($Matches[2])" }
  $null
}

Write-Host "browser-host self-test: $HostPath" -ForegroundColor Cyan
Write-Host "  evidence + isolated profile: $Out"

if ($Ograf) {
  Write-Host "[ograf] harness mode: this script plays the core end of the control pipe"
  $luid = Get-HostLuid
  if (-not $luid) { Fail 'could not learn the adapter LUID' }
  else {
    $revision = '00000000000000c1'
    $cache = Join-Path $Out 'ograf-cache'
    $package = Join-Path $cache $revision
    New-Item -ItemType Directory -Force -Path $package | Out-Null
    Copy-Item -Path (Join-Path $PSScriptRoot 'assets\ograf\counter\*') -Destination $package -Recurse -Force
    $ordinal = 6; $generation = Get-Random -Minimum 1000 -Maximum 900000
    $pipeName = "CoreVideoPro.ograf.$PID.$ordinal.$generation"
    $server = New-Object System.IO.Pipes.NamedPipeServerStream($pipeName, [System.IO.Pipes.PipeDirection]::InOut, 1,
      [System.IO.Pipes.PipeTransmissionMode]::Byte, [System.IO.Pipes.PipeOptions]::Asynchronous)
    $bmp = Join-Path $Out 'ograf.bmp'
    $arguments = @('--ograf-harness', '--control-pipe', "\\.\pipe\$pipeName", '--ograf-cache', $cache,
      '--profile-key', 'ograf-selftest', '--width', $Width, '--height', $Height, '--core-pid', $PID, '--ordinal', $ordinal,
      '--generation', $generation, '--adapter-luid', $luid, '--free-run-fps', '60', '--dump-bmp', $bmp,
      '--dump-after-ms', '9000', '--exit-after-ms', '40000')
    $result = Invoke-Host $arguments @{} 60000 100 {
      param($process)
      $log = New-Object System.Collections.Generic.List[string]
      $wait = $server.WaitForConnectionAsync()
      if (-not $wait.Wait(10000)) { $log.Add('error: the host never connected'); return $log }
      $log.Add('connected')
      $ready = [CvpOgrafPipe]::ReadFrame($server, 20000)
      $log.Add("ready: $ready")
      $load = @{ op = 'load'; seq = 1; instanceId = 'og-selftest'; moduleUrl = "/r/$revision/graphic.mjs"; data = @{ corner = 'tl' };
        renderCharacteristics = @{ resolution = @{ width = $Width; height = $Height }; frameRate = 60 }; hidden = $true }
      [CvpOgrafPipe]::WriteFrame($server, ($load | ConvertTo-Json -Depth 6 -Compress))
      $log.Add("load: " + [CvpOgrafPipe]::ReadFrame($server, 15000))
      [CvpOgrafPipe]::WriteFrame($server, '{"op":"show","instanceId":"og-selftest"}')
      [CvpOgrafPipe]::WriteFrame($server, '{"op":"action","seq":2,"instanceId":"og-selftest","method":"playAction","params":{}}')
      $log.Add("play: " + [CvpOgrafPipe]::ReadFrame($server, 15000))
      [CvpOgrafPipe]::WriteFrame($server, '{"op":"action","seq":3,"instanceId":"og-none","method":"playAction","params":{}}')
      $log.Add("unknown: " + [CvpOgrafPipe]::ReadFrame($server, 15000))
      Start-Sleep -Seconds 10
      try { $process.StandardInput.WriteLine('quit') } catch { }
      $log
    }
    $server.Dispose()
    Set-Content -LiteralPath (Join-Path $Out 'ograf.log') -Value ($result.Stderr + "`n" + ($result.During -join "`n")) -Encoding utf8
    $during = @($result.During)
    foreach ($line in $during) { Write-Host "  core end: $line" -ForegroundColor DarkGray }
    if ($result.ExitCode -eq 0) { Pass 'exit 0 (quit on stdin)' } else { Fail "exit code $($result.ExitCode)" }
    if (($during | Where-Object { $_ -like 'ready: *"op":"ready"*' })) { Pass 'the harness reported ready' } else { Fail 'no ready frame' }
    if (($during | Where-Object { $_ -like 'load: *"seq":1*"statusCode":200*' })) { Pass 'load -> 200' } else { Fail 'load did not answer 200' }
    if (($during | Where-Object { $_ -like 'play: *"seq":2*"statusCode":200*' })) { Pass 'playAction -> 200' } else { Fail 'playAction did not answer 200' }
    if (($during | Where-Object { $_ -like 'unknown: *"seq":3*"statusCode":404*' })) { Pass 'an unknown instance -> 404' } else { Fail 'an unknown instance did not answer 404' }
    $counter = if (Test-Path $bmp) { Read-Counter $bmp } else { $null }
    if ($null -ne $counter -and $counter -ge 60) { Pass "the counter graphic drew frame $counter at the dump" } else { Fail "the dumped counter is '$counter', expected >= 60" }

    Write-Host "[ograf] the core closes the pipe: exit 10"
    $generation2 = $generation + 1
    $pipeName2 = "CoreVideoPro.ograf.$PID.$ordinal.$generation2"
    $server2 = New-Object System.IO.Pipes.NamedPipeServerStream($pipeName2, [System.IO.Pipes.PipeDirection]::InOut, 1,
      [System.IO.Pipes.PipeTransmissionMode]::Byte, [System.IO.Pipes.PipeOptions]::Asynchronous)
    $arguments2 = $arguments.Clone()
    $arguments2[2] = "\\.\pipe\$pipeName2"
    $arguments2[16] = $generation2
    $result2 = Invoke-Host $arguments2 @{} 60000 100 {
      param($process)
      $wait = $server2.WaitForConnectionAsync()
      if (-not $wait.Wait(10000)) { return 'error: the host never connected' }
      [void][CvpOgrafPipe]::ReadFrame($server2, 20000)
      $server2.Dispose()
      'closed'
    }
    Set-Content -LiteralPath (Join-Path $Out 'ograf-pipe-lost.log') -Value $result2.Stderr -Encoding utf8
    if ($result2.ExitCode -eq 10) { Pass 'exit 10 when the control pipe closed' } else { Fail "exit code $($result2.ExitCode) after the pipe closed, expected 10" }
  }
}
elseif ($LatePaint) {
  Write-Host "[late paint] page stops at frame 60; paint 60 lands after the core's read (COREVIDEO_BROWSER_TEST_LATE_PAINT=60)"
  $luid = Get-HostLuid
  if (-not $luid) { Fail 'could not learn the adapter LUID' }
  else {
    $ordinal = 5; $generation = Get-Random -Minimum 1000 -Maximum 900000
    $base = "Local\CoreVideoPro.browser.$PID.$ordinal.$generation"
    $bmp = Join-Path $Out 'late.bmp'
    $result = Invoke-Host @('--url', ($pageUrl + '?stopAfter=60'), '--width', $Width, '--height', $Height, '--core-pid', $PID,
        '--ordinal', $ordinal, '--generation', $generation, '--adapter-luid', $luid, '--dump-bmp', $bmp,
        '--dump-after-ms', '9000', '--exit-after-ms', '30000') @{ COREVIDEO_BROWSER_TEST_LATE_PAINT = '60' } 60000 300 {
      param($process)
      $text = 'error: control block never appeared'
      for ($i = 0; $i -lt 50 -and $text.StartsWith('error: control block'); $i++) {
        $text = [CvpRing]::DriveAndTrack("$base.ctl", "$base.bell", 660)
        if ($text.StartsWith('error: control block')) { Start-Sleep -Milliseconds 100 }
      }
      try { $process.StandardInput.WriteLine('quit') } catch { }
      $text
    }
    Set-Content -LiteralPath (Join-Path $Out 'late.log') -Value $result.Stderr -Encoding utf8
    if ($result.ExitCode -eq 0) { Pass 'exit 0' } else { Fail "exit code $($result.ExitCode)" }
    $hookRing = if ($result.Stderr -match 'TEST hook: paint 60 \(ring (\d)\)') { [int]$Matches[1] } else { $null }
    $counter = if (Test-Path $bmp) { Read-Counter $bmp } else { $null }
    $repeats = Get-DumpField $result.Stderr 'repeats'
    if ($null -eq $hookRing) { Fail 'the late-paint hook never fired (paint 60)' } else { Pass "paint 60 went to ring $hookRing and its slot answered NoChange" }
    if ($counter -eq 60) { Pass 'the newest ring texture holds frame 60' } else { Fail "the dumped counter is '$counter', expected 60" }
    if ($repeats -ge 1) { Pass "repeats=$repeats (Painted re-published on the next unpainted slot)" } else { Fail "repeats=$repeats, expected >= 1" }
    if ([string]$result.During -match '^(-?\d+) (\d+) (\d+) (\d+) (\d+) (-?\d+)$') {
      $shown = [int]$Matches[1]; $settled = [int]$Matches[6]
      Write-Host "  core view: settled on ring $settled, ends on ring $shown, fresh=$($Matches[2]) held=$($Matches[3]) late=$($Matches[4]) torn=$($Matches[5])"
      # Not the ring it ends on: the paint-liveness probes repaint the stopped page (same frame 60) into other slots.
      if ($null -ne $hookRing -and $settled -eq $hookRing) { Pass 'once the page stopped the core showed the final frame (ring of paint 60)' } else { Fail "once the page stopped the core showed ring $settled, not paint 60's ring $hookRing (stale frame)" }
    } else { Fail "core drive: $($result.During)" }
  }
}
elseif ($QuitAtStartup) {
  Write-Host "[quit at start-up] stdin closed 1, 100, 300, 600, 1000 and 1500 ms after spawn"
  foreach ($delay in 1, 100, 300, 600, 1000, 1500) {
    $result = Invoke-Host @('--url', $pageUrl, '--width', $Width, '--height', $Height, '--free-run-fps', '60',
        '--dump-bmp', (Join-Path $Out 'quit.bmp'), '--dump-after-ms', '60000') @{} 7500 $delay {
      param($process)
      $process.StandardInput.Close()
      $null
    }
    Add-Content -LiteralPath (Join-Path $Out 'quit.log') -Value "=== stdin closed at $delay ms`n$($result.Stderr)" -Encoding utf8
    Start-Sleep -Milliseconds 1500
    $orphans = @(Get-CimInstance Win32_Process -Filter "Name = 'corevideo-browser-host.exe'" | Where-Object { $_.ParentProcessId -eq $result.Pid })
    $hung = $result.Stderr -match 'terminating|did not close'
    if ($result.ExitCode -eq 0 -and -not $hung -and $orphans.Count -eq 0) { Pass "closed at $delay ms: exit 0, clean CEF shutdown, no orphan subprocess" }
    else { Fail "closed at $delay ms: exit $($result.ExitCode), watchdog/close warning=$hung, orphans=$($orphans.Count)" }
    foreach ($o in $orphans) { try { Stop-Process -Id $o.ProcessId -Force } catch { } }
  }
}
elseif ($DeviceRemoved) {
  Write-Host "[device removed] simulated removal after 5 s"
  $result = Invoke-Host @('--url', $pageUrl, '--width', $Width, '--height', $Height, '--free-run-fps', '60',
      '--dump-bmp', (Join-Path $Out 'device-removed.bmp'), '--dump-after-ms', '4000', '--exit-after-ms', '20000') `
    @{ COREVIDEO_BROWSER_TEST_REMOVE_DEVICE_AFTER_MS = '5000' } 30000
  Set-Content -LiteralPath (Join-Path $Out 'device-removed.log') -Value $result.Stderr -Encoding utf8
  if ($result.ExitCode -eq 8) { Pass 'exit 8 (device removed)' } else { Fail "exit code $($result.ExitCode), expected 8" }
  if ($result.Stderr -match 'browser-host: device removed, new generation (\d+)') { Pass "stderr: $($Matches[0])" } else { Fail 'no "browser-host: device removed, new generation" line on stderr' }
  if ($result.Stderr -match 'simulated by the test hook') { Pass 'removal came from the test hook' } else { Fail 'the exit reason does not name the test hook' }
}
elseif ($GpuKill) {
  foreach ($case in @(@{ Name = 'animating'; Url = $pageUrl }, @{ Name = 'static'; Url = ($pageUrl + '?stopAfter=60') })) {
    Write-Host "[gpu kill, $($case.Name) page] kill this host's own gpu-process child 10 s in; expect exit 9 within 8 s"
    $result = Invoke-Host @('--url', $case.Url, '--width', $Width, '--height', $Height, '--free-run-fps', '60',
        '--dump-bmp', (Join-Path $Out "gpukill-$($case.Name).bmp"), '--dump-after-ms', '9000', '--exit-after-ms', '40000') @{} 60000 10000 {
      param($process)
      # Only a DIRECT child of the host this script started, with --type=gpu-process: nothing else is touched.
      $gpu = @(Get-CimInstance Win32_Process -Filter "Name = 'corevideo-browser-host.exe'" |
          Where-Object { $_.ParentProcessId -eq $process.Id -and $_.CommandLine -match '--type=gpu-process' })
      if ($gpu.Count -ne 1) { return [pscustomobject]@{ Error = "expected one gpu-process child of host $($process.Id), saw $($gpu.Count)" } }
      $killedAt = Get-Date
      Stop-Process -Id $gpu[0].ProcessId -Force
      [pscustomobject]@{ Error = $null; KilledAt = $killedAt; GpuPid = $gpu[0].ProcessId }
    }
    Set-Content -LiteralPath (Join-Path $Out "gpukill-$($case.Name).log") -Value $result.Stderr -Encoding utf8
    $kill = $result.During
    if ($null -eq $kill -or $kill.Error) { Fail "$($case.Name): $(if ($kill) { $kill.Error } else { 'the host exited before the kill' })"; continue }
    Pass "$($case.Name): killed gpu-process $($kill.GpuPid) (child of host $($result.Pid))"
    $seconds = ($result.ExitTime - $kill.KilledAt).TotalSeconds
    if ($result.ExitCode -eq 9) { Pass "$($case.Name): exit 9 (CEF stopped painting)" } else { Fail "$($case.Name): exit code $($result.ExitCode), expected 9" }
    if ($seconds -le 8) { Pass ("{0}: exited {1:N1} s after the kill" -f $case.Name, $seconds) } else { Fail ("{0}: exited {1:N1} s after the kill, expected <= 8 s" -f $case.Name, $seconds) }
    if ($result.Stderr -match 'GPU process RELAUNCHED') { Pass "$($case.Name): the GPU relaunch was seen (OnBeforeChildProcessLaunch)" }
    else { Write-Host "  note: no GPU relaunch line (Chromium did not relaunch before the host gave up); the idle probe found it" }
    if ($result.Stderr -match 'final counters .*probes=(\d+) probesAnswered=(\d+) probeTimeouts=(\d+)') { Write-Host "  probes=$($Matches[1]) answered=$($Matches[2]) timeouts=$($Matches[3])" }
    Start-Sleep -Milliseconds 2000
    $orphans = Get-Orphans $result.Pid
    if ($orphans.Count -eq 0) { Pass "$($case.Name): no CEF subprocess left behind" } else { Fail "$($case.Name): $($orphans.Count) CEF subprocess(es) of host $($result.Pid) still running" }
    foreach ($o in $orphans) { try { Stop-Process -Id $o.ProcessId -Force } catch { } }
  }
}
elseif ($BusyPage) {
  Write-Host "[busy page] a 5 s synchronous JS loop at frame 600, then animating again; must not be judged dead"
  $bmp = Join-Path $Out 'busy.bmp'
  $result = Invoke-Host @('--url', ($pageUrl + '?busyAt=600&busyMs=5000'), '--width', $Width, '--height', $Height,
      '--free-run-fps', '60', '--dump-bmp', $bmp, '--dump-after-ms', '24000', '--exit-after-ms', '25000') @{} 60000
  Set-Content -LiteralPath (Join-Path $Out 'busy.log') -Value $result.Stderr -Encoding utf8
  if ($result.ExitCode -eq 0) { Pass 'exit 0 (the busy page was not judged dead)' } else { Fail "exit code $($result.ExitCode), expected 0" }
  $probes = Get-FinalCounter $result.Stderr 'probes'
  $answered = Get-FinalCounter $result.Stderr 'probesAnswered'
  $timeouts = Get-FinalCounter $result.Stderr 'probeTimeouts'
  $slowest = Get-FinalCounter $result.Stderr 'slowestProbeMs'
  $stale = Get-FinalCounter $result.Stderr 'stale'
  $stalls = Get-FinalCounter $result.Stderr 'stalls'
  Write-Host "  probes=$probes answered=$answered probeTimeouts=$timeouts slowestProbeMs=$slowest stale=$stale stalls=$stalls"
  if ($timeouts -eq 0) { Pass 'probeTimeouts=0 (Chromium re-delivered the frame while the page was busy)' } else { Fail "probeTimeouts=$timeouts, expected 0" }
  if ($probes -ge 1) { Pass "probes=$probes (the busy window was probed)" } else { Fail "probes=${probes}: the 5 s busy window was never probed" }
  $counter = if (Test-Path $bmp) { Read-Counter $bmp } else { $null }
  if ($null -ne $counter -and $counter -gt 900) { Pass "the page animated again after the busy loop (counter $counter)" } else { Fail "the dumped counter is '$counter', expected > 900" }
}
elseif ($PaintsStop) {
  Write-Host "[paints stop] COREVIDEO_BROWSER_TEST_DROP_PAINTS_AFTER_MS=10000 on the animating page; expect exit 9 within 8 s"
  $result = Invoke-Host @('--url', $pageUrl, '--width', $Width, '--height', $Height, '--free-run-fps', '60',
      '--dump-bmp', (Join-Path $Out 'paints-stop.bmp'), '--dump-after-ms', '9000', '--exit-after-ms', '40000') `
    @{ COREVIDEO_BROWSER_TEST_DROP_PAINTS_AFTER_MS = '10000' } 60000
  Set-Content -LiteralPath (Join-Path $Out 'paints-stop.log') -Value $result.Stderr -Encoding utf8
  if ($result.ExitCode -eq 9) { Pass 'exit 9 (CEF stopped painting)' } else { Fail "exit code $($result.ExitCode), expected 9" }
  if ($result.Stderr -match 'TEST hook: ignoring every paint') { Pass 'the hook fired' } else { Fail 'the drop-paints hook never fired' }
  if ($result.Stderr -match 'exiting \(code=9\): (.*)') { Pass "reason: $($Matches[1].Trim())" }
  $probes = Get-FinalCounter $result.Stderr 'probes'
  $timeouts = Get-FinalCounter $result.Stderr 'probeTimeouts'
  if ($probes -ge 1 -and $timeouts -ge 5) { Pass "probes=$probes probeTimeouts=$timeouts (asked, repeated, gave up)" } else { Fail "probes=$probes probeTimeouts=$timeouts, expected >= 1 and >= 5" }
  # The hook's clock starts when the writer is built, just after the process starts: an upper bound.
  $seconds = ($result.ExitTime - $result.StartTime).TotalSeconds - 10
  if ($seconds -le 8) { Pass ("exited {0:N1} s after paints stopped" -f $seconds) } else { Fail ("exited {0:N1} s after paints stopped, expected <= 8 s" -f $seconds) }
  Start-Sleep -Milliseconds 2000
  $orphans = Get-Orphans $result.Pid
  if ($orphans.Count -eq 0) { Pass 'no CEF subprocess left behind' } else { Fail "$($orphans.Count) CEF subprocess(es) still running" }
  foreach ($o in $orphans) { try { Stop-Process -Id $o.ProcessId -Force } catch { } }
}
elseif ($StaticPage) {
  Write-Host "[static page] frame-counter.html?stopAfter=60 for 25 s (paint-liveness probes must all be answered)"
  $bmp = Join-Path $Out 'static.bmp'
  $result = Invoke-Host @('--url', ($pageUrl + '?stopAfter=60'), '--width', $Width, '--height', $Height, '--free-run-fps', '60',
      '--dump-bmp', $bmp, '--dump-after-ms', '24000', '--exit-after-ms', '25000') @{} 60000
  Set-Content -LiteralPath (Join-Path $Out 'static.log') -Value $result.Stderr -Encoding utf8
  if ($result.ExitCode -eq 0) { Pass 'exit 0 (never judged dead)' } else { Fail "exit code $($result.ExitCode)" }
  $paints = Get-DumpField $result.Stderr 'paints'
  $nochange = Get-DumpField $result.Stderr 'nochange'
  $dropped = Get-DumpField $result.Stderr 'dropped'
  $probes = Get-DumpField $result.Stderr 'probes'
  $answered = Get-DumpField $result.Stderr 'probesAnswered'
  $timeouts = Get-DumpField $result.Stderr 'probeTimeouts'
  $stale = Get-DumpField $result.Stderr 'stale'
  $slowest = Get-DumpField $result.Stderr 'slowestProbeMs'
  $counter = if (Test-Path $bmp) { Read-Counter $bmp } else { $null }
  if ($counter -eq 60) { Pass 'the page stopped at frame 60' } else { Fail "the dumped counter is '$counter', expected 60" }
  # Each answered probe is one repaint of the unchanged page.
  if ($null -ne $paints -and $null -ne $probes -and $paints -le 90 + $probes) { Pass "paints=$paints (the page stopped; $probes of them may be probe repaints)" } else { Fail "paints=$paints, expected <= 90 + probes ($probes) for a page that stops after 60 frames" }
  if ($null -ne $nochange -and $nochange -ge 600) { Pass "nochange=$nochange (held, not late)" } else { Fail "nochange=$nochange, expected >= 600" }
  if ($dropped -eq 0) { Pass 'dropped=0' } else { Fail "dropped=$dropped" }
  if ($null -ne $probes -and $probes -ge 10) { Pass "probes=$probes answered=$answered slowest=${slowest} ms" } else { Fail "probes=$probes, expected >= 10 over 24 s of a static page" }
  if ($timeouts -eq 0) { Pass 'probeTimeouts=0 (every probe answered within 300 ms)' } else { Fail "probeTimeouts=$timeouts, expected 0" }
  if ($stale -eq 0) { Pass 'stale=0 (never published Late for a probe)' } else { Fail "stale=$stale, expected 0" }
  # #1609: the page's 60 frames are an animation that ends; its NoChange slots are holds, never missed frames.
  $ended = ($result.Stderr -split "`n") | Where-Object { $_ -match 'animation ended: (\d+) NoChange slot\(s\) up to slot (\d+)' } | Select-Object -First 1
  $missed = Get-DumpField $result.Stderr 'missed'
  if ($ended) { Pass "the animation's end counted held: $($ended.Trim() -replace '^.*animation ended', 'animation ended') (missed=$missed)" }
  else { Fail 'no "animation ended" line: the end of the page''s animation was not judged a hold' }
  if ($ended -match 'up to slot (\d+)') {
    $endSlot = [int64]$Matches[1]
    $after = @(($result.Stderr -split "`n") | Where-Object { $_ -match 'missed frame #\d+: \d+ NoChange slot\(s\) before slot (\d+)' -and [int64]$Matches[1] -ge $endSlot })
    if ($after.Count -eq 0) { Pass 'no missed frame after the animation ended' } else { Fail "missed frames after the animation ended: $($after[0].Trim())" }
  }
}
elseif ($SkipFrame) {
  Write-Host "[skip frame] the first paint 15 s in is skipped (COREVIDEO_BROWSER_TEST_SKIP_PAINT_AFTER_MS=15000); the page stops at frame 1800"
  $luid = Get-HostLuid
  if (-not $luid) { Fail 'could not learn the adapter LUID' }
  else {
    $ordinal = 6; $generation = Get-Random -Minimum 1000 -Maximum 900000
    $base = "Local\CoreVideoPro.browser.$PID.$ordinal.$generation"
    $result = Invoke-Host @('--url', ($pageUrl + '?stopAfter=1800'), '--width', $Width, '--height', $Height, '--core-pid', $PID,
        '--ordinal', $ordinal, '--generation', $generation, '--adapter-luid', $luid, '--exit-after-ms', '65000') `
      @{ COREVIDEO_BROWSER_TEST_SKIP_PAINT_AFTER_MS = '15000' } 90000 1500 {
      param($process)
      $text = 'error: control block never appeared'
      for ($i = 0; $i -lt 50 -and $text.StartsWith('error: control block'); $i++) {
        $text = [CvpRing]::DriveLikeTheCore("$base.ctl", "$base.bell", 2100)
        if ($text.StartsWith('error: control block')) { Start-Sleep -Milliseconds 100 }
      }
      try { $process.StandardInput.WriteLine('quit') } catch { }
      $text
    }
    Set-Content -LiteralPath (Join-Path $Out 'skip.log') -Value $result.Stderr -Encoding utf8
    if ($result.ExitCode -eq 0) { Pass 'exit 0 (quit on stdin)' } else { Fail "exit code $($result.ExitCode)" }
    $lines = $result.Stderr -split "`n"
    $skippedSlot = if ($result.Stderr -match 'TEST hook: paint for slot (\d+) skipped') { [int64]$Matches[1] } else { $null }
    $steadyLine = $lines | Where-Object { $_ -match '\] steady \(' } | Select-Object -First 1
    if ($steadyLine) { Write-Host "  $($steadyLine.Trim())" }
    if ($null -eq $skippedSlot) { Fail 'the skip-paint hook never fired' } else { Pass "the paint for slot $skippedSlot was skipped" }
    if ($steadyLine -and $null -ne $skippedSlot -and $result.Stderr.IndexOf($steadyLine) -lt $result.Stderr.IndexOf('TEST hook: paint for slot')) { Pass 'the skip came after steady (the core would count it)' }
    else { Fail 'the skip did not come after the steady line' }
    $missedLines = @($lines | Where-Object { $_ -match 'missed frame #' })
    foreach ($line in $missedLines) { Write-Host "  $($line.Trim())" -ForegroundColor DarkGray }
    $ours = @($missedLines | Where-Object { $_ -match 'missed frame #\d+: (\d+) NoChange slot\(s\) before slot (\d+)' -and [int64]$Matches[2] -eq $skippedSlot + 1 -and [int64]$Matches[1] -eq 1 })
    if ($ours.Count -eq 1) { Pass "slot $skippedSlot counted as exactly one missed frame (the core counts it Late)" }
    else { Fail "no 'missed frame #n: 1 NoChange slot(s) before slot $($skippedSlot + 1)' line: the skipped frame of an animating page was not counted missed" }
    $missed = Get-FinalCounter $result.Stderr 'missed'
    $missedAtSteady = Get-FinalCounter $result.Stderr 'missedAtSteady'
    if ($null -ne $missed -and $null -ne $missedAtSteady -and $missed - $missedAtSteady -ge 1) {
      $extra = $missed - $missedAtSteady - 1
      Pass "missed after steady = $($missed - $missedAtSteady)$(if ($extra -gt 0) { " ($extra more: real misses on this box, listed above)" })"
    } else { Fail "final counters missed=$missed missedAtSteady=${missedAtSteady}: the skipped frame was not counted after steady" }
    $ended = $lines | Where-Object { $_ -match 'animation ended: \d+ NoChange slot\(s\) up to slot (\d+)' -and [int64]$Matches[1] -gt $skippedSlot } | Select-Object -First 1
    if ($ended) { Pass "the animation's end counted held: $($ended.Trim() -replace '^.*animation ended', 'animation ended')" }
    else { Fail 'no "animation ended" line after the skip: the page stopping at frame 1800 was not judged a hold' }
    if ($ended -match 'up to slot (\d+)') {
      $endSlot = [int64]$Matches[1]
      $after = @($missedLines | Where-Object { $_ -match 'before slot (\d+)' -and [int64]$Matches[1] -ge $endSlot })
      if ($after.Count -eq 0) { Pass 'no missed frame after the animation ended' } else { Fail "missed frames after the animation ended: $($after[0].Trim())" }
    }
    if ([string]$result.During -match '^(\d+) (\d+) (\d+) (\d+) (\d+)$') {
      Write-Host "  doorbell ticks after steady: fresh=$($Matches[1]) held=$($Matches[2]) late=$($Matches[3]) torn=$($Matches[4])"
      if ([int]$Matches[2] -ge 1) { Pass "the core read NoChange $($Matches[2]) time(s) (the skipped slot and the stopped page)" } else { Fail 'the core never read NoChange' }
    } else { Fail "doorbell drive: $($result.During)" }
  }
}
else {
  Write-Host "[0/3] the BR-1 bridge spawn line is refused (Task 5 deleted the bridge)"
  $refused = Invoke-Host @('--url', $pageUrl, '--width', $Width, '--height', $Height, '--fps', '30', '--shm',
      "Local\CoreVideoPro.browser.$PID.99") @{} 30000
  if ($refused.ExitCode -eq 1 -and $refused.Stderr -match "unknown argument '--fps'") { Pass "BR-1 line refused: exit 1, unknown argument '--fps'" }
  else { Fail "BR-1 line: exit $($refused.ExitCode), stderr: $($refused.Stderr.Trim())" }

  Write-Host "[1/3] self-clocked at 60 fps, BMP dump at 8 s"
  $bmp = Join-Path $Out 'frame.bmp'
  $result = Invoke-Host @('--url', $pageUrl, '--width', $Width, '--height', $Height, '--free-run-fps', '60',
      '--dump-bmp', $bmp, '--dump-after-ms', '8000', '--exit-after-ms', '9000') @{} 30000 6000 {
    param($process)
    Get-CefChildren $process.Id
  }
  Set-Content -LiteralPath (Join-Path $Out 'run1.log') -Value $result.Stderr -Encoding utf8
  if ($result.ExitCode -eq 0) { Pass 'exit 0' } else { Fail "exit code $($result.ExitCode)" }
  $counter = if (Test-Path $bmp) { Read-Counter $bmp } else { $null }
  $paints = Get-DumpField $result.Stderr 'paints'
  $begins = Get-DumpField $result.Stderr 'begins'
  if ($null -eq $counter) { Fail 'the BMP did not decode as frame-counter.html (validity row wrong or no dump)' }
  elseif ($counter -lt 240) { Fail "the rAF counter is $counter, expected >= 240 after ~8 s at 60 fps" }
  else { Pass "rAF counter $counter (paints=$paints begins=$begins)" }
  if ($null -ne $counter -and $null -ne $paints -and [math]::Abs([int64]$counter - $paints) -gt 10) {
    Fail "rAF counter $counter and paints $paints differ by more than 10 (one paint per begin frame broken)"
  }
  if ($result.Stderr -notmatch 'sandbox on') { Fail 'the host did not report "sandbox on"' } else { Pass 'host reports sandbox on' }
  $children = @($result.During)
  $renderer = @($children | Where-Object { $_.CommandLine -match '--type=renderer' })
  $gpu = @($children | Where-Object { $_.CommandLine -match '--type=gpu-process' })
  $unsandboxed = @($children | Where-Object { $_.CommandLine -match '--no-sandbox' })
  if ($renderer.Count -ge 1 -and $gpu.Count -ge 1) { Pass "CEF subprocesses: $($children.Count) (renderer $($renderer.Count), gpu $($gpu.Count))" } else { Fail "expected a renderer and a GPU subprocess, saw $($children.Count) children" }
  if ($children.Count -gt 0 -and $unsandboxed.Count -eq 0) { Pass 'no subprocess carries --no-sandbox' } else { Fail "$($unsandboxed.Count) subprocess(es) carry --no-sandbox" }
  $luid = $null
  if ($result.Stderr -match 'adapter luid (-?\d+),(\d+)') { $luid = "$($Matches[1]):$($Matches[2])"; $switch = "--use-adapter-luid=$($Matches[1]),$($Matches[2])" }
  if ($luid -and ($gpu | Where-Object { $_.CommandLine -match [regex]::Escape($switch) })) { Pass "GPU process has $switch" } else { Fail "the GPU process does not carry --use-adapter-luid for luid '$luid'" }

  if ($luid) {
    Write-Host "[2/3] clocked ring names on adapter $luid, control block read from this process"
    $ordinal = 9; $generation = Get-Random -Minimum 1000 -Maximum 900000
    $ctl = "Local\CoreVideoPro.browser.$PID.$ordinal.$generation.ctl"
    $result2 = Invoke-Host @('--url', $pageUrl, '--width', $Width, '--height', $Height, '--core-pid', $PID, '--ordinal', $ordinal,
        '--generation', $generation, '--adapter-luid', $luid, '--free-run-fps', '60', '--dump-bmp', (Join-Path $Out 'ring.bmp'),
        '--dump-after-ms', '10500', '--exit-after-ms', '11000') @{} 30000 9500 {
      param($process)
      $samples = @()
      for ($i = 0; $i -lt 10; $i++) { $samples += , ([CvpRing]::Read($ctl)); Start-Sleep -Milliseconds 50 }
      $samples
    }
    Set-Content -LiteralPath (Join-Path $Out 'run2.log') -Value $result2.Stderr -Encoding utf8
    if ($result2.ExitCode -eq 0) { Pass 'exit 0' } else { Fail "exit code $($result2.ExitCode)" }
    $samples = @($result2.During | Where-Object { $_ -ne $null })
    if ($samples.Count -lt 2) { Fail "could not map $ctl while the host ran" }
    else {
      $first = $samples[0]; $last = $samples[-1]
      $magic = [BitConverter]::ToUInt32($first, 0); $version = [BitConverter]::ToUInt32($first, 4)
      $w = [BitConverter]::ToUInt32($first, 8); $h = [BitConverter]::ToUInt32($first, 12); $gen = [BitConverter]::ToUInt64($first, 16)
      $flags = [BitConverter]::ToUInt32($last, 44)
      $slot1 = [BitConverter]::ToUInt64($first, 48); $slot2 = [BitConverter]::ToUInt64($last, 48)
      $outcome = [BitConverter]::ToUInt32($last, 56); $ring = [BitConverter]::ToUInt32($last, 60)
      if ($magic -eq 0x52425643 -and $version -eq 1 -and $w -eq $Width -and $h -eq $Height -and $gen -eq $generation) { Pass "control block header (CVBR v1 ${w}x$h gen $gen)" } else { Fail "control block header magic=$magic version=$version ${w}x$h gen=$gen" }
      if ($slot2 -gt $slot1) { Pass "latest advanced $slot1 -> $slot2 in ~0.5 s" } else { Fail "latest did not advance ($slot1 -> $slot2)" }
      if ($outcome -eq 1 -and $ring -le 2) { Pass "latest = Painted, ring index $ring" } else { Fail "latest outcome=$outcome ring=$ring, expected Painted 0..2" }
      if (($flags -band 1) -eq 1) { Pass 'host steady flag set after the settle' } else { Fail "host flags ${flags}: steady not set 9.5 s in" }
    }

    Write-Host "[3/3] clocked by the doorbell: this script acts as the core (sample slot N-1, then ring N) for 1200 ticks"
    $generation = $generation + 1
    $base = "Local\CoreVideoPro.browser.$PID.$ordinal.$generation"
    $result3 = Invoke-Host @('--url', $pageUrl, '--width', $Width, '--height', $Height, '--core-pid', $PID, '--ordinal', $ordinal,
        '--generation', $generation, '--adapter-luid', $luid, '--exit-after-ms', '50000') @{} 80000 1500 {
      param($process)
      $text = 'error: control block never appeared'
      for ($i = 0; $i -lt 50 -and $text.StartsWith('error: control block'); $i++) {
        $text = [CvpRing]::DriveLikeTheCore("$base.ctl", "$base.bell", 1200)
        if ($text.StartsWith('error: control block')) { Start-Sleep -Milliseconds 100 }
      }
      try { $process.StandardInput.WriteLine('quit') } catch { }
      $text
    }
    Set-Content -LiteralPath (Join-Path $Out 'run3.log') -Value $result3.Stderr -Encoding utf8
    if ($result3.ExitCode -eq 0) { Pass 'exit 0 (quit on stdin)' } else { Fail "exit code $($result3.ExitCode)" }
    $counts = [string]$result3.During
    if ($counts -match '^(\d+) (\d+) (\d+) (\d+) (\d+)$') {
      $fresh = [int]$Matches[1]; $held = [int]$Matches[2]; $late = [int]$Matches[3]; $torn = [int]$Matches[4]
      Write-Host "  doorbell ticks after steady (at $($Matches[5]) ms): fresh=$fresh held=$held late=$late torn=$torn"
      if ($fresh + $held + $late + $torn -eq 1200) { Pass '1200 ticks sampled' } else { Fail "sampled $($fresh + $held + $late + $torn) of 1200 ticks" }
      if ($fresh -ge 1188) { Pass "fresh=$fresh (>= 99 %)" } else { Fail "fresh=$fresh of 1200: the animating page should paint every begin frame" }
    } else { Fail "doorbell drive: $counts" }
    # #1608: the start-up stall falls before steady; none after it in 20 s of an animating page.
    $late = Get-FinalCounter $result3.Stderr 'latePaints'
    $lateAtSteady = Get-FinalCounter $result3.Stderr 'latePaintsAtSteady'
    $steadyLine = ($result3.Stderr -split "`n") | Where-Object { $_ -match '\] steady \(' } | Select-Object -First 1
    if ($steadyLine) { Write-Host "  $($steadyLine.Trim())" }
    foreach ($line in (($result3.Stderr -split "`n") | Where-Object { $_ -match 'late paint #|child process launch' })) { Write-Host "  $($line.Trim())" -ForegroundColor DarkGray }
    if ($null -ne $late -and $late -eq $lateAtSteady) { Pass "latePaints=$late == latePaintsAtSteady (no late paint after steady)" }
    else { Fail "latePaints=$late, latePaintsAtSteady=${lateAtSteady}: late paints after steady" }
  }
}

if ($failures.Count -eq 0) { Write-Host 'SELFTEST PASS' -ForegroundColor Green; exit 0 }
Write-Host ("SELFTEST FAIL: " + ($failures -join '; ')) -ForegroundColor Red
exit 1
