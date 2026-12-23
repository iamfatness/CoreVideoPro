# Release licence gate (docs/reference/cvp-licence.md "Build policy"; docs/reference/beta-release-runbook.md).
# Every packaging path runs this on the exe it is about to ship:
#   1. the exe's licence policy probe must report enforcement "enforced" (a dev build, or a build whose compile constant and
#      assembly stamp disagree, never ships);
#   2. scripts/check-platform-jwks.mjs: the platform answers /healthz and every live lease signing key is bundled (spec 10).
# Called by scripts/package-native.ps1, scripts/package-native-msix.ps1, scripts/package-alpha.ps1 and
# .github/workflows/beta-candidate.yml.
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$Exe
)
$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
$exePath = (Resolve-Path -LiteralPath $Exe).Path

$reportDir = Join-Path ([IO.Path]::GetTempPath()) "corevideo-licence-policy-$([guid]::NewGuid().ToString('N'))"
$report = Join-Path $reportDir 'report.json'
New-Item -ItemType Directory -Path $reportDir -Force | Out-Null
try {
    Write-Host "[licence] probing $exePath ..." -ForegroundColor Cyan
    $process = Start-Process -FilePath $exePath -ArgumentList @('--verify-licence-policy', "`"$report`"") -WindowStyle Hidden -PassThru
    if (-not $process.WaitForExit(60000)) {
        Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue
        throw 'The licence policy probe timed out.'
    }
    if ($process.ExitCode -ne 0) { throw "The licence policy probe failed (exit $($process.ExitCode))." }
    if (-not (Test-Path -LiteralPath $report -PathType Leaf)) { throw 'The licence policy probe wrote no report.' }
    $policy = Get-Content -LiteralPath $report -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($policy.enforcement -ne 'enforced') {
        throw "This build's licence enforcement is '$($policy.enforcement)', not 'enforced'. Build it without the dev build property."
    }
    Write-Host "[licence] enforcement=$($policy.enforcement) version=$($policy.version) commit=$($policy.commit)" -ForegroundColor Green
}
finally {
    Remove-Item -LiteralPath $reportDir -Recurse -Force -ErrorAction SilentlyContinue
}

Write-Host '[licence] checking the platform and its signing keys ...' -ForegroundColor Cyan
& node (Join-Path $repoRoot 'scripts/check-platform-jwks.mjs')
if ($LASTEXITCODE -ne 0) { throw "scripts/check-platform-jwks.mjs failed (exit $LASTEXITCODE)." }
