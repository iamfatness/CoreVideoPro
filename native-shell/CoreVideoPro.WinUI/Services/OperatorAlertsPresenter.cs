using System.Globalization;
using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.WinUI.Services;

/// <summary>How a footer alert cell is coloured: the footer's normal value colour, amber or red.</summary>
public enum OperatorAlertLevel
{
    Normal,
    Warning,
    Error,
}

/// <summary>
/// The operator warning for a machine short of commit memory and for Program sources that are not drawing (#1562, owner
/// ruling 2026-12-24: "We need a memory warning or something that tells us there is a problem"). Projects the core's
/// <c>operatorAlerts</c> node into the Studio footer (a MEMORY cell beside DROPPED, and the PROGRAM cell's health line for
/// sources not drawing) and the
/// <c>alerts</c> node of control state. Labels and values only. A cell returns to normal as soon as the core stops
/// reporting its condition. UI thread only (the Studio applies it on snapshot apply).
/// </summary>
public sealed class OperatorAlertsPresenter
{
    /// <summary>MEMORY value: free commit, e.g. "12.3 GB"; "—" before the core has measured it.</summary>
    public string MemoryValue { get; private set; } = "—";
    /// <summary>MEMORY detail line: "free" when ok, "Low" or "Critical"; "" before the core has measured it.</summary>
    public string MemoryDetail { get; private set; } = "";
    public OperatorAlertLevel MemoryLevel { get; private set; }
    /// <summary>Program sources value: "OK", "1 not drawing" or "N not drawing"; "—" before the core reports.</summary>
    public string SourcesValue { get; private set; } = "—";
    /// <summary>The names of the sources not drawing (the line's tooltip), "" when none or unnamed.</summary>
    public string SourcesDetail { get; private set; } = "";
    public OperatorAlertLevel SourcesLevel { get; private set; }
    public int SourcesNotDrawing { get; private set; }
    /// <summary>#1612: the destinations encoding no Program picture ("RTMP", "SRT"...), "" when every output carries Program.</summary>
    public string OutputsWithoutPicture { get; private set; } = "";

    private ControlAlertsState _control = ControlAlertsState.None;

    /// <summary>Applies one snapshot's node. Returns true when a cell or the control state changed.
    /// <paramref name="nameOf"/> resolves a source id to its shown name, or null/empty when it has none.</summary>
    public bool Apply(MediaCoreOperatorAlerts? alerts, Func<string, string?> nameOf)
    {
        var level = alerts?.MemoryLevel ?? "unknown";
        var measured = alerts is not null && level != "unknown";
        var freeMb = alerts?.CommitAvailableMb ?? 0;
        var memoryValue = measured ? FreeLabel(freeMb) : "—";
        var memoryDetail = level switch { "low" => "Low", "critical" => "Critical", "ok" => "free", _ => "" };
        var memoryLevel = level switch { "low" => OperatorAlertLevel.Warning, "critical" => OperatorAlertLevel.Error, _ => OperatorAlertLevel.Normal };

        var rows = (alerts?.ProgramSourcesNotDrawing ?? [])
            .Where(s => !string.IsNullOrEmpty(s.SourceId))
            .Select(s => new ControlAlertSource(s.SourceId, Name(nameOf, s.SourceId), s.Reason))
            .ToList();
        var sourcesValue = alerts is null ? "—" : rows.Count == 0 ? "OK" : $"{rows.Count} not drawing";
        var sourcesDetail = string.Join(", ", rows.Select(r => r.Name).Where(n => n.Length > 0));
        var sourcesLevel = rows.Count > 0 ? OperatorAlertLevel.Error : OperatorAlertLevel.Normal;
        var blank = (alerts?.OutputsWithoutPicture ?? [])
            .Select(o => o.Destination)
            .Where(d => !string.IsNullOrEmpty(d))
            .Distinct(StringComparer.Ordinal)
            .ToList();
        var outputs = string.Join(", ", blank.Select(d => d.ToUpperInvariant()));
        var control = new ControlAlertsState(level, measured ? (int)Math.Round(freeMb) : null, rows) { OutputsWithoutPicture = blank };

        var changed = MemoryValue != memoryValue || MemoryDetail != memoryDetail || MemoryLevel != memoryLevel ||
            SourcesValue != sourcesValue || SourcesDetail != sourcesDetail || SourcesLevel != sourcesLevel ||
            OutputsWithoutPicture != outputs || !SameControl(_control, control);
        MemoryValue = memoryValue;
        MemoryDetail = memoryDetail;
        MemoryLevel = memoryLevel;
        SourcesValue = sourcesValue;
        SourcesDetail = sourcesDetail;
        SourcesLevel = sourcesLevel;
        SourcesNotDrawing = rows.Count;
        OutputsWithoutPicture = outputs;
        _control = control;
        return changed;
    }

    public ControlAlertsState ToControlState() => _control;

    /// <summary>"12.3 GB" (one decimal, invariant culture).</summary>
    public static string FreeLabel(double commitAvailableMb) =>
        string.Create(CultureInfo.InvariantCulture, $"{commitAvailableMb / 1024.0:0.0} GB");

    private static string Name(Func<string, string?> nameOf, string sourceId)
    {
        try { return nameOf(sourceId)?.Trim() ?? ""; }
        catch { return ""; }
    }

    private static bool SameControl(ControlAlertsState a, ControlAlertsState b) =>
        a.MemoryLevel == b.MemoryLevel && a.CommitAvailableMb == b.CommitAvailableMb &&
        a.ProgramSourcesNotDrawing.SequenceEqual(b.ProgramSourcesNotDrawing) &&
        a.OutputsWithoutPicture.SequenceEqual(b.OutputsWithoutPicture);
}
