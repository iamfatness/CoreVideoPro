using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>Panelist tally preferences (#1426): off by default, the show name defaults from a questions.iamfatness.us Mukana
/// source, and the tally key is stored with DPAPI like the stream keys.</summary>
public sealed class TallyPreferencesTests
{
    [Theory]
    [InlineData("https://questions.iamfatness.us/officehours/", "officehours")]
    [InlineData("https://questions.iamfatness.us/officehours/full.html", "officehours")]
    [InlineData("https://QUESTIONS.iamfatness.us/Office_Hours-2/", "Office_Hours-2")]
    [InlineData("https://questions.iamfatness.us/", "")]
    [InlineData("https://questions.iamfatness.us/bad%20name/", "")]
    [InlineData("https://other.example.com/officehours/", "")]
    [InlineData("https://hoka.pxclabs.com/phpsdk/php-panel-rest.php?event=officehours&req=question", "")]
    [InlineData(null, "")]
    [InlineData("not a url", "")]
    public void ShowNameDefaultsFromQuestionsIamfatnessPath(string? mukana, string expected) =>
        Assert.Equal(expected, PanelistTallySettings.DefaultShowName(mukana is null ? null : Uri.TryCreate(mukana, UriKind.Absolute, out var u) ? u : null));

    [Theory]
    [InlineData("in_meeting", true)]
    [InlineData("idle", false)]
    [InlineData("joining", false)]
    [InlineData("", null)]
    [InlineData(null, null)]
    public void EmptyOrMissingMeetingStateIsUnknownNotOutOfMeeting(string? meetingState, bool? expected) =>
        Assert.Equal(expected, PanelistTallySettings.InMeetingFrom(meetingState));

    // The Settings box shows the effective name (the Mukana default when nothing is stored). Writing back what it shows must never
    // store the default: only an explicit edit changes the stored name (null = no change).
    [Theory]
    [InlineData("", "officehours", "officehours", null)]      // unedited box showing the default: no save
    [InlineData("", "officehours", " officehours ", null)]    // same, with stray spaces
    [InlineData("", "officehours", "", null)]                  // still empty: no change
    [InlineData("", "officehours", "latenight", "latenight")]  // an explicit edit saves
    [InlineData("latenight", "officehours", "latenight", null)] // unchanged stored name
    [InlineData("latenight", "officehours", "", "")]           // clearing goes back to following Mukana
    [InlineData("latenight", "officehours", "officehours", "officehours")] // explicit edit to the default text while one is stored
    [InlineData("", "", "officehours", "officehours")]         // no Mukana default: typing saves
    public void ShowNameBoxOnlySavesAnExplicitEdit(string stored, string defaultName, string? incoming, string? expected) =>
        Assert.Equal(expected, PanelistTallySettings.ShowNameEdit(stored, defaultName, incoming));

    [Fact]
    public void DefaultsAreOffWithNoShowAndNoKey()
    {
        var p = new ProductionOutputPreferences();
        Assert.False(p.TallyEnabled);
        Assert.Equal("", p.TallyShowName);
        Assert.Null(p.TallyKey);
        Assert.Equal(20, ProductionOutputPreferences.CurrentVersion);
    }

    [Fact]
    public void TallyKeyRoundTripsEncryptedAndNeverPlaintextOnDisk()
    {
        var folder = Path.Combine(Path.GetTempPath(), "cvp-tally-prefs-" + Guid.NewGuid().ToString("N"));
        try
        {
            var store = new FileProductionOutputPreferencesStore(folder,
                protectSecret: DpapiSecretProtector.Protect, unprotectSecret: DpapiSecretProtector.Unprotect);
            store.Save(new ProductionOutputPreferences { TallyEnabled = true, TallyShowName = "officehours", TallyKey = "tally-SECRET-key-123" });

            var raw = File.ReadAllText(Path.Combine(folder, FileProductionOutputPreferencesStore.DefaultFileName));
            Assert.DoesNotContain("tally-SECRET-key-123", raw, StringComparison.Ordinal);
            Assert.Contains("\"TallyKey\": \"" + DpapiSecretProtector.Prefix, raw, StringComparison.Ordinal);
            Assert.Contains("\"TallyShowName\": \"officehours\"", raw, StringComparison.Ordinal);

            var loaded = store.Load()!;
            Assert.True(loaded.TallyEnabled);
            Assert.Equal("officehours", loaded.TallyShowName);
            Assert.Equal("tally-SECRET-key-123", loaded.TallyKey);
        }
        finally
        {
            try { Directory.Delete(folder, true); } catch { }
        }
    }

    [Fact]
    public void PlaintextTallyKeyIsReSavedEncrypted()
    {
        var folder = Path.Combine(Path.GetTempPath(), "cvp-tally-prefs-" + Guid.NewGuid().ToString("N"));
        try
        {
            Directory.CreateDirectory(folder);
            var path = Path.Combine(folder, FileProductionOutputPreferencesStore.DefaultFileName);
            File.WriteAllText(path, """{ "Version": 20, "TallyEnabled": true, "TallyShowName": "officehours", "TallyKey": "plain-tally-key" }""");
            var store = new FileProductionOutputPreferencesStore(folder,
                protectSecret: DpapiSecretProtector.Protect, unprotectSecret: DpapiSecretProtector.Unprotect);

            Assert.Equal("plain-tally-key", store.Load()!.TallyKey);
            Assert.DoesNotContain("plain-tally-key", File.ReadAllText(path), StringComparison.Ordinal);
        }
        finally
        {
            try { Directory.Delete(folder, true); } catch { }
        }
    }
}
