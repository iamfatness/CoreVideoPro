using CommunityToolkit.Mvvm.Input;
using CommunityToolkit.Mvvm.ComponentModel;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

public sealed partial class StudioViewModel
{
    private string _gallerySelectedMemberId = string.Empty;
    private double _galleryManualSlot = 1;
    [ObservableProperty] private double _galleryTileX;
    [ObservableProperty] private double _galleryTileY;
    [ObservableProperty] private double _galleryTileWidth = .5;
    [ObservableProperty] private double _galleryTileHeight = 1;
    [ObservableProperty] private double _galleryTileCropLeft;
    [ObservableProperty] private double _galleryTileCropRight;
    [ObservableProperty] private double _galleryTileOrder;
    private string? _galleryEditorSceneId;
    private string? _galleryEditorSourceId;
    private void LoadGalleryTileEditor(bool force = false)
    {
        if (!force && _galleryEditorSceneId == PreviewSceneId && _galleryEditorSourceId == GallerySelectedMemberId) return;
        _galleryEditorSceneId = PreviewSceneId;
        _galleryEditorSourceId = GallerySelectedMemberId;
        var value = TilesOverridePolicy.EditorValues(PreviewScene.DynamicGallery, GallerySelectedMemberId);
        GalleryTileX = value.Rect?.X ?? 0;
        GalleryTileY = value.Rect?.Y ?? 0;
        GalleryTileWidth = value.Rect?.Width ?? .5;
        GalleryTileHeight = value.Rect?.Height ?? 1;
        GalleryTileCropLeft = value.CropLeftPercent;
        GalleryTileCropRight = value.CropRightPercent;
        GalleryTileOrder = value.Z ?? 0;
    }
    public string GalleryBackgroundColor { get => PreviewScene.DynamicGallery?.BackgroundColor ?? "#000000";
        set => UpdateGallery(s => s.BackgroundColor = SceneRoutingService.NormalizeBorderColor(value)); }

    // #476 / T3.5. The picker and the hex box are two views of ONE value, and
    // the hex string stays the source of truth: the picker reads it and writes
    // it back, so there is no second copy to fall out of sync and no
    // re-entrancy latch to get wrong. Notified from
    // NotifyDynamicGalleryPropertiesChanged, which every gallery edit already
    // goes through, so typing a hex code moves the swatch and the picker too.
    //
    // The defaults are the same values the XAML placeholders show, so a blank
    // or malformed field opens the picker on what the operator is looking at
    // rather than snapping to black - which would read as a colour they chose.
    public Windows.UI.Color GalleryBackgroundPickerColor
    {
        get => HexColor.ParseOrDefault(GalleryBackgroundColor, Microsoft.UI.Colors.Black);
        set => GalleryBackgroundColor = HexColor.ToHex(value);
    }
    public Microsoft.UI.Xaml.Media.SolidColorBrush GalleryBackgroundSwatch => new(GalleryBackgroundPickerColor);

    public Windows.UI.Color GalleryBorderPickerColor
    {
        get => HexColor.ParseOrDefault(GalleryBorderColor, Microsoft.UI.Colors.Black);
        set => GalleryBorderColor = HexColor.ToHex(value);
    }
    public Microsoft.UI.Xaml.Media.SolidColorBrush GalleryBorderSwatch => new(GalleryBorderPickerColor);

    public Windows.UI.Color GalleryGlowPickerColor
    {
        get => HexColor.ParseOrDefault(GalleryGlowColor, Microsoft.UI.Colors.White);
        set => GalleryGlowColor = HexColor.ToHex(value);
    }
    public Microsoft.UI.Xaml.Media.SolidColorBrush GalleryGlowSwatch => new(GalleryGlowPickerColor);
    public void SetTilesBackground(string color, string sourceId)
    {
        RequireTilesPreview();
        if (!string.IsNullOrEmpty(sourceId) && !TilesMemberChoicePolicy.Contains(GalleryMemberChoices, sourceId))
            throw new ArgumentException("Choose an available background source.");
        UpdateGallery(s => { s.BackgroundColor = SceneRoutingService.NormalizeBorderColor(color); s.BackgroundSourceId = sourceId; });
    }
    public void SetTilesOverride(string sourceId, double x, double y, double width, double height, double left, double right, double z)
    {
        RequireTilesPreview();
        if (!TilesMemberChoicePolicy.Contains(GalleryMemberChoices, sourceId)) throw new ArgumentException("Choose an available tile source.");
        var item = TilesOverridePolicy.Create(x, y, width, height, left, right, z);
        UpdateGallery(s => s.Overrides[sourceId] = item);
        LoadGalleryTileEditor(force: true);
    }
    /// <summary>scene.tiles.crop.set: one member's left/right crop in the Tiles scene on Preview, through the same store as the
    /// Tiles editor (pin and order kept). Null = applied, else the refusal (nothing changed).</summary>
    internal string? ApplyTilesCrop(TilesCropRequest request)
    {
        if (request.SceneId != PreviewSceneId || PreviewScene.DynamicGallery is not { } wall)
            return $"Scene '{request.SceneId}' is not the CoreVideo Tiles scene in Preview.";
        if (!TilesMemberChoicePolicy.Contains(GalleryMemberChoices, request.SourceId))
            return $"'{request.SourceId}' is not a member of this Tiles scene.";
        var current = wall.Overrides.GetValueOrDefault(request.SourceId);
        if (current is not null && Math.Abs(current.CropLeftPercent - request.CropLeft) < 0.0001 &&
            Math.Abs(current.CropRightPercent - request.CropRight) < 0.0001) return null;
        UpdateGallery(s => s.Overrides[request.SourceId] = RemoteControlRules.WithCrop(s.Overrides.GetValueOrDefault(request.SourceId), request.CropLeft, request.CropRight));
        LoadGalleryTileEditor(force: true);
        return null;
    }
    public void ClearTilesOverride(string sourceId)
    {
        RequireTilesPreview();
        UpdateGallery(s => s.Overrides.Remove(sourceId));
        LoadGalleryTileEditor(force: true);
    }
    [RelayCommand] private void ApplyGalleryTileOverride() => TryTilesEdit(() => SetTilesOverride(GallerySelectedMemberId,
        GalleryTileX, GalleryTileY, GalleryTileWidth, GalleryTileHeight, GalleryTileCropLeft, GalleryTileCropRight, GalleryTileOrder));
    [RelayCommand] private void ClearGalleryTileOverride() => TryTilesEdit(() => ClearTilesOverride(GallerySelectedMemberId));
    [RelayCommand] private void SetGalleryBackgroundSource() => TryTilesEdit(() => SetTilesBackground(GalleryBackgroundColor, GallerySelectedMemberId));
    [RelayCommand] private void ClearGalleryBackgroundSource() => TryTilesEdit(() => SetTilesBackground(GalleryBackgroundColor, ""));
    // SelectedValue can be null while the source list is refreshed during Take.
    [System.Diagnostics.CodeAnalysis.AllowNull]
    public string GallerySelectedMemberId { get => _gallerySelectedMemberId; set { if (SetProperty(ref _gallerySelectedMemberId, value ?? string.Empty)) LoadGalleryTileEditor(); } }
    public double GalleryManualSlot { get => _galleryManualSlot; set => SetProperty(ref _galleryManualSlot, double.IsFinite(value) ? Math.Clamp(Math.Round(value), 1, 64) : 1); }
    // #1071: the Tiles member picker lists Zoom participants (roster order) and then every
    // IN-SHOW slot bound to a local source with video, grouped the way the show-input
    // picker groups them (TilesMemberChoicePolicy). Same local list the payload builder's
    // eligible set is drawn from (TilesLocalVideoSources), so what the operator can pick is
    // what auto fill can seat.
    public IReadOnlyList<GalleryMemberChoice> GalleryMemberChoices =>
        TilesMemberChoicePolicy.Build(RoomVideoParticipants, TilesLocalVideoSources());
    internal IReadOnlyList<TilesLocalSource> TilesLocalVideoSources() =>
        TilesLocalSourcePolicy.LocalVideoSources(ShowInputs, CaptureDevices, ResolveSourceDisplayName);
    private HashSet<string> TilesLiveLocalSourceIds() =>
        TilesLocalVideoSources().Select(source => source.Id).ToHashSet(StringComparer.Ordinal);
    public IReadOnlyList<RouteSelectOption> GalleryMembershipModeOptions { get; } =
    [
        new() { Value = "routed", Label = "Routed show sources only" },
        new() { Value = "eligible", Label = "All eligible: meeting participants + in-show local sources" },
        new() { Value = "manual", Label = "Manual slots only" },
        new() { Value = "mukana-hands", Label = "Mukana raised hands" }
    ];
    public string GalleryMembershipMode
    {
        get => TilesMembershipPolicy.NormalizeMode(PreviewScene.DynamicGallery?.MembershipMode);
        set => UpdateGallery(settings =>
        {
            settings.MembershipMode = TilesMembershipPolicy.NormalizeMode(value);
            settings.AutoFill = settings.MembershipMode != "manual";
        });
    }
    public string GalleryMembershipSummary
    {
        get
        {
            var settings = PreviewScene.DynamicGallery;
            if (settings is null) return string.Empty;
            var roster = TilesIdentityRoster();
            string Name(string id) =>
                GalleryMemberChoices.FirstOrDefault(p => p.Id == id)?.Name ?? TilesIdentityPolicy.Label(id, roster);
            var slots = settings.ManualSlots.Select((id, index) => string.IsNullOrEmpty(id) ? null : $"{index + 1}: {Name(id)}").Where(s => s is not null);
            var exclusions = settings.ExcludedSourceIds.Select(Name);
            var stale = TilesIdentityPolicy.DescribeStale(settings, roster, CurrentTilesMeetingId(), TilesLiveLocalSourceIds());
            var summary = "Manual slots: " + string.Join(", ", slots) + " · Never show: " + string.Join(", ", exclusions);
            return stale.Count == 0
                ? summary
                : summary + " · Stale: " + string.Join(", ", stale.Select(entry => entry.Label));
        }
    }
    public void SetTilesAutoFill(bool enabled)
    {
        RequireTilesPreview();
        GalleryMembershipMode = enabled ? "eligible" : "manual";
    }
    /// <summary>#1073 control action <c>scene.tiles.names.set</c> ("Participant names"): P4 ruling 10 made it the Tile names row's
    /// "Only in" tie to the Preview scene (the row is created when absent). Solo names (2026-11-30, ruling S5): it now acts on ANY Preview
    /// scene, Tiles or solo, since Tile names names a solo shot's person too. A tie edit never changes Program before the next cut.</summary>
    public Task SetTilesNames(bool enabled) => SetSceneNames(PreviewScene.Id, enabled);

    /// <summary>The per-scene names switch for <paramref name="sceneId"/> (the rail's Participant names switch, Scene menu "Participant names",
    /// the Sources switch and <c>scene.tiles.names.set</c>): adds or removes the scene in the Tile names row's ties. It clears the scene's legacy
    /// <c>NameEachTile</c> line (an operator action, so a scene the migration skipped can still lose it). Owner defect 2026-12-02: for the scene
    /// on Program the change takes effect at once (<see cref="AfterTileNamesTiesEditAsync"/>); any other scene changes at its next cut. A
    /// Program that could not follow at once is an error (the switch shows it): the change is saved and applies at the next cut.</summary>
    public async Task SetSceneNames(string sceneId, bool enabled)
    {
        if (Scenes.FirstOrDefault(s => s.Id == sceneId) is not { } scene) throw new InvalidOperationException("That scene no longer exists.");
        await GraphicsLibrary.LoadAsync().ConfigureAwait(true);
        if (GraphicsLibrary.ReadOnly) throw new InvalidOperationException("The graphics show is read-only; Tile names cannot change.");
        var before = GraphicsPlayout.Playlist;
        var after = TileNamesSceneMigration.ToggleTie(before, scene.Id, scene.Name, enabled, GraphicsDefaultTileNameTemplate);
        if (!ReferenceEquals(after, before) && !await GraphicsLibrary.SavePlaylistAsync(after).ConfigureAwait(true)) throw new InvalidOperationException(GraphicsLibrary.Status);
        var live = ReferenceEquals(after, before) ? null
            : await AfterTileNamesTiesEditAsync(before.FirstOrDefault(r => r.Kind == GraphicsPlaylistRow.TileNames), "Participant names, scene " + scene.Id).ConfigureAwait(true);
        // The operator's own action on Tile names also retires the scene's old name line (review I1/I2): otherwise a scene the migration
        // skipped could never lose it, and Tile names would draw a second name beside it.
        if (scene.DynamicGallery is { NameEachTile: true } gallery)
        {
            gallery.NameEachTile = false; SaveProductionOutputPreferences();
            // The monitors must not keep the line: push the scene now (Program is untouched unless it is the same scene, which the operator just chose).
            if (_startupBootstrap.AllowMediaCore && !_bridge.Supervisor.HostedReadOnly) await SyncActiveSceneAsync("tile-names-switch").ConfigureAwait(true);
        }
        OnPropertyChanged(nameof(GalleryNameEachTile));
        if (live is { Accepted: false }) { CommandStatus = $"Participant names saved for {scene.Name}. {live.Reason}"; throw new InvalidOperationException(CommandStatus); }
        var state = enabled ? "enabled" : "disabled";
        CommandStatus = sceneId == ActiveSceneId ? $"Participant names {state} for {scene.Name}."
            : $"Participant names {state} for the next cut to {scene.Name}.";
    }

    /// <summary>Owner defect 2026-12-02 (coordinator rulings 2 and 3), after an operator saved a change to the Tile names row's scene ties
    /// (<paramref name="before"/> is the row as it was): when the change alters whether the scene on Program is named, Program follows at once
    /// (<see cref="GraphicsPlayoutService.ApplyTileNamesTiesToProgramAsync"/>: the ties reach the core, then one group follow; the hold and
    /// step-aside rules are the core's). One launch.log line records the old and new ties and what Program did. Null when Program did not need
    /// to follow (no tie change, or another scene's); else the result (refused = Program did not follow; the change applies at the next cut).
    /// An isolated editor (no media core) or a read-only host console logs the change and sends nothing.</summary>
    internal async Task<NativeGraphicsOperationResult?> AfterTileNamesTiesEditAsync(GraphicsPlaylistRow? before, string via)
    {
        var after = GraphicsPlayout.Playlist.FirstOrDefault(r => r.Kind == GraphicsPlaylistRow.TileNames);
        if (before is not null == after is not null && SoloNames.DescribeTies(before?.SceneTies) == SoloNames.DescribeTies(after?.SceneTies)) return null;
        var program = ActiveSceneId ?? "";
        NativeGraphicsOperationResult? applied = null;
        if (_startupBootstrap.AllowMediaCore && !_bridge.Supervisor.HostedReadOnly)
        {
            try { applied = await GraphicsPlayout.ApplyTileNamesTiesToProgramAsync(before, after, program).ConfigureAwait(true); }
            catch (Exception ex) when (ex is not OutOfMemoryException) { applied = new NativeGraphicsOperationResult { Reason = "Program did not follow the change at once (" + ex.Message + "); it applies at the next cut." }; }
        }
        LaunchLog.Write(GraphicsOperatorLog.TieChange(via, before?.SceneTies, before is not null, after?.SceneTies, after is not null, program, applied));
        return applied;
    }
    public void AssignTilesSlot(int slot, string sourceId)
    {
        RequireTilesPreview();
        if (slot is < 1 or > 64) throw new ArgumentOutOfRangeException(nameof(slot), "Tiles slot must be 1–64.");
        if (!string.IsNullOrEmpty(sourceId) && !TilesMemberChoicePolicy.Contains(GalleryMemberChoices, sourceId))
            throw new ArgumentException("Choose an available source for this Tiles slot.");
        UpdateGallery(settings =>
        {
            var roster = TilesIdentityRoster();
            var persisted = string.IsNullOrEmpty(sourceId) ? null : TilesIdentityPolicy.Persist(sourceId, roster);
            var meetingId = CurrentTilesMeetingId();
            if (!string.IsNullOrEmpty(meetingId))
            {
                settings.BoundMeetingId = meetingId;
            }

            while (settings.ManualSlots.Count < slot) settings.ManualSlots.Add(null);
            for (var index = 0; index < settings.ManualSlots.Count; index++)
            {
                var existing = settings.ManualSlots[index];
                if (existing == sourceId || existing == persisted ||
                    TilesIdentityPolicy.ResolveLiveSourceId(existing, roster, meetingId, settings.BoundMeetingId) == sourceId)
                {
                    settings.ManualSlots[index] = null;
                }
            }

            settings.ManualSlots[slot - 1] = persisted;
        });
    }
    public void SetTilesExclusion(string sourceId, bool excluded)
    {
        RequireTilesPreview();
        if (string.IsNullOrWhiteSpace(sourceId)) throw new ArgumentException("Choose a source to exclude or allow.");
        if (excluded && !TilesMemberChoicePolicy.Contains(GalleryMemberChoices, sourceId)) throw new ArgumentException("Choose an available source to exclude.");
        UpdateGallery(settings =>
        {
            var roster = TilesIdentityRoster();
            var persisted = TilesIdentityPolicy.Persist(sourceId, roster);
            var meetingId = CurrentTilesMeetingId();
            if (!string.IsNullOrEmpty(meetingId))
            {
                settings.BoundMeetingId = meetingId;
            }

            settings.ExcludedSourceIds.RemoveAll(id =>
                id == sourceId || id == persisted ||
                TilesIdentityPolicy.ResolveLiveSourceId(id, roster, meetingId, settings.BoundMeetingId) == sourceId);
            if (excluded)
            {
                settings.ExcludedSourceIds.Add(persisted);
            }
        });
    }

    public void ClearStaleTilesEntries()
    {
        RequireTilesPreview();
        UpdateGallery(settings =>
            TilesIdentityPolicy.ClearStale(settings, TilesIdentityRoster(), CurrentTilesMeetingId(), TilesLiveLocalSourceIds()));
    }
    private void RequireTilesPreview()
    {
        if (PreviewScene.DynamicGallery is null) throw new InvalidOperationException("Queue a CoreVideo Tiles scene in Preview first.");
    }
    private void TryTilesEdit(Action edit)
    {
        try { edit(); } catch (Exception ex) { CommandStatus = ex.Message; }
    }
    [RelayCommand] private void AssignGalleryMember() => TryTilesEdit(() => AssignTilesSlot((int)GalleryManualSlot, GallerySelectedMemberId));
    [RelayCommand] private void ClearGallerySlot() => TryTilesEdit(() => AssignTilesSlot((int)GalleryManualSlot, string.Empty));
    [RelayCommand] private void ExcludeGalleryMember() => TryTilesEdit(() => SetTilesExclusion(GallerySelectedMemberId, true));
    [RelayCommand] private void AllowGalleryMember() => TryTilesEdit(() => SetTilesExclusion(GallerySelectedMemberId, false));
    [RelayCommand] private void ClearStaleGalleryEntries() => TryTilesEdit(ClearStaleTilesEntries);

    private IReadOnlyList<TilesIdentityPolicy.Person> TilesIdentityRoster() =>
        RoomParticipantsForInputs.Select(TilesIdentityPolicy.FromParticipant).ToList();

    private string? CurrentTilesMeetingId()
    {
        var parsed = CoreVideoPro.MediaCore.Services.ZoomMeetingUrlParser.Parse(Settings.JoinMeetingUrl);
        return string.IsNullOrWhiteSpace(parsed.MeetingNumber) ? null : parsed.MeetingNumber;
    }
    public double GalleryCornerRadius
    {
        get => PreviewScene.DynamicGallery?.CornerRadius ?? 16;
        set => UpdateGallery(settings => settings.CornerRadius = double.IsFinite(value) ? Math.Clamp(value, 0, 100) : 16);
    }
}
