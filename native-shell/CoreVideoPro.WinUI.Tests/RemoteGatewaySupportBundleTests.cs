using System.Collections.Concurrent;
using System.IO.Compression;
using CoreVideoPro.Control.Gateway;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>The CVP Remote show secret never appears in a support bundle (the secrets-at-rest rule in
/// docs/reference/secrets-and-oauth.md: every new secret gets a bundle redaction test). Covers the
/// real controller's log lines, the shapes a future log line could quote the secret in, the bundle
/// JSON, and the archive's default sources (which never include the secrets file).</summary>
public sealed class RemoteGatewaySupportBundleTests : IDisposable
{
    private const string Secret = "gw-SECRET-7f3a9c/with+chars=";

    private readonly string _root = Path.Combine(Path.GetTempPath(), "cvp-remote-bundle-" + Guid.NewGuid().ToString("N"));

    public RemoteGatewaySupportBundleTests() => Directory.CreateDirectory(_root);

    public void Dispose()
    {
        try { Directory.Delete(_root, true); } catch { }
    }

    [Fact]
    public void LogRedactor_ScrubsEveryShapeTheGatewaySecretCouldTake()
    {
        var log = string.Join('\n',
            $"control: gateway: dial wss://remote.corevideo.io/show/office-hours/cvp Authorization: Bearer {Secret}",
            $"env: COREVIDEO_GATEWAY_KEY={Secret}",
            $"control: gateway: legacy dial wss://remote.corevideo.io/show/office-hours/cvp?key={Secret}",
            $"settings: {{ \"RemoteShowId\": \"office-hours\", \"showSecret\": \"{Secret}\" }}");

        var redacted = SupportBundleLogRedactor.Redact(log);

        Assert.DoesNotContain(Secret, redacted, StringComparison.Ordinal);
        Assert.Contains("remote.corevideo.io/show/office-hours/cvp", redacted, StringComparison.Ordinal);
        Assert.Contains("\"RemoteShowId\": \"office-hours\"", redacted, StringComparison.Ordinal);
    }

    [Fact]
    public async Task SupportBundleArchive_NeverCarriesTheSecret()
    {
        // A real controller run writes the launch.log lines (start, secret replaced, 4001 hold-down).
        var secrets = new DpapiGatewaySecretStore(Path.Combine(_root, "remote"));
        var log = new ConcurrentQueue<string>();
        await using (var controller = new RemoteGatewayController(secrets, line => log.Enqueue("control: " + line), _ => null))
        {
            await controller.Restore(new GatewaySettings(true, "https://remote.corevideo.io", "office-hours"));
            await controller.ReplaceSecretAsync("office-hours", Secret);
            await controller.StartAsync(_ => throw new InvalidOperationException("no surface in this test"));
            await controller.ConnectAsync();
        }

        Assert.NotEmpty(log);
        var launchLog = Path.Combine(_root, "launch.log");
        await File.WriteAllLinesAsync(launchLog, log.Append($"stray: Authorization: Bearer {Secret}"));

        var bundle = SupportBundleBuilder.Build(snapshot: null, health: new MediaCoreHealth { Stopped = true },
            app: new SupportBundleAppInfo { Platform = "winui-desktop" });
        var jsonPath = Path.Combine(_root, "support-test.json");
        await File.WriteAllTextAsync(jsonPath, SupportBundleBuilder.Serialize(bundle));
        var dumps = Path.Combine(_root, "CrashDumps");
        Directory.CreateDirectory(dumps);

        var zipPath = SupportBundleArchiveBuilder.DefaultArchivePath(jsonPath);
        await SupportBundleArchiveBuilder.WriteArchiveAsync(zipPath, jsonPath, new SupportBundleArchiveOptions
        {
            LogSources = [new SupportBundleArchiveSource { EntryName = "launch.log", Path = launchLog }],
            CrashDumpsDirectory = dumps
        });

        using var zip = ZipFile.OpenRead(zipPath);
        Assert.Contains(zip.Entries, e => e.FullName.EndsWith("launch.log", StringComparison.Ordinal));
        foreach (var entry in zip.Entries)
        {
            using var reader = new StreamReader(entry.Open());
            var text = await reader.ReadToEndAsync();
            Assert.DoesNotContain(Secret, text, StringComparison.Ordinal);
        }

        // At rest the secret is a DPAPI value in its own file, which no default bundle source collects.
        Assert.DoesNotContain(Secret, await File.ReadAllTextAsync(Path.Combine(_root, "remote", DpapiGatewaySecretStore.FileName)), StringComparison.Ordinal);
        Assert.DoesNotContain(SupportBundleArchiveOptions.CreateDefault().LogSources,
            source => source.Path.Contains(DpapiGatewaySecretStore.FileName, StringComparison.OrdinalIgnoreCase) ||
                      source.Path.Contains(Path.DirectorySeparatorChar + "remote" + Path.DirectorySeparatorChar, StringComparison.OrdinalIgnoreCase));
    }
}
