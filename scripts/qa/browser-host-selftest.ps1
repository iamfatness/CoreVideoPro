<#
.SYNOPSIS
  Self-test for the CEF browser host (OGraf lane 1, Task 4, #1571). No core, no app.

.DESCRIPTION
  Runs corevideo-browser-host.exe standalone against scripts/qa/assets/frame-counter.html and checks:

  Default run (three host runs):
    1. Self-clocked (--free-run-fps 60, no ring): the BMP dump decodes, the page's rAF counter advanced by
       about one per begin frame, exit 0. While it runs, the CEF subprocesses are inspected: a renderer and a
       GPU process exist, none carries --no-sandbox (the Chromium sandbox is on), and the GPU process got
       --use-adapter-luid=<high>,<low> in decimal.
    2. Clocked ring (ring arguments on the adapter run 1 reported, still self-clocked): while it runs, this
       script maps the control block Local\CoreVideoPro.browser.<pid>.<n>.<gen>.ctl and checks magic,
       version, size and generation, that `latest` advances with Painted outcomes and a ring index 0..2, and
       that the host sets its steady flag after the 3 s settle.
    3. Doorbell-clocked: no host timer. This script plays the core (plan Task 5's tick order: sample the
       outcome for slot N-1 first, then write requestedSlot = N and ring the doorbell) at 60 Hz for 1200
       ticks after the steady flag, and expects >= 99 % Fresh for the animating page. Then "quit" on stdin.
  -DeviceRemoved: COREVIDEO_BROWSER_TEST_REMOVE_DEVICE_AFTER_MS=5000. The hook SIMULATES the removal: the
    host's device check reports DXGI_ERROR_DEVICE_REMOVED and the host takes its real device-removed path
    (there is no D3D11 call that removes a device on demand). Expects exit 8 and the stderr line
    "browser-host: device removed, new generation <g+1>".
  -StaticPage: frame-counter.html?stopAfter=60. Expects few paints and many "no change" outcomes (a static
    page is held, not late).
  -LatePaint: the page stops at frame 60 and COREVIDEO_BROWSER_TEST_LATE_PAINT=60 makes that last paint land
    after the core's read of its slot (the slot answers NoChange). This script plays the core from the
    first tick and tracks the texture it would show; it must end on paint 60's ring (the host republishes
    Painted on the next unpainted slot), never on frame 59 forever.
  -QuitAtStartup: stdin closed 1..1500 ms after spawn (before and after the browser exists). Each run must
    exit 0 without the shutdown watchdog and leave no CEF subprocess behind.
  -Bridge: the BR-1 spawn line (--fps 30 --shm, the production path until plan Task 5). Reads the
    BrowserSourceShm segment from this process (header, even seq, the counter pixel advancing at 30 fps),
    checks the bridge wrote every paint, and that the steady paint rate matches a run without the bridge.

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
  [switch]$Bridge,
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
  // then write requestedSlot = N and ring the doorbell. Waits up to 10 s for the host's steady flag,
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
    for (long slot = 1; counted < ticks && clock.ElapsedMilliseconds < 60000; slot++) {
      long due = slot * 1000 / 60;
      while (clock.ElapsedMilliseconds < due) System.Threading.Thread.Sleep(1);
      bool steady = (Marshal.ReadInt32(view, 44) & 1) != 0;
      if (steady && waited < 0) waited = clock.ElapsedMilliseconds;
      if (!steady && clock.ElapsedMilliseconds > 10000) break;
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
  // show: Fresh k -> k; Held / Late keep the shown one. Returns "shownRing fresh held late torn".
  public static string DriveAndTrack(string ctl, string bell, int ticks) {
    IntPtr mapping = OpenFileMappingW(0x0006, false, ctl);
    if (mapping == IntPtr.Zero) return "error: control block not found";
    IntPtr view = MapViewOfFile(mapping, 0x0006, 0, 0, (UIntPtr)64);
    IntPtr doorbell = OpenEventW(0x0002, false, bell);
    if (view == IntPtr.Zero || doorbell == IntPtr.Zero) { CloseHandle(mapping); return "error: map or doorbell failed"; }
    timeBeginPeriod(1);
    var clock = System.Diagnostics.Stopwatch.StartNew();
    long fresh = 0, held = 0, late = 0, torn = 0; int shown = -1;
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
        else if (begin == slot - 1 && outcome == 1 && ring >= 0 && ring < 3) { fresh++; shown = ring; }
        else if (begin == slot - 1 && outcome == 2) held++;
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
    return shown + " " + fresh + " " + held + " " + late + " " + torn;
  }

  // The BR-1 BGRA segment (BrowserSourceShm.h): seq, width, height, then the frame-counter code decoded
  // from row 0 (red channel). Returns "seq width height counter" (counter -1 if the code is invalid).
  public static string ReadBgraShm(string name) {
    IntPtr mapping = OpenFileMappingW(0x0004, false, name);
    if (mapping == IntPtr.Zero) return "error: no segment";
    IntPtr view = MapViewOfFile(mapping, 0x0004, 0, 0, UIntPtr.Zero);
    if (view == IntPtr.Zero) { CloseHandle(mapping); return "error: no view"; }
    int seq = Marshal.ReadInt32(view, 0), w = Marshal.ReadInt32(view, 4), h = Marshal.ReadInt32(view, 8);
    long counter = 0; bool valid = w >= 256 && h >= 16;
    for (int b = 0; valid && b < 32; b++) {
      int validRed = Marshal.ReadByte(view, 16 + ((12 * w) + b * 8 + 4) * 4 + 2);
      if ((validRed > 128) != (b % 2 == 0)) valid = false;
      if (Marshal.ReadByte(view, 16 + ((4 * w) + b * 8 + 4) * 4 + 2) > 128) counter |= 1L << b;
    }
    UnmapViewOfFile(view);
    CloseHandle(mapping);
    return seq + " " + w + " " + h + " " + (valid ? counter : -1);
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
  [pscustomobject]@{ ExitCode = $process.ExitCode; Stderr = $stderr.Result + $stdout.Result; During = $duringResult; Pid = $process.Id }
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

function Get-StatsPaintFps([string]$log) {
  # The steady-state stats lines (skip the first, which includes start-up).
  $values = @(($log -split "`n") | Where-Object { $_ -match 'paint fps=([\d.]+)' } | ForEach-Object { [double]([regex]::Match($_, 'paint fps=([\d.]+)').Groups[1].Value) })
  if ($values.Count -lt 2) { return $null }
  ($values[1..($values.Count - 1)] | Measure-Object -Average).Average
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

if ($LatePaint) {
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
    if ([string]$result.During -match '^(-?\d+) (\d+) (\d+) (\d+) (\d+)$') {
      $shown = [int]$Matches[1]
      Write-Host "  core view: shown ring $shown, fresh=$($Matches[2]) held=$($Matches[3]) late=$($Matches[4]) torn=$($Matches[5])"
      if ($null -ne $hookRing -and $shown -eq $hookRing) { Pass 'the core ends showing the final frame (ring of paint 60)' } else { Fail "the core ends showing ring $shown, not paint 60's ring $hookRing (stale frame)" }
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
elseif ($Bridge) {
  Write-Host "[BGRA bridge] the BR-1 spawn line (--fps 30 --shm), segment read from this process; paint rate vs no bridge"
  $shm = "Local\CoreVideoPro.browser.$PID.99"
  $result = Invoke-Host @('--url', $pageUrl, '--width', $Width, '--height', $Height, '--fps', '30', '--shm', $shm,
      '--dump-bmp', (Join-Path $Out 'bridge.bmp'), '--dump-after-ms', '16000', '--exit-after-ms', '17000') @{} 40000 6000 {
    param($process)
    $first = [CvpRing]::ReadBgraShm($shm)
    Start-Sleep -Seconds 2
    $second = [CvpRing]::ReadBgraShm($shm)
    @($first, $second)
  }
  Set-Content -LiteralPath (Join-Path $Out 'bridge.log') -Value $result.Stderr -Encoding utf8
  if ($result.ExitCode -eq 0) { Pass 'exit 0' } else { Fail "exit code $($result.ExitCode)" }
  $reads = @($result.During)
  if ($reads.Count -eq 2 -and $reads[0] -match '^(\d+) (\d+) (\d+) (-?\d+)$') {
    $seq1 = [int64]$Matches[1]; $w = [int]$Matches[2]; $h = [int]$Matches[3]; $c1 = [int64]$Matches[4]
    $null = $reads[1] -match '^(\d+) (\d+) (\d+) (-?\d+)$'; $seq2 = [int64]$Matches[1]; $c2 = [int64]$Matches[4]
    if ($w -eq $Width -and $h -eq $Height -and ($seq1 % 2) -eq 0 -and ($seq2 % 2) -eq 0) { Pass "segment header ${w}x$h, seq even ($seq1 -> $seq2)" } else { Fail "segment header ${w}x$h seq $seq1/$seq2" }
    if ($c1 -gt 0 -and $c2 - $c1 -ge 50) { Pass "counter pixel in the segment advanced $c1 -> $c2 in 2 s (30 fps)" } else { Fail "counter in the segment $c1 -> $c2, expected +50 or more in 2 s" }
  } else { Fail "could not read $shm ($($reads -join ' | '))" }
  $bridgeFps = Get-StatsPaintFps $result.Stderr
  $paints = Get-DumpField $result.Stderr 'paints'; $published = Get-DumpField $result.Stderr 'bridge'
  if ($null -ne $paints -and $published -ge $paints - 2) { Pass "bridge wrote $published of $paints paints" } else { Fail "bridge wrote $published of $paints paints" }
  $mapFailures = Get-DumpField $result.Stderr 'bridgeMapFailures'
  if ($mapFailures -eq 0) { Pass 'bridgeMapFailures=0' } else { Fail "bridgeMapFailures=$mapFailures (frames the bridge never wrote)" }
  $plain = Invoke-Host @('--url', $pageUrl, '--width', $Width, '--height', $Height, '--free-run-fps', '30',
      '--dump-bmp', (Join-Path $Out 'nobridge.bmp'), '--dump-after-ms', '16000', '--exit-after-ms', '17000') @{} 40000
  Set-Content -LiteralPath (Join-Path $Out 'nobridge.log') -Value $plain.Stderr -Encoding utf8
  $plainFps = Get-StatsPaintFps $plain.Stderr
  Write-Host ("  steady paint fps: bridge {0:N2}, no bridge {1:N2}" -f $bridgeFps, $plainFps)
  if ($bridgeFps -and $plainFps -and $bridgeFps -ge 0.97 * $plainFps -and $bridgeFps -ge 29) { Pass 'the bridge does not slow the paint path' } else { Fail "paint fps with bridge $bridgeFps vs $plainFps without" }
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
elseif ($StaticPage) {
  Write-Host "[static page] frame-counter.html?stopAfter=60"
  $bmp = Join-Path $Out 'static.bmp'
  $result = Invoke-Host @('--url', ($pageUrl + '?stopAfter=60'), '--width', $Width, '--height', $Height, '--free-run-fps', '60',
      '--dump-bmp', $bmp, '--dump-after-ms', '9000', '--exit-after-ms', '10000') @{} 30000
  Set-Content -LiteralPath (Join-Path $Out 'static.log') -Value $result.Stderr -Encoding utf8
  if ($result.ExitCode -eq 0) { Pass 'exit 0' } else { Fail "exit code $($result.ExitCode)" }
  $paints = Get-DumpField $result.Stderr 'paints'
  $nochange = Get-DumpField $result.Stderr 'nochange'
  $dropped = Get-DumpField $result.Stderr 'dropped'
  $counter = if (Test-Path $bmp) { Read-Counter $bmp } else { $null }
  if ($counter -eq 60) { Pass 'the page stopped at frame 60' } else { Fail "the dumped counter is '$counter', expected 60" }
  if ($null -ne $paints -and $paints -le 90) { Pass "paints=$paints (the page stopped)" } else { Fail "paints=$paints, expected <= 90 for a page that stops after 60 frames" }
  if ($null -ne $nochange -and $nochange -ge 200) { Pass "nochange=$nochange (held, not late)" } else { Fail "nochange=$nochange, expected >= 200" }
  if ($dropped -eq 0) { Pass 'dropped=0' } else { Fail "dropped=$dropped" }
}
else {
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
        '--dump-after-ms', '7000', '--exit-after-ms', '8000') @{} 30000 6000 {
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
      if (($flags -band 1) -eq 1) { Pass 'host steady flag set after the settle' } else { Fail "host flags ${flags}: steady not set 6 s in" }
    }

    Write-Host "[3/3] clocked by the doorbell: this script acts as the core (sample slot N-1, then ring N) for 1200 ticks"
    $generation = $generation + 1
    $base = "Local\CoreVideoPro.browser.$PID.$ordinal.$generation"
    $result3 = Invoke-Host @('--url', $pageUrl, '--width', $Width, '--height', $Height, '--core-pid', $PID, '--ordinal', $ordinal,
        '--generation', $generation, '--adapter-luid', $luid, '--exit-after-ms', '40000') @{} 60000 1500 {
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
  }
}

if ($failures.Count -eq 0) { Write-Host 'SELFTEST PASS' -ForegroundColor Green; exit 0 }
Write-Host ("SELFTEST FAIL: " + ($failures -join '; ')) -ForegroundColor Red
exit 1
