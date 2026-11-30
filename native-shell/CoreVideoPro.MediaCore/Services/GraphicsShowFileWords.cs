namespace CoreVideoPro.MediaCore.Services;

/// <summary>Every sentence the show graphics file (P5) shows an operator or a script. One place, so the UI, the control API and the
/// tests quote the same words. Integrity wording is honest: hashes detect damage, they never prove who made a file.</summary>
public static class GraphicsShowFileWords
{
    public const string NothingToImport = "Nothing to import";
    /// <summary>The import status of a feed whose address was left out of the package.</summary>
    public const string AddressNeeded = "address needed";

    public static string Exported(int items, string file) => $"Exported {items} items to {file}. Fonts and sign-ins are not included.";
    public static string NeedsPack(string packId, string packVersion) => $"Needs style pack {packId} {packVersion}, which this CoreVideo Pro doesn't have.";
    public static string NeedsBuiltIn(string templateId, int version) => $"Needs the built-in template {templateId} v{version}.";
    public static string Damaged(string entry) => $"The file is damaged or was changed after export: {entry}.";
    public static string NewerFormat(int format) => $"This file was made by a newer CoreVideo Pro (format {format}). Update this app to import it.";
    public const string TooLarge = "The file is larger than 64 MiB.";
    public const string Expands = "The file expands too far to be a show graphics file.";
    public const string Unreadable = "This file is damaged or can't be read.";
    public const string ChooseFile = "Choose a full path to a .cvpgraphics file.";
    public const string ChooseAssetFolder = "Choose a full path for the graphics image folder.";
    public static string AssetNeedsRepair(string name) => $"A graphics asset on this PC needs repair: {name}.";
    public static string CouldNotRead(string reason) => $"Couldn't read the file ({reason}).";
    public const string UnknownSettings = "This file uses graphics settings this version of CoreVideo Pro doesn't know. Update this app to import it.";
    public static string Imported(int changes, string backupFile) =>
        $"Imported {changes} items. Backup saved as {backupFile}. Nothing on Program changed; graphics on air keep their content until you press Update.";
    public static string BackupFailed(string reason) => $"Couldn't save a backup ({reason}). Nothing was imported.";
    public const string FileChanged = "The file changed since the preview. Preview it again.";
    public const string CoreNeeded = "Start the media core so CoreVideo Pro can check the file's style packs.";
    public static string FontsLeftOut(string families) => $"These fonts can't be included (no licence file): {families}. Export again without them to leave them out.";
    public static string NoHotkey(string row, string key, string other) => $"{row}: {key} is used by {other} here; no hotkey set.";
    public static string NeedsTemplate(string row, string design) => $"{row} needs the template {design}.";
    public static string TooMany(int count, string things, int max) => $"This import would give the show {count} {things}; a show holds {max}. Skip {count - max}.";
    /// <summary>The one full-cache sentence, used by the planner, the service and the UI. <paramref name="total"/> = files already stored plus the new ones.</summary>
    public static string CacheFull(int total) => $"The image store holds 256 files; this import needs {total}.";
    public static string WouldImport(int changes) => $"{changes} items would be imported.";
    public const string ShowChanged = "The show changed while you were reviewing this import. Preview again.";
    public const string AlreadyRunning = "A show graphics export or import is already running.";
    public const string LibraryReadOnly = "This graphics library is read-only. Original retained. Nothing was imported.";
    public static string CouldNotWrite(string reason) => $"Couldn't write the file ({reason}).";
    public static string Different(string id, int version) => $"A different template {id} v{version} is installed here.";
    public static string ReplacedAlready(string name) => $"{name}: another incoming item already replaces the same one here, so this one was added as a copy.";
    public static string LayoutLostRow(string layout, string row) => $"{layout}: {row} is not imported, so the layout no longer shows it.";
    public static string TieDropped(string row) => $"{row} lost its last scene tie and now shows in all scenes (manual).";
    public static string LayoutSceneDropped(string layout) => $"{layout} no longer changes scene.";
    /// <summary>Import note for a feed that had a sign-in on the source PC.</summary>
    public static string AuthorizeFeed(string feed) => $"Authorize {feed} on this PC.";
    /// <summary>Export note for the same feed.</summary>
    public static string AuthorizeFeedOnOtherPc(string feed) => $"Authorize {feed} on the other PC.";
    public static string WebPageSource(string row, string sourceId) => $"{row} keys browser source {sourceId}; pick one in Manage if this PC doesn't have it.";
    public static string FeedAddressIncluded(string feed, string host) => $"{feed}: the address {host} is included; its sign-in is not.";
    public static string FeedAddressLeftOut(string feed) => $"{feed}: the address is left out of the file; enter it on the other PC.";
    public static string RowMissing(string id) => $"That playlist row does not exist: {id}.";
    public static string TemplateGone(string row, string id, int version) => $"{row} uses a template this PC no longer has ({id} v{version}). Re-pin the row first.";
}
