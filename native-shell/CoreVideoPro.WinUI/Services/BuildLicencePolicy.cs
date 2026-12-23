using System.Reflection;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// Whether this build enforces the licence at launch (platform phase 2, docs/reference/cvp-licence.md "Build policy"). Every build
/// enforces except the dev build (the MSBuild property named in docs/reference/cvp-licence.md), which defines <c>COREVIDEO_DEV_BUILD</c> and
/// stamps <c>[assembly: AssemblyMetadata("CoreVideoLicence", "dev")]</c>. Only <c>scripts/launch-native.ps1</c> (<c>npm run app</c>)
/// sets it; every packaging path proves it did not with <c>--verify-licence-policy</c> (<see cref="LicencePolicyProbe"/>).
/// </summary>
public static class BuildLicencePolicy
{
    public const string MetadataKey = "CoreVideoLicence";

#if COREVIDEO_DEV_BUILD
    public static bool Enforced => false;
#else
    public static bool Enforced => true;
#endif

    /// <summary>The assembly's <c>CoreVideoLicence</c> stamp (<c>enforced</c> or <c>dev</c>), or null when it has none.</summary>
    public static string? AssemblyStamp { get; } = typeof(BuildLicencePolicy).Assembly.GetCustomAttributes<AssemblyMetadataAttribute>()
        .FirstOrDefault(a => a.Key == MetadataKey)?.Value;

    /// <summary>
    /// <c>enforced</c> or <c>dev</c> when the compile constant and the assembly stamp agree, else <c>mismatch</c> (a build that must
    /// never ship: the probe's caller fails on anything but <c>enforced</c>).
    /// </summary>
    public static string Enforcement => (Enforced, AssemblyStamp) switch
    {
        (true, "enforced") => "enforced",
        (false, "dev") => "dev",
        _ => "mismatch",
    };
}
