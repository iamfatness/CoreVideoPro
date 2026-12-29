using System.Diagnostics;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Controls;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.Views;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation.Peers;
using Microsoft.UI.Xaml.Automation.Provider;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Windows.Graphics;

namespace CoreVideoPro.WinUI.Services;

// Compiled operator controls at the usable 1080p shell content budget. No core,
// camera, meeting or production preference store. Swapchain video is not sampled.
internal static partial class GraphicsWorkspaceLayoutProbe
{
    internal static async Task CheckAsync(Window window, List<string> checks, string directory)
    {
        var previousPath = Environment.GetEnvironmentVariable("COREVIDEO_GRAPHICS_DOCUMENT_PATH");
        Environment.SetEnvironmentVariable("COREVIDEO_GRAPHICS_DOCUMENT_PATH", Path.Combine(directory, "isolated-graphics-" + Guid.NewGuid().ToString("N") + ".json"));
        // P5 Task 7: the graphics image folder is isolated too (imports stage images there), restored in finally.
        var previousAssetRoot = Environment.GetEnvironmentVariable("COREVIDEO_GRAPHICS_ASSET_ROOT");
        Environment.SetEnvironmentVariable("COREVIDEO_GRAPHICS_ASSET_ROOT", Path.Combine(directory, "isolated-graphics-assets-" + Guid.NewGuid().ToString("N")));
        try {
            await using var studio = new StudioViewModel(StudioStartupBootstrap.Create(new InMemoryProductionOutputPreferencesStore(), CoreVideoPro.Licensing.LaunchLicence.NotEnforced, startInteractiveServices: false));
            var page = new OverlaysPage { ViewModel = studio, RequestedTheme = ElementTheme.Dark };
            window.Content = page;
            window.AppWindow.MoveAndResize(new RectInt32(-20000, -20000, 1920, 1080));
            window.AppWindow.Show(false);
            await Eventually(() => page.IsLoaded);
            if (Environment.GetEnvironmentVariable("COREVIDEO_GRAPHICS_SPORTS_LAYOUT_ONLY") == "1") {
                var dialog = new GraphicsDesignStartDialog(studio) { XamlRoot = page.XamlRoot };
                _ = dialog.ShowAsync();
                await Eventually(() => dialog.IsLoaded);
                Descendants(dialog).OfType<Microsoft.UI.Xaml.Controls.Primitives.ToggleButton>().Single(b => b.Tag as string == "scoreboard").IsChecked = true;
                var sport = Descendants(dialog).OfType<ComboBox>().Single(b => b.Header as string == "Sport");
                sport.SelectedItem = "Hockey";
                var length = Descendants(dialog).OfType<TextBox>().Single(b => b.Header as string == "Period length (m:ss)");
                Require(length.Text == "20:00", "Hockey starter did not offer a 20-minute period");
                length.Text = "8:99";
                await Eventually(() => !dialog.IsPrimaryButtonEnabled, "Invalid clock length could be submitted");
                length.Text = "8:00";
                await Eventually(() => dialog.IsPrimaryButtonEnabled, "Could not set a custom period");
                dialog.UpdateLayout();
                await ReviewImageWriter.SaveAsync(dialog, Path.Combine(directory, "new-scoreboard.png"));
                dialog.Hide();
                checks.Add("Selected Hockey, rejected an invalid time, and entered a custom period in New design.");
                return;
            }
            if (Environment.GetEnvironmentVariable("COREVIDEO_GRAPHICS_REHEARSAL_LAYOUT_ONLY") == "1") {
                await studio.GraphicsLibrary.LoadAsync();
                studio.GraphicsWorkspace.Observe(new() { CoreEpoch = "rehearsal-layout", SchemaVersion = 1 });
                await CheckOperatorTitleAsync(page, studio, checks, directory);
                await CheckQuestionCardAsync(page, studio, checks, directory);
                return;
            }
            // Task 5: Manage is the default mode (the playlist with its inspector); the On Air strip left this tab for the Studio rail.
            // The workspace stays in the tree (exactly one) with Visibility toggled.
            Require(studio.IsGraphicsManageMode && Descendants(page).OfType<GraphicsPlayoutControl>().Single() is { Visibility: Visibility.Visible, Mode: GraphicsPlayoutMode.Manage }, "Graphics did not open in Manage mode");
            Require(!Descendants(page).OfType<GraphicsOnAirStripControl>().Any(), "The On Air strip is still on the Graphics tab");
            Require(Descendants(page).OfType<GraphicsWorkspaceControl>().Single().Visibility == Visibility.Collapsed, "Design workspace is visible in Manage mode");
            // P1 Task 11: Browser overlays (DSK) and Captions are Web page and Caption rows; the interim expander is gone.
            Require(!Descendants(page).OfType<Expander>().Any(e => e.Name == "InterimOverlaysExpander"), "The interim Browser overlays and captions expander is still on the Graphics tab");
            var manageControl = Descendants(page).OfType<GraphicsPlayoutControl>().Single();
            var webButton = Button(page, "＋ Web page"); var captionButton = Button(page, "＋ Caption");
            Require(webButton.Visibility == Visibility.Visible && captionButton.Visibility == Visibility.Visible, "Manage lost the Add web page / Add caption controls");
            Require(webButton.Flyout is Flyout, "The Add web page button has no flyout (Add overlay from URL lives there)");
            var rowsBeforeCaption = studio.GraphicsPlayout.Playlist.ToArray();
            await Task.Delay(100); // the library finished loading; Add is disabled while it saves
            Invoke(captionButton); await Eventually(() => studio.GraphicsPlayout.Playlist.Any(r => r.Kind == GraphicsPlaylistRow.Caption)); await Task.Delay(120); page.UpdateLayout();
            var captionRow = studio.GraphicsPlayout.Playlist.Single(r => r.Kind == GraphicsPlaylistRow.Caption);
            Require(Descendants(manageControl).OfType<TextBlock>().Any(t => t.Text == "Caption") && Descendants(manageControl).OfType<TextBox>().Any(t => Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(t) == "Caption text"),
                "The Caption row or its Caption text field did not appear in Manage");
            Require(!captionButton.IsEnabled, "A second Caption row can be added");
            await studio.GraphicsLibrary.SavePlaylistAsync(rowsBeforeCaption); await Task.Delay(120);
            checks.Add($"web-page-and-caption-rows-in-manage: the interim expander is gone; Manage adds a Web page (flyout with Add from URL) or the Caption row ('{captionRow.Id}' shows Caption text and Speaker) and only one Caption row can exist");
            // qa-and-crawl-add-in-manage (Task 8.3): Manage offers "＋ Q&A question" (always, one per show) and "＋ Data crawl…" beside the other Add
            // buttons, inside the header. With no core there is no lower third to put the Q&A row on, so the press is refused out loud; with a Q&A
            // row already in the show the button is off and says why. (The acceptance probe adds the row on a real core; Data crawl… opens a
            // file picker, which no headless probe may press.)
            {
                var qaButton = Button(page, "Add Q&A question"); var crawlButton = Button(page, "Add data crawl");
                Require(qaButton.Visibility == Visibility.Visible && qaButton.Content as string == GraphicsManageAdd.QuestionLabel && qaButton.IsEnabled, "Manage does not offer an enabled ＋ Q&A question");
                Require(crawlButton.Visibility == Visibility.Visible && crawlButton.Content as string == GraphicsManageAdd.CrawlLabel && crawlButton.IsEnabled, "Manage does not offer an enabled ＋ Data crawl…");
                Require(ToolTipService.GetToolTip(crawlButton) as string == GraphicsManageAdd.CrawlTip, "＋ Data crawl… does not say what it opens");
                void CheckHeaderFit()
                {
                    // The left column excludes the 300 px inspector and 12 px gap.
                    var leftColumn = manageControl.ActualWidth - 312;
                    foreach (var add in Descendants(manageControl).OfType<Button>().Where(b =>
                        b.Content is string text && (text.StartsWith('＋') || text == "Social review…") &&
                        b.Visibility == Visibility.Visible))
                    {
                        var at = add.TransformToVisual(manageControl).TransformPoint(new(0, 0));
                        Require(at.X >= -1 && at.X + add.ActualWidth <= leftColumn + 1,
                            $"'{add.Content}' leaves the Manage header (x {at.X:F0}..{at.X + add.ActualWidth:F0} of {leftColumn:F0})");
                    }
                }
                CheckHeaderFit();
                // Pin the CI's compact logical width independently of the host display DPI.
                var previousMaxWidth = manageControl.MaxWidth;
                manageControl.MaxWidth = Math.Min(1028, previousMaxWidth);
                try
                {
                    page.UpdateLayout();
                    await ReviewImageWriter.SaveAsync(manageControl, Path.Combine(directory, "graphics-manage-compact-header.png"));
                    CheckHeaderFit();
                }
                finally
                {
                    manageControl.MaxWidth = previousMaxWidth;
                    page.UpdateLayout();
                }
                var rowsBeforeQa = studio.GraphicsPlayout.Playlist.ToArray();
                Invoke(qaButton);
                await Eventually(() => manageControl.StatusForProbe.Length > 0, "＋ Q&A question with no core said nothing");
                var noCore = manageControl.StatusForProbe;
                Require(noCore.Contains("lower-third template") && studio.GraphicsPlayout.Playlist.Count == rowsBeforeQa.Length, $"＋ Q&A question with no core did not refuse out loud: '{noCore}'");
                var qaRow = new GraphicsPlaylistRow { Id = "qa-question", Kind = GraphicsPlaylistRow.Title, Name = "Q&A question", Feed = GraphicsPlaylistRow.QuestionFeed };
                Require(await studio.GraphicsLibrary.SavePlaylistAsync([.. rowsBeforeQa, qaRow]), "The Q&A row could not be stored: " + studio.GraphicsLibrary.Status);
                await Eventually(() => !qaButton.IsEnabled, "＋ Q&A question stays enabled while the show has its Q&A row");
                Require(ToolTipService.GetToolTip(qaButton) as string == GraphicsManageAdd.QuestionExists, "The disabled ＋ Q&A question does not say why");
                await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, "graphics-manage-add-qa-crawl.png"));
                manageControl.MaxWidth = Math.Min(1028, previousMaxWidth);
                try
                {
                    page.UpdateLayout();
                    await ReviewImageWriter.SaveAsync(manageControl, Path.Combine(directory, "graphics-manage-compact.png"));
                }
                finally
                {
                    manageControl.MaxWidth = previousMaxWidth;
                    page.UpdateLayout();
                }
                await studio.GraphicsLibrary.SavePlaylistAsync(rowsBeforeQa); await Task.Delay(120);
                checks.Add($"qa-and-crawl-add-in-manage: Manage offers ＋ Q&A question and ＋ Data crawl… inside its header; with no core ＋ Q&A question refuses out loud ('{noCore}'), and with a Q&A row in the show it is off with the reason");
            }
            // manage-row-shows-core-thumbnail (P2 Task 10): Manage rows carry the same 64x36 thumbnail between the F-key badge and the name.
            {
                var fixture = new GraphicsThumbnailProbeFixture(studio);
                var thRows = new[]
                {
                    new GraphicsPlaylistRow { Id = "guest", Kind = GraphicsPlaylistRow.Guest, Name = "Guest name", Hotkey = "F1", FollowSources = true, TemplateId = "compact-solid", TemplateVersion = 1 },
                    new GraphicsPlaylistRow { Id = "headline", Kind = GraphicsPlaylistRow.Title, Name = "Show headline", Hotkey = "F2", TemplateId = "centered-title", TemplateVersion = 1,
                        Fields = new Dictionary<string, System.Text.Json.JsonElement>(StringComparer.Ordinal) { ["heading"] = System.Text.Json.JsonSerializer.SerializeToElement("Tonight on the show") } },
                    new GraphicsPlaylistRow { Id = "sponsor", Kind = GraphicsPlaylistRow.Sponsor, Name = "Sponsor card", Hotkey = "F3" },
                    captionRow,
                };
                NativeGraphicsState thState = new()
                {
                    CoreEpoch = "manage-thumbs", SchemaVersion = 1,
                    Templates = [
                        new NativeGraphicsTemplate { TemplateId = "compact-solid", TemplateVersion = 1, Name = "Compact solid", Family = "lower-third", Runtime = "compatibility", ManifestHash = "compact-solid" },
                        new NativeGraphicsTemplate { TemplateId = "centered-title", TemplateVersion = 1, Name = "Centered title", Family = "title", Runtime = "declarative", ManifestHash = "centered-title",
                            Fields = [new NativeGraphicsTemplateField { Id = "heading", Type = "string" }] }],
                };
                fixture.Pending(thState);
                Require(await studio.GraphicsLibrary.SavePlaylistAsync(thRows), "Manage thumbnail rows could not be stored: " + studio.GraphicsLibrary.Status);
                fixture.Thumbnails.Observe(thState);
                await fixture.Thumbnails.WhenIdleAsync();
                await Task.Delay(150); page.UpdateLayout();
                Image? ImageOf(string rowId) => manageControl.RowCardForProbe(rowId) is { } card ? Descendants(card).OfType<Image>().FirstOrDefault(i => i.Tag as string == "row-thumbnail") : null;
                var guestImageBefore = ImageOf("guest");
                var buildsBefore = manageControl.CardBuildsForProbe;
                Require(guestImageBefore is not null && guestImageBefore.Source is null, "Manage Guest row has no empty thumbnail before the core publishes");
                fixture.Thumbnails.Observe(fixture.Publish(thState));
                // Each row's thumbnail is fetched and decoded on its own, so the rows fill in any order: wait for both before measuring
                // (the probe used to wait for Guest only and read the declarative row a frame too early, review round 2).
                await Eventually(() => ImageOf("guest")?.Source is not null, "The Manage Guest row never showed its thumbnail");
                await Eventually(() => ImageOf("headline")?.Source is not null, "The Manage declarative row shows no thumbnail");
                page.UpdateLayout();
                var guestImage = ImageOf("guest")!;
                var host = Descendants(manageControl.RowCardForProbe("guest")!).OfType<FrameworkElement>().First(e => e.Tag as string == "row-thumbnail-host");
                Require(Math.Abs(host.ActualWidth - 64) < .5 && Math.Abs(host.ActualHeight - 36) < .5, $"The Manage thumbnail box is {host.ActualWidth:F1}x{host.ActualHeight:F1}, expected 64x36");
                Require(ReferenceEquals(guestImage, guestImageBefore) && manageControl.CardBuildsForProbe == buildsBefore, "Publishing a thumbnail rebuilt a Manage row card or its Image");
                Require(ImageOf("headline")?.Source is not null, "The Manage declarative row shows no thumbnail");
                Require(ImageOf("sponsor")?.Source is null && ImageOf("caption")?.Source is null && fixture.RequestsFor("sponsor") == 0 && fixture.RequestsFor("caption") == 0,
                    "A row with no template render got a picture or a request in Manage");
                // Order inside the row: F-key badge, then the thumbnail, then the name.
                var texts = Descendants(manageControl.RowCardForProbe("guest")!).OfType<TextBlock>().Where(t => t.Text == "F1" || t.Text == "Guest name").ToArray();
                var xs = texts.Select(t => t.TransformToVisual(manageControl).TransformPoint(new(0, 0)).X).ToArray();
                var hostX = host.TransformToVisual(manageControl).TransformPoint(new(0, 0)).X;
                Require(texts.Length == 2 && xs[0] < hostX && hostX < xs[1], $"The Manage row order is not F-key, thumbnail, name (x: badge {xs.FirstOrDefault():F0}, thumbnail {hostX:F0}, name {xs.LastOrDefault():F0})");
                await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, "graphics-manage-thumbnails.png"));
                checks.Add("manage-row-shows-core-thumbnail: Manage rows show the 64x36 core thumbnail between the F-key badge and the name, written in place; template-less rows keep their placeholder");
            }
            // legacy-playout-mode-restores-as-manage: a profile saved before Task 5 holds "playout".
            studio.GraphicsMode = StudioViewModel.GraphicsModeDesign; studio.RestoreGraphicsMode("playout");
            Require(studio.GraphicsMode == StudioViewModel.GraphicsModeManage && studio.IsGraphicsManageMode && !studio.IsGraphicsDesignMode, $"A saved \"playout\" mode did not restore as Manage (got '{studio.GraphicsMode}')");
            studio.RestoreGraphicsMode("design"); Require(studio.IsGraphicsDesignMode, "A saved \"design\" mode did not restore");
            studio.RestoreGraphicsMode(null); Require(studio.IsGraphicsManageMode, "No saved mode did not open Manage");
            checks.Add("legacy-playout-mode-restores-as-manage: a saved \"playout\" graphics mode restores as Manage, \"design\" stays Design, and a missing value opens Manage");
            foreach (var provider in new[] { "YouTube", "Twitch" })
                await CheckSocialReviewAsync(window, page, studio, checks, directory, provider);
            // The page budgets below are logical units. The offscreen host must contain the entire XAML
            // tree at the monitor DPI, or RenderTargetBitmap crops the inspector on scaled desktops.
            var scale = page.XamlRoot.RasterizationScale;
            window.AppWindow.ResizeClient(new SizeInt32((int)Math.Ceiling(1920 * scale), (int)Math.Ceiling(1080 * scale)));
            // Graphics Designer slice 1: one stored design (document only; no core needed to list it).
            var seedManifest = GraphicsDesignSeeds.Manifest("lower-third", "design-probe-strap-a1b2c3", 1, "Probe strap");
            var seedDefinition = System.Text.Json.JsonSerializer.SerializeToElement(seedManifest);
            Require(await studio.GraphicsLibrary.SaveDesignsAsync([new GraphicsDesign("design-probe-strap-a1b2c3", "Probe strap", "lower-third", "design-probe-strap-a1b2c3", 1, seedDefinition, [], DateTimeOffset.UtcNow)], "Probe design stored."), "Probe design could not be stored");
            Invoke(Button(page, "Design")); await Task.Delay(80); page.UpdateLayout();
            // #1076 slice 3: Design opens on the template-first builder; the old workspace sits behind "Cues & automation".
            Require(studio.IsGraphicsDesignMode && Descendants(page).OfType<GraphicsBuilderControl>().Single().Visibility == Visibility.Visible, "Design toggle did not reveal the builder");
            Require(Descendants(page).OfType<GraphicsWorkspaceControl>().Single().Visibility == Visibility.Collapsed, "The Cues & automation workspace is visible before it is chosen");
            Require(Descendants(page).OfType<Microsoft.UI.Xaml.Controls.Button>().Count(b => b.Tag is GraphicsBuilderKind && b.Visibility == Visibility.Visible) == GraphicsBuilder.Kinds.Count, "Builder does not offer every kind of graphic");
            // The Tile names editor's tile is never offered for a new graphic (a show has one Tile names row; Edit on it opens the editor).
            Require(Descendants(page).OfType<Microsoft.UI.Xaml.Controls.Button>().Single(b => b.Tag == GraphicsBuilder.TileNamesKind).Visibility == Visibility.Collapsed, "Builder offers Tile names as a new graphic");
            await Eventually(() => Descendants(page).OfType<Button>().Any(b => b.Content?.ToString() == "Probe strap"), "Design does not list the stored design under Your designs");
            Require(Descendants(page).OfType<TextBlock>().Any(t => t.Text == "YOUR DESIGNS" && t.ActualHeight > 0), "Design does not show Your designs");
            foreach (var action in new[] { "New design", "Open design", "Duplicate design", "Delete design" })
                Require(Button(page, action).ActualHeight > 0, action + " is missing from Your designs");
            var builderCanvas = Descendants(page).OfType<GraphicsBuilderControl>().Single();
            var previewCanvas = Descendants(builderCanvas).OfType<GraphicsAuthoringCanvas>().Single();
            foreach (var (width, height, suffix, minimum) in new[] {
                (1320d, 640d, "1360x768", 630d), (1560d, 772d, "1600x900", 840d), (1840d, 820d, "1080p", 950d) })
            {
                page.Width = width;
                page.Height = height;
                await Task.Delay(100);
                page.UpdateLayout();
                var preview = previewCanvas.PreviewViewport;
                Require(preview.Width >= minimum && Math.Abs(preview.Width / preview.Height - 16d / 9) < .01,
                    $"Builder preview at {suffix} is only {preview.Width:0}x{preview.Height:0}.");
                var save = Button(builderCanvas, "Save to show");
                var savePosition = save.TransformToVisual(builderCanvas).TransformPoint(new(0, 0));
                Require(save.ActualHeight > 0 && savePosition.Y >= 0 &&
                    savePosition.Y + save.ActualHeight <= builderCanvas.ActualHeight + 1,
                    $"Builder Save to show is outside the visible controls at {suffix}.");
                checks.Add($"Builder preview at {suffix} fits at {preview.Width:0}x{preview.Height:0}.");
                await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, $"graphics-builder-{suffix}.png"));
                var pagePosition = save.TransformToVisual(page).TransformPoint(new(0, 0));
                Require(pagePosition.X >= 0 && pagePosition.Y >= 0 &&
                    pagePosition.X + save.ActualWidth <= page.ActualWidth + 1 &&
                    pagePosition.Y + save.ActualHeight <= page.ActualHeight + 1,
                    $"Builder Save to show at {suffix} ends at {pagePosition.Y + save.ActualHeight:0}px outside the {page.ActualHeight:0}px captured page.");
            }
            page.ClearValue(FrameworkElement.WidthProperty);
            page.ClearValue(FrameworkElement.HeightProperty);
            await Task.Delay(100);
            page.UpdateLayout();
            await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, "graphics-builder.png"));
            Invoke(Button(page, "New design"));
            GraphicsDesignStartDialog? startDialog = null;
            await Eventually(() => (startDialog = VisualTreeHelper.GetOpenPopupsForXamlRoot(page.XamlRoot).Select(p => p.Child).Where(c => c is not null)
                .SelectMany(c => Descendants(c).Prepend(c)).OfType<GraphicsDesignStartDialog>().FirstOrDefault()) is { IsLoaded: true }, "New design did not open the start dialog");
            var blankKinds = Descendants(startDialog!).OfType<Microsoft.UI.Xaml.Controls.Primitives.ToggleButton>().Where(b => b.Tag is string kind && (GraphicsDesignSeeds.Kinds.Contains(kind) || kind is "countdown" or "scoreboard")).Select(b => (string)b.Tag).ToArray();
            Require(blankKinds.SequenceEqual(GraphicsDesignSeeds.Kinds.Concat(["countdown", "scoreboard"])), "Start dialog does not list the available graphic types: " + string.Join(",", blankKinds));
            Require(Descendants(startDialog!).OfType<TextBox>().Any(t => t.Header as string == "Name"), "Start dialog has no name field");
            var nameInput = Descendants(startDialog!).OfType<TextBox>().Single(t => t.Header as string == "Name");
            Require(startDialog!.IsPrimaryButtonEnabled && nameInput.Text == "Lower third", "A new blank design should start ready to create");
            nameInput.Text = "Evening panel";
            Descendants(startDialog!).OfType<RadioButton>().Single(b => b.Content as string == "From a look").IsChecked = true;
            var lookSearch = Descendants(startDialog!).OfType<TextBox>().Single(t => t.PlaceholderText == "Search by look or pack");
            var results = Descendants(startDialog!).OfType<ListView>().Single();
            lookSearch.Text = "not-a-probe-graphic";
            await Eventually(() => results.Items.Count == 0 && !startDialog.IsPrimaryButtonEnabled, "An unmatched query offered a stale template");
            lookSearch.Text = "strap probe";
            await Eventually(() => results.Items.Count == 1, "Search did not match both words in the saved look");
            results.SelectedIndex = 0;
            await Eventually(() => startDialog.IsPrimaryButtonEnabled && nameInput.Text == "Evening panel", "Selecting a look replaced the operator's name");
            await ReviewImageWriter.SaveAsync(startDialog, Path.Combine(directory, "graphics-design-search.png"));
            Descendants(startDialog!).OfType<RadioButton>().Single(b => b.Content as string == "Graphic type").IsChecked = true;
            await ReviewImageWriter.SaveAsync(startDialog!, Path.Combine(directory, "graphics-design-start-dialog.png"));
            startDialog!.Hide(); await Task.Delay(150);
            checks.Add("Design lists Your designs (Open / Duplicate / Delete) and New design opens the start dialog with the four blank kinds, a look picker and a name");
            Invoke(Button(page, "Cues & automation")); await Task.Delay(80); page.UpdateLayout();
            Require(studio.GraphicsDesignAdvanced && Descendants(page).OfType<GraphicsWorkspaceControl>().Single().Visibility == Visibility.Visible, "Cues & automation did not reveal the workspace");
            // Graphics Designer slice 2: the Designer is the editor; the workspace keeps no layer pane and no design actions.
            var cuesWorkspace = Descendants(page).OfType<GraphicsWorkspaceControl>().Single();
            Require(!Descendants(cuesWorkspace).OfType<Button>().Any(b => b.Content?.ToString() is "Edit layers ↗" or "Save design" || Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(b) is "Save design" or "Save to playlist"),
                "Cues & automation still offers Edit layers or the design save actions");
            checks.Add("Graphics opens in Manage (playlist + inspector, no On Air strip); Design reveals the builder with every kind; Cues & automation reveals the single existing workspace control, with no Edit layers or design save actions");
            var backToBuilder = Button(cuesWorkspace, "← Build a graphic");
            Require(backToBuilder.ActualHeight > 0 && backToBuilder.IsEnabled, "Cues & automation has no visible way back to the builder");
            Invoke(backToBuilder); await Task.Delay(80); page.UpdateLayout();
            Require(!studio.GraphicsDesignAdvanced && Descendants(page).OfType<GraphicsBuilderControl>().Single().Visibility == Visibility.Visible && cuesWorkspace.Visibility == Visibility.Collapsed,
                "← Build a graphic did not return from Cues & automation to the builder");
            Invoke(Button(page, "Cues & automation")); await Task.Delay(80); page.UpdateLayout();
            Require(studio.GraphicsDesignAdvanced && cuesWorkspace.Visibility == Visibility.Visible, "Cues & automation did not reopen after returning to the builder");
            checks.Add("← Build a graphic (Cues & automation header) returns to the builder");
            // Reserve the existing navigation/header/production footer rather
            // than pretending Graphics can consume the entire display.
            page.Width = 1840; page.Height = 820; page.HorizontalAlignment = HorizontalAlignment.Left; page.VerticalAlignment = VerticalAlignment.Top;
            var template = new NativeGraphicsTemplate { TemplateId="compact-solid", TemplateVersion=1, Name="Compact solid", Family="lower-third", Runtime="compatibility" };
            var logoFixture = System.Text.Json.JsonSerializer.Deserialize<NativeGraphicsTemplate>("""{"defaultPlacement":{"anchor":"upper-right","scale":1,"x":-64,"y":48},"definition":{"animations":{"in":{"durationMs":250,"easing":"ease-out","type":"fade"},"out":{"durationMs":200,"easing":"ease-in","type":"fade"}},"assets":[{"file":"assets/5c998247459cadf4c7229c685d5ca8257e92e1154a19767a4be874c69def0d09.png","id":"logo","sha256":"5c998247459cadf4c7229c685d5ca8257e92e1154a19767a4be874c69def0d09"}],"bounds":{"height":192,"width":192},"brandTokens":["brand.primary","brand.onPrimary","brand.onPrimaryMuted","brand.fontBody","brand.accent"],"canvas":{"height":1080,"width":1920},"defaultPlacement":{"anchor":"upper-right","scale":1,"x":-64,"y":48},"family":"bug","fields":[{"default":"logo","id":"logo","type":"image"},{"default":true,"id":"show-logo","type":"boolean"}],"layers":[{"align":"center","asset":{"field":"logo"},"fit":"contain","height":168,"id":"logo-image","type":"image","verticalAlign":"center","visible":{"field":"show-logo"},"width":168,"x":12,"y":12}],"name":"Corner logo bug","schemaVersion":1,"templateId":"corner-logo","templateVersion":1},"family":"bug","fields":[{"default":"logo","id":"logo","type":"image"},{"default":true,"id":"show-logo","type":"boolean"}],"layers":[{"align":"center","asset":{"field":"logo"},"fit":"contain","height":168,"id":"logo-image","type":"image","verticalAlign":"center","visible":{"field":"show-logo"},"width":168,"x":12,"y":12}],"manifestHash":"5e2a31231137a532fe771b84a56efa4e0fe9eb9f23c36975ce5ef177c9cd63b2","name":"Corner logo bug","runtime":"declarative","templateId":"corner-logo","templateVersion":1}""",new System.Text.Json.JsonSerializerOptions(System.Text.Json.JsonSerializerDefaults.Web))!;
            var catalog = new[] { template, template with { TemplateId="minimal-accent",Name="Minimal accent" }, template with { TemplateId="broadcast",Name="Broadcast" },
                new NativeGraphicsTemplate {TemplateId="centered-title",TemplateVersion=1,Name="Centered title",Family="title",Runtime="declarative",Fields=[new() {Id="heading",Type="string",Default=System.Text.Json.JsonSerializer.SerializeToElement("Welcome")},new() {Id="subtitle",Type="string",Default=System.Text.Json.JsonSerializer.SerializeToElement("Your show")}]},
                logoFixture,
                new NativeGraphicsTemplate {TemplateId="clock-panel",TemplateVersion=1,Name="Clock",Family="clock",Runtime="declarative",Fields=[new() {Id="label",Type="string",Default=System.Text.Json.JsonSerializer.SerializeToElement("LIVE")},new() {Id="time",Type="string",Default=System.Text.Json.JsonSerializer.SerializeToElement("12:34:56")}]} };
            // Optional catalog collected from a separate native QA process.
            // This opt-in probe still never attaches to the running application.
            if(Environment.GetEnvironmentVariable("COREVIDEO_GRAPHICS_PROBE_CATALOG") is {Length:>0} catalogPath)
                catalog=System.Text.Json.JsonSerializer.Deserialize<NativeGraphicsState>(await File.ReadAllTextAsync(catalogPath),new System.Text.Json.JsonSerializerOptions(System.Text.Json.JsonSerializerDefaults.Web))!.Templates.ToArray();
            // Graphics styles slice 11: two built-in News pack looks join the fixture so the style strip and the pack knobs are measured.
            if(Environment.GetEnvironmentVariable("COREVIDEO_GRAPHICS_PROBE_CATALOG") is not {Length:>0}) catalog=[..catalog, ..PackFixture(), ..TileNameFixture()];
            studio.GraphicsWorkspace.Observe(new() {CoreEpoch="isolated-layout",SchemaVersion=1,Templates=catalog,
                TemplatePacks=[new() {Id="news-signal",Name="News: Signal",Genre="news",Version="1.0.0",State="ready",Templates=PackFixture().Select(t=>t.TemplateId).ToArray()}]});
            await Task.Delay(150);page.UpdateLayout();
            await CheckPopulatedBuilderAsync(page, studio, template, checks, directory);
            if(catalog.Any(t=>t.Pack is not null)) await CheckPackBuilderAsync(page, studio, checks, directory);
            if(catalog.Any(t=>t.TemplateId=="compact-solid")) await CheckEditRoundTripAsync(page, studio, checks);
            if(catalog.Count(t=>t.TileName=="full")>=2) await CheckTileNamesEditorAsync(page, studio, checks, directory);
            if(catalog.Count(t=>t.TileName=="full")>=2) await CheckTileNamesDesignerAsync(page, studio, checks, directory);
            var workspace = Descendants(page).OfType<GraphicsWorkspaceControl>().Single();
            await Eventually(()=>Descendants(workspace).OfType<Image>().Count(i=>Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(i).StartsWith("Show template reference: ",StringComparison.Ordinal) && i.Source is Microsoft.UI.Xaml.Media.Imaging.BitmapImage {PixelWidth:320})==4);
            foreach(var name in GraphicsShowStarters.All.Select(s=>s.Name)) {
                var card=Button(workspace,name);var point=card.TransformToVisual(workspace).TransformPoint(new(0,0));
                Require(card.ActualHeight>100 && point.Y>=0 && point.Y+card.ActualHeight<=workspace.ActualHeight+1,"Show template card is clipped: "+name);
            }
            await ReviewImageWriter.SaveAsync(page,Path.Combine(directory,"graphics-show-templates-1080.png"));
            RequireNoStudioLookUi(workspace, "on the show-template home");
            Invoke(Button(workspace,"Interview"));await Task.Delay(100);page.UpdateLayout();
            Require(studio.GraphicsWorkspace.Selected is null && studio.GraphicsWorkspace.Preview?.Fields.GetProperty("name").GetString()=="Alex Rivera","Show template did not provide private sample content");
            Require(studio.GraphicsWorkspace.State?.Instances.Count==0 && studio.GraphicsLibrary.Document.StudioLowerThird is null,"Trying a template mutated the show or Studio assignment");
            Require(Button(workspace,"Save graphics").ActualHeight>0,"Save graphics is unavailable while trying a show template");
            RequireNoStudioLookUi(workspace, "while trying a show template");
            var sampleList=Descendants(workspace).OfType<ListView>().Single(l=>Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(l)=="Show template sample graphics");
            sampleList.SelectedIndex=1;
            var heading = Descendants(workspace).OfType<TextBox>().Single(t=>t.Text=="In conversation");
            Require(heading.FocusState==FocusState.Unfocused,"Pending-edit regression requires an unfocused editor");
            heading.Text="My weekly show";
            // Force the real refresh path before asynchronous TextChanged. A
            // model echo must not overwrite input waiting to reach the model.
            studio.GraphicsWorkspace.SetCompare(true);
            await Eventually(()=>studio.GraphicsWorkspace.Draft?.Fields.GetProperty("heading").GetString()=="My weekly show", "Pending Graphics heading was overwritten before commit");
            sampleList.SelectedIndex=0;
            var currentFields = studio.GraphicsWorkspace.Draft!.Fields.GetRawText();
            heading.Text="Late event from a retired editor";
            await Task.Delay(50);
            Require(studio.GraphicsWorkspace.Draft.Fields.GetRawText()==currentFields,"Retired Graphics editor changed the new sample");
            checks.Add("pending text survives model refresh and retired text callbacks cannot alter the next sample");
            Descendants(workspace).OfType<CvColorField>().Single(t=>t.Header=="Brand color").CommitText("#2873AA");
            await Eventually(()=>studio.GraphicsWorkspace.Draft?.Style.AccentColor=="#2873AA");
            Require(studio.GraphicsWorkspace.Draft?.Style.AccentColor=="#2873AA","Shared branding did not update the private draft");
            studio.GraphicsWorkspace.SetField("name",System.Text.Json.JsonSerializer.SerializeToElement("My guest"));
            sampleList.SelectedIndex=1;
            Require(studio.GraphicsWorkspace.Draft?.Fields.GetProperty("heading").GetString()=="My weekly show","Edited welcome title was lost while recoloring or choosing another graphic");
            sampleList.SelectedIndex=0;
            Require(studio.GraphicsWorkspace.Draft?.Fields.GetProperty("name").GetString()=="My guest","Switching sample graphics lost private edits");
            // P1 Task 10 review: the Studio follow-source checkbox is gone with the Studio-look assignment; the Sources shortcut stays.
            Require(!Descendants(workspace).OfType<CheckBox>().Any(c => c.Content as string == "Use the Program source name and title in Studio"), "The retired Studio follow-source checkbox is still offered");
            Invoke(Button(workspace,"Edit source names in Sources →"));
            Require(studio.ActiveTab == CoreVideoPro.WinUI.Models.StudioTab.Sources, "Guest text shortcut did not navigate to existing Sources");
            Require(studio.GraphicsWorkspace.Draft?.Fields.GetProperty("name").GetString()=="My guest", "Guest text handoff lost the private sample draft");
            studio.ActiveTab = CoreVideoPro.WinUI.Models.StudioTab.Overlays;
            checks.Add("No Studio follow-source choice; the Sources handoff retains the private draft and never assigns or shows it");
            await ReviewImageWriter.SaveAsync(page,Path.Combine(directory,"graphics-try-interview-1080.png"));
            checks.Add("Four visible show-template starters; Interview opens populated private samples; branding and per-graphic edits survive navigation without creating native instances or assigning Studio");
            Invoke(Button(workspace,"Show templates"));Invoke(Button(workspace,"Browse individual graphics"));await Task.Delay(80);
            var individualLibrary=Descendants(workspace).OfType<ListView>().Single(l=>l.IsItemClickEnabled);
            individualLibrary.SelectedIndex=0;Invoke(Button(workspace,"Close"));await Task.Delay(80);
            Require(sampleList.Visibility==Visibility.Collapsed && studio.GraphicsWorkspace.Selected is null && studio.GraphicsWorkspace.Draft?.TemplateId==catalog[0].TemplateId,"Individual library browsing retained the show-starter mode or hid the editor");
            checks.Add("Returning to individual graphics from a starter exits sample-set mode and preserves the original library workflow");
            studio.GraphicsWorkspace.Browse(catalog.Single(t=>t.TemplateId=="corner-logo"));
            await Task.Delay(100); Invoke(Button(workspace,"Customize layout & motion")); Invoke(Button(workspace,"Content")); await Task.Delay(80);page.UpdateLayout();
            Require(Button(workspace,"Upload logo PNG / JPEG…").IsEnabled && Button(workspace,"Upload logo PNG / JPEG…").ActualHeight > 0,"Declarative logo uploader is missing or disabled");
            Require(Descendants(workspace).OfType<GraphicsImageControl>().Any(),"Logo template only offers bundled asset IDs");
            Require(Descendants(workspace).OfType<ComboBox>().Count(c=>c.Header as string == "Logo")==1,"Logo uploader is duplicated by an asset-ID-only selector");
            Require(studio.GraphicsWorkspace.Selected is null && studio.GraphicsLibrary.Document.StudioLowerThird is null,"Logo editing implicitly created or assigned a cue");
            checks.Add("Declarative logo template exposes an enabled PNG/JPEG uploader in Content without creating or showing a cue");
            Invoke(Button(workspace,"Use simple controls"));
            var seedTemplate = System.Text.Json.JsonSerializer.Deserialize<NativeGraphicsTemplate>(seedManifest.ToJsonString(),new System.Text.Json.JsonSerializerOptions(System.Text.Json.JsonSerializerDefaults.Web))! with {
                Runtime="declarative", Definition=seedDefinition, ManifestHash=NativeGraphicsScratch.From(seedDefinition).Hash };
            studio.GraphicsWorkspace.Observe(new() {CoreEpoch="isolated-layout",SchemaVersion=1,Templates=[..catalog,seedTemplate]});
            await CheckDesignerAsync(window, page, studio, seedTemplate, checks, directory);
            studio.GraphicsDesignAdvanced = true; await Task.Delay(80);
            page.Width = 1840; page.Height = 820; await Task.Delay(100); page.UpdateLayout();
            studio.GraphicsWorkspace.Observe(new() {CoreEpoch="isolated-layout",SchemaVersion=1,Templates=catalog});
            studio.GraphicsWorkspace.Browse(catalog[0]);
            var state = new NativeGraphicsState { CoreEpoch="isolated-layout", SchemaVersion=1, Templates=catalog,
                Instances=Enumerable.Range(1,8).Select(n=>new NativeGraphicsInstance { InstanceId=$"fixture-{n}", Label=n==1?"Guest introduction":$"Show cue {n}", TemplateId=template.TemplateId, TemplateVersion=1, Scope=n==8?"scene":"global", SceneId=n==8?"other-scene":"", Revision=1, Fields=new() { Name="Alex Rivera",Title="Producer · Office Hours" } }).ToArray() };
            studio.GraphicsWorkspace.Observe(state); studio.GraphicsWorkspace.Select("fixture-1");
            Invoke(Button(workspace,"Show templates")); Invoke(Button(workspace,"Continue my show"));
            await Task.Delay(250); page.UpdateLayout();
            Require(workspace.ActualHeight <= 821 && workspace.ActualWidth <= 1841, "Graphics exceeded the 1080p content budget");
            var canvas = Descendants(workspace).OfType<GraphicsAuthoringCanvas>().Single();
            await ReviewImageWriter.SaveAsync(page,Path.Combine(directory,"graphics-942-initial-1080.png"));
            Require(canvas.ActualWidth > 700 && canvas.ActualHeight > 350, $"Native canvas was crowded out: {canvas.ActualWidth} x {canvas.ActualHeight}; workspace {workspace.ActualWidth} x {workspace.ActualHeight}");
            foreach (var title in new[] {"Cue to Preview","Show on Program","Hide","Update on air","Cancel draft","Clear graphics"}) {
                var button=Button(workspace,title); var point=button.TransformToVisual(workspace).TransformPoint(new(0,0));
                Require(button.ActualHeight>0 && point.Y>=0 && point.Y+button.ActualHeight<=workspace.ActualHeight+1 && point.X+button.ActualWidth<=workspace.ActualWidth+1, $"{title} is clipped or below the workspace");
            }
            checks.Add("1840 x 820 shell content budget on 1920 x 1080: native canvas, inspector and all fixed actions stay visible; eight cue rows bounded");
            Invoke(Button(workspace,"Customize layout & motion"));
            foreach(var tab in new[] {"Content","Style","Layout","Motion"}) {
                Invoke(Button(workspace,tab)); await Task.Delay(80); page.UpdateLayout();
                Require(Descendants(workspace).OfType<ScrollViewer>().Any(s=>s.Visibility==Visibility.Visible && s.ActualHeight>100), "Inspector has no bounded scroll area");
                await ReviewImageWriter.SaveAsync(page,Path.Combine(directory,$"graphics-942-{tab.ToLowerInvariant()}-1080.png"));
            }
            checks.Add("Content, Style, Layout and Motion switch independently; compiled-control screenshots exclude native video pixels");
            Invoke(Button(workspace,"Templates and saved cues")); await Task.Delay(80);
            Require(Button(workspace,"Import PNG / JPEG graphic…").IsEnabled,"Standalone transparent artwork import is unreachable");
            Invoke(Button(workspace,"Close"));
            checks.Add("Standalone PNG/JPEG graphic import is available in the library without changing the current cue");
            // P1 Task 10 (#1166): the legacy "Existing overlay controls" drawer (Live keyer, Brand kit) is gone.
            Invoke(Button(workspace,"Manage")); await Task.Delay(80);
            Require(!Descendants(workspace).OfType<Button>().Any(b=>b.Content as string=="Existing overlay controls"),"The retired Existing overlay controls action is still offered");
            Require(!Descendants(page).OfType<SplitView>().Any(s=>s.Name=="ExistingOverlayDrawer"),"The retired legacy overlay drawer is still in the Graphics page");
            Require(!Descendants(page).OfType<LowerThirdDesignerControl>().Any(),"The retired legacy lower-third designer is still in the Graphics page");
            Invoke(Button(workspace,"Automation")); await Task.Delay(80);
            Require(Descendants(workspace).OfType<GraphicsAutomationControl>().Any(),"Existing automation editor was lost");
            Invoke(Button(workspace,"Close"));
            checks.Add("legacy-drawer-retired: no Existing overlay controls action, legacy drawer or legacy lower-third designer; the Automation drawer still opens and closes without replacing the workspace");
            Require(studio.GraphicsWorkspace.SelectedId=="fixture-1" && studio.GraphicsWorkspace.Draft?.Fields.GetProperty("name").GetString()=="Alex Rivera", "Navigation mutated the cue draft");
            Require(studio.GraphicsLibrary.Document.StudioLowerThird is null,"Rendering assigned a look implicitly");
            checks.Add("Tab/drawer navigation preserves selection and draft and never assigns a Studio look");
            var cueList=Descendants(workspace).OfType<ListView>().Single(l=>Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(l)=="Graphics show cues");
            var search=Descendants(workspace).OfType<TextBox>().Single(t=>t.PlaceholderText=="Find a cue");
            // TextChanged / SelectionChanged filtering is asynchronous (#970): wait on the real
            // control state, bounded, and report the actual field, count and selection on failure.
            string CueState()=>$"search='{search.Text}', items={cueList.Items.Count}, selectedId='{studio.GraphicsWorkspace.SelectedId}'";
            search.Text="Show cue 2";
            await Eventually(()=>cueList.Items.Count==1,()=>"Cue filtering did not narrow to the matching cue ("+CueState()+")");
            Require(cueList.Items.Count==1 && studio.GraphicsWorkspace.SelectedId=="fixture-1","Cue filtering changed selection or returned the wrong cue ("+CueState()+")");
            search.Text=""; var scope=Descendants(workspace).OfType<ComboBox>().Single(c=>c.Header?.ToString()=="Scope"); scope.SelectedIndex=1;
            await Eventually(()=>cueList.Items.Count==7,()=>"Current Program scope did not retain global cues and hide the other scene ("+CueState()+")");
            Require(cueList.Items.Count==7,"Current Program scope did not retain global cues and hide the other scene ("+CueState()+")"); scope.SelectedIndex=0;
            await Eventually(()=>cueList.Items.Count==8,()=>"Clearing cue filters did not restore every cue ("+CueState()+")");
            Require(cueList.Items.Count==8 && studio.GraphicsWorkspace.SelectedId=="fixture-1","Clearing cue filters lost the selected cue ("+CueState()+")");
            checks.Add("Cue search and Program-scene filtering retain the selected private draft and restore all cue rows");
            using var control = new StudioControlSurface(studio, window.DispatcherQueue);
            // P1 Task 10 (#1166): instances are the only lower-third authority; graphics.lowerThird.* always drive the Guest row.
            var previousPlaylist = studio.GraphicsLibrary.Document.Playlist;
            Require(await studio.GraphicsLibrary.SavePlaylistAsync([new GraphicsPlaylistRow { Id = "lower-third-probe", Kind = GraphicsPlaylistRow.Guest, Name = "Guest" }]), "Could not seed the Guest row for the lower-third checks");
            var retired = await control.InvokeAsync("graphics.authority.set", new object?[] { "{\"schemaVersion\":1,\"requestId\":\"probe-legacy\",\"clientId\":\"probe\",\"coreEpoch\":\"isolated-layout\",\"family\":\"lower-third\",\"authority\":\"legacy\"}" });
            Require(!retired.Ok && retired.Error == GraphicsCommandGateway.LegacyAuthorityRetired, $"graphics.authority.set legacy was not refused with the retired reason (ok={retired.Ok}, error='{retired.Error}')");
            studio.ProgramLowerThirdEnabled = true; // a leftover legacy intent must not light the toggle or the key
            Require(!studio.LowerThirdIntentVisible && !studio.ProgramLowerThirdKey.IsVisible, "A leftover legacy lower-third intent lit the toggle or the key");
            var hidden = await control.InvokeAsync("graphics.lowerThird.set", new object?[] { false });
            Require(hidden.Ok && studio.CommandStatus == "No playlist lower third is on Program.", $"Hide did not take the Guest-row path (ok={hidden.Ok}, status='{studio.CommandStatus}')");
            var toggled = await control.InvokeAsync("graphics.lowerThird.toggle", Array.Empty<object?>());
            Require(!toggled.Ok && toggled.Error?.Contains("Program subject", StringComparison.Ordinal) == true && !studio.ProgramLowerThirdKey.IsVisible,
                $"Toggle with nothing on air did not ask the Guest row to Show for the Program subject (ok={toggled.Ok}, error='{toggled.Error}')");
            checks.Add("graphics.authority.set refuses legacy with the retired reason; graphics.lowerThird.set/toggle drive only the Guest row and never light the legacy key");
            Require(await studio.GraphicsLibrary.SavePlaylistAsync(previousPlaylist), "Could not restore isolated probe playlist");
            // no-studio-look-assignment-ui (P1 Task 10 review): an assigned look had no effect on air, so its UI is gone and the
            // guidance points to the Studio rail. Checked on a selected lower-third cue, in the Manage drawer and in Help.
            RequireNoStudioLookUi(workspace, "on a selected lower-third cue");
            Require(Descendants(workspace).OfType<TextBlock>().Any(t=>t.Text=="Add it to Show graphics, then Show it from the rail in Studio."),"The workspace guidance does not point to the Studio rail");
            Invoke(Button(workspace,"Manage")); await Task.Delay(80); RequireNoStudioLookUi(workspace, "in the Manage drawer"); Invoke(Button(workspace,"Close"));
            Require(studio.GraphicsLibrary.Document.StudioLowerThird is null,"Workspace navigation assigned a Studio look");
            Invoke(Button(workspace,"Go to Studio"));
            Require(studio.ActiveTab==CoreVideoPro.WinUI.Models.StudioTab.Studio,"Go to Studio did not select the existing Studio workspace");
            checks.Add("no-studio-look-assignment-ui: no Use in Studio, Studio look caption, follow-source checkbox or Remove Studio assignment anywhere in the workspace; guidance says to add to Show graphics and Show from the Studio rail; Go to Studio still navigates");
            // graphics.graphic.toggle is graphics.row.toggle under its old id (P1 Task 10 review).
            var playInUnknown = await control.InvokeAsync("graphics.playIn", new object?[] { "nope" });
            var assign = await control.InvokeAsync("graphics.studio.assign", new object?[] { true });
            Require(!assign.Ok && assign.Error == StudioControlSurface.StudioLookAssignmentRetired && studio.GraphicsLibrary.Document.StudioLowerThird is null,
                $"graphics.studio.assign did not refuse with the retired reason (ok={assign.Ok}, error='{assign.Error}')");
            checks.Add("graphics.studio.assign refuses with the retired reason and assigns nothing");
            var graphicUnknown = await control.InvokeAsync("graphics.graphic.toggle", new object?[] { "nope" });
            Require(!graphicUnknown.Ok && graphicUnknown.Error == playInUnknown.Error && graphicUnknown.Error == "Playlist row 'nope' does not exist.",
                $"graphics.graphic.toggle did not refuse an unknown id like graphics.playIn (got '{graphicUnknown.Error}', playIn '{playInUnknown.Error}')");
            checks.Add("graphics.graphic.toggle refuses an unknown id with graphics.playIn's row-not-found text");
            var unavailable = await control.InvokeAsync("graphics.lowerThird.set", new object?[] { true });
            Require(!unavailable.Ok && unavailable.Error == GraphicsPlayoutService.NoGuestRowReason, $"API Show without a Guest row fell through to an assigned look or legacy cue, or falsely reported success (error='{unavailable.Error}')");
            checks.Add("API Show without a Guest row is refused with what to add, no legacy fallback and no false success");
            await CheckNewDesignWorkflowAsync(page, studio, checks);
            await CheckOperatorTitleAsync(page, studio, checks, directory);
            await CheckQuestionCardAsync(page, studio, checks, directory);
            await CheckBusyTextBindingAsync(window, checks);
            await CheckAutomationEditingAsync(window, studio, checks);
        } finally { Environment.SetEnvironmentVariable("COREVIDEO_GRAPHICS_DOCUMENT_PATH",previousPath); Environment.SetEnvironmentVariable("COREVIDEO_GRAPHICS_ASSET_ROOT", previousAssetRoot); }
    }
    private static void RequireNoStudioLookUi(DependencyObject root, string where)
    {
        // Substring match over every visible text (TextBlocks, button/checkbox content, tooltips) under root.
        string[] banned = ["Use in Studio", "Use this look in Studio", "Studio look", "Remove Studio assignment", "Use the Program source name and title in Studio", "LT in"];
        static bool Shown(FrameworkElement e) { for (DependencyObject? d = e; d is not null; d = VisualTreeHelper.GetParent(d)) if (d is UIElement { Visibility: Visibility.Collapsed }) return false; return true; }
        var texts = Descendants(root).OfType<FrameworkElement>().Where(Shown).SelectMany(e => new[] {
            (e as TextBlock)?.Text, (e as ContentControl)?.Content as string, ToolTipService.GetToolTip(e) as string }).Where(t => !string.IsNullOrEmpty(t)).Select(t => t!).ToArray();
        foreach (var word in banned) {
            var hit = texts.FirstOrDefault(t => t.Contains(word, StringComparison.Ordinal));
            Require(hit is null, $"'{word}' is still shown {where}: \"{hit}\"");
        }
    }
    private static async Task CheckPopulatedBuilderAsync(OverlaysPage page, StudioViewModel studio,
        NativeGraphicsTemplate template, List<string> checks, string directory)
    {
        var advanced = studio.GraphicsDesignAdvanced;
        var width = page.Width;
        var height = page.Height;
        studio.GraphicsDesignAdvanced = false;
        var installed = studio.GraphicsWorkspace.State?.Templates.SingleOrDefault(candidate =>
            candidate.TemplateId == template.TemplateId && candidate.TemplateVersion == template.TemplateVersion)
            ?? throw new InvalidOperationException("The builder capture look is absent from the observed catalog.");
        studio.GraphicsWorkspace.Browse(installed);
        var builder = Descendants(page).OfType<GraphicsBuilderControl>().Single();
        ScrollViewer? form = null;
        try
        {
            await Eventually(() => Descendants(builder).OfType<TextBox>().Any(box => box.Header?.ToString() == "Name"),
                "The populated builder did not expose its private name field.");
            Descendants(builder).OfType<TextBox>().Single(box => box.Header?.ToString() == "Name").Text = "Synthetic guest";
            await Eventually(() => studio.GraphicsWorkspace.Draft?.Fields.GetProperty("name").GetString() == "Synthetic guest",
                "The builder name input did not reach its private draft.");
            Descendants(builder).OfType<TextBox>().Single(box => box.Header?.ToString() == "Title").Text = "Capture check";
            await Eventually(() => studio.GraphicsWorkspace.Draft?.Fields.GetProperty("title").GetString() == "Capture check",
                "The builder title input did not reach its private draft.");
            form = Descendants(builder).OfType<ScrollViewer>().Single(scroll =>
                scroll.Content is StackPanel && Descendants(scroll).OfType<TextBox>().Any(box => box.Header?.ToString() == "Names list (optional)"));
            foreach (var (w, h, suffix) in new[] { (1320d, 640d, "1360x768"), (1560d, 772d, "1600x900") })
            {
                page.Width = w; page.Height = h; page.UpdateLayout();
                form.ChangeView(null, 0, null, true);
                await Eventually(() => form.VerticalOffset <= 1, "The builder inspector did not return to its first fields.");
                await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, $"graphics-builder-populated-{suffix}.png"));
                // Graphics styles slice 2: the four COLORS roles are CvColorFields whose swatch and hex box fit the inspector width.
                var colourFields = Descendants(form).OfType<CvColorField>().ToArray();
                Require(colourFields.Length >= 4, $"The builder COLORS section has {colourFields.Length} colour fields, expected 4.");
                foreach (var field in colourFields)
                {
                    var hex = Descendants(field).OfType<TextBox>().First();
                    var left = field.TransformToVisual(form).TransformPoint(new(0, 0));
                    Require(field.ActualWidth > 0 && left.X >= 0 && left.X + field.ActualWidth <= form.ViewportWidth + 1,
                        $"Colour field {field.Header} is clipped horizontally at {suffix}.");
                    Require(hex.ActualWidth >= 80 && hex.Text.StartsWith('#'), $"Colour field {field.Header} hex box is {hex.ActualWidth:0} px or empty at {suffix}.");
                }
                checks.Add($"Builder COLORS at {suffix}: {colourFields.Length} colour fields fit the inspector with a readable hex value.");
                Require(form.ScrollableHeight > 0, "The populated builder fixture did not exercise its bounded inspector scroll area.");
                form.ChangeView(null, form.ScrollableHeight, null, true);
                await Eventually(() => form.VerticalOffset >= form.ScrollableHeight - 1, "The builder inspector did not expose its final fields.");
                var finalInputs = Descendants(form).OfType<ComboBox>().Where(box => box.Header?.ToString() is "Hotkey" or "Hides after").ToArray();
                Require(finalInputs.Length == 2, "The populated builder fixture is missing its final timing controls.");
                foreach (var input in finalInputs)
                {
                    var point = input.TransformToVisual(form).TransformPoint(new(0, 0));
                    Require(input.ActualHeight > 0 && point.Y >= 0 && point.Y + input.ActualHeight <= form.ViewportHeight + 1,
                        $"Builder {input.Header} is not fully accessible after scrolling at {suffix}.");
                }
                var save = Button(builder, "Save to show");
                var at = save.TransformToVisual(page).TransformPoint(new(0, 0));
                Require(save.IsEnabled && at.X >= 0 && at.X + save.ActualWidth <= page.ActualWidth + 1 &&
                    at.Y >= 0 && at.Y + save.ActualHeight <= page.ActualHeight + 1,
                    $"Builder fixed Save action is clipped or disabled at {suffix}.");
                await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, $"graphics-builder-bottom-{suffix}.png"));
                checks.Add($"Populated builder at {suffix}: private fields render, final inspector fields scroll into view and the fixed Save action fits the captured page.");
            }
            Require(studio.GraphicsWorkspace.State?.Instances.Count == 0 && studio.GraphicsLibrary.Document.StudioLowerThird is null,
                "Builder capture preparation created native instances or assigned a Studio look.");
        }
        finally
        {
            form?.ChangeView(null, 0, null, true);
            page.Width = width; page.Height = height;
            studio.GraphicsDesignAdvanced = advanced;
        }
    }

    /// <summary>The eight packs' tile name plates (P4 Task 5; Studio Hour, Task 8.2): a full look and its compact pair each, shaped like the shipped ones.</summary>
    private static NativeGraphicsTemplate[] TileNameFixture()
    {
        static NativeGraphicsTemplateField Text(string id, string value) => new() { Id = id, Type = "string", MaxLength = 128, Default = System.Text.Json.JsonSerializer.SerializeToElement(value) };
        var layers = System.Text.Json.JsonSerializer.SerializeToElement(new object[] {
            new { id = "plate", type = "rect", fill = new { token = "brand.primary" } }, new { id = "accent", type = "rect", fill = new { token = "brand.accent" } },
            new { id = "name-label", type = "text", color = new { token = "brand.onPrimary" } }, new { id = "title-label", type = "text", color = new { token = "brand.onPrimaryMuted" } } });
        (string Id, string Name, string Genre)[] packs = [("news-signal", "News: Signal", "news"), ("sports-arena", "Sports: Arena", "sports"), ("worship-grace", "Worship: Grace", "worship"),
            ("corporate-clarity", "Corporate: Clarity", "corporate"), ("esports-neon", "Esports: Neon", "esports"), ("talk-studio", "Talk: Studio", "talk"), ("minimal-line", "Minimal: Line", "minimal"),
            ("studio-hour", "Studio Hour", "studio")];
        return [.. packs.SelectMany(p => {
            var pack = new NativeGraphicsTemplatePack { Id = p.Id, Name = p.Name, Genre = p.Genre };
            var anchor = p.Genre == "worship" ? "lower-center" : "lower-left";
            var full = new NativeGraphicsTemplate { TemplateId = p.Id + "-tile-name", TemplateVersion = 1, Name = p.Name.Split(':')[0] + " tile name", Family = "lower-third", Runtime = "declarative",
                Pack = pack, BuiltIn = true, TileName = "full", Layers = layers, Bounds = System.Text.Json.JsonSerializer.SerializeToElement(new { width = 560, height = 84 }),
                DefaultPlacement = new() { Anchor = anchor, X = anchor == "lower-left" ? 16 : 0, Y = -16, Scale = 1 },
                Animations = new() { In = new() { Type = "fade", DurationMs = 200, Easing = "ease-out" }, Out = new() { Type = "fade", DurationMs = 140, Easing = "ease-in" } },
                Fields = [Text("name", "Ada Otieno"), Text("title", "Head of Engineering")] };
            return new[] { full, full with { TemplateId = p.Id + "-tile-name-compact", Name = p.Name.Split(':')[0] + " tile name (compact)", TileName = "compact",
                Bounds = System.Text.Json.JsonSerializer.SerializeToElement(p.Id == "studio-hour" ? new { width = 240, height = 50 } : new { width = 400, height = 52 }), Fields = [Text("name", "Ada Otieno")] } };
        })];
    }

    /// <summary>Owner requirement 2026-11-30 ("edit tile names and the look of those"): Edit on the Tile names row opens the Tile names editor
    /// through the same path as the rail's EDIT, the row menu's Edit design… and Manage (<see cref="StudioViewModel.OpenGraphicInDesign"/>). It lists
    /// only the eight packs' tile name looks, offers colours, place in the tile, size and motion (no font, names list, Second line or Hides
    /// after), and saving another pack's look keeps the row a Tile names row whose plates resolve that pack's full and compact templates.</summary>
    private static async Task CheckTileNamesEditorAsync(OverlaysPage page, StudioViewModel studio, List<string> checks, string directory)
    {
        var advanced = studio.GraphicsDesignAdvanced;
        var width = page.Width; var height = page.Height;
        var before = studio.GraphicsLibrary.Document.Playlist.ToArray();
        var ties = new GraphicsSceneTies { Mode = GraphicsSceneTies.Only, Scenes = [new GraphicsSceneTie("probe-panel", "Panel")] };
        var tileRow = new GraphicsPlaylistRow { Id = "tile-names", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names", TemplateId = "talk-studio-tile-name", TemplateVersion = 1,
            HiddenSourceIds = ["zoom:probe-me"], Slot = GraphicsSlots.TileNames, SceneTies = ties };
        static bool Shown(DependencyObject? element) { for (; element is not null; element = VisualTreeHelper.GetParent(element)) if (element is UIElement { Visibility: Visibility.Collapsed }) return false; return true; }
        studio.GraphicsDesignAdvanced = false;
        try {
            Require(await studio.GraphicsLibrary.SavePlaylistAsync([.. before.Where(r => r.Kind != GraphicsPlaylistRow.TileNames), tileRow]), "The probe Tile names row was not saved: " + studio.GraphicsLibrary.Status);
            var builder = Descendants(page).OfType<GraphicsBuilderControl>().Single();
            studio.OpenGraphicInDesign(tileRow.Id);
            await Eventually(() => Descendants(builder).OfType<TextBlock>().Any(t => t.Text == "Edit tile names" && t.ActualHeight > 0), "Edit on the Tile names row did not open the Tile names editor");
            // One look per pack that ships a full tile name plate in the catalog the probe observes (eight with the shipped-shape fixture).
            var packs = studio.GraphicsWorkspace.State!.Templates.Where(t => t.TileName == "full" && t.Pack is not null).Select(t => t.Pack!.Id).Distinct().Count();
            Require(packs > 0, "The probe catalog has no pack with a tile name plate.");
            await Eventually(() => Descendants(builder).OfType<GraphicsTemplateCard>().Count(Shown) == packs, () =>
                $"The Tile names editor shows {Descendants(builder).OfType<GraphicsTemplateCard>().Count(Shown)} looks, expected the {packs} packs' tile name looks.");
            var cards = Descendants(builder).OfType<GraphicsTemplateCard>().Where(Shown).ToArray();
            Require(cards.All(c => c.Template.TileName == "full"), "The Tile names editor lists a look that is not a tile name look: " + string.Join(", ", cards.Where(c => c.Template.TileName != "full").Select(c => c.Template.TemplateId)));
            Require(cards.Select(c => c.Template.Pack?.Id).Distinct().Count() == packs, $"The Tile names editor does not list one look per pack ({packs} packs)");
            var form = Descendants(builder).OfType<ScrollViewer>().Single(scroll => scroll.Content is StackPanel && Descendants(scroll).OfType<TextBox>().Any(box => box.Header?.ToString() == "Names list (optional)"));
            foreach (var hidden in new[] { "Names list (optional)", "Typeface" })
                Require(Descendants(form).OfType<Microsoft.UI.Xaml.Controls.Control>().Where(c => (c as TextBox)?.Header?.ToString() == hidden || (c as ComboBox)?.Header?.ToString() == hidden).All(c => !Shown(c)), $"The Tile names editor shows {hidden}, which a plate does not use.");
            Require(Descendants(form).OfType<ComboBox>().Where(c => c.Header?.ToString() is "Hides after" or "Position").All(c => !Shown(c)), "The Tile names editor shows Hides after or the nine-anchor Position list.");
            Require(Descendants(form).OfType<CheckBox>().Where(c => c.Content?.ToString() is "Second line" or "Tag" or "Safe area 90 %").All(c => !Shown(c)), "The Tile names editor offers Second line, Tag or Safe area (they leave the tile name looks or move plates out of the tile).");
            Require(Descendants(form).OfType<ToggleSwitch>().Where(c => c.Header?.ToString() == "Names from Sources").All(c => !Shown(c)), "The Tile names editor offers Names from Sources.");
            Require(Descendants(builder).OfType<Button>().Where(b => Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(b) == "Save and Cue").All(b => !Shown(b)), "The Tile names editor offers Save & Cue.");
            Require(Descendants(form).OfType<TextBlock>().Any(t => t.Text == "PLACE IN THE TILE" && Shown(t)), "The Tile names editor has no place-in-the-tile control.");
            static string NameOf(Microsoft.UI.Xaml.Controls.Primitives.ToggleButton b) => Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(b);
            foreach (var label in GraphicsTileNamesLook.PositionChoices.Select(c => c.Label).Concat(["S", "M", "L"]))
                Require(Descendants(form).OfType<Microsoft.UI.Xaml.Controls.Primitives.ToggleButton>().Any(b => NameOf(b) == label && Shown(b) && b.ActualWidth >= 24), $"Tile names control {label} is missing or squeezed.");
            Require(Descendants(form).OfType<CvColorField>().Count(Shown) >= 3, "The Tile names editor shows no colour roles.");
            Require(Descendants(form).OfType<ComboBox>().Single(c => c.Header?.ToString() == "Motion").SelectedItem as string == GraphicsBuilder.PackMotionLabel("Talk: Studio"), "Tile names motion does not start on Talk: Studio motion (#1420 Task 13).");
            Require(Descendants(form).OfType<TextBlock>().Any(t => t.Text == GraphicsTileNamesLook.NamesNote && Shown(t)), "The Tile names editor does not say where each plate's name comes from.");
            foreach (var (w, h, suffix) in new[] { (1320d, 640d, "1360x768"), (1840d, 820d, "1080p") })
            {
                page.Width = w; page.Height = h; page.UpdateLayout(); await Task.Delay(80); page.UpdateLayout();
                form.ChangeView(null, 0, null, true); await Task.Delay(40); page.UpdateLayout();
                await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, $"graphics-tile-names-editor-{suffix}.png"));
                form.ChangeView(null, form.ScrollableHeight, null, true); await Task.Delay(60); page.UpdateLayout();
                await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, $"graphics-tile-names-editor-bottom-{suffix}.png"));
            }
            // Pick another pack's look, Top right, size L, then Save changes.
            var news = cards.Single(c => c.Template.TemplateId == "news-signal-tile-name");
            Invoke((Button)FindAncestor<Button>(news)!);
            await Eventually(() => studio.GraphicsWorkspace.Template?.TemplateId == "news-signal-tile-name", "Choosing the News tile name look did not load it");
            new Microsoft.UI.Xaml.Automation.Peers.ToggleButtonAutomationPeer(Descendants(form).OfType<Microsoft.UI.Xaml.Controls.Primitives.ToggleButton>().Single(b => NameOf(b) == "Top right")).Toggle();
            new Microsoft.UI.Xaml.Automation.Peers.ToggleButtonAutomationPeer(Descendants(form).OfType<Microsoft.UI.Xaml.Controls.Primitives.ToggleButton>().Single(b => b.Content?.ToString() == "L" && Shown(b))).Toggle();
            await Eventually(() => studio.GraphicsWorkspace.Draft?.Placement is { Anchor: "upper-right", Scale: 1.15 }, "Top right / L did not place the plate");
            form.ChangeView(null, 0, null, true); await Task.Delay(60); page.UpdateLayout();
            await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, "graphics-tile-names-editor-news-picked.png"));
            var saveChanges = Descendants(builder).OfType<Button>().Single(b => b.Content?.ToString() == "Save changes");
            Require(saveChanges.IsEnabled, "Save changes is not enabled after a new look was picked");
            Invoke(saveChanges);
            await Eventually(() => studio.GraphicsLibrary.Document.Playlist.FirstOrDefault(r => r.Id == tileRow.Id)?.TemplateId == "news-signal-tile-name", () =>
                "Saving did not move the Tile names row to the News look: " + studio.GraphicsLibrary.Status);
            var saved = studio.GraphicsLibrary.Document.Playlist.Single(r => r.Id == tileRow.Id);
            Require(saved.Kind == GraphicsPlaylistRow.TileNames, $"The saved row is a {saved.Kind}, not Tile names");
            Require(saved.HiddenSourceIds?.SequenceEqual(["zoom:probe-me"]) == true && saved.Slot == GraphicsSlots.TileNames && saved.SceneTies is { Mode: GraphicsSceneTies.Only } savedTies && savedTies.Scenes.Select(t => t.SceneId).SequenceEqual(["probe-panel"]), "The saved row lost its hidden people, slot or ties");
            Require(saved.Placement is { Anchor: "upper-right", X: -16, Y: 16, Scale: 1.15 }, "The saved plate placement is not Top right / L inside the tile: " + System.Text.Json.JsonSerializer.Serialize(saved.Placement));
            Require(saved.Fields.Count == 0 && saved.PlayOutAfterMs == 0, "The saved Tile names row carries typed text or an auto-hide");
            var pair = GraphicsTileNames.Templates(saved, studio.GraphicsWorkspace.State!.Templates, studio.GraphicsLibrary.Document.Playlist);
            Require(pair is { Full: "news-signal-tile-name", Compact: "news-signal-tile-name-compact", Chosen: true }, $"The plates resolve {pair.Full} / {pair.Compact}, not the News pair");
            Require(Descendants(builder).OfType<TextBlock>().Any(t => t.Text == GraphicsTileNamesLook.SavedNote), "The editor does not say how the saved look reaches the plates");
            Require(studio.GraphicsWorkspace.State?.Instances.Count == 0, "The Tile names editor created native instances.");
            await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, "graphics-tile-names-editor-saved.png"));
            checks.Add($"tile-names-editor: Edit on the Tile names row opens 'Edit tile names' with only the packs' tile name looks (one per pack, {packs}), colours, place in the tile (6), size S/M/L and motion, and no names list, font, Second line, Safe area, Hides after or Save & Cue; picking News + Top right + L and saving keeps kind tileNames, id, slot, ties and hidden people, and the plates resolve news-signal-tile-name / news-signal-tile-name-compact");
        } finally {
            await studio.GraphicsLibrary.SavePlaylistAsync(before);
            if (Descendants(page).OfType<GraphicsBuilderControl>().Single() is var b && Descendants(b).OfType<Button>().FirstOrDefault(x => x.Content?.ToString() == "New graphic") is { } fresh) Invoke(fresh);
            page.Width = width; page.Height = height;
            studio.GraphicsDesignAdvanced = advanced;
        }
    }
    private static T? FindAncestor<T>(DependencyObject? element) where T : DependencyObject
    {
        for (element = element is null ? null : VisualTreeHelper.GetParent(element); element is not null; element = VisualTreeHelper.GetParent(element)) if (element is T found) return found;
        return null;
    }

    /// <summary>Two looks shaped like the shipped News pack (slice 10/11): built-in, tagged with their pack.</summary>
    private static NativeGraphicsTemplate[] PackFixture()
    {
        static NativeGraphicsTemplateField Text(string id, string value) => new() { Id = id, Type = "string", MaxLength = 256, Default = System.Text.Json.JsonSerializer.SerializeToElement(value) };
        var layers = System.Text.Json.JsonSerializer.SerializeToElement(new object[] {
            new { id = "plate", type = "rect", fill = new { token = "brand.primary" } }, new { id = "title-bar", type = "rect", fill = new { token = "brand.secondary" } },
            new { id = "strip", type = "rect", fill = new { token = "brand.accent" } }, new { id = "name-text", type = "text", color = new { token = "brand.onPrimary" } },
            new { id = "title-text", type = "text", color = new { token = "brand.onSecondary" } } });
        var pack = new NativeGraphicsTemplatePack { Id = "news-signal", Name = "News: Signal", Genre = "news" };
        var twoLine = new NativeGraphicsTemplate { TemplateId = "news-signal-lower-third-2-line", TemplateVersion = 1, Name = "News two-line", Family = "lower-third", Runtime = "declarative",
            Pack = pack, BuiltIn = true, Layers = layers, Bounds = System.Text.Json.JsonSerializer.SerializeToElement(new { width = 1080, height = 150 }),
            DefaultPlacement = new() { Anchor = "lower-left", X = 96, Y = -64, Scale = 1 },
            Animations = new() { In = new() { Type = "fade", DurationMs = 200, Easing = "ease-out" }, Out = new() { Type = "fade", DurationMs = 140, Easing = "ease-in" } },
            Fields = [Text("name", "Ada Otieno"), Text("title", "Chief Political Correspondent")] };
        return [twoLine, twoLine with { TemplateId = "news-signal-name-tag", Name = "News name + tag", Fields = [..twoLine.Fields, Text("tag", "LIVE")] }];
    }

    /// <summary>Graphics styles slice 11: a pack look in the Builder. The style strip selects News and shows its cards, the inspector
    /// carries the pack knobs (colours by role, Position + Safe area + Size, optional elements, Add speaker), the preview header
    /// carries Play in / Play out / Loop, and the preview keeps its minimum size with Save to show / Save &amp; Cue on the page.</summary>
    private static async Task CheckPackBuilderAsync(OverlaysPage page, StudioViewModel studio, List<string> checks, string directory)
    {
        var advanced = studio.GraphicsDesignAdvanced;
        var width = page.Width; var height = page.Height;
        studio.GraphicsDesignAdvanced = false;
        var builder = Descendants(page).OfType<GraphicsBuilderControl>().Single();
        var look = studio.GraphicsWorkspace.State!.Templates.Single(t => t.TemplateId == "news-signal-lower-third-2-line");
        studio.GraphicsWorkspace.Browse(look);
        try {
            await Eventually(() => Descendants(builder).OfType<Microsoft.UI.Xaml.Controls.Primitives.ToggleButton>().Any(b => b.Tag as string == "news-signal" && b.IsChecked == true),
                "The style strip did not select News for a News pack look.");
            Require(Descendants(builder).OfType<Microsoft.UI.Xaml.Controls.Primitives.ToggleButton>().Any(b => b.Tag as string == GraphicsBuilder.ClassicStyleId),
                "The style strip has no Classic entry for the non-pack looks.");
            await Eventually(() => Descendants(builder).OfType<GraphicsTemplateCard>().Count() == 2, () =>
                $"The News style shows {Descendants(builder).OfType<GraphicsTemplateCard>().Count()} cards, expected its 2 lower-third looks.");
            var previewCanvas = Descendants(builder).OfType<GraphicsAuthoringCanvas>().Single();
            var form = Descendants(builder).OfType<ScrollViewer>().Single(scroll =>
                scroll.Content is StackPanel && Descendants(scroll).OfType<TextBox>().Any(box => box.Header?.ToString() == "Names list (optional)"));
            foreach (var (w, h, suffix, minimum) in new[] { (1320d, 640d, "1360x768", 630d), (1560d, 772d, "1600x900", 840d), (1840d, 820d, "1080p", 950d) })
            {
                page.Width = w; page.Height = h; page.UpdateLayout(); await Task.Delay(80); page.UpdateLayout();
                form.ChangeView(null, 0, null, true);
                var preview = previewCanvas.PreviewViewport;
                Require(preview.Width >= minimum && Math.Abs(preview.Width / preview.Height - 16d / 9) < .01,
                    $"Pack builder preview at {suffix} is only {preview.Width:0}x{preview.Height:0} (minimum {minimum:0}).");
                foreach (var name in new[] { "Save to show", "Save and Cue", "Play in", "Play out" })
                {
                    var button = Button(builder, name);
                    var at = button.TransformToVisual(page).TransformPoint(new(0, 0));
                    Require(button.ActualHeight > 0 && button.ActualWidth > 0 && at.X >= 0 && at.Y >= 0 && at.X + button.ActualWidth <= page.ActualWidth + 1 && at.Y + button.ActualHeight <= page.ActualHeight + 1,
                        $"Pack builder {name} is clipped at {suffix}.");
                }
                var loop = Descendants(builder).OfType<Microsoft.UI.Xaml.Controls.Primitives.ToggleButton>().Single(b => Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(b) == "Loop preview");
                var loopAt = loop.TransformToVisual(page).TransformPoint(new(0, 0));
                Require(loop.ActualHeight > 0 && loopAt.X + loop.ActualWidth <= page.ActualWidth + 1, $"Pack builder Loop is clipped at {suffix}.");
                var colourFields = Descendants(form).OfType<CvColorField>().ToArray();
                Require(colourFields.Length == 5, $"The pack look shows {colourFields.Length} colour roles, expected its 5 (plate, second plate, accent, name text, title text).");
                foreach (var field in colourFields)
                {
                    var left = field.TransformToVisual(form).TransformPoint(new(0, 0));
                    Require(field.ActualWidth > 0 && left.X >= 0 && left.X + field.ActualWidth <= form.ViewportWidth + 1, $"Colour role {field.Header} is clipped at {suffix}.");
                }
                foreach (var label in new[] { "Left", "Centre", "Right", "S", "M", "L" })
                    Require(Descendants(form).OfType<Microsoft.UI.Xaml.Controls.Primitives.ToggleButton>().Any(b => b.Content?.ToString() == label && b.ActualHeight > 0 && b.ActualWidth >= 24),
                        $"Pack knob {label} is missing or squeezed at {suffix}.");
                Require(Descendants(form).OfType<CheckBox>().Any(c => c.Content?.ToString() == "Safe area 90 %" && c.IsChecked == true && c.ActualHeight > 0), $"Safe area is not on at {suffix}.");
                Require(Descendants(form).OfType<CheckBox>().Any(c => c.Content?.ToString() == "Second line" && c.IsChecked == true) &&
                    Descendants(form).OfType<CheckBox>().Any(c => c.Content?.ToString() == "Tag" && c.IsChecked == false && c.IsEnabled), $"Optional elements do not reflect the two-line look at {suffix}.");
                Require(Descendants(form).OfType<ComboBox>().Single(c => c.Header?.ToString() == "Motion").SelectedItem as string == GraphicsBuilder.PackMotionLabel("News: Signal"), $"A pack look does not default to its pack's motion (News: Signal motion) at {suffix}.");
                Require(Descendants(form).OfType<Button>().Any(b => b.Content?.ToString() == "+ Add speaker"), "Add speaker is missing from the names list.");
                static bool Shown(DependencyObject? element) { for (; element is not null; element = VisualTreeHelper.GetParent(element)) if (element is UIElement { Visibility: Visibility.Collapsed }) return false; return true; }
                Require(Descendants(form).OfType<ComboBox>().Where(c => c.Header?.ToString() == "Position").All(c => !Shown(c)), $"The nine-anchor Position list shows for a pack look at {suffix}.");
                await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, $"graphics-builder-pack-{suffix}.png"));
                form.ChangeView(null, form.ScrollableHeight, null, true); await Task.Delay(60); page.UpdateLayout();
                await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, $"graphics-builder-pack-bottom-{suffix}.png"));
                checks.Add($"Pack builder at {suffix}: News style selected with 2 cards, preview {preview.Width:0}x{preview.Height:0}, 5 colour roles, Position/Size/Safe area, optional elements, Play in/out/Loop and Save to show / Save & Cue on the page.");
            }
            Require(studio.GraphicsWorkspace.State?.Instances.Count == 0, "The pack builder created native instances.");
        } finally {
            page.Width = width; page.Height = height;
            studio.GraphicsDesignAdvanced = advanced;
        }
    }

    /// <summary>Designer smoothness (perf/designer-handles): a 240-move canvas drag of one layer through the real canvas, session and
    /// every Changed subscriber (Designer, builder, Cues &amp; automation workspace, variables panel). Records the shell time per
    /// move (no core here, so no native layout or frames) and checks that one Undo restores the pre-drag position.</summary>
    private static async Task CheckDesignerDragAsync(StudioViewModel studio, GraphicsDesignerControl designer, List<string> checks, string directory)
    {
        var session = studio.GraphicsWorkspace; var canvas = Descendants(designer).OfType<GraphicsAuthoringCanvas>().Single();
        const string layer = "accent";
        double Local(string property) => GraphicsTemplateEditor.Layer(session.TemplateDocument!, layer).GetProperty(property).GetDouble();
        var (x0, y0) = (Local("x"), Local("y"));
        Require(canvas.ProbeBeginLayerDrag(layer), "The probe could not start a canvas drag of the accent layer");
        canvas.MoveTimings.Reset();
        const int moves = 240;
        for (var i = 1; i <= moves; ++i) {
            var step = i % 120 < 60 ? i % 60 : 60 - i % 60; // a back-and-forth sweep so successive moves differ
            canvas.ProbeMoveBy(step * 3 + 1, step + 1);
        }
        canvas.ProbeMoveBy(157, 63); // end well away from a snap guide
        var timings = canvas.MoveTimings.Read();
        canvas.ProbeRelease(); await Task.Delay(50);
        Require(Math.Abs(Local("x") - x0) > 0.5, "The probe drag did not move the accent layer");
        session.Undo(); await Task.Delay(50);
        Require(Math.Abs(Local("x") - x0) < 1e-9 && Math.Abs(Local("y") - y0) < 1e-9, $"One Undo after a {moves}-move drag did not restore the pre-drag position ({Local("x")},{Local("y")} vs {x0},{y0})");
        var sorted = timings.Order().ToArray();
        double At(double q) => sorted.Length == 0 ? 0 : sorted[Math.Min(sorted.Length - 1, (int)Math.Round(q * (sorted.Length - 1)))];
        await File.WriteAllTextAsync(Path.Combine(directory, "designer-drag-shell-ms.json"), System.Text.Json.JsonSerializer.Serialize(new {
            moves = timings.Length, p50 = Math.Round(At(.5), 3), p95 = Math.Round(At(.95), 3), max = Math.Round(sorted.LastOrDefault(), 3), mean = Math.Round(timings.DefaultIfEmpty().Average(), 3), samples = timings }));
        checks.Add($"Designer canvas drag, {timings.Length} moves: shell time per move p50 {At(.5):0.00} ms, p95 {At(.95):0.00} ms, max {sorted.LastOrDefault():0.00} ms; one Undo restores the pre-drag position");
        // A held arrow key (30 repeats) is one gesture: the layer moves 30 px, and one Undo takes the whole burst back.
        session.SelectLayer(layer); designer.UpdateLayout();
        for (var i = 0; i < 30; ++i) canvas.ProbeNudge(1, 0);
        Require(canvas.InGesture, "A held arrow key did not open a nudge gesture");
        canvas.ProbeReleaseArrows(); await Task.Delay(50);
        Require(!canvas.InGesture && Math.Abs(Local("x") - (x0 + 30)) < 1e-9, $"30 arrow-key repeats did not move the layer 30 px (x={Local("x")}, from {x0})");
        session.Undo(); await Task.Delay(50);
        Require(Math.Abs(Local("x") - x0) < 1e-9, $"One Undo after a held arrow key did not restore the position before the burst (x={Local("x")}, expected {x0})");
        checks.Add("Designer held arrow-key nudge (30 repeats) is one undo step");
    }

    private static async Task CheckNewDesignWorkflowAsync(OverlaysPage page, StudioViewModel studio, List<string> checks)
    {
        var session = studio.GraphicsWorkspace;
        studio.ActiveTab = CoreVideoPro.WinUI.Models.StudioTab.Overlays;
        var before = session.State!;
        var core = new TileDesignProbeCore(before);
        studio.GraphicsDesignCoreForProbe = (core.InvokeAsync, () => core.State);
        session.Observe(core.State);
        try {
            studio.GraphicsMode = StudioViewModel.GraphicsModeDesign;
            studio.GraphicsDesignerOpen = studio.GraphicsDesignAdvanced = false;
            var builder = Descendants(page).OfType<GraphicsBuilderControl>().Single();
            var designer = Descendants(page).OfType<GraphicsDesignerControl>().Single();
            await Eventually(() => builder.Visibility == Visibility.Visible, "Builder did not return");
            Invoke(Button(builder, "New design"));
            GraphicsDesignStartDialog? dialog = null;
            await Eventually(() => (dialog = VisualTreeHelper.GetOpenPopupsForXamlRoot(page.XamlRoot)
                .SelectMany(p => Descendants(p.Child).Prepend(p.Child)).OfType<GraphicsDesignStartDialog>().FirstOrDefault())?.IsLoaded == true, "New design did not open");
            var name = Descendants(dialog!).OfType<TextBox>().Single(t => t.Header as string == "Name");
            name.Text = "Evening panel";
            Invoke(Button(dialog!, "Create design"));
            await Eventually(() => studio.IsGraphicsDesignerVisible && studio.GraphicsDesignFor(session.Draft)?.Name == "Evening panel",
                () => "Creating a named lower third did not open its layers: " + studio.GraphicsLibrary.Status);
            session.SelectLayer("name-label");
            Invoke(Button(designer, "Edit sample text"));
            var vars = Descendants(designer).OfType<GraphicsVariablesPanel>().Single();
            var sample = Descendants(vars).OfType<TextBox>().Single(t => t.Header as string == "Sample value");
            await Eventually(() => sample.FocusState != FocusState.Unfocused, "Edit sample text did not focus the selected variable");
            sample.Text = "Jamie Torres";
            Invoke(Button(vars, "Apply"));
            await Eventually(() => session.Draft!.Fields.TryGetProperty("name", out var value) && value.GetString() == "Jamie Torres",
                "Editing the bound name sample did not reach the private draft");
            Invoke(Button(designer, "Save to playlist"));
            await Eventually(() => studio.GraphicsLibrary.Document.Playlist.Any(r => r.Name == "Evening panel" &&
                r.Fields.TryGetValue("name", out var value) && value.GetString() == "Jamie Torres"),
                () => "The saved row did not carry its edited text: " + studio.GraphicsLibrary.Status);
            await Eventually(() => Button(designer, "Back to Your designs").IsEnabled, "Save did not finish");
            Invoke(Button(designer, "Back to Your designs"));
            await Eventually(() => builder.Visibility == Visibility.Visible, "Back did not return to the builder");
            Invoke(Button(builder, "Probe strap"));
            Invoke(Button(builder, "Edit look layers"));
            await Eventually(() => studio.IsGraphicsDesignerVisible && studio.GraphicsDesignFor(session.Draft)?.Name == "Evening panel",
                "Edit layers followed the library selection instead of the preview");
            Require(core.Actions.All(a => a is "graphics.template.install" or "graphics.template.list" or "graphics.template.remove"),
                "Editing a new design issued a playout command");
            checks.Add("New design creates a named lower third, Edit sample text focuses its bound name, Apply updates the draft, and Save to playlist stores the edited graphic without playing it.");
        } finally {
            studio.GraphicsDesignerOpen = false;
            studio.GraphicsDesignCoreForProbe = null;
            session.Observe(before);
        }
    }

    /// <summary>Graphics Designer slice 2: the builder's "Edit layers" with "Probe strap" open (already the
    /// private draft) shows it in the Designer; then, at the 1360x768 and
    /// 1600x900 shell budgets (page 1320x640 and 1560x772): one surface, the seed's layer rows, every fixed action
    /// inside the designer, a canvas that is not crowded out, the Variables tab, and Add text / Undo.</summary>
    private static async Task CheckDesignerAsync(Window window, OverlaysPage page, StudioViewModel studio, NativeGraphicsTemplate seedTemplate, List<string> checks, string directory)
    {
        var hostScale = page.XamlRoot.RasterizationScale;
        window.AppWindow.ResizeClient(new SizeInt32((int)Math.Ceiling(1920 * hostScale), (int)Math.Ceiling(1080 * hostScale)));
        studio.GraphicsWorkspace.Browse(seedTemplate);
        studio.GraphicsDesignAdvanced = false; await Task.Delay(80); page.UpdateLayout();
        var builder = Descendants(page).OfType<GraphicsBuilderControl>().Single();
        Require(builder.Visibility == Visibility.Visible, "The builder is not shown before Edit layers");
        Invoke(Button(builder, "Probe strap")); await Task.Delay(50);
        var draft = studio.GraphicsWorkspace.Draft;
        Invoke(Button(builder, "Edit look layers"));
        Require(ReferenceEquals(draft, studio.GraphicsWorkspace.Draft), "Edit layers replaced the preview draft");
        var designer = Descendants(page).OfType<GraphicsDesignerControl>().Single();
        await Eventually(() => studio.GraphicsDesignerOpen && designer.Visibility == Visibility.Visible, () => $"Edit layers with Probe strap in the preview did not show the Designer (open={studio.GraphicsDesignerOpen}, surface={studio.GraphicsDesignSurface})");
        checks.Add("Builder: Edit layers opens the preview draft in place and preserves its edits");
        IReadOnlyList<GraphicsDesignerRow> Rows() => Descendants(designer).OfType<FrameworkElement>().Select(e => e.Tag).OfType<GraphicsDesignerRow>().ToArray();
        foreach (var (width, height, shot, minCanvasWidth, minCanvasHeight) in new[] { (1320d, 640d, "graphics-designer-1360x768.png", 640d, 360d), (1560d, 772d, "graphics-designer-1600x900.png", 640d, 360d), (1840d, 820d, "graphics-designer-1080p.png", 640d, 360d) }) {
            page.Width = width; page.Height = height; await Task.Delay(150); page.UpdateLayout();
            await Eventually(() => designer.Visibility == Visibility.Visible && Rows().Count == 4, () => $"The Designer did not open on the Probe strap draft (visible={designer.Visibility}, rows={Rows().Count})");
            Require(Descendants(page).OfType<GraphicsBuilderControl>().Single().Visibility == Visibility.Collapsed && Descendants(page).OfType<GraphicsWorkspaceControl>().Single().Visibility == Visibility.Collapsed,
                "The builder or the advanced workspace is visible while the Designer is open");
            var rows = Rows();
            Require(rows.Select(r => r.Id).SequenceEqual(new[] { "title-label", "name-label", "accent", "plate" }), "Designer layer rows are not front-to-back: " + string.Join(",", rows.Select(r => r.Id)));
            Require(rows[0].Detail == "{title}" && rows[1].Detail == "{name}", "Designer text rows do not show the variable they show");
            Require(rows.Select(r => r.Label).SequenceEqual(new[] { "Title", "Name", "Accent bar", "Plate" }), "Designer rows do not show the seed's layer names: " + string.Join(",", rows.Select(r => r.Label)));
            Require(designer.ActualWidth <= width + 1, $"The Designer overflows the page horizontally ({designer.ActualWidth:0} > {width:0})");
            foreach (var name in new[] { "Add text layer", "Add shape layer", "Add image layer", "Add clock layer", "Undo", "Save design", "Save to playlist", "Typical", "Longest name", "Empty title" }) {
                var button = Button(designer, name); var point = button.TransformToVisual(designer).TransformPoint(new(0, 0));
                Require(button.ActualHeight > 0 && point.X >= -1 && point.Y >= -1 && point.X + button.ActualWidth <= designer.ActualWidth + 1 && point.Y + button.ActualHeight <= designer.ActualHeight + 1,
                    $"{name} is clipped or outside the Designer at {width:0}x{height:0} ({point.X:0},{point.Y:0} {button.ActualWidth:0}x{button.ActualHeight:0} in {designer.ActualWidth:0}x{designer.ActualHeight:0})");
            }
            if (width < 1500)
                Require(Descendants(designer).OfType<Button>().Any(b => Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(b) == "Show motion" && b.ActualHeight > 0),
                    "Show motion is missing at 1360x768");
            var canvas = Descendants(designer).OfType<GraphicsAuthoringCanvas>().Single();
            Require(canvas.ActualWidth >= minCanvasWidth && canvas.ActualHeight >= minCanvasHeight, $"Designer canvas is {canvas.ActualWidth:0}x{canvas.ActualHeight:0} at {width:0}x{height:0}; needs {minCanvasWidth:0}x{minCanvasHeight:0}");
            var preview = canvas.PreviewViewport;
            var minimumPreview = width >= 1840 ? 1050 : width >= 1560 ? 960 : 740;
            Require(preview.Width >= minimumPreview && Math.Abs(preview.Width / preview.Height - 16d / 9) < .01,
                $"The fitted preview is only {preview.Width:0}x{preview.Height:0} at {width:0}x{height:0}.");
            foreach (var tabName in new[] { "Layer tab", "Variables tab", "Motion tab" })
            {
                var tab = Button(designer, tabName);
                var x = tab.TransformToVisual(designer).TransformPoint(new(0, 0)).X;
                Require(tab.FontSize <= 12 && x + tab.ActualWidth <= designer.ActualWidth,
                    $"{tabName} does not fit at compact Designer density.");
            }
            var layerScroll = Descendants(designer).OfType<ScrollViewer>().Single(v => Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(v) == "Layer properties");
            var layerTop = layerScroll.TransformToVisual(designer).TransformPoint(new(0, 0)).Y;
            var visibleLayer = Math.Min(layerScroll.ViewportHeight, designer.ActualHeight - layerTop);
            if (width < 1500) {
                Require(layerScroll.Visibility == Visibility.Visible && visibleLayer >= 300, $"The Layer tab has only {visibleLayer:0} px visible at {width:0}x{height:0}");
                Invoke(Button(designer, "Variables tab")); await Task.Delay(100); designer.UpdateLayout();
                var variables = Descendants(designer).OfType<GraphicsVariablesPanel>().Single();
                var texts = Descendants(variables).OfType<TextBlock>().Select(t => t.Text).ToHashSet(StringComparer.Ordinal);
                Require(variables.ActualHeight > 0 && texts.Contains("name") && texts.Contains("title") && texts.Contains("Used by: Name"), "The Designer's Variables tab does not list name and title with Used by");
                var variablesScroll = Descendants(designer).OfType<ScrollViewer>().Single(v => Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(v) == "Design variables");
                var variablesTop = variablesScroll.TransformToVisual(designer).TransformPoint(new(0, 0)).Y;
                var visibleVariables = Math.Min(variablesScroll.ViewportHeight, designer.ActualHeight - variablesTop);
                await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, "graphics-designer-variables-1360x768.png"));
                Require(variablesScroll.Visibility == Visibility.Visible && visibleVariables >= 200, $"The Designer's Variables tab has only {visibleVariables:0} px visible at {width:0}x{height:0}");
                checks.Add($"At 1360x768 the Designer's Variables tab lists name and title with Used by and keeps {visibleVariables:0} px visible (>= 200)");
                Invoke(Button(designer, "Layer tab")); await Task.Delay(50); designer.UpdateLayout();
            }
            await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, shot));
            checks.Add($"Designer at page {width:0}x{height:0}: one surface, layer rows front-to-back, every header/add/sample action inside, fitted preview {preview.Width:0}x{preview.Height:0}, Layer tab {visibleLayer:0} px");
        }
        // Selecting another layer restyles the rows in place (a rebuild would swallow the second tap of a double-click).
        var rowElements = Descendants(designer).OfType<Grid>().Where(g => g.Tag is GraphicsDesignerRow).ToArray();
        studio.GraphicsWorkspace.SelectLayer("plate"); await Task.Delay(50); designer.UpdateLayout();
        Require(Descendants(designer).OfType<Grid>().Where(g => g.Tag is GraphicsDesignerRow).SequenceEqual(rowElements), "Selecting a layer rebuilt the layer rows");
        checks.Add("Selecting a layer restyles the Designer's rows in place");
        await CheckDesignerDragAsync(studio, designer, checks, directory);
        Invoke(Button(designer, "Add text layer"));
        await Eventually(() => Rows().Count == 5, () => $"Add text layer did not add a row (rows={Rows().Count}, status='{studio.GraphicsWorkspace.Status}')");
        Require(studio.GraphicsWorkspace.SelectedLayerId == "text-1", $"Add text layer did not select the new layer (selected '{studio.GraphicsWorkspace.SelectedLayerId}')");
        Require(Button(designer, "Undo").IsEnabled, "Undo is disabled after an edit");
        var comparisonSession = studio.GraphicsWorkspace;
        var editedDraft = comparisonSession.Draft;
        var editedManifest = comparisonSession.Preview?.Scratch?.Hash;
        var compare = Descendants(designer).OfType<Microsoft.UI.Xaml.Controls.Primitives.ToggleButton>()
            .Single(b => Microsoft.UI.Xaml.Automation.AutomationProperties.GetAutomationId(b) == "DesignerCompareOriginal");
        var comparePeer = new ToggleButtonAutomationPeer(compare);
        comparePeer.Toggle();
        Require(compare.IsChecked == true && compare.Content as string == "Viewing original" && comparisonSession.CompareOriginal &&
            editedManifest is not null && comparisonSession.Preview?.Scratch?.Hash != editedManifest && ReferenceEquals(comparisonSession.Draft, editedDraft) &&
            comparisonSession.SelectedLayerId == "text-1" && comparisonSession.CanUndo, "Comparing the original did not preserve the edited layer and undo");
        comparePeer.Toggle();
        Require(compare.IsChecked == false && compare.Content as string == "Compare original" && !comparisonSession.CompareOriginal &&
            comparisonSession.Preview?.Scratch?.Hash == editedManifest && ReferenceEquals(comparisonSession.Draft, editedDraft), "Returning from comparison did not restore the draft monitor");
        checks.Add("Designer Compare original switches the monitor between the opened look and the edit, preserving layer selection and Undo");
        Invoke(Button(designer, "Undo"));
        await Eventually(() => Rows().Count == 4, () => $"Undo did not remove the added layer (rows={Rows().Count})");
        checks.Add("Designer Add text layer adds and selects text-1; Undo removes it");
        await CheckLocationVariableAsync(studio, designer, Rows, checks);
        await CheckMotionAsync(page, studio, designer, checks, directory);
        await CheckContentAsync(page, studio, designer, checks, directory);
        studio.GraphicsDesignerOpen = false; await Task.Delay(80); page.UpdateLayout();
        Require(designer.Visibility == Visibility.Collapsed, "Your designs did not close the Designer");
        await CheckOperateRowVariableAsync(page, studio, seedTemplate, checks, directory);
        await CheckDataTableAsync(window, page, studio, checks, directory);
    }
    private static async Task CheckDataTableAsync(Window window, OverlaysPage page, StudioViewModel studio, List<string> checks, string directory)
    {
        var mode = studio.GraphicsMode;
        studio.GraphicsMode = StudioViewModel.GraphicsModeDesign;
        await Task.Delay(80);
        page.UpdateLayout();
        var dataButton = Button(page, "Data sources");
        Require(dataButton.ActualHeight > 0 && dataButton.Flyout is MenuFlyout, "The builder has no Data sources menu");
        var menu = (MenuFlyout)dataButton.Flyout;
        Require(menu.Items.OfType<MenuFlyoutItem>().Select(item => item.Text).SequenceEqual(new[] { "Data table…", "Data crawl…", "Remote feeds…" }),
            "The Data sources menu lost an import or configuration command");
        var remote = await studio.GraphicsLibrary.SaveFeedAsync(new GraphicsFeedDefinition("probe-feed", "Probe HTTPS feed",
            "custom-json", "https://example.com/fixture", "id", Enabled: true)
        {
            Mapping = new("/data/results", [new("id", "/id"), new("line", "/label")]),
            CredentialReference = "177e7ce868d94c47af4eeb2736dd7bea"
        });
        Require(remote is not null, "Could not save the isolated feed fixture.");
        var remoteData = GraphicsLocalData.Parse("id,line\na,First item", "csv", "id");
        Require(await studio.GraphicsLibrary.StageFeedAsync(remote!, remoteData, DateTimeOffset.UtcNow, default) == GraphicsFeedStage.Updated,
            "Could not stage the isolated feed fixture.");
        Require(await studio.GraphicsLibrary.SaveFeedAsync(remote! with { Enabled = false }) is not null,
            "Could not disable the isolated feed fixture.");
        var push = await studio.GraphicsLibrary.SaveFeedAsync(new("probe-push", "Probe WebSocket feed",
            "wss", "wss://example.com/fixture", "id", Enabled: true));
        Require(push is not null, "Could not save the push feed fixture.");
        var old = DateTimeOffset.UtcNow.AddMinutes(-1);
        var firstPush = GraphicsFeedSnapshot.Parse("""{"schemaVersion":1,"sequence":1,"rows":[{"id":"a","line":"First item"}]}"""u8, "id");
        var secondPush = GraphicsFeedSnapshot.Parse("""{"schemaVersion":1,"sequence":2,"rows":[{"id":"a","line":"Staged push item"}]}"""u8, "id");
        Require(await studio.GraphicsLibrary.StagePushSnapshotAsync(push!, firstPush, old, default) == GraphicsFeedStage.Updated &&
            await studio.GraphicsLibrary.StagePushSnapshotAsync(push!, secondPush, old, default) == GraphicsFeedStage.Updated,
            "Could not stage the isolated push fixture.");
        Invoke(dataButton);
        var remoteCommand = menu.Items.OfType<MenuFlyoutItem>().Single(item => item.Text == "Remote feeds…");
        await Eventually(() => remoteCommand.IsLoaded, "The data menu did not open");
        ((IInvokeProvider)new MenuFlyoutItemAutomationPeer(remoteCommand).GetPattern(PatternInterface.Invoke)).Invoke();
        ContentDialog? feedDialog = null;
        await Eventually(() => (feedDialog = VisualTreeHelper.GetOpenPopupsForXamlRoot(page.XamlRoot)
            .Select(p => p.Child).Where(c => c is not null).SelectMany(c => Descendants(c).Prepend(c))
            .OfType<ContentDialog>().FirstOrDefault(dialog => dialog.Title?.ToString() == "Remote graphics feeds")) is { IsLoaded: true },
            "Remote feed settings did not open.");
        var formats = Descendants(feedDialog!).OfType<ComboBox>().Single(control => control.Header?.ToString() == "Format");
        Require(formats.Items.Contains("Custom API (pull)") && formats.Items.Contains("Custom API (push)"),
            "Remote feed settings did not expose custom pull and push.");
        Require(Descendants(feedDialog!).OfType<ToggleSwitch>().Single(control => control.Header?.ToString() == "Enable polling").IsOn == false,
            "Saved disabled feed did not remain off.");
        Require(Descendants(feedDialog!).OfType<TextBlock>().Any(text => text.Text.Contains("Last successful check") &&
            text.Text.Contains("Accepted data age")), "Feed settings did not show freshness.");
        Require(Button(feedDialog!, "Create table…").IsEnabled && Button(feedDialog!, "Create crawl…").IsEnabled,
            "The accepted dataset cannot be bound to a table or crawl.");
        var savedFeeds = Descendants(feedDialog!).OfType<ComboBox>().Single(control => control.Header?.ToString() == "Saved feeds");
        var feedFields = Descendants(feedDialog!).OfType<ScrollViewer>().Single(control => control.Name == "RemoteFeedFields");
        foreach (var (width, height, label) in new[] { (1360, 768, "1360x768"), (1600, 900, "1600x900"), (1920, 1080, "1080p") })
        {
            window.AppWindow.MoveAndResize(new RectInt32(-20000, -20000, width, height));
            savedFeeds.SelectedIndex = 0;
            feedFields.ChangeView(null, 0, null, true);
            await Task.Delay(100);
            await Eventually(() => Descendants(feedDialog!).OfType<TextBlock>()
                .Any(text => text.Text == "Authorize this feed on this computer"), "Missing local credential status was not shown.");
            Require(Descendants(feedDialog!).OfType<TextBox>().Any(control => control.Header?.ToString() == "Rows JSON Pointer" &&
                control.Text == "/data/results" && control.ActualHeight > 0), "Custom pull mapping was not loaded.");
            Require(Descendants(feedDialog!).OfType<TextBlock>().Any(text => text.Text.Contains("Mapping preview") &&
                text.Text.Contains("First item") && text.ActualHeight > 0), "Accepted mapped row was not previewed.");
            await ReviewImageWriter.SaveAsync(feedDialog!, Path.Combine(directory, $"graphics-custom-pull-{label}.png"));
            feedFields.ChangeView(null, feedFields.ScrollableHeight, null, true);
            await Eventually(() => feedFields.VerticalOffset > 0, "Custom pull fields could not be scrolled into view.");
            var password = Descendants(feedDialog!).OfType<PasswordBox>().Single();
            var offset = password.TransformToVisual(feedFields).TransformPoint(new(0, 0)).Y;
            Require(offset >= 0 && offset + password.ActualHeight <= feedFields.ActualHeight + 1,
                "The custom pull credential input could not be reached at " + label);
            await ReviewImageWriter.SaveAsync(feedDialog!, Path.Combine(directory, $"graphics-custom-pull-details-{label}.png"));
            savedFeeds.SelectedIndex = 1;
            feedFields.ChangeView(null, 0, null, true);
            await Task.Delay(80);
            Require(Button(feedDialog!, "Reconnect now").IsEnabled, "Custom push does not expose Reconnect now.");
            Require(Descendants(feedDialog!).OfType<TextBox>().Any(control => control.Header?.ToString() == "WSS feed URL" &&
                control.ActualHeight > 0), "Custom push does not show a WSS endpoint.");
            await ReviewImageWriter.SaveAsync(feedDialog!, Path.Combine(directory, $"graphics-custom-push-{label}.png"));
        }
        await ReviewImageWriter.SaveAsync(feedDialog!, Path.Combine(directory, "graphics-feed-settings.png"));
        feedDialog!.Hide(); await Task.Delay(120);
        window.AppWindow.MoveAndResize(new RectInt32(-20000, -20000, 1920, 1080));
        var data = GraphicsLocalData.Parse("id,player,score\na,Ada,9\nb,Bob,12", "csv", "id");
        var binding = new GraphicsDataBinding("probe-data", "id", ["player", "score"], "score", 4, 1);
        Require(await studio.GraphicsLibrary.SaveLocalDataAsync(binding.SourceId, "Probe scores", data) is not null,
            "The probe dataset could not be saved.");
        var row = new GraphicsPlaylistRow
        {
            Id = "probe-data", Kind = GraphicsPlaylistRow.Title, Name = "Probe leaderboard",
            TemplateId = "design-probe-data", TemplateVersion = 1, DataBinding = binding, Fields = GraphicsDataTable.Fields(data, binding)
        };
        Require(await studio.GraphicsLibrary.SavePlaylistAsync([row]), "The probe data row could not be saved.");
        studio.GraphicsMode = StudioViewModel.GraphicsModeManage;
        await Task.Delay(100);
        var playout = Descendants(page).OfType<GraphicsPlayoutControl>().Single();
        playout.SelectRow(row.Id);
        foreach (var (width, height, label) in new[] { (1320d, 640d, "1360x768"), (1560d, 772d, "1600x900") })
        {
            page.Width = width; page.Height = height;
            await Task.Delay(80); page.UpdateLayout();
            Require(Button(playout, "Load CSV / JSON…").ActualHeight > 0 && Button(playout, "Publish data").ActualHeight > 0,
                "The data row does not expose separate import and publication actions.");
            await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, $"graphics-data-table-{label}.png"));
        }
        var crawlData = GraphicsLocalData.Parse("line\nFirst item\nSecond item", "csv", null);
        var crawlBinding = new GraphicsDataBinding("probe-crawl", null, ["line"], null, 64, 1) { Crawl = new() };
        var crawl = row with
        {
            Id = "probe-crawl", Name = "Probe crawl", DataBinding = crawlBinding,
            Fields = GraphicsDataTable.Fields(crawlData, crawlBinding)
        };
        Require(await studio.GraphicsLibrary.SaveLocalDataAsync(crawlBinding.SourceId, "Probe crawl", crawlData) is not null,
            "The probe crawl source could not be saved.");
        Require(await studio.GraphicsLibrary.SavePlaylistAsync([crawl]), "The probe crawl row could not be saved.");
        Require(await studio.GraphicsLibrary.SaveLocalDataAsync(crawlBinding.SourceId, "Probe crawl",
            GraphicsLocalData.Parse("line\nStaged item", "csv", null)) is not null, "The next crawl revision could not be staged.");
        var crawlState = new NativeGraphicsState
        {
            CoreEpoch = "probe-crawl",
            Instances = [new()
            {
                InstanceId = GraphicsPlayoutService.InstanceIdFor(crawl.Id, ""), Revision = 2, ProgramRevision = 1,
                CrawlPlayback = "paused", CrawlPendingRevision = 2, Preparation = "ready", Visibility = "on-air",
                Fields = new() { AdditionalFields = GraphicsDataTable.Fields(crawlData, crawlBinding with { Revision = 2 }) },
                ProgramFields = new() { AdditionalFields = GraphicsDataTable.Fields(crawlData, crawlBinding) }
            }]
        };
        playout.SelectRow(crawl.Id);
        foreach (var (width, height, label) in new[] { (1320d, 640d, "1360x768"), (1560d, 772d, "1600x900"), (1840d, 820d, "1080p") })
        {
            page.Width = width; page.Height = height;
            await Task.Delay(80);
            studio.GraphicsPlayout.Observe(crawlState);
            playout.Refresh(); page.UpdateLayout();
            Require(Button(playout, "Resume").IsEnabled && !Button(playout, "Pause").IsEnabled &&
                Button(playout, "Restart").IsEnabled, $"Crawl playback controls at {label} do not reflect paused Program.");
            Require(Descendants(playout).OfType<TextBlock>().Any(t => t.Text.Contains("Program data 1 · pending 2")),
                "Crawl status does not distinguish the Program and pending revisions.");
            Require(Descendants(playout).OfType<TextBlock>().Any(t => t.Text.Contains("Loaded 1 item · Staged item")),
                "The staged crawl content is missing from the inspector.");
            await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, $"graphics-data-crawl-{label}.png"));
        }
        studio.GraphicsPlayout.Observe(new() { CoreEpoch = "probe-crawl" });
        var remoteBinding = new GraphicsDataBinding("probe-push", "id", ["line"], null, 8, 1) { Remote = true };
        var remoteRow = row with
        {
            Id = "probe-push", Name = "Probe push table", DataBinding = remoteBinding,
            Fields = GraphicsDataTable.Fields(remoteData, remoteBinding)
        };
        Require(await studio.GraphicsLibrary.SavePlaylistAsync([crawl, remoteRow]), "Could not save the remote table and crawl rows.");
        playout.SelectRow(remoteRow.Id);
        var remoteState = new NativeGraphicsState
        {
            CoreEpoch = "probe-feed",
            Instances = [new()
            {
                InstanceId = GraphicsPlayoutService.InstanceIdFor(remoteRow.Id, ""), Revision = 2, ProgramRevision = 1,
                Preparation = "preparing", Visibility = "on-air",
                Fields = new() { AdditionalFields = GraphicsDataTable.Fields(remoteData, remoteBinding with { Revision = 2 }) },
                ProgramFields = new() { AdditionalFields = GraphicsDataTable.Fields(remoteData, remoteBinding) }
            }]
        };
        foreach (var (width, height, label) in new[] { (1320d, 640d, "1360x768"), (1560d, 772d, "1600x900"), (1840d, 820d, "1080p") })
        {
            page.Width = width; page.Height = height;
            await Task.Delay(80);
            studio.GraphicsPlayout.Observe(remoteState);
            playout.Refresh(); page.UpdateLayout();
            Require(Button(playout, "Reconnect now").IsEnabled &&
                Button(playout, "Publish data").ActualHeight > 0, "Push feed actions are unavailable.");
            Require(Descendants(playout).OfType<TextBlock>().Any(text => text.Text.Contains("Program data 1 · requested 2")) &&
                Descendants(playout).OfType<TextBlock>().Any(text => text.Text.Contains("Feed stale") &&
                    text.Text.Contains("Next retry") && text.Text.Contains("Accepted sequence · 2")) &&
                Descendants(playout).OfType<TextBlock>().Any(text => text.Text.Contains("Loaded revision 2 · published revision 1")),
                "Remote table freshness and Program revision are missing.");
            await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, $"graphics-feed-operate-{label}.png"));
        }
        studio.GraphicsPlayout.Observe(new() { CoreEpoch = "probe-feed" });
        checks.Add("Remote feed settings and Operate show enabled state, freshness and Program versus requested data at all viewport sizes.");
        checks.Add("Custom pull settings show accepted mapped values and missing credentials; custom push exposes reconnect and retry at all viewport sizes.");
        checks.Add("Operate exposes paused crawl controls and accepted and pending data revisions at all three viewport sizes.");
        if (studio.GraphicsWorkspace.State is { } graphics)
            studio.GraphicsWorkspace.Observe(graphics with { Templates = [.. graphics.Templates, new NativeGraphicsTemplate
            {
                TemplateId = crawl.TemplateId, TemplateVersion = 1, Name = "Probe crawl", Runtime = "declarative",
                Fields = [new() { Id = "heading", Type = "string" }]
            }] });
        Require(await studio.GraphicsLibrary.SaveShotLayoutsAsync([new ShotLayout
        {
            Id = "probe-results", Name = "Probe results", RowIds = [crawl.Id],
            RowSettings = new Dictionary<string, ShotLayoutRowSettings>
            {
                [crawl.Id] = new()
                {
                    DataPin = new(crawlBinding.SourceId, 2),
                    Overrides = new Dictionary<string, System.Text.Json.JsonElement>
                    {
                        ["heading"] = System.Text.Json.JsonSerializer.SerializeToElement("Synthetic results")
                    }
                }
            }
        }]), "Could not save the data-aware Shot Layout fixture.");
        ContentDialog? FindLayoutDialog() => VisualTreeHelper.GetOpenPopupsForXamlRoot(page.XamlRoot)
            .Where(popup => popup.IsOpen).Select(popup => popup.Child).Where(child => child is not null)
            .SelectMany(child => Descendants(child).Prepend(child)).OfType<ContentDialog>()
            .FirstOrDefault(item => item.Title as string == "Edit Shot Layout");
        window.AppWindow.MoveAndResize(new RectInt32(-20000, -20000, 1360, 768));
        page.Width = 1320; page.Height = 640;
        await Task.Delay(120);
        playout.Refresh(); page.UpdateLayout();
        Invoke(Button(playout, "Edit layouts"));
        ContentDialog? dialog = null;
        await Eventually(() => (dialog = FindLayoutDialog()) is { IsLoaded: true }, "Shot Layout editor did not open.");
        var presenter = dialog!;
        foreach (var (width, height, viewportWidth, viewportHeight, label) in new[]
            { (1320d, 640d, 1360, 768, "1360x768"), (1560d, 772d, 1600, 900, "1600x900"), (1840d, 820d, 1920, 1080, "1080p") })
        {
            window.AppWindow.MoveAndResize(new RectInt32(-20000, -20000, viewportWidth, viewportHeight));
            page.Width = width; page.Height = height;
            await Task.Delay(120);
            presenter.UpdateLayout();
            var revisionPicker = Descendants(presenter).OfType<ComboBox>().FirstOrDefault(combo => combo.Header as string == "Data revision");
            Require(revisionPicker is { ActualHeight: > 0 } && revisionPicker.SelectedItem?.ToString() == "Pin revision 2",
                "Shot Layout editor does not show the saved data revision.");
            var overrideInput = Descendants(presenter).OfType<TextBox>().FirstOrDefault(input => input.Text == "Synthetic results" && input.IsEnabled);
            Require(overrideInput is not null, "Shot Layout editor does not show the saved typed override.");
            var scroll = Descendants(presenter).OfType<ScrollViewer>().First(viewer => viewer.Content is StackPanel);
            var inputY = overrideInput!.TransformToVisual(scroll).TransformPoint(new(0, 0)).Y;
            Require(inputY >= 0 && inputY + overrideInput.ActualHeight <= scroll.ActualHeight + 1,
                $"The typed override is clipped at {label}.");
            Require(Button(presenter, "Save layout").ActualHeight > 0, "Shot Layout editor has no visible Save.");
            await ReviewImageWriter.SaveAsync(presenter, Path.Combine(directory, $"graphics-shot-layout-editor-{label}.png"));
        }
        Invoke(Button(presenter, "Save layout"));
        await Eventually(() => FindLayoutDialog() is null && Button(playout, "Edit layouts").IsEnabled,
            "Saving the Shot Layout did not close the editor.");
        var settings = studio.GraphicsLibrary.Document.ShotLayouts.Single().RowSettings[crawl.Id];
        Require(settings.DataPin == new ShotLayoutDataPin(crawlBinding.SourceId, 2) &&
            settings.Overrides["heading"].GetString() == "Synthetic results", "Saving changed the pinned revision or typed value.");
        checks.Add("Shot Layout editor exposes its saved data revision, typed value and Save at all three viewport sizes.");
        Require(!(await studio.CueLayoutAsync("probe-results")).Accepted, "Isolated layout unexpectedly reached a media core.");
        playout.Refresh(); page.UpdateLayout();
        Require(Descendants(playout).OfType<TextBlock>().Any(text => text.Text.StartsWith("Blocked · ", StringComparison.Ordinal)),
            "A refused layout did not show a blocked preflight.");
        Require(Button(playout, "Cancel layout").IsEnabled, "A blocked layout has no available Cancel.");
        await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, "graphics-shot-layout-blocked-1080p.png"));
        Require((await studio.GraphicsPlayout.CancelLayoutAsync()).Accepted, "Could not cancel the probe layout.");
        Require(await studio.GraphicsLibrary.SaveShotLayoutsAsync([]), "Could not clear the probe layouts.");
        checks.Add("A blocked Shot Layout shows its reason and a Cancel action.");
        Require(await studio.GraphicsLibrary.SavePlaylistAsync([]), "Could not clear the probe playlist.");
        await CheckShowFileFeedsAsync(page, studio, playout, checks, directory);
        studio.GraphicsMode = mode;
        checks.Add("Design exposes data-table import and Operate exposes independent load and publish actions at both viewport sizes.");
    }

    private static async Task CheckContentAsync(OverlaysPage page, StudioViewModel studio, GraphicsDesignerControl designer,
        List<string> checks, string directory)
    {
        var session = studio.GraphicsWorkspace;
        Invoke(Button(designer, "Layer tab"));
        var shapes = (MenuFlyout)Button(designer, "Add shape layer").Flyout;
        void AddShape(string label)
        {
            var item = shapes.Items.OfType<MenuFlyoutItem>().Single(item => item.Text == label);
            ((IInvokeProvider)new MenuFlyoutItemAutomationPeer(item).GetPattern(PatternInterface.Invoke)).Invoke();
        }
        AddShape("Ellipse");
        await Eventually(() => session.SelectedLayerId == "ellipse-1", () => "The Shape menu did not add and select an ellipse.");
        AddShape("Line");
        await Eventually(() => session.SelectedLayerId == "line-1", () => "The Shape menu did not add and select a line.");
        session.SelectLayer("ellipse-1");
        var stroke = Descendants(designer).OfType<Expander>().Single(item => item.Header as string == "Shape stroke");
        stroke.IsExpanded = true;
        designer.UpdateLayout();
        Descendants(stroke).OfType<NumberBox>().Single(item => item.Header as string == "Stroke width").Value = 3;
        Invoke(Button(stroke, "Apply stroke"));
        await Eventually(() => GraphicsTemplateEditor.Layer(session.TemplateDocument!, "ellipse-1").TryGetProperty("strokeWidth", out var width) &&
            width.GetDouble() == 3, () => "The ellipse stroke did not enter the private draft.");
        session.SelectLayer("plate");
        var sizing = Descendants(designer).OfType<Expander>().Single(item => item.Header as string == "Content width");
        sizing.IsExpanded = true;
        designer.UpdateLayout();
        Descendants(sizing).OfType<CheckBox>().Single(item => item.Content as string == "Size to content").IsChecked = true;
        Invoke(Button(sizing, "Apply width"));
        await Eventually(() => GraphicsTemplateEditor.Layer(session.TemplateDocument!, "plate").GetProperty("width").ValueKind ==
            System.Text.Json.JsonValueKind.String, () => "The plate did not switch to size to content.");
        session.SelectLayer("name-label");
        var effects = Descendants(designer).OfType<Expander>().Single(item => item.Header as string == "Text effects");
        effects.IsExpanded = true;
        designer.UpdateLayout();
        Descendants(effects).OfType<NumberBox>().Single(item => item.Header as string == "Outline width").Value = 2;
        Invoke(Button(effects, "Apply text effects"));
        await Eventually(() => GraphicsTemplateEditor.Layer(session.TemplateDocument!, "name-label").TryGetProperty("outline", out _),
            () => "The name did not gain an outline.");

        var svg = Path.Combine(directory, "synthetic-transparent-logo.svg");
        await File.WriteAllTextAsync(svg, """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 10 10"><circle cx="5" cy="5" r="3" fill="#00FF00"/></svg>""");
        var previousRoot = Environment.GetEnvironmentVariable("COREVIDEO_GRAPHICS_ASSET_ROOT");
        var cache = Path.Combine(directory, "isolated-assets");
        Environment.SetEnvironmentVariable("COREVIDEO_GRAPHICS_ASSET_ROOT", cache);
        try
        {
            Require(await session.ImportDesignImageAsync(svg), "The synthetic SVG could not be staged. " + session.ImportStatus);
            Require(session.Draft?.Scratch?.PackageRoot == cache && session.SelectedLayerId == "image-1",
                "Import did not retain the asset root and select the new image layer.");
        }
        finally { Environment.SetEnvironmentVariable("COREVIDEO_GRAPHICS_ASSET_ROOT", previousRoot); }
        foreach (var (width, height, screenshot) in new[] {
            (1320d, 640d, "graphics-designer-content-1360x768.png"), (1560d, 772d, "graphics-designer-content-1600x900.png") })
        {
            page.Width = width; page.Height = height;
            await Task.Delay(80); page.UpdateLayout();
            Require(designer.ActualWidth <= width + 1 && Button(designer, "Add image layer").ActualHeight > 0,
                "Content controls overflow the Designer.");
            await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, screenshot));
        }
        Require(session.CanUndo, "Content edits must be undoable.");
        while (session.CanUndo) session.Undo();
        checks.Add("Designer content adds ellipse, line and SVG image, edits stroke, outline and content width, and keeps the edits undoable.");
    }

    private static async Task CheckMotionAsync(OverlaysPage page, StudioViewModel studio, GraphicsDesignerControl designer,
        List<string> checks, string directory)
    {
        var session = studio.GraphicsWorkspace;
        page.Width = 1320; page.Height = 640;
        await Task.Delay(100); page.UpdateLayout();
        var canvas = Descendants(designer).OfType<GraphicsAuthoringCanvas>().Single();
        Require(Button(designer, "Show motion").ActualHeight > 0 && canvas.ActualWidth >= 640 && canvas.ActualHeight >= 360,
            $"Collapsed Motion strip at 1360x768 leaves a {canvas.ActualWidth:0}x{canvas.ActualHeight:0} canvas");
        Invoke(Button(designer, "Show motion"));
        await Task.Delay(100); page.UpdateLayout();
        var labels = Descendants(designer).OfType<Button>()
            .Select(Microsoft.UI.Xaml.Automation.AutomationProperties.GetName)
            .Where(name => name.Contains(" motion, starts ", StringComparison.Ordinal))
            .Select(name => name.Split(" motion, starts ")[0]).ToArray();
        Require(labels.SequenceEqual(new[] { "Plate", "Accent bar", "Name", "Title" }),
            "Motion strip order differs from paint order: " + string.Join(", ", labels));
        Require(canvas.ActualWidth >= 480 && canvas.ActualHeight >= 270 && designer.ActualWidth <= page.Width + 1,
            $"Expanded Motion strip at 1360x768 leaves a {canvas.ActualWidth:0}x{canvas.ActualHeight:0} canvas");
        session.SelectLayer("plate");
        Invoke(Button(designer, "Motion tab"));
        await Task.Delay(50); designer.UpdateLayout();
        Invoke(Button(designer, "Wipe"));
        await Eventually(() => session.TemplateDocument is { } document &&
            GraphicsTemplateEditor.LayerMotion(document, "plate", "in")?.Type == "wipe",
            () => "Selecting Wipe did not give the plate its own motion.");
        designer.UpdateLayout();
        Require(Button(designer, "Plate motion, starts 0.00 s, takes 0.35 s").ActualHeight > 0, "The strip did not show the plate wipe.");
        session.SelectLayer("name-label");
        Invoke(Button(designer, "Fade + rise"));
        await Task.Delay(50); designer.UpdateLayout();
        var start = Descendants(designer).OfType<TextBox>().Single(box =>
            Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(box) == "Starts at");
        start.Text = "0.20 s";
        Invoke(Button(designer, "Play preview"));
        await Eventually(() => session.PreviewPlay?.Mode == "cycle", () => "Play preview did not start a private cycle.");
        Require(session.TemplateDocument is { } edited && GraphicsTemplateEditor.LayerMotion(edited, "name-label", "in")?.StartMs == 200,
            "The name should begin 0.20 s after the plate.");
        checks.Add($"Motion at 1360x768 starts collapsed; expanded canvas {canvas.ActualWidth:0}x{canvas.ActualHeight:0}. Plate wipes and Name rises at 0.20 s.");
        await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, "graphics-designer-motion-1360x768.png"));

        page.Width = 1560; page.Height = 772;
        await Task.Delay(100); page.UpdateLayout();
        Require(canvas.ActualWidth >= 640 && canvas.ActualHeight >= 360, $"Expanded Motion strip at 1600x900 leaves a {canvas.ActualWidth:0}x{canvas.ActualHeight:0} canvas");
        foreach (var name in new[] { "Play preview", "Play In", "Play Out", "Loop preview", "Out mirrors In", "Motion tab" })
        {
            var element = Descendants(designer).OfType<FrameworkElement>().Single(item =>
                Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(item) == name);
            var point = element.TransformToVisual(designer).TransformPoint(new(0, 0));
            Require(element.ActualHeight > 0 && point.X >= -1 && point.Y >= -1 &&
                point.X + element.ActualWidth <= designer.ActualWidth + 1 && point.Y + element.ActualHeight <= designer.ActualHeight + 1,
                $"{name} is clipped at 1600x900");
        }
        Invoke(Button(designer, "Bar first, words after"));
        await Eventually(() => session.TemplateDocument is { } preset &&
            GraphicsTemplateEditor.LayerMotion(preset, "accent", "in")?.Type == "wipe", () => "The bar-first preset did not apply.");
        designer.UpdateLayout();
        Require(Button(designer, "Name motion, starts 0.20 s, takes 0.30 s").ActualHeight > 0, "The bar-first preset did not show Name at 0.20 s.");
        await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, "graphics-designer-motion-1600x900.png"));
        Invoke(Button(designer, "Play preview"));
        await Eventually(() => session.PreviewPlay?.Mode == "cycle", () => "The second Play preview did not start a private cycle.");
        Invoke(Button(designer, "Undo"));
        await Eventually(() => session.PreviewPlay is null && session.TemplateDocument is { } restored &&
            GraphicsTemplateEditor.LayerMotion(restored, "accent", "in") is null, () => "Undo did not restore the draft and stop the private play.");
        for (var i = 0; i < 3; i++) session.Undo();
        checks.Add($"Motion at 1600x900 keeps all controls inside the Designer and a {canvas.ActualWidth:0}x{canvas.ActualHeight:0} canvas; preset, Play preview and Undo passed.");
    }

    /// <summary>Acceptance 1 in the Designer (final review C1b / M5): add <c>location</c> (Text, 40), give it a Sample value
    /// (the draft follows), add a text layer and choose Shows: Variable location in the ComboBox (the inspector rebuild is
    /// deferred past the box's own SelectionChanged). Undo then restores the probe draft.</summary>
    private static async Task CheckLocationVariableAsync(StudioViewModel studio, GraphicsDesignerControl designer, Func<IReadOnlyList<GraphicsDesignerRow>> rows, List<string> checks)
    {
        var session = studio.GraphicsWorkspace;
        Invoke(Button(designer, "Variables tab")); await Task.Delay(80); designer.UpdateLayout();
        var panel = Descendants(designer).OfType<GraphicsVariablesPanel>().Single();
        Descendants(panel).OfType<TextBox>().Single(t => Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(t) == "New variable name").Text = "location";
        Descendants(panel).OfType<NumberBox>().Single(n => Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(n) == "New variable max length").Value = 40;
        Invoke(Button(panel, "Add variable"));
        await Eventually(() => session.Draft?.Fields.TryGetProperty("location", out _) == true, () => $"Add variable did not add location (status='{session.Status}')");
        Require(session.TemplateDocument is { } added && GraphicsTemplateEditor.TemplateFields(added).Single(f => f.Id == "location").MaxLength == 40, "location was not added as Text (40)");
        await Task.Delay(80); panel.UpdateLayout();
        Invoke(Button(panel, "Add Sources column"));
        await Eventually(() => studio.GraphicsLibrary.Document.SourceColumns.Any(column => column.Id == "location"),
            "The Designer did not add Location to Sources.");
        checks.Add("Designer Variables offers a Sources column for an extra variable and saves its stable id.");
        Descendants(panel).OfType<TextBox>().Single(t => t.Header as string == "Sample value").Text = "Oslo";
        Invoke(Button(panel, "Apply variable options"));
        await Eventually(() => session.Draft?.Fields.GetProperty("location").GetString() == "Oslo", () => $"Sample value did not seed the draft's location (draft='{session.Draft?.Fields.GetProperty("location")}')");
        checks.Add("Designer Variables: add location (Text, 40); its Sample value Oslo also becomes the draft's value (Typical shows it)");
        Invoke(Button(designer, "Layer tab")); await Task.Delay(50); designer.UpdateLayout();
        Invoke(Button(designer, "Add text layer"));
        await Eventually(() => session.SelectedLayerId == "text-1" && Descendants(designer).OfType<ComboBox>().Any(c => c.Header as string == "Shows"), () => $"Add text layer did not select text-1 with a Shows box (selected '{session.SelectedLayerId}')");
        var shows = Descendants(designer).OfType<ComboBox>().Single(c => c.Header as string == "Shows");
        shows.SelectedValue = "location";
        await Eventually(() => rows().Any(r => r.Id == "text-1" && r.Detail == "{location}"), () => $"Shows: Variable location did not bind text-1 (rows={string.Join(",", rows().Select(r => r.Id + "=" + r.Detail))}, status='{session.Status}')");
        await Eventually(() => Descendants(designer).OfType<ComboBox>().SingleOrDefault(c => c.Header as string == "Shows") is { SelectedValue: "location" } rebuilt && !ReferenceEquals(rebuilt, shows),
            "The inspector was not rebuilt with Shows: Variable location after the deferred edit");
        Require(session.SelectedLayerId == "text-1", "Choosing Shows moved the layer selection");
        checks.Add("Designer: Add text layer then Shows: Variable location binds the new layer; the inspector rebuilds after the ComboBox's own event");
        for (var i = 0; i < 8 && session.CanUndo; i++) { Invoke(Button(designer, "Undo")); await Task.Delay(30); }
        await Eventually(() => rows().Count == 4 && session.Draft?.Fields.TryGetProperty("location", out _) == false, () => $"Undo did not restore the probe draft (rows={rows().Count})");
    }
    /// <summary>Final review C1a: a Guest design row (following Sources) whose template has an extra text variable shows a
    /// box for it in Operate's row inspector (header = the variable's label, max length = its limit).</summary>
    private static async Task CheckOperateRowVariableAsync(OverlaysPage page, StudioViewModel studio, NativeGraphicsTemplate seedTemplate, List<string> checks, string directory)
    {
        var withLocation = GraphicsTemplateEditor.AddField(NativeGraphicsScratch.From(seedTemplate.Definition!.Value), "location", "text", 40);
        var manifest = System.Text.Json.Nodes.JsonNode.Parse(withLocation.Manifest)!.AsObject(); manifest["templateVersion"] = 2;
        var definition = System.Text.Json.JsonSerializer.SerializeToElement(manifest);
        var v2 = System.Text.Json.JsonSerializer.Deserialize<NativeGraphicsTemplate>(manifest.ToJsonString(), new System.Text.Json.JsonSerializerOptions(System.Text.Json.JsonSerializerDefaults.Web))! with {
            Runtime = "declarative", Definition = definition, ManifestHash = NativeGraphicsScratch.From(definition).Hash };
        var before = studio.GraphicsWorkspace.State;
        studio.GraphicsWorkspace.Observe((before ?? new()) with { Templates = [.. before?.Templates ?? [], v2] });
        static System.Text.Json.JsonElement Text(string value) => System.Text.Json.JsonSerializer.SerializeToElement(value);
        var row = new GraphicsPlaylistRow { Id = "probe-strap", Kind = GraphicsPlaylistRow.Guest, Name = "Probe strap", FollowSources = true, Hotkey = "F6", PlayOutAfterMs = 8000,
            TemplateId = v2.TemplateId, TemplateVersion = 2, Fields = new Dictionary<string, System.Text.Json.JsonElement> { ["name"] = Text("Name"), ["title"] = Text("Title"), ["location"] = Text("Oslo") } };
        Require(await studio.GraphicsLibrary.SavePlaylistAsync([row]), "The probe design row could not be saved: " + studio.GraphicsLibrary.Status);
        var mode = studio.GraphicsMode;
        studio.GraphicsMode = StudioViewModel.GraphicsModeManage; await Task.Delay(100); page.UpdateLayout();
        var playout = Descendants(page).OfType<GraphicsPlayoutControl>().Single();
        Require(playout.Visibility == Visibility.Visible, "Manage did not show the playlist");
        playout.SelectRow("probe-strap"); await Task.Delay(100); page.UpdateLayout();
        // manage-mode-has-no-show-buttons: Manage edits the playlist; running it (Show / Hide / Cue / Take / transport) is the Studio rail's.
        var banned = new[] { GraphicsOperateWords.Show, GraphicsOperateWords.Hide, GraphicsOperateWords.Cue, GraphicsOperateWords.RemoveCue, GraphicsOperateWords.CueAndTake, GraphicsOperateWords.Take, GraphicsOperateWords.ClearAll, "Start", "Reset" };
        var shown = Descendants(playout).OfType<Microsoft.UI.Xaml.Controls.Primitives.ButtonBase>().Where(b => b.ActualHeight > 0).Select(b => b.Content as string ?? "").Where(c => banned.Contains(c)).ToArray();
        Require(shown.Length == 0, "Manage still offers run-the-show buttons: " + string.Join(", ", shown));
        foreach (var name in new[] { GraphicsOperateWords.MoveUp, GraphicsOperateWords.MoveDown, GraphicsOperateWords.RemoveGraphic })
            Require(Descendants(playout).OfType<Microsoft.UI.Xaml.Controls.Primitives.ButtonBase>().Any(b => b.ActualHeight > 0 && Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(b).StartsWith(name, StringComparison.Ordinal)), $"Manage has no '{name}' row button");
        Require(Descendants(playout).OfType<TextBox>().Any(t => t.Header as string == "Name" && t.ActualHeight > 0), "Manage's inspector lost the full Name field");
        await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, "graphics-manage-mode.png"));
        // remove-asks-first-and-is-refused-while-on-air (fix round 1): Remove confirms by name; Cancel keeps the row; on air it is disabled with the reason.
        Microsoft.UI.Xaml.Controls.ContentDialog? FindRemoveDialog() => VisualTreeHelper.GetOpenPopupsForXamlRoot(page.XamlRoot).Where(popup => popup.IsOpen)
            .Select(popup => popup.Child).Where(child => child is not null).SelectMany(child => Descendants(child).Prepend(child)).OfType<Microsoft.UI.Xaml.Controls.ContentDialog>()
            .FirstOrDefault(d => d.Title as string == "Remove Probe strap?");
        Button RemoveButton() => Descendants(playout).OfType<Button>().Single(b => Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(b) == GraphicsOperateWords.RemoveGraphic + " Probe strap");
        Invoke(RemoveButton());
        await Eventually(() => FindRemoveDialog() is { IsLoaded: true }, "Remove did not ask before deleting the row");
        var removeDialog = FindRemoveDialog()!;
        Require(Descendants(removeDialog).OfType<TextBlock>().Any(t => t.Text.Contains("\"Probe strap\"")), "The Remove confirmation does not name the row");
        Invoke(Button(removeDialog, GraphicsOperateWords.Cancel));
        await Eventually(() => FindRemoveDialog() is null && !GraphicsConfirm.IsOpen, "The Remove confirmation did not close on Cancel");
        Require(studio.GraphicsLibrary.Document.Playlist.Any(r => r.Id == "probe-strap"), "Cancel on the Remove confirmation still deleted the row");
        studio.GraphicsPlayout.Observe(new NativeGraphicsState { CoreEpoch = "probe-remove", Instances = [new NativeGraphicsInstance { InstanceId = GraphicsPlayoutService.InstanceIdFor("probe-strap", ""), Label = "Probe strap", TemplateId = "probe", Revision = 1, ProgramRevision = 1, Visibility = "visible" }] });
        await Task.Delay(150); page.UpdateLayout();
        Require(!RemoveButton().IsEnabled && Microsoft.UI.Xaml.Controls.ToolTipService.GetToolTip(RemoveButton()) as string == "On air: hide it first", "Remove is not disabled with \"On air: hide it first\" while the row is on Program");
        studio.GraphicsPlayout.Observe(new NativeGraphicsState { CoreEpoch = "probe-remove" });
        await Task.Delay(150); page.UpdateLayout();
        Require(RemoveButton().IsEnabled, "Remove stayed disabled after the row left Program");
        checks.Add("remove-asks-first-and-is-refused-while-on-air: Remove opens a confirmation naming the row, Cancel keeps the row, and while the row is on Program Remove is disabled with \"On air: hide it first\"");
        checks.Add("manage-mode-has-no-show-buttons: Manage lists the rows with move up, move down and remove and the full inspector, and offers no Show, Hide, Cue, Take, Hide all or transport button");
        // ---- P2 Task 7: Manage's slot column and show settings ----
        {
            var picker = playout.SlotPickerForProbe("probe-strap");
            Require(picker is not null && picker.ActualHeight > 0, "Manage has no slot picker on the Guest row");
            // manage-slot-column-shows-family-default
            Require(picker!.SelectedItem as string == "Automatic (Lower third)", $"The Guest row's slot column reads '{picker.SelectedItem}', expected 'Automatic (Lower third)'");
            var expectedItems = new List<string> { "Automatic (Lower third)" };
            expectedItems.AddRange(GraphicsSlots.All.Where(slot => slot != GraphicsSlots.TileNames).Select(GraphicsSlots.Label));
            Require(picker.Items.Cast<string>().SequenceEqual(expectedItems), "The slot picker lists [" + string.Join(", ", picker.Items.Cast<string>()) + "], expected Automatic then every slot but Tile names");
            Require(playout.StackBoxForProbe("probe-strap") is { ActualHeight: > 0 } stackBox && stackBox.Content as string == GraphicsOperateWords.StackInstead && stackBox.IsChecked != true, "The Guest row has no unchecked 'Stack instead' box");
            Require(playout.ReplaceTimingForProbe is { ActualHeight: > 0 } timing && timing.Items.Cast<string>().SequenceEqual(["Overlap (wipe through)", "Wait for exit"]) && timing.SelectedIndex == 0,
                "Manage's 'When replacing' picker is missing or does not read Overlap (wipe through) / Wait for exit");
            Require(playout.LowerThirdHidesTileNamesForProbe is { ActualHeight: > 0 } hides && hides.Content as string == "Lower third hides tile names" && hides.IsChecked != true,
                "Manage's 'Lower third hides tile names' box is missing or checked by default (off by default since solo names S10)");
            await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, "graphics-manage-slots.png"));
            checks.Add("manage-slot-column-shows-family-default: the Guest row's slot column reads 'Automatic (Lower third)' and lists every slot but Tile names, with Stack instead; the header carries When replacing and Lower third hides tile names");

            // manage-slot-change-leaves-program-unchanged
            string ProgramFacts() => string.Join("|", studio.GraphicsStrip.OnProgram.Concat(studio.GraphicsStrip.OnPreview).Concat(studio.GraphicsStrip.Held).Select(i => $"{i.InstanceId}:{i.Revision}:{i.Visibility}")) + "#" + studio.GraphicsStrip.OnProgram.Count;
            var programBefore = ProgramFacts(); var cardBefore = playout.RowCardForProbe("probe-strap");
            picker.SelectedIndex = expectedItems.IndexOf("Ticker");
            await Eventually(() => studio.GraphicsLibrary.Document.Playlist.Single(r => r.Id == "probe-strap").Slot == GraphicsSlots.Ticker, () => $"Choosing Ticker did not save the row's slot (status '{studio.GraphicsLibrary.Status}')");
            await Task.Delay(150); page.UpdateLayout();
            Require(picker.SelectedItem as string == "Ticker" && ReferenceEquals(playout.SlotPickerForProbe("probe-strap"), picker), "The slot picker was rebuilt or lost the Ticker choice after the save");
            new Microsoft.UI.Xaml.Automation.Peers.ToggleButtonAutomationPeer(playout.StackBoxForProbe("probe-strap")!).Toggle();
            await Eventually(() => studio.GraphicsLibrary.Document.Playlist.Single(r => r.Id == "probe-strap").Stack, "Checking Stack instead did not save");
            await Task.Delay(150); page.UpdateLayout();
            Require(studio.GraphicsLibrary.Document.Playlist.Single(r => r.Id == "probe-strap").Slot == GraphicsSlots.Ticker, "Stack instead lost the row's slot choice");
            Require(ProgramFacts() == programBefore, "A slot change moved Program or Preview: '" + programBefore + "' -> '" + ProgramFacts() + "'");
            Require(ReferenceEquals(playout.RowCardForProbe("probe-strap"), cardBefore), "A slot change rebuilt the row card");
            // The show settings save the document; the core refuses offline, which must say so and leave the saved choice alone.
            playout.ReplaceTimingForProbe.SelectedIndex = 1;
            await Eventually(() => studio.GraphicsLibrary.Document.SlotSettings?.ReplaceTiming == GraphicsSlots.Wait, () => $"Choosing Wait for exit did not save the show settings (status '{studio.GraphicsLibrary.Status}')");
            new Microsoft.UI.Xaml.Automation.Peers.ToggleButtonAutomationPeer(playout.LowerThirdHidesTileNamesForProbe).Toggle();
            await Eventually(() => studio.GraphicsLibrary.Document.SlotSettings is { ReplaceTiming: GraphicsSlots.Wait, LowerThirdSuspendsTileNames: true }, "Checking 'Lower third hides tile names' did not save");
            await Task.Delay(150); page.UpdateLayout();
            Require(ProgramFacts() == programBefore, "Changing the show's slot settings moved Program or Preview");
            await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, "graphics-manage-slots-changed.png"));
            // Put the saved choices back.
            // Quick successive choices must all land (saves are serialized): put everything back without waiting between them.
            playout.ReplaceTimingForProbe.SelectedIndex = 0;
            new Microsoft.UI.Xaml.Automation.Peers.ToggleButtonAutomationPeer(playout.LowerThirdHidesTileNamesForProbe).Toggle();
            new Microsoft.UI.Xaml.Automation.Peers.ToggleButtonAutomationPeer(playout.StackBoxForProbe("probe-strap")!).Toggle();
            picker.SelectedIndex = 0;
            await Eventually(() => studio.GraphicsLibrary.Document.Playlist.Single(r => r.Id == "probe-strap") is { Slot: null, Stack: false } && studio.GraphicsLibrary.Document.SlotSettings is { ReplaceTiming: GraphicsSlots.Overlap, LowerThirdSuspendsTileNames: false },
                "The probe could not put the slot choices back");
            checks.Add("manage-slot-change-leaves-program-unchanged: choosing a slot, Stack instead, When replacing and Lower third hides tile names saves them in the show; the picker and row card are not rebuilt and Program and Preview are exactly as before");
        }
        // ---- P3 Task 7: Manage's Scenes column, the tie picker and the conflicts line ----
        {
            var tieOriginal = studio.GraphicsLibrary.Document.Playlist.ToArray();
            static System.Text.Json.JsonElement TitleText(string value) => System.Text.Json.JsonSerializer.SerializeToElement(value);
            var docRow = new GraphicsPlaylistRow { Id = "probe-doc", Kind = GraphicsPlaylistRow.Title, Name = "Document", Slot = GraphicsSlots.LowerThird, Fields = new Dictionary<string, System.Text.Json.JsonElement> { ["title"] = TitleText("Doc") } };
            var noteRow = new GraphicsPlaylistRow { Id = "probe-note", Kind = GraphicsPlaylistRow.Title, Name = "Note", Slot = GraphicsSlots.LowerThird, Fields = new Dictionary<string, System.Text.Json.JsonElement> { ["title"] = TitleText("Note") } };
            Require(await studio.GraphicsLibrary.SavePlaylistAsync([.. tieOriginal, docRow, noteRow]), "The probe could not save the tie rows: " + studio.GraphicsLibrary.Status);
            await Eventually(() => playout.ScenesButtonForProbe("probe-doc") is { ActualHeight: > 0 }, "Manage has no Scenes column button on the Document row");
            Require(playout.ScenesButtonForProbe("probe-doc")!.Content as string == GraphicsOperateWords.AllScenes, "An untied row's Scenes button does not read 'All scenes'");
            var actions = new List<string>(); studio.GraphicsActionObserverForProbe = action => actions.Add(action);
            var programScene = studio.ActiveSceneId;
            string TieProgramFacts() => string.Join("|", studio.GraphicsStrip.OnProgram.Concat(studio.GraphicsStrip.OnPreview).Concat(studio.GraphicsStrip.Held).Select(i => $"{i.InstanceId}:{i.Revision}:{i.Visibility}")) + "#" + studio.GraphicsStrip.OnProgram.Count;
            var factsBefore = TieProgramFacts();
            async Task<GraphicsSceneTiePicker> OpenPicker(string rowId)
            {
                Invoke(playout.ScenesButtonForProbe(rowId)!);
                await Eventually(() => playout.OpenPickerForProbe is { IsLoaded: true }, "The Scenes button did not open the tie picker");
                return playout.OpenPickerForProbe!;
            }
            async Task ClosePicker(GraphicsSceneTiePicker picker)
            {
                Invoke(Descendants(picker).OfType<Button>().Single(b => b.Tag as string == "tie-cancel"));
                await Eventually(() => playout.OpenPickerForProbe is null, "Cancel did not close the tie picker");
            }
            // manage-tie-picker-guest-only-in-disabled-with-reason: a Guest row cannot be tied "only in"; the picker says why and offers All except.
            {
                var guestPicker = await OpenPicker("probe-strap");
                Require(!guestPicker.ModeForProbe(GraphicsSceneTies.Only).IsEnabled && guestPicker.ModeForProbe(GraphicsSceneTies.Except).IsEnabled && guestPicker.ModeForProbe("").IsEnabled,
                    "The Guest row's picker does not disable only 'Only in'");
                Require(Descendants(guestPicker).OfType<TextBlock>().Any(t => t.Tag as string == "tie-refusal" && t.Text.Contains("use All except", StringComparison.Ordinal)),
                    "The Guest row's picker shows no inline refusal naming All except");
                await ReviewImageWriter.SaveAsync(guestPicker, Path.Combine(directory, "graphics-manage-tie-picker-guest.png"));
                await ClosePicker(guestPicker);
                checks.Add("manage-tie-picker-guest-only-in-disabled-with-reason: a Guest row's tie picker greys 'Only in', keeps All scenes and All except, and shows the refusal 'use All except' inline");
            }
            // manage-tie-picker-only-in-saves-scene-id-and-name
            {
                var picker = await OpenPicker("probe-doc");
                picker.ModeForProbe(GraphicsSceneTies.Only).IsChecked = true;
                Require(picker.SceneBoxForProbe("interview") is { IsEnabled: true }, "'Only in' did not enable the scene boxes");
                picker.SceneBoxForProbe("interview")!.IsChecked = true;
                await Task.Delay(100);
                await ReviewImageWriter.SaveAsync(picker, Path.Combine(directory, "graphics-manage-tie-picker.png"));
                Invoke(picker.SaveForProbe);
                await Eventually(() => studio.GraphicsLibrary.Document.Playlist.Single(r => r.Id == "probe-doc").SceneTies is
                    { Mode: GraphicsSceneTies.Only, Scenes: [{ SceneId: "interview", SceneName: "Interview" }] }, () => $"Save did not store Only in Interview (status '{studio.GraphicsLibrary.Status}', error '{picker.ErrorForProbe}')");
                await Eventually(() => playout.OpenPickerForProbe is null, "Save did not close the tie picker");
                await Eventually(() => playout.ScenesButtonForProbe("probe-doc")!.Content as string == "Interview", () => $"The Scenes button reads '{playout.ScenesButtonForProbe("probe-doc")!.Content}', expected 'Interview'");
                checks.Add("manage-tie-picker-only-in-saves-scene-id-and-name: choosing Only in and ticking Interview saves {mode only, scene id interview, name Interview} on the row and the Scenes button reads 'Interview'");
            }
            // manage-tie-change-leaves-program-unchanged
            {
                await Task.Delay(300);
                Require(!actions.Contains("graphics.instance.trigger"), "A tie edit sent graphics.instance.trigger (sent: " + string.Join(", ", actions) + ")");
                Require(studio.ActiveSceneId == programScene && TieProgramFacts() == factsBefore, "A tie edit moved Program: '" + factsBefore + "' -> '" + TieProgramFacts() + "'");
                checks.Add("manage-tie-change-leaves-program-unchanged: saving ties sent no graphics.instance.trigger (sent: " + (actions.Count == 0 ? "nothing" : string.Join(", ", actions.Distinct())) + "), the Program scene and the strip are exactly as before");
            }
            // manage-tie-conflict-line-names-both-rows
            {
                Require(await studio.GraphicsLibrary.SaveRowTiesAsync("probe-note", new GraphicsSceneTies { Mode = GraphicsSceneTies.Only, Scenes = [new("interview", "Interview")] }), "The probe could not tie the Note row: " + studio.GraphicsLibrary.Status);
                await Eventually(() => playout.TieConflictsForProbe.Contains("Document", StringComparison.Ordinal) && playout.TieConflictsForProbe.Contains("Note", StringComparison.Ordinal),
                    () => $"The conflicts line reads '{playout.TieConflictsForProbe}'");
                var line = playout.TieConflictsForProbe;
                Require(line.Contains("Interview", StringComparison.Ordinal) && line.Contains("only Document enters", StringComparison.Ordinal), "The conflicts line does not name the scene and the winning row: " + line);
                await Task.Delay(150); page.UpdateLayout();
                await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, "graphics-manage-tie-scenes-column.png"));
                checks.Add("manage-tie-conflict-line-names-both-rows: two 'Only in Interview' rows in the Lower third slot show '" + line + "' under the header");
            }
            studio.GraphicsActionObserverForProbe = null;
            Require(await studio.GraphicsLibrary.SavePlaylistAsync(tieOriginal), "The probe could not restore its playlist after the tie checks: " + studio.GraphicsLibrary.Status);
            playout.SelectRow("probe-strap"); await Task.Delay(150); page.UpdateLayout();
        }
        // ---- P3 Task 8: Shot layouts can travel as scene ties (the offer is never silent) ----
        {
            var offerRowsBefore = studio.GraphicsLibrary.Document.Playlist.ToArray(); var offerLayoutsBefore = studio.GraphicsLibrary.Document.ShotLayouts.ToArray();
            var flagBefore = studio.GraphicsLibrary.Document.TileNamesMigrated;
            var sceneA = studio.Scenes[0]; var sceneB = studio.Scenes[1];
            static System.Text.Json.JsonElement OfferText(string value) => System.Text.Json.JsonSerializer.SerializeToElement(value);
            var offerDoc = new GraphicsPlaylistRow { Id = "probe-doc", Kind = GraphicsPlaylistRow.Title, Name = "Document", Slot = GraphicsSlots.LowerThird, Fields = new Dictionary<string, System.Text.Json.JsonElement> { ["title"] = OfferText("Doc") } };
            var offerNote = new GraphicsPlaylistRow { Id = "probe-note", Kind = GraphicsPlaylistRow.Title, Name = "Note", Slot = GraphicsSlots.Free, Fields = new Dictionary<string, System.Text.Json.JsonElement> { ["title"] = OfferText("Note") },
                SceneTies = new GraphicsSceneTies { Mode = GraphicsSceneTies.Only, Scenes = [new GraphicsSceneTie(sceneA.Id, sceneA.Name)] } };
            ShotLayout[] offerLayouts = [new() { Id = "probe-offer", Name = "Probe offer", SceneId = sceneA.Id, RowIds = ["probe-doc"] },
                new() { Id = "probe-offer-2", Name = "Probe offer two", SceneId = sceneB.Id, RowIds = ["probe-note"] }];
            // The flag is set so the Tile names migration has "run"; the offer waits for it.
            Require(await studio.GraphicsLibrary.SavePlaylistAsync([.. offerRowsBefore, offerDoc, offerNote], offerLayouts, tileNamesMigrated: true, sceneTieOfferDismissed: false), "The probe could not save the offer fixture: " + studio.GraphicsLibrary.Status);
            page.Width = 1560; page.Height = 772;
            await Task.Delay(150); playout.Refresh(); page.UpdateLayout();
            ContentDialog? FindOfferDialog() => VisualTreeHelper.GetOpenPopupsForXamlRoot(page.XamlRoot).Where(popup => popup.IsOpen).Select(popup => popup.Child).Where(child => child is not null)
                .SelectMany(child => Descendants(child).Prepend(child)).OfType<ContentDialog>().FirstOrDefault(d => d.Title as string == GraphicsPlayoutControl.OfferDialogTitle);
            string DocumentJson() => System.Text.Json.JsonSerializer.Serialize(studio.GraphicsLibrary.Document);
            string OfferProgramFacts() => string.Join("|", studio.GraphicsStrip.OnProgram.Concat(studio.GraphicsStrip.OnPreview).Concat(studio.GraphicsStrip.Held).Select(i => $"{i.InstanceId}:{i.Revision}:{i.Visibility}")) + "#" + studio.GraphicsStrip.OnProgram.Count;
            var documentBefore = DocumentJson(); var documentObject = studio.GraphicsLibrary.Document;
            var programFacts = OfferProgramFacts();
            var programScene = studio.ActiveSceneId;

            // manage-scene-tie-offer-lists-layouts-unchecked
            await Eventually(() => playout.OfferNoticeVisibilityForProbe == Visibility.Visible && playout.OfferReviewForProbe is { ActualHeight: > 0 }, "Manage did not show the scene tie notice");
            Require(Descendants(playout).OfType<TextBlock>().Any(t => t.Text == GraphicsPlayoutControl.OfferNoticeText && t.ActualHeight > 0), "The notice does not say 'Shot layouts can travel as scene ties.'");
            Invoke(playout.OfferReviewForProbe!);
            await Eventually(() => FindOfferDialog() is { IsLoaded: true }, "Review did not open 'Scene ties from shot layouts'");
            var offerDialog = FindOfferDialog()!;
            var boxes = Descendants(offerDialog).OfType<CheckBox>().ToArray();
            Require(boxes.Length == 2 && boxes.All(b => b.IsChecked == false), $"The offer should list two unchecked layouts, found {boxes.Length} ({string.Join(",", boxes.Select(b => b.IsChecked))})");
            Require(boxes[0].Content as string == $"Probe offer ({sceneA.Name})" && boxes[1].Content as string == $"Probe offer two ({sceneB.Name})", "The offer's layout labels are wrong: " + string.Join(" | ", boxes.Select(b => b.Content)));
            var notes = Descendants(offerDialog).OfType<TextBlock>().Select(t => t.Text).ToArray();
            Require(notes.Contains($"Document will hide when you cut away from {sceneA.Name}; today it stays up."), "The offer does not carry the 'will hide when you cut away' note for Document: " + string.Join(" | ", notes));
            Require(notes.Contains(GraphicsPlayoutControl.OfferFlagNote), "The offer does not say that unticked layouts are not offered again");
            foreach (var label in new[] { "Convert selected", "Not now", "Don" + (char)39 + "t ask again" })
                Require(Descendants(offerDialog).OfType<Button>().Any(b => b.Content as string == label && b.ActualHeight > 0), $"The offer dialog has no '{label}' button");
            await Task.Delay(100);
            await ReviewImageWriter.SaveAsync(offerDialog, Path.Combine(directory, "graphics-scene-tie-offer.png"));
            offerDialog.Hide();
            await Eventually(() => FindOfferDialog() is null, "Not now did not close the offer");
            checks.Add("manage-scene-tie-offer-lists-layouts-unchecked: Manage shows 'Shot layouts can travel as scene ties.' with Review; the dialog lists each layout with an unchecked box, its 'will hide when you cut away' note, and the buttons Convert selected, Not now and Don't ask again");

            // scene-tie-offer-never-applies-on-load: the offer, opening it and Not now write nothing (document unchanged) and move nothing on air.
            Require(ReferenceEquals(documentObject, studio.GraphicsLibrary.Document) && DocumentJson() == documentBefore, "Opening the offer and Not now changed the saved show");
            Require(studio.GraphicsLibrary.Document.Playlist.Single(r => r.Id == "probe-doc").SceneTies is null && !studio.GraphicsLibrary.Document.SceneTieOfferDismissed, "The offer applied or dismissed itself");
            Require(playout.OfferNoticeVisibilityForProbe == Visibility.Visible, "Not now hid the notice for good");
            checks.Add("scene-tie-offer-never-applies-on-load: loading the show, opening the offer and choosing Not now leave the saved show exactly as it was (same document, no tie, no flag) and the notice stays");

            // manage-layout-hint-also-brings-tied: the layout editor says what the scene's tied graphics do on this layout's Take.
            Invoke(Button(playout, "Edit layouts"));
            ContentDialog? editor = null;
            await Eventually(() => (editor = VisualTreeHelper.GetOpenPopupsForXamlRoot(page.XamlRoot).Where(popup => popup.IsOpen).Select(popup => popup.Child).Where(child => child is not null)
                .SelectMany(child => Descendants(child).Prepend(child)).OfType<ContentDialog>().FirstOrDefault(d => d.Title as string == "Edit Shot Layout")) is { IsLoaded: true }, "The layout editor did not open");
            Require(Descendants(editor!).OfType<TextBlock>().Any(t => t.Tag as string == "layout-hint" && t.Visibility == Visibility.Visible && t.Text == $"Also brings Note, tied to {sceneA.Name}."),
                "The layout editor hint reads '" + string.Join(" | ", Descendants(editor!).OfType<TextBlock>().Where(t => t.Tag as string == "layout-hint").Select(t => t.Text)) + "'");
            editor!.Hide();
            await Eventually(() => VisualTreeHelper.GetOpenPopupsForXamlRoot(page.XamlRoot).All(popup => !popup.IsOpen || !Descendants(popup.Child).Prepend(popup.Child).OfType<ContentDialog>().Any()), "The layout editor did not close");
            await Task.Delay(500); page.UpdateLayout();
            checks.Add("manage-layout-hint-also-brings-tied: a layout on a scene with a tied row the layout does not carry shows 'Also brings Note, tied to <scene>.' under it in the layout editor");

            // Convert selected: one layout, one save (rows, layouts, flag); Program untouched.
            Invoke(playout.OfferReviewForProbe!);
            await Eventually(() => FindOfferDialog() is { IsLoaded: true }, "Review did not reopen");
            var again = FindOfferDialog()!;
            Descendants(again).OfType<CheckBox>().First().IsChecked = true;
            Invoke(Button(again, "Convert selected"));
            await Eventually(() => studio.GraphicsLibrary.Document.SceneTieOfferDismissed && studio.GraphicsLibrary.Document.Playlist.Single(r => r.Id == "probe-doc").SceneTies is { Mode: GraphicsSceneTies.Only }, () => $"Convert selected did not save the tie (status '{studio.GraphicsLibrary.Status}')");
            var converted = studio.GraphicsLibrary.Document;
            Require(converted.Playlist.Single(r => r.Id == "probe-doc").SceneTies!.Scenes.Single() == new GraphicsSceneTie(sceneA.Id, sceneA.Name), "The converted row is not tied to the layout's scene");
            Require(converted.ShotLayouts.Single(l => l.Id == "probe-offer").RowIds.Count == 0 && converted.ShotLayouts.Single(l => l.Id == "probe-offer-2").RowIds.SequenceEqual(["probe-note"]), "Convert trimmed the wrong layouts");
            Require(studio.ActiveSceneId == programScene && OfferProgramFacts() == programFacts, "Converting moved Program or Preview");
            await Eventually(() => playout.OfferNoticeVisibilityForProbe == Visibility.Collapsed, "The notice stayed after the offer was answered");
            checks.Add("manage-scene-tie-offer-convert-selected-saves-and-leaves-program: Convert selected on one layout ties its row to the scene, trims only that layout, sets the flag in one save, hides the notice and leaves Program and Preview exactly as before");

            Require(await studio.GraphicsLibrary.SavePlaylistAsync(offerRowsBefore, offerLayoutsBefore, tileNamesMigrated: flagBefore, sceneTieOfferDismissed: false), "The probe could not restore the show after the offer checks: " + studio.GraphicsLibrary.Status);
            await Task.Delay(150); playout.Refresh(); page.UpdateLayout();
        }
        await CheckShowFileAsync(page, studio, playout, checks, directory);
        // ---- P2 Task 8: the one-time Tile names migration lists the layouts it changed ----
        {
            // manage-migration-notice-lists-changed-layouts: a show saved before Tile names (a Guest layout on a scene that routes two or more
            // people, the flag unset) is migrated once when the library and scenes are known; Manage names the changed layouts and the row appears.
            var original = studio.GraphicsLibrary.Document.Playlist.ToArray();
            var sceneWithPeople = studio.Scenes.Select(scene => (scene.Id, People: studio.PersonRoutesInScene(scene.Id))).FirstOrDefault(scene => scene.People >= 2);
            Require(sceneWithPeople.Id is { Length: > 0 }, "No probe scene routes two or more people: " + string.Join(", ", studio.Scenes.Select(scene => scene.Id + "=" + studio.PersonRoutesInScene(scene.Id))));
            var multi = new ShotLayout { Id = "probe-multi", Name = "Probe multi", SceneId = sceneWithPeople.Id, RowIds = ["probe-strap"] };
            var solo = new ShotLayout { Id = "probe-solo", Name = "Probe solo", SceneId = "", RowIds = ["probe-strap"] };
            Require(await studio.GraphicsLibrary.SavePlaylistAsync(original, [multi, solo], tileNamesMigrated: false), "The probe could not save the pre-migration show: " + studio.GraphicsLibrary.Status);
            studio.TileNamesMigrationNotice = "";
            studio.MaybeMigrateTileNames();
            await Eventually(() => studio.GraphicsLibrary.Document.TileNamesMigrated && studio.TileNamesMigrationNotice.Length > 0, () => $"The migration did not run (flag={studio.GraphicsLibrary.Document.TileNamesMigrated}, status '{studio.GraphicsLibrary.Status}')");
            await Task.Delay(150); page.UpdateLayout();
            var document = studio.GraphicsLibrary.Document;
            Require(studio.TileNamesMigrationNotice.StartsWith("Tile names: changed layouts Probe multi. The previous show is saved as ", StringComparison.Ordinal) &&
                studio.TileNamesMigrationNotice.Contains(".pre-tile-names-", StringComparison.Ordinal), "The notice reads '" + studio.TileNamesMigrationNotice + "'");
            Require(document.ShotLayouts.Single(l => l.Id == "probe-multi").RowIds.SequenceEqual(["tile-names"]) && document.ShotLayouts.Single(l => l.Id == "probe-solo").RowIds.SequenceEqual(["probe-strap"]),
                "The migration changed the wrong layouts");
            Require(document.Playlist.Count(r => r.Kind == GraphicsPlaylistRow.TileNames) == 1 && document.Playlist.Any(r => r.Id == "probe-strap"), "The Tile names row was not added once beside the Guest row");
            var noticeText = Descendants(playout).OfType<TextBlock>().FirstOrDefault(t => t.Text == studio.TileNamesMigrationNotice && t.ActualHeight > 0);
            Require(noticeText is not null, "Manage does not show the Tile names notice");
            Require(Descendants(playout).OfType<Button>().Any(b => Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(b) == "Dismiss Tile names notice" && b.ActualHeight > 0), "The Tile names notice has no Dismiss button");
            await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, "graphics-manage-tile-names-notice.png"));
            Invoke(Descendants(playout).OfType<Button>().Single(b => Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(b) == "Dismiss Tile names notice"));
            await Eventually(() => studio.TileNamesMigrationNotice.Length == 0, "Dismiss did not clear the Tile names notice");
            await Task.Delay(150); page.UpdateLayout();
            Require(Descendants(playout).OfType<Border>().Single(b => b.Tag as string == "tile-names-migration-notice").Visibility == Visibility.Collapsed, "Dismiss did not hide the Tile names notice");
            Require(studio.GraphicsLibrary.Document.TileNamesMigrated, "Dismissing the notice cleared the saved migration flag");
            checks.Add("manage-migration-notice-lists-changed-layouts: a show saved with a Guest layout on a multi-person scene is migrated once; Manage lists \"Tile names: changed layouts Probe multi.\" and the pre-migration backup file with Dismiss (session only), the one-guest layout is untouched, and the Tile names row appears beside the Guest row");
            // Put the probe's own playlist back (the saved flag stays set, so nothing migrates again).
            Require(await studio.GraphicsLibrary.SavePlaylistAsync(original, []), "The probe could not restore its playlist: " + studio.GraphicsLibrary.Status);
            playout.SelectRow("probe-strap"); await Task.Delay(150); page.UpdateLayout();
        }
        TextBox? Location() => Descendants(playout).OfType<TextBox>().SingleOrDefault(t => Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(t) == "Row variable location");
        await Eventually(() => Location() is { ActualHeight: > 0 }, "Operate's row inspector has no box for the design's location variable");
        var box = Location()!;
        Require(box.Header as string == "Location" && box.MaxLength == 40 && box.Text == "Oslo", $"The location box is wrong (header='{box.Header}', max={box.MaxLength}, text='{box.Text}')");
        Require(Descendants(playout).OfType<TextBox>().Any(t => t.Header as string == "Title line" && t.IsReadOnly), "The Guest row's Title line is not the read-only Sources text");
        await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, "graphics-operate-row-variable.png"));
        checks.Add("Operate: a Guest design row with an extra text variable shows a Location box (max 40, row value) beside the Sources title line");
        // Re-review m1: a saved value updates the box in place; the inspector is not rebuilt (a rebuild would drop focus).
        var saved = studio.GraphicsLibrary.Document.Playlist.Single();
        Require(await studio.GraphicsLibrary.SavePlaylistAsync([GraphicsRowFields.WithText(saved, "location", "Bergen")]), "The probe row could not be re-saved: " + studio.GraphicsLibrary.Status);
        await Eventually(() => box.Text == "Bergen", () => $"The Location box did not show the saved value (text='{box.Text}')");
        Require(ReferenceEquals(Location(), box), "Saving a row value rebuilt the inspector instead of updating the box in place");
        checks.Add("Operate: a saved row value updates the Location box in place, without rebuilding the inspector");
        Require(await studio.GraphicsLibrary.AddSourceColumnAsync("office"), "The probe could not add Office.");
        await Eventually(() => Descendants(playout).OfType<ComboBox>().Any(c => c.Header as string == "Location source"),
            "Operate did not offer a Sources column for Location.");
        Require(Descendants(playout).OfType<DropDownButton>().Any(button => button.Content as string == "Names list…"),
            "A design row could not open the names-list editor from Operate.");
        var source = Descendants(playout).OfType<ComboBox>().Single(c => c.Header as string == "Location source");
        source.SelectedItem = "Office";
        await Eventually(() => studio.GraphicsLibrary.Document.Playlist.Single().SourceMappings.GetValueOrDefault("location") == "office",
            "Operate did not save the Location mapping.");
        foreach (var (width, height, label) in new[] { (1320d, 640d, "1360x768"), (1560d, 772d, "1600x900") })
        {
            page.Width = width; page.Height = height;
            await Task.Delay(80); page.UpdateLayout();
            Require(Descendants(playout).OfType<ComboBox>().Any(c => c.Header as string == "Location source" && c.ActualHeight > 0),
                "The Location mapping control did not lay out.");
            await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, $"graphics-operate-source-mapping-{label}.png"));
        }
        checks.Add("Operate saves the selected Sources column for the pinned Location variable.");
        Require(await studio.GraphicsLibrary.SavePlaylistAsync([]), "The probe playlist could not be cleared");
        if (before is not null) studio.GraphicsWorkspace.Observe(before);
        studio.GraphicsMode = mode; await Task.Delay(80); page.UpdateLayout();
    }
    private static async Task CheckAutomationEditingAsync(Window window, StudioViewModel studio, List<string> checks)
    {
        var rule = new GraphicsAutomationRule { Id="rule-a", InstanceId="intro", SourceId="guest-a" };
        var state = new NativeGraphicsState { CoreEpoch="automation-ui", Instances=[new() {InstanceId="intro",TemplateId="compact-solid",Label="Introduction"}],
            Automation=new() {Mode="automatic",Configuration=new() {Rules=[rule]}},
            Sources=[new() {DisplayName="Alice",VideoOn=true,Identity=new() {SourceId="guest-a",InstanceId="camera-a",ProcessEpoch="automation-ui",Generation=1}}] };
        studio.GraphicsWorkspace.Observe(state);
        var control = new GraphicsAutomationControl(studio);
        window.Content = new ScrollViewer {Content=control};
        await Eventually(()=>control.IsLoaded);
        foreach(var expander in Descendants(control).OfType<Expander>().ToArray())expander.IsExpanded=true;
        await Eventually(()=>Descendants(control).OfType<SliderValueControl>().Any(s=>s.Header=="Subject dwell"));
        var mode=Descendants(control).OfType<ComboBox>().Single(c=>c.Header as string=="Mode");
        var subject=Descendants(control).OfType<ComboBox>().Single(c=>c.Header as string=="Subject");
        var dwell=Descendants(control).OfType<SliderValueControl>().Single(s=>s.Header=="Subject dwell");
        Require(mode.SelectedItem as string=="Automatic", "Mode selector did not reflect observed native Automatic mode");
        state=state with {Automation=state.Automation! with {Mode="rehearsal"}};
        studio.GraphicsWorkspace.Observe(state);control.Refresh();
        Require(mode.SelectedItem as string=="Rehearsal", "External native mode change did not refresh clean selector");
        mode.SelectedIndex=0;
        state=state with {Automation=state.Automation! with {Armed=true}};
        studio.GraphicsWorkspace.Observe(state);control.Refresh();
        Require(mode.SelectedItem as string=="Manual", "Runtime refresh erased unsent mode selection");
        Invoke(Button(control,"Discard edits and reload current settings"));
        await Eventually(()=>mode.SelectedItem as string=="Rehearsal");
        dwell.Value=3.5;
        state=state with {Sources=[]};
        studio.GraphicsWorkspace.Observe(state);control.Refresh();
        Require(dwell.Value==3.5 && subject.SelectedItem?.ToString()=="Unavailable source · guest-a", "Roster refresh erased pending dwell or silently substituted an automatic subject");
        Require(!Button(control,"Arm").IsEnabled && !Button(control,"Save rule configuration").IsEnabled,"Pending form edits can be mistaken for saved or armed rules");
        state=state with {Automation=state.Automation! with {Revision=2,Configuration=new() {Rules=[rule with {DwellMs=5000}]}}};
        studio.GraphicsWorkspace.Observe(state);control.Refresh();
        Require(dwell.Value==3.5 && !Button(control,"Apply rule — disarmed").IsEnabled,"Concurrent rule edit was overwritten or pending conflicting edits can be applied");
        Invoke(Button(control,"Discard edits and reload current settings"));
        await Eventually(()=>dwell.Value==5);
        Require(subject.SelectedItem?.ToString()=="Unavailable source · guest-a", "Reload lost the explicit unavailable guest binding");
        checks.Add("compiled automation editor follows native mode, retains unsent mode/rule edits and missing guest identity, blocks conflicts/arming/save, and explicitly reloads newer settings without sending media commands");
    }
    private static async Task CheckBusyTextBindingAsync(Window window, List<string> checks)
    {
        var text = new TextBox { Text="Before", Header="Isolated pending edit" };
        window.Content = new StackPanel { Children = { text } };
        await Eventually(()=>text.IsLoaded);
        var stored = "Before"; var editable = false; var writes = 0;
        using var binding = new GraphicsTextFieldBinding(text, ()=>stored, value=> {
            if (!editable) return false;
            stored=value; writes++; return true;
        }, ()=>{}, ()=>{});
        text.Text="Pending user edit";
        binding.Refresh(); await Task.Delay(50);
        Require(stored=="Before" && text.Text=="Pending user edit","A busy model discarded pending text");
        editable=true; binding.Refresh();
        await Eventually(()=>stored=="Pending user edit","Pending text did not commit after the model became editable");
        binding.Refresh(); await Task.Delay(50);
        Require(writes==1,"Model refresh echoed text back as another edit");
        binding.Dispose(); text.Text="Retired callback"; await Task.Delay(50);
        Require(stored=="Pending user edit","Disposed text binding wrote into the model");
        checks.Add("busy sessions retain pending input, retry once editable, avoid model echo and reject disposed callbacks");
    }
    private static async Task CheckSocialReviewAsync(Window window, OverlaysPage page, StudioViewModel studio, List<string> checks, string directory, string provider)
    {
        await studio.GraphicsSocialReview.SelectProviderAsync(provider);
        var review = studio.GraphicsSocialReview.Playout;
        var source = await review.ConnectAsync(provider);
        var first = (await review.ReceiveAsync(source, "first", "Synthetic host", "A reviewed chat message stays private until Show."))!;
        await review.ReceiveAsync(source, "second", "Synthetic guest", "This message has no approval.");
        var priorWidth = page.Width;
        var priorHeight = page.Height;
        GraphicsSocialReviewDialog? dialog = null;
        try
        {
            foreach (var (width, height, suffix) in new[] { (1320d, 640d, "1360x768"), (1560d, 772d, "1600x900") })
            {
                var windowWidth = (int)width + 40;
                var windowHeight = suffix == "1360x768" ? 768 : 900;
                window.AppWindow.MoveAndResize(new RectInt32(-20000, -20000, windowWidth, windowHeight));
                // Headless Windows can clamp the requested outer window to its desktop.
                // Use the scenario's client budget and check the actual dialog viewport below.
                page.Width = width; page.Height = height;
                page.UpdateLayout();
                Invoke(Button(page, "Social review…"));
                await Eventually(() => (dialog = VisualTreeHelper.GetOpenPopupsForXamlRoot(page.XamlRoot)
                    .Select(p => p.Child).Where(child => child is not null)
                    .SelectMany(child => Descendants(child).Prepend(child)).OfType<GraphicsSocialReviewDialog>().FirstOrDefault()) is { IsLoaded: true },
                    "Social review did not open from Operate.");
                var panel = dialog!;
                Require(Descendants(panel).OfType<TextBlock>().Any(text => text.Text == "Selected source\n" + studio.GraphicsSocialReview.SourceLabel),
                    "The connected source is not pinned independently of editable connection inputs.");
                var rows = Descendants(panel).OfType<ListView>().Single();
                var approved = rows.Items.OfType<ListViewItem>().Single(row => row.Tag is GraphicsSocialItem item && item.Key == first.Key);
                var pending = rows.Items.OfType<ListViewItem>().Single(row => row.Tag is GraphicsSocialItem item && item.Key.Id == "second");
                var show = Button(panel, "Show approved");
                Require(!show.IsEnabled, "Social review can show an item without a selection.");
                rows.SelectedItem = pending;
                Require(!show.IsEnabled, "An unapproved message can be shown.");
                rows.SelectedItem = approved;
                var approve = Button(panel, "Approve");
                if (approve.IsEnabled) Invoke(approve);
                await Eventually(() => show.IsEnabled, "The approved exact message could not be selected to Show.");
                var input = Descendants(panel).OfType<TextBox>().Single(box => box.Header?.ToString() ==
                    (provider == "Twitch" ? "Twitch channel name" : "Public YouTube video ID"));
                var savedInput = input.Text;
                input.Text = provider == "Twitch" ? "anotherchannel" : "aaaaaaaaaaa";
                Require(Descendants(panel).OfType<TextBlock>().Any(text => text.Text == "Selected source\n" + studio.GraphicsSocialReview.SourceLabel)
                    && show.IsEnabled && review.Items.All(item => item.Key.Source == source),
                    "Editing the next connection input changed the current queue's source label or approval.");
                input.Text = savedInput;
                Require(Descendants(panel).OfType<TextBlock>().Any(text => text.Text.Contains(first.Message, StringComparison.Ordinal)),
                    "The private review did not show the text being approved.");
                Require(Descendants(panel).OfType<TextBlock>().Any(text => text.Text.Contains(provider + " · " + first.Author, StringComparison.Ordinal)),
                    "Provider attribution was not visible with the reviewed text.");
                panel.UpdateLayout();
                await Eventually(() => show.ActualHeight > 0, $"Show approved has no visible control at {suffix}.");
                await ReviewImageWriter.SaveAsync(panel, Path.Combine(directory, $"graphics-social-review-{provider.ToLowerInvariant()}-{suffix}.png"));
                var content = (ScrollViewer)panel.Content;
                var showBottom = show.TransformToVisual(content).TransformPoint(new(0, 0)).Y + show.ActualHeight;
                Require(content.ActualWidth > 0 && content.ActualWidth <= width &&
                    content.ViewportHeight > 0 && content.ViewportHeight <= height - 100 &&
                    showBottom <= content.ViewportHeight + 1,
                    $"Social review at {suffix} has a {content.ActualWidth:0}×{content.ViewportHeight:0} viewport and Show ends at {showBottom:0}px.");

                if (suffix == "1600x900")
                {
                    var edited = await review.ReceiveAsync(source, first.Key.Id, first.Author, "The provider edited this message.");
                    Require(edited is not null && edited.Key != first.Key, "The edit did not create a fresh review revision.");
                    await Eventually(() => rows.SelectedItem is null && !show.IsEnabled,
                        "An edited message kept its previous selection or Show eligibility.");
                    rows.SelectedItem = rows.Items.OfType<ListViewItem>().Single(row =>
                        row.Tag is GraphicsSocialItem item && item.Key == edited!.Key);
                    Require(approve.IsEnabled && !show.IsEnabled, "An edited message did not require fresh approval.");
                }
                panel.Hide();
                await Eventually(() => Button(page, "Social review…").IsEnabled, "Social review did not close.");
                dialog = null;
                var host = window.AppWindow.Size;
                checks.Add($"{provider} social review at {suffix} fits the dialog viewport and requires an approved selection before Show (host {host.Width}×{host.Height}).");
            }
            await studio.GraphicsSocialReview.SelectProviderAsync(provider == "Twitch" ? "YouTube" : "Twitch");
            Require(!review.IsConnected && review.Items.Count == 0 && !review.Approve(first.Key),
                "Provider replacement preserved approval from the old session.");
        }
        finally
        {
            dialog?.Hide();
            window.AppWindow.MoveAndResize(new RectInt32(-20000, -20000, 1920, 1080));
            page.Width = priorWidth;
            page.Height = priorHeight;
            await review.DisconnectAsync();
        }
    }

    private static Button Button(DependencyObject root,string name)=>Descendants(root).OfType<Button>().Single(b=>b.Content?.ToString()==name || Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(b)==name);
    private static void Invoke(Button button)=>((IInvokeProvider)new ButtonAutomationPeer(button).GetPattern(PatternInterface.Invoke)).Invoke();
    private static IEnumerable<DependencyObject> Descendants(DependencyObject root) { for(var i=0;i<VisualTreeHelper.GetChildrenCount(root);i++) {var child=VisualTreeHelper.GetChild(root,i);yield return child;foreach(var descendant in Descendants(child))yield return descendant;} }
    private static void Require(bool value,string reason) {if(!value)throw new InvalidOperationException(reason);}
    // Reason is evaluated after the wait, so a timeout reports the state it timed out in (#970).
    // #1661: bounded at the shared default, and a stall names the probe line and the reason (ProbeWaits).
    private static Task Eventually(Func<bool> predicate, Func<string> reason, [System.Runtime.CompilerServices.CallerFilePath] string file = "", [System.Runtime.CompilerServices.CallerLineNumber] int line = 0) =>
        ProbeWaits.UntilAsync(predicate, "graphics workspace", reason, file: file, line: line);
    private static Task Eventually(Func<bool> predicate, string reason="Compiled Graphics controls did not load", [System.Runtime.CompilerServices.CallerArgumentExpression(nameof(predicate))] string condition = "", [System.Runtime.CompilerServices.CallerFilePath] string file = "", [System.Runtime.CompilerServices.CallerLineNumber] int line = 0) =>
        ProbeWaits.UntilAsync(predicate, reason + " (" + condition + ")", file: file, line: line);
}
