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
    public static bool Dormant => false;
#elif COREVIDEO_LICENCE_DORMANT
    // A release build with the launch gate off (native-shell\LicenceGate.props, #1573): licensing dormant, nothing read at launch.
    public static bool Enforced => false;
    public static bool Dormant => true;
#else
    public static bool Enforced => true;
    public static bool Dormant => false;
#endif

    /// <summary>The launch.log line for a launch this build does not gate: a release build with the gate off, or the dev build.</summary>
    public static string NotEnforcedLine => Dormant ? AppLaunchHost.GateOffLine : AppLaunchHost.DevBuildLine;

    /// <summary>The assembly's <c>CoreVideoLicence</c> stamp (<c>enforced</c> or <c>dev</c>), or null when it has none.</summary>
    public static string? AssemblyStamp { get; } = typeof(BuildLicencePolicy).Assembly.GetCustomAttributes<AssemblyMetadataAttribute>()
        .FirstOrDefault(a => a.Key == MetadataKey)?.Value;

    /// <summary>
    /// <c>enforced</c>, <c>dormant</c> or <c>dev</c> when the compile constants and the assembly stamp agree, else <c>mismatch</c> (a
    /// build that must never ship: the packaging probe accepts only the value native-shell\LicenceGate.props names).
    /// </summary>
    public static string Enforcement => EnforcementFor(Enforced, Dormant, AssemblyStamp);

    internal static string EnforcementFor(bool enforced, bool dormant, string? stamp) => (enforced, dormant, stamp) switch
    {
        (true, false, "enforced") => "enforced",
        (false, true, "dormant") => "dormant",
        (false, false, "dev") => "dev",
        _ => "mismatch",
    };
}
