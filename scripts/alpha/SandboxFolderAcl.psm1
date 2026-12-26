# CEF's sandbox folder permission (docs/reference/cef-updates.md, step 7): the installer grants
# ALL RESTRICTED APPLICATION PACKAGES (S-1-15-2-2) read and execute, inherited by files and folders, on
# the install folder (scripts/alpha/installer.nsi, CEF cmake SET_LPAC_ACLS). Used by
# Test-AlphaInstaller.ps1 so the grant cannot silently regress; unit-tested by Test-SandboxFolderAcl.ps1.
Set-StrictMode -Version Latest

$script:RestrictedPackagesSid = 'S-1-15-2-2'

# Returns $null when the folder carries the grant, else a sentence saying what is missing.
function Get-SandboxFolderAclProblem {
    param([Parameter(Mandatory = $true)][string]$Path)
    if (-not (Test-Path -LiteralPath $Path -PathType Container)) { return "Not a folder: $Path" }
    $acl = Get-Acl -LiteralPath $Path
    $rules = @($acl.GetAccessRules($true, $true, [Security.Principal.SecurityIdentifier]) |
        Where-Object { $_.IdentityReference.Value -eq $script:RestrictedPackagesSid })
    if (-not $rules.Count) { return "No access rule for ALL RESTRICTED APPLICATION PACKAGES ($script:RestrictedPackagesSid) on $Path" }
    $need = [Security.AccessControl.FileSystemRights]::ReadAndExecute
    $inherit = [Security.AccessControl.InheritanceFlags]::ContainerInherit -bor [Security.AccessControl.InheritanceFlags]::ObjectInherit
    $good = @($rules | Where-Object {
        $_.AccessControlType -eq [Security.AccessControl.AccessControlType]::Allow -and
        (($_.FileSystemRights -band $need) -eq $need) -and
        (($_.InheritanceFlags -band $inherit) -eq $inherit) -and
        -not ($_.PropagationFlags -band [Security.AccessControl.PropagationFlags]::NoPropagateInherit)
    })
    if (-not $good.Count) { return "ALL RESTRICTED APPLICATION PACKAGES ($script:RestrictedPackagesSid) lacks an inherited (OI)(CI) read-and-execute allow rule on $Path" }
    $denied = @($rules | Where-Object { $_.AccessControlType -eq [Security.AccessControl.AccessControlType]::Deny })
    if ($denied.Count) { return "ALL RESTRICTED APPLICATION PACKAGES ($script:RestrictedPackagesSid) has a deny rule on $Path" }
    $null
}

Export-ModuleMember -Function Get-SandboxFolderAclProblem
