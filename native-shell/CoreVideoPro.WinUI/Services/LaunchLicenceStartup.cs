using CoreVideoPro.Licensing;

namespace CoreVideoPro.WinUI.Services;

/// <summary>The licence service (or why there is none) and the licence this process runs with, decided before the Studio is built.</summary>
internal sealed record LaunchStartup(LicenceComposition? Composition, string? Refusal, LaunchLicence Licence);

/// <summary>
/// The launch gate in the app (platform phase 2, Task 9, contract P4), run once by <c>App.OnLaunched</c> on the normal launch path only;
/// every <c>--verify-*</c> probe returns before it and builds its Studio with <see cref="LaunchLicence.NotEnforced"/>.
/// <list type="bullet">
/// <item>A dev build (<see cref="BuildLicencePolicy.Enforced"/> false) decides <c>NotEnforced</c> without reading anything and logs
/// <c>licence: dev build, not enforced</c>.</item>
/// <item>An enforced build awaits <see cref="LicenceService.DecideLaunchAsync"/>, which does its file, DPAPI, CNG and platform work on
/// the thread pool: the UI thread only awaits.</item>
/// </list>
/// </summary>
internal static class LaunchLicenceStartup
{
    public const string DevBuildLine = "licence: dev build, not enforced";

    public static async Task<LaunchStartup> DecideAsync(bool enforced, Action<string> log)
    {
        ArgumentNullException.ThrowIfNull(log);
        // Construction does no I/O (Settings > Account needs the service in every build).
        var composition = LicenceComposition.TryCreate(log, out var refusal);
        if (!enforced)
        {
            log(DevBuildLine);
            return new LaunchStartup(composition, refusal, LaunchLicence.NotEnforced);
        }

        LaunchDecision decision;
        if (composition is null)
        {
            decision = new LaunchDecision.SignIn("account-unreadable");
        }
        else
        {
            try
            {
                decision = await composition.Service.DecideLaunchAsync(enforced: true, CancellationToken.None);
            }
            catch (Exception ex)
            {
                log($"licence: launch decision failed ({ex.GetType().Name})");
                decision = new LaunchDecision.SignIn("account-unreadable");
            }
        }
        var (licence, line) = Resolve(decision);
        log(line);
        return new LaunchStartup(composition, refusal, licence);
    }

    /// <summary>
    /// The licence an enforced launch runs with, and its launch.log line (a short code, never a secret). Until the sign-in screen
    /// exists, <see cref="LaunchDecision.SignIn"/> starts the Studio with every output watermarked: it never starts clean.
    /// </summary>
    internal static (LaunchLicence Licence, string Line) Resolve(LaunchDecision decision) => decision switch
    {
        LaunchDecision.Start { Licence.Tier: LaunchTier.Licensed } s => (s.Licence, "licence: enforced, licensed"),
        LaunchDecision.Start { Licence.Tier: LaunchTier.Trial } s => (s.Licence, "licence: enforced, trial, outputs watermarked"),
        LaunchDecision.SignIn s => (new LaunchLicence(LaunchTier.Trial, null), $"licence: enforced, sign in needed ({s.Reason}), outputs watermarked"),
        LaunchDecision.RenewThenDecide r => (new LaunchLicence(LaunchTier.Trial, null), $"licence: enforced, sign in needed ({r.Reason}), outputs watermarked"),
        _ => (new LaunchLicence(LaunchTier.Trial, null), "licence: enforced, sign in needed (lease-invalid), outputs watermarked"),
    };
}
