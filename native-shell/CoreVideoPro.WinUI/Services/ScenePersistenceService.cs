using CoreVideoPro.WinUI.Models;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// Scene &lt;-&gt; persisted-DTO conversion for custom-scene persistence (scenes
/// redesign S2), plus the unique-name helper Duplicate uses. Pure and static
/// so the round-trip behavior is unit-testable without a StudioViewModel.
/// </summary>
public static class ScenePersistenceService
{
    public static PersistedScene ToPersisted(Scene scene, IReadOnlyList<SourceRoute> routes) =>
        new()
        {
            Id = scene.Id,
            Name = scene.Name,
            Layout = scene.Layout,
            DynamicGallery = scene.DynamicGallery is null ? null : ToPersisted(scene.DynamicGallery),
            Routes = routes.Select(ToPersisted).ToList()
        };

    public static PersistedDynamicGallerySettings ToPersisted(DynamicGallerySettings settings) =>
        new()
        {
            WallRect = settings.WallRect.Clone(), WallOrder = settings.WallOrder, WallOpacity = settings.WallOpacity,
            WallVisible = settings.WallVisible, WallLocked = settings.WallLocked, TransparentBackground = settings.TransparentBackground,
            AutoFill = settings.AutoFill,
            MembershipMode = settings.MembershipMode,
            BackgroundColor = settings.BackgroundColor,
            BackgroundSourceId = settings.BackgroundSourceId,
            Overrides = settings.Overrides.ToDictionary(p => p.Key, p => p.Value.Clone(), StringComparer.Ordinal),
            ManualSlots = [.. settings.ManualSlots],
            ExcludedSourceIds = [.. settings.ExcludedSourceIds],
            OmittedSourceIds = [.. settings.OmittedSourceIds],
            BoundMeetingId = settings.BoundMeetingId,
            MaxTiles = settings.MaxTiles,
            PinnedPeople = settings.PinnedPeople.Select(p => p.Clone()).ToList(),
            TileAspect = settings.TileAspect,
            CustomAspectRatio = settings.CustomAspectRatio,
            GutterPercent = settings.GutterPercent,
            MarginPercent = settings.MarginPercent,
            BorderShape = settings.BorderShape,
            BorderColor = settings.BorderColor,
            BorderThickness = settings.BorderThickness,
            CornerRadius = settings.CornerRadius,
            GlowColor = settings.GlowColor,
            GlowSize = settings.GlowSize,
            GlowIntensity = settings.GlowIntensity,
            GlowSoftness = settings.GlowSoftness,
            AnimateLayout = settings.AnimateLayout,
            AnimationDurationMs = settings.AnimationDurationMs,
            NameEachTile = settings.NameEachTile
        };

    public static PersistedSceneRoute ToPersisted(SourceRoute route) =>
        new()
        {
            Graphic = route.Graphic,
            WorkspaceAuthored = route.WorkspaceAuthored,
            DisplayName = route.DisplayName, Visible = route.Visible, EditorLocked = route.EditorLocked,
            Id = route.Id,
            Mode = SceneRoutingService.ModeToWire(route.Mode),
            AudioRole = SceneRoutingService.AudioRoleToWire(route.AudioRole),
            ParticipantId = route.ParticipantId,
            CaptureDeviceId = route.CaptureDeviceId,
            ShowInputSlotNumber = route.ShowInputSlotNumber,
            ProductionRoleId = route.ProductionRoleId,
            RectX = route.CanvasRect?.X,
            RectY = route.CanvasRect?.Y,
            RectWidth = route.CanvasRect?.Width,
            RectHeight = route.CanvasRect?.Height,
            FitMode = route.FitMode,
            FitModeExplicit = route.FitModeExplicit,
            BorderStyle = route.BorderStyle,
            BorderColor = route.BorderColor,
            BorderThickness = route.BorderThickness,
            SourceScale = route.SourceScale,
            SourceOffsetX = route.SourceOffsetX,
            SourceOffsetY = route.SourceOffsetY,
            Opacity = route.Opacity,
            ZIndex = route.ZIndex
        };

    public static Scene SceneFromPersisted(PersistedScene persisted)
    {
        // Older saved Tiles scenes can retain the layout discriminator while
        // omitting their settings. Restore the discriminator's default behavior;
        // explicit settings and ordinary custom canvases keep their existing path.
        var gallery = persisted.DynamicGallery is { } settings ? FromPersisted(settings)
            : string.Equals(persisted.Layout, "dynamic-gallery", StringComparison.Ordinal)
                ? new DynamicGallerySettings() : null;
        return new()
        {
            Id = persisted.Id,
            Name = persisted.Name,
            Layout = string.IsNullOrWhiteSpace(persisted.Layout) ? "host-focus" : persisted.Layout,
            Automation = gallery is null ? "Custom canvas" : "Auto-reflow Zoom gallery",
            DynamicGallery = gallery
        };
    }

    public static DynamicGallerySettings FromPersisted(PersistedDynamicGallerySettings persisted) =>
        new()
        {
            WallRect = persisted.WallRect?.Clone() ?? new() { Width = 1, Height = 1 }, WallOrder = persisted.WallOrder,
            WallOpacity = double.IsFinite(persisted.WallOpacity) ? Math.Clamp(persisted.WallOpacity, 0, 1) : 1,
            WallVisible = persisted.WallVisible, WallLocked = persisted.WallLocked, TransparentBackground = persisted.TransparentBackground,
            AutoFill = persisted.AutoFill,
            MembershipMode = TilesMembershipPolicy.NormalizeMode(
                persisted.MembershipMode ?? (persisted.AutoFill ? "eligible" : "manual")),
            BackgroundColor = persisted.BackgroundColor,
            BackgroundSourceId = persisted.BackgroundSourceId,
            Overrides = (persisted.Overrides ?? []).Where(p => p.Value is not null).Take(64).ToDictionary(p => p.Key, p => p.Value.Clone(), StringComparer.Ordinal),
            ManualSlots = (persisted.ManualSlots ?? []).Take(64).ToList(),
            ExcludedSourceIds = (persisted.ExcludedSourceIds ?? []).Where(id => !string.IsNullOrWhiteSpace(id)).Distinct(StringComparer.Ordinal).Take(1024).ToList(),
            OmittedSourceIds = (persisted.OmittedSourceIds ?? []).Where(id => !string.IsNullOrWhiteSpace(id)).Distinct(StringComparer.Ordinal).Take(1024).ToList(),
            BoundMeetingId = string.IsNullOrWhiteSpace(persisted.BoundMeetingId) ? null : persisted.BoundMeetingId.Trim(),
            MaxTiles = Math.Clamp(persisted.MaxTiles, 1, 64),
            PinnedPeople = (persisted.PinnedPeople ?? []).Where(p => p is not null).Take(16).Select(p =>
            {
                var label = (p.Label ?? "").Trim();
                return new PinnedPerson
                {
                    Label = label.Length > 40 ? label[..40] : label,
                    DisplayName = (p.DisplayName ?? "").Trim()
                };
            }).ToList(),
            TileAspect = DynamicGalleryLayoutService.NormalizeAspectPreset(persisted.TileAspect),
            CustomAspectRatio = Math.Clamp(persisted.CustomAspectRatio, 0.25, 4),
            GutterPercent = Math.Clamp(persisted.GutterPercent, 0, 10),
            MarginPercent = Math.Clamp(persisted.MarginPercent, 0, 20),
            BorderShape = persisted.BorderShape is "rounded" ? "rounded" : "square",
            BorderColor = SceneRoutingService.NormalizeBorderColor(persisted.BorderColor),
            BorderThickness = Math.Clamp(persisted.BorderThickness, 0, 32),
            CornerRadius = Math.Clamp(persisted.CornerRadius, 0, 100),
            GlowColor = SceneRoutingService.NormalizeBorderColor(persisted.GlowColor),
            GlowSize = Math.Clamp(persisted.GlowSize, 0, 64),
            GlowIntensity = Math.Clamp(persisted.GlowIntensity, 0, 100),
            GlowSoftness = Math.Clamp(persisted.GlowSoftness, 0, 100),
            AnimateLayout = persisted.AnimateLayout,
            AnimationDurationMs = Math.Clamp(persisted.AnimationDurationMs, 100, 2000),
            NameEachTile = persisted.NameEachTile
        };

    public static SourceRoute FromPersisted(PersistedSceneRoute persisted)
    {
        var route = new SourceRoute
        {
            Graphic = persisted.Graphic,
            WorkspaceAuthored = persisted.WorkspaceAuthored,
            DisplayName = persisted.DisplayName, Visible = persisted.Visible, EditorLocked = persisted.EditorLocked,
            Id = persisted.Id,
            Mode = SceneRoutingService.ModeFromWire(persisted.Mode),
            AudioRole = SceneRoutingService.AudioRoleFromWire(persisted.AudioRole),
            ParticipantId = string.IsNullOrWhiteSpace(persisted.ParticipantId) ? null : persisted.ParticipantId,
            CaptureDeviceId = string.IsNullOrWhiteSpace(persisted.CaptureDeviceId) ? null : persisted.CaptureDeviceId,
            ShowInputSlotNumber = persisted.ShowInputSlotNumber,
            ProductionRoleId = string.IsNullOrWhiteSpace(persisted.ProductionRoleId) ? null : persisted.ProductionRoleId,
            FitMode = SceneRoutingService.NormalizeFitMode(persisted.FitMode),
            FitModeExplicit = persisted.FitModeExplicit,
            // Route borders were retired from the feeds (owner rule, 2026-07-31:
            // borders separate multiview tiles only, never composite into
            // program/preview) — stale persisted styles load as "none" so shell
            // previews match what the core actually renders.
            BorderStyle = "none",
            BorderColor = SceneRoutingService.NormalizeBorderColor(persisted.BorderColor),
            BorderThickness = Math.Clamp(persisted.BorderThickness, 0, 12),
            SourceScale = SceneRoutingService.NormalizeSourceScale(persisted.SourceScale),
            SourceOffsetX = SceneRoutingService.NormalizeSourceOffset(persisted.SourceOffsetX),
            SourceOffsetY = SceneRoutingService.NormalizeSourceOffset(persisted.SourceOffsetY),
            Opacity = double.IsFinite(persisted.Opacity) ? Math.Clamp(persisted.Opacity, 0, 1.0) : 1,
            ZIndex = Math.Max(0, persisted.ZIndex)
        };

        if (persisted is { RectX: not null, RectY: not null, RectWidth: not null, RectHeight: not null })
        {
            route.CanvasRect = new NormalizedCanvasRect
            {
                X = persisted.RectX.Value,
                Y = persisted.RectY.Value,
                Width = persisted.RectWidth.Value,
                Height = persisted.RectHeight.Value
            };
            route.CanvasRect.Clamp(route.WorkspaceAuthored ? .0001 : .08,route.WorkspaceAuthored ? .0001 : .08);
        }

        route.SourceFramingModified = SceneRoutingService.HasModifiedSourceFraming(
            route.FitMode,
            route.SourceScale,
            route.SourceOffsetX,
            route.SourceOffsetY);
        return route;
    }

    /// <summary>"Name copy", then "Name copy 2", "Name copy 3", ... (case-insensitive).</summary>
    public static string MakeUniqueSceneName(string baseName, IEnumerable<string> existingNames)
    {
        var taken = new HashSet<string>(existingNames, StringComparer.OrdinalIgnoreCase);
        if (!taken.Contains(baseName))
        {
            return baseName;
        }

        for (var suffix = 2; ; suffix++)
        {
            var candidate = $"{baseName} {suffix}";
            if (!taken.Contains(candidate))
            {
                return candidate;
            }
        }
    }
}
