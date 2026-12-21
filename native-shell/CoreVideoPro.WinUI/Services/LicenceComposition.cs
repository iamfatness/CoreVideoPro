using CoreVideoPro.Licensing;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// The one place that builds the app's <see cref="LicenceService"/> (platform phase 2, docs/reference/cvp-licence.md):
/// <list type="bullet">
/// <item>the account folder <see cref="CoreVideoAppData.AccountDirectory"/> (<c>COREVIDEO_ACCOUNT_DIR</c> when set), with the real
/// DPAPI <see cref="DpapiSecretProtector.Protect"/> / <see cref="DpapiSecretProtector.Unprotect"/> for the refresh credential and the
/// JWKS cache;</item>
/// <item>the machine key in CNG (<see cref="CngMachineKeyStore"/>, user scope, not exportable);</item>
/// <item>the platform origin: <see cref="LicenceService.ProductionOrigin"/>, or <see cref="PlatformUrlVariable"/> when set, in any
/// build. An override makes <see cref="LicenceSnapshot.NonProductionOrigin"/> true and the Account page says so. An override that is
/// not a usable origin is refused loudly: no service, and the page names the variable (never a silent fall-back to production).</item>
/// </list>
/// Construction does no I/O; <see cref="LicenceService.StartBackground"/> starts it on the thread pool.
/// </summary>
public sealed class LicenceComposition : IAsyncDisposable
{
    public const string PlatformUrlVariable = "COREVIDEO_PLATFORM_URL";

    private readonly HttpMessageHandler _platformHandler;
    private readonly HttpMessageHandler _cloudHandler;
    private readonly PlatformClient _client;

    private LicenceComposition(LicenceService service, Uri origin, HttpMessageHandler platformHandler, HttpMessageHandler cloudHandler,
        PlatformClient client, string? proxyRefusal)
    {
        Service = service;
        Origin = origin;
        _platformHandler = platformHandler;
        _cloudHandler = cloudHandler;
        _client = client;
        ProxyRefusal = proxyRefusal;
    }

    public LicenceService Service { get; }

    /// <summary>The platform origin this app talks to.</summary>
    public Uri Origin { get; }

    public bool NonProduction => !string.Equals(Origin.GetLeftPart(UriPartial.Authority), LicenceService.ProductionOrigin, StringComparison.Ordinal);

    /// <summary>Set when the QA proxy variable is set but refused (shown on the page, not only traced).</summary>
    public string? ProxyRefusal { get; }

    /// <summary>
    /// The origin for <paramref name="setting"/> (the value of <see cref="PlatformUrlVariable"/>): production when unset or blank,
    /// the override when it is <c>https://host[:port]</c> (or <c>http://</c> on loopback) with no path, query or userinfo, else null
    /// with <paramref name="refusal"/> naming the variable. Pure, for tests.
    /// </summary>
    public static Uri? ResolveOrigin(string? setting, out string? refusal)
    {
        refusal = null;
        if (string.IsNullOrWhiteSpace(setting)) return new Uri(LicenceService.ProductionOrigin);
        var value = setting.Trim();
        if (Uri.TryCreate(value, UriKind.Absolute, out var uri) && uri.UserInfo.Length == 0 && uri.Query.Length == 0 && uri.Fragment.Length == 0
            && uri.AbsolutePath == "/" && (uri.Scheme == Uri.UriSchemeHttps || (uri.Scheme == Uri.UriSchemeHttp && uri.IsLoopback)))
        {
            return new Uri(uri.GetLeftPart(UriPartial.Authority));
        }
        refusal = $"{PlatformUrlVariable} is set but is not https://host[:port] (http only on this PC), so sign-in is off. Clear it or fix it, then restart CoreVideo Pro.";
        return null;
    }

    /// <summary>
    /// Builds the service, or returns null with <paramref name="refusal"/> (a bad override, an unusable account folder variable).
    /// <paramref name="log"/> receives the service's fixed, secret-free diagnostic lines only. Never throws.
    /// </summary>
    public static LicenceComposition? TryCreate(Action<string> log, out string? refusal)
    {
        ArgumentNullException.ThrowIfNull(log);
        HttpMessageHandler? platformHandler = null;
        HttpMessageHandler? cloudHandler = null;
        try
        {
            if (ResolveOrigin(Environment.GetEnvironmentVariable(PlatformUrlVariable), out refusal) is not { } origin) return null;
            var directory = CoreVideoAppData.AccountDirectory();
            var store = new AccountStore(directory, DpapiSecretProtector.Protect, DpapiSecretProtector.Unprotect);
            platformHandler = PlatformHttp.CreateHandler(Environment.GetEnvironmentVariable(PlatformHttp.ProxyVariable), out var proxyRefusal);
            cloudHandler = CloudKindDetector.CreateHandler();
            var clock = new PlatformClock(() => DateTimeOffset.UtcNow);
            var client = new PlatformClient(platformHandler, origin, clock, new DpopProofs(clock), PlatformClient.DefaultTimeout);
            var service = new LicenceService(store, new CngMachineKeyStore(), client, new CloudKindDetector(cloudHandler, CloudKindDetector.DefaultTimeout),
                () => DateTimeOffset.UtcNow, new TimeProviderTimerScheduler(), log: log);
            if (proxyRefusal is not null) log("licence: " + proxyRefusal);
            return new LicenceComposition(service, origin, platformHandler, cloudHandler, client, proxyRefusal);
        }
        catch (Exception ex)
        {
            platformHandler?.Dispose();
            cloudHandler?.Dispose();
            // The type only: a message could carry a path, and nothing here is worth more than the fact that it failed.
            refusal = "CoreVideo could not start the account service.";
            log($"licence: composition failed ({ex.GetType().Name})");
            return null;
        }
    }

    public async ValueTask DisposeAsync()
    {
        try
        {
            await Service.DisposeAsync().ConfigureAwait(false);
        }
        finally
        {
            _client.Dispose();
            _platformHandler.Dispose();
            _cloudHandler.Dispose();
        }
    }
}
