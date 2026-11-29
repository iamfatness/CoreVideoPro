using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>P1 Task 10 (#1166): the legacy overlay drawer is gone, so each enabled legacy graphic becomes a
/// playlist row of the matching kind, once, with one launch.log line per conversion.</summary>
public sealed class LegacyOverlayMigrationTests
{
    private static GraphicOverlay Legacy(string id, string kind, string name, bool enabled = true) =>
        new() { Id = id, Kind = kind, Name = name, Position = "top-right", Accent = "#44C1A1", Enabled = enabled };

    private static readonly GraphicsPlaylistRow Existing = new() { Id = "guest", Kind = GraphicsPlaylistRow.Guest, Name = "Guest name", Hotkey = "F1", FollowSources = true };

    [Fact]
    public void MigrationConvertsEnabledLegacyGraphicsOnceAndLogsEach()
    {
        var legacy = new[] {
            Legacy("graphic-1732800000001", "lower-third", "Lower third"),
            Legacy("graphic-1732800000002", "bug", "Corner bug"),
            Legacy("graphic-1732800000003", "image", "Image overlay"),
            Legacy("graphic-1732800000004", "bug", "Disabled bug", enabled: false),
            Legacy("graphic-1732800000005", "caption", "Caption strip"),
            Legacy("automation-lower-third", "lower-third", "Lower third"),
        };

        var (rows, log) = LegacyOverlayMigration.Migrate(legacy, [Existing]);

        Assert.Equal(4, rows.Count);
        Assert.Same(Existing, rows[0]);
        var title = rows[1]; var bug = rows[2]; var logo = rows[3];
        Assert.Equal((GraphicsPlaylistRow.Title, "Lower third", "compact-solid", 1), (title.Kind, title.Name, title.TemplateId, title.TemplateVersion));
        Assert.Equal("Lower third", title.Fields["name"].GetString());
        Assert.Equal((GraphicsPlaylistRow.LiveBug, "Corner bug", "clock-panel", 1), (bug.Kind, bug.Name, bug.TemplateId, bug.TemplateVersion));
        Assert.Equal("Corner bug", bug.Fields["label"].GetString());
        Assert.True(bug.ShowClock);
        Assert.Equal((GraphicsPlaylistRow.Logo, "Image overlay", "corner-logo", 1), (logo.Kind, logo.Name, logo.TemplateId, logo.TemplateVersion));
        Assert.All(rows, row => Assert.True(row.IsValid, row.Id));
        Assert.All(rows.Skip(1), row => Assert.Equal("", row.Hotkey)); // never steals an operator's F-key
        Assert.Equal(rows.Count, rows.Select(r => r.Id).Distinct(StringComparer.Ordinal).Count());

        Assert.Equal(3, log.Count);
        Assert.Contains(log, line => line.Contains("'Lower third'") && line.Contains(title.Id) && line.Contains("title"));
        Assert.Contains(log, line => line.Contains("'Corner bug'") && line.Contains(bug.Id) && line.Contains("liveBug"));
        Assert.Contains(log, line => line.Contains("'Image overlay'") && line.Contains(logo.Id) && line.Contains("logo"));
        Assert.All(log, line => Assert.StartsWith("legacy-overlays: ", line));
    }

    [Fact]
    public void MigrationIsIdempotent()
    {
        var legacy = new[] { Legacy("graphic-1", "lower-third", "Opening name"), Legacy("graphic-2", "image", "Sponsor") };
        var (first, firstLog) = LegacyOverlayMigration.Migrate(legacy, [Existing]);
        Assert.Equal(2, firstLog.Count);

        var (second, secondLog) = LegacyOverlayMigration.Migrate(legacy, first);

        Assert.Equal(first, second);
        Assert.Empty(secondLog);
        // Nothing to migrate leaves the rows untouched.
        var (none, noneLog) = LegacyOverlayMigration.Migrate([], [Existing]);
        Assert.Equal(new[] { Existing }, none);
        Assert.Empty(noneLog);
    }

    [Fact]
    public void MigrationStopsAtThePlaylistLimitAndSaysSo()
    {
        var full = Enumerable.Range(0, 64).Select(n => new GraphicsPlaylistRow { Id = $"row-{n}", Kind = GraphicsPlaylistRow.Title, Name = $"Row {n}" }).ToArray();
        var (rows, log) = LegacyOverlayMigration.Migrate([Legacy("graphic-9", "bug", "Bug")], full);
        Assert.Equal(64, rows.Count);
        Assert.Contains(log, line => line.Contains("'Bug'") && line.Contains("not converted"));
    }
}
