# Unit test for SandboxFolderAcl.psm1 on throwaway folders under TEMP; never touches an installation.
[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'SandboxFolderAcl.psm1') -Force
$root = Join-Path ([IO.Path]::GetTempPath()) ('corevideo-sandbox-acl-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $root | Out-Null
function New-Case([string]$name, [string[]]$grant) {
    $dir = Join-Path $root $name
    New-Item -ItemType Directory -Path $dir | Out-Null
    # A per-user install folder's shape: SYSTEM, Administrators, the user; nothing inherited.
    $null = & icacls $dir /inheritance:r /grant:r '*S-1-5-18:(OI)(CI)(F)' '*S-1-5-32-544:(OI)(CI)(F)' "*$([Security.Principal.WindowsIdentity]::GetCurrent().User.Value):(OI)(CI)(F)"
    if ($LASTEXITCODE -ne 0) { throw "icacls failed preparing $name" }
    if ($grant) { $null = & icacls $dir @grant; if ($LASTEXITCODE -ne 0) { throw "icacls failed granting $name" } }
    $dir
}
try {
    $cases = @(
        @{ name='granted'; grant=@('/grant', '*S-1-15-2-2:(OI)(CI)(RX)'); problem='' },
        @{ name='missing'; grant=@(); problem='No access rule' },
        @{ name='not-inherited'; grant=@('/grant', '*S-1-15-2-2:(RX)'); problem='lacks an inherited' },
        @{ name='read-only'; grant=@('/grant', '*S-1-15-2-2:(OI)(CI)(R)'); problem='lacks an inherited' },
        @{ name='denied'; grant=@('/grant', '*S-1-15-2-2:(OI)(CI)(RX)', '/deny', '*S-1-15-2-2:(OI)(CI)(W)'); problem='has a deny rule' }
    )
    foreach ($case in $cases) {
        $dir = New-Case $case.name $case.grant
        $problem = Get-SandboxFolderAclProblem -Path $dir
        if ($case.problem) {
            if (-not $problem -or -not $problem.Contains($case.problem)) { throw "$($case.name): expected '$($case.problem)', got '$problem'" }
        } elseif ($problem) { throw "$($case.name): $problem" }
        Write-Host "PASS $($case.name)"
    }
    if (-not (Get-SandboxFolderAclProblem -Path (Join-Path $root 'absent')).StartsWith('Not a folder')) { throw 'absent: not reported' }
    Write-Host 'PASS absent'
    Write-Host "$($cases.Count + 1) sandbox folder ACL checks passed."
} finally {
    if ([IO.Path]::GetDirectoryName($root).TrimEnd('\') -eq ([IO.Path]::GetTempPath()).TrimEnd('\')) { Remove-Item -LiteralPath $root -Recurse -Force }
}
