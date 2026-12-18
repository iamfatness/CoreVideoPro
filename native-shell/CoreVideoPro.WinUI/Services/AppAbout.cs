using System.Reflection;

namespace CoreVideoPro.WinUI.Services;

/// <summary>What Settings › Health and support › About shows: the product name and build version,
/// and the third-party trademark lines a licence asks the About box to carry
/// (docs/reference/ndi-licensing.md).</summary>
public static class AppAbout
{
    public static string ProductName => "CoreVideo Pro";

    /// <summary>The informational version without its commit suffix ("1.4.0"), or "unknown".</summary>
    public static string Version { get; } = ReadVersion();

    public static string VersionLabel => $"{ProductName} {Version}";

    public static string NdiTrademarkNotice => NdiAttribution.TrademarkNotice;

    private static string ReadVersion()
    {
        var informational = (Assembly.GetEntryAssembly() ?? typeof(AppAbout).Assembly)
            .GetCustomAttribute<AssemblyInformationalVersionAttribute>()?.InformationalVersion;
        if (string.IsNullOrWhiteSpace(informational)) return "unknown";
        var plus = informational.IndexOf('+');
        return plus >= 0 ? informational[..plus] : informational;
    }
}
