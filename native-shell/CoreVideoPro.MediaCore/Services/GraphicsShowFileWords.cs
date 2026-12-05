namespace CoreVideoPro.MediaCore.Services;

/// <summary>Every sentence the show graphics file (P5) shows an operator or a script. One place, so the UI, the control API and the
/// tests quote the same words. Integrity wording is honest: hashes detect damage, they never prove who made a file.</summary>
public static class GraphicsShowFileWords
{
    public const string NothingToImport = "Nothing to import";
    /// <summary>W3: an imported Tile names row whose compact design pin could not be vouched for (not imported, missing, or not linked to the
    /// row's full design) drops the pin and falls back to the pack's compact look, so it never blocks a later playlist save.</summary>
    public const string TileCompactNotImported = "Tile names: the compact plate design was skipped, so the row uses its look's own compact plate.";
    /// <summary>W3: the compact plate design is not in the file at all.</summary>
    public const string TileCompactMissing = "Tile names: the compact plate design is not in this file, so the row uses its look's own compact plate.";
    /// <summary>W3: a plate design arrived without its partner, so it is imported as a plain design (no Tile names link).</summary>
    public static string TileLinkNotImported(string design) =>
        $"Tile names: the design \"{design}\" came without its partner plate (skipped or not in the file), so it is imported as a plain design, not a Tile names plate.";
    /// <summary>The import status of a feed whose address was left out of the package.</summary>
    public const string AddressNeeded = "address needed";

    /// <summary>"1 item", "2 items".</summary>
    public static string Items(int count) => count == 1 ? "1 item" : $"{count} items";
    public static string Exported(int items, string file) => $"Exported {Items(items)} to {file}. Fonts and sign-ins are not included.";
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
        $"Imported {Items(changes)}. Backup saved as {backupFile}. Nothing on Program changed; graphics on air keep their content until you press Update.";
    public static string BackupFailed(string reason) => $"Couldn't save a backup ({reason}). Nothing was imported.";
    public const string FileChanged = "The file changed since the preview. Preview it again.";
    public const string CoreNeeded = "Start the media core so CoreVideo Pro can check the file's style packs.";
    public static string FontsLeftOut(string families) => $"These fonts can't be included (no licence file): {families}. Export again without them to leave them out.";
    public static string NoHotkey(string row, string key, string other) => $"{row}: {key} is used by {other} here; no hotkey set.";
    public static string NeedsTemplate(string row, string design) => $"{row} needs the template {design}.";
    public static string TooMany(int count, string things, int max) => $"This import would give the show {count} {things}; a show holds {max}. Skip {count - max}.";
    /// <summary>The one full-cache sentence, used by the planner, the service and the UI. <paramref name="total"/> = files already stored plus the new ones.</summary>
    public static string CacheFull(int total) => $"The image store holds 256 files; this import needs {total}.";
    public static string WouldImport(int changes) => changes == 1 ? "1 item would be imported." : $"{changes} items would be imported.";
    /// <summary>The image store's byte limit tripped (the file count did not). Sizes in whole MiB, rounded up.</summary>
    public static string CacheBytesFull(long limitBytes, long totalBytes) =>
        $"The image store holds {Mib(limitBytes)} MiB of images; this import needs {Mib(totalBytes)} MiB.";
    private static long Mib(long bytes) => (bytes + 1024 * 1024 - 1) / (1024 * 1024);
    /// <summary>Staging an image into the graphics image folder failed: a write, not a read of the file.</summary>
    public static string CouldNotWriteImages(string reason) => $"Couldn't write the images to the graphics image folder ({reason}). Nothing was imported.";
    /// <summary>A step after the one save failed; the import itself is saved and stays.</summary>
    /// <summary>The review screen's apply stopped with an unexpected error; the screen previews again to show the show as it is.</summary>
    public static string ImportStopped(string reason) => $"The import stopped ({reason}).";
    public static string AfterSave(string reason) => $"The import is saved, but a follow-up step failed: {reason}";
    /// <summary>Export with no live catalog: built-in templates and style pack templates cannot be told apart from the show's own.</summary>
    /// <summary>F.0 fix I1: the shell is still fetching the core's template rows (cold start, core restart, a new install or pack).</summary>
    public const string CatalogLoading = "Graphics are still loading. Try again in a moment.";
    public const string CoreNeededForExport = "Start the media core so CoreVideo Pro can check which templates ship with it and which style packs the show uses. Nothing was exported.";
    /// <summary>An incoming row whose graphic a row here already drives (one Caption, one Tile names, one Web page per browser source, one row per feed).</summary>
    public static string OneRowDrivesGraphic(string row, string what, string holder) =>
        $"{row}: this show already has {what} ({holder}). Only one row can drive this graphic, so this one can replace that row or be skipped.";
    /// <summary>The same, when the other row comes from this import.</summary>
    public static string OneRowInImport(string what) => $"This import already brings {what}. Only one row can drive this graphic.";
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
