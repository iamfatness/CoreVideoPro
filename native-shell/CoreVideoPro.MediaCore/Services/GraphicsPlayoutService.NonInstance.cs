using System.Text.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>How a Web page row reaches Program (P1 Task 11). A browser overlay is the downstream key: a scene route layer
/// the shell's production sync sends to the core, NOT a graphics instance. The implementation (StudioViewModel) owns the
/// applied state the sync context reads (<c>_onAirBrowserOverlayIds</c>); the strip reads <see cref="IsOnAir"/> from the same
/// place. One key at a time: putting a page on air takes the previous one off. An unknown browser source throws
/// <see cref="InvalidOperationException"/>, which playout reports as the row's refusal.</summary>
public interface IBrowserOverlayAir
{
    void SetOnAir(string browserSourceId, bool onAir);
    bool IsOnAir(string browserSourceId);
    /// <summary>The row's Cue / Remove cue: stage the page as the downstream key on Preview (one at a time), or clear it.</summary>
    void SetPreview(string browserSourceId, bool inPreview);
    bool IsPreview(string browserSourceId);
}

/// <summary>How a Caption row reaches Program: the existing <c>push-caption-cue</c> path. <see cref="Clear"/> must only
/// clear what <see cref="Push"/> put there (a caption Magic Scene automation or a core live-production patch wrote since is
/// not the row's to clear).</summary>
public interface ICaptionAir
{
    void Push(string text, string? speaker);
    void Clear();
}

/// <summary>Web page and Caption rows (P1 Task 11): rows that are shown and hidden without a native graphics instance.
/// They share the playlist, hotkeys, row toggle and the rail's ON AIR section with every other row. Strip chips carry
/// owner "web" / "caption" and the row's instance id (<c>playlist-&lt;rowId&gt;</c>), so Hide, the row toggle, Clear all and
/// the pending/refusal plumbing need no special case. Neither has a Preview stage.</summary>
public sealed partial class GraphicsPlayoutService
{
    public const string WebOwner = "web", CaptionOwner = "caption";
    /// <summary>Why a Caption row refuses Cue / To Preview (a Web page row stages the downstream key on Preview).</summary>
    public const string NoPreviewStage = "Caption rows have no Preview stage. Show puts them on air.";
    /// <summary>Why a Shot Layout refuses a Web page or Caption row.</summary>
    public const string NoLayoutStage = "Shot Layouts carry graphics only. Show a Web page or Caption row from its own button.";

    private readonly Dictionary<string, (string Text, string Speaker)> _captionAired = new(StringComparer.Ordinal);

    /// <summary>The Web page row's key path. Null in hosts that have none (the row then refuses Show).</summary>
    public IBrowserOverlayAir? BrowserAir { get; set; }
    /// <summary>The Caption row's push path. Null in hosts that have none (the row then refuses Show).</summary>
    public ICaptionAir? CaptionAir { get; set; }

    public static (string Text, string Speaker) CaptionOf(GraphicsPlaylistRow row) =>
        (FieldString(row, GraphicsPlaylistRow.CaptionTextField), FieldString(row, GraphicsPlaylistRow.CaptionSpeakerField));
    private static string FieldString(GraphicsPlaylistRow row, string key) =>
        row.Fields.TryGetValue(key, out var value) && value.ValueKind == JsonValueKind.String ? value.GetString() ?? "" : "";

    /// <summary>True while the row is on air: the browser key for a Web page row, the caption this row pushed for a Caption row.</summary>
    public bool NonInstanceOnAir(GraphicsPlaylistRow row) => row.Kind switch {
        GraphicsPlaylistRow.WebPage => row.BrowserSourceId is { Length: > 0 } id && BrowserAir?.IsOnAir(id) == true,
        GraphicsPlaylistRow.Caption => CaptionAiredOf(row.Id) is not null,
        _ => false
    };
    private (string Text, string Speaker)? CaptionAiredOf(string rowId) { lock (_captionAired) return _captionAired.TryGetValue(rowId, out var aired) ? aired : null; }

    /// <summary>The host's applied state changed behind playout's back (a browser source was removed, the key was taken
    /// off elsewhere): rebuild the strip from it.</summary>
    public void RefreshNonInstance() => Observe(_observe());

    /// <summary>True while the Web page row's page is staged on Preview.</summary>
    public bool NonInstanceInPreview(GraphicsPlaylistRow row) =>
        row.Kind == GraphicsPlaylistRow.WebPage && row.BrowserSourceId is { Length: > 0 } id && BrowserAir?.IsPreview(id) == true;
    private IEnumerable<GraphicsPlaylistRow> NonInstancePreviewRows(IReadOnlyList<GraphicsPlaylistRow> rows) => rows.Where(NonInstanceInPreview);

    private Task<NativeGraphicsOperationResult> CueNonInstanceAsync(GraphicsPlaylistRow row, bool cue) => Run(() => Task.FromResult(CueNonInstance(row, cue)), InstanceIdFor(row.Id, ""));

    private NativeGraphicsOperationResult CueNonInstance(GraphicsPlaylistRow row, bool cue)
    {
        var id = InstanceIdFor(row.Id, "");
        if (row.Kind != GraphicsPlaylistRow.WebPage) return Refuse($"{row.Name}: {NoPreviewStage}");
        if (BrowserAir is not { } air) return Refuse($"{row.Name}: the browser overlay path is not available in this host.");
        if (!cue && !air.IsPreview(row.BrowserSourceId!)) return Refuse("That graphic is not on Preview.");
        air.SetPreview(row.BrowserSourceId!, cue);
        return air.IsPreview(row.BrowserSourceId!) == cue ? new() { Accepted = true, InstanceId = id, Reason = cue ? $"{row.Name} is on Preview." : $"{row.Name} removed from Preview." }
            : Refuse($"{row.Name}: Preview did not change.");
    }

    private IEnumerable<GraphicsPlaylistRow> NonInstanceOnAirRows(IReadOnlyList<GraphicsPlaylistRow> rows) => rows.Where(r => r.IsNonInstance && NonInstanceOnAir(r));

    private GraphicsStripItem NonInstanceItem(GraphicsPlaylistRow row)
    {
        var id = InstanceIdFor(row.Id, "");
        return new(id, row.Name, row.Kind == GraphicsPlaylistRow.WebPage ? WebOwner : CaptionOwner, row.Id, "", 0, "visible", false, false,
            OnAirSinceUtc: _clock.OnAirSinceUtc(id));
    }

    // ---- Show / Hide -------------------------------------------------------------------------
    private Task<NativeGraphicsOperationResult> ShowNonInstanceAsync(GraphicsPlaylistRow row) => Run(() => Task.FromResult(ShowNonInstance(row)), InstanceIdFor(row.Id, ""));

    private NativeGraphicsOperationResult ShowNonInstance(GraphicsPlaylistRow row)
    {
        var id = InstanceIdFor(row.Id, "");
        if (row.Kind == GraphicsPlaylistRow.WebPage)
        {
            if (BrowserAir is not { } air) return Refuse($"{row.Name}: the browser overlay path is not available in this host.");
            air.SetOnAir(row.BrowserSourceId!, true);
            air.SetPreview(row.BrowserSourceId!, false); // shown from Preview: the cue is consumed, as for every other row
            return air.IsOnAir(row.BrowserSourceId!) ? new() { Accepted = true, InstanceId = id, Reason = $"{row.Name} is on air." }
                : Refuse($"{row.Name}: the page could not be put on air.");
        }
        if (CaptionAir is not { } captions) return Refuse($"{row.Name}: the caption path is not available in this host.");
        var (text, speaker) = CaptionOf(row);
        if (text.Trim().Length == 0) return Refuse($"{row.Name} has no text yet. Type the caption first.");
        captions.Push(text, speaker.Length == 0 ? null : speaker);
        lock (_captionAired) _captionAired[row.Id] = (text, speaker);
        return new() { Accepted = true, InstanceId = id, Reason = $"{row.Name} is on air." };
    }

    private NativeGraphicsOperationResult HideNonInstance(GraphicsPlaylistRow row)
    {
        var id = InstanceIdFor(row.Id, "");
        if (!NonInstanceOnAir(row)) return Refuse("That graphic is not on Program.");
        if (row.Kind == GraphicsPlaylistRow.WebPage) BrowserAir!.SetOnAir(row.BrowserSourceId!, false);
        else
        {
            // Only a caption this row put on air is cleared; _captionAired is that ownership record.
            CaptionAir?.Clear();
            lock (_captionAired) _captionAired.Remove(row.Id);
        }
        return new() { Accepted = true, InstanceId = id, Reason = $"{row.Name} hidden." };
    }

    // ---- Update on air (Caption) -------------------------------------------------------------
    /// <summary>A Caption row is dirty on air when its text or speaker was edited since it was pushed. The caption path has no
    /// Cue/Program split, so the edit is held in the row until Update (the same rule as every other row).</summary>
    public bool CaptionDirtyOnAir(string rowId) => Row(rowId) is { Kind: GraphicsPlaylistRow.Caption } row && CaptionAiredOf(rowId) is { } aired && CaptionOf(row) != aired;

    private IReadOnlyList<string> CaptionDirtyFields(string rowId)
    {
        if (Row(rowId) is not { Kind: GraphicsPlaylistRow.Caption } row || CaptionAiredOf(rowId) is not { } aired) return [];
        var now = CaptionOf(row); var fields = new List<string>();
        if (now.Text != aired.Text) fields.Add(GraphicsPlaylistRow.CaptionTextField);
        if (now.Speaker != aired.Speaker) fields.Add(GraphicsPlaylistRow.CaptionSpeakerField);
        return fields;
    }

    private NativeGraphicsOperationResult UpdateCaption(GraphicsPlaylistRow row)
    {
        if (row.Kind != GraphicsPlaylistRow.Caption) return Refuse($"{row.Name} is a web page: it has no text to update.");
        if (!NonInstanceOnAir(row)) return Refuse($"{row.Name} is not on air. Show it instead.");
        var (text, speaker) = CaptionOf(row);
        if (text.Trim().Length == 0) return Refuse($"{row.Name} kept its text on air: the new text is empty. Hide it instead.");
        if (CaptionAir is not { } captions) return Refuse($"{row.Name}: the caption path is not available in this host.");
        if (CaptionAiredOf(row.Id) == (text, speaker)) return new() { Accepted = true, Reason = $"{row.Name} on air already shows its edits." };
        captions.Push(text, speaker.Length == 0 ? null : speaker);
        lock (_captionAired) _captionAired[row.Id] = (text, speaker);
        return new() { Accepted = true, InstanceId = InstanceIdFor(row.Id, ""), Reason = $"{row.Name} updated on air." };
    }

    /// <summary><c>graphics.caption.set(text, speaker?)</c>: stores the text (and speaker when given) on the Caption row, creating
    /// the row "caption" when the playlist has none, and when that row is on air puts the new text on air at once (the explicit
    /// control call is the operator's Update; an edit typed into the row waits for the Update button instead). Empty text on an
    /// on-air row takes the caption off.</summary>
    public async Task<NativeGraphicsOperationResult> SetCaptionAsync(string text, string? speaker, CancellationToken cancellation = default)
    {
        await _library.LoadAsync();
        var rows = Playlist.ToList();
        var index = rows.FindIndex(r => r.Kind == GraphicsPlaylistRow.Caption);
        var row = index >= 0 ? rows[index] : new GraphicsPlaylistRow { Id = UniqueRowId("caption", rows), Kind = GraphicsPlaylistRow.Caption, Name = "Caption" };
        var fields = row.Fields.ToDictionary(p => p.Key, p => p.Value, StringComparer.Ordinal);
        fields[GraphicsPlaylistRow.CaptionTextField] = JsonSerializer.SerializeToElement(text ?? "");
        if (speaker is not null) fields[GraphicsPlaylistRow.CaptionSpeakerField] = JsonSerializer.SerializeToElement(speaker);
        row = row with { Fields = fields };
        if (index >= 0) rows[index] = row; else rows.Add(row);
        if (!row.IsValid) return Refuse("That caption is not valid (text is limited to 4096 characters).");
        if (!await _library.SavePlaylistAsync(rows, cancellation: cancellation)) return Refuse(_library.Status);
        return await Run(() => Task.FromResult(!NonInstanceOnAir(row) ? new NativeGraphicsOperationResult { Accepted = true, InstanceId = InstanceIdFor(row.Id, ""), Reason = $"{row.Name} text set." }
            : (text ?? "").Trim().Length == 0 ? HideNonInstance(row) : UpdateCaption(row)), InstanceIdFor(row.Id, ""));
    }

    private static string UniqueRowId(string stem, IReadOnlyList<GraphicsPlaylistRow> rows)
    {
        if (rows.All(r => r.Id != stem)) return stem;
        for (var n = 2; ; n++) if (rows.All(r => r.Id != stem + "-" + n)) return stem + "-" + n;
    }

    /// <summary>The Web page row for a browser source, or null.</summary>
    public GraphicsPlaylistRow? WebRowFor(string browserSourceId) =>
        Playlist.FirstOrDefault(r => r.Kind == GraphicsPlaylistRow.WebPage && r.BrowserSourceId == browserSourceId);

    /// <summary>The Web page row for a browser source, added (named <paramref name="name"/>) when the playlist has none.
    /// Null when the row could not be saved (the library's Status says why).</summary>
    public async Task<GraphicsPlaylistRow?> EnsureWebRowAsync(string browserSourceId, string name, CancellationToken cancellation = default)
    {
        await _library.LoadAsync();
        if (WebRowFor(browserSourceId) is { } existing) return existing;
        var rows = Playlist.ToList();
        var trimmed = name.Trim();
        var label = trimmed.Length == 0 ? "Web page" : trimmed[..Math.Min(trimmed.Length, 128)];
        var row = new GraphicsPlaylistRow { Id = UniqueRowId("web-" + Slug(browserSourceId), rows), Kind = GraphicsPlaylistRow.WebPage, Name = label, BrowserSourceId = browserSourceId };
        rows.Add(row);
        return row.IsValid && await _library.SavePlaylistAsync(rows, cancellation: cancellation) ? row : null;
    }

    private static string Slug(string value)
    {
        var chars = value.ToLowerInvariant().Select(c => c is >= 'a' and <= 'z' or >= '0' and <= '9' ? c : '-').ToArray();
        var slug = new string(chars).Trim('-'); if (slug.Length > 30) slug = slug[..30].Trim('-');
        return slug.Length == 0 ? "page" : slug;
    }
}
