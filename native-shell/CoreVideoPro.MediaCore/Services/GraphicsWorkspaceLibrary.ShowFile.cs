namespace CoreVideoPro.MediaCore.Services;

/// <summary>Show graphics file (P5): the library's part. The service owns the order of the steps; these are the three things it needs from the library.</summary>
public sealed partial class GraphicsWorkspaceLibrary
{
    /// <summary>The folder that holds the graphics document (<c>exports</c> and <c>backups</c> live beside it).</summary>
    public string GraphicsFolder => Path.GetDirectoryName(_store.DocumentPath)!;

    /// <summary>The one save of an import: the complete planned document, through the same <c>Save</c> every edit uses.</summary>
    internal async Task<bool> SaveImportedAsync(GraphicsShowDocument document, string success)
    {
        await LoadAsync();
        return await Save(document, success);
    }

    /// <summary>The same save, refused when the show is no longer the document the import was planned from (an edit saved during the backup or
    /// staging awaits would otherwise be overwritten). The check and the start of <c>Save</c> run in one synchronous sequence (the library is loaded).</summary>
    internal async Task<bool> SaveImportedAsync(GraphicsShowDocument expected, GraphicsShowDocument document, string success)
    {
        await LoadAsync();
        if (!ReferenceEquals(Document, expected)) { Status = GraphicsShowFileWords.ShowChanged; Changed?.Invoke(this, EventArgs.Empty); return false; }
        return await Save(document, success);
    }

    /// <summary>Copies the saved document beside itself as <c>&lt;name&gt;.import-&lt;yyyyMMddHHmmss&gt;.bak</c>. Throws when it cannot.</summary>
    public async Task<string> BackupDocumentAsync(DateTime localNow)
    {
        await LoadAsync();
        return await _store.BackupCopyAsync("import", localNow);
    }
}
