using System.Text.Json;
using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.Services;

/// <summary>The control API's side of show graphics export and import (P5): <c>graphics.show.export</c> and <c>graphics.show.import</c>.
/// It validates what a remote client sends (paths, names, choices), then calls the one <see cref="GraphicsShowFileService"/> the Manage dialogs use.
/// Neither action changes Program. Credentials never appear in a reply: the plan DTO is built field by field and never carries the result document.
/// <para>The dry run's show fingerprint is remembered here, keyed by the package SHA-256, and the apply step hands it to the service, so a show edited
/// between the preview and the apply is refused ("Preview again") instead of silently re-planned.</para></summary>
internal sealed class GraphicsShowControl
{
    internal const string PathMessage = "path must be an absolute path ending in .cvpgraphics.";
    internal const string MissingFile = "That file does not exist.";
    internal const string NeedsSha = "apply needs the packageSha256 from the preview.";
    internal const string PreviewFirst = "Preview this file first, then apply with the packageSha256 it returns.";
    internal const string NameMessage = "showName must be 1 to 80 characters.";
    internal const string DefaultShowName = "Show graphics";
    private const int MaxRemembered = 16;

    private readonly GraphicsShowFileService _service;
    private readonly Dictionary<string, string> _revisions = new(StringComparer.OrdinalIgnoreCase);
    private readonly Queue<string> _order = new();

    public GraphicsShowControl(GraphicsShowFileService service) => _service = service;

    // ------------------------------------------------------------ validation (pure)

    /// <summary>Null when the path may be used. The control API takes paths from remote clients, so only a fully qualified local drive path
    /// ending in <c>.cvpgraphics</c> passes: no relative paths, no UNC (network) paths and no <c>\\?\</c> or <c>\\.\</c> device paths.
    /// <paramref name="mustExist"/> also requires an existing file.</summary>
    internal static string? PathRefusal(string? path, bool mustExist)
    {
        if (string.IsNullOrWhiteSpace(path) || path.Contains('\0') || path.StartsWith(@"\\", StringComparison.Ordinal) || path.StartsWith("//", StringComparison.Ordinal) ||
            !Path.IsPathFullyQualified(path) || !path.EndsWith(GraphicsShowPackageFormat.Extension, StringComparison.OrdinalIgnoreCase))
            return PathMessage;
        if (mustExist)
        {
            try { if (!File.Exists(Path.GetFullPath(path))) return MissingFile; }
            catch (Exception ex) when (ex is ArgumentException or NotSupportedException or PathTooLongException or IOException) { return PathMessage; }
        }
        return null;
    }

    /// <summary>Parses <c>choicesJson</c>: <c>{"items":{key:choice},"palette","slotSettings","scenes":{packageSceneId:targetSceneId|"drop"}}</c>.
    /// Blank is "no choices" (every default). An unknown top-level key, a wrong type or malformed JSON is an error (the message, without the
    /// "choicesJson is not valid" frame); the planner judges the values themselves.</summary>
    internal static GraphicsShowImportChoices? ParseChoices(string? json, out string? error)
    {
        error = null;
        if (string.IsNullOrWhiteSpace(json)) return new GraphicsShowImportChoices();
        try
        {
            using var document = JsonDocument.Parse(json, new JsonDocumentOptions { MaxDepth = 8 });
            var root = document.RootElement;
            if (root.ValueKind != JsonValueKind.Object) { error = "it must be a JSON object"; return null; }
            Dictionary<string, string>? items = null, scenes = null; string? palette = null, slotSettings = null;
            var seen = new HashSet<string>(StringComparer.Ordinal);
            foreach (var property in root.EnumerateObject())
            {
                if (!seen.Add(property.Name)) { error = $"'{property.Name}' appears twice"; return null; }
                switch (property.Name)
                {
                    case "items": if (!Map(property, out items, out error)) return null; break;
                    case "scenes": if (!Map(property, out scenes, out error)) return null; break;
                    case "palette": if (!Text(property, out palette, out error)) return null; break;
                    case "slotSettings": if (!Text(property, out slotSettings, out error)) return null; break;
                    default: error = $"unknown key '{property.Name}'"; return null;
                }
            }
            return new GraphicsShowImportChoices { Items = items ?? [], Scenes = scenes ?? [], Palette = palette, SlotSettings = slotSettings };
        }
        catch (JsonException ex) { error = ex.Message.TrimEnd('.'); return null; }
    }

    private static bool Text(JsonProperty property, out string? value, out string? error)
    {
        value = null; error = null;
        if (property.Value.ValueKind != JsonValueKind.String) { error = $"'{property.Name}' must be text"; return false; }
        value = property.Value.GetString();
        return true;
    }

    private static bool Map(JsonProperty property, out Dictionary<string, string>? map, out string? error)
    {
        map = null; error = null;
        if (property.Value.ValueKind != JsonValueKind.Object) { error = $"'{property.Name}' must be an object of text values"; return false; }
        var result = new Dictionary<string, string>(StringComparer.Ordinal);
        foreach (var entry in property.Value.EnumerateObject())
        {
            if (entry.Value.ValueKind != JsonValueKind.String) { error = $"'{property.Name}.{entry.Name}' must be text"; return false; }
            if (!result.TryAdd(entry.Name, entry.Value.GetString()!)) { error = $"'{property.Name}.{entry.Name}' appears twice"; return false; }
        }
        map = result;
        return true;
    }

    // ------------------------------------------------------------ reply (pure)

    /// <summary>The plan as a reply carries it: every field except the Result document (the whole new show), which never leaves the process.</summary>
    private sealed record PlanReply(string PackageSha256, string ShowName, IReadOnlyList<GraphicsShowImportItem> Items, GraphicsShowImportSetting Palette,
        GraphicsShowImportSetting SlotSettings, IReadOnlyList<GraphicsShowSceneMatch> Scenes, IReadOnlyList<string> Notes, IReadOnlyList<string> Blocking,
        IReadOnlyList<string> AssetsToStage, int Changes)
    {
        public static PlanReply From(GraphicsShowImportPlan plan) => new(plan.PackageSha256, plan.ShowName, plan.Items, plan.Palette, plan.SlotSettings, plan.Scenes,
            plan.Notes, plan.Blocking, plan.AssetsToStage, plan.Changes);
    }

    private sealed record ApplyReply(bool Ok, string Message, string? BackupPath, PlanReply? Plan);

    /// <summary>A failed result is an error carrying the service's reason unchanged; a dry run answers with the plan, an apply with
    /// <c>{ok, message, backupPath, plan}</c>. Serialized with the graphics document's JSON options.</summary>
    internal static ControlInvokeResult ImportReply(GraphicsShowImportResult result, bool apply)
    {
        if (!result.Ok) return ControlInvokeResult.Fail(result.Message);
        var plan = result.Plan is null ? null : PlanReply.From(result.Plan);
        var json = apply
            ? JsonSerializer.Serialize(new ApplyReply(true, result.Message, result.BackupPath, plan), GraphicsDocumentStore.JsonOptions)
            : JsonSerializer.Serialize(plan, GraphicsDocumentStore.JsonOptions);
        return ControlInvokeResult.WithData(json);
    }

    private sealed record ExportData(string Path, int Items, IReadOnlyList<string> FontsLeftOut, IReadOnlyList<string> Notes);

    internal static ControlInvokeResult ExportReply(GraphicsShowExportResult result) => !result.Ok || result.Path is null
        ? ControlInvokeResult.Fail(result.Message)
        : ControlInvokeResult.WithData(JsonSerializer.Serialize(
            new ExportData(result.Path, result.ItemCount, result.FontsLeftOut.Select(f => f.Family).ToList(), result.Notes), GraphicsDocumentStore.JsonOptions));

    // ------------------------------------------------------------ actions

    /// <summary><c>graphics.show.export</c>. A blank path writes into the graphics folder's exports. An explicit path is never overwritten.</summary>
    public async Task<ControlInvokeResult> ExportAsync(string path, string showName, string rowIds, bool withoutFonts)
    {
        path = (path ?? "").Trim();
        if (path.Length > 0 && PathRefusal(path, false) is { } badPath) return ControlInvokeResult.Fail(badPath);
        var name = (showName ?? "").Trim();
        if (name.Length == 0) name = DefaultShowName;
        if (name.Length > 80) return ControlInvokeResult.Fail(NameMessage);
        var rows = (rowIds ?? "").Split(',', StringSplitOptions.TrimEntries | StringSplitOptions.RemoveEmptyEntries);
        var options = new GraphicsShowExportOptions(name, rows.Length == 0 ? null : rows.Distinct(StringComparer.Ordinal).ToList());
        var result = await _service.ExportAsync(options, path.Length == 0 ? null : path, overwrite: false, withoutFonts).ConfigureAwait(true);
        return ExportReply(result);
    }

    /// <summary><c>graphics.show.import</c>: a dry-run preview, or with <paramref name="apply"/> the apply that needs the preview's
    /// <paramref name="packageSha256"/>. The apply carries the dry run's show fingerprint into the service.</summary>
    public async Task<ControlInvokeResult> ImportAsync(string path, bool apply, string packageSha256, string choicesJson)
    {
        path = (path ?? "").Trim();
        if (PathRefusal(path, false) is { } badPath) return ControlInvokeResult.Fail(badPath);
        if (PathRefusal(path, true) is { } missing) return ControlInvokeResult.Fail(missing);
        var sha = (packageSha256 ?? "").Trim().ToLowerInvariant();
        if (apply && sha.Length == 0) return ControlInvokeResult.Fail(NeedsSha);
        var choices = ParseChoices(choicesJson, out var error);
        if (choices is null) return ControlInvokeResult.Fail($"choicesJson is not valid: {error}.");

        if (!apply)
        {
            var preview = await _service.PreviewAsync(path, choices).ConfigureAwait(true);
            if (preview.Ok && preview.Plan is { } plan && preview.ShowRevision is { } revision) Remember(plan.PackageSha256, revision);
            return ImportReply(preview, false);
        }

        string? expected;
        lock (_revisions) _revisions.TryGetValue(sha, out expected);
        if (expected is null) return ControlInvokeResult.Fail(PreviewFirst);
        var applied = await _service.ApplyAsync(path, sha, choices, expected).ConfigureAwait(true);
        if (applied.Ok) lock (_revisions) _revisions.Remove(sha);
        return ImportReply(applied, true);
    }

    private void Remember(string sha, string revision)
    {
        lock (_revisions)
        {
            sha = sha.ToLowerInvariant();
            if (!_revisions.ContainsKey(sha)) _order.Enqueue(sha);
            _revisions[sha] = revision;
            while (_order.Count > MaxRemembered) _revisions.Remove(_order.Dequeue());
        }
    }
}
