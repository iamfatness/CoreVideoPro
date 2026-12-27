# One quiet window for the remaining CEF acceptance runs (OGraf lane 1, Task 8, #1571; #1609 follow-ups).
#
# Runs back to back, each with its own evidence folder under D:\CoreVideo-QA\cef-acceptance:
#   1. 4b at Program buffer 3: 4 x 3840x2160 browser sources + 8 fake Zoom feeds, 1800 s (#1640).
#   2. Short run C: 1 browser source, the CEF GPU process killed at 120 s, 300 s. Re-measures the hold
#      after a GPU-process loss (#1641: the slate 2 s after the picture froze; verdict limit 2.5 s).
#   3. D: the graphics acceptance probe (scripts/qa/graphics-acceptance.ps1, its own core and synthetic
#      engine), whose Web page cases are run D's regression check; the BR-1 unit tests.
# Each step uses the existing wrappers and their safety rules (isolated profiles, the owner-data guard,
# the owner-app stop). The script stops at the first step the owner's app stopped (exit 3), and never
# starts a later step then. It prints one line per step and writes <Out>\window.json.
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File scripts\qa\cef-quiet-window.ps1          (checks only)
#   powershell -NoProfile -ExecutionPolicy Bypass -File scripts\qa\cef-quiet-window.ps1 -Go      (runs the window)
#   ... -Go -Skip 4b,C    (any of 4b, C, D; comma-separated)
# Without -Go nothing starts: it checks the binaries and prints the plan.
param(
  [string]$BuildDir = (Join-Path $PSScriptRoot '..\..\native\build-dev'),
  [string]$Out = (Join-Path 'D:\CoreVideo-QA\cef-acceptance' ((Get-Date -Format 'yyyyMMdd-HHmmss') + '-window')),
  [string]$Skip = '',
  [switch]$Go
)
$ErrorActionPreference = 'Stop'
# A comma list passed through `powershell -File` arrives as ONE string: split it here.
$skipSteps = @($Skip -split '[,; ]+' | Where-Object { $_ })
foreach ($name in $skipSteps) { if ($name -notin '4b', 'C', 'D') { throw "Unknown -Skip step '$name' (use 4b, C, D)" } }
$repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
$BuildDir = [IO.Path]::GetFullPath($BuildDir)
$acceptance = Join-Path $PSScriptRoot 'browser-acceptance.ps1'
$results = [ordered]@{ startedAt = (Get-Date).ToString('o'); repoHead = (git -C $repo rev-parse --short HEAD); steps = @() }

function Write-Window { $results | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $Out 'window.json') -Encoding utf8 }

function Invoke-Step([string]$name, [scriptblock]$body) {
  if ($skipSteps -contains $name) { Write-Host "[$name] skipped"; return 0 }
  $t0 = Get-Date
  Write-Host "[$name] start $($t0.ToString('HH:mm:ss'))"
  $code = & $body
  $folder = Get-ChildItem 'D:\CoreVideo-QA\cef-acceptance' -Directory | Where-Object { $_.LastWriteTime -ge $t0 -and $_.Name -like "*-$name-window" } | Sort-Object Name | Select-Object -Last 1
  $summary = if ($folder -and (Test-Path (Join-Path $folder.FullName 'summary.json'))) { Get-Content (Join-Path $folder.FullName 'summary.json') -Raw | ConvertFrom-Json } else { $null }
  $line = "[$name] exit $code" + $(if ($summary) { "; verdict $($summary.verdict)$(if ($summary.judgedVerdict) { " (recording $($summary.judgedVerdict))" }); machine activity $($summary.machineActivity.verdict)" } else { '' })
  Write-Host $line
  $script:results.steps += [ordered]@{ name = $name; exit = $code; folder = $(if ($folder) { $folder.FullName } else { $null }); line = $line; seconds = [int]((Get-Date) - $t0).TotalSeconds }
  Write-Window
  return $code
}

foreach ($f in 'corevideo-native.exe', 'corevideo-browser-host.exe', 'corevideo-zoom-engine-fake.exe', 'corevideo-native-tests.exe') {
  if (-not (Test-Path (Join-Path $BuildDir $f))) { throw "Missing $BuildDir\$f (npm run build:native-dev)" }
}
$shell = Join-Path $repo 'native-shell/CoreVideoPro.WinUI/bin/x64/Release/net9.0-windows10.0.19041.0/win-x64/CoreVideoPro.WinUI.exe'
if (-not ($skipSteps -contains 'D') -and -not (Test-Path $shell)) { throw "Missing the Release shell for D: $shell (dotnet build native-shell/CoreVideoPro.WinUI/CoreVideoPro.WinUI.csproj -c Release -p:Platform=x64)" }
$plan = @('4b', 'C', 'D') | Where-Object { $skipSteps -notcontains $_ }
if (-not $Go) {
  Write-Host "check only (no -Go): binaries present at $BuildDir; would run: $($plan -join ', ')"
  exit 0
}
$null = New-Item -ItemType Directory -Force -Path $Out

$code = Invoke-Step '4b' {
  powershell -NoProfile -ExecutionPolicy Bypass -File $acceptance -Run '4b-window' -Seconds 1800 -Browsers 4 -Zoom 8 -Buffer 3 -Canvas 3840x2160 -BuildDir $BuildDir | Out-Host
  $LASTEXITCODE
}
if ($code -eq 3) { Write-Host 'stopped for the owner; later steps not started'; Write-Window; exit 3 }

$code = Invoke-Step 'C' {
  powershell -NoProfile -ExecutionPolicy Bypass -File $acceptance -Run 'C-window' -Seconds 300 -Browsers 1 -Buffer 2 -Kills gpu -KillAt 120 -BuildDir $BuildDir | Out-Host
  $LASTEXITCODE
}
if ($code -eq 3) { Write-Host 'stopped for the owner; later steps not started'; Write-Window; exit 3 }

if (-not ($skipSteps -contains 'D')) {
  $t0 = Get-Date
  Write-Host "[D] start $($t0.ToString('HH:mm:ss'))"
  # The test binary writes to stderr; under ErrorActionPreference Stop, PowerShell 5.1 turns a redirected
  # native stderr line into a terminating error. Run it through cmd and keep only the summary line.
  $unit = (cmd /c "`"$(Join-Path $BuildDir 'corevideo-native-tests.exe')`" --gtest_filter=Browser*.*:MediaCoreBrowser.* 2>&1") | Select-String 'tests passed'
  $report = "artifacts/test-results/gfx-acceptance-cef-window-$(Get-Date -Format 'yyyyMMdd-HHmmss')"
  Push-Location $repo
  try { powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'graphics-acceptance.ps1') -NativeExe (Join-Path $BuildDir 'corevideo-native.exe') -ReportDirectory $report | Out-Host; $probeCode = $LASTEXITCODE }
  finally { Pop-Location }
  $reportJson = Join-Path $repo "$report/graphics-acceptance-report.json"
  $web = @()
  if (Test-Path $reportJson) {
    $r = Get-Content $reportJson -Raw | ConvertFrom-Json
    $cases = @($r.cases) + @($r.results) | Where-Object { $_ }
    $web = @($cases | Where-Object { ($_ | ConvertTo-Json -Depth 4 -Compress) -match '(?i)web|browser' } | ForEach-Object { ($_ | ConvertTo-Json -Depth 3 -Compress).Substring(0, [Math]::Min(300, ($_ | ConvertTo-Json -Depth 3 -Compress).Length)) })
  }
  $line = "[D] unit: $($unit -join ' '); graphics probe exit $probeCode; Web page / browser cases: $($web.Count)"
  Write-Host $line
  foreach ($w in $web) { Write-Host "    $w" }
  $results.steps += [ordered]@{ name = 'D'; exit = $probeCode; report = $reportJson; unit = "$unit"; webCases = $web; line = $line; seconds = [int]((Get-Date) - $t0).TotalSeconds }
  Write-Window
}
$results.endedAt = (Get-Date).ToString('o')
Write-Window
Write-Host "window done: $Out\window.json"
