using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>P1 Task 10 (#1166): the legacy overlay drawer and keyer were retired in 1.3. Once per profile
/// (preference <c>LegacyOverlaysMigrated</c>) each enabled legacy graphic becomes a playlist row of the matching
/// kind, every conversion is written to launch.log, and the converted legacy graphics leave the old collection so
/// nothing keys them again.</summary>
public sealed partial class StudioViewModel
{
    private bool _legacyOverlaysMigrated;
    internal bool LegacyOverlaysMigrated => _legacyOverlaysMigrated;

    /// <summary>Restore from saved preferences without writing them back.</summary>
    private void RestoreLegacyOverlaysMigrated(bool migrated) => _legacyOverlaysMigrated = migrated;

    internal async Task MigrateLegacyOverlaysAsync()
    {
        if (_legacyOverlaysMigrated) return;
        if (!PreUpgradeBackupReady("legacy-overlays")) return;
        try
        {
            await GraphicsLibrary.LoadAsync();
            var playlist = GraphicsLibrary.Document.Playlist;
            var (rows, log) = LegacyOverlayMigration.Migrate(Graphics.ToArray(), playlist);
            if (!ReferenceEquals(rows, playlist) && rows.Count != playlist.Count && !await GraphicsLibrary.SavePlaylistAsync(rows))
            {
                LaunchLog.Write($"legacy-overlays: the converted rows could not be saved ({GraphicsLibrary.Status}); retrying on the next launch.");
                return;
            }
            foreach (var line in log) LaunchLog.Write(line);
            var converted = rows.Select(r => r.Id).ToHashSet(StringComparer.Ordinal);
            foreach (var graphic in Graphics.Where(g => !g.Id.StartsWith("automation-", StringComparison.Ordinal) && converted.Contains(LegacyOverlayMigration.RowIdFor(g.Id))).ToArray())
                Graphics.Remove(graphic);
            _legacyOverlaysMigrated = true;
            LaunchLog.Write($"legacy-overlays: migration complete ({log.Count} line(s)).");
            SaveProductionOutputPreferences();
        }
        catch (Exception ex) when (ex is not OutOfMemoryException)
        {
            LaunchLog.Write($"legacy-overlays: migration failed ({ex.GetType().Name}: {ex.Message}); retrying on the next launch.");
        }
    }
}
