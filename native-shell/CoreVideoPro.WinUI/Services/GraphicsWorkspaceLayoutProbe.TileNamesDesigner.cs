using System.Text.Json;
using System.Text.Json.Nodes;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Controls;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.Views;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

namespace CoreVideoPro.WinUI.Services;

/// <summary>W3 Task 3.7, probe check <c>tile-names-designer</c>: the operator's plain path "design the Tile names plate in the Designer" on the
/// compiled controls. Design tile names… (Manage) opens the Designer on the Full plate with a linked pair; the Compact plate tab switches and
/// keeps unsaved edits; Save to Tile names pins both plates and says so once; a plate without a name variable is refused with the reason and
/// pins nothing; the look editor shows "Start from a look", keeps the compact pin for a size change, and a picked look replaces the pair.
/// The probe host has no media core, so a stand-in core answers the template installs (<see cref="StudioViewModel.GraphicsDesignCoreForProbe"/>).
/// No native instance is created and Program is never addressed.</summary>
internal static partial class GraphicsWorkspaceLayoutProbe
{
    private const string TileProbeRow = "tile-names";

    /// <summary>The stand-in core: the catalog the probe observes, the News pack's two plates with their manifests and measured bytes, and
    /// every design version installed since.</summary>
    private sealed class TileDesignProbeCore
    {
        private static readonly JsonSerializerOptions Web = new(JsonSerializerDefaults.Web);
        public NativeGraphicsState State { get; private set; }
        public List<string> Actions { get; } = [];
        /// <summary>True: every install is refused, as a core with a full or failing library would (fix round 1, the refused path).</summary>
        public bool RefuseInstalls { get; set; }
        public TileDesignProbeCore(NativeGraphicsState catalog)
        {
            var pack = new NativeGraphicsTemplatePack { Id = "news-signal", Name = "News: Signal", Genre = "news" };
            NativeGraphicsTemplate Plate(string id, string variant, double height, long bytes) =>
                Template(Seed(id, "News tile name" + (variant == "compact" ? " (compact)" : ""), height), variant, bytes) with { Pack = pack, BuiltIn = true };
            State = catalog with { Templates = [.. catalog.Templates.Where(t => t.TemplateId is not ("news-signal-tile-name" or "news-signal-tile-name-compact")),
                Plate("news-signal-tile-name", "full", 84, 1_362_108), Plate("news-signal-tile-name-compact", "compact", 52, 614_332)] };
        }

        private static JsonElement Seed(string id, string name, double height)
        {
            var manifest = GraphicsDesignSeeds.Manifest("lower-third", id, 1, name);
            manifest["bounds"] = new JsonObject { ["width"] = 560, ["height"] = height };
            return JsonSerializer.SerializeToElement(manifest);
        }

        private static NativeGraphicsTemplate Template(JsonElement definition, string variant, long bytes) =>
            NativeGraphicsTemplateCatalogConverter.FromDocument(definition, NativeGraphicsScratch.From(definition).Hash, "", Web,
                new NativeGraphicsTemplate { TileName = variant, PlateAdmissionBytes = bytes, Family = "lower-third" }) with { BodyFromPin = false, Definition = definition.Clone() };

        public Task<NativeGraphicsOperationResult> InvokeAsync(string action, string body, CancellationToken cancellation)
        {
            Actions.Add(action);
            var input = JsonDocument.Parse(body).RootElement.Clone();
            var requestId = input.TryGetProperty("requestId", out var r) ? r.GetString() ?? "" : "";
            switch (action)
            {
                case "graphics.template.install": {
                    if (RefuseInstalls) return Done(requestId, false, "template-import-busy"); // a real core code (the registry is busy)
                    var definition = JsonDocument.Parse(input.GetProperty("manifest").GetString()!).RootElement.Clone();
                    var variant = definition.TryGetProperty("metadata", out var m) && m.TryGetProperty("tileName", out var t) ? t.GetString() ?? "" : "";
                    var installed = Template(definition, variant, variant == "compact" ? 500_000 : variant == "full" ? 1_200_000 : 0);
                    State = State with { Templates = [.. State.Templates.Where(x => !(x.TemplateId == installed.TemplateId && x.TemplateVersion == installed.TemplateVersion)), installed],
                        TemplateInstalls = [.. State.TemplateInstalls, new() { RequestId = requestId, State = "installed" }] };
                    return Done(requestId, true, "template-install-queued");
                }
                case "graphics.template.remove": {
                    var id = input.GetProperty("templateId").GetString()!; var version = input.GetProperty("templateVersion").GetInt32();
                    if (!GraphicsDesignIds.IsDesignTemplateId(id)) return Done(requestId, false, "template-built-in");
                    State = State with { Templates = State.Templates.Where(x => !(x.TemplateId == id && x.TemplateVersion == version)).ToArray() };
                    return Done(requestId, true, "template-removed");
                }
            }
            return Done(requestId, true, "accepted");
        }
        private static Task<NativeGraphicsOperationResult> Done(string requestId, bool accepted, string reason) =>
            Task.FromResult(new NativeGraphicsOperationResult { RequestId = requestId, Accepted = accepted, Reason = reason });
    }

    private static async Task CheckTileNamesDesignerAsync(OverlaysPage page, StudioViewModel studio, List<string> checks, string directory)
    {
        var advanced = studio.GraphicsDesignAdvanced; var mode = studio.GraphicsMode;
        var width = page.Width; var height = page.Height;
        var library = studio.GraphicsLibrary; var session = studio.GraphicsWorkspace;
        await library.LoadAsync();
        var playlistBefore = library.Document.Playlist.ToArray(); var designsBefore = library.Document.Designs.ToArray();
        var stateBefore = session.State!;
        var core = new TileDesignProbeCore(stateBefore);
        studio.GraphicsDesignCoreForProbe = (core.InvokeAsync, () => core.State);
        session.Observe(core.State);
        static double Luminance(Windows.UI.Color c) { static double F(byte v) { var x = v / 255.0; return x <= 0.03928 ? x / 12.92 : Math.Pow((x + 0.055) / 1.055, 2.4); } return 0.2126 * F(c.R) + 0.7152 * F(c.G) + 0.0722 * F(c.B); }
        static double Contrast(Brush a, Brush b) { var (x, y) = (Luminance(((SolidColorBrush)a).Color), Luminance(((SolidColorBrush)b).Color)); if (x < y) (x, y) = (y, x); return (x + 0.05) / (y + 0.05); }
        static Button ById(DependencyObject root, string id) => Descendants(root).OfType<Button>().Single(b => AutomationProperties.GetAutomationId(b) == id);
        GraphicsPlaylistRow Row() => library.Document.Playlist.Single(r => r.Id == TileProbeRow);
        GraphicsDesign[] Linked() => library.Document.Designs.Where(d => d.TileName is not null).ToArray();
        GraphicsDesign Variant(string v) => Linked().Single(d => d.TileName!.Variant == v);
        var sizes = new[] { (1320d, 640d, "1360x768"), (1560d, 772d, "1600x900"), (1840d, 820d, "1080p") };
        try {
            studio.GraphicsDesignAdvanced = false;
            var tileRow = new GraphicsPlaylistRow { Id = TileProbeRow, Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names", TemplateId = "news-signal-tile-name", TemplateVersion = 1, Slot = GraphicsSlots.TileNames };
            Require(await library.SavePlaylistAsync([.. playlistBefore.Where(r => r.Kind != GraphicsPlaylistRow.TileNames), tileRow]), "The probe Tile names row was not saved: " + library.Status);
            // The row menu offers Design tile names… (enabled, UI only) next to Edit design… (the look editor).
            var menu = GraphicsRowMenuBuilder.BuildItems(Row(), false, false, false);
            Require(menu.SingleOrDefault(i => i.ActionId == GraphicsRowMenuBuilder.DesignTileNames) is { Enabled: true, Text: "Design tile names…" }, "The Tile names row menu has no enabled Design tile names… item");
            Require(!ContextMenuSafety.Violations(menu).Any(), "The Tile names row menu breaks the menu safety rules: " + string.Join(", ", ContextMenuSafety.Violations(menu)));

            studio.GraphicsMode = StudioViewModel.GraphicsModeManage; await Task.Delay(80); page.UpdateLayout();
            var manage = Descendants(page).OfType<GraphicsPlayoutControl>().Single();
            // 0. Fix round 1 (review I1): the row menu's Design tile names… from the Studio tab (the rail). A refused open stays on Studio and
            // says why on the row's status line and the graphics status every rail mirrors; an open that succeeds then moves to Graphics.
            var designItem = menu.Single(i => i.ActionId == GraphicsRowMenuBuilder.DesignTileNames);
            core.RefuseInstalls = true;
            studio.ActiveTab = CoreVideoPro.WinUI.Models.StudioTab.Studio;
            await manage.RunRowMenuForProbeAsync(TileProbeRow, designItem); await Task.Delay(80);
            Require(studio.ActiveTab == CoreVideoPro.WinUI.Models.StudioTab.Studio && !studio.GraphicsDesignerOpen && studio.IsGraphicsManageMode,
                $"A refused Design tile names… moved the operator (tab {studio.ActiveTab}, designer {studio.GraphicsDesignerOpen}, mode {studio.GraphicsMode})");
            var refusedWith = studio.CommandStatus;
            Require(refusedWith == GraphicsInstallReasons.Busy && manage.StatusForProbe == refusedWith && studio.GraphicsPlayoutStatus == refusedWith,
                $"The refusal is not on the visible status lines (row '{manage.StatusForProbe}', graphics '{studio.GraphicsPlayoutStatus}', command '{refusedWith}')");
            Require(Linked().Length == 0 && Row().TileCompact is null, "A refused open left designs or a pin behind");
            checks.Add($"tile-names-designer-refusal-stays: a refused Design tile names… from the Studio tab stays on Studio and shows \"{refusedWith}\" on the row and graphics status lines");
            core.RefuseInstalls = false;
            await manage.RunRowMenuForProbeAsync(TileProbeRow, designItem);
            await Eventually(() => studio.ActiveTab == CoreVideoPro.WinUI.Models.StudioTab.Overlays && studio.GraphicsDesignerOpen && studio.TileNamesDesignVariant == "full" && Linked().Length == 2, () =>
                $"Design tile names… from the Studio tab did not open the Full plate on Graphics (tab {studio.ActiveTab}, designer {studio.GraphicsDesignerOpen}, variant {studio.TileNamesDesignVariant}, linked {Linked().Length})");
            studio.GraphicsDesignerOpen = false; studio.GraphicsMode = StudioViewModel.GraphicsModeManage; await Task.Delay(80); page.UpdateLayout();

            // 1. Design tile names… in Manage opens the Designer on the Full plate (the linked pair from step 0, 2 designs).
            await manage.RevealAsync(TileProbeRow); await Task.Delay(120); page.UpdateLayout();
            await Eventually(() => Descendants(manage).OfType<Button>().Any(b => AutomationProperties.GetAutomationId(b) == "TileNamesDesignButton" && VisibleInTree(b) && b.ActualHeight > 0), "Manage shows no Design tile names… button for the Tile names row");
            var entry = ById(manage, "TileNamesDesignButton");
            Require(entry.Content as string == "Design tile names…", $"The Manage entry reads '{entry.Content}'");
            await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, "tile-names-designer-manage-entry.png"));
            Invoke(entry);
            var designer = Descendants(page).OfType<GraphicsDesignerControl>().Single();
            await Eventually(() => studio.GraphicsDesignerOpen && designer.Visibility == Visibility.Visible && studio.TileNamesDesignVariant == "full" && Linked().Length == 2, () =>
                $"Design tile names… did not open the Full plate (open={studio.GraphicsDesignerOpen}, variant={studio.TileNamesDesignVariant}, linked={Linked().Length}, status='{library.Status}')");
            await Task.Delay(120); designer.UpdateLayout();
            var full = Variant("full"); var compact = Variant("compact");
            Require(full.TileName!.PartnerDesignId == compact.DesignId && compact.TileName!.PartnerDesignId == full.DesignId, "The two designs are not linked to each other");
            Require(Row().TemplateId == "news-signal-tile-name" && Row().TileCompact is null && Linked().Length == 2, "Opening the plates changed the row or made a second pair");
            var fullTab = ById(designer, "DesignerTileVariantFull"); var compactTab = ById(designer, "DesignerTileVariantCompact"); var saveTile = ById(designer, "DesignerSaveToTileNames");
            Require(VisibleInTree(fullTab) && AutomationProperties.GetItemStatus(fullTab) == "Selected" && AutomationProperties.GetItemStatus(compactTab) == "", "The Designer did not open with the Full plate tab selected");
            Require(saveTile.Content as string == "Save to Tile names" && VisibleInTree(saveTile), "The Designer's save action does not read Save to Tile names");
            Require(Descendants(designer).OfType<Button>().Where(b => AutomationProperties.GetName(b) is "Save design" or "Save to playlist" or "Use for Zoom lower thirds").All(b => !VisibleInTree(b)),
                "A Tile names plate still offers Save, Save to playlist or Use for Zoom lower thirds");
            var status = Descendants(designer).OfType<TextBlock>().Single(t => AutomationProperties.GetName(t) == "Design status");
            async Task ShootAll(string name)
            {
                foreach (var (w, h, suffix) in sizes)
                {
                    page.Width = w; page.Height = h; await Task.Delay(120); page.UpdateLayout(); designer.UpdateLayout();
                    foreach (var button in new[] { fullTab, compactTab, saveTile, Button(designer, "Undo") })
                    {
                        var at = button.TransformToVisual(designer).TransformPoint(new(0, 0));
                        Require(button.ActualHeight > 0 && at.X >= -1 && at.Y >= -1 && at.X + button.ActualWidth <= designer.ActualWidth + 1 && at.Y + button.ActualHeight <= designer.ActualHeight + 1,
                            $"{AutomationProperties.GetName(button)} is clipped or outside the Designer at {suffix} ({at.X:0},{at.Y:0} {button.ActualWidth:0}x{button.ActualHeight:0} in {designer.ActualWidth:0}x{designer.ActualHeight:0})");
                    }
                    foreach (var tab in new[] { fullTab, compactTab })
                        Require(Contrast(tab.Foreground, tab.Background) >= 4.5, $"{AutomationProperties.GetName(tab)} text is {Contrast(tab.Foreground, tab.Background):F2}:1 at {suffix}, below 4.5:1");
                    Require(status.ActualWidth >= 160, $"The Designer status line is only {status.ActualWidth:0} px wide at {suffix}");
                    await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, $"{name}-{suffix}.png"));
                }
            }
            await ShootAll("tile-names-designer-full");

            // 2. The Compact plate tab opens the compact design.
            Invoke(compactTab);
            await Eventually(() => session.Draft?.TemplateId == compact.TemplateId && studio.TileNamesDesignVariant == "compact" && AutomationProperties.GetItemStatus(compactTab) == "Selected", () =>
                $"The Compact plate tab did not open the compact design (draft {session.Draft?.TemplateId}, variant {studio.TileNamesDesignVariant})");
            // 3. An unsaved compact edit (a layer colour) survives a trip to the Full plate and back.
            Require(session.EditTemplateSynced(s => GraphicsDesignerModel.SetColour(s, "plate", "fill", "#2A6FDB")).Length == 0, "The probe could not recolour the compact plate");
            Require(session.Draft?.Scratch is not null, "The colour edit left no unsaved change");
            Invoke(fullTab);
            await Eventually(() => session.Draft?.TemplateId == full.TemplateId && AutomationProperties.GetItemStatus(fullTab) == "Selected", "The Full plate tab did not open the full design");
            Invoke(compactTab);
            await Eventually(() => session.Draft?.TemplateId == compact.TemplateId && session.Draft?.Scratch is not null, () => $"The compact edit was lost on the way back (scratch {(session.Draft?.Scratch is null ? "null" : "kept")})");
            Require(session.TemplateDocument!.Manifest.Contains("#2A6FDB", StringComparison.OrdinalIgnoreCase), "The compact plate's colour edit is not in the draft after switching back");
            await ShootAll("tile-names-designer-compact");

            // 4. Save to Tile names pins both plates and says so once (no intermediate status text).
            var said = new List<string>();
            var token = status.RegisterPropertyChangedCallback(TextBlock.TextProperty, (_, _) => said.Add(status.Text));
            Invoke(saveTile);
            await Eventually(() => Row().TileCompact is not null && GraphicsDesignIds.IsDesignTemplateId(Row().TemplateId) && said.Count > 0, () =>
                $"Save to Tile names did not pin the plates (row {Row().TemplateId}, compact {Row().TileCompact?.TemplateId}, status '{status.Text}')");
            await Task.Delay(200);
            status.UnregisterPropertyChangedCallback(TextBlock.TextProperty, token);
            var savedFull = Variant("full"); var savedCompact = Variant("compact");
            Require(Row().TemplateId == savedFull.TemplateId && Row().TemplateVersion == savedFull.TemplateVersion, $"The row pins {Row().TemplateId}@{Row().TemplateVersion}, not the full design");
            Require(Row().TileCompact == new GraphicsTemplateRef(savedCompact.TemplateId, savedCompact.TemplateVersion) && savedCompact.TemplateVersion == 2, $"The row's compact pin is {Row().TileCompact}, not compact v2");
            Require(status.Text == GraphicsTileNamesDesigns.SavedNotOnAir, $"The status after Save to Tile names reads '{status.Text}'");
            Require(said.Count == 1, "The status line flickered during Save to Tile names: " + string.Join(" | ", said));

            // 5. A plate without a name variable is refused with the reason; the row's pins are unchanged.
            var pinned = Row();
            // The operator renames the name variable (Variables panel); the editor keeps a required variable on its layer, so a plain remove
            // is refused there. Either way the plate no longer has a variable called name.
            var removed = session.EditTemplateSynced(s => GraphicsTemplateEditor.RenameField(s, "name", "person"));
            Require(removed.Length == 0, "The probe could not rename the name variable: " + removed);
            said.Clear();
            token = status.RegisterPropertyChangedCallback(TextBlock.TextProperty, (_, _) => said.Add(status.Text));
            Invoke(saveTile);
            await Eventually(() => said.Count > 0 && saveTile.IsEnabled, () => $"Save to Tile names gave no answer for a plate without a name (status '{status.Text}')");
            await Task.Delay(200);
            status.UnregisterPropertyChangedCallback(TextBlock.TextProperty, token);
            Require(status.Text.StartsWith("Tile names: the plate needs a text variable called name", StringComparison.Ordinal), $"The refusal reads '{status.Text}'");
            Require(said.Count == 1, "The status line flickered during the refused save: " + string.Join(" | ", said));
            Require(Row() == pinned, "A refused save changed the row's pins");
            await ShootAll("tile-names-designer-refusal");
            session.Undo(); await Task.Delay(80);

            // 6. The look editor: "Start from a look" with the note; a size change keeps the compact pin; a picked look replaces the pair.
            studio.OpenGraphicInDesign(TileProbeRow);
            var builder = Descendants(page).OfType<GraphicsBuilderControl>().Single();
            await Eventually(() => builder.Visibility == Visibility.Visible && Descendants(builder).OfType<TextBlock>().Any(t => t.Text == "Edit tile names" && t.ActualHeight > 0) && session.Draft?.TemplateId == savedFull.TemplateId,
                () => $"Edit on the designed Tile names row did not open the look editor on the full design (draft {session.Draft?.TemplateId})");
            await Task.Delay(120); page.UpdateLayout();
            Require(Descendants(builder).OfType<TextBlock>().Any(t => AutomationProperties.GetName(t) == "Start from a look" && t.Text == "START FROM A LOOK" && VisibleInTree(t)), "The looks heading does not read Start from a look");
            var note = Descendants(builder).OfType<TextBlock>().Single(t => t.Tag as string == "tile-names-start-from-look-note");
            Require(note.Text == GraphicsTileNamesLook.StartFromLookNote && VisibleInTree(note) && note.ActualHeight > 0, "The look editor does not show the Start from a look note on a designed row");
            Require(Descendants(builder).OfType<Button>().Any(b => AutomationProperties.GetAutomationId(b) == "BuilderTileNamesDesignButton" && VisibleInTree(b) && b.ActualHeight > 0), "The look editor has no Design tile names… button");
            var form = Descendants(builder).OfType<ScrollViewer>().Single(scroll => scroll.Content is StackPanel && Descendants(scroll).OfType<TextBox>().Any(box => box.Header?.ToString() == "Names list (optional)"));
            foreach (var (w, h, suffix) in new[] { sizes[0], sizes[2] })
            {
                page.Width = w; page.Height = h; await Task.Delay(120); page.UpdateLayout();
                var at = note.TransformToVisual(page).TransformPoint(new(0, 0));
                Require(at.X >= 0 && at.X + note.ActualWidth <= page.ActualWidth + 1, $"The Start from a look note is clipped at {suffix}");
                await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, $"tile-names-look-editor-start-from-a-look-{suffix}.png"));
            }
            new Microsoft.UI.Xaml.Automation.Peers.ToggleButtonAutomationPeer(Descendants(form).OfType<Microsoft.UI.Xaml.Controls.Primitives.ToggleButton>().Single(b => b.Content?.ToString() == "L" && VisibleInTree(b))).Toggle();
            await Eventually(() => session.Draft?.Placement is { Scale: 1.15 }, "Size L did not resize the plate");
            Invoke(Descendants(builder).OfType<Button>().Single(b => b.Content?.ToString() == "Save changes"));
            await Eventually(() => Row().Placement is { Scale: 1.15 }, () => "The size change was not saved: " + library.Status);
            Require(Row().TileCompact == new GraphicsTemplateRef(savedCompact.TemplateId, savedCompact.TemplateVersion) && Row().TemplateId == savedFull.TemplateId,
                $"A size change in the look editor dropped the designed pair (row {Row().TemplateId}, compact {Row().TileCompact})");
            var news = Descendants(builder).OfType<GraphicsTemplateCard>().Single(c => c.Template.TemplateId == "news-signal-tile-name" && VisibleInTree(c));
            Invoke(FindAncestor<Button>(news)!);
            await Eventually(() => session.Template?.TemplateId == "news-signal-tile-name", "Picking the News look did not load it");
            Require(VisibleInTree(note), "The Start from a look note disappeared before the pick was saved");
            Invoke(Descendants(builder).OfType<Button>().Single(b => b.Content?.ToString() == "Save changes"));
            await Eventually(() => Row().TemplateId == "news-signal-tile-name", () => "The picked look was not saved: " + library.Status);
            Require(Row().TileCompact is null && Row().Kind == GraphicsPlaylistRow.TileNames && Row().Placement is { Scale: 1.15 }, $"Start from a look left compact {Row().TileCompact} or lost the row's size");
            Require(Linked().Length == 2, "Start from a look removed the designs; they must stay under Your designs");
            await Eventually(() => !VisibleInTree(note), "The Start from a look note stayed after the row left its designed plates");
            Require(core.Actions.All(a => a is "graphics.template.install" or "graphics.template.remove" or "graphics.template.list"), "The Tile names designer sent something other than template install, remove or list (nothing may address an instance or Program): " + string.Join(",", core.Actions.Distinct()));
            Require(session.State?.Instances.Count == 0, "The Tile names designer created native instances.");
            checks.Add("tile-names-designer: Design tile names… (Manage, row menu) opens the Designer on the Full plate with 2 linked designs; Compact plate switches and keeps an unsaved colour edit across a round trip; "
                + "Save to Tile names pins full v1 + compact v2 and reads 'Saved. Tile names use the new design now.' with one status change; a plate without name is refused with the reason, one status change, pins unchanged; "
                + "the look editor reads Start from a look with the note, a size change keeps the compact pin and a picked look clears it; tabs, Save to Tile names and Undo fit at 1360x768, 1600x900 and 1080p with tab text >= 4.5:1");
        } finally {
            studio.GraphicsDesignerOpen = false;
            await library.SavePlaylistAsync(playlistBefore);
            await library.SaveDesignsAsync(designsBefore, "Probe designs restored.");
            studio.GraphicsDesignCoreForProbe = null;
            session.Observe(stateBefore);
            if (Descendants(page).OfType<GraphicsBuilderControl>().Single() is var b && Descendants(b).OfType<Button>().FirstOrDefault(x => x.Content?.ToString() == "New graphic") is { } fresh) Invoke(fresh);
            page.Width = width; page.Height = height;
            studio.GraphicsDesignAdvanced = advanced; studio.GraphicsMode = mode;
        }
    }
}
