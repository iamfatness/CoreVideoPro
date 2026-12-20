using System.Collections.Concurrent;
using CoreVideoPro.Control.Gateway;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>Settings > Remote storage: URL, show id and the toggle round-trip through the app settings
/// file; the show secret goes to Windows Credential Manager only (never the settings JSON, plain or
/// DPAPI). Every credential here uses a test-only target name and is deleted afterwards; the owner's
/// <see cref="WindowsCredentialSecretStore.DefaultTargetName"/> entry is never touched.</summary>
public sealed class RemoteGatewaySettingsStorageTests : IDisposable
{
    private const string Secret = "Remote-SECRET-value/with+chars=42";

    private readonly string _folder = Path.Combine(Path.GetTempPath(), "cvp-remote-settings-" + Guid.NewGuid().ToString("N"));
    private readonly WindowsCredentialSecretStore _credentials = new("CoreVideoPro-Test/RemoteGateway/" + Guid.NewGuid().ToString("N"));

    public void Dispose()
    {
        try { _credentials.Delete(); } catch { }
        try { Directory.Delete(_folder, true); } catch { }
    }

    private FileProductionOutputPreferencesStore Store() =>
        new(_folder, protectSecret: DpapiSecretProtector.Protect, unprotectSecret: DpapiSecretProtector.Unprotect);

    [Fact]
    public void Defaults_AreRemoteCrewOff_DefaultGateway_NoShow()
    {
        var p = new ProductionOutputPreferences();
        Assert.False(p.RemoteEnabled);
        Assert.Null(p.RemoteGatewayUrl);
        Assert.Null(p.RemoteShowId);
        Assert.Equal("https://remote.corevideo.io", GatewaySettingsResolver.DefaultUrl);
        Assert.False(GatewaySettings.Default.Enabled);
    }

    [Fact]
    public void Settings_RoundTrip_AndTheSecretNeverReachesTheSettingsFile()
    {
        // The secret goes to the credential store; only URL, show and toggle go to the settings file.
        _credentials.Write("office-hours", Secret);
        Store().Save(new ProductionOutputPreferences { RemoteEnabled = true, RemoteGatewayUrl = "https://remote.corevideo.io", RemoteShowId = "office-hours" });

        var raw = File.ReadAllText(Path.Combine(_folder, FileProductionOutputPreferencesStore.DefaultFileName));
        Assert.DoesNotContain(Secret, raw, StringComparison.Ordinal);
        Assert.Contains("\"RemoteEnabled\": true", raw, StringComparison.Ordinal);
        Assert.Contains("\"RemoteShowId\": \"office-hours\"", raw, StringComparison.Ordinal);
        Assert.DoesNotContain("RemoteSecret", raw, StringComparison.Ordinal);
        Assert.DoesNotContain("RemoteKey", raw, StringComparison.Ordinal);

        var loaded = Store().Load()!;
        Assert.True(loaded.RemoteEnabled);
        Assert.Equal("https://remote.corevideo.io", loaded.RemoteGatewayUrl);
        Assert.Equal("office-hours", loaded.RemoteShowId);

        // Settings + credential store resolve to a link carrying the secret only in the header.
        var resolution = GatewaySettingsResolver.Resolve(
            new GatewaySettings(loaded.RemoteEnabled, loaded.RemoteGatewayUrl, loaded.RemoteShowId), _credentials.Read, _ => null);
        Assert.Equal(GatewayConfigSource.Settings, resolution.Source);
        Assert.Equal("Bearer " + Secret, resolution.Options!.AuthorizationHeader);
        Assert.DoesNotContain(Secret, resolution.Options.DisplayUri, StringComparison.Ordinal);
        Assert.DoesNotContain(Secret, resolution.Options.ToString(), StringComparison.Ordinal);
    }

    [Fact]
    public void ThePreferencesTypeHasNoRemoteSecretField()
    {
        // A future "convenience" field for the secret would put it back in the JSON; refuse it here.
        var names = typeof(ProductionOutputPreferences).GetProperties().Select(p => p.Name).Where(n => n.StartsWith("Remote", StringComparison.Ordinal)).ToArray();
        Assert.Equal(new[] { "RemoteEnabled", "RemoteGatewayUrl", "RemoteShowId" }, names.Order().ToArray());
        Assert.DoesNotContain(ProductionOutputPreferencesSerializer.SecretFieldNames, n => n.StartsWith("Remote", StringComparison.Ordinal));
    }

    [Fact]
    public void OlderSettingsFile_LoadsWithRemoteCrewOff()
    {
        Directory.CreateDirectory(_folder);
        File.WriteAllText(Path.Combine(_folder, FileProductionOutputPreferencesStore.DefaultFileName), "{\"Version\": 20, \"TallyEnabled\": true}");
        var loaded = Store().Load()!;
        Assert.False(loaded.RemoteEnabled);
        Assert.Null(loaded.RemoteShowId);
    }

    [Fact]
    public void CredentialStore_RoundTrips_IsKeyedByShow_AndDeletes()
    {
        Assert.Null(_credentials.Read("office-hours"));
        _credentials.Write("office-hours", "  " + Secret + "  ");
        Assert.Equal(Secret, _credentials.Read("office-hours"));
        Assert.Null(_credentials.Read("other-show"));  // never sent to another show

        _credentials.Write("office-hours", "rotated-" + Secret);
        Assert.Equal("rotated-" + Secret, _credentials.Read("office-hours"));

        _credentials.Delete();
        Assert.Null(_credentials.Read("office-hours"));
        _credentials.Delete();  // deleting nothing is not an error
    }

    [Fact]
    public void CredentialStore_RefusesEmptyOrOversizedInput_Loudly()
    {
        Assert.Throws<ArgumentException>(() => _credentials.Write("", Secret));
        Assert.Throws<ArgumentException>(() => _credentials.Write("office-hours", "   "));
        Assert.Throws<ArgumentException>(() => _credentials.Write("office-hours", new string('x', 5000)));
    }

    [Fact]
    public void IsolatedRuns_UseTheirOwnCredentialTarget()
    {
        var a = WindowsCredentialSecretStore.IsolatedTargetName(Path.Combine(Path.GetTempPath(), "probe-a"));
        var b = WindowsCredentialSecretStore.IsolatedTargetName(Path.Combine(Path.GetTempPath(), "probe-b"));
        Assert.StartsWith(WindowsCredentialSecretStore.DefaultTargetName + "/isolated-", a);
        Assert.NotEqual(a, b);
        Assert.NotEqual(WindowsCredentialSecretStore.DefaultTargetName, a);
    }

    [Fact]
    public async Task Controller_WithTheCredentialStore_SavesTheSecretThereAndNeverLogsIt()
    {
        var log = new ConcurrentQueue<string>();
        await using var controller = new RemoteGatewayController(_credentials, log.Enqueue, _ => null);
        controller.Restore(new GatewaySettings(true, "https://remote.corevideo.io", "office-hours"));
        Assert.False(controller.HasSecret);
        Assert.Equal("Off — Paste the show secret from the gateway's admin page", controller.StatusLine);

        // No control surface yet (no client factory): saving resolves but does not dial.
        await controller.ReplaceSecretAsync(Secret);
        Assert.True(controller.HasSecret);
        Assert.Equal(Secret, _credentials.Read("office-hours"));
        Assert.Equal(GatewayConfigSource.Settings, controller.Resolution.Source);
        Assert.False(controller.IsRunning);
        Assert.All(log, line => Assert.DoesNotContain(Secret, line, StringComparison.Ordinal));
        Assert.DoesNotContain(Secret, controller.StatusLine, StringComparison.Ordinal);
    }

    [Theory]
    [InlineData("td", "TD")]
    [InlineData("A1", "A1")]
    [InlineData("gfx", "GFX")]
    [InlineData("producer", "Producer")]
    [InlineData("", "Crew")]
    [InlineData("camera", "Camera")]
    public void CrewRoles_ReadPlainly(string role, string expected) =>
        Assert.Equal(expected, RemoteCrewRow.RoleLabel(role));
}
