# Machine activity for a rig run window (#1609): what else ran on the box while a run was judged.
#
# #1609's B3 repeats fell inside a Windows maintenance window (VSS snapshot, Defender scheduled scan,
# registry hive reorganisation, Software Protection migration), and its rerun overlapped other agents'
# test runs. A window that overlaps either is TAINTED: load can only add defects, so a run that passed
# stays PASS (the load listed), and a run that failed is TAINTED, not FAIL (machine-activity-verdict.mjs). This script
# records that evidence into the run folder so the run says so itself.
#
# Two modes:
#   -Sample  every -IntervalSeconds (5) until -StopFile exists (or -ParentPid ends): one read of the raw per-process CPU
#            counters (Win32_PerfRawData_PerfProc_Process: every process, protected ones such as
#            MsMpEng included, with its parent pid), CPU per process over the interval. Processes of
#            the run itself (-OwnPids and every descendant, found by parent pid) are summed, never
#            listed. Writes <Out>\machine-activity-samples.ndjson. Runs at BelowNormal priority.
#            Read-only: it never touches another process.
#   -Judge   after the run, for the window -From..-To: the samples, the event logs (System,
#            Application, Microsoft-Windows-Windows Defender/Operational, and the Task Scheduler and
#            Windows Update operational logs when they are enabled) and every scheduled task's last
#            run time. Writes <Out>\machine-activity.json and <Out>\machine-activity.txt and prints
#            TAINTED or CLEAN. Exit 0 either way (the caller reads the JSON).
#
# A window is TAINTED when any of these overlaps it:
#   maintenance events  a Defender scan (1000..1002, as an interval start -> finish), a VSS snapshot
#                       (VSS 8231, volsnap), a registry hive reorganisation (Kernel-General 15),
#                       Windows Update / servicing / MSI installs, a Restart Manager session (an
#                       installer replacing files, 10000 -> 10001), a system time change
#                       (Kernel-General 1), sleep / resume;
#   maintenance tasks   a scheduled task under \Microsoft\Windows\ on the maintenance list below whose
#                       last run time falls in the window (the Task Scheduler log is often disabled);
#   maintenance process MsMpEng / MpCmdRun / TiWorker / TrustedInstaller / VSSVC / CompatTelRunner /
#                       MoUsoCoreWorker / ... at or above -MaintenanceCpuPct of one core in a sample;
#   concurrent load     a process outside the run (other worktrees' dotnet / testhost / corevideo-* /
#                       msbuild / cl.exe / node / python / ffmpeg ...) at or above -DevCpuPct of one
#                       core, any other process at or above -AnyCpuPct, or all foreign processes
#                       together at or above -TotalForeignCores cores.
# Informational only (listed, never taint): Software Protection (sppsvc) runs, registry access-history
# clears, Defender signature updates, other scheduled tasks. sppsvc runs about every 25 minutes on
# this box (76 events in 30 h): tainting on it alone would taint every 30-minute run; the heavy part of
# a migration (the hive reorganisation) does taint.
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File scripts\qa\machine-activity.ps1 -Sample -Out <dir> -StopFile <dir>\activity.stop -OwnPids 1234,5678
#   powershell -NoProfile -ExecutionPolicy Bypass -File scripts\qa\machine-activity.ps1 -Judge -Out <dir> -From 2026-12-26T08:41:16Z -To 2026-12-26T09:12:00Z
param(
  [switch]$Sample,
  [switch]$Judge,
  [Parameter(Mandatory)][string]$Out,
  [string]$StopFile = '',
  [string]$OwnPids = '',
  [int]$ParentPid = 0,
  [int]$IntervalSeconds = 5,
  [string]$From = '',
  [string]$To = '',
  [double]$MaintenanceCpuPct = 25,
  [double]$DevCpuPct = 25,
  [double]$AnyCpuPct = 100,
  [double]$TotalForeignCores = 2,
  [int]$ListCpuPct = 10
)
$ErrorActionPreference = 'Stop'

$maintenanceNames = @('MsMpEng', 'MpCmdRun', 'MpDefenderCoreService', 'NisSrv', 'MRT', 'TiWorker', 'TrustedInstaller', 'VSSVC',
  'CompatTelRunner', 'MoUsoCoreWorker', 'usocoreworker', 'UsoClient', 'wuauclt', 'WaaSMedicAgent', 'DismHost', 'dism',
  'cleanmgr', 'defrag', 'dfrgui', 'sppsvc', 'SearchIndexer', 'SearchProtocolHost', 'SearchFilterHost', 'CompPkgSrv',
  'DeviceCensus', 'wsqmcons', 'Defrag', 'ProvTool', 'MusNotification', 'msiexec', 'SIHClient', 'taskhostw')
$devPattern = '^(dotnet|testhost.*|vstest.*|msbuild|MSBuild|VBCSCompiler|cl|link|lib|cmake|ninja|clang.*|lld.*|rc|mt|corevideo-.*|CoreVideoPro.*|node|python.*|py|ffmpeg|ffprobe|cargo|rustc|devenv|git|npm|pwsh|powershell)$'
# Scheduled tasks that are Windows maintenance (prefix match on the full task path, case-insensitive).
# Light tasks that run all day (Flighting, the Windows Error Reporting queue, Application Experience
# PcaPatchDbTask) are left out: they are listed as informational, and the process sampler catches
# anything heavy.
$maintenanceTasks = @('\Microsoft\Windows\Windows Defender\', '\Microsoft\Windows\TaskScheduler\', '\Microsoft\Windows\Defrag\',
  '\Microsoft\Windows\Registry\', '\Microsoft\Windows\SoftwareProtectionPlatform\', '\Microsoft\Windows\UpdateOrchestrator\',
  '\Microsoft\Windows\WindowsUpdate\', '\Microsoft\Windows\WaaSMedic\', '\Microsoft\Windows\Servicing\',
  '\Microsoft\Windows\Application Experience\Microsoft Compatibility Appraiser',
  '\Microsoft\Windows\Application Experience\ProgramDataUpdater', '\Microsoft\Windows\Customer Experience Improvement Program\',
  '\Microsoft\Windows\DiskCleanup\', '\Microsoft\Windows\Chkdsk\', '\Microsoft\Windows\Data Integrity Scan\',
  '\Microsoft\Windows\DiskDiagnostic\', '\Microsoft\Windows\Maintenance\', '\Microsoft\Windows\SystemRestore\',
  '\Microsoft\Windows\InstallService\', '\Microsoft\Windows\Power Efficiency Diagnostics\',
  '\Microsoft\Windows\AppxDeploymentClient\', '\Microsoft\Windows\StateRepository\', '\Microsoft\Windows\Storage Tiers Management\',
  '\Microsoft\Windows\MemoryDiagnostic\', '\Microsoft\Windows\Device Information\', '\Microsoft\Windows\.NET Framework\',
  '\Microsoft\Windows\Autochk\')

function Write-Utf8([string]$path, [string]$text) { [IO.File]::WriteAllText($path, $text, (New-Object Text.UTF8Encoding($false))) }
function Base-Name([string]$instance) { ($instance -replace '#\d+$', '') }

if ($Sample -eq $Judge) { throw 'Pass exactly one of -Sample or -Judge.' }
$Out = [IO.Path]::GetFullPath($Out)
if (-not (Test-Path -LiteralPath $Out)) { throw "No run folder $Out" }

# ------------------------------------------------------------------------------------------- sample
if ($Sample) {
  if (-not $StopFile) { throw '-Sample needs -StopFile.' }
  try { (Get-Process -Id $PID).PriorityClass = 'BelowNormal' } catch { }
  $cores = [Environment]::ProcessorCount
  $ours = New-Object 'System.Collections.Generic.HashSet[int]'
  [void]$ours.Add($PID)
  foreach ($p in ($OwnPids -split '[,; ]+' | Where-Object { $_ })) { [void]$ours.Add([int]$p) }
  $path = Join-Path $Out 'machine-activity-samples.ndjson'
  $writer = New-Object IO.StreamWriter($path, $true, (New-Object Text.UTF8Encoding($false)))
  $writer.AutoFlush = $true
  $previous = @{}   # pid -> @{ cpu = 100 ns ticks; ts = 100 ns timestamp }
  $header = [ordered]@{ kind = 'header'; startedAt = (Get-Date).ToUniversalTime().ToString('o'); cores = $cores; intervalSeconds = $IntervalSeconds;
    ownPids = @($ours); samplerPid = $PID; thresholds = [ordered]@{ listCpuPct = $ListCpuPct } }
  $writer.WriteLine(($header | ConvertTo-Json -Compress -Depth 4))
  while (-not (Test-Path -LiteralPath $StopFile)) {
    # Never outlive the runner that started this sampler.
    if ($ParentPid -and -not (Get-Process -Id $ParentPid -ErrorAction SilentlyContinue)) { break }
    $at = (Get-Date).ToUniversalTime()
    $rows = $null
    try { $rows = @(Get-CimInstance Win32_PerfRawData_PerfProc_Process -Property Name, IDProcess, CreatingProcessID, PercentProcessorTime, Timestamp_Sys100NS -ErrorAction Stop) }
    catch { $writer.WriteLine((@{ kind = 'error'; t = $at.ToString('o'); error = $_.Exception.Message } | ConvertTo-Json -Compress)) }
    if ($rows) {
      # Our tree: anything whose parent is ours (repeat until nothing new).
      $changed = $true
      while ($changed) {
        $changed = $false
        foreach ($r in $rows) { if ($r.IDProcess -ne 0 -and -not $ours.Contains([int]$r.IDProcess) -and $ours.Contains([int]$r.CreatingProcessID)) { [void]$ours.Add([int]$r.IDProcess); $changed = $true } }
      }
      $current = @{}
      $listed = New-Object System.Collections.Generic.List[object]
      $ourPct = 0.0; $foreignPct = 0.0; $seconds = 0.0
      foreach ($r in $rows) {
        if ($r.Name -eq '_Total' -or $r.Name -eq 'Idle' -or $r.IDProcess -eq 0) { continue }
        $id = [int]$r.IDProcess
        $current[$id] = @{ cpu = [double]$r.PercentProcessorTime; ts = [double]$r.Timestamp_Sys100NS; name = (Base-Name $r.Name) }
        $before = $previous[$id]
        if (-not $before -or $before.name -ne $current[$id].name) { continue }
        $span = $current[$id].ts - $before.ts
        if ($span -le 0) { continue }
        $seconds = $span / 1e7
        $pct = 100.0 * ($current[$id].cpu - $before.cpu) / $span   # percent of ONE core
        if ($pct -lt 0) { continue }
        if ($ours.Contains($id)) { $ourPct += $pct; continue }
        $foreignPct += $pct
        $name = $current[$id].name
        $isMaintenance = $maintenanceNames -contains $name
        if ($pct -ge $ListCpuPct -or ($isMaintenance -and $pct -ge 1)) {
          $listed.Add([ordered]@{ name = $name; pid = $id; ppid = [int]$r.CreatingProcessID; cpuPct = [math]::Round($pct, 1) })
        }
      }
      $previous = $current
      if ($seconds -gt 0) {
        $line = [ordered]@{ kind = 'sample'; t = $at.ToString('o'); seconds = [math]::Round($seconds, 2); ourCpuPct = [math]::Round($ourPct, 1);
          foreignCpuPct = [math]::Round($foreignPct, 1); processes = @($listed | Sort-Object { -$_.cpuPct }) }
        $writer.WriteLine(($line | ConvertTo-Json -Compress -Depth 4))
      }
    }
    $wait = [DateTime]::UtcNow.AddSeconds($IntervalSeconds)
    while ([DateTime]::UtcNow -lt $wait -and -not (Test-Path -LiteralPath $StopFile)) { Start-Sleep -Milliseconds 250 }
  }
  $writer.WriteLine((@{ kind = 'footer'; endedAt = (Get-Date).ToUniversalTime().ToString('o') } | ConvertTo-Json -Compress))
  $writer.Close()
  exit 0
}

# -------------------------------------------------------------------------------------------- judge
if (-not $From -or -not $To) { throw '-Judge needs -From and -To.' }
$fromUtc = ([DateTimeOffset]::Parse($From, [Globalization.CultureInfo]::InvariantCulture)).UtcDateTime
$toUtc = ([DateTimeOffset]::Parse($To, [Globalization.CultureInfo]::InvariantCulture)).UtcDateTime
if ($toUtc -le $fromUtc) { throw "-To ($To) is not after -From ($From)" }
$overlapping = New-Object System.Collections.Generic.List[object]
$info = New-Object System.Collections.Generic.List[object]
$problems = New-Object System.Collections.Generic.List[string]
function Overlaps([datetime]$start, [datetime]$end) { $start -le $toUtc -and $end -ge $fromUtc }
# $taints: true = the finding overlaps and taints the window; false = informational only.
function Add-Finding([bool]$taints, [string]$category, [datetime]$start, [datetime]$end, [string]$what) {
  $finding = [ordered]@{ category = $category; start = $start.ToString('o'); end = $end.ToString('o'); what = $what }
  if ($taints) { $script:overlapping.Add($finding) } else { $script:info.Add($finding) }
}
function First-Line($e) { $m = [string]$e.Message; if (-not $m) { return "$($e.ProviderName) $($e.Id)" }; $l = ($m -split "`r?`n")[0].Trim(); if ($l.Length -gt 200) { $l.Substring(0, 200) } else { $l } }

# Events: from 2 h before (a scan or an install that started earlier can still be running) to the end.
$lookback = $fromUtc.AddHours(-2).ToLocalTime()
$events = New-Object System.Collections.Generic.List[object]
foreach ($log in 'System', 'Application', 'Microsoft-Windows-Windows Defender/Operational', 'Microsoft-Windows-TaskScheduler/Operational',
    'Microsoft-Windows-WindowsUpdateClient/Operational', 'Setup') {
  try {
    foreach ($e in @(Get-WinEvent -FilterHashtable @{ LogName = $log; StartTime = $lookback; EndTime = $toUtc.ToLocalTime().AddMinutes(1) } -ErrorAction Stop)) { $events.Add($e) }
  } catch {
    if ($_.Exception.Message -notmatch 'No events were found') { $problems.Add("event log ${log}: $($_.Exception.Message)") }
  }
}
$sorted = @($events | Sort-Object TimeCreated)
$openScan = $null; $openRm = $null
foreach ($e in $sorted) {
  $t = $e.TimeCreated.ToUniversalTime()
  $p = $e.ProviderName; $id = $e.Id; $line = First-Line $e
  $label = "$($e.TimeCreated.ToString('HH:mm:ss')) $p $id`: $line"
  switch -Regex ($p) {
    '^Microsoft-Windows-Windows Defender$' {
      if ($id -eq 1000) { $openScan = @{ start = $t; what = $label }; break }
      if ($id -in 1001, 1002, 1005) {
        $start = if ($openScan) { $openScan.start } else { $t }
        if (Overlaps $start $t) { Add-Finding $true 'defender-scan' $start $t ("Defender scan " + $(if ($openScan) { "$($openScan.what) -> " } else { '' }) + $label) }
        $openScan = $null; break
      }
      if ($id -in 1116, 1117, 1118, 1119) { if (Overlaps $t $t) { Add-Finding $true 'defender-threat' $t $t $label }; break }
      if ($id -in 2000, 2001, 2002, 5007, 1013) { if (Overlaps $t $t) { Add-Finding $false 'defender-info' $t $t $label } }
      break
    }
    '^(VSS|Volsnap|volsnap|Microsoft-Windows-VolumeSnapshot-Driver)$' {
      if (-not (Overlaps $t $t)) { break }
      if ($p -eq 'VSS' -and $id -eq 8224) { Add-Finding $false 'vss-info' $t $t $label } else { Add-Finding $true 'vss-snapshot' $t $t $label }
      break
    }
    '^Microsoft-Windows-Kernel-General$' {
      if (-not (Overlaps $t $t)) { break }
      if ($id -eq 15) { Add-Finding $true 'registry-hive-reorganisation' $t $t $label }
      elseif ($id -eq 1) { Add-Finding $true 'clock-change' $t $t $label }
      elseif ($id -in 11, 16) { Add-Finding $false 'registry-info' $t $t $label }
      break
    }
    '^Microsoft-Windows-Kernel-Power$' { if ((Overlaps $t $t) -and $id -in 42, 107, 506, 507, 109) { Add-Finding $true 'sleep-resume' $t $t $label }; break }
    '^Microsoft-Windows-RestartManager$' {
      if ($id -eq 10000) { $openRm = @{ start = $t; what = $label }; break }
      if ($id -eq 10001) {
        $start = if ($openRm) { $openRm.start } else { $t }
        if (Overlaps $start $t) { Add-Finding $true 'installer' $start $t ("Restart Manager session (an installer replacing files) " + $label) }
        $openRm = $null
      }
      break
    }
    '^(MsiInstaller|Microsoft-Windows-Servicing|Microsoft-Windows-WindowsUpdateClient|TrustedInstaller|Microsoft-Windows-Defrag)$' {
      if (Overlaps $t $t) { Add-Finding $true $(if ($p -eq 'Microsoft-Windows-Defrag') { 'defrag' } else { 'windows-update-or-install' }) $t $t $label }
      break
    }
    '^Microsoft-Windows-Security-SPP$' { if (Overlaps $t $t) { Add-Finding $false 'software-protection' $t $t $label }; break }
    '^Microsoft-Windows-TaskScheduler$' {
      if ((Overlaps $t $t) -and $id -in 100, 102, 129, 200, 201 -and $line -match '"(\\Microsoft\\Windows\\[^"]+)"') {
        $task = $Matches[1]
        $isMaintenance = @($maintenanceTasks | Where-Object { $task.StartsWith($_, [StringComparison]::OrdinalIgnoreCase) }).Count -gt 0
        Add-Finding $isMaintenance 'scheduled-task' $t $t $label
      }
      break
    }
  }
}
# A scan or an installer session still open at the end of the logs runs into the window.
if ($openScan -and (Overlaps $openScan.start $toUtc)) { Add-Finding $true 'defender-scan' $openScan.start $toUtc "Defender scan still running: $($openScan.what)" }
if ($openRm -and (Overlaps $openRm.start $toUtc)) { Add-Finding $true 'installer' $openRm.start $toUtc "Restart Manager session still open: $($openRm.what)" }

# Scheduled tasks: the last run time of every task (works when the Task Scheduler log is disabled).
try {
  foreach ($task in @(Get-ScheduledTask -ErrorAction Stop)) {
    $taskInfo = $null
    try { $taskInfo = $task | Get-ScheduledTaskInfo -ErrorAction Stop } catch { continue }
    if (-not $taskInfo.LastRunTime -or $taskInfo.LastRunTime.Year -lt 2000) { continue }
    $t = $taskInfo.LastRunTime.ToUniversalTime()
    if (-not (Overlaps $t $t)) { continue }
    $full = "$($task.TaskPath)$($task.TaskName)"
    $isMaintenance = @($maintenanceTasks | Where-Object { $full.StartsWith($_, [StringComparison]::OrdinalIgnoreCase) }).Count -gt 0
    Add-Finding $isMaintenance $(if ($isMaintenance) { 'maintenance-task' } else { 'scheduled-task' }) $t $t `
      "$($taskInfo.LastRunTime.ToString('HH:mm:ss')) task $full last ran (result 0x$('{0:X}' -f [int64]$taskInfo.LastTaskResult))"
  }
} catch { $problems.Add("scheduled tasks: $($_.Exception.Message)") }

# Process samples.
$samplesPath = Join-Path $Out 'machine-activity-samples.ndjson'
$sampleCount = 0; $sampleSeconds = 0.0; $maxForeign = 0.0; $samplerHeader = $null
if (Test-Path -LiteralPath $samplesPath) {
  $heavy = @{}   # key category|name -> aggregate
  foreach ($raw in [IO.File]::ReadAllLines($samplesPath)) {
    if (-not $raw.Trim()) { continue }
    $s = $raw | ConvertFrom-Json
    if ($s.kind -eq 'header') { $samplerHeader = $s; continue }
    if ($s.kind -ne 'sample') { continue }
    $end = ([DateTimeOffset]::Parse($s.t, [Globalization.CultureInfo]::InvariantCulture)).UtcDateTime
    $start = $end.AddSeconds(-[double]$s.seconds)
    if (-not (Overlaps $start $end)) { continue }
    $sampleCount++; $sampleSeconds += [double]$s.seconds
    if ([double]$s.foreignCpuPct -gt $maxForeign) { $maxForeign = [double]$s.foreignCpuPct }
    $hits = @()
    if ([double]$s.foreignCpuPct -ge 100 * $TotalForeignCores) { $hits += , @('concurrent-load', 'all foreign processes', [double]$s.foreignCpuPct, 0) }
    foreach ($p in @($s.processes)) {
      $category = $null
      if ($maintenanceNames -contains $p.name) { if ([double]$p.cpuPct -ge $MaintenanceCpuPct -or ($p.name -in 'MpCmdRun', 'TiWorker', 'TrustedInstaller', 'VSSVC', 'CompatTelRunner', 'DismHost', 'MoUsoCoreWorker', 'cleanmgr', 'defrag', 'msiexec') -and [double]$p.cpuPct -ge 5) { $category = 'maintenance-process' } }
      elseif ($p.name -match $devPattern) { if ([double]$p.cpuPct -ge $DevCpuPct) { $category = 'concurrent-load' } }
      elseif ([double]$p.cpuPct -ge $AnyCpuPct) { $category = 'concurrent-load' }
      if ($category) { $hits += , @($category, $p.name, [double]$p.cpuPct, [int]$p.pid) }
    }
    foreach ($h in $hits) {
      $key = "$($h[0])|$($h[1])"
      if (-not $heavy.ContainsKey($key)) { $heavy[$key] = @{ category = $h[0]; name = $h[1]; first = $start; last = $end; samples = 0; peak = 0.0; pids = New-Object 'System.Collections.Generic.HashSet[int]' } }
      $a = $heavy[$key]
      if ($a.samples -eq 0 -or $a.last -ne $end) { $a.samples++ }   # several processes of one name in one sample count once
      $a.last = $end; if ($h[2] -gt $a.peak) { $a.peak = $h[2] }; if ($h[3]) { [void]$a.pids.Add($h[3]) }
    }
  }
  foreach ($a in $heavy.Values) {
    Add-Finding $true $a.category $a.first $a.last ("{0} at up to {1:N0} % of one core in {2} sample(s), {3:HH:mm:ss}-{4:HH:mm:ss} local{5}" -f $a.name, $a.peak, $a.samples,
      $a.first.ToLocalTime(), $a.last.ToLocalTime(), $(if ($a.pids.Count) { ", pid " + (@($a.pids) -join ',') } else { '' }))
  }
  $windowSeconds = ($toUtc - $fromUtc).TotalSeconds
  if ($sampleSeconds -lt 0.8 * $windowSeconds) { $problems.Add(("process samples cover {0:N0} s of the {1:N0} s window" -f $sampleSeconds, $windowSeconds)) }
} else {
  $problems.Add("no process samples ($samplesPath)")
}

$sortedOverlap = @($overlapping | Sort-Object { $_.start })
$tainted = $sortedOverlap.Count -gt 0
$result = [ordered]@{
  schema = 'cvp-machine-activity-v1'
  window = [ordered]@{ from = $fromUtc.ToString('o'); to = $toUtc.ToString('o'); seconds = [math]::Round(($toUtc - $fromUtc).TotalSeconds) }
  verdict = $(if ($tainted) { 'TAINTED' } else { 'CLEAN' })
  overlapping = $sortedOverlap
  informational = @($info | Sort-Object { $_.start })
  samples = [ordered]@{ count = $sampleCount; seconds = [math]::Round($sampleSeconds); maxForeignCpuPct = $maxForeign; cores = $(if ($samplerHeader) { $samplerHeader.cores } else { [Environment]::ProcessorCount }) }
  thresholds = [ordered]@{ maintenanceCpuPct = $MaintenanceCpuPct; devCpuPct = $DevCpuPct; anyCpuPct = $AnyCpuPct; totalForeignCores = $TotalForeignCores }
  problems = @($problems)
}
Write-Utf8 (Join-Path $Out 'machine-activity.json') ($result | ConvertTo-Json -Depth 6)
$text = New-Object System.Text.StringBuilder
[void]$text.AppendLine("Machine activity $($result.verdict) for $($fromUtc.ToLocalTime().ToString('yyyy-MM-dd HH:mm:ss')) - $($toUtc.ToLocalTime().ToString('HH:mm:ss')) local ($($result.window.seconds) s)")
if ($tainted) { [void]$text.AppendLine('Overlapping (the window is TAINTED: a FAIL in it is TAINTED, a PASS stays PASS):'); foreach ($f in $sortedOverlap) { [void]$text.AppendLine("  [$($f.category)] $($f.what)") } }
if ($info.Count) { [void]$text.AppendLine('Informational:'); foreach ($f in @($info | Sort-Object { $_.start })) { [void]$text.AppendLine("  [$($f.category)] $($f.what)") } }
[void]$text.AppendLine(("Samples: {0} over {1:N0} s, foreign CPU peak {2:N0} % of one core" -f $sampleCount, $sampleSeconds, $maxForeign))
foreach ($p in $problems) { [void]$text.AppendLine("Problem: $p") }
Write-Utf8 (Join-Path $Out 'machine-activity.txt') $text.ToString()
Write-Host $text.ToString()
exit 0
