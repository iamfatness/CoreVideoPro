using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.ViewModels;

public sealed partial class StudioViewModel
{
    private GraphicsCommandGateway? _graphicsCommands;
    private GraphicsWorkspaceSession? _graphicsWorkspace;
    private GraphicsWorkspaceLibrary? _graphicsLibrary;
    public (string Name, string Title) GraphicsSourceText(string sourceId, string fallback)
    {
        var participant = RoomVideoParticipants.FirstOrDefault(p => "zoom:" + p.Id == sourceId);
        var capture = CaptureDevices.FirstOrDefault(d => "capture:" + d.Id == sourceId);
        var name = ResolveSourceDisplayName(sourceId, participant?.Name ?? capture?.Name ?? fallback);
        var title = participant is null ? "" : string.IsNullOrWhiteSpace(participant.Title) ? participant.RoleLabel : participant.Title;
        var org = participant is null ? "" : string.IsNullOrWhiteSpace(participant.BreakoutRoomName) ? participant.RoleLabel : participant.BreakoutRoomName;
        // #1425: with no stored secondary line, a matched guest's line is the Mukana location (the name above is already the on-air name).
        (title, org) = Services.OnAirNames.DefaultTitleOrg(_nameBook, sourceId, title, org);
        var resolved = Services.SourceLowerThirdText.Resolve(_sourceSecondaryLines, sourceId, title, org);
        return (name, Services.SourceLowerThirdText.Preview(resolved.Title, resolved.Org));
    }
    public GraphicsAutomationConfiguration GraphicsAutomationConfiguration(IReadOnlyList<GraphicsAutomationRule> rules)
    {
        var texts=new Dictionary<string,GraphicsAutomationSourceText>(StringComparer.Ordinal);
        foreach(var source in GraphicsWorkspace.State?.Sources ?? []) {
            if(source.Identity is not { } identity || !source.VideoOn) continue;
            var text=GraphicsSourceText(identity.SourceId,source.DisplayName);
            // #1425: a non-capture name is the on-air name (typed, Mukana or cleaned Zoom) when it differs from the raw name; else null.
            var raw=RoomVideoParticipants.FirstOrDefault(p => "zoom:" + p.Id == identity.SourceId)?.Name ?? source.DisplayName;
            texts[identity.SourceId]=new() {Binding=identity,Name=identity.SourceId.StartsWith("capture:",StringComparison.Ordinal)||!string.Equals(text.Name,raw,StringComparison.Ordinal)?text.Name:null,Secondary=text.Title};
        }
        return new() {Rules=rules,SourceTexts=texts};
    }
    public GraphicsWorkspaceSession GraphicsWorkspace => _graphicsWorkspace ??= CreateGraphicsWorkspace();
    public GraphicsWorkspaceLibrary GraphicsLibrary => _graphicsLibrary ??= CreateGraphicsLibrary();
    private GraphicsColourSampler? _colourSampler;
    /// <summary>The colour fields' eyedropper over the core's colour-sample command (graphics styles slice 3).</summary>
    public IColourSampler ColourSampler => _colourSampler ??= new GraphicsColourSampler(() => _bridge.Running,
        (commands, cancellation) => _bridge.SyncAsync(commands, cancellationToken: cancellation));

    /// <summary>The show's graphics document: <c>%LOCALAPPDATA%\CoreVideoPro\graphics\default.json</c> (or COREVIDEO_GRAPHICS_DOCUMENT_PATH).</summary>
    private static string GraphicsDocumentPath => Environment.GetEnvironmentVariable("COREVIDEO_GRAPHICS_DOCUMENT_PATH") ?? CoreVideoAppData.PathOf("graphics", "default.json");

    private GraphicsWorkspaceLibrary CreateGraphicsLibrary()
    {
        var documentPath = GraphicsDocumentPath;
        // Every playlist removal, kind change and dangling shot layout reference is written to launch.log (owner bug 2026-11-30: a row vanished silently).
        var library = new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(documentPath), GraphicsWorkspace) { Log = LaunchLog.Write };
        // Graphics styles slice 1: the app default palette lives beside the show document and is
        // seeded once from the legacy brand kit (a never-edited kit seeds the stock look).
        library.UsePaletteDefaults(new GraphicsPaletteDefaultsStore(Path.Combine(Path.GetDirectoryName(Path.GetFullPath(documentPath))!, "palette-default.json")), () => {
            var kit = BrandKit; var stock = CoreVideoPro.WinUI.Models.ProductionCatalog.BrandKit;
            var unedited = string.Equals(kit.BrandColor, stock.BrandColor, StringComparison.OrdinalIgnoreCase) &&
                string.Equals(kit.AccentColor, stock.AccentColor, StringComparison.OrdinalIgnoreCase) &&
                string.Equals(kit.BackgroundColor, stock.BackgroundColor, StringComparison.OrdinalIgnoreCase);
            return GraphicsPaletteMigration.FromBrandKit(kit.BrandColor, kit.AccentColor, kit.BackgroundColor, unedited);
        });
        return library;
    }

    private GraphicsWorkspaceSession CreateGraphicsWorkspace()
    {
        var workspace = new GraphicsWorkspaceSession(InvokeGraphicsActionAsync, () => _bridge.LastSnapshot?.Graphics) { SlotsEnabled = true };
        // Seed the session from the latest snapshot: ObserveGraphicsState only feeds a
        // workspace that already exists, so a first access from Playout (no Design tab
        // opened yet) otherwise reads State == null for up to one snapshot tick and the
        // playlist install answers "Native graphics is unavailable" (owner, 2026-10-31).
        workspace.Observe(_bridge.LastSnapshot?.Graphics);
        return workspace;
    }

    /// <summary>Layout probes only: sees every graphics action id sent to the core (so a probe can prove a tie edit sent no trigger).</summary>
    internal Action<string>? GraphicsActionObserverForProbe { get; set; }

    public Task<NativeGraphicsOperationResult> InvokeGraphicsActionAsync(string action, string request,
        CancellationToken cancellationToken = default)
    {
        GraphicsActionObserverForProbe?.Invoke(action);
        return (_graphicsCommands ??= new GraphicsCommandGateway(_bridge)).InvokeAsync(action, request, cancellationToken);
    }

    /// <summary>Row thumbnail pixels (P2 Task 12) on the same gateway, so they share its cosmetic lane and yield to operator commands.</summary>
    public Task<NativeGraphicsThumbnailFetchResult> FetchGraphicsThumbnailsAsync(IReadOnlyList<string> keys,
        CancellationToken cancellationToken = default) =>
        (_graphicsCommands ??= new GraphicsCommandGateway(_bridge)).FetchThumbnailsAsync(keys, cancellationToken);
}
