using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

public sealed partial class StudioViewModel
{
    private readonly Dictionary<string, string> _sourceSecondaryLines = new(StringComparer.Ordinal);
    public bool UsesDefaultSourceSecondaryLine(string? sourceId) => sourceId is null || !_sourceSecondaryLines.ContainsKey(sourceId);
    public string ResolveSourceSecondaryLine(string? sourceId, string derived) =>
        sourceId is not null && _sourceSecondaryLines.TryGetValue(sourceId, out var text) ? text : derived;

    public void ApplySourceLowerThirdText(string? sourceId, string? name, string? secondaryLine)
    {
        // #1425: text equal to the on-air default name or Mukana line is not typed text; store no override.
        if (sourceId is not null)
        {
            if (OnAirNames.IsDefaultText(name, DefaultSourceDisplayName(sourceId, RawSourceNameFor(sourceId)))) name = null;
            if (_nameBook.DefaultLines.TryGetValue(sourceId, out var defaultLine) && OnAirNames.IsDefaultText(secondaryLine, defaultLine)) secondaryLine = null;
        }
        if (string.IsNullOrWhiteSpace(sourceId) ||
            !SourceLowerThirdText.Apply(_sourceDisplayNames, _sourceSecondaryLines, sourceId, name, secondaryLine)) return;
        SaveProductionOutputPreferences();
        ScheduleShowInputRefresh();
        RefreshProgramLowerThirdKeyPosition();
    }

    /// <summary>Sets only the Sources secondary line (title) of a source, leaving its name alone. Blank clears it back to the source's
    /// default line. Persisted like <see cref="ApplySourceLowerThirdText"/>.</summary>
    public void SetSourceSecondaryLine(string? sourceId, string? title)
    {
        if (string.IsNullOrWhiteSpace(sourceId)) return;
        var trimmed = title?.Trim();
        if (_nameBook.DefaultLines.TryGetValue(sourceId, out var defaultLine) && OnAirNames.IsDefaultText(trimmed, defaultLine)) trimmed = null;
        bool changed;
        if (string.IsNullOrEmpty(trimmed)) changed = _sourceSecondaryLines.Remove(sourceId);
        else if (_sourceSecondaryLines.TryGetValue(sourceId, out var existing) && existing == trimmed) changed = false;
        else { _sourceSecondaryLines[sourceId] = trimmed; changed = true; }
        if (!changed) return;
        SaveProductionOutputPreferences();
        ScheduleShowInputRefresh();
        RefreshProgramLowerThirdKeyPosition();
    }

    private LowerThirdSource SourceWithOperatorText(string sourceId, string name, string title, string org, bool active, bool screen)
    {
        var text = SourceLowerThirdText.Resolve(_sourceSecondaryLines, sourceId, title, org);
        return new(sourceId, ResolveSourceDisplayName(sourceId, name), text.Title, text.Org, active, screen);
    }

    private void RestoreSourceSecondaryLines(IReadOnlyDictionary<string, string>? values)
    {
        _sourceSecondaryLines.Clear();
        if (values is null) return;
        foreach (var pair in values)
            if (!string.IsNullOrWhiteSpace(pair.Key) && pair.Value is not null)
                _sourceSecondaryLines[pair.Key] = pair.Value.Trim();
    }
}
