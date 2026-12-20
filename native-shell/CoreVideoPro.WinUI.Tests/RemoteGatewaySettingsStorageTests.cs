using System.Collections.Concurrent;
using CoreVideoPro.Control.Gateway;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>Settings > Remote storage: URL, show id and the toggle round-trip through the app settings
/// file; the show secret goes to its own DPAPI file (<see cref="DpapiGatewaySecretStore"/>), one entry
/// per show, never the settings JSON. Every store here lives in a temp folder; nothing under
/// %LOCALAPPDATA%\CoreVideoPro is touched.</summary>
public sealed class RemoteGatewaySettingsStorageTests : IDisposable
{
    private const string Secret = "Remote-SECRET-value/with+chars=42";
    private const string OtherSecret = "other-SECRET-value-77";

    private readonly string _folder = Path.Combine(Path.GetTempPath(), "cvp-remote-settings-" + Guid.NewGuid().ToString("N"));

    public void Dispose()
    {
        try { Directory.Delete(_folder, true); } catch { }
    }

    private FileProductionOutputPreferencesStore Store() =>
        new(_folder, protectSecret: DpapiSecretProtector.Protect, unprotectSecret: DpapiSecretProtector.Unprotect);

    private DpapiGatewaySecretStore Secrets() => new(Path.Combine(_folder, "remote"));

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
        var secrets = Secrets();
        secrets.Write("office-hours", Secret);
        Store().Save(new ProductionOutputPreferences { RemoteEnabled = true, RemoteGatewayUrl = "https://remote.corevideo.io", RemoteShowId = "office-hours" });

        var raw = File.ReadAllText(Path.Combine(_folder, FileProductionOutputPreferencesStore.DefaultFileName));
        Assert.DoesNotContain(Secret, raw, StringComparison.Ordinal);
        Assert.Contains("\"RemoteEnabled\": true", raw, StringComparison.Ordinal);
        Assert.Contains("\"RemoteShowId\": \"office-hours\"", raw, StringComparison.Ordinal);
        Assert.DoesNotContain("RemoteSecret", raw, StringComparison.Ordinal);
        Assert.DoesNotContain(DpapiSecretProtector.Prefix, raw, StringComparison.Ordinal);

        var loaded = Store().Load()!;
        Assert.True(loaded.RemoteEnabled);
        Assert.Equal("https://remote.corevideo.io", loaded.RemoteGatewayUrl);
        Assert.Equal("office-hours", loaded.RemoteShowId);

        var resolution = GatewaySettingsResolver.Resolve(
            new GatewaySettings(loaded.RemoteEnabled, loaded.RemoteGatewayUrl, loaded.RemoteShowId), secrets.Read, _ => null);
        Assert.Equal(GatewayConfigSource.Settings, resolution.Source);
        Assert.Equal("Bearer " + Secret, resolution.Options!.AuthorizationHeader);
        Assert.DoesNotContain(Secret, resolution.Options.DisplayUri, StringComparison.Ordinal);
        Assert.DoesNotContain(Secret, resolution.Options.ToString(), StringComparison.Ordinal);
    }

    [Fact]
    public void ThePreferencesTypeHasNoRemoteSecretField()
    {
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
    public void SecretStore_IsDpapiAtRest_OneEntryPerShow()
    {
        var store = Secrets();
        Assert.Null(store.Read("office-hours"));
        store.Write("office-hours", "  " + Secret + "  ");
        store.Write("late-night", OtherSecret);

        var raw = File.ReadAllText(store.FilePath);
        Assert.DoesNotContain(Secret, raw, StringComparison.Ordinal);
        Assert.DoesNotContain(OtherSecret, raw, StringComparison.Ordinal);
        Assert.Contains("\"office-hours\":\"" + DpapiSecretProtector.Prefix, raw, StringComparison.Ordinal);

        // A fresh instance (next app start) reads both back; replacing one never touches the other.
        var again = Secrets();
        Assert.Equal(Secret, again.Read("office-hours"));
        Assert.Equal(OtherSecret, again.Read("late-night"));
        Assert.Null(again.Read("other-show"));
        again.Write("office-hours", "rotated-" + Secret);
        Assert.Equal("rotated-" + Secret, again.Read("office-hours"));
        Assert.Equal(OtherSecret, again.Read("late-night"));

        again.Delete("office-hours");
        Assert.Null(again.Read("office-hours"));
        Assert.Equal(OtherSecret, again.Read("late-night"));
        again.Delete("never-saved");  // not an error
    }

    [Fact]
    public void SecretStore_IgnoresPlaintextOrCorruptEntries()
    {
        var store = Secrets();
        Directory.CreateDirectory(Path.GetDirectoryName(store.FilePath)!);
        File.WriteAllText(store.FilePath, "{\"office-hours\":\"plain-text-secret\"}");
        Assert.Null(store.Read("office-hours"));  // never trusts a plaintext value
        File.WriteAllText(store.FilePath, "{not json");
        Assert.Null(store.Read("office-hours"));
    }

    [Fact]
    public void SecretStore_RefusesEmptyOrOversizedInput_Loudly()
    {
        var store = Secrets();
        Assert.Throws<ArgumentException>(() => store.Write("", Secret));
        Assert.Throws<ArgumentException>(() => store.Write("office-hours", "   "));
        Assert.Throws<ArgumentException>(() => store.Write("office-hours", new string('x', 5000)));
    }

    [Fact]
    public void AppStore_LivesUnderTheAppDataRoot()
    {
        // An overridden root (probes, drills) moves the secrets file with it: never the owner's.
        var expected = Path.GetFullPath(Path.Combine(CoreVideoAppData.PathOf("remote"), DpapiGatewaySecretStore.FileName));
        Assert.Equal(expected, new DpapiGatewaySecretStore().FilePath);
    }

    [Fact]
    public async Task Controller_WithTheDpapiStore_SavesTheSecretThereAndNeverLogsIt()
    {
        var store = Secrets();
        var log = new ConcurrentQueue<string>();
        await using var controller = new RemoteGatewayController(store, log.Enqueue, _ => null);
        await controller.Restore(new GatewaySettings(true, "https://remote.corevideo.io", "office-hours"));
        Assert.False(controller.HasSecret);
        Assert.Equal("Off — Paste the show secret from the gateway's admin page", controller.StatusLine);

        await controller.ReplaceSecretAsync("office-hours", Secret);
        Assert.True(controller.HasSecret);
        Assert.Equal(Secret, store.Read("office-hours"));
        Assert.Equal(GatewayConfigSource.Settings, controller.Resolution.Source);
        Assert.False(controller.IsRunning);  // no control surface yet: never dials
        Assert.All(log, line => Assert.DoesNotContain(Secret, line, StringComparison.Ordinal));
        Assert.DoesNotContain(Secret, controller.StatusLine, StringComparison.Ordinal);
    }

    [Fact]
    public void ActionErrors_StayUntilTheSameActionSucceeds_AndArePlainLanguage()
    {
        // Verification #6: an unrelated success never clears the line; the line never carries the raw exception.
        var errors = new RemoteActionErrors();
        Assert.True(errors.Fail(RemoteAction.SaveSecret));
        var line = errors.Text;
        Assert.Equal("The show secret was not saved. Check the Show ID and paste the secret again.", line);

        Assert.False(errors.Succeed(RemoteAction.ApplySettings));  // background settings save
        Assert.False(errors.Succeed(RemoteAction.Connect));
        Assert.Equal(line, errors.Text);

        Assert.True(errors.Succeed(RemoteAction.SaveSecret));
        Assert.Equal("", errors.Text);

        errors.Fail(RemoteAction.Connect);
        Assert.Equal("Connect did not go through. Press Connect to try again.", errors.Text);
        Assert.All(Enum.GetValues<RemoteAction>(), a => Assert.DoesNotContain("Exception", RemoteActionErrors.PlainText(a)));
    }

    [Theory]
    [InlineData("https://remote.corevideo.io", "Open remote.corevideo.io")]
    [InlineData("https://gw.example.test", "Open gw.example.test")]
    [InlineData("http://127.0.0.1:8787", "Open 127.0.0.1:8787")]
    [InlineData("not a url", "Open the gateway site")]
    public void SiteLinkLabel_NamesTheHostItOpens(string site, string expected) =>
        Assert.Equal(expected, RemoteActionErrors.SiteLinkLabel(site));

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
