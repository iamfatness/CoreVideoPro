using System.Globalization;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using Microsoft.UI.Dispatching;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>
/// Clean on-screen names from Mukana registrations (#1425), strangler partial. Holds the on-air name book: the default name
/// and secondary line of each input (Mukana registration by PIN link or PIN in the Zoom name, else the cleaned Zoom name).
/// Operator-typed Sources text layers over it and is never written into it; nothing here is persisted except the switch.
/// Recomputed on the UI thread, signature-gated, on a roster change, a Mukana change, a PIN link change and a switch change.
/// A drawn graphic picks the new text up only through the existing Update path (Guest rows and Tile names plates go amber).
/// </summary>
public sealed partial class StudioViewModel : IMukanaNamesControlHost
{
    private OnAirNameBook _nameBook = OnAirNameBook.Empty;
    private bool _mukanaNamesEnabled = true;
    private string _mukanaNameInputsSignature = "";

    /// <summary>The current on-air defaults; <see cref="OnAirNameBook.Empty"/> until the first resolve.</summary>
    internal OnAirNameBook NameBook => _nameBook;

    /// <summary>"Use Mukana names on screen" (default on, <see cref="ProductionOutputPreferences.MukanaNamesEnabled"/>).</summary>
    internal bool MukanaNamesEnabled => _mukanaNamesEnabled;

    /// <summary>Sets the switch, persists it, then re-resolves. The switch is usually flipped inside a toggle's handler and the
    /// re-resolve rebuilds the graphics rail sections (GuestEntries), so it runs on a later dispatcher turn (0xc000027b).
    /// On air, the change waits for Update like any Sources edit.</summary>
    internal void SetMukanaNamesEnabled(bool on)
    {
        if (on == _mukanaNamesEnabled) return;
        _mukanaNamesEnabled = on;
        LaunchLog.Write("mukana-names: Use Mukana names on screen " + (on ? "on" : "off"));
        SaveProductionOutputPreferences();
        DeferMukanaNamesChanged();
    }

    /// <summary>Startup restore of the switch; the first roster or Mukana change resolves with it.</summary>
    private void RestoreMukanaNamesEnabled(bool on) => _mukanaNamesEnabled = on;

    /// <summary>Typed Sources names over the on-air defaults, for readers that take a name map (multiview labels, slate names).
    /// A fresh map each read: the operator map is never handed out or changed.</summary>
    internal IReadOnlyDictionary<string, string> EffectiveSourceDisplayNames => _nameBook.Effective(_sourceDisplayNames);

    /// <summary>The on-air default name under typed text: the book's entry, else the cleaned Zoom name for a Zoom input, else raw.</summary>
    public string DefaultSourceDisplayName(string? sourceId, string raw) => OnAirNames.DefaultNameOrCleaned(_nameBook, sourceId, raw);

    /// <summary>The on-air default secondary line under a stored one: the Mukana location, else <paramref name="derived"/>.</summary>
    public string DefaultSourceSecondaryLine(string? sourceId, string derived) => _nameBook.DefaultLine(sourceId, derived);

    /// <summary>The raw (Zoom or device) name behind an input id, used only to compute its default name; empty when unknown.</summary>
    private string RawSourceNameFor(string sourceId)
    {
        if (sourceId.StartsWith("zoom:", StringComparison.Ordinal))
            return RoomParticipantsForInputs.FirstOrDefault(p => "zoom:" + p.Id == sourceId)?.Name ?? "";
        if (sourceId.StartsWith("capture:", StringComparison.Ordinal))
            return CaptureDevices.FirstOrDefault(d => "capture:" + d.Id == sourceId)?.Name ?? "";
        return "";
    }

    internal NameOrigin SourceNameOrigin(string? sourceId) => _nameBook.Origin(sourceId, _sourceDisplayNames);

    internal MukanaNameMatch? SourceMukanaMatch(string? sourceId) =>
        sourceId is not null && _nameBook.Matches.TryGetValue(sourceId, out var match) ? match : null;

    /// <summary>Where an input's shown name comes from, for the Sources Text flyout and the row tooltip. Connected means a Mukana
    /// source is attached; HasMeeting means a Zoom meeting id is known (a link needs one).</summary>
    public SourceNameInfo SourceNameInfoFor(string? sourceId) => new(
        SourceNameOrigin(sourceId), SourceMukanaMatch(sourceId),
        sourceId is null ? "" : RawSourceNameFor(sourceId),
        _mukanaQuestions?.Endpoint is not null,
        !string.IsNullOrEmpty(CurrentTilesMeetingId()), LinkedPinFor(sourceId));

    /// <summary>Links a Mukana PIN to an input, or with null unlinks every PIN linked to it. Returns an error sentence, or null.
    /// Uses the same <see cref="PanelistLinks"/> as the hands panel; its Changed event already defers the names recompute and the
    /// hands panel refresh, so nothing bound rebuilds inside the caller's click.</summary>
    public string? LinkMukanaPin(string? sourceId, int? pin)
    {
        if (string.IsNullOrEmpty(sourceId)) return SourceNameWords.SaveFailed;
        try
        {
            var meetingId = CurrentTilesMeetingId();
            var roster = TilesIdentityRoster();
            if (pin is null)
            {
                foreach (var (linkedPin, _) in PanelistLinks.Resolve(roster, meetingId).Where(l => l.Value == sourceId).ToList())
                    PanelistLinks.Unlink(linkedPin);
                return null;
            }
            if (string.IsNullOrEmpty(meetingId)) return SourceNameWords.NoMeeting;   // linking without a meeting id would wipe the saved links
            // Link the new PIN first, so a failed save keeps the old link; a PIN that belongs to another input is refused.
            if (PanelistLinks.TryLink(pin.Value, sourceId, roster, meetingId) is { } other)
                return SourceNameWords.PinLinkedElsewhere(pin.Value, OtherInputLabel(other));
            // One PIN per input: now drop the input's other PINs.
            foreach (var (linkedPin, _) in PanelistLinks.Resolve(roster, meetingId).Where(l => l.Value == sourceId && l.Key != pin.Value).ToList())
                PanelistLinks.Unlink(linkedPin);
            return null;
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or InvalidOperationException)
        {
            LaunchLog.WriteException("mukana-names: PIN link failed", ex);
            return SourceNameWords.SaveFailed;
        }
    }

    /// <summary>How the operator knows another input: its name in Sources, else "input N", else its source id.</summary>
    private string OtherInputLabel(string sourceId)
    {
        var editor = ShowInputEditors.FirstOrDefault(e => e.SourceId == sourceId);
        if (editor is null) return sourceId;
        return !string.IsNullOrWhiteSpace(editor.DisplayName) ? editor.DisplayName.Trim() : $"input {editor.SlotNumber}";
    }

    /// <summary>The PIN linked to an input in the current meeting (even to an unregistered PIN, or with the names switch off); else null.</summary>
    private int? LinkedPinFor(string? sourceId)
    {
        if (string.IsNullOrEmpty(sourceId)) return null;
        var links = PanelistLinks.Resolve(TilesIdentityRoster(), CurrentTilesMeetingId()).Where(l => l.Value == sourceId).Select(l => l.Key).ToList();
        return links.Count == 0 ? null : links.Min();
    }

    /// <summary>The registered Mukana name of an input when the switch is on and it matched a non-blank name; else null.</summary>
    private string? RegisteredSourceName(string sourceId) =>
        SourceMukanaMatch(sourceId) is { } match && !string.IsNullOrWhiteSpace(match.Name) ? match.Name : null;

    /// <summary>
    /// Re-resolves the book. UI thread only. Cheap when nothing changed (signature-gated); on a change it logs one line per
    /// input that gained, changed or lost a match, then refreshes the Sources rows, multiview and graphics projections the
    /// way a typed rename does. A failure keeps the previous book (names never blank).
    /// </summary>
    internal void RecomputeMukanaNames()
    {
        try
        {
            var candidates = MukanaNameCandidatesNow();
            _mukanaNameInputsSignature = InputsSignature(candidates);
            var links = PanelistLinks.Resolve(TilesIdentityRoster(), CurrentTilesMeetingId());
            var source = _mukanaQuestions;
            var result = _mukanaNamesEnabled
                ? MukanaNames.Resolve(candidates, links, pin => source is not null && source.TryRegistration(pin, out var row) ? row : null)
                : new MukanaNameResult(new Dictionary<string, MukanaNameMatch>(), new Dictionary<string, IReadOnlyList<int>>());
            var after = OnAirNames.Build(candidates, result, _mukanaNamesEnabled);
            var before = _nameBook;
            if (string.Equals(after.Signature, before.Signature, StringComparison.Ordinal)) return;
            _nameBook = after;
            foreach (var line in OnAirNames.LogLines(before, after, result)) LaunchLog.Write(line);
            foreach (var twice in links.GroupBy(l => l.Value, StringComparer.Ordinal).Where(g => g.Count() > 1))
                LaunchLog.Write($"mukana-names: {twice.Key} is linked to PINs {string.Join(",", twice.Select(l => l.Key).OrderBy(p => p).Select(p => p.ToString(CultureInfo.InvariantCulture)))}; the lowest registered PIN wins");
        }
        catch (Exception ex)
        {
            LaunchLog.WriteException("mukana-names: resolve failed", ex);
            return;
        }
        OnOnAirNamesChanged();
    }

    /// <summary>The roster-change hook (live participants, show input refresh): re-resolves only when the inputs or their raw
    /// names changed. A Zoom rename is not a structural roster change, so this runs before that gate. The resolve itself is
    /// deferred like every other trigger (a roster clear can run inside a Leave click).</summary>
    private void ObserveMukanaNameInputs()
    {
        string signature;
        try { signature = InputsSignature(MukanaNameCandidatesNow()); _mukanaNamesObserveFailed = false; }
        catch (Exception ex)
        {
            // This runs on every roster apply (about 4 per second): one line per failure streak, the old book kept.
            if (!_mukanaNamesObserveFailed) LaunchLog.WriteException("mukana-names: resolve failed", ex);
            _mukanaNamesObserveFailed = true;
            return;
        }
        if (string.Equals(signature, _mukanaNameInputsSignature, StringComparison.Ordinal)) return;
        DeferMukanaNamesChanged();
    }

    /// <summary>A link change arrives inside the Link/Unlink click (hands panel, Sources flyout), and a Mukana change or the switch
    /// can arrive inside a click too (Disconnect, the toggle): resolve on a later dispatcher turn so no bound readout or rail
    /// section rebuilds under the sender's Click (0xc000027b, #889). Coalesced: one queued resolve covers a burst.</summary>
    private void DeferMukanaNamesChanged()
    {
        if (_dispatcher is null) { RunOnUiThread(() => { RecomputeMukanaNames(); RebuildPanelistTallyDirectory(); }); return; }
        if (_mukanaNamesResolveQueued) return;
        _mukanaNamesResolveQueued = true;
        UiDispatch.Enqueue(_dispatcher, DispatcherQueuePriority.Low, () =>
        {
            _mukanaNamesResolveQueued = false;
            if (_shutdownPrepared) return;
            RecomputeMukanaNames();
            RebuildPanelistTallyDirectory(); // #1426: the same roster, Mukana and link triggers feed the tally PIN directory
        }, "mukana-names");
    }
    private bool _mukanaNamesResolveQueued;
    private bool _mukanaNamesObserveFailed;

    /// <summary>Raw names only: Zoom participants with their Zoom name, local video inputs with their device name.</summary>
    private IReadOnlyList<MukanaNameCandidate> MukanaNameCandidatesNow() =>
        MukanaNameCandidates.From(RoomParticipantsForInputs,
            TilesLocalSourcePolicy.LocalVideoSources(ShowInputs, CaptureDevices).Select(local => (local.Id, local.Name)));

    private static string InputsSignature(IReadOnlyList<MukanaNameCandidate> candidates) =>
        string.Join("\n", candidates.Select(c => c.SourceId + "|" + c.RawName));

    private void OnOnAirNamesChanged()
    {
        foreach (var editor in ShowInputEditors) editor.NotifyOnAirNamesChanged();
        // The same refreshes a typed rename triggers: Sources rows, multiview labels, then the graphics projections. Guest rows
        // and Tile names plates compare against these, so a drawn graphic goes amber and waits for Update.
        ScheduleShowInputRefresh();
        RefreshGuestEntries(_graphicsPlayout);
        RefreshTileNames(_graphicsPlayout);
        OnPropertyChanged(nameof(NameBook));
    }
    // ---- mukana.names.* control host ------------------------------------------------------------------------------
    bool IMukanaNamesControlHost.Enabled => _mukanaNamesEnabled;

    /// <summary>The switch from a control caller: persists at once, and the book recompute follows on the usual deferred turn.
    /// <see cref="IMukanaNamesControlHost.State"/> never reads the book, so a set then a state sees the new answer.</summary>
    void IMukanaNamesControlHost.SetEnabled(bool on) => SetMukanaNamesEnabled(on);

    /// <summary>Computed fresh from the live inputs, links and registry with the current switch (the same resolve the book
    /// uses), so it never lags the deferred recompute. Read-only: the book and the operator maps are not touched.</summary>
    MukanaNamesStateView IMukanaNamesControlHost.State()
    {
        var candidates = MukanaNameCandidatesNow();
        var source = _mukanaQuestions;
        var links = PanelistLinks.Resolve(TilesIdentityRoster(), CurrentTilesMeetingId());
        var result = _mukanaNamesEnabled
            ? MukanaNames.Resolve(candidates, links, pin => source is not null && source.TryRegistration(pin, out var row) ? row : null)
            : new MukanaNameResult(new Dictionary<string, MukanaNameMatch>(), new Dictionary<string, IReadOnlyList<int>>());
        var book = OnAirNames.Build(candidates, result, _mukanaNamesEnabled);
        var slots = new Dictionary<string, int>(StringComparer.Ordinal);
        foreach (var slot in ShowInputs)
            if (ShowInputRosterService.SlotSourceId(slot) is { } id) slots.TryAdd(id, slot.SlotNumber);
        var inputs = candidates.Select(c =>
        {
            var name = _sourceDisplayNames.TryGetValue(c.SourceId, out var typed) && !string.IsNullOrWhiteSpace(typed)
                ? typed : OnAirNames.DefaultNameOrCleaned(book, c.SourceId, c.RawName);
            var title = _sourceSecondaryLines.TryGetValue(c.SourceId, out var line) ? line : book.DefaultLine(c.SourceId, "");
            book.Matches.TryGetValue(c.SourceId, out var match);
            return new MukanaNamesInputView(c.SourceId, slots.TryGetValue(c.SourceId, out var n) ? n : null, c.RawName, name, title,
                book.Origin(c.SourceId, _sourceDisplayNames) switch { NameOrigin.Typed => "typed", NameOrigin.Mukana => "mukana", _ => "zoom" },
                match?.Pin, match is null ? null : match.How == MukanaNameHow.Linked ? "linked" : "pin-in-name");
        }).ToList();
        return new MukanaNamesStateView(_mukanaNamesEnabled, source?.Endpoint is not null, source?.Registry.Count ?? 0, inputs);
    }

    /// <summary>How many inputs have a Mukana registered name right now, for the connection status suffix.</summary>
    internal int MukanaNamedInputCount =>
        _nameBook.Matches.Values.Count(m => !string.IsNullOrWhiteSpace(m.Name));
}
