using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>What a Show of one playlist entry would do to Program under the core's slot rules (graphics operate P2):
/// the graphics it replaces, the ones it hides until it ends, and the Full screen it would stay hidden under.</summary>
public sealed record GraphicsShowOutcome(IReadOnlyList<GraphicsStripItem> Replaces, IReadOnlyList<GraphicsStripItem> Hides, string HeldUnder)
{
    public static readonly GraphicsShowOutcome None = new([], [], "");
}

/// <summary>Graphics operate P2 Task 6: slot fields on create, the separate slot-metadata update, the per-epoch
/// <c>graphics.slots.configure</c>, and the Show outcome prediction read only from core occupancy and the strip.</summary>
public sealed partial class GraphicsPlayoutService
{
    private readonly bool _slotsEnabled;
    private readonly object _slotsGate = new();
    private string _slotsConfiguredEpoch = "";
    /// <summary>Retry after a failed configure that was not the core judging the settings (owner ruling, round 2: never stay
    /// silently unconfigured): the next snapshot at or after <see cref="_slotsRetryAt"/> sends again, backing off 1 s, 2 s, 4 s ... 30 s.</summary>
    private DateTime _slotsRetryAt = DateTime.MinValue;
    private TimeSpan _slotsBackoff = SlotsRetryFirst;
    public static readonly TimeSpan SlotsRetryFirst = TimeSpan.FromSeconds(1), SlotsRetryMax = TimeSpan.FromSeconds(30);
    /// <summary>The one configure refusal that is the core judging the settings themselves: retrying cannot help.</summary>
    private const string InvalidSlotSettings = "invalid-slot-settings";

    /// <summary>True when playout sends slot fields and configures the core (production). Vector and probe hosts keep it off.</summary>
    public bool SlotsEnabled => _slotsEnabled;

    /// <summary>The label a chip shows for <paramref name="instance"/>: the row name (plus the guest or names-list line),
    /// "YouTube chat" for the social card, else the instance label, its name field or its template id.</summary>
    private static string StripLabel(NativeGraphicsInstance instance, IReadOnlyList<GraphicsPlaylistRow> rows)
    {
        if (instance.TemplateId == GraphicsSocialPlayout.TemplateId) return "YouTube chat";
        if (RowOf(instance.InstanceId, rows) is not { } row)
            return instance.Label.Length > 0 ? instance.Label : instance.Fields.Name.Length > 0 ? instance.Fields.Name : instance.TemplateId;
        return (row.Kind == GraphicsPlaylistRow.Guest || row.HasVariants || row.Kind == GraphicsPlaylistRow.TileNames) && instance.Fields.Name.Length > 0 ? row.Name + " · " + instance.Fields.Name : row.Name;
    }

    /// <summary>The installed template a row plays (its image package or its template), or null. While the full row is being fetched
    /// it is the pin-built body, else the summary row (family, pack, tileName), so the "will replace" hint and Companion's slot never
    /// fall back to the default slot in that window (programme final review I1).</summary>
    private NativeGraphicsTemplate? RowTemplate(GraphicsPlaylistRow row, NativeGraphicsState? state)
    {
        if (state is null) return null;
        var templateId = row.Image?.TemplateId ?? row.TemplateId; var version = row.Image?.TemplateVersion ?? row.TemplateVersion;
        return Playable(templateId, version, state) ?? (templateId.Length == 0 ? null : state.SummaryOf(templateId, version));
    }

    /// <summary>The slot fields a row sends: its chosen slot (or the family default) and Stack instead. A stacked row keeps
    /// its slot for display; the core treats <c>stack:true</c> as free.</summary>
    private static (string Slot, bool Stack) SlotFields(GraphicsPlaylistRow row, NativeGraphicsTemplate? template) =>
        (row.Slot ?? GraphicsSlotDefaults.For(row, template), row.Stack);

    /// <summary>The slot <paramref name="row"/>'s next Show claims: its choice or family default; "free" when it stacks.</summary>
    public string EffectiveSlot(GraphicsPlaylistRow row) => GraphicsSlotDefaults.Effective(row, RowTemplate(row, _observedGraphics ?? _observe()));

    /// <summary>The slot <paramref name="row"/> claims when "Automatic" is chosen (its family default), whatever Stack instead says;
    /// Manage's "Automatic (Lower third)" label.</summary>
    public string DefaultSlot(GraphicsPlaylistRow row) => GraphicsSlotDefaults.For(row, RowTemplate(row, _observedGraphics ?? _observe()));

    // ---- configure -------------------------------------------------------------------
    /// <summary>The newest configure sent: its epoch, its settings key and its task. An identical request in the same epoch
    /// reuses it (in flight or accepted), so a save that already reconfigured the core is not sent twice.</summary>
    private (string Epoch, string Key, Task<NativeGraphicsOperationResult> Task)? _slotsSend;
    private static string SlotsKey(GraphicsSlotSettings settings) => settings.ReplaceTiming + ":" + settings.LowerThirdSuspendsTileNames;

    /// <summary>Send the show's slot settings to the core. Changes nothing on Program; the settings apply from the next claim.</summary>
    public Task<NativeGraphicsOperationResult> ConfigureSlotsAsync(GraphicsSlotSettings settings, CancellationToken ct = default) =>
        ConfigureSlotsAsync(settings, null, ct);

    private Task<NativeGraphicsOperationResult> ConfigureSlotsAsync(GraphicsSlotSettings settings, string? epoch, CancellationToken ct)
    {
        if (settings is null || !settings.IsValid) return Task.FromResult(Refuse("Replace timing must be overlap or wait."));
        var coreEpoch = epoch ?? (_observe() is { CoreEpoch.Length: > 0 } state ? state.CoreEpoch : "");
        if (coreEpoch.Length == 0) return Task.FromResult(Refuse("Native Graphics is unavailable."));
        var key = SlotsKey(settings);
        lock (_slotsGate)
            if (_slotsSend is { } sent && sent.Epoch == coreEpoch && sent.Key == key && !(sent.Task.IsCompleted && (!sent.Task.IsCompletedSuccessfully || !sent.Task.Result.Accepted)))
                return sent.Task;
        var body = new Dictionary<string, object?> {
            ["schemaVersion"] = 1, ["clientId"] = ClientId, ["requestId"] = "playout-" + Guid.NewGuid().ToString("N"), ["coreEpoch"] = coreEpoch,
            ["replaceTiming"] = settings.ReplaceTiming, ["lowerThirdSuspendsTileNames"] = settings.LowerThirdSuspendsTileNames };
        Task<NativeGraphicsOperationResult> task;
        try { task = _invoke("graphics.slots.configure", System.Text.Json.JsonSerializer.Serialize(body, Json), ct); }
        catch (Exception ex) when (ex is InvalidOperationException or OperationCanceledException or IOException) { task = Task.FromResult(Refuse(ex.Message)); }
        lock (_slotsGate) _slotsSend = (coreEpoch, key, task);
        return task;
    }

    /// <summary>Keeps the core on the open show's slot settings:
    /// - a core that reports unconfigured slots gets them once per core epoch (a restarted core starts unconfigured; the
    ///   epoch is remembered before the send, so a refusal is not retried within the epoch);
    /// - a configured core whose settings differ from the loaded show's (another show opened, the document reloaded or
    ///   saved mid-epoch) gets the show's settings once per (epoch, settings): never re-sent in a loop on a refusal.</summary>
    private void AutoConfigureSlots(NativeGraphicsState state)
    {
        if (!_slotsEnabled || state.Slots is not { } slots || state.CoreEpoch.Length == 0) return;
        lock (_slotsGate) if (_utcNow() < _slotsRetryAt) return; // backing off after a failed send
        if (!slots.Configured)
        {
            lock (_slotsGate)
            {
                if (_slotsConfiguredEpoch == state.CoreEpoch) return;
                _slotsConfiguredEpoch = state.CoreEpoch;
            }
            _ = AutoConfigureSlotsAsync(state.CoreEpoch);
            return;
        }
        if (!_library.Loaded) return; // an unloaded document is not the show's settings
        var desired = _library.Document.SlotSettings ?? new();
        if (slots.ReplaceTiming == desired.ReplaceTiming && slots.LowerThirdSuspendsTileNames == desired.LowerThirdSuspendsTileNames) return;
        lock (_slotsGate)
        {
            if (_slotsConfiguredEpoch != state.CoreEpoch) _slotsConfiguredEpoch = state.CoreEpoch; // configured elsewhere: this epoch is spoken for
            if (_slotsSend is { } sent && sent.Epoch == state.CoreEpoch && sent.Key == SlotsKey(desired)) return;
        }
        _ = ReportSlotsAsync(ConfigureSlotsAsync(desired, state.CoreEpoch, CancellationToken.None), state.CoreEpoch);
    }

    private async Task AutoConfigureSlotsAsync(string epoch)
    {
        try
        {
            // The saved show must be loaded first: configuring with defaults would spend this epoch's one configure.
            await _library.LoadAsync();
            await ReportSlotsAsync(ConfigureSlotsAsync(_library.Document.SlotSettings ?? new(), epoch, CancellationToken.None), epoch);
        }
        catch (Exception ex) when (ex is InvalidOperationException or OperationCanceledException or IOException) { await ReportSlotsAsync(Task.FromResult(Refuse(ex.Message)), epoch); }
    }

    private async Task ReportSlotsAsync(Task<NativeGraphicsOperationResult> send, string epoch)
    {
        NativeGraphicsOperationResult result;
        try { result = await send; }
        catch (Exception ex) when (ex is InvalidOperationException or OperationCanceledException or IOException) { result = Refuse(ex.Message); }
        if (result.Accepted) { lock (_slotsGate) { _slotsBackoff = SlotsRetryFirst; _slotsRetryAt = DateTime.MinValue; } return; }
        var retry = result.Reason != InvalidSlotSettings;
        if (retry)
            lock (_slotsGate)
            {
                // Forget this epoch's attempt so the next snapshot after the backoff sends again.
                if (_slotsConfiguredEpoch == epoch) _slotsConfiguredEpoch = "";
                if (_slotsSend is { } sent && sent.Epoch == epoch && ReferenceEquals(sent.Task, send)) _slotsSend = null;
                _slotsRetryAt = _utcNow() + _slotsBackoff;
                _slotsBackoff = TimeSpan.FromTicks(Math.Min(_slotsBackoff.Ticks * 2, SlotsRetryMax.Ticks));
            }
        // Plain words on the rail, never the raw code (W4 fix round 0): "… not applied. The graphics engine is not running yet. Retrying."
        Status = "Graphics slot settings were not applied. " + GraphicsCoreReasons.Describe(result.Reason) + (retry ? " Retrying." : "");
        Changed?.Invoke(this, EventArgs.Empty);
    }

    // ---- outcome ---------------------------------------------------------------------
    /// <summary>What showing <paramref name="entry"/> now would replace, hide, or stay hidden under, read only from the
    /// core's <see cref="NativeGraphicsState.Slots"/> occupancy and the strip. Empty for a free or stacked row, a core without
    /// slots, or a target already on Program.</summary>
    public GraphicsShowOutcome OutcomeOf(GraphicsPlaylistEntry entry)
    {
        var state = _observedGraphics ?? _observe();
        if (state?.Slots is not { } slots || Row(entry.RowId) is not { } row) return GraphicsShowOutcome.None;
        var target = InstanceIdFor(entry);
        var instance = state.Instances.FirstOrDefault(i => i.InstanceId == target);
        if (instance is not null && IsOnProgram(instance)) return GraphicsShowOutcome.None;
        var slot = GraphicsSlotDefaults.Effective(row, RowTemplate(row, state));
        if (slot == GraphicsSlots.Free) return GraphicsShowOutcome.None;
        var rows = Playlist;
        var known = Strip.OnProgram.Concat(Strip.Held).GroupBy(i => i.InstanceId, StringComparer.Ordinal).ToDictionary(g => g.Key, g => g.First(), StringComparer.Ordinal);
        GraphicsStripItem ItemOf(string id) => known.TryGetValue(id, out var item) ? item
            : new(id, state.Instances.FirstOrDefault(i => i.InstanceId == id) is { } other ? StripLabel(other, rows) : id, "design", RowOf(id, rows)?.Id ?? "", "", 0, "", false, false);
        IEnumerable<string> Occupants(string name) => slots.Occupancy.TryGetValue(name, out var ids) ? ids.Where(id => id != target) : [];
        string GroupOf(string id) => state.Instances.FirstOrDefault(i => i.InstanceId == id)?.SlotGroup ?? "";

        var replaces = slot == GraphicsSlots.TileNames ? Occupants(slot).Where(id => GroupOf(id) != (instance?.SlotGroup ?? "")).ToList() : Occupants(slot).ToList();
        if (slot == GraphicsSlots.TileNames && slots.LowerThirdSuspendsTileNames) replaces.AddRange(Occupants(GraphicsSlots.LowerThird));
        var hides = slot == GraphicsSlots.FullScreen ? Occupants(GraphicsSlots.LowerThird).Concat(Occupants(GraphicsSlots.TileNames))
            : slot == GraphicsSlots.LowerThird && slots.LowerThirdSuspendsTileNames ? Occupants(GraphicsSlots.TileNames) : [];
        var hidden = hides.Distinct(StringComparer.Ordinal).Select(ItemOf).Where(i => i.Held.Length == 0).ToArray(); // already held: nothing new to hide
        var heldUnder = slot is GraphicsSlots.LowerThird or GraphicsSlots.TileNames ? Occupants(GraphicsSlots.FullScreen).Select(id => ItemOf(id).Label).FirstOrDefault() ?? "" : "";
        return new(replaces.Distinct(StringComparer.Ordinal).Select(ItemOf).ToArray(), hidden, heldUnder);
    }

    /// <summary>The row hint for <see cref="OutcomeOf"/>: "will replace …", "hides … until it ends" and "stays hidden under …",
    /// joined with " · "; "" when the Show changes nothing else.</summary>
    public string HintOf(GraphicsPlaylistEntry entry)
    {
        var outcome = OutcomeOf(entry);
        var parts = new List<string>(4);
        // P3: an operator Hide holds a tied graphic down until Program next enters its scenes (core tieHold).
        if ((_observedGraphics ?? _observe())?.Instances.Any(i => i.InstanceId == InstanceIdFor(entry) && i.TieHold.Length > 0) == true) parts.Add(GraphicsOperateWords.HiddenUntilNextCut);
        if (outcome.Replaces.Count > 0) parts.Add(GraphicsOperateWords.WillReplace(string.Join(", ", outcome.Replaces.Select(i => i.Label))));
        if (outcome.Hides.Count > 0) parts.Add(GraphicsOperateWords.WillHide(string.Join(", ", outcome.Hides.Select(i => i.Label))));
        if (outcome.HeldUnder.Length > 0) parts.Add(GraphicsOperateWords.StaysHiddenUnder(outcome.HeldUnder));
        return string.Join(" · ", parts);
    }
}
