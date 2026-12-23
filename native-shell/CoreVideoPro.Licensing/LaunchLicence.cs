namespace CoreVideoPro.Licensing;

/// <summary>
/// The tier a process runs with, decided once at launch (contract P4) and never changed while it runs (spec 8.2).
/// <see cref="NotEnforced"/>: a dev build (<c>COREVIDEO_DEV_BUILD</c>) or a verification probe; nothing was read.
/// </summary>
public enum LaunchTier
{
    NotEnforced,
    Licensed,
    Trial,
}

/// <summary>
/// The licence this process runs with: decided once per process by <see cref="LaunchGate"/> (through
/// <see cref="LicenceService.DecideLaunchAsync"/> in the app), immutable. <see cref="Lease"/> is the verified lease it started on
/// (null when not enforced). It holds no lease JWS, token or credential.
/// </summary>
public sealed record LaunchLicence(LaunchTier Tier, LeaseClaims? Lease)
{
    /// <summary>Every output carries the trial watermark (ruling 2). Only a trial launch asks for it.</summary>
    public bool OutputWatermark => Tier == LaunchTier.Trial;

    /// <summary>A dev build or a <c>--verify-*</c> probe: no account was read and no output is marked.</summary>
    public static LaunchLicence NotEnforced { get; } = new(LaunchTier.NotEnforced, null);
}
