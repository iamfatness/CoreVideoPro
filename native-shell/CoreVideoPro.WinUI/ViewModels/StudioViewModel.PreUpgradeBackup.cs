using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>Programme final review I2: the first launch of 1.3.0 copies the graphics document and the production preferences (the files
/// the P1 legacy-overlay, P2 Tile names and P4 Name each tile migrations touch, and where Web page, Caption and Tile names rows land)
/// once, beside each original, before any migration can change them (the preferences file was already re-saved by its loader, additive fields only) (<see cref="PreUpgradeBackup"/>). Every copy is logged and the first
/// migration notice names them. A copy that fails keeps the migrations waiting (logged); the next launch tries again.</summary>
public sealed partial class StudioViewModel
{
    private PreUpgradeBackup.Result _preUpgradeBackup = new(false, [], "not run");
    private bool _preUpgradeNoteShown;

    private void BackUpBeforeTheFirst130Launch()
    {
        // A verification run (--verify-* probes, no interactive services) never writes beside the owner's files or sets the flag.
        if (!_startupBootstrap.StartInteractiveServices) { _preUpgradeBackup = new(true, [], null); return; }
        try
        {
            var graphics = GraphicsDocumentPath;
            var files = new List<string> { graphics };
            if (_outputPreferencesStore is FileProductionOutputPreferencesStore preferences) files.Add(preferences.FilePath);
            _preUpgradeBackup = PreUpgradeBackup.Run(Path.Combine(Path.GetDirectoryName(Path.GetFullPath(graphics))!, PreUpgradeBackup.FlagFileName), files, DateTime.Now);
        }
        catch (Exception ex) when (ex is not OutOfMemoryException)
        {
            _preUpgradeBackup = new(false, [], ex.Message);
        }
        if (_preUpgradeBackup.Failure is { } failure)
            LaunchLog.Write($"upgrade: the pre-1.3.0 backup could not be written ({failure}); 1.3 migrations wait and the next launch tries again.");
        foreach (var path in _preUpgradeBackup.Written) LaunchLog.Write("upgrade: pre-1.3.0 backup: " + path);
    }

    /// <summary>True when the pre-1.3.0 copies exist; otherwise logs that <paramref name="migration"/> waits for them.</summary>
    private bool PreUpgradeBackupReady(string migration)
    {
        if (_preUpgradeBackup.Ready) return true;
        LaunchLog.Write($"{migration}: waits for the pre-1.3.0 backup ({_preUpgradeBackup.Failure}); retrying on the next launch.");
        return false;
    }

    /// <summary>The first migration notice of this launch also names the pre-1.3.0 copies.</summary>
    private string WithPreUpgradeBackupNote(string notice)
    {
        if (_preUpgradeNoteShown) return notice;
        _preUpgradeNoteShown = true;
        var note = PreUpgradeBackup.Note(_preUpgradeBackup.Written);
        return note.Length == 0 ? notice : notice + " " + note;
    }
}
