# Stage the Node.js runtime beside the packaged app for the Daktronics scoreboard
# adapter (`daktronics-scoreboard.mjs`, docs/reference/sports-scoreboard.md).
# The OHG show engine that used to ship here was retired (#1424); only
# `<AppDir>/node/node.exe` and the `corevideo-node-runtime.json` manifest are
# staged. The adapter script itself is copied by the packaging script.
param(
  [Parameter(Mandatory = $true)]
  [string]$AppDir,
  [string]$NodeExe = ""
)

$ErrorActionPreference = "Stop"

function Write-NodeRuntimeManifest {
  param(
    [string]$NodeVersion,
    [string]$Entry,
    [string]$NodeSource
  )

  $manifest = @{
    nodeVersion = $NodeVersion
    stagedAtUtc = (Get-Date).ToUniversalTime().ToString("o")
    entry = $Entry
    nodeSource = $NodeSource
  } | ConvertTo-Json -Depth 4

  $manifestPath = Join-Path $AppDir "corevideo-node-runtime.json"
  $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
  $resolvedManifestPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($manifestPath)
  [System.IO.File]::WriteAllText($resolvedManifestPath, $manifest, $utf8NoBom)
}

function Resolve-NodeExe {
  param([string]$Override)

  if ($Override -and (Test-Path $Override)) {
    return (Resolve-Path $Override).ProviderPath
  }

  if ($env:COREVIDEO_NODE_EXE -and (Test-Path $env:COREVIDEO_NODE_EXE)) {
    return (Resolve-Path $env:COREVIDEO_NODE_EXE).ProviderPath
  }

  $node = Get-Command node -ErrorAction SilentlyContinue
  if ($node) {
    return $node.Source
  }

  return $null
}

if (-not (Test-Path $AppDir)) {
  New-Item -ItemType Directory -Path $AppDir -Force | Out-Null
}

$nodeSource = Resolve-NodeExe -Override $NodeExe
if (-not $nodeSource) {
  throw "node.exe not found. Pass -NodeExe, set COREVIDEO_NODE_EXE, or ensure node is on PATH."
}

$versionOutput = & $nodeSource --version
if ($LASTEXITCODE -ne 0) {
  throw "Failed to run '$nodeSource --version' (exit $LASTEXITCODE)."
}
$versionString = $versionOutput.Trim()
if ($versionString -notmatch '^v(\d+)\.') {
  throw "Unable to parse Node version from '$versionString'."
}
Write-Host "[node-runtime] staging node $versionString runtime beside packaged app..." -ForegroundColor Cyan

$nodeOutDir = Join-Path $AppDir "node"
if (-not (Test-Path $nodeOutDir)) {
  New-Item -ItemType Directory -Path $nodeOutDir -Force | Out-Null
}
Copy-Item -Path $nodeSource -Destination (Join-Path $nodeOutDir "node.exe") -Force
Write-Host "[node-runtime] staged node.exe from $nodeSource" -ForegroundColor DarkGray

Write-NodeRuntimeManifest -NodeVersion $versionString -Entry "daktronics-scoreboard.mjs" -NodeSource $nodeSource

Write-Host "[node-runtime] staged scoreboard adapter runtime ($versionString) into $AppDir" -ForegroundColor DarkGray
