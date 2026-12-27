using System.Diagnostics;
using System.Text.Json;
using CoreVideoPro.MediaCore.Contracts;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.Views;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Xaml.Media;
using Windows.Graphics;

namespace CoreVideoPro.WinUI.Services;

// Full compiled Studio geometry, not a cropped Graphics page. Owns an isolated
// offscreen window and never starts a core, outputs, meeting or desktop input.
internal static partial class StudioWorkspaceLayoutProbe
{
    internal static async Task CheckAsync(Window window, List<string> checks, string directory)
    {
        var previous = Environment.GetEnvironmentVariable("COREVIDEO_GRAPHICS_DOCUMENT_PATH");
        Environment.SetEnvironmentVariable("COREVIDEO_GRAPHICS_DOCUMENT_PATH", Path.Combine(directory, "isolated-" + Guid.NewGuid().ToString("N") + ".json"));
        try
        {
            await using var studio = new StudioViewModel(StudioStartupBootstrap.Create(new InMemoryProductionOutputPreferencesStore(), CoreVideoPro.Licensing.LaunchLicence.NotEnforced, startInteractiveServices: false));
            studio.TryCreateNamedScene("tiles", "CoreVideo Tiles", out _);
            var tilesSceneId = studio.PreviewSceneId;
            var originalProgram = studio.ActiveSceneId;
            studio.ActiveTab = CoreVideoPro.WinUI.Models.StudioTab.Studio;
            if (!studio.ShowGraphicsPanel) throw new InvalidOperationException("The Studio graphics rail must be expanded by default");
            var page = new StudioWorkspace { ViewModel = studio, RequestedTheme = ElementTheme.Dark };
            window.Content = page;
            window.AppWindow.MoveAndResize(new RectInt32(-20000, -20000, 1920, 1080));
            window.AppWindow.Show(false);
            var watch = Stopwatch.StartNew();
            while (!page.IsLoaded && watch.Elapsed < TimeSpan.FromSeconds(10)) await Task.Delay(30);
            if (!page.IsLoaded) throw new InvalidOperationException("Studio did not load");
            if (Math.Abs(page.XamlRoot.RasterizationScale-1)>0.001) throw new InvalidOperationException("Studio fit qualification requires 100% scaling; observed " + page.XamlRoot.RasterizationScale);
            var failures = new List<string>();
            var metrics = new List<object>();
            // rail-visible-on-cold-launch: a fresh profile opens Studio with the rail expanded at its 380 px default.
            page.UpdateLayout();
            var coldRail = Descendants(page).OfType<Controls.GraphicsRailControl>().FirstOrDefault();
            if (coldRail is null || !Visible(coldRail) || coldRail.IsCollapsedForProbe || Math.Abs(coldRail.ActualWidth - 380) > 1)
                failures.Add($"rail-visible-on-cold-launch: the graphics rail is not visible at 380 px on a fresh profile (found {(coldRail is null ? "no rail" : $"{coldRail.ActualWidth:F0} px, collapsed={coldRail.IsCollapsedForProbe}, visible={Visible(coldRail)}")})");
            checks.Add("rail-visible-on-cold-launch: the Studio graphics rail is expanded at 380 px on a fresh profile");
            foreach (var (width, height) in new[] { (1904, 1000), (1600, 900), (1424, 860), (1360, 768) })
            {
                page.Width = width; page.Height = height;
                page.HorizontalAlignment = HorizontalAlignment.Left; page.VerticalAlignment = VerticalAlignment.Top;
                await Task.Delay(150); page.UpdateLayout();
                var footer = (FrameworkElement)page.FindName("ProductionFooter");
                var outputs = (FrameworkElement)page.FindName("FooterOutputs");
                var transport = (FrameworkElement)page.FindName("FooterTransport");
                var o = outputs.TransformToVisual(page).TransformPoint(new(0, 0));
                var t = transport.TransformToVisual(page).TransformPoint(new(0, 0));
                metrics.Add(new {width,height,group="footer",outputsWidth=outputs.DesiredSize.Width,transportWidth=transport.DesiredSize.Width});
                if (Math.Min(o.X + outputs.ActualWidth, t.X + transport.ActualWidth) - Math.Max(o.X, t.X) > 1 &&
                    Math.Min(o.Y + outputs.ActualHeight, t.Y + transport.ActualHeight) - Math.Max(o.Y, t.Y) > 1)
                    failures.Add($"{width}x{height}: outputs and transport overlap");
                if (width >= 1600 && Math.Abs(o.Y + outputs.ActualHeight - t.Y - transport.ActualHeight) > 1)
                    failures.Add($"{width}x{height}: outputs and transport must share one row");
                studio.ProgramBlackoutLabel = "Restoring picture";
                var savedHealth = new[] {"ProgramOutputHealth","StreamOutputHealth","RecordOutputHealth"}.ToDictionary(name => name, name => ((Microsoft.UI.Xaml.Controls.TextBlock)page.FindName(name)).Text);
                foreach(var name in new[] {"ProgramOutputHealth","StreamOutputHealth","RecordOutputHealth"})
                    ((Microsoft.UI.Xaml.Controls.TextBlock)page.FindName(name)).Text="Waiting for destination connection and source readiness";
                page.UpdateLayout();
                var after=transport.TransformToVisual(page).TransformPoint(new(0,0));
                if(Math.Abs(after.X-t.X)>1 || Math.Abs(after.Y-t.Y)>1)failures.Add($"{width}x{height}: live status text moved the transport controls");
                if(((Microsoft.UI.Xaml.Controls.ScrollViewer)page.FindName("FooterTelemetry")).ScrollableWidth>1)failures.Add($"{width}x{height}: output health or audio controls need horizontal scrolling");
                var controls = Descendants(footer).OfType<ButtonBase>().Where(Visible).Where(e => e.ActualWidth > 0 && e.ActualHeight > 0).ToArray();
                var actionRow = (FrameworkElement)page.FindName("FooterOutputActions");
                if (Math.Abs(actionRow.ActualHeight - 48) > 1) failures.Add($"{width}x{height}: output actions are not a single 48px row");
                var telemetry = (FrameworkElement)page.FindName("FooterTelemetry");
                var headings = Descendants(telemetry).OfType<Microsoft.UI.Xaml.Controls.TextBlock>()
                    .Where(text => text.Text is "PROGRAM" or "STREAM" or "RECORD" or "DROPPED" or "FEEDS").ToArray();
                var headingTops = headings.Select(text => text.TransformToVisual(page).TransformPoint(new(0, 0)).Y).ToArray();
                if (headings.Length != 5 || headingTops.Max() - headingTops.Min() > 1) failures.Add($"{width}x{height}: telemetry headings have inconsistent baselines");
                if (Descendants(footer).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().Any(text => text.Text == "Outputs idle")) failures.Add("Redundant persistent output summary returned");
                foreach (var control in controls)
                {
                    var point = control.TransformToVisual(page).TransformPoint(new(0, 0));
                    var name = Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(control);
                    if (name.Length == 0) name = control.Content?.ToString() ?? control.GetType().Name;
                    metrics.Add(new { width, height, name, x = point.X, y = point.Y, w = control.ActualWidth, h = control.ActualHeight });
                    if (point.X < -1 || point.Y < -1 || point.X + control.ActualWidth > width + 1 || point.Y + control.ActualHeight > height + 1)
                        failures.Add($"{width}x{height}: {name} falls outside Studio ({point.X:F0},{point.Y:F0},{control.ActualWidth:F0},{control.ActualHeight:F0})");
                }
                await CheckSceneRailReorderAsync(page, studio, failures, checks, directory, width, height, exercise: width == 1360);
                CheckMultiviewMessagePriority(page, failures, $"{width}x{height}");
                CheckDirectorHeader(page, failures, $"{width}x{height}");
                await CheckBackButtonFitsAsync(page, studio, failures, $"{width}x{height}", directory, width, height);
                checks.Add($"back-button-fits-at-{width}x{height}: the P6 Back button sits inside the nav bar without growing it, hiding the Studio button or adding scroll");
                var settingsNumbers = await CheckSettingsButtonFitsAsync(page, failures, $"{width}x{height}", directory, width, height);
                checks.Add($"settings-button-fits-at-{width}x{height}: the always-visible Settings button sits inside the nav bar, overlaps no other button, adds no tab scroll and is named Settings ({settingsNumbers})");
                checks.Add($"Multiview assignment, preparation, renderer failure and available-picture states are mutually exclusive at {width}x{height}");
                foreach (var entry in savedHealth) ((Microsoft.UI.Xaml.Controls.TextBlock)page.FindName(entry.Key)).Text = entry.Value;
                studio.ProgramBlackoutLabel = "Fade to Black";
                studio.Transport.ApplySnapshot(new NativeMediaCoreStateSnapshot(), false, false, "1080p60", false);
                await Task.Delay(30); page.UpdateLayout();
                await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, $"studio-{width}x{height}.png"));
                checks.Add($"Full Studio: {controls.Length} footer actions contained, outputs/transport disjoint, FTB and status labels bounded at {width}x{height}; raster scale {page.XamlRoot.RasterizationScale}; native video pixels excluded");
            }
            await CheckTakingLabelFitsAsync(page, studio, failures, checks, directory);
            await CheckTransitionLabelFitsAsync(page, studio, failures, checks, directory);
            studio.EditTiles(tilesSceneId);
            await Task.Delay(150); page.UpdateLayout();
            var tilesPage = Descendants(page).OfType<SourcesPage>().Single();
            if (studio.PreviewSceneId != tilesSceneId || studio.ActiveSceneId != originalProgram || tilesPage.Workspace?.IsWallSelected != true)
                failures.Add("Edit Tiles did not open the selected wall while preserving Program");
            checks.Add("Edit Tiles opens the chosen wall inspector without taking it to Program");
            studio.ActiveTab = CoreVideoPro.WinUI.Models.StudioTab.Studio;
            studio.ProgramBlackout = true; studio.ProgramBlackoutLabel = "BLACK · Restore";
            await Task.Delay(30); page.UpdateLayout();
            await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, "studio-ftb-active.png"));
            studio.ProgramBlackout = false; studio.ProgramBlackoutLabel = "Fade to Black";
            await CheckProgramBlackoutRefusalBarAsync(page, studio, failures, checks, directory);
            await CheckLicenceBarsAsync(page, studio, failures, checks, directory);
            page.Width = 1424; page.Height = 860;
            foreach (var state in new[] { "preparing", "producing", "interrupted", "failed", "finalizing", "completed", "idle" })
            {
                var lifecycle = new OutputLifecycle { SessionId = "isolated-status", DesiredActive = true, State = state, Health = state is "failed" or "interrupted" ? "failed" : "healthy", Finalized = state == "completed" };
                var snapshot = new NativeMediaCoreStateSnapshot
                {
                    Recording = new NativeMediaCoreRecordingSession { SessionId = "isolated-status", Active = true, Status = "recording", WriterStatus = "writing", Lifecycle = lifecycle, TargetFolder = "isolated", FilenamePrefix = "test", Format = "mp4", Quality = "high", ProgramPath = "isolated/Program.mp4", TotalFramesWritten = 120 },
                    OutputSenderSession = new NativeMediaCoreOutputSenderSession { Status = "live", Senders = [new NativeMediaCoreOutputSender { SenderId = "isolated-status", Destination = "rtmp", Status = "live", Lifecycle = lifecycle, FramesSent = 180 }] }
                };
                studio.Transport.ApplySnapshot(snapshot, true, true, "1080p60", true);
                await Task.Delay(30); page.UpdateLayout();
                var record = StudioOutputTelemetry.Recording(snapshot.Recording);
                var stream = StudioOutputTelemetry.Streaming(snapshot);
                if (((Microsoft.UI.Xaml.Controls.TextBlock)page.FindName("RecordOutputHealth")).Text != record.State ||
                    ((Microsoft.UI.Xaml.Controls.TextBlock)page.FindName("StreamOutputHealth")).Text != stream.State)
                    failures.Add($"{state}: observed output lifecycle did not reach compiled footer labels");
                if (((Microsoft.UI.Xaml.Controls.TextBlock)page.FindName("ProgramOutputHealth")).Text != "Idle") failures.Add($"{state}: Program health label retained its old text");
                var textBlocks = Descendants((FrameworkElement)page.FindName("FooterTelemetry")).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().ToArray();
                if (!textBlocks.Any(text => text.Text == record.Progress) || !textBlocks.Any(text => text.Text == stream.Progress))
                    failures.Add($"{state}: recording frame progress did not reach the footer");
                await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, $"studio-output-{state}.png"));
            }
            checks.Add("Compiled recording and sender labels/progress follow preparing, producing, interrupted, failed, finalizing, completed and idle despite contradictory active flags");
            var capturedPath = Environment.GetEnvironmentVariable("COREVIDEO_OUTPUT_TELEMETRY_FIXTURES");
            if (!string.IsNullOrWhiteSpace(capturedPath))
            {
                var observed = new List<object>();
                var recordCounts = new HashSet<string>(); var streamCounts = new HashSet<string>();
                foreach (var line in await File.ReadAllLinesAsync(capturedPath))
                {
                    using var response = JsonDocument.Parse("{\"ok\":true,\"snapshot\":" + line + "}");
                    var wire = CoreProtocolParser.TryParseWireState(response) ?? throw new InvalidOperationException("Captured native state did not parse through the production protocol parser");
                    var snapshot = NativeMediaCoreStateMapper.MapNativeWireStateToSnapshot(0, 0, wire);
                    studio.Transport.ApplySnapshot(snapshot, false, false, "1080p60", true);
                    await Task.Delay(10); page.UpdateLayout();
                    var record = StudioOutputTelemetry.Recording(snapshot.Recording);
                    var stream = StudioOutputTelemetry.Streaming(snapshot);
                    if (((Microsoft.UI.Xaml.Controls.TextBlock)page.FindName("RecordOutputHealth")).Text != record.State ||
                        ((Microsoft.UI.Xaml.Controls.TextBlock)page.FindName("StreamOutputHealth")).Text != stream.State)
                        failures.Add("Captured native state did not reach compiled output labels");
                    var labels = Descendants((FrameworkElement)page.FindName("FooterTelemetry")).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().ToArray();
                    if (!labels.Any(text => text.Text == record.Progress) || !labels.Any(text => text.Text == stream.Progress)) failures.Add("Captured native frame counts did not reach compiled output labels");
                    observed.Add(new { recording = record, streaming = stream });
                    if (record.State == "Recording" && stream.State == "Streaming")
                    {
                        recordCounts.Add(record.Progress); streamCounts.Add(stream.Progress);
                        await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, "studio-real-output-producing.png"));
                    }
                }
                if (recordCounts.Count < 2 || streamCounts.Count < 2) failures.Add("Captured writer and local sender did not each show progressing frame counts while producing");
                await File.WriteAllTextAsync(Path.Combine(directory, "rendered-real-output-readouts.json"), JsonSerializer.Serialize(observed, new JsonSerializerOptions { WriteIndented = true }));
                checks.Add("Real isolated native recording and localhost sender snapshots pass through the production parser/mapper into rendered status and progressing frame counts");
            }
            foreach(var (width,height) in new[] {(1904,1000),(1424,860),(1360,768)})
            {
                page.Width=width;page.Height=height;
                studio.ActiveTab=CoreVideoPro.WinUI.Models.StudioTab.Overlays;
                // The show-look cards live in the advanced workspace (Design → Cues & automation, #1076).
                studio.GraphicsMode=StudioViewModel.GraphicsModeDesign;studio.GraphicsDesignAdvanced=true;
                await Task.Delay(150);page.UpdateLayout();
                if(((FrameworkElement)page.FindName("ProductionFooter")).Visibility!=Visibility.Collapsed) failures.Add("Graphics still exposes the live production footer");
                var cards=Descendants(page).OfType<Microsoft.UI.Xaml.Controls.Button>().Where(Visible).Where(b=>GraphicsShowStarters.All.Any(s=>s.Name==Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(b))).ToArray();
                if(cards.Length!=4)failures.Add($"{width}x{height}: Graphics does not expose four show looks");
                foreach(var button in cards)
                {
                    var point=button.TransformToVisual(page).TransformPoint(new(0,0));
                    if(point.X<0 || point.Y<0 || point.X+button.ActualWidth>width+1 || point.Y+button.ActualHeight>height+1)failures.Add($"{width}x{height}: full-workspace Graphics card clipped");
                }
                await ReviewImageWriter.SaveAsync(page,Path.Combine(directory,$"graphics-full-{width}x{height}.png"));
                studio.ActiveTab=CoreVideoPro.WinUI.Models.StudioTab.Studio;page.UpdateLayout();
                if(((FrameworkElement)page.FindName("ProductionFooter")).Visibility!=Visibility.Visible) failures.Add("Returning to Studio did not restore production controls");
                checks.Add($"Graphics private workspace fits inside the complete {width}x{height} shell; returning to Studio restores its production controls");
            }
            await CheckGraphicsRailAsync(page, studio, checks, failures, directory);
            await ParticipantListLifetimeProbe.CheckAsync(window, page, studio, checks, failures);
            await File.WriteAllTextAsync(Path.Combine(directory, "geometry.json"), JsonSerializer.Serialize(new { metrics, failures }, new JsonSerializerOptions { WriteIndented = true }));
            if (failures.Count > 0) throw new InvalidOperationException(string.Join("; ", failures));
        }
        finally { Environment.SetEnvironmentVariable("COREVIDEO_GRAPHICS_DOCUMENT_PATH", previous); }
    }
    // ---- Studio graphics rail (P1, spec 6.1) ------------------------------------------------
    // Seeds an isolated playlist, shot layout and a fabricated native graphics state (no core);
    // every check reads the compiled rail. Restores an empty playlist, an expanded rail and a
    // healthy core before returning.
    private static async Task CheckGraphicsRailAsync(StudioWorkspace page, StudioViewModel studio, List<string> checks, List<string> failures, string directory)
    {
        var evidence = Path.Combine(directory, "rail");
        Directory.CreateDirectory(evidence);
        studio.ActiveTab = CoreVideoPro.WinUI.Models.StudioTab.Studio;
        studio.ShowGraphicsPanel = true;
        page.Width = 1600; page.Height = 900;
        await Task.Delay(150); page.UpdateLayout();
        var rail = Descendants(page).OfType<Controls.GraphicsRailControl>().FirstOrDefault();
        if (rail is null) { failures.Add("rail: StudioWorkspace has no GraphicsRailControl; every rail-* check failed"); return; }
        // W4 Direction A: FOR THIS SHOT (a Guest row), SHOW tiles, BRANDING (Logo) and DATA (countdown, Q&A); EDIT only while a row is selected.
        string[] expectedHeaders = [GraphicsOperateWords.OnAirHeader, GraphicsOperateWords.ForThisShotHeader, GraphicsOperateWords.ShowHeader, GraphicsOperateWords.BrandingHeader,
            GraphicsOperateWords.DataHeader, GraphicsOperateWords.ShotLayoutsHeader];
        // A row is listed on its tile (its name), its BRANDING switch ("Logo · F3") or its DATA card ("Countdown  ·  F4").
        static bool Listed(IEnumerable<string> words, string name) => words.Any(t => t == name || t.StartsWith(name + " ", StringComparison.Ordinal));
        // W4 fix round 0: ON AIR is compact pills; an on-air pill's words and actions live in its flyout (not in the visual tree while closed).
        (IReadOnlyList<string> Words, IReadOnlyList<ButtonBase> Buttons) Pill(string instanceId, bool stays = false)
        {
            var strip = Descendants(rail).OfType<Controls.GraphicsOnAirStripControl>().FirstOrDefault();
            return strip?.PillForProbe(instanceId, stays) is { } pill ? (pill.Words, pill.Buttons.Cast<ButtonBase>().ToArray()) : ([], []);
        }
        var otherScene = studio.Scenes.FirstOrDefault(s => s.Id != studio.PreviewSceneId && s.Id != studio.ActiveSceneId)?.Id ?? "";
        var rows = new[]
        {
            new GraphicsPlaylistRow { Id = "rail-title", Kind = GraphicsPlaylistRow.Title, Name = "Headline", Hotkey = "F1",
                Fields = new Dictionary<string, JsonElement>(StringComparer.Ordinal) { ["title"] = JsonSerializer.SerializeToElement("Rail lands in Studio today") } },
            new GraphicsPlaylistRow { Id = "rail-guest", Kind = GraphicsPlaylistRow.Guest, Name = "Guest", Hotkey = "F2", FollowSources = true },
            new GraphicsPlaylistRow { Id = "rail-logo", Kind = GraphicsPlaylistRow.Logo, Name = "Logo", Hotkey = "F3" },
            new GraphicsPlaylistRow { Id = "rail-clock", Kind = GraphicsPlaylistRow.Title, Name = "Countdown", Hotkey = "F4", Clock = new NativeGraphicsClockConfiguration { Mode = "countdown", DurationSeconds = 300 } },
            new GraphicsPlaylistRow { Id = "rail-names", Kind = GraphicsPlaylistRow.Title, Name = "Panel names", Hotkey = "F5",
                Variants = [new GraphicsPlaylistVariant { Id = "ada", Name = "Ada Lovelace", Title = "Analyst" }, new GraphicsPlaylistVariant { Id = "grace", Name = "Grace Hopper", Title = "Admiral" }] },
            // P1 Task 12: the Q&A question row (Feed) carries its approval queue in the rail while a question feed is connected.
            new GraphicsPlaylistRow { Id = "rail-qa", Kind = GraphicsPlaylistRow.Title, Name = "Q&A question", Feed = GraphicsPlaylistRow.QuestionFeed },
        };
        var layouts = new[]
        {
            new ShotLayout { Id = "rail-open", Name = "Open", SceneId = otherScene, RowIds = ["rail-title"], Hotkey = ShotLayout.HotkeyPrefix + "1" },
            new ShotLayout { Id = "rail-two", Name = "Two-up", RowIds = ["rail-logo"], Hotkey = ShotLayout.HotkeyPrefix + "2" },
        };
        if (!await studio.GraphicsLibrary.SavePlaylistAsync(rows, layouts)) { failures.Add("rail: could not seed the isolated playlist: " + studio.GraphicsLibrary.Status); return; }
        var titleInstance = GraphicsPlayoutService.InstanceIdFor("rail-title", "");
        var logoInstance = GraphicsPlayoutService.InstanceIdFor("rail-logo", "");
        NativeGraphicsState State(long revision) => new()
        {
            CoreEpoch = "rail-probe",
            Instances =
            [
                new NativeGraphicsInstance { InstanceId = titleInstance, Label = "Headline", TemplateId = "probe", Revision = revision, ProgramRevision = revision, Visibility = "visible" },
                new NativeGraphicsInstance { InstanceId = logoInstance, Label = "Logo", TemplateId = "probe", Revision = 1, CueRevision = 1, Visibility = "hidden" },
            ]
        };
        studio.GraphicsPlayout.Observe(State(1));
        await Task.Delay(150); page.UpdateLayout();

        // rail-section-order
        var headers = rail.SectionHeadersForProbe;
        if (!headers.SequenceEqual(expectedHeaders)) failures.Add($"rail-section-order: headers are [{string.Join(", ", headers)}], expected [{string.Join(", ", expectedHeaders)}]");
        checks.Add("rail-section-order: the rail's section headers read ON AIR, FOR THIS SHOT, SHOW, BRANDING, DATA, SHOT LAYOUTS top to bottom (EDIT closed until a row is selected)");
        var texts = Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().Where(Visible).Select(t => t.Text).ToArray();
        foreach (var banned in new[] { "CUED", "Clear cued", "Play In", "Play Out", "To Preview", "Check Take" })
            if (texts.Contains(banned)) failures.Add($"rail: retired wording '{banned}' is visible in the rail");
        var chips = Descendants(rail).OfType<FrameworkElement>().Where(e => e.Tag is string tag && (tag == titleInstance || tag == logoInstance)).Where(Visible).ToArray();
        string[] ChipButtons(string instanceId) => Pill(instanceId).Buttons.Select(b => b.Content?.ToString() ?? "").ToArray();
        if (!ChipButtons(titleInstance).Contains(GraphicsOperateWords.Hide)) failures.Add("rail: the on-air chip has no Hide");
        // Round 0c: ON AIR pills are what is on Program; a cued graphic has no pill and is counted in the header (its actions are on its tile).
        if (ChipButtons(logoInstance).Length != 0) failures.Add("rail: a cued graphic still has an ON AIR pill");
        if (!texts.Contains("1 on air · 1 cued")) failures.Add("rail: the ON AIR header does not count the cued graphic ('1 on air · 1 cued')");
        if (!texts.Any(t => System.Text.RegularExpressions.Regex.IsMatch(t, @"^\d+:\d\d$"))) failures.Add("rail: the on-air chip shows no m:ss time on air");
        if (!texts.Contains("Rail lands in Studio today") && !Pill(titleInstance).Words.Any(w => w.Contains("Rail lands in Studio today"))) failures.Add("rail: the on-air chip and row do not show the row's current text");
        foreach (var name in new[] { "Headline", "Guest", "Logo", "Countdown", "Panel names" })
            if (!Listed(texts, name)) failures.Add($"rail: row '{name}' is not listed");
        foreach (var tileRow in new[] { "rail-title", "rail-guest", "rail-names" })
            if (rail.TileForProbe(tileRow) is not { } shownTile || !Visible(shownTile)) failures.Add($"rail: the SHOW row '{tileRow}' has no picture tile");
        foreach (var transport in new[] { "Start", "Stop", "Reset" })
            if (!Descendants(rail).OfType<ButtonBase>().Where(Visible).Any(b => b.Content as string == transport)) failures.Add($"rail: the countdown row lost its {transport} transport");
        checks.Add("rail: the on-air pill (Hide, m:ss, current text) renders from the native strip, a cued graphic has no pill and is counted in the header; every row, the countdown transport and no retired wording are listed");
        await ReviewImageWriter.SaveAsync(rail, Path.Combine(evidence, "rail-populated.png"));
        await ReviewImageWriter.SaveAsync(page, Path.Combine(evidence, "studio-rail-populated-1600x900.png"));

        // rail-layout-card-click-selects-without-cue
        var card = Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.Button>().Where(Visible)
            .FirstOrDefault(b => Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(b) == "Shot layout Open");
        var previewBefore = studio.PreviewSceneId;
        if (card is null) failures.Add("rail-layout-card-click-selects-without-cue: no 'Shot layout Open' card in the rail");
        else
        {
            new Microsoft.UI.Xaml.Automation.Peers.ButtonAutomationPeer(card).Invoke();
            await Task.Delay(300); page.UpdateLayout();
            if (studio.PreviewSceneId != previewBefore) failures.Add($"rail-layout-card-click-selects-without-cue: a card click cued (Preview {previewBefore} -> {studio.PreviewSceneId})");
            if (rail.SelectedLayoutIdForProbe != "rail-open") failures.Add("rail-layout-card-click-selects-without-cue: the card click did not select the layout");
            if (!Descendants(rail).OfType<ButtonBase>().Where(Visible).Any(b => b.Content as string == GraphicsOperateWords.Cue && Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(b) == "Cue shot layout Open"))
                failures.Add("rail-layout-card-click-selects-without-cue: the selected layout offers no Cue button");
        }
        checks.Add("rail-layout-card-click-selects-without-cue: clicking a shot layout card selects it and offers Cue; Preview's scene is unchanged");

        // rail-take-acts-on-the-selected-layout: selecting another card moves Cue and Cue and Take to it
        // (the prepared-layout case is pinned by GraphicsLayoutSelectionTests; preparing needs a core).
        var second = Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.Button>().Where(Visible)
            .FirstOrDefault(b => Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(b) == "Shot layout Two-up");
        if (second is null) failures.Add("rail-take-acts-on-the-selected-layout: no 'Shot layout Two-up' card");
        else
        {
            new Microsoft.UI.Xaml.Automation.Peers.ButtonAutomationPeer(second).Invoke();
            await Task.Delay(300); page.UpdateLayout();
            var actionNames = Descendants(rail).OfType<ButtonBase>().Where(Visible).Select(Microsoft.UI.Xaml.Automation.AutomationProperties.GetName).ToArray();
            if (!actionNames.Contains("Cue shot layout Two-up") || !actionNames.Contains(GraphicsOperateWords.CueAndTake + " shot layout Two-up"))
                failures.Add("rail-take-acts-on-the-selected-layout: Cue / Cue and Take do not target the selected Two-up card");
            if (actionNames.Any(n => n is "Cue shot layout Open" || n == GraphicsOperateWords.CueAndTake + " shot layout Open"))
                failures.Add("rail-take-acts-on-the-selected-layout: an action still targets the previously selected Open card");
            if (studio.PreviewSceneId != previewBefore) failures.Add("rail-take-acts-on-the-selected-layout: selecting a second card cued it");
        }
        checks.Add("rail-take-acts-on-the-selected-layout: the outlined card is the one Cue and Cue and Take act on");

        // shot-layout-edit-opens-the-editor-on-that-layout (P6 Task 14): a card's menu carries Cue, Cue and Take, Edit layout…, Remove…;
        // Edit layout… opens the editor dialog with its picker on that layout.
        {
            const string check = "shot-layout-edit-opens-the-editor-on-that-layout";
            var layoutList = studio.GraphicsPlayout.Layouts.ToList();
            var expectIndex = layoutList.FindIndex(l => l.Id == "rail-two");
            var cardNow = Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.Button>().Where(Visible)
                .FirstOrDefault(b => Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(b) == "Shot layout Two-up");
            if (cardNow is null || cardNow.ContextFlyout is not Microsoft.UI.Xaml.Controls.MenuFlyout cardFlyout || expectIndex < 0) failures.Add($"{check}: no Two-up card with a context flyout (index {expectIndex})");
            else
            {
                // The Open card is the selection, so the editor would default to it: Edit layout… on Two-up must override that.
                new Microsoft.UI.Xaml.Automation.Peers.ButtonAutomationPeer(Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.Button>().Where(Visible)
                    .First(b => Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(b) == "Shot layout Open")).Invoke();
                await Task.Delay(300); page.UpdateLayout();
                cardNow = Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.Button>().Where(Visible).First(b => Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(b) == "Shot layout Two-up");
                cardFlyout = await ProbeMenus.OpenContextMenuAsync($"{check}: Two-up card menu", () => Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.Button>().Where(Visible)
                    .FirstOrDefault(b => Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(b) == "Shot layout Two-up"), f => f.Items.All(i => i.IsLoaded));
                var layoutMenu = cardFlyout.Items.OfType<Microsoft.UI.Xaml.Controls.MenuFlyoutItem>().ToArray();
                string[] layoutExpect = ["Cue", "Cue and Take", "Edit layout…", "Remove…"];
                if (!layoutExpect.Select((e, i) => layoutMenu.Length > i && layoutMenu[i].Text.StartsWith(e, StringComparison.Ordinal)).All(ok => ok)) failures.Add($"{check}: layout menu reads [{string.Join(" | ", layoutMenu.Select(i => i.Text))}]");
                var editItem = layoutMenu.FirstOrDefault(i => i.Text == "Edit layout…");
                if (editItem is not null) new Microsoft.UI.Xaml.Automation.Peers.MenuFlyoutItemAutomationPeer(editItem).Invoke();
                Microsoft.UI.Xaml.Controls.ContentDialog? FindEditor() => VisualTreeHelper.GetOpenPopupsForXamlRoot(page.XamlRoot).Where(popup => popup.IsOpen)
                    .Select(popup => popup.Child).Where(child => child is not null).SelectMany(child => Descendants(child).Prepend(child)).OfType<Microsoft.UI.Xaml.Controls.ContentDialog>()
                    .FirstOrDefault(d => d.Title as string == "Edit Shot Layout");
                var editorWatch = Stopwatch.StartNew();
                while (FindEditor() is not { IsLoaded: true } && editorWatch.Elapsed < TimeSpan.FromSeconds(10)) await Task.Delay(30);
                var editor = FindEditor();
                if (editor is null) failures.Add($"{check}: Edit layout… did not open the editor dialog");
                else
                {
                    editor.UpdateLayout();
                    var picker = Descendants(editor).OfType<Microsoft.UI.Xaml.Controls.ComboBox>().FirstOrDefault(c => c.Header as string == "Layout");
                    if (picker is null) failures.Add($"{check}: the editor has no layout picker");
                    else if (picker.SelectedIndex != expectIndex) failures.Add($"{check}: the picker is on index {picker.SelectedIndex}, expected {expectIndex} (Two-up)");
                    editor.Hide();
                    editorWatch.Restart();
                    while (FindEditor() is not null && editorWatch.Elapsed < TimeSpan.FromSeconds(10)) await Task.Delay(30);
                }
                cardFlyout.Hide();
                await Task.Delay(150); page.UpdateLayout();
            }
            checks.Add($"{check}: a shot layout card's menu lists Cue, Cue and Take, Edit layout…, Remove…, and Edit layout… on Two-up opens the editor dialog with its picker on that layout while Open is selected");
        }

        // EDIT shows the selected row's quick fields.
        rail.SelectRowForProbe("rail-title");
        await Task.Delay(150); page.UpdateLayout();
        if (!Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.TextBox>().Where(Visible).Any(t => t.Text == "Rail lands in Studio today"))
            failures.Add("rail: selecting a row did not show its text in EDIT");
        checks.Add("rail: selecting a row shows its text fields in EDIT");

        // row-menu-opens-on-menu-key (P1 Task 13): a row menuCard has a context flyout and can take focus, so the Menu key (a
        // keyboard ContextRequested on the focused menuCard) opens the spec's menu; right-click is the same ContextFlyout.
        // The probe does not inject keys (owner rule: no input injection), so it proves the two preconditions the framework
        // needs (flyout attached, menuCard focusable), opens the flyout as the framework does and reads the built menu.
        // Shift+F10 stays shot layout 10: the root PreviewKeyDown (StudioWorkspace.ShiftF10.cs) handles it before any ContextRequested.
        // P6 Task 7: the flyout is built by ContextMenuRenderer, so the check also proves disabled items carry their reason as help text.
        {
            const string check = "row-menu-opens-on-menu-key";
            // W4: the row menu rides on the SHOW picture tile (the host attaches it; 4.6 carry-over).
            var menuCard = rail.TilesForProbe.FirstOrDefault(t => Visible(t) && t.ContextFlyout is Microsoft.UI.Xaml.Controls.MenuFlyout);
            if (menuCard is null) failures.Add($"{check}: no SHOW tile carries the row's context flyout");
            else
            {
                if (!menuCard.IsTabStop) failures.Add($"{check}: the row menuCard cannot take focus, so the Menu key never reaches it");
                var flyout = await ProbeMenus.OpenContextMenuAsync($"{check}: SHOW tile menu", () => menuCard, f => f.Items.All(i => i.IsLoaded));
                var menuTexts = flyout.Items.OfType<Microsoft.UI.Xaml.Controls.MenuFlyoutItem>().Select(i => i.Text).ToArray();
                string[] expect = ["Cue", "Edit text…", "Edit design…", "Duplicate", "Remove…"];
                if (!expect.All(e => menuTexts.Any(t => t.StartsWith(e, StringComparison.Ordinal)))) failures.Add($"{check}: menu is missing items ({string.Join(" | ", menuTexts)})");
                if (!flyout.Items.OfType<Microsoft.UI.Xaml.Controls.MenuFlyoutSubItem>().Any(s => s.Text == "Hotkey")) failures.Add($"{check}: no Hotkey submenu");
                if (flyout.Items.OfType<Microsoft.UI.Xaml.Controls.MenuFlyoutItem>().Any(i => string.IsNullOrEmpty(i.AccessKey))) failures.Add($"{check}: an item has no access key");
                var built = flyout.Items.Where(i => i is not Microsoft.UI.Xaml.Controls.MenuFlyoutSeparator).ToArray();
                if (built.Select(i => i.AccessKey).Distinct(StringComparer.OrdinalIgnoreCase).Count() != built.Length) failures.Add($"{check}: two items share an access key");
                foreach (var disabled in built.OfType<Microsoft.UI.Xaml.Controls.MenuFlyoutItem>().Where(i => !i.IsEnabled))
                {
                    var help = Microsoft.UI.Xaml.Automation.AutomationProperties.GetHelpText(disabled);
                    if (string.IsNullOrEmpty(help) || !disabled.Text.EndsWith(" — " + help, StringComparison.Ordinal)) failures.Add($"{check}: disabled '{disabled.Text}' does not carry its reason inline and as help text");
                }
                if (flyout.Items.Any(i => i.KeyboardAccelerators.Count > 0)) failures.Add($"{check}: a menu item has a keyboard accelerator");
                flyout.Hide();
                await Task.Delay(100);
            }
            checks.Add($"{check}: row cards carry a rebuilt-on-Opening context flyout (right-click and Menu key), are focusable, and list Show/Hide, Cue, Update on air, Edit text, Edit design, Hotkey, Duplicate, Remove with access keys");
        }

        // qa-row-expander-lists-the-approved-queue-and-approve-does-not-show (P1 Task 12). Task 8.3: the approval queue is the connected-feed
        // card, so the check runs with the probe's question-feed switch on (#1424; no network source) and the local queue is checked after it.
        studio.ProbeUsesQuestionFeed = true;
        await Task.Delay(200); page.UpdateLayout();
        {
            const string check = "qa-row-expander-lists-the-approved-queue-and-approve-does-not-show";
            var playout = studio.GraphicsPlayout;
            var qaInstance = GraphicsPlayoutService.InstanceIdFor("rail-qa", "");
            await playout.OfferFeedAsync(GraphicsPlaylistRow.QuestionFeed, GraphicsPlayoutService.QuestionFields("Probe: how is the panel funded?", "Ivy"));
            await Task.Delay(200); page.UpdateLayout();
            var queue = Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.Expander>().Where(Visible).FirstOrDefault(e => e.Tag as string == "question-queue");
            if (queue is null) failures.Add($"{check}: the Q&A question row has no approval expander in the rail");
            else
            {
                queue.IsExpanded = true; await Task.Delay(200); page.UpdateLayout();   // collapsed by default: the header carries the count
                if (Descendants(queue).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().Where(Visible).All(t => t.Text != "Question approval · 1 waiting")) failures.Add($"{check}: the collapsed header does not carry the '1 waiting' count");
                var queueTexts = Descendants(queue).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().Where(Visible).Select(t => t.Text).ToArray();
                if (!queueTexts.Contains("Probe: how is the panel funded?") || !queueTexts.Contains("from Ivy")) failures.Add($"{check}: the expander does not list the waiting question [{string.Join(" | ", queueTexts)}]");
                if (!queueTexts.Contains("Approved this session: 0")) failures.Add($"{check}: the expander does not show the approved count before approval");
                await ReviewImageWriter.SaveAsync(rail, Path.Combine(evidence, "rail-qa-queue.png"));
                var approve = Descendants(queue).OfType<Microsoft.UI.Xaml.Controls.Button>().Where(Visible).FirstOrDefault(b => Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(b) == "Approve question");
                if (approve is null || !approve.IsEnabled) failures.Add($"{check}: no enabled Approve in the expander");
                else
                {
                    var programBefore = studio.GraphicsStrip.OnProgram.Select(i => i.InstanceId).ToArray();
                    new Microsoft.UI.Xaml.Automation.Peers.ButtonAutomationPeer(approve).Invoke();
                    var watch = System.Diagnostics.Stopwatch.StartNew();
                    while (playout.ApprovedQuestions == 0 && watch.Elapsed < TimeSpan.FromSeconds(5)) await Task.Delay(30);
                    await Task.Delay(200); page.UpdateLayout();
                    var row = playout.Row("rail-qa");
                    var name = row is not null && row.Fields.TryGetValue("name", out var value) ? value.GetString() : null;
                    if (name != "Probe: how is the panel funded?") failures.Add($"{check}: Approve did not put the question on the row (name '{name}')");
                    if (playout.ApprovedQuestions != 1 || playout.NextQuestion is not null) failures.Add($"{check}: after Approve the count is {playout.ApprovedQuestions} and a question still waits: {playout.NextQuestion is not null}");
                    if (studio.GraphicsStrip.OnProgram.Any(i => i.InstanceId == qaInstance) || studio.GraphicsStrip.OnPreview.Any(i => i.InstanceId == qaInstance)
                        || playout.IsRowPending("rail-qa") || !studio.GraphicsStrip.OnProgram.Select(i => i.InstanceId).SequenceEqual(programBefore))
                        failures.Add($"{check}: Approve changed Program or Preview, or started a Show");
                    var after = Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.Expander>().Where(Visible).FirstOrDefault(e => e.Tag as string == "question-queue");
                    if (after is null || !Descendants(after).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().Where(Visible).Any(t => t.Text == "Approved this session: 1"))
                        failures.Add($"{check}: the expander does not show 'Approved this session: 1' after Approve");
                }
            }
            // A second question waits through the fit checks below, so the expander is measured with content.
            await playout.OfferFeedAsync(GraphicsPlaylistRow.QuestionFeed, GraphicsPlayoutService.QuestionFields("Probe: a second question that is long enough to wrap across the rail width twice?", "Bo"));
            await Task.Delay(150); page.UpdateLayout();
            if (Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.Expander>().FirstOrDefault(e => e.Tag as string == "question-queue") is { } openQueue) { openQueue.IsExpanded = false; await Task.Delay(150); page.UpdateLayout(); }
            checks.Add($"{check}: with a question feed connected, the Q&A row's rail expander lists the waiting question with its asker and the approved count; Approve puts it on the row and counts it, and nothing goes to Preview or Program");
        }
        studio.ProbeUsesQuestionFeed = null;
        await Task.Delay(200); page.UpdateLayout();
        await CheckLocalQuestionsCardAsync(page, studio, rail, evidence, checks, failures);

        static Windows.UI.Color? ColorOf(Brush? brush) => (brush as SolidColorBrush)?.Color;
        // rail-update-amber-on-dirty (Task 6): Program still shows older text than the row, so the ON AIR chip offers an
        // amber Update, EDIT shows "edits not on air" and the differing field is outlined amber. Read from native state.
        {
            var templated = rows.Select(r => r.Id == "rail-title" ? r with { TemplateId = "probe-title", TemplateVersion = 1 } : r).ToArray();
            if (!await studio.GraphicsLibrary.SavePlaylistAsync(templated, layouts)) failures.Add("rail-update-amber-on-dirty: could not seed the templated row: " + studio.GraphicsLibrary.Status);
            var dirtyState = State(5) with
            {
                Templates = [new NativeGraphicsTemplate { TemplateId = "probe-title", TemplateVersion = 1, Name = "Probe title", Family = "title", Runtime = "declarative",
                    Fields = [new NativeGraphicsTemplateField { Id = "title", Type = "string", Default = JsonSerializer.SerializeToElement("") }] }],
                // Program carries the draft's design (as after a Show), so only the text differs.
                Instances = State(5).Instances.Select(i => i.InstanceId == titleInstance ? i with { TemplateId = "probe-title", TemplateVersion = 1, ProgramTemplateVersion = 1, ProgramAnimations = i.Animations,
                    ProgramStyle = i.Style, ProgramFields = new NativeGraphicsFields { Title = "Old headline" } } : i).ToArray()
            };
            studio.GraphicsPlayout.Observe(dirtyState);
            rail.SelectRowForProbe("rail-title");
            await Task.Delay(200); page.UpdateLayout();
            var update = Pill(titleInstance).Buttons.FirstOrDefault(b => b.Content as string == GraphicsOperateWords.Update);
            if (update is null) failures.Add("rail-update-amber-on-dirty: the on-air chip of a row with edits not on air has no Update button");
            else if (ColorOf(update.Background) is not { } fill || fill != ColorOf(Controls.StudioBrushes.Pending))
                failures.Add("rail-update-amber-on-dirty: the Update button is not amber");
            if (!Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().Where(Visible).Any(t => t.Text == GraphicsOperateWords.EditsNotOnAir))
                failures.Add("rail-update-amber-on-dirty: EDIT does not show 'edits not on air'");
            var field = Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.TextBox>().Where(Visible).FirstOrDefault(t => t.Text == "Rail lands in Studio today");
            if (field is null || ColorOf(field.BorderBrush) is not { } outline || outline != ColorOf(Controls.StudioBrushes.Pending))
                failures.Add("rail-update-amber-on-dirty: the edited title field is not outlined amber");
            await ReviewImageWriter.SaveAsync(rail, Path.Combine(evidence, "rail-update-dirty.png"));
            // A design change waits in the draft (newer template version): Update would carry it to air without an
            // entrance, so the chip offers no Update and EDIT says to Show again (review fix 1).
            studio.GraphicsPlayout.Observe(dirtyState with { Instances = dirtyState.Instances.Select(i => i.InstanceId == titleInstance ? i with { TemplateVersion = 2, Revision = 6 } : i).ToArray() });
            await Task.Delay(200); page.UpdateLayout();
            if (Pill(titleInstance).Buttons.Count == 0 || Pill(titleInstance).Buttons.Any(b => b.Content as string == GraphicsOperateWords.Update))
                failures.Add("rail-update-amber-on-dirty: a chip whose draft design differs from Program still offers Update");
            if (!Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().Where(Visible).Any(t => t.Text == GraphicsOperateWords.DesignChangedShowAgain))
                failures.Add("rail-update-amber-on-dirty: EDIT does not say the design changed and needs a Show");
            // Program catches up (as after an accepted Update: the row's text and the show palette): the amber state clears.
            studio.GraphicsPlayout.Observe(dirtyState with { Instances = dirtyState.Instances.Select(i => i.InstanceId == titleInstance
                ? i with { Revision = 7, ProgramRevision = 7, ProgramFields = new NativeGraphicsFields { Title = "Rail lands in Studio today" },
                    ProgramPalette = studio.GraphicsPlayout.DesiredPalette(i) is { } palette ? JsonSerializer.SerializeToElement(palette) : null } : i).ToArray() });
            await Task.Delay(200); page.UpdateLayout();
            if (Pill(titleInstance).Buttons.Count == 0 || Pill(titleInstance).Buttons.Any(b => b.Content as string == GraphicsOperateWords.Update))
                failures.Add("rail-update-amber-on-dirty: Update stayed on the chip after Program matched the row");
            if (Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().Where(Visible).Any(t => t.Text == GraphicsOperateWords.EditsNotOnAir))
                failures.Add("rail-update-amber-on-dirty: 'edits not on air' stayed after Program matched the row");
            checks.Add("rail-update-amber-on-dirty: a row whose Program text is older than its fields shows an amber Update on its ON AIR chip, 'edits not on air' in EDIT and an amber field outline; a draft design change offers no Update and says to Show again; all clear once Program matches");
            if (!await studio.GraphicsLibrary.SavePlaylistAsync(rows, layouts)) failures.Add("rail-update-amber-on-dirty: could not restore the playlist");
            studio.GraphicsPlayout.Observe(State(1));
            await Task.Delay(150); page.UpdateLayout();
        }

        // clear-all-asks-first (Task 5): Clear all from the button and from the operator (hotkey) path asks first; Cancel leaves Program alone.
        {
            string[] OnAirIds() => studio.GraphicsStrip.OnProgram.Select(i => i.InstanceId).OrderBy(id => id, StringComparer.Ordinal).ToArray();
            Microsoft.UI.Xaml.Controls.ContentDialog? FindConfirm() => VisualTreeHelper.GetOpenPopupsForXamlRoot(page.XamlRoot).Where(popup => popup.IsOpen)
                .Select(popup => popup.Child).Where(child => child is not null).SelectMany(child => Descendants(child).Prepend(child)).OfType<Microsoft.UI.Xaml.Controls.ContentDialog>()
                .FirstOrDefault(d => d.Title as string == GraphicsOperateWords.ClearAllTitle);
            async Task CancelAndCheck(string path, bool screenshot)
            {
                var before = OnAirIds(); var statusBefore = studio.GraphicsPlayoutStatus;
                var watch = Stopwatch.StartNew();
                while (FindConfirm() is not { IsLoaded: true } && watch.Elapsed < TimeSpan.FromSeconds(10)) await Task.Delay(30);
                var dialog = FindConfirm();
                if (dialog is null) { failures.Add($"clear-all-asks-first: {path} did not open the confirmation dialog"); return; }
                dialog.UpdateLayout();
                var body = string.Join(" ", Descendants(dialog).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().Select(t => t.Text));
                if (!body.Contains(GraphicsOperateWords.ClearAllBody(before.Length))) failures.Add($"clear-all-asks-first: {path} dialog text does not say what Clear all hides: '{body}'");
                if (screenshot) await ReviewImageWriter.SaveAsync(dialog, Path.Combine(evidence, "clear-all-confirm.png"));
                var cancel = Descendants(dialog).OfType<Microsoft.UI.Xaml.Controls.Button>().FirstOrDefault(b => b.Content as string == GraphicsOperateWords.Cancel);
                if (cancel is null) { failures.Add($"clear-all-asks-first: {path} dialog has no Cancel"); return; }
                new Microsoft.UI.Xaml.Automation.Peers.ButtonAutomationPeer(cancel).Invoke();
                watch.Restart();
                while ((FindConfirm() is not null || GraphicsConfirm.IsOpen) && watch.Elapsed < TimeSpan.FromSeconds(10)) await Task.Delay(30);
                await Task.Delay(150); page.UpdateLayout();
                if (FindConfirm() is not null) failures.Add($"clear-all-asks-first: {path} dialog stayed open after Cancel");
                if (!OnAirIds().SequenceEqual(before) || before.Length == 0) failures.Add($"clear-all-asks-first: {path} Cancel changed Program ([{string.Join(", ", before)}] -> [{string.Join(", ", OnAirIds())}])");
                if (studio.GraphicsPlayoutStatus != statusBefore || studio.GraphicsPlayout.Busy) failures.Add($"clear-all-asks-first: {path} Cancel still sent a command (status '{studio.GraphicsPlayoutStatus}', busy={studio.GraphicsPlayout.Busy})");
            }
            var clearAll = Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.Button>().Where(Visible).FirstOrDefault(b => b.Content as string == GraphicsOperateWords.ClearAll);
            if (clearAll is null) failures.Add("clear-all-asks-first: no Hide all button in the rail");
            else
            {
                new Microsoft.UI.Xaml.Automation.Peers.ButtonAutomationPeer(clearAll).Invoke();
                await CancelAndCheck("the Hide all button", screenshot: true);
            }
            var operatorPath = GraphicsPlayoutActions.InvokeFromOperatorAsync(studio, page.XamlRoot, GraphicsPlayoutActions.PlayOutAll);
            // clear-all-blocked-says-so (P1 final review triage): a second Clear all while a dialog is open is never silent.
            {
                var openWatch = Stopwatch.StartNew();
                while (!GraphicsConfirm.IsOpen && openWatch.Elapsed < TimeSpan.FromSeconds(10)) await Task.Delay(30);
                var blocked = await GraphicsPlayoutActions.InvokeFromOperatorAsync(studio, page.XamlRoot, GraphicsPlayoutActions.PlayOutAll);
                var expected = GraphicsConfirm.BlockedReason("hide all");
                if (blocked.Ok || blocked.Error != expected) failures.Add($"clear-all-blocked-says-so: Clear all with a dialog open answered ok={blocked.Ok} '{blocked.Error}', expected '{expected}'");
                await Task.Delay(150); page.UpdateLayout();
                if (studio.GraphicsPlayoutStatus != expected) failures.Add($"clear-all-blocked-says-so: the playout status reads '{studio.GraphicsPlayoutStatus}', expected '{expected}'");
                // The footer shows a row refusal first while one is fresh; otherwise it must carry the blocked reason.
                if (rail.FooterTextForProbe != expected && studio.GraphicsPlayout.NewestRefusal() is null)
                    failures.Add($"clear-all-blocked-says-so: the rail footer reads '{rail.FooterTextForProbe}', expected '{expected}'");
                checks.Add("clear-all-blocked-says-so: Clear all while another dialog is open is refused with 'Close the open dialog to hide all.' on the rail footer, never a silent no-op");
            }
            await CancelAndCheck("the hotkey path", screenshot: false);
            var declined = await operatorPath;
            if (!declined.Ok) failures.Add("clear-all-asks-first: declining the confirmation was reported as an error: " + declined.Error);
            checks.Add("clear-all-asks-first: Clear all (button and hotkey path) opens a confirmation that says what leaves Program; Cancel closes it and leaves the on-air graphic and the core untouched; API calls skip it by construction (GraphicsPlayoutActions.InvokeAsync)");
        }

        // issue-1166-hide-leaves-nothing-on-program (P1 Task 10): compatibility controls toggle the Guest row and the
        // retired legacy key can never be left on Program. Offline, the core's answers are the native strip observed here (as for
        // every rail check); the core round trip itself is MediaCore LowerThirdToggleAlwaysDrivesTheGuestRow.
        {
            const string check = "issue-1166-hide-leaves-nothing-on-program";
            var guestInstance = GraphicsPlayoutService.InstanceIdFor("rail-guest", "zoom:probe-guest");
            NativeGraphicsState Guest(bool onProgram, long revision) => new()
            {
                CoreEpoch = "rail-probe",
                Instances = [new NativeGraphicsInstance { InstanceId = guestInstance, Label = "Guest", TemplateId = "compact-solid", TemplateVersion = 1, SourceId = "zoom:probe-guest",
                    Revision = revision, ProgramRevision = revision, Visibility = onProgram ? "visible" : "hidden" }]
            };
            using var control = new StudioControlSurface(studio, page.DispatcherQueue);
            var footer = (FrameworkElement)page.FindName("ProductionFooter");
            if (Descendants(footer).OfType<ButtonBase>().Any(button => Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(button) == "Lower third"))
                failures.Add($"{check}: a standalone Lower third control returned to the transport");
            // A previous session (or an older path) left the legacy key enabled: the shell clears it and every sync sends it hidden.
            studio.ProgramLowerThirdKey = new Models.LowerThirdKeyState { SourceId = "zoom:old", SourceName = "Old guest", Phase = "on-air", Enabled = true };
            studio.ProgramLowerThirdEnabled = true;
            studio.RefreshProgramLowerThirdKeyPosition();
            if (studio.ProgramLowerThirdKey.IsVisible) failures.Add($"{check}: a legacy key left enabled by an older session stayed visible");
            studio.ProgramLowerThirdKey = new Models.LowerThirdKeyState { SourceId = "zoom:old", SourceName = "Old guest", Phase = "on-air", Enabled = true };
            var sync = studio.BuildProductionSyncContextForProbe();
            var key = MediaCoreCommandBuilder.BuildSyncCommands(sync).Where(c => c.Type == "set-overlay-asset" && c.ExtensionData?["overlayId"].GetString() == "key:lower-third").ToArray();
            if (sync.LowerThirdKey is not null || key.Length != 1 || key[0].ExtensionData!["enabled"].GetBoolean())
                failures.Add($"{check}: the production sync does not send key:lower-third hidden while the shell holds a visible legacy key");
            studio.RefreshProgramLowerThirdKeyPosition();

            var show = await control.InvokeAsync("graphics.lowerThird.toggle", []);
            if (show.Ok || show.Error?.Contains("Program subject", StringComparison.Ordinal) != true || studio.ProgramLowerThirdKey.IsVisible)
                failures.Add($"{check}: compatibility Show must use the Guest row and refuse an unbound Program subject");

            studio.GraphicsPlayout.Observe(Guest(true, 4));
            await Task.Delay(150); page.UpdateLayout();
            if (!studio.LowerThirdIntentVisible || !control.GetState().LowerThirdOnAir)
                failures.Add($"{check}: compatibility controls did not reflect the Guest row on Program");
            var hide = await control.InvokeAsync("graphics.lowerThird.toggle", []);
            // The offline bridge can refuse the playout request, but Hide must not need a Program subject.
            if (hide.Error?.Contains("Program subject", StringComparison.Ordinal) == true)
                failures.Add($"{check}: compatibility toggle requested Show when the Guest row was on air");
            studio.GraphicsPlayout.Observe(Guest(false, 5));
            await Task.Delay(150); page.UpdateLayout();
            if (studio.GraphicsStrip.OnProgram.Count != 0 || control.GetState().LowerThirdOnAir || studio.ProgramLowerThirdKey.IsVisible)
                failures.Add($"{check}: the strip, external tally or retired legacy key remained on after Hide");
            checks.Add($"{check}: the Studio rail is the playout surface and compatibility toggles follow the Guest row and its native tally");
            studio.GraphicsPlayout.Observe(State(1));
            await Task.Delay(150); page.UpdateLayout();
        }

        // rail-fits-at-1280x720-and-3840x2160
        // 1360x768 and 1904x1000 (a maximized 1080p client) are the rail's visual-review sizes; they get the same fit checks.
        foreach (var (width, height) in new[] { (1280, 720), (1360, 768), (1904, 1000), (3840, 2160) })
        {
            page.Width = width; page.Height = height;
            await Task.Delay(150); page.UpdateLayout();
            CheckRailFits(page, rail, failures, $"{width}x{height}");
            CheckDirectorHeader(page, failures, $"{width}x{height}");
            if (width <= 1920) await ReviewImageWriter.SaveAsync(page, Path.Combine(evidence, $"studio-rail-{width}x{height}.png"));
            else await ReviewImageWriter.SaveAsync(rail, Path.Combine(evidence, $"rail-{width}x{height}.png"));
        }
        checks.Add("rail-fits-at-1280x720-and-3840x2160: (also 1360x768 and 1904x1000) the expanded rail and every visible rail action stay inside the rail and the Studio page, with no horizontal scrolling; the multiviewer header (with the Graphics rail toggle) stays inside its bar");
        page.Width = 1600; page.Height = 900;

        // rail-focus-survives-state-refresh (P1 final review I3; W4 the picture tile): keyboard focus on a SHOW tile survives a pending flip, a
        // refusal, another row's tally change and the row's own Show/Hide change, and none of them rebuilds the tile's elements or a chip.
        {
            const string check = "rail-focus-survives-state-refresh";
            studio.GraphicsPlayout.Observe(State(1));
            await Task.Delay(150); page.UpdateLayout();
            var onAirStrip = Descendants(rail).OfType<Controls.GraphicsOnAirStripControl>().FirstOrDefault();
            var tile = rail.TileForProbe("rail-title");
            if (onAirStrip is null || tile is null) failures.Add($"{check}: the rail has no ON AIR section or Headline tile");
            else
            {
                if (tile.ToggleState != Microsoft.UI.Xaml.Automation.ToggleState.On) failures.Add($"{check}: the on-air Headline tile does not read on Program (precondition)");
                tile.Focus(FocusState.Programmatic);
                var focusWatch = Stopwatch.StartNew();
                while (tile.FocusState == FocusState.Unfocused && focusWatch.Elapsed < TimeSpan.FromSeconds(3)) await Task.Delay(30);
                if (tile.FocusState == FocusState.Unfocused) failures.Add($"{check}: the Headline tile could not take focus (precondition)");
                var elements = tile.ElementsForProbe.ToArray(); var chipBuilds = onAirStrip.ChipBuildsForProbe;
                bool StillFocused() => ReferenceEquals(Microsoft.UI.Xaml.Input.FocusManager.GetFocusedElement(page.XamlRoot), tile) && Visible(tile);
                bool SameElements() => tile.ElementsForProbe.SequenceEqual(elements, ReferenceEqualityComparer.Instance);
                // 1. A refusal on the focused row (a Show the probe core refuses: the row has no graphic): pending flips twice.
                await studio.GraphicsPlayout.PlayInAsync(GraphicsPlayoutService.EntryFor(studio.GraphicsPlayout.Row("rail-title")!));
                await Task.Delay(150); page.UpdateLayout();
                if (studio.GraphicsPlayout.Refusal("rail-title") is null) failures.Add($"{check}: the probe Show was not refused (precondition)");
                if (!StillFocused()) failures.Add($"{check}: a refusal on the focused row moved focus off its tile");
                if (!SameElements() || onAirStrip.ChipBuildsForProbe != chipBuilds) failures.Add($"{check}: a refusal and pending flip rebuilt the tile's elements or {onAirStrip.ChipBuildsForProbe - chipBuilds} chip(s)");
                // 2. Another row's tally changes (the cued Logo goes to Program).
                studio.GraphicsPlayout.Observe(State(1) with { Instances = [State(1).Instances[0], State(1).Instances[1] with { ProgramRevision = 1, CueRevision = 0, Visibility = "visible" }] });
                await Task.Delay(150); page.UpdateLayout();
                if (!StillFocused()) failures.Add($"{check}: another row's tally change moved focus off the Headline tile");
                // 3. The focused row itself leaves Program: the same tile now reads off air and keeps focus.
                studio.GraphicsPlayout.Observe(State(1) with { Instances = [State(1).Instances[0] with { ProgramRevision = 0, Visibility = "hidden" }, State(1).Instances[1]] });
                await Task.Delay(150); page.UpdateLayout();
                if (tile.ToggleState != Microsoft.UI.Xaml.Automation.ToggleState.Off) failures.Add($"{check}: the Headline tile still reads on Program after it left");
                if (!StillFocused()) failures.Add($"{check}: the row's own Hide-to-Show change moved focus off its tile");
                if (!SameElements()) failures.Add($"{check}: state refreshes rebuilt the tile's elements");
                if (!ReferenceEquals(tile, rail.TileForProbe("rail-title"))) failures.Add($"{check}: state refreshes replaced the tile");
                // Only a chip whose own air state changed is rebuilt: the Logo went cued -> on air (step 2) and back (step 3).
                if (onAirStrip.ChipBuildsForProbe - chipBuilds > 2) failures.Add($"{check}: state refreshes rebuilt {onAirStrip.ChipBuildsForProbe - chipBuilds} chips (only the Logo's two air-state changes should)");
            }
            studio.GraphicsPlayout.Observe(State(1));
            await Task.Delay(150); page.UpdateLayout();
            checks.Add($"{check}: focus on a SHOW tile survives a refusal, another row's tally change and the row's own Hide-to-Show change; the tile and its elements are never rebuilt and only chips whose air state changed are");
        }

        // rail-removed-row-keeps-on-air-chip-with-hide (Review Focus 3)
        if (!await studio.GraphicsLibrary.SavePlaylistAsync(rows.Where(r => r.Id != "rail-title").ToArray())) failures.Add("rail: could not remove the on-air row");
        studio.GraphicsPlayout.Observe(State(2));
        await Task.Delay(150); page.UpdateLayout();
        if (!Pill(titleInstance).Buttons.Any(b => b.Content as string == GraphicsOperateWords.Hide))
            failures.Add("rail-removed-row-keeps-on-air-chip-with-hide: removing the row lost its ON AIR chip or its Hide");
        checks.Add("rail-removed-row-keeps-on-air-chip-with-hide: a row removed while on air keeps its ON AIR chip with Hide (nothing orphans on Program)");
        if (!await studio.GraphicsLibrary.SavePlaylistAsync(rows, layouts)) failures.Add("rail: could not restore the playlist");
        studio.GraphicsPlayout.Observe(State(3));
        await Task.Delay(150); page.UpdateLayout();

        // rail-releases-view-model-when-cleared (review Task 4, Important 2): PrepareForShutdown clears the
        // view model before Unloaded; the rail, ON AIR section and playlist must detach and the 1 Hz tick stop.
        if (!rail.TickRunningForProbe) failures.Add("rail-releases-view-model-when-cleared: the ON AIR tick is not running with a graphic on air (precondition)");
        page.ViewModel = null;
        await Task.Delay(100); page.UpdateLayout();
        if (rail.AnyAttachedForProbe) failures.Add("rail-releases-view-model-when-cleared: a rail control still holds the view model after it was cleared");
        if (rail.TickRunningForProbe) failures.Add("rail-releases-view-model-when-cleared: the ON AIR 1 Hz tick survived the view model clear");
        page.ViewModel = studio;
        await Task.Delay(150); page.UpdateLayout();
        if (!rail.AnyAttachedForProbe || !rail.TickRunningForProbe) failures.Add("rail-releases-view-model-when-cleared: the rail did not re-attach when the view model returned");
        checks.Add("rail-releases-view-model-when-cleared: clearing the view model (the PrepareForShutdown path) detaches the rail, ON AIR and playlist and stops the 1 Hz tick; restoring it re-attaches");

        // rail-collapse-keeps-tally
        studio.ShowGraphicsPanel = false;
        await Task.Delay(150); page.UpdateLayout();
        var tally = rail.TallyForProbe;
        if (!rail.IsCollapsedForProbe || Math.Abs(rail.ActualWidth - 44) > 1) failures.Add($"rail-collapse-keeps-tally: collapsed rail is {rail.ActualWidth:F0} px (collapsed={rail.IsCollapsedForProbe}), expected 44");
        if (!tally.Contains(titleInstance)) failures.Add($"rail-collapse-keeps-tally: the collapsed column lists [{string.Join(", ", tally)}], not the on-air {titleInstance}");
        foreach (var (width, height) in new[] { (1280, 720), (3840, 2160) })
        {
            page.Width = width; page.Height = height;
            await Task.Delay(100); page.UpdateLayout();
            var p = rail.TransformToVisual(page).TransformPoint(new(0, 0));
            if (p.X < -1 || p.X + rail.ActualWidth > width + 1 || p.Y + rail.ActualHeight > height + 1) failures.Add($"rail-collapse-keeps-tally: the collapsed column leaves Studio at {width}x{height}");
        }
        page.Width = 1600; page.Height = 900;
        await Task.Delay(100); page.UpdateLayout();
        await ReviewImageWriter.SaveAsync(rail, Path.Combine(evidence, "rail-collapsed.png"));
        await ReviewImageWriter.SaveAsync(page, Path.Combine(evidence, "studio-rail-collapsed-1600x900.png"));
        studio.ShowGraphicsPanel = true;
        await Task.Delay(150); page.UpdateLayout();
        if (rail.IsCollapsedForProbe || Math.Abs(rail.ActualWidth - studio.GraphicsRailWidth) > 1) failures.Add("rail-collapse-keeps-tally: expanding again did not restore the rail width");
        checks.Add("rail-collapse-keeps-tally: collapsing leaves a 44 px column that still lists the on-air graphics; expanding restores the width");

        // rail-greys-out-while-core-reconnecting (Review Focus 1)
        studio.ObserveGraphicsRailHealth(new MediaCoreHealth { Recovering = true, RestartCount = 1 });
        await Task.Delay(150); page.UpdateLayout();
        var reason = GraphicsRailText.BlockedReason(true, false, 1);
        var enabled = Descendants(rail).OfType<ButtonBase>().Where(Visible).Where(b => !ReferenceEquals(b, rail.CollapseButtonForProbe) && !ReferenceEquals(b, rail.MenuButtonForProbe)).Where(EffectivelyEnabled)
            .Select(b => b.Content?.ToString() ?? Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(b)).ToArray();
        if (enabled.Length > 0) failures.Add($"rail-greys-out-while-core-reconnecting: still clickable while the core reconnects: {string.Join(", ", enabled)}");
        if (rail.FooterTextForProbe != reason) failures.Add($"rail-greys-out-while-core-reconnecting: footer reads '{rail.FooterTextForProbe}', expected '{reason}'");
        var greyTexts = Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().Where(Visible).Select(t => t.Text).ToArray();
        foreach (var name in new[] { "Headline", "Guest", "Logo", "Countdown", "Panel names" })
            if (!Listed(greyTexts, name)) failures.Add($"rail-greys-out-while-core-reconnecting: row '{name}' disappeared");
        await ReviewImageWriter.SaveAsync(rail, Path.Combine(evidence, "rail-core-reconnecting.png"));
        studio.ObserveGraphicsRailHealth(new MediaCoreHealth());
        await Task.Delay(150); page.UpdateLayout();
        if (!Descendants(rail).OfType<ButtonBase>().Where(Visible).Any(EffectivelyEnabled)) failures.Add("rail-greys-out-while-core-reconnecting: the rail stayed disabled after the core came back");
        checks.Add("rail-greys-out-while-core-reconnecting: while the core is Recovering every rail action is disabled, the footer names the reason and every row stays listed; a healthy core re-enables it");

        // ---- P2 slots on the rail (Task 7): slot badge, will-replace hint, held chip, and keyed in-place refresh ----
        {
            var slotRows = new[]
            {
                new GraphicsPlaylistRow { Id = "slots-guest", Kind = GraphicsPlaylistRow.Guest, Name = "Guest name", FollowSources = true },
                new GraphicsPlaylistRow { Id = "slots-headline", Kind = GraphicsPlaylistRow.Title, Name = "Headline", Slot = GraphicsSlots.LowerThird,
                    Fields = new Dictionary<string, JsonElement>(StringComparer.Ordinal) { ["title"] = JsonSerializer.SerializeToElement("Slots land today") } },
                new GraphicsPlaylistRow { Id = "slots-sponsor", Kind = GraphicsPlaylistRow.Sponsor, Name = "Sponsor card" },
                new GraphicsPlaylistRow { Id = "slots-tile-names", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names", Hotkey = "F6" },
                new GraphicsPlaylistRow { Id = "slots-plain", Kind = GraphicsPlaylistRow.Title, Name = "Plain note",
                    Fields = new Dictionary<string, JsonElement>(StringComparer.Ordinal) { ["title"] = JsonSerializer.SerializeToElement("No slot") } },
            };
            if (!await studio.GraphicsLibrary.SavePlaylistAsync(slotRows, [])) failures.Add("rail slots: could not seed the slot playlist: " + studio.GraphicsLibrary.Status);
            var guestId = GraphicsPlayoutService.InstanceIdFor("slots-guest", "zoom:ada");
            var sponsorId = GraphicsPlayoutService.InstanceIdFor("slots-sponsor", "");
            NativeGraphicsState Slots(long revision, bool held) => new()
            {
                CoreEpoch = "rail-probe",
                Slots = new NativeGraphicsSlots
                {
                    Configured = true,
                    Occupancy = new Dictionary<string, IReadOnlyList<string>>
                    {
                        [GraphicsSlots.LowerThird] = [guestId],
                        [GraphicsSlots.FullScreen] = held ? [sponsorId] : [],
                    },
                },
                Instances =
                [
                    new NativeGraphicsInstance { InstanceId = guestId, Label = "Guest name", TemplateId = "probe", SourceId = "zoom:ada", Fields = new NativeGraphicsFields { Name = "Ada" },
                        Revision = revision, ProgramRevision = revision, Visibility = held ? "suspended" : "visible", Slot = GraphicsSlots.LowerThird, OccupiedSlot = GraphicsSlots.LowerThird,
                        SuspendedBy = held ? [sponsorId] : [] },
                    .. held ? new[] { new NativeGraphicsInstance { InstanceId = sponsorId, Label = "Sponsor card", TemplateId = "probe", Revision = 1, ProgramRevision = 1, Visibility = "visible",
                        Slot = GraphicsSlots.FullScreen, OccupiedSlot = GraphicsSlots.FullScreen } } : [],
                ],
            };
            // W4: the rail draws no row cards. A SHOW row is its picture tile (slot / tie note and scene badge included); the Tile names row's
            // people list with Fix name… lives in Graphics → Manage, hosted here beside the Studio page so its row card can be judged.
            var manage = new Controls.GraphicsPlayoutControl { Mode = Controls.GraphicsPlayoutMode.Manage, Width = 1100, Height = 900, HorizontalAlignment = HorizontalAlignment.Left, VerticalAlignment = VerticalAlignment.Top, IsHitTestVisible = false };
            var manageRoot = page.Content as Microsoft.UI.Xaml.Controls.Panel;
            // A zero-size Canvas behind the Studio page: it never sizes the page's rows or shows in a Studio picture.
            var manageHost = new Microsoft.UI.Xaml.Controls.Canvas { Width = 0, Height = 0, HorizontalAlignment = HorizontalAlignment.Left, VerticalAlignment = VerticalAlignment.Top };
            manageHost.Children.Add(manage);
            manageRoot?.Children.Insert(0, manageHost);
            await Task.Delay(100);
            manage.Studio = studio;
            var slotPlayout = manage;
            studio.GraphicsPlayout.Observe(Slots(1, held: false));
            rail.SelectRowForProbe("slots-headline");
            await Task.Delay(200); page.UpdateLayout();
            FrameworkElement? Card(string rowId) => rail.TileForProbe(rowId) ?? manage.RowCardForProbe(rowId);
            Microsoft.UI.Xaml.Controls.TextBlock[] Texts(DependencyObject root, string tag) => Descendants(root).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().Where(t => t.Tag as string == tag).ToArray();

            // rail-slot-badge-present was retired with the row cards (W4): a tile carries the slot's consequence ("will replace …", below), and
            // the slot itself is Manage's slot column.
            // rail-tile-names-show-refused: with nobody named, Show on the Tile names row says why, inline on the row, and creates nothing.
            {
                const string check = "rail-tile-names-show-refused";
                // W4: the Tile names row's Show / Hide is FOR THIS SHOT's "Show names"; the core's refusal is written under it.
                var show = Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.Button>().FirstOrDefault(b => b.Tag as string == "rail-shot-names-row" && Visible(b));
                if (show is null) failures.Add($"{check}: FOR THIS SHOT has no Show names button for the Tile names row");
                else
                {
                    var before = studio.GraphicsStrip.OnProgram.Count + studio.GraphicsStrip.OnPreview.Count;
                    if (show.Content as string != "Show names") failures.Add($"{check}: the names button reads '{show.Content}', expected Show names");
                    await studio.GraphicsPlayout.ShowTileNamesAsync("slots-tile-names");   // the row's Show (a probe host has no control surface for the button's path)
                    await Task.Delay(300);
                    // The Show now runs through the playout gate, which re-reads the real (empty) snapshot; the probe's injected state is put back.
                    // A different revision first, so the strip signature changes and the rail redraws from the restored state.
                    studio.GraphicsPlayout.Observe(Slots(2, held: false)); await Task.Delay(100); studio.GraphicsPlayout.Observe(Slots(1, held: false)); await Task.Delay(100); page.UpdateLayout();
                    var refusals = Texts(rail, "rail-shot-names-row-reason").Where(Visible).Select(t => t.Text).ToArray();
                    if (!refusals.Any(t => t.Contains(GraphicsPlayoutService.NobodyNamedReason))) failures.Add($"{check}: no inline refusal reads the nobody-named reason (saw [{string.Join(" | ", refusals)}])");
                    if (studio.GraphicsStrip.OnProgram.Count + studio.GraphicsStrip.OnPreview.Count != before) failures.Add($"{check}: Show on the Tile names row changed the strip");
                }
                checks.Add($"{check}: Show on the Tile names row with nobody named shows the plain reason inline and puts nothing on Program or Preview");
            }
            // ---- P4 Task 9: Tile names on the rail: people list, grouped ON AIR chip, armed state, Source menu items ----
            {
                const string rowId = "slots-tile-names";
                var originalWidth = studio.GraphicsRailWidth;
                GraphicsTileNameCandidate[] people =
                [
                    new("zoom:ada", 1, true, false, "Ada Otieno", "Head of Product", null),
                    new("zoom:ben", 2, true, false, null, "", "Ben's iPhone"),   // Zoom's own name, a device name: flagged
                    new("zoom:chi", 3, true, false, "Chi Nwosu", "", null),      // named, but her tile is too small
                    new("zoom:dana", 4, true, false, null, "", null),            // no name at all: listed, with Fix name…
                ];
                NativeGraphicsInstance Plate(string person, string label, bool drawn, string tileState) => new()
                {
                    InstanceId = GraphicsPlayoutService.InstanceIdFor(rowId, "zoom:" + person), Label = label, TemplateId = "probe", SourceId = "zoom:" + person, Slot = GraphicsSlots.TileNames, SlotGroup = rowId,
                    Revision = 1, ProgramRevision = 1, Visibility = "visible", Tile = new NativeGraphicsTile("probe-compact", 1, tileState, drawn ? "full" : "", drawn),
                };
                NativeGraphicsState TileState(bool drawn) => Slots(1, held: false) with { Instances = [.. Slots(1, held: false).Instances,
                    Plate("ada", "Tile names · Ada Otieno", drawn, drawn ? "shown" : "one-up"), Plate("ben", "Tile names · Ben's iPhone", drawn, drawn ? "shown" : "one-up"),
                    Plate("chi", "Tile names · Chi Nwosu", false, drawn ? "too-small" : "one-up")] };
                var tileCard = () => Card(rowId);
                string[] Chips() => Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().Where(t => Visible(t) && (t.Text.StartsWith("Names ·", StringComparison.Ordinal) || t.Text.StartsWith("Tile names · armed", StringComparison.Ordinal))).Select(t => t.Text).ToArray();
                Microsoft.UI.Xaml.Controls.Border? Person(string source) => tileCard() is { } c ? Descendants(c).OfType<Microsoft.UI.Xaml.Controls.Border>().FirstOrDefault(b => b.Tag as string == "tile-person:zoom:" + source) : null;
                string[] Words(DependencyObject root) => Descendants(root).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().Where(Visible).Select(t => t.Text).ToArray();
                Microsoft.UI.Xaml.Controls.Button? Fix(string source) => Person(source) is { } b ? Descendants(b).OfType<Microsoft.UI.Xaml.Controls.Button>().FirstOrDefault(x => x.Content as string == GraphicsOperateWords.FixName) : null;
                static double Luminance(Windows.UI.Color c) { static double F(byte v) { var x = v / 255.0; return x <= 0.03928 ? x / 12.92 : Math.Pow((x + 0.055) / 1.055, 2.4); } return 0.2126 * F(c.R) + 0.7152 * F(c.G) + 0.0722 * F(c.B); }
                static double Contrast(Brush a, Brush b) { var (x, y) = (Luminance(((SolidColorBrush)a).Color), Luminance(((SolidColorBrush)b).Color)); if (x < y) (x, y) = (y, x); return (x + 0.05) / (y + 0.05); }

                // The refusal the Show check above left on this row expires after six seconds; wait it out so the pictures show the row as it is.
                await Task.Delay(GraphicsPlayoutService.RefusalVisible + TimeSpan.FromMilliseconds(400));
                async Task Shoot(string name)
                {
                    // The chip's people list and the row's: open, scrolled into view, then the rail and the row card as two pictures.
                    foreach (var e in Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.Expander>().Where(x => x.Tag as string == "tile-names-chip-people")) e.IsExpanded = true;
                    Descendants(rail).OfType<Controls.GraphicsRailShot>().FirstOrDefault()?.StartBringIntoView();   // FOR THIS SHOT (the row card is Manage's)
                    await Task.Delay(500); page.UpdateLayout();
                    await ReviewImageWriter.SaveAsync(rail, Path.Combine(evidence, name + ".png"));
                    // The row card itself is Manage's (hosted behind the Studio page here, not capturable); the Graphics probe owns its pictures.
                }
                async Task ShootChip(string name)
                {
                    // The grouped ON AIR chip on its own (the rail picture is scrolled to the row), with its people list open.
                    var title = Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().FirstOrDefault(t => Visible(t) && (t.Text.StartsWith("Names ·", StringComparison.Ordinal) || t.Text.StartsWith("Tile names · armed", StringComparison.Ordinal)));
                    var chip = title is null ? null : AncestorsOf(title).OfType<Microsoft.UI.Xaml.Controls.Border>().FirstOrDefault(b => b.CornerRadius.TopLeft >= 8);
                    if (chip is null) { failures.Add($"tile names chip picture: no grouped chip to capture for {name}"); return; }
                    await ReviewImageWriter.SaveAsync(chip, Path.Combine(evidence, name + ".png"));
                }
                studio.GraphicsRailWidth = 380;
                studio.GraphicsPlayout.Observe(TileState(drawn: true));
                await Task.Delay(250); page.UpdateLayout();
                studio.GraphicsPlayout.ObserveTileNames(people);   // after the strip tick: the view model's own roster sync has nothing to say in this probe
                slotPlayout.ExpandTilePeopleForProbe(rowId, true);
                await Task.Delay(300); page.UpdateLayout();

                // rail-tile-names-footer-follows-state: the footer never says "nobody has a name yet" while the list shows named people, and
                // it says it (truthfully) while nobody is named, and clears when the last unnamed person gets a name.
                {
                    const string check = "rail-tile-names-footer-follows-state";
                    const string nobody = "nobody on the show has a name yet";
                    if (rail.FooterTextForProbe.Contains(nobody)) failures.Add($"{check}: the footer says '{rail.FooterTextForProbe}' with three people named");
                    studio.GraphicsPlayout.ObserveTileNames([people[3]]);   // only Dana, who has no name
                    await studio.GraphicsPlayout.ShowTileNamesAsync(rowId);
                    await Task.Delay(300); page.UpdateLayout();
                    if (!rail.FooterTextForProbe.Contains(nobody)) failures.Add($"{check}: with nobody named the footer reads '{rail.FooterTextForProbe}', expected the nobody-named reason");
                    studio.GraphicsPlayout.ObserveTileNames([people[0], people[1], people[2], new GraphicsTileNameCandidate("zoom:dana", 4, true, false, "Dana Reyes", "", null)]);   // Fix name on the last unnamed person
                    await Task.Delay(300); page.UpdateLayout();
                    if (rail.FooterTextForProbe.Contains(nobody)) failures.Add($"{check}: after the last person was named the footer still reads '{rail.FooterTextForProbe}'");
                    // The Show above ran through the playout gate, which re-read the real (empty) snapshot: put the injected state back.
                    studio.GraphicsPlayout.Observe(TileState(drawn: true));
                    await Task.Delay(250); page.UpdateLayout();
                    studio.GraphicsPlayout.ObserveTileNames(people);
                    await Task.Delay(300); page.UpdateLayout();
                    checks.Add($"{check}: the footer says nobody is named only while that is true and clears once the last unnamed person has a name");
                }
                // rail-tile-names-people-list: every routed person is listed with origin, flag, tile state and reason; Fix name… on each.
                {
                    const string check = "rail-tile-names-people-list";
                    foreach (var who in new[] { "ada", "ben", "chi", "dana" })
                        if (Person(who) is not { } row || !Visible(row)) failures.Add($"{check}: {who} is not listed");
                    var ada = Person("ada") is { } a ? Words(a) : [];
                    var ben = Person("ben") is { } b ? Words(b) : [];
                    var chi = Person("chi") is { } c ? Words(c) : [];
                    var dana = Person("dana") is { } d ? Words(d) : [];
                    if (!ada.Contains("Ada Otieno") || !ada.Contains(GraphicsOperateWords.OriginSources) || ada.Contains(GraphicsOperateWords.TileTooSmall) || ada.Contains(GraphicsOperateWords.NotInThisScene)) failures.Add($"{check}: Ada reads [{string.Join(" | ", ada)}], expected her name, from Sources and no tile state (shown)");
                    if (!ben.Contains("Ben's iPhone") || !ben.Contains(GraphicsOperateWords.OriginZoom) || !ben.Contains(GraphicsTileNames.FlagText(GraphicsTileNames.DeviceName))) failures.Add($"{check}: Ben reads [{string.Join(" | ", ben)}], expected from Zoom and 'Looks like a device name'");
                    if (!chi.Contains(GraphicsOperateWords.TileTooSmall)) failures.Add($"{check}: Chi reads [{string.Join(" | ", chi)}], expected 'tile too small'");
                    if (!dana.Contains(GraphicsOperateWords.NoName)) failures.Add($"{check}: Dana reads [{string.Join(" | ", dana)}], expected 'no name'");
                    foreach (var who in new[] { "ada", "ben", "chi", "dana" })
                        if (Fix(who) is not { } fix || !Visible(fix) || !fix.IsEnabled || !fix.IsTabStop) failures.Add($"{check}: {who} has no visible, enabled, tabbable Fix name… button");
                    var header = tileCard() is { } hc ? Words(hc).FirstOrDefault(t => t.StartsWith("People ·", StringComparison.Ordinal)) : null;
                    var headerBlock = tileCard() is { } hb ? Descendants(hb).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().FirstOrDefault(t => t.Text.StartsWith("People ·", StringComparison.Ordinal)) : null;
                    if (header is null || !header.Contains("4") || !header.Contains("1 flagged") || !header.Contains("1 no name") || headerBlock?.IsTextTrimmed == true) failures.Add($"{check}: the expander header reads '{header}', expected 4 people, 1 flagged, 1 no name, none of it cut off");
                    checks.Add($"{check}: the expander lists Ada (from Sources, shown), Ben's iPhone (from Zoom, 'Looks like a device name'), Chi ('tile too small') and Dana ('no name'), each with a tabbable Fix name… button, and its header counts them");
                }
                // rail-tile-names-grouped-chip: four plates, three drawn... two drawn here; one chip, one count.
                {
                    const string check = "rail-tile-names-grouped-chip";
                    var chipTexts = Chips();
                    if (!chipTexts.SequenceEqual(["Names · 2"])) failures.Add($"{check}: ON AIR shows [{string.Join(" | ", chipTexts)}], expected one pill reading 'Names · 2'");
                    var guestStillThere = Words(rail).Contains("Guest name · Ada");
                    if (!guestStillThere) failures.Add($"{check}: grouping the plates lost the Guest chip");
                    await Shoot("rail-tile-names-380");
                    await ShootChip("rail-tile-names-chip-380");
                    var chipNames = Descendants(rail).OfType<Controls.GraphicsOnAirStripControl>().FirstOrDefault()?.PillPeopleForProbe().ToArray() ?? [];
                    if (!chipNames.Contains("Ada Otieno") || !chipNames.Contains("zoom:ben") && !chipNames.Any(n => n.Contains("Ben"))) failures.Add($"{check}: the chip's people list reads [{string.Join(" | ", chipNames)}], expected Ada and Ben");
                    checks.Add($"{check}: the drawn plates of the Tile names row are ONE ON AIR pill reading 'Names · 2' (not one chip per person)");
                }
                // rail-tile-names-minimum-width (W4): at the rail's minimum width (300) FOR THIS SHOT (the switch, its note and Show / Hide names)
                // stays inside the rail; the people list with Fix name… is Manage's and keeps its own width.
                {
                    const string check = "rail-tile-names-minimum-width";
                    studio.GraphicsRailWidth = 300;
                    await Task.Delay(300); page.UpdateLayout();
                    if (Math.Abs(rail.ActualWidth - 300) > 1) failures.Add($"{check}: the rail is {rail.ActualWidth:F0} px, expected 300");
                    var shot = Descendants(rail).OfType<Controls.GraphicsRailShot>().FirstOrDefault();
                    if (shot is null || !Visible(shot)) failures.Add($"{check}: FOR THIS SHOT is not shown for a show with a Tile names row");
                    else
                    {
                        foreach (var element in Descendants(shot).OfType<FrameworkElement>().Where(e => e is Microsoft.UI.Xaml.Controls.Button or Microsoft.UI.Xaml.Controls.ToggleSwitch or Microsoft.UI.Xaml.Controls.TextBlock).Where(Visible).Where(e => e.ActualWidth > 0))
                        {
                            var at = element.TransformToVisual(rail).TransformPoint(new(0, 0));
                            if (at.X < -1 || at.X + element.ActualWidth > rail.ActualWidth + 1)
                                failures.Add($"{check}: FOR THIS SHOT's {element.GetType().Name} '{(element as Microsoft.UI.Xaml.Controls.TextBlock)?.Text ?? (element as Microsoft.UI.Xaml.Controls.ContentControl)?.Content}' leaves the rail at 300 px (x {at.X:F0}..{at.X + element.ActualWidth:F0} of {rail.ActualWidth:F0})");
                        }
                    }
                    await Shoot("rail-tile-names-300");
                    studio.GraphicsRailWidth = 380;
                    await Task.Delay(250); page.UpdateLayout();
                    checks.Add($"{check}: at the minimum rail width (300) FOR THIS SHOT's names switch, note and Show / Hide names stay inside the rail");
                }
                // rail-tile-names-keeps-rows-and-focus: a snapshot tick rewrites words in place; focus on a button survives.
                {
                    const string check = "rail-tile-names-keeps-rows-and-focus";
                    var adaRow = Person("ada"); var fixAda = Fix("ada");
                    var builds = slotPlayout.CardBuildsForProbe;
                    var focused = fixAda?.Focus(FocusState.Programmatic) == true && Microsoft.UI.Xaml.Input.FocusManager.GetFocusedElement(page.XamlRoot) == fixAda;
                    if (!focused) failures.Add($"{check}: Fix name… did not take focus (it is not reachable by keyboard)");
                    for (var tick = 0; tick < 6; tick++)
                    {
                        var next = TileState(drawn: true) with { Instances = [.. TileState(drawn: true).Instances.Select(i => i with { Revision = 2 + tick, ProgramRevision = 2 + tick })] };
                        studio.GraphicsPlayout.Observe(next);
                        studio.GraphicsPlayout.ObserveTileNames(people);
                        await Task.Delay(60); page.UpdateLayout();
                    }
                    if (!ReferenceEquals(adaRow, Person("ada")) || !ReferenceEquals(fixAda, Fix("ada"))) failures.Add($"{check}: six strip ticks replaced Ada's row or her Fix name… button");
                    if (slotPlayout.CardBuildsForProbe != builds) failures.Add($"{check}: six strip ticks rebuilt {slotPlayout.CardBuildsForProbe - builds} row card(s)");
                    if (Microsoft.UI.Xaml.Input.FocusManager.GetFocusedElement(page.XamlRoot) != fixAda) failures.Add($"{check}: focus left Fix name… across the refresh");
                    // A person who joins is inserted; one who leaves is removed; the others keep their elements.
                    var benRow = Person("ben");
                    studio.GraphicsPlayout.ObserveTileNames([.. people, new GraphicsTileNameCandidate("zoom:eli", 5, true, false, "Eli Park", "", null)]);
                    await Task.Delay(120); page.UpdateLayout();
                    if (Person("eli") is null) failures.Add($"{check}: a person who joined is not listed");
                    if (!ReferenceEquals(benRow, Person("ben"))) failures.Add($"{check}: a join replaced another person's row");
                    studio.GraphicsPlayout.ObserveTileNames(people);
                    await Task.Delay(120); page.UpdateLayout();
                    if (Person("eli") is not null) failures.Add($"{check}: a person who left is still listed");
                    checks.Add($"{check}: six strip ticks keep every row card, Ada's row and her Fix name… button (focus stays on it); a join inserts one row and a leave removes one, the rest untouched");
                }
                // rail-tile-names-contrast: flag chips and muted words on the panel colours, 4.5:1.
                {
                    const string check = "rail-tile-names-contrast";
                    var pairs = new (string Name, Brush Fore, Brush Back)[]
                    {
                        ("flag chip text on its chip", Controls.StudioBrushes.Pending, Controls.StudioBrushes.SurfaceRaised),
                        ("flag chip text on StudioPanelBrush", Controls.StudioBrushes.Pending, Controls.StudioBrushes.Panel),
                        ("flag chip text on a person row", Controls.StudioBrushes.Pending, Controls.StudioBrushes.Field),
                        ("origin words on a person row", Controls.StudioBrushes.Muted, Controls.StudioBrushes.Field),
                        ("name on a person row", Controls.StudioBrushes.Text, Controls.StudioBrushes.Field),
                    };
                    foreach (var (name, fore, back) in pairs)
                        if (Contrast(fore, back) < 4.5) failures.Add($"{check}: {name} is {Contrast(fore, back):F2}:1, below 4.5:1");
                    checks.Add($"{check}: flag chip text is " + string.Join(", ", pairs.Take(3).Select(p => $"{Contrast(p.Fore, p.Back):F1}:1 {p.Name.Replace("flag chip text on ", "on ")}")) + " (needs 4.5:1)");
                }
                // rail-tile-names-armed: up with nothing drawn reads armed, with the red outline only; it is not counted as on air.
                {
                    const string check = "rail-tile-names-armed";
                    studio.GraphicsPlayout.Observe(TileState(drawn: false));
                    await Task.Delay(250); page.UpdateLayout();
                    studio.GraphicsPlayout.ObserveTileNames(people);
                    await Task.Delay(250); page.UpdateLayout();
                    var chipTexts = Chips();
                    if (!chipTexts.SequenceEqual([GraphicsOperateWords.TileNamesArmed])) failures.Add($"{check}: ON AIR shows [{string.Join(" | ", chipTexts)}], expected the armed chip");
                    var count = Words(rail).FirstOrDefault(t => System.Text.RegularExpressions.Regex.IsMatch(t, @"^\d+ on air")) ?? "";
                    if (!count.Contains("1 armed") || count.Contains("people")) failures.Add($"{check}: the ON AIR count reads '{count}', expected the armed group counted apart from on air");
                    if (studio.GraphicsStrip.OnProgram.Any(i => i.RowId == rowId)) failures.Add($"{check}: an armed plate is counted on Program");
                    if (!GraphicsPlayoutService.RowArmed(studio.GraphicsStrip, rowId)) failures.Add($"{check}: the strip does not report the row armed");
                    var armedChip = Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().FirstOrDefault(t => t.Text == GraphicsOperateWords.TileNamesArmed && Visible(t));
                    var outline = armedChip is null ? null : AncestorsOf(armedChip).OfType<Microsoft.UI.Xaml.Controls.Border>().FirstOrDefault(b => b.CornerRadius.TopLeft >= 8);
                    if (outline?.BorderBrush is not SolidColorBrush armedBrush || Controls.StudioBrushes.Air is not SolidColorBrush air || armedBrush.Color != air.Color) failures.Add($"{check}: the armed chip is not outlined in the red of StudioBrushes.Air");
                    // W4: the row's own button is FOR THIS SHOT's names button; armed counts as up, so a press hides it.
                    var namesButton = Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.Button>().FirstOrDefault(b => b.Tag as string == "rail-shot-names-row" && Visible(b));
                    if (namesButton?.Content as string != "Hide names") failures.Add($"{check}: FOR THIS SHOT's names button reads '{namesButton?.Content}' while armed, expected Hide names (a press hides it)");
                    await Shoot("rail-tile-names-armed-380");
                    await ShootChip("rail-tile-names-armed-chip-380");
                    checks.Add($"{check}: with the group up and nothing drawn the chip reads 'Tile names · armed' outlined in red, FOR THIS SHOT offers Hide names, and the ON AIR count says '1 armed', never on air");
                }
                // source-menu-tile-names: the Source menu's items, rendered through the real renderer (a flyout is not capturable, so its items are hosted in a presenter).
                {
                    const string check = "source-menu-tile-names";
                    var contexts = new (string Title, SourceMenuContext Context)[]
                    {
                        ("A person with a tile name", new("zoom:ada", "Ada Otieno", 1, true, true, true, false, "p1", TileNamesRow: true, TileNamesRowId: rowId)),
                        ("A person whose tile name is hidden", new("zoom:ada", "Ada Otieno", 1, true, true, true, false, "p1", TileNamesRow: true, TileNameHidden: true, TileNamesRowId: rowId)),
                        ("No Tile names row", new("zoom:ada", "Ada Otieno", 1, true, true, true, false, "p1")),
                    };
                    var host = new Microsoft.UI.Xaml.Controls.StackPanel { Spacing = 12, Padding = new Thickness(12), Background = Controls.StudioBrushes.Background, HorizontalAlignment = HorizontalAlignment.Left, VerticalAlignment = VerticalAlignment.Top };
                    var allItems = new List<string>();
                    foreach (var (title, context) in contexts)
                    {
                        var flyout = new Microsoft.UI.Xaml.Controls.MenuFlyout();
                        ContextMenuRenderer.Render(flyout, SourceMenuBuilder.BuildItems(context), _ => Task.CompletedTask);
                        var presenter = new Microsoft.UI.Xaml.Controls.MenuFlyoutPresenter { MinWidth = 330 };
                        foreach (var item in flyout.Items.ToArray()) { flyout.Items.Remove(item); presenter.Items.Add(item); }
                        allItems.AddRange(presenter.Items.OfType<Microsoft.UI.Xaml.Controls.MenuFlyoutItemBase>().OfType<Microsoft.UI.Xaml.Controls.MenuFlyoutItem>().Select(i => title + ": " + i.Text + (i.IsEnabled ? "" : " [disabled]")));
                        host.Children.Add(new Microsoft.UI.Xaml.Controls.TextBlock { Text = title, FontSize = 11, Foreground = Controls.StudioBrushes.Muted });
                        host.Children.Add(presenter);
                    }
                    if (page.Content is Microsoft.UI.Xaml.Controls.Panel root)
                    {
                        root.Children.Add(host);
                        await Task.Delay(300); page.UpdateLayout();
                        await ReviewImageWriter.SaveAsync(host, Path.Combine(evidence, "source-menu-tile-names.png"));
                        root.Children.Remove(host);
                    }
                    else failures.Add($"{check}: the Studio page has no panel to host the menu capture");
                    string[] expected = ["Fix name (for tile names)…", "Hide tile name", "Show tile name", "No Tile names row"];
                    foreach (var word in expected)
                        if (!allItems.Any(i => i.Contains(word))) failures.Add($"{check}: no rendered item reads '{word}' (items: {string.Join(" | ", allItems)})");
                    if (allItems.Count(i => i.Contains("No Tile names row") && i.Contains("[disabled]")) != 2) failures.Add($"{check}: without a Tile names row both tile name items should read 'No Tile names row' and be disabled");
                    checks.Add($"{check}: the Source menu renders Fix name (for tile names)…, Hide tile name / Show tile name, and both disabled with 'No Tile names row' when the show has none");
                }

                studio.GraphicsRailWidth = originalWidth;
                studio.GraphicsPlayout.Observe(Slots(2, held: false)); await Task.Delay(120); studio.GraphicsPlayout.Observe(Slots(1, held: false));
                await Task.Delay(150); page.UpdateLayout();
            }
            // rail-hint-says-will-replace-guest-name
            {
                const string check = "rail-hint-says-will-replace-guest-name";
                var hints = Texts(rail, "slot-hint").Where(Visible).Select(t => t.Text).ToArray();
                if (!hints.Contains(GraphicsOperateWords.WillReplace("Guest name · Ada"))) failures.Add($"{check}: no hint reads 'will replace Guest name · Ada' (visible hints: [{string.Join(" | ", hints)}])");
                if (Card("slots-headline") is { } headline && !Texts(headline, "slot-hint").Any(t => Visible(t) && t.Text == "will replace Guest name · Ada")) failures.Add($"{check}: the hint is not under the Headline row");
                if (Card("slots-plain") is { } plain && Texts(plain, "slot-hint").Any(Visible)) failures.Add($"{check}: a Free row shows a hint");
                await ReviewImageWriter.SaveAsync(rail, Path.Combine(evidence, "rail-slots-will-replace-hint.png"));
                checks.Add($"{check}: with the Guest lower third on air, the Headline row (Lower third slot) reads 'will replace Guest name · Ada'; a Free row has no hint");
            }
            // rail-hint-refresh-does-not-rebuild-rows: ten strip ticks that change the strip keep every row card and hint element.
            {
                const string check = "rail-hint-refresh-does-not-rebuild-rows";
                var ids = new[] { "slots-guest", "slots-headline", "slots-sponsor", "slots-plain" };
                var before = ids.Select(Card).ToArray();
                var hintBefore = Card("slots-headline") is { } c0 ? Texts(c0, "slot-hint").Single() : null;
                var builds = slotPlayout.CardBuildsForProbe;
                for (var tick = 0; tick < 10; tick++)
                {
                    studio.GraphicsPlayout.Observe(Slots(2 + tick, held: false));
                    await Task.Delay(40); page.UpdateLayout();
                }
                var after = ids.Select(Card).ToArray();
                for (var i = 0; i < ids.Length; i++)
                    if (before[i] is null || !ReferenceEquals(before[i], after[i])) failures.Add($"{check}: the {ids[i]} row container was replaced by a strip tick");
                if (slotPlayout.CardBuildsForProbe != builds) failures.Add($"{check}: ten strip ticks rebuilt {slotPlayout.CardBuildsForProbe - builds} row card(s)");
                var hintAfter = Card("slots-headline") is { } c1 ? Texts(c1, "slot-hint").SingleOrDefault() : null;
                if (hintBefore is null || !ReferenceEquals(hintBefore, hintAfter) || hintAfter.Text != "will replace Guest name · Ada") failures.Add($"{check}: the hint element changed or lost its words across the ticks");
                checks.Add($"{check}: ten strip ticks keep every row container and the hint element (no card rebuilt), and the hint still reads the same");
            }
            // rail-held-chip-says-hidden-under-sponsor-card
            {
                const string check = "rail-held-chip-says-hidden-under-sponsor-card";
                studio.GraphicsPlayout.Observe(Slots(20, held: true));
                await Task.Delay(200); page.UpdateLayout();
                if (!studio.GraphicsStrip.Held.Select(i => i.InstanceId).SequenceEqual([guestId])) failures.Add($"{check}: the strip does not hold the Guest graphic (held: [{string.Join(", ", studio.GraphicsStrip.Held.Select(i => i.InstanceId))}])");
                var chip = Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.Border>().FirstOrDefault(b => b.Tag as string == guestId && Visible(b));
                if (chip is null) failures.Add($"{check}: no held chip for the Guest graphic in the rail");
                else
                {
                    var words = Descendants(chip).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().Where(Visible).Select(t => t.Text).Concat(Pill(guestId).Words).ToArray();
                    if (!words.Contains(GraphicsOperateWords.HiddenUnder("Sponsor card"))) failures.Add($"{check}: the held chip reads [{string.Join(" | ", words)}], expected 'hidden under Sponsor card'");
                    if (!words.Contains(GraphicsOperateWords.Held)) failures.Add($"{check}: the held chip's clock does not read 'held' (it reads [{string.Join(" | ", words)}])");
                    if (!Pill(guestId).Buttons.Any(b => b.Content as string == GraphicsOperateWords.Hide)) failures.Add($"{check}: the held chip has no Hide button");
                    if (ReferenceEquals(chip.BorderBrush, Controls.StudioBrushes.Air)) failures.Add($"{check}: the held chip wears the on-air red");
                    if (chip.Opacity >= 1) failures.Add($"{check}: the held chip is not dimmed");
                    // Held is off air: no part of the chip (border, dot, clock, text) may wear the on-air red.
                    foreach (var text in Descendants(chip).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().Where(Visible))
                        if (text.Foreground is SolidColorBrush fg && Controls.StudioBrushes.Air is SolidColorBrush air && fg.Color == air.Color) failures.Add($"{check}: held chip text '{text.Text}' is drawn in on-air red");
                    foreach (var dot in Descendants(chip).OfType<Microsoft.UI.Xaml.Shapes.Ellipse>())
                        if (dot.Fill is SolidColorBrush fill && Controls.StudioBrushes.Air is SolidColorBrush air2 && fill.Color == air2.Color) failures.Add($"{check}: the held chip's dot is on-air red");
                    var order = Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.Border>().Where(b => b.Tag is string t && (t == guestId || t == sponsorId) && b.Opacity > 0 && Visible(b)
                        && b.BorderThickness.Left == 1 && b.CornerRadius.TopLeft == 8).Select(b => (string)b.Tag!).ToArray();
                    if (!order.SequenceEqual([sponsorId, guestId])) failures.Add($"{check}: the ON AIR chips read [{string.Join(", ", order)}], expected the on-air Sponsor card before the held Guest");
                }
                var airTexts = Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().Where(Visible).Select(t => t.Text).ToArray();
                if (!airTexts.Any(t => t.StartsWith("1 on air", StringComparison.Ordinal) && t.Contains("1 held", StringComparison.Ordinal))) failures.Add($"{check}: the ON AIR count does not say '1 on air · 1 held' (found [{string.Join(" | ", airTexts.Where(t => t.Contains("on air", StringComparison.Ordinal)))}])");
                await ReviewImageWriter.SaveAsync(rail, Path.Combine(evidence, "rail-slots-held-chip.png"));
                await ReviewImageWriter.SaveAsync(page, Path.Combine(evidence, "studio-rail-slots-held-1600x900.png"));
                checks.Add($"{check}: a lower third suspended under the Sponsor card keeps a dimmed chip after the on-air Sponsor chip that reads 'held' and 'hidden under Sponsor card', keeps Hide, and the ON AIR count says '1 on air · 1 held'");
            }
            // rail-tie-preview-chip-says-with-scene (P3 Task 6): a tied graphic the next cut brings sits on Preview as "with <scene>", has no
            // cue to remove, and a tie hold is the row's "hidden until the next cut into its scenes" note. Core state only.
            {
                const string check = "rail-tie-preview-chip-says-with-scene";
                var tiePreviewScene = studio.GraphicsTieSceneNames.FirstOrDefault();
                var headlineId = GraphicsPlayoutService.InstanceIdFor("slots-headline", ""); var plainId = GraphicsPlayoutService.InstanceIdFor("slots-plain", "");
                NativeGraphicsState Ties(bool hold) => new()
                {
                    CoreEpoch = "rail-probe",
                    SceneTies = new NativeGraphicsSceneTies("program-scene", tiePreviewScene.Key ?? "", null, null),
                    Instances =
                    [
                        // Ruling 8: a tied row on air in the Program scene and tied to the Preview scene stays on air; it gets a Preview chip too.
                        new NativeGraphicsInstance { InstanceId = sponsorId, Label = "Sponsor card", TemplateId = "probe", Revision = 1, ProgramRevision = 1, Visibility = "visible", Scope = "scene",
                            SceneIds = ["program-scene", tiePreviewScene.Key ?? "x"], FollowScene = true, TieStays = true },
                        new NativeGraphicsInstance { InstanceId = headlineId, Label = "Headline", TemplateId = "probe", Revision = 2, Scope = "scene", SceneIds = [tiePreviewScene.Key ?? "x"], FollowScene = true, TiePreview = true },
                        new NativeGraphicsInstance { InstanceId = plainId, Label = "Plain note", TemplateId = "probe", Revision = 2, Scope = "scene", SceneIds = ["elsewhere"], FollowScene = true, TieHold = hold ? "hidden-until-entry" : "" },
                    ],
                };
                studio.GraphicsPlayout.Observe(Ties(hold: false));
                await Task.Delay(200); page.UpdateLayout();
                // Round 0c: cued graphics have no ON AIR pill; the tied Headline's tile says "with <scene>" and offers no Remove cue.
                var tile = rail.TileForProbe("slots-headline");
                var expected = GraphicsOperateWords.WithScene(tiePreviewScene.Value ?? "");
                if (tile is null) failures.Add($"{check}: no SHOW tile for the tied Headline");
                else
                {
                    var words = Texts(tile, "slot-hint").Where(Visible).Select(t => t.Text).ToArray();
                    if (!words.Any(w => w.StartsWith(expected, StringComparison.Ordinal))) failures.Add($"{check}: the Headline tile's note reads [{string.Join(" | ", words)}], expected '{expected}'");
                    if (Descendants(tile).OfType<ButtonBase>().Any(b => Visible(b) && b.Tag as string == "rail-tile-remove-cue")) failures.Add($"{check}: a tie preview tile offers Remove cue");
                    if (Pill(headlineId).Buttons.Count != 0) failures.Add($"{check}: the cued tie preview has an ON AIR pill");
                }
                // The staying row keeps its on-air pill with Hide; the header counts both previews.
                if (!Pill(sponsorId).Buttons.Any(b => b.Content as string == GraphicsOperateWords.Hide)) failures.Add($"{check}: the tied row that stays on air lost its ON AIR pill or Hide");
                var header = Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().Where(Visible).Select(t => t.Text).FirstOrDefault(t => t.Contains("on air", StringComparison.Ordinal) && t.Contains("cued", StringComparison.Ordinal));
                if (header != "1 on air · 2 cued") failures.Add($"{check}: the ON AIR header reads '{header}', expected '1 on air · 2 cued' (the entering and the staying tie preview)");
                var tileElements = tile?.ElementsForProbe.ToArray() ?? [];
                studio.GraphicsPlayout.Observe(Ties(hold: true));
                await Task.Delay(200); page.UpdateLayout();
                if (tile is null || !ReferenceEquals(tile, rail.TileForProbe("slots-headline")) || !tile.ElementsForProbe.SequenceEqual(tileElements, ReferenceEqualityComparer.Instance))
                    failures.Add($"{check}: a tie hold on another row rebuilt the Headline tile");
                var hints = Texts(rail, "slot-hint").Where(Visible).Select(t => t.Text).ToArray();
                if (!hints.Contains(GraphicsOperateWords.HiddenUntilNextCut)) failures.Add($"{check}: no row note reads '{GraphicsOperateWords.HiddenUntilNextCut}' (visible: [{string.Join(" | ", hints)}])");
                await ReviewImageWriter.SaveAsync(rail, Path.Combine(evidence, "rail-scene-ties-preview-with-chip.png"));
                checks.Add($"{check}: a tied graphic the core marks tiePreview reads '{expected}' on its SHOW tile with no Remove cue and no ON AIR pill, the tied row that stays on air keeps its pill with Hide, the header counts both previews, and a tie hold adds the row note '{GraphicsOperateWords.HiddenUntilNextCut}' without rebuilding the tile");
            }
            // rail-held-scene-chip-says-hidden-in-this-scene (P3 Task 6): the core's "@scene" hold is the chip's own words, not "hidden under ...".
            {
                const string check = "rail-held-scene-chip-says-hidden-in-this-scene";
                var logoId = GraphicsPlayoutService.InstanceIdFor("slots-plain", "");
                studio.GraphicsPlayout.Observe(new NativeGraphicsState
                {
                    CoreEpoch = "rail-probe",
                    Instances = [new NativeGraphicsInstance { InstanceId = logoId, Label = "Plain note", TemplateId = "probe", Revision = 3, ProgramRevision = 3, Visibility = "visible", SuspendedBy = ["@scene"] }],
                });
                await Task.Delay(200); page.UpdateLayout();
                var chip = Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.Border>().FirstOrDefault(b => b.Tag as string == logoId && b.BorderThickness.Left == 1 && b.CornerRadius.TopLeft == 8 && Visible(b));
                if (chip is null) failures.Add($"{check}: no held chip for the scene-held graphic");
                else
                {
                    var words = Descendants(chip).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().Where(Visible).Select(t => t.Text).Concat(Pill(logoId).Words).ToArray();
                    if (!words.Contains(GraphicsOperateWords.HiddenInThisScene)) failures.Add($"{check}: the held chip reads [{string.Join(" | ", words)}], expected '{GraphicsOperateWords.HiddenInThisScene}'");
                    if (words.Any(t => t.StartsWith("hidden under", StringComparison.Ordinal))) failures.Add($"{check}: the held chip says 'hidden under ...'");
                    if (!Pill(logoId).Buttons.Any(b => b.Content as string == GraphicsOperateWords.Hide)) failures.Add($"{check}: the held chip has no Hide button");
                }
                if (studio.GraphicsStrip.OnProgram.Count != 0) failures.Add($"{check}: a scene-held graphic counts as on Program");
                await ReviewImageWriter.SaveAsync(rail, Path.Combine(evidence, "rail-scene-ties-held-in-this-scene-chip.png"));
                await ReviewImageWriter.SaveAsync(page, Path.Combine(evidence, "studio-rail-scene-ties-held-1600x900.png"));
                checks.Add($"{check}: an instance the core holds with suspendedBy [\"@scene\"] keeps a dimmed held chip reading '{GraphicsOperateWords.HiddenInThisScene}' with Hide, and never counts as on Program");
            }
            // ---- P3 Task 7: purple scene badges, the tie notes and chips, and the scene menu's tied rows ----
            {
                var tieProgram = studio.ActiveSceneId;
                var tied = await studio.GraphicsLibrary.SaveRowTiesAsync("slots-headline", new GraphicsSceneTies { Mode = GraphicsSceneTies.Only, Scenes = [new("interview", "Interview")] })
                    && await studio.GraphicsLibrary.SaveRowTiesAsync("slots-sponsor", new GraphicsSceneTies { Mode = GraphicsSceneTies.Only, Scenes = [new("interview", "Interview"), new("intro", "Intro"), new("panel", "Panel")] })
                    && await studio.GraphicsLibrary.SaveRowTiesAsync("slots-plain", new GraphicsSceneTies { Mode = GraphicsSceneTies.Except, Scenes = [new("speaker-slides", "Speaker + Slides")] });
                if (!tied) failures.Add("rail scene ties: could not seed the tied rows: " + studio.GraphicsLibrary.Status);
                studio.GraphicsPlayout.Observe(Slots(40, held: false));
                await Task.Delay(250); page.UpdateLayout();
                Microsoft.UI.Xaml.Controls.Border[] SceneBadges(string rowId) => Card(rowId) is { } card ? Descendants(card).OfType<Microsoft.UI.Xaml.Controls.Border>().Where(b => b.Tag as string == "scene-badge" && Visible(b)).ToArray() : [];
                string[] SceneBadgeTexts(string rowId) => SceneBadges(rowId).SelectMany(b => Descendants(b).OfType<Microsoft.UI.Xaml.Controls.TextBlock>()).Select(t => t.Text).ToArray();
                // rail-scene-badge-purple-only-in-interview
                {
                    const string check = "rail-scene-badge-purple-only-in-interview";
                    var badgeTexts = SceneBadgeTexts("slots-headline");
                    if (!badgeTexts.SequenceEqual(["Interview"])) failures.Add($"{check}: the Headline row's scene badge reads [{string.Join(", ", badgeTexts)}], expected Interview");
                    // A BRANDING row has no tile: its tie reads on Manage's Scenes button.
                    var more = Descendants(manage).OfType<Microsoft.UI.Xaml.Controls.Button>().Select(b => Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(b))
                        .FirstOrDefault(n => n.StartsWith(GraphicsOperateWords.Scenes + " Sponsor card: ", StringComparison.Ordinal)) ?? "";
                    if (!more.EndsWith(": Interview +2", StringComparison.Ordinal)) failures.Add($"{check}: the Sponsor card's Scenes column reads '{more}', expected 'Interview +2'");
                    if (SceneBadgeTexts("slots-guest").Length != 0) failures.Add($"{check}: an untied row shows a scene badge");
                    var badgeText = SceneBadges("slots-headline").SelectMany(b => Descendants(b).OfType<Microsoft.UI.Xaml.Controls.TextBlock>()).FirstOrDefault();
                    if (badgeText is null || badgeText.Foreground is not SolidColorBrush fg || Controls.StudioBrushes.SceneTie is not SolidColorBrush purple || fg.Color != purple.Color)
                        failures.Add($"{check}: the badge text is not drawn in StudioBrushes.SceneTie");
                    await ReviewImageWriter.SaveAsync(rail, Path.Combine(evidence, "rail-scene-badges-interview.png"));
                    checks.Add($"{check}: a SHOW tile tied only in Interview wears a purple (StudioBrushes.SceneTie) badge reading 'Interview', a three-scene tie reads 'Interview +2' (Manage's Scenes column for a BRANDING row), and an untied tile has none");
                }
                // rail-scene-badge-not-in-slides + scene-rename-refreshes-tie-names
                {
                    const string check = "rail-scene-badge-not-in-slides";
                    if (!studio.TryRenameScene("speaker-slides", "Slides", out var renameError)) failures.Add($"{check}: could not rename the probe scene: {renameError}");
                    await Task.Delay(300); page.UpdateLayout();
                    var badgeTexts = SceneBadgeTexts("slots-plain");
                    if (!badgeTexts.SequenceEqual(["not in Slides"])) failures.Add($"{check}: the Plain note's scene badge reads [{string.Join(", ", badgeTexts)}], expected 'not in Slides'");
                    await ReviewImageWriter.SaveAsync(rail, Path.Combine(evidence, "rail-scene-badges-not-in-slides.png"));
                    checks.Add($"{check}: a row tied 'All except' a scene wears the badge 'not in Slides' with the live scene name");
                    const string rename = "scene-rename-refreshes-tie-names";
                    var deadline = Stopwatch.StartNew();
                    while (deadline.Elapsed < TimeSpan.FromSeconds(5) && studio.GraphicsLibrary.Document.Playlist.Single(r => r.Id == "slots-plain").SceneTies?.Scenes[0].SceneName != "Slides") await Task.Delay(50);
                    var stored = studio.GraphicsLibrary.Document.Playlist.Single(r => r.Id == "slots-plain").SceneTies?.Scenes[0].SceneName;
                    if (stored != "Slides") failures.Add($"{rename}: the row's stored scene name is '{stored}' after the rename, expected 'Slides'");
                    if (studio.GraphicsLibrary.Document.Playlist.Single(r => r.Id == "slots-headline").SceneTies?.Scenes[0].SceneName != "Interview") failures.Add($"{rename}: a rename of another scene changed the Headline tie's name");
                    if (studio.ActiveSceneId != tieProgram) failures.Add($"{rename}: the rename changed Program");
                    checks.Add($"{rename}: renaming a scene rewrites its stored name on the rows tied to it (Speaker + Slides -> Slides), leaves other ties alone and does not touch Program");
                }
                // scene-builder-rename-refreshes-tie-names: the Scene Builder's Update renames through the same helper as the Scene menu.
                {
                    const string check = "scene-builder-rename-refreshes-tie-names";
                    var builderPreviewBefore = studio.PreviewSceneId;
                    studio.SelectSceneCommand.Execute("panel");
                    await Task.Delay(150);
                    studio.UpdateSceneCommand.Execute("Panel desk");
                    var wait = Stopwatch.StartNew();
                    string? Stored() => studio.GraphicsLibrary.Document.Playlist.Single(r => r.Id == "slots-sponsor").SceneTies?.Scenes.FirstOrDefault(x => x.SceneId == "panel")?.SceneName;
                    while (wait.Elapsed < TimeSpan.FromSeconds(5) && Stored() != "Panel desk") await Task.Delay(50);
                    if (Stored() != "Panel desk") failures.Add($"{check}: the row's stored name for the panel scene is '{Stored()}' after a Scene Builder rename, expected 'Panel desk'");
                    if (studio.ActiveSceneId != tieProgram) failures.Add($"{check}: the rename changed Program");
                    studio.SelectSceneCommand.Execute(builderPreviewBefore);
                    checks.Add($"{check}: renaming a scene from the Scene Builder (Update) rewrites its stored name on the rows tied to it and does not touch Program");
                }
                // rail-tie-badge-refresh-does-not-rebuild-rows
                {
                    const string check = "rail-tie-badge-refresh-does-not-rebuild-rows";
                    var builds = slotPlayout.CardBuildsForProbe; var cardBefore = Card("slots-headline"); var badgeBefore = SceneBadges("slots-headline").SingleOrDefault();
                    for (var tick = 0; tick < 10; tick++) { studio.GraphicsPlayout.Observe(Slots(41 + tick, held: false)); await Task.Delay(40); }
                    page.UpdateLayout();
                    if (slotPlayout.CardBuildsForProbe != builds) failures.Add($"{check}: ten strip ticks rebuilt {slotPlayout.CardBuildsForProbe - builds} row card(s)");
                    if (!ReferenceEquals(cardBefore, Card("slots-headline"))) failures.Add($"{check}: the row container changed identity across ten strip ticks");
                    if (badgeBefore is null || !ReferenceEquals(badgeBefore, SceneBadges("slots-headline").SingleOrDefault()) || SceneBadgeTexts("slots-headline") is not ["Interview"]) failures.Add($"{check}: the scene badge element changed or lost its text across the ticks");
                    checks.Add($"{check}: ten strip ticks keep the row container and the scene badge element (no card rebuilt) and the badge still reads 'Interview'");
                }
                // rail-preview-chip-says-with-interview, rail-held-chip-hidden-in-this-scene, rail-row-note-hidden-until-next-cut
                {
                    var headlineTie = GraphicsPlayoutService.InstanceIdFor("slots-headline", "");
                    NativeGraphicsState TieState(string tieHold, bool preview, bool sceneHeld) => new()
                    {
                        CoreEpoch = "rail-probe",
                        SceneTies = new NativeGraphicsSceneTies("panel", "interview", null, null),
                        Instances =
                        [
                            new NativeGraphicsInstance { InstanceId = headlineTie, Label = "Headline", TemplateId = "probe", Revision = 2, Scope = "scene", SceneIds = ["interview"], FollowScene = true, TiePreview = preview, TieHold = tieHold },
                            .. sceneHeld ? new[] { new NativeGraphicsInstance { InstanceId = sponsorId, Label = "Sponsor card", TemplateId = "probe", Revision = 3, ProgramRevision = 3, Visibility = "visible", SuspendedBy = ["@scene"] } } : [],
                        ],
                    };
                    studio.GraphicsPlayout.Observe(TieState("", preview: true, sceneHeld: false));
                    await Task.Delay(250); page.UpdateLayout();
                    const string chipCheck = "rail-preview-chip-says-with-interview";
                    // Round 0c: the words are on the tied row's SHOW tile (cued graphics have no ON AIR pill).
                    var chip = rail.TileForProbe("slots-headline");
                    var words = chip is null ? [] : Texts(chip, "slot-hint").Where(Visible).Select(t => t.Text).ToArray();
                    if (!words.Any(w => w.StartsWith("with Interview", StringComparison.Ordinal))) failures.Add($"{chipCheck}: the Headline tile's note reads [{string.Join(" | ", words)}], expected 'with Interview'");
                    if (chip is not null && Descendants(chip).OfType<ButtonBase>().Any(b => Visible(b) && b.Tag as string == "rail-tile-remove-cue")) failures.Add($"{chipCheck}: the tie preview tile offers Remove cue");
                    await ReviewImageWriter.SaveAsync(rail, Path.Combine(evidence, "rail-scene-ties-with-interview-chip.png"));
                    checks.Add($"{chipCheck}: a tied graphic the core marks tiePreview for Interview reads 'with Interview' on its SHOW tile with no Remove cue");

                    studio.GraphicsPlayout.Observe(TieState("hidden-until-entry", preview: false, sceneHeld: true));
                    await Task.Delay(250); page.UpdateLayout();
                    const string heldCheck = "rail-held-chip-hidden-in-this-scene";
                    var held = Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.Border>().FirstOrDefault(b => b.Tag as string == sponsorId && b.BorderThickness.Left == 1 && b.CornerRadius.TopLeft == 8 && Visible(b));
                    var heldWords = held is null ? [] : Descendants(held).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().Where(Visible).Select(t => t.Text).Concat(Pill(sponsorId).Words).ToArray();
                    if (!heldWords.Contains("hidden in this scene")) failures.Add($"{heldCheck}: the held chip reads [{string.Join(" | ", heldWords)}], expected 'hidden in this scene'");
                    checks.Add($"{heldCheck}: an instance the core holds with \"@scene\" keeps a held chip reading 'hidden in this scene'");

                    const string noteCheck = "rail-row-note-hidden-until-next-cut";
                    var notes = Card("slots-headline") is { } headlineCard ? Texts(headlineCard, "slot-hint").Where(Visible).Select(t => t.Text).ToArray() : [];
                    if (!notes.Contains("hidden until the next cut into its scenes")) failures.Add($"{noteCheck}: the Headline row's note reads [{string.Join(" | ", notes)}], expected 'hidden until the next cut into its scenes'");
                    await ReviewImageWriter.SaveAsync(rail, Path.Combine(evidence, "rail-scene-ties-row-note-and-held.png"));
                    checks.Add($"{noteCheck}: a tied row whose instance reports tieHold hidden-until-entry shows the dim note 'hidden until the next cut into its scenes' under the row");
                    studio.GraphicsPlayout.Observe(new NativeGraphicsState { CoreEpoch = "rail-probe" });
                    await Task.Delay(150); page.UpdateLayout();
                }
                // scene-menu-graphics-tied-lists-rows-and-edits-the-row: the scene button's menu lists the rows tied to its scene and edits the row.
                {
                    const string check = "scene-menu-graphics-tied-lists-rows-and-edits-the-row";
                    var withLogo = studio.GraphicsLibrary.Document.Playlist.Append(new GraphicsPlaylistRow { Id = "logo", Kind = GraphicsPlaylistRow.Title, Name = "Logo" }).ToArray();
                    if (!await studio.GraphicsLibrary.SavePlaylistAsync(withLogo)
                        || !await studio.GraphicsLibrary.SaveRowTiesAsync("logo", new GraphicsSceneTies { Mode = GraphicsSceneTies.Only, Scenes = [new("interview", "Interview")] }))
                        failures.Add($"{check}: could not seed the Logo row: {studio.GraphicsLibrary.Status}");
                    await Task.Delay(200);
                    var sceneButton = Descendants(page).OfType<Microsoft.UI.Xaml.Controls.Button>().FirstOrDefault(b => b.CommandParameter as string == "interview" && b.ContextFlyout is Microsoft.UI.Xaml.Controls.MenuFlyout);
                    if (sceneButton is null) failures.Add($"{check}: the Interview scene button has no menu");
                    else
                    {
                        var flyout = await ProbeMenus.OpenContextMenuAsync($"{check}: Interview scene menu", () => Descendants(page).OfType<Microsoft.UI.Xaml.Controls.Button>()
                            .FirstOrDefault(b => b.CommandParameter as string == "interview" && b.ContextFlyout is Microsoft.UI.Xaml.Controls.MenuFlyout),
                            f => f.Items.OfType<Microsoft.UI.Xaml.Controls.MenuFlyoutSubItem>().FirstOrDefault(i => i.Text == "Graphics tied to this scene") is { IsLoaded: true });
                        var sub = flyout.Items.OfType<Microsoft.UI.Xaml.Controls.MenuFlyoutSubItem>().FirstOrDefault(i => i.Text == "Graphics tied to this scene");
                        if (sub is null) failures.Add($"{check}: the Interview scene menu has no 'Graphics tied to this scene' submenu (items: {string.Join(" | ", flyout.Items.Select(i => (i as Microsoft.UI.Xaml.Controls.MenuFlyoutItemBase)?.GetType().Name + ":" + (i as Microsoft.UI.Xaml.Controls.MenuFlyoutItem)?.Text))})");
                        else
                        {
                            var names = sub.Items.OfType<Microsoft.UI.Xaml.Controls.MenuFlyoutItem>().Select(i => i.Text).ToArray();
                            if (!new[] { "Headline…", "Sponsor card…", "Logo…" }.All(names.Contains) || names.Length != 3)
                                failures.Add($"{check}: the submenu lists [{string.Join(" | ", names)}], expected the rows tied to Interview (Headline, Sponsor card, Logo)");
                            ((Microsoft.UI.Xaml.Automation.Provider.IExpandCollapseProvider)Microsoft.UI.Xaml.Automation.Peers.FrameworkElementAutomationPeer.CreatePeerForElement(sub).GetPattern(Microsoft.UI.Xaml.Automation.Peers.PatternInterface.ExpandCollapse)).Expand();
                            await Task.Delay(500);
                            var popupIndex = 0;
                            foreach (var popup in VisualTreeHelper.GetOpenPopupsForXamlRoot(page.XamlRoot))
                                if (popup.IsOpen && popup.Child is FrameworkElement popupContent && popupContent.ActualHeight > 0 && popupContent.ActualWidth > 0)
                                    await ReviewImageWriter.SaveAsync(popupContent, Path.Combine(evidence, $"studio-scene-menu-graphics-tied-popup{popupIndex++}.png"));
                            var logoItem = sub.Items.OfType<Microsoft.UI.Xaml.Controls.MenuFlyoutItem>().FirstOrDefault(i => i.Text == "Logo…");
                            if (logoItem is null) failures.Add($"{check}: no 'Logo…' item");
                            else
                            {
                                var tabBefore = studio.ActiveTab;
                                ((Microsoft.UI.Xaml.Automation.Provider.IInvokeProvider)new Microsoft.UI.Xaml.Automation.Peers.MenuFlyoutItemAutomationPeer(logoItem).GetPattern(Microsoft.UI.Xaml.Automation.Peers.PatternInterface.Invoke)).Invoke();
                                var edit = Stopwatch.StartNew();
                                while (edit.Elapsed < TimeSpan.FromSeconds(8) && !(studio.ActiveTab == CoreVideoPro.WinUI.Models.StudioTab.Overlays && studio.GraphicsMode == StudioViewModel.GraphicsModeManage)) await Task.Delay(50);
                                if (studio.ActiveTab != CoreVideoPro.WinUI.Models.StudioTab.Overlays || studio.GraphicsMode != StudioViewModel.GraphicsModeManage)
                                    failures.Add($"{check}: choosing 'Logo…' did not open Graphics, Manage (tab {studio.ActiveTab}, mode {studio.GraphicsMode}; was {tabBefore})");
                                if (studio.ActiveSceneId != tieProgram) failures.Add($"{check}: the Edit jump changed Program");
                                studio.EditNavigation.Back();
                                studio.ActiveTab = CoreVideoPro.WinUI.Models.StudioTab.Studio;
                                await Task.Delay(400); page.UpdateLayout();
                            }
                        }
                        if (flyout.IsOpen) flyout.Hide();
                    }
                    checks.Add($"{check}: the Interview scene button's menu has 'Graphics tied to this scene' listing the rows tied only in Interview, and choosing 'Logo…' opens that row in Graphics, Manage (edit://graphic-row/logo) without changing Program");
                }
            }
            studio.GraphicsPlayout.Observe(new NativeGraphicsState { CoreEpoch = "rail-probe" });
            await Task.Delay(150); page.UpdateLayout();
            manage.Studio = null;
            manageRoot?.Children.Remove(manageHost); manageHost.Children.Clear();
        }

        // rail-row-shows-core-thumbnail (P2 Task 10): a row's Image shows the picture the core rendered for its template and fields.
        // The fixture answers like the core (accept with a key, or refuse); everything from the request to the compiled Image is real.
        {
            const string check = "rail-row-shows-core-thumbnail";
            var fixture = new GraphicsThumbnailProbeFixture(studio);
            var thRows = new[]
            {
                new GraphicsPlaylistRow { Id = "guest", Kind = GraphicsPlaylistRow.Guest, Name = "Guest name", Hotkey = "F1", FollowSources = true, TemplateId = "compact-solid", TemplateVersion = 1 },
                new GraphicsPlaylistRow { Id = "headline", Kind = GraphicsPlaylistRow.Title, Name = "Show headline", Hotkey = "F2", TemplateId = "centered-title", TemplateVersion = 1,
                    Fields = new Dictionary<string, JsonElement>(StringComparer.Ordinal) { ["heading"] = JsonSerializer.SerializeToElement("Tonight on the show") } },
                new GraphicsPlaylistRow { Id = "overbudget", Kind = GraphicsPlaylistRow.Title, Name = "Too heavy", Hotkey = "F3", TemplateId = "centered-title", TemplateVersion = 1,
                    Fields = new Dictionary<string, JsonElement>(StringComparer.Ordinal) { ["heading"] = JsonSerializer.SerializeToElement("Over budget") } },
                new GraphicsPlaylistRow { Id = "sponsor", Kind = GraphicsPlaylistRow.Sponsor, Name = "Sponsor card", Hotkey = "F4" },
                new GraphicsPlaylistRow { Id = "web", Kind = GraphicsPlaylistRow.WebPage, Name = "Web page", Hotkey = "F5", BrowserSourceId = "browser:1" },
                new GraphicsPlaylistRow { Id = "caption", Kind = GraphicsPlaylistRow.Caption, Name = "Caption" },
            };
            NativeGraphicsState thState = new()
            {
                CoreEpoch = "rail-thumbs", SchemaVersion = 1,
                Templates = [
                    new NativeGraphicsTemplate { TemplateId = "compact-solid", TemplateVersion = 1, Name = "Compact solid", Family = "lower-third", Runtime = "compatibility", ManifestHash = "compact-solid" },
                    new NativeGraphicsTemplate { TemplateId = "centered-title", TemplateVersion = 1, Name = "Centered title", Family = "title", Runtime = "declarative", ManifestHash = "centered-title",
                        Fields = [new NativeGraphicsTemplateField { Id = "heading", Type = "string" }] }],
            };
            fixture.Pending(thState);
            if (!await studio.GraphicsLibrary.SavePlaylistAsync(thRows)) { failures.Add($"{check}: could not seed the thumbnail playlist: {studio.GraphicsLibrary.Status}"); }
            else
            {
                studio.GraphicsPlayout.Observe(thState);
                fixture.Thumbnails.Observe(thState);
                await fixture.Thumbnails.WhenIdleAsync();
                await Task.Delay(200); page.UpdateLayout();
                // W4: the SHOW rows are picture tiles (16:9 pictures at the rail's tile width); the Sponsor card is a BRANDING switch, no picture.
                Microsoft.UI.Xaml.Controls.Image? ImageOf(string rowId) => rail.TileForProbe(rowId) is { } card
                    ? Descendants(card).OfType<Microsoft.UI.Xaml.Controls.Image>().FirstOrDefault(i => i.Tag as string == "rail-tile-image") : null;
                FrameworkElement? HostOf(string rowId) => rail.TileForProbe(rowId) is { } card
                    ? Descendants(card).OfType<FrameworkElement>().FirstOrDefault(e => e.Tag as string == "rail-tile-picture") : null;
                string[] all = ["guest", "headline", "overbudget", "web", "caption"];
                var imagesBefore = all.Select(ImageOf).ToArray();
                var hostSizeBefore = all.Select(id => HostOf(id) is { } h ? (h.ActualWidth, h.ActualHeight) : (0d, 0d)).ToArray();
                var tilesBefore = all.Select(id => rail.TileForProbe(id)).ToArray();
                if (imagesBefore.Any(i => i is null)) failures.Add($"{check}: a row has no thumbnail Image (rows with an Image: {imagesBefore.Count(i => i is not null)} of {all.Length})");
                if (imagesBefore.Any(i => i?.Source is not null)) failures.Add($"{check}: a row shows a picture before the core published one");
                // The core publishes the pictures: only those rows' Images are written.
                fixture.Thumbnails.Observe(fixture.Publish(thState));
                await Task.Delay(400); page.UpdateLayout();
                var guestImage = ImageOf("guest"); var guestHost = HostOf("guest");
                if (guestImage?.Source is null) failures.Add($"{check}: the Guest row's Image.Source is null after the core published its thumbnail");
                if (ImageOf("headline")?.Source is null) failures.Add($"{check}: the Headline row (declarative template) shows no thumbnail");
                if (guestHost is null || guestHost.ActualWidth < 100 || Math.Abs(guestHost.ActualHeight - Math.Max(56, Math.Round(guestHost.ActualWidth * 9 / 16))) > 1.5) failures.Add($"{check}: the Guest picture is {guestHost?.ActualWidth:F1}x{guestHost?.ActualHeight:F1}, expected a 16:9 tile picture");
                if (guestImage is null || guestImage.ActualWidth <= 0 || guestImage.ActualHeight <= 0) failures.Add($"{check}: the Guest Image is {guestImage?.ActualWidth:F1}x{guestImage?.ActualHeight:F1}, expected a drawn picture");
                foreach (var none in new[] { "overbudget", "web", "caption" })
                    if (ImageOf(none)?.Source is not null) failures.Add($"{check}: row '{none}' shows a picture the core never rendered for it");
                for (var i = 0; i < all.Length; i++)
                {
                    var host = HostOf(all[i]);
                    if (host is null || Math.Abs(host.ActualWidth - hostSizeBefore[i].Item1) > .5 || Math.Abs(host.ActualHeight - hostSizeBefore[i].Item2) > .5) failures.Add($"{check}: row '{all[i]}' thumbnail box changed size when its picture arrived (layout jumped)");
                }
                // In place: no card rebuilt, the same Image elements, only the rows with a picture were written.
                for (var i = 0; i < all.Length; i++) if (!ReferenceEquals(tilesBefore[i], rail.TileForProbe(all[i]))) failures.Add($"{check}: publishing thumbnails replaced the '{all[i]}' tile");
                for (var i = 0; i < all.Length; i++) if (!ReferenceEquals(imagesBefore[i], ImageOf(all[i]))) failures.Add($"{check}: row '{all[i]}' got a new Image element instead of an in-place Source");
                // Kind labels on rows with no template render; no request for them.
                var glyphs = new[] { "web", "caption" }.Select(id => rail.TileForProbe(id) is { } c ? Descendants(c).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().Where(Visible).Select(t => t.Text).ToArray() : []).ToArray();
                if (!glyphs[0].Contains("WEB")) failures.Add($"{check}: the Web page row lost its WEB kind label"); if (!glyphs[1].Contains("CC")) failures.Add($"{check}: the Caption row lost its CC kind label");
                foreach (var none in new[] { "sponsor", "web", "caption" })
                    if (fixture.RequestsFor(none) != 0) failures.Add($"{check}: the shell asked the core for a '{none}' thumbnail; it has no template render");
                // The refused row asked once and is not asked in a storm.
                for (var i = 0; i < 4; i++) { fixture.Thumbnails.Request(studio.GraphicsLibrary.Document.Playlist); await fixture.Thumbnails.WhenIdleAsync(); fixture.Thumbnails.Observe(fixture.Publish(thState)); }
                if (fixture.RequestsFor("overbudget") != 1) failures.Add($"{check}: the refused row was asked {fixture.RequestsFor("overbudget")} times (expected once until its content changes)");
                if (fixture.RequestsFor("guest") != 1 || fixture.RequestsFor("headline") != 1) failures.Add($"{check}: unchanged rows were asked again (guest {fixture.RequestsFor("guest")}, headline {fixture.RequestsFor("headline")})");
                await ReviewImageWriter.SaveAsync(rail, Path.Combine(evidence, "rail-thumbnails.png"));
                await ReviewImageWriter.SaveAsync(page, Path.Combine(evidence, "studio-rail-thumbnails-1600x900.png"));
                checks.Add($"{check}: with the core's pictures published, the Guest and declarative tiles show the picture written in place (no tile or Image rebuilt, no layout jump); rows with no template render, and a refused row, keep their placeholder and are asked at most once");
            }
            studio.GraphicsPlayout.Observe(new NativeGraphicsState { CoreEpoch = "rail-probe" });
            await Task.Delay(100); page.UpdateLayout();
        }

        await CaptureRailDirectionAAsync(page, studio, rail, checks, failures, evidence);

        // Empty playlist: every section header stays; the empty state offers Add.
        if (!await studio.GraphicsLibrary.SavePlaylistAsync([], [])) failures.Add("rail: could not clear the probe playlist");
        studio.GraphicsPlayout.Observe(new NativeGraphicsState { CoreEpoch = "rail-probe" });
        await Task.Delay(150); page.UpdateLayout();
        string[] emptyHeaders = [GraphicsOperateWords.OnAirHeader, GraphicsOperateWords.ShowHeader, GraphicsOperateWords.ShotLayoutsHeader];
        if (!rail.SectionHeadersForProbe.SequenceEqual(emptyHeaders)) failures.Add($"rail: the empty rail headers are [{string.Join(", ", rail.SectionHeadersForProbe)}], expected [{string.Join(", ", emptyHeaders)}]");
        if (!Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().Where(Visible).Any(t => t.Text == "Your graphics will live here")) failures.Add("rail: the empty SHOW section does not offer the add-graphics card");
        await ReviewImageWriter.SaveAsync(rail, Path.Combine(evidence, "rail-empty.png"));
        checks.Add("rail: an empty playlist shows ON AIR, SHOW (with the add-graphics card) and SHOT LAYOUTS; empty FOR THIS SHOT, BRANDING and DATA are omitted");
    }

    /// <summary>W4 Task 4.9: the assembled Direction A rail, populated (on air, cued, an amber Update, FOR THIS SHOT with one and with three people,
    /// BRANDING, DATA) with pictures from the thumbnail fixture (the probe has no core; the fixture's mock-ups stand in for core renders), captured at
    /// 1904x1000 and 1360x768, at 380 and the 300 px minimum (a tall page so the whole rail is in the picture) and collapsed. Checks the section
    /// order, the tile columns and that every tile, its F-key tag and its edit button sit inside the rail at 300 px.</summary>
    private static async Task CaptureRailDirectionAAsync(StudioWorkspace page, StudioViewModel studio, Controls.GraphicsRailControl rail, List<string> checks, List<string> failures, string evidence)
    {
        const string check = "rail-a-populated";
        var fixture = new GraphicsThumbnailProbeFixture(studio) { RefuseWhenFieldsContain = "" };
        static Dictionary<string, JsonElement> Text(string key, string value) => new(StringComparer.Ordinal) { [key] = JsonSerializer.SerializeToElement(value) };
        var rows = new[]
        {
            new GraphicsPlaylistRow { Id = "a-headline", Kind = GraphicsPlaylistRow.Title, Name = "Headline", Hotkey = "F1", TemplateId = "probe-title", TemplateVersion = 1, Fields = Text("title", "Rail lands in Studio today") },
            new GraphicsPlaylistRow { Id = "a-guest", Kind = GraphicsPlaylistRow.Guest, Name = "Guest name", Hotkey = "F2", FollowSources = true, TemplateId = "compact-solid", TemplateVersion = 1 },
            new GraphicsPlaylistRow { Id = "a-title", Kind = GraphicsPlaylistRow.Title, Name = "Show title", Hotkey = "F5", TemplateId = "centered-title", TemplateVersion = 1, Fields = Text("heading", "The Studio Hour") },
            new GraphicsPlaylistRow { Id = "a-next", Kind = GraphicsPlaylistRow.Title, Name = "Coming up next: the panel on open-source broadcast tools", Hotkey = "F7", TemplateId = "centered-title", TemplateVersion = 1, Fields = Text("heading", "Coming up next") },
            new GraphicsPlaylistRow { Id = "a-names", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names", Hotkey = "F6" },
            new GraphicsPlaylistRow { Id = "a-logo", Kind = GraphicsPlaylistRow.Logo, Name = "Logo", Hotkey = "F3" },
            new GraphicsPlaylistRow { Id = "a-bug", Kind = GraphicsPlaylistRow.LiveBug, Name = "Live bug", Hotkey = "F4" },
            new GraphicsPlaylistRow { Id = "a-sponsor", Kind = GraphicsPlaylistRow.Sponsor, Name = "Sponsor card", Hotkey = "F8" },
            new GraphicsPlaylistRow { Id = "a-clock", Kind = GraphicsPlaylistRow.Title, Name = "Countdown", Hotkey = "F9", Clock = new NativeGraphicsClockConfiguration { Mode = "countdown", DurationSeconds = 300 } },
            new GraphicsPlaylistRow { Id = "a-qa", Kind = GraphicsPlaylistRow.Title, Name = "Q&A question", Hotkey = "F10", Feed = GraphicsPlaylistRow.QuestionFeed },
            new GraphicsPlaylistRow { Id = "a-table", Kind = GraphicsPlaylistRow.Title, Name = "League table", Hotkey = "F11", DataBinding = new GraphicsDataBinding("scores", "id", ["a"], null, 5, 1) },
        };
        string Id(string row, string source = "") => GraphicsPlayoutService.InstanceIdFor(row, source);
        NativeGraphicsInstance Plate(string person, string label, string tileState, string variant) => new()
        {
            InstanceId = Id("a-names", "zoom:" + person), Label = label, TemplateId = "probe", SourceId = "zoom:" + person, Slot = GraphicsSlots.TileNames, SlotGroup = "a-names",
            Revision = 1, ProgramRevision = 1, Visibility = "visible", Tile = new NativeGraphicsTile("probe-compact", 1, tileState, variant, tileState == "shown"),
        };
        NativeGraphicsState State(params NativeGraphicsInstance[] plates) => new()
        {
            CoreEpoch = "rail-a", SchemaVersion = 1,
            Templates = [
                new NativeGraphicsTemplate { TemplateId = "compact-solid", TemplateVersion = 1, Name = "Compact solid", Family = "lower-third", Runtime = "compatibility", ManifestHash = "compact-solid" },
                new NativeGraphicsTemplate { TemplateId = "centered-title", TemplateVersion = 1, Name = "Centered title", Family = "title", Runtime = "declarative", ManifestHash = "centered-title",
                    Fields = [new NativeGraphicsTemplateField { Id = "heading", Type = "string" }] },
                new NativeGraphicsTemplate { TemplateId = "probe-title", TemplateVersion = 1, Name = "Probe title", Family = "title", Runtime = "declarative", ManifestHash = "probe-title",
                    Fields = [new NativeGraphicsTemplateField { Id = "title", Type = "string", Default = JsonSerializer.SerializeToElement("") }] }],
            Instances =
            [
                // On air with an edit not on Program yet (amber Update), the logo on air, the show title and the sponsor cued.
                new NativeGraphicsInstance { InstanceId = Id("a-headline"), Label = "Headline", TemplateId = "probe-title", TemplateVersion = 1, ProgramTemplateVersion = 1, Revision = 3, ProgramRevision = 3, Visibility = "visible",
                    ProgramFields = new NativeGraphicsFields { Title = "Rail lands in Studio" } } is var headline ? headline with { ProgramAnimations = headline.Animations, ProgramStyle = headline.Style } : null!,
                new NativeGraphicsInstance { InstanceId = Id("a-logo"), Label = "Logo", TemplateId = "probe", Revision = 1, ProgramRevision = 1, Visibility = "visible" },
                new NativeGraphicsInstance { InstanceId = Id("a-title"), Label = "Show title", TemplateId = "centered-title", TemplateVersion = 1, Revision = 1, CueRevision = 1, Visibility = "hidden" },
                new NativeGraphicsInstance { InstanceId = Id("a-sponsor"), Label = "Sponsor card", TemplateId = "probe", Revision = 1, CueRevision = 1, Visibility = "hidden" },
                .. plates,
            ],
        };
        GraphicsTileNameCandidate[] people =
        [
            new("zoom:ada", 1, true, false, "Ada Otieno", "Head of Product", null),
            new("zoom:ben", 2, true, false, "Ben Achterberg", "Producer", null),
            new("zoom:chi", 3, true, false, "Chi Nwosu", "Engineer", null),
        ];
        NativeGraphicsInstance[] three = [Plate("ada", "Tile names · Ada Otieno", "shown", "compact"), Plate("ben", "Tile names · Ben Achterberg", "shown", "compact"), Plate("chi", "Tile names · Chi Nwosu", "too-small", "")];
        NativeGraphicsInstance[] one = [Plate("ada", "Tile names · Ada Otieno", "shown", "full")];
        var originalWidth = studio.GraphicsRailWidth;
        var fold = new List<string>();
        async Task Settle(int ms = 250) { await Task.Delay(ms); page.UpdateLayout(); }
        async Task Show(NativeGraphicsInstance[] plates, IReadOnlyList<GraphicsTileNameCandidate> who)
        {
            var state = fixture.Publish(State(plates));
            studio.GraphicsPlayout.Observe(state);
            studio.GraphicsWorkspace.Observe(state);   // production feeds both from the one snapshot (the tiles read the workspace's state)
            fixture.Thumbnails.Observe(state);
            await Settle(250);
            // After the strip tick: the view model's own roster sync has nothing to say in this probe (as in the Tile names checks).
            studio.GraphicsPlayout.ObserveTileNames(who);
            await Settle(300);
            var shot = Descendants(rail).OfType<Controls.GraphicsRailShot>().FirstOrDefault();
            if (shot is null || shot.PeopleForProbe.Count != who.Count(p => plates.Any(i => i.SourceId == p.SourceId)))
                failures.Add($"{check}: FOR THIS SHOT lists [{string.Join(", ", shot?.PeopleForProbe ?? [])}] for {who.Count} people on the Program shot");
        }
        try
        {
            fixture.Pending(State(three));
            var aLayouts = new[] { new ShotLayout { Id = "a-open", Name = "Open", RowIds = ["a-title"], Hotkey = ShotLayout.HotkeyPrefix + "1" } };
            if (!await studio.GraphicsLibrary.SavePlaylistAsync(rows, aLayouts))
            { failures.Add($"{check}: could not seed the playlist: {studio.GraphicsLibrary.Status}"); return; }
            studio.GraphicsRailWidth = 380; studio.ShowGraphicsPanel = true;
            studio.GraphicsPlayout.Observe(State(three)); fixture.Thumbnails.Observe(State(three));
            fixture.Thumbnails.Request(studio.GraphicsLibrary.Document.Playlist);
            await fixture.Thumbnails.WhenIdleAsync();
            await Show(three, people);
            await fixture.Thumbnails.WhenIdleAsync();
            await Show(three, people);

            string[] expected = [GraphicsOperateWords.OnAirHeader, GraphicsOperateWords.ForThisShotHeader, GraphicsOperateWords.ShowHeader, GraphicsOperateWords.BrandingHeader,
                GraphicsOperateWords.DataHeader, GraphicsOperateWords.ShotLayoutsHeader];
            if (!rail.SectionHeadersForProbe.SequenceEqual(expected)) failures.Add($"{check}: headers are [{string.Join(", ", rail.SectionHeadersForProbe)}], expected [{string.Join(", ", expected)}]");
            var tileIds = rail.TilesForProbe.Select(t => t.RowId).ToArray();
            if (!tileIds.SequenceEqual(["a-headline", "a-guest", "a-title", "a-next"]))
                failures.Add($"{check}: SHOW tiles are [{string.Join(", ", tileIds)}], expected Headline, Guest name, Show title, Coming up next (Tile names, branding and data rows have no tile)");
            // Round 0c: the cued Show title has no ON AIR pill; its tile is green with Remove cue, and its automation name says cued.
            var strip0 = Descendants(rail).OfType<Controls.GraphicsOnAirStripControl>().FirstOrDefault();
            if (strip0?.PillForProbe(Id("a-title")) is not null) failures.Add($"{check}: the cued Show title still has an ON AIR pill");
            if (rail.TileForProbe("a-title") is not { } cuedTile) failures.Add($"{check}: the cued Show title has no SHOW tile");
            else
            {
                if (!Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(cuedTile).Contains("cued", StringComparison.Ordinal)) failures.Add($"{check}: the cued tile's automation name '{Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(cuedTile)}' does not say cued");
                if (Descendants(cuedTile).OfType<Microsoft.UI.Xaml.Controls.Button>().FirstOrDefault(b => b.Tag as string == "rail-tile-remove-cue") is not { Visibility: Visibility.Visible } removeCue
                    || Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(removeCue) != "Remove cue: Show title") failures.Add($"{check}: the cued tile offers no 'Remove cue: Show title'");
                if (cuedTile.ToggleState != Microsoft.UI.Xaml.Automation.ToggleState.Off) failures.Add($"{check}: the cued tile reads on Program (its click is Show)");
            }
            // Fix round 1 (C1): the cued Sponsor card (BRANDING, no tile, no pill) offers its Remove cue on its switch row.
            var sponsorRow = Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.Border>().FirstOrDefault(b => Microsoft.UI.Xaml.Automation.AutomationProperties.GetAutomationId(b) == "rail-branding-a-sponsor");
            var sponsorRemove = sponsorRow is null ? null : Descendants(sponsorRow).OfType<Microsoft.UI.Xaml.Controls.Button>().FirstOrDefault(b => b.Tag as string == "rail-switch-remove-cue");
            if (sponsorRemove is not { Visibility: Visibility.Visible, IsEnabled: true } || Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(sponsorRemove) != "Remove cue: Sponsor card")
                failures.Add($"rail-cued-branding-remove-cue: the cued Sponsor card's switch row offers no enabled 'Remove cue: Sponsor card' ✕");
            else if (sponsorRow!.ContextFlyout is not Microsoft.UI.Xaml.Controls.MenuFlyout) failures.Add("rail-cued-branding-remove-cue: the Sponsor card's switch row has no row menu");
            checks.Add("rail-cued-branding-remove-cue: a cued BRANDING row (no tile, no ON AIR pill) shows 'Remove cue: Sponsor card' beside its switch and carries the row menu");
            if (rail.TileForProbe("a-headline") is { } air && (Descendants(air).OfType<Microsoft.UI.Xaml.Controls.Button>().FirstOrDefault(b => b.Tag as string == "rail-tile-update") is not { Visibility: Visibility.Visible } updateButton || !Visible(updateButton)))
                failures.Add($"{check}: the Headline tile with an edit not on Program shows no amber Update");
            await CheckRailTallyAsync(rail, checks, failures);
            await CheckRailKeyPreviewStatesAsync(studio, rail, checks, failures, async () => await Settle(250));
            await CheckRailForThisShotAsync(studio, rail, rows, r => studio.GraphicsLibrary.SavePlaylistAsync(r, aLayouts), checks, failures, async () => await Show(three, people));
            await CheckRailBrandingFollowsCoreAsync(studio, rail, fixture, () => State(three), checks, failures, async () => await Settle(600));
            await Show(three, people);

            // The whole rail (tall page), FOR THIS SHOT with three people, at the default width and at the 300 px minimum.
            var fitSummary = new List<string>();
            var contrastSummary = new List<string>();
            var truncationSummary = new List<string>();
            foreach (var (width, columns) in new[] { (300, 2), (380, 2), (560, 3) })
            {
                studio.GraphicsRailWidth = width;
                page.Width = 3840; page.Height = 2160;
                await Settle(400);
                var fitCheck = $"rail-tiles-fit-{width}";
                if (rail.TileColumnsForProbe != columns) failures.Add($"{fitCheck}: {rail.TileColumnsForProbe} tile columns at {width} px, expected {columns}");
                var scroller = Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.ScrollViewer>().FirstOrDefault(v => v.Tag as string == "rail-scroll");
                if (scroller is null) { failures.Add($"{fitCheck}: no rail scroller"); continue; }
                var inView = rail.TilesForProbe.Where(Visible).ToArray();
                if (inView.Length != 4) failures.Add($"{fitCheck}: {inView.Length} tiles are visible, expected 4");
                var distinctLeft = inView.Select(t => Math.Round(t.TransformToVisual(rail).TransformPoint(new(0, 0)).X)).Distinct().Count();
                if (distinctLeft != columns) failures.Add($"{fitCheck}: tiles stand in {distinctLeft} columns, expected {columns}");
                foreach (var tile in inView)
                {
                    // The tile itself carries the tally border. Every part is measured against the scroller's viewport (the width the operator sees,
                    // without the vertical scrollbar), and the F-key tag and edit button must also lie inside their own tile.
                    foreach (var part in Descendants(tile).OfType<FrameworkElement>().Where(e => e.Tag is "row-hotkey" or "rail-tile-edit" or "rail-tile-changed" or "rail-tile-update" or "rail-tile-time").Append(tile).Where(Visible).Where(e => e.ActualWidth > 0))
                    {
                        var at = part.TransformToVisual(scroller).TransformPoint(new(0, 0));
                        if (at.X < -1 || at.X + part.ActualWidth > scroller.ViewportWidth + 1) failures.Add($"{fitCheck}: tile '{tile.RowId}' part '{part.Tag ?? part.GetType().Name}' leaves the scroller viewport at {width} px (x {at.X:F0}..{at.X + part.ActualWidth:F0} of {scroller.ViewportWidth:F0})");
                        if (!ReferenceEquals(part, tile))
                        {
                            var inTile = part.TransformToVisual(tile).TransformPoint(new(0, 0));
                            if (inTile.X < -1 || inTile.Y < -1 || inTile.X + part.ActualWidth > tile.ActualWidth + 1 || inTile.Y + part.ActualHeight > tile.ActualHeight + 1)
                                failures.Add($"{fitCheck}: tile '{tile.RowId}' part '{part.Tag}' leaves its own tile ({inTile.X:F0},{inTile.Y:F0} {part.ActualWidth:F0}x{part.ActualHeight:F0} in {tile.ActualWidth:F0}x{tile.ActualHeight:F0})");
                        }
                    }
                }
                // The scroller never scrolls sideways, so overflow is clipped, not scrolled: compare what the content asks for with what is shown.
                if (scroller.ExtentWidth > scroller.ViewportWidth + 1) failures.Add($"{fitCheck}: the rail's content is {scroller.ExtentWidth:F0} px wide in a {scroller.ViewportWidth:F0} px viewport");
                if (scroller.Content is FrameworkElement contentPanel && contentPanel.DesiredSize.Width > scroller.ViewportWidth + 1) failures.Add($"{fitCheck}: the sections ask for {contentPanel.DesiredSize.Width:F0} px in a {scroller.ViewportWidth:F0} px viewport");
                fitSummary.Add($"{width} px: {columns} columns, {inView.Length} tiles, tile {inView.FirstOrDefault()?.ActualWidth:F0}x{inView.FirstOrDefault()?.ActualHeight:F0}");
                checks.Add($"{fitCheck}: every SHOW tile, its F-key tag, edit button and tally border sit inside the scroller's viewport at {width} px (the F-key tag and edit button inside their own tile), in {columns} columns; the content is no wider than the viewport");
                contrastSummary.Add(CheckRailContrast(page, rail, failures, width));
                truncationSummary.Add(await CheckRailTruncationAsync(page, rail, failures, width));
                await ReviewImageWriter.SaveAsync(rail, Path.Combine(evidence, $"rail-a-{width}.png"));
            }
            checks.Add($"rail-text-not-truncated: no visible text in the rail is trimmed at any width except a SHOW tile caption (a named exception, allowed only while its tooltip and automation name carry the full name; the seed's long caption must trim); at 300 px only the named exceptions in RailTruncationAllowedAt300 (none) are allowed besides ({string.Join("; ", truncationSummary)})");
            checks.Add($"rail-contrast: every visible text in the rail (tiles, F-key tags, time chips, the Changed strip, pills, section words, switches, cards) is at least 4.5:1 against its own background and disabled controls at least 3:1; text over a picture is judged against the worst case (black or white) beneath its scrim ({string.Join("; ", contrastSummary)})");
            // FOR THIS SHOT with one person (a solo shot: the full plate).
            studio.GraphicsRailWidth = 380;
            await Show(one, [people[0]]);
            await ReviewImageWriter.SaveAsync(rail, Path.Combine(evidence, "rail-a-380-one-person.png"));
            await Show(three, people);
            // rail-a-fold (fold ruling, fix round 0b): with 3 on air and 2 cued, and the rail scrolled to the top, how much of SHOW is in view.
            // 1360x768: one full tile row with 0 or 1 people on the shot; with 3 people the first row's top is inside the viewport.
            // 1904x1000: two full rows with 0 or 1 people; one full row with 3.
            var shots = new (string Label, NativeGraphicsInstance[] Plates, GraphicsTileNameCandidate[] Who)[] { ("0 people", three, []), ("1 person", one, [people[0]]), ("3 people", three, people) };
            foreach (var (w, h) in new[] { (1904, 1000), (1360, 768) })
            {
                page.Width = w; page.Height = h;
                await Settle(300);
                foreach (var (label, plates, who) in shots)
                {
                    await Show(plates, who);
                    if (Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.ScrollViewer>().FirstOrDefault(v => v.Tag as string == "rail-scroll") is not { } scroller) { failures.Add("rail-a-fold: no rail scroller"); break; }
                    scroller.ChangeView(null, 0, null, true);
                    await Settle(250);
                    double Top(FrameworkElement e) => e.TransformToVisual(scroller).TransformPoint(new(0, 0)).Y;
                    var tiles = rail.TilesForProbe.Where(Visible).ToArray();
                    var fullRows = tiles.GroupBy(t => Math.Round(Top(t))).Count(g => g.All(t => Top(t) + t.ActualHeight <= scroller.ViewportHeight + 1));
                    var firstTop = tiles.Length > 0 ? Top(tiles[0]) : double.NaN;
                    fold.Add($"{w}x{h} {label}: viewport {scroller.ViewportHeight:F0}, first row top {firstTop:F0}, tile {tiles.FirstOrDefault()?.ActualHeight:F0}, {fullRows} full row(s)");
                    // Round 0c acceptance: 1904x1000 two full rows with nobody, one with up to 3 people; 1360x768 the first row's top in view with
                    // 0 or 1 people; 1360x768 with 3 people is measured only.
                    var (ok, asks) = (w, label) switch
                    {
                        (1904, "0 people") => (fullRows >= 2, "two full rows"),
                        (1904, _) => (fullRows >= 1, "one full row"),
                        (1360, "3 people") => (true, "measured only"),
                        _ => (firstTop < scroller.ViewportHeight, "the first row's top in view"),
                    };
                    if (!ok) failures.Add($"rail-a-fold: {w}x{h} with {label} on the shot shows {fullRows} full tile row(s) (first row top {firstTop:F0} of a {scroller.ViewportHeight:F0} px viewport); the fold ruling asks {asks}");
                    if (label == "3 people") { CheckRailFits(page, rail, failures, $"rail-a {w}x{h}"); await ReviewImageWriter.SaveAsync(page, Path.Combine(evidence, $"rail-a-{w}x{h}.png")); }
                    if (label == "0 people" && w == 1360) await ReviewImageWriter.SaveAsync(page, Path.Combine(evidence, "rail-a-1360x768-no-people.png"));
                    if (label == "1 person" && w == 1904) await ReviewImageWriter.SaveAsync(page, Path.Combine(evidence, $"rail-a-{w}x{h}-one-person.png"));
                }
            }
            studio.ShowGraphicsPanel = false;
            await Settle(300);
            await ReviewImageWriter.SaveAsync(page, Path.Combine(evidence, "rail-a-collapsed.png"));
            studio.ShowGraphicsPanel = true;
            await Settle(200);
            await CheckRailNothingOnAirAsync(studio, rail, checks, failures, async () => await Settle(300));
            checks.Add($"rail-a-fold: with 3 on air and 2 cued, 1904x1000 shows two full SHOW rows with nobody on the shot and one with up to 3 people; 1360x768 shows the first row's top with 0 or 1 people (3 people measured only) (measured: {string.Join("; ", fold)})");
            checks.Add($"{check}: a populated Direction A rail reads ON AIR, FOR THIS SHOT, SHOW, BRANDING, DATA, SHOT LAYOUTS; SHOW holds the four SHOW rows as tiles with every tile, F-key tag and edit button inside the rail (the fit checks rail-tiles-fit-300/380/560 carry the columns); the on-air tile with an edit not on Program offers the amber Update; captures rail-a-300/380/560, one person, 1904x1000, 1360x768, collapsed");
        }
        finally
        {
            studio.GraphicsRailWidth = originalWidth;
            page.Width = 1600; page.Height = 900;
            studio.GraphicsPlayout.ObserveTileNames([]);
            studio.GraphicsPlayout.Observe(new NativeGraphicsState { CoreEpoch = "rail-probe" });
            studio.GraphicsWorkspace.Observe(new NativeGraphicsState { CoreEpoch = "rail-probe" });
            await Settle(150);
        }
    }

    // ---- W4 Task 4.10: the picture rail's colour, state-word, switch and contrast checks -----------------------------

    private static bool SameColor(Brush? brush, byte r, byte g, byte b) => brush is SolidColorBrush { Color: var c } && c.A == 255 && c.R == r && c.G == g && c.B == b;
    private static string Hex(Brush? brush) => brush is SolidColorBrush { Color: var c } ? $"#{c.R:X2}{c.G:X2}{c.B:X2}{(c.A == 255 ? "" : $"/{c.A}")}" : brush?.GetType().Name ?? "none";

    /// <summary>rail-tile-tally: the tile's border is red #E5433F on air, green #22C86E cued, and neither of those (the hairline) for a row that is neither; the
    /// amber #E8A41F of "changed" is the UPDATE button's fill on the on-air tile whose edit is not on Program (its border stays red: changed never recolours it).</summary>
    private static Task CheckRailTallyAsync(Controls.GraphicsRailControl rail, List<string> checks, List<string> failures)
    {
        const string check = "rail-tile-tally";
        var onAir = rail.TileForProbe("a-headline"); var cued = rail.TileForProbe("a-title"); var none = rail.TileForProbe("a-guest");
        if (onAir is null || cued is null || none is null) { failures.Add($"{check}: the Headline, Show title or Guest tile is missing"); return Task.CompletedTask; }
        if (!SameColor(onAir.TallyBrushForProbe, 0xE5, 0x43, 0x3F)) failures.Add($"{check}: the on-air tile's border is {Hex(onAir.TallyBrushForProbe)}, expected #E5433F");
        if (!SameColor(cued.TallyBrushForProbe, 0x22, 0xC8, 0x6E)) failures.Add($"{check}: the cued tile's border is {Hex(cued.TallyBrushForProbe)}, expected #22C86E");
        if (SameColor(none.TallyBrushForProbe, 0xE5, 0x43, 0x3F) || SameColor(none.TallyBrushForProbe, 0x22, 0xC8, 0x6E) || SameColor(none.TallyBrushForProbe, 0xE8, 0xA4, 0x1F))
            failures.Add($"{check}: a tile that is neither on air nor cued wears a tally colour ({Hex(none.TallyBrushForProbe)})");
        var update = Descendants(onAir).OfType<Microsoft.UI.Xaml.Controls.Button>().FirstOrDefault(b => b.Tag as string == "rail-tile-update");
        if (update is not { Visibility: Visibility.Visible } || !Visible(update) || !SameColor(update.Background, 0xE8, 0xA4, 0x1F)) failures.Add($"{check}: the changed tile's Update is {(update is null ? "missing" : Hex(update.Background))}, expected an amber #E8A41F fill");
        checks.Add($"{check}: on-air border {Hex(onAir.TallyBrushForProbe)}, cued {Hex(cued.TallyBrushForProbe)}, an idle tile the hairline {Hex(none.TallyBrushForProbe)}, changed (Update) {Hex(update?.Background)}");
        return Task.CompletedTask;
    }

    /// <summary>rail-key-preview-states: the key preview says why it has no picture, in words, for the three cases the core and the strip can know.</summary>
    private static async Task CheckRailKeyPreviewStatesAsync(StudioViewModel studio, Controls.GraphicsRailControl rail, List<string> checks, List<string> failures, Func<Task> settle)
    {
        const string check = "rail-key-preview-states";
        try
        {
            studio.ApplyGraphicsKeyPreviewStateForProbe("unsupported"); await settle();
            if (rail.KeyPreviewWordsForProbe != "Live key preview is not available on this computer.") failures.Add($"{check}: unsupported reads '{rail.KeyPreviewWordsForProbe}'");
            studio.ApplyGraphicsKeyPreviewStateForProbe(""); await settle();   // the core sends off / starting / live / unsupported; the rail words "starting" for anything but unsupported while no picture has arrived
            if (rail.KeyPreviewWordsForProbe != "Starting the key preview…") failures.Add($"{check}: graphics on air and no picture yet reads '{rail.KeyPreviewWordsForProbe}'");
        }
        finally { studio.ApplyGraphicsKeyPreviewStateForProbe(""); await settle(); }
        checks.Add($"{check}: unsupported reads 'Live key preview is not available on this computer.', graphics on air with no picture yet reads 'Starting the key preview…' (the probe has no texture, so the picture-present case is not covered here; the nothing-on-air word is checked once Program is empty)");
    }

    private static async Task CheckRailNothingOnAirAsync(StudioViewModel studio, Controls.GraphicsRailControl rail, List<string> checks, List<string> failures, Func<Task> settle)
    {
        const string check = "rail-key-preview-states";
        var empty = new NativeGraphicsState { CoreEpoch = "rail-a" };
        try
        {
            studio.GraphicsPlayout.Observe(empty); studio.GraphicsWorkspace.Observe(empty); await settle();
            if (rail.KeyPreviewWordsForProbe != "Nothing on air") failures.Add($"{check}: an empty Program reads '{rail.KeyPreviewWordsForProbe}', expected 'Nothing on air'");
            studio.ApplyGraphicsKeyPreviewStateForProbe("unsupported"); await settle();
            if (rail.KeyPreviewWordsForProbe != "Live key preview is not available on this computer.") failures.Add($"{check}: unsupported with nothing on air reads '{rail.KeyPreviewWordsForProbe}' (unsupported wins)");
        }
        finally { studio.ApplyGraphicsKeyPreviewStateForProbe(""); await settle(); }
        checks.Add($"{check}: with nothing on Program the preview reads 'Nothing on air', and unsupported still wins over it");
    }

    /// <summary>rail-for-this-shot: reads what the operator gets: the visible switch-row label ("Participant names"), the switch row's tooltip and its automation help text.
    /// Each state asserts the exact sentence: untied (off), a Tile names tie following the scene (on, "N named on screen."), and no Program scene (the
    /// switch is disabled and says why).</summary>
    private static async Task CheckRailForThisShotAsync(StudioViewModel studio, Controls.GraphicsRailControl rail, GraphicsPlaylistRow[] rows, Func<GraphicsPlaylistRow[], Task<bool>> save,
        List<string> checks, List<string> failures, Func<Task> settle)
    {
        const string check = "rail-for-this-shot";
        var scene = studio.ActiveSceneId ?? "";
        var shot = Descendants(rail).OfType<Controls.GraphicsRailShot>().FirstOrDefault();
        Microsoft.UI.Xaml.Controls.ToggleSwitch? Switch() => shot is null ? null : Descendants(shot).OfType<Microsoft.UI.Xaml.Controls.ToggleSwitch>().FirstOrDefault(t => Microsoft.UI.Xaml.Automation.AutomationProperties.GetAutomationId(t) == Controls.GraphicsRailShot.SwitchAutomationId);
        if (shot?.SwitchBoxForProbe is not { } box || Switch() is not { } toggle) { failures.Add($"{check}: FOR THIS SHOT or its names switch is missing"); return; }
        string Tip() => Microsoft.UI.Xaml.Controls.ToolTipService.GetToolTip(box) as string ?? "";
        string Help() => Microsoft.UI.Xaml.Automation.AutomationProperties.GetHelpText(box);
        void Expect(string state, string words, bool on, bool enabled)
        {
            var sw = Switch();
            if (!Visible(shot.SwitchLabelForProbe) || shot.SwitchLabelForProbe.Text != "Participant names") failures.Add($"{check}: {state}: the visible switch label reads '{shot.SwitchLabelForProbe.Text}', expected 'Participant names'");
            if (Tip() != words) failures.Add($"{check}: {state}: the switch row's tooltip reads '{Tip()}', expected '{words}'");
            if (Help() != words) failures.Add($"{check}: {state}: the switch row's help text reads '{Help()}', expected '{words}'");
            if (sw is null || sw.IsOn != on) failures.Add($"{check}: {state}: the names switch is {(sw?.IsOn == true ? "on" : "off")}, expected {(on ? "on" : "off")}");
            if (sw is null || sw.IsEnabled != enabled) failures.Add($"{check}: {state}: the names switch is {(sw?.IsEnabled == true ? "enabled" : "disabled")}, expected {(enabled ? "enabled" : "disabled")}");
        }
        if (scene.Length == 0) { failures.Add($"{check}: the probe has no Program scene (precondition)"); return; }
        // This fixture has a manually aired row. Its actual tile sizes stay on Program across tie edits.
        const string onAirFit = "2 named on screen. 1 tile too small for names. Enlarge the tiles to show their names.";
        Expect("untied", onAirFit, on: false, enabled: true);
        var followed = rows.Select(r => r.Kind == GraphicsPlaylistRow.TileNames ? r with { SceneTies = new GraphicsSceneTies { Mode = GraphicsSceneTies.Except, Scenes = [] } } : r).ToArray();
        try
        {
            if (!await save(followed)) { failures.Add($"{check}: could not save the following Tile names row: {studio.GraphicsLibrary.Status}"); return; }
            await settle();
            Expect("following the scene", onAirFit, on: true, enabled: true);
        }
        finally
        {
            if (!await save(rows)) failures.Add($"{check}: could not restore the seeded rows");
            await settle();
        }
        Expect("untied again", onAirFit, on: false, enabled: true);
        // No Program scene: nothing to name; the switch is disabled and its row says why.
        try
        {
            shot.SceneIdForProbe = ""; shot.Refresh(); await settle();
            Expect("no Program scene", Controls.GraphicsRailShot.NoSceneWords, on: false, enabled: false);
            if (Microsoft.UI.Xaml.Controls.ToolTipService.GetToolTip(Switch()!) is not string switchTip || !switchTip.Contains("No scene is on Program", StringComparison.Ordinal)) failures.Add($"{check}: no Program scene: the disabled switch's own tooltip does not say why");
        }
        finally { shot.SceneIdForProbe = null; shot.Refresh(); await settle(); }
        Expect("Program scene back", onAirFit, on: false, enabled: true);
        checks.Add($"{check}: the visible label reads 'Participant names'; the switch tracks the scene tie, its tooltip and help text report the aired row's named and too-small tiles, and with no Program scene the switch is disabled and says why");
    }

    /// <summary>rail-branding-switch-follows-core: a BRANDING switch shows the core's state (on air = on, cued or idle = off), changes only when the core's state
    /// changes, and snaps back when its own click does not change the core.</summary>
    private static async Task CheckRailBrandingFollowsCoreAsync(StudioViewModel studio, Controls.GraphicsRailControl rail, GraphicsThumbnailProbeFixture fixture, Func<NativeGraphicsState> state,
        List<string> checks, List<string> failures, Func<Task> settle)
    {
        const string check = "rail-branding-switch-follows-core";
        Microsoft.UI.Xaml.Controls.ToggleSwitch? Switch(string row) =>
            Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.Border>().FirstOrDefault(b => Microsoft.UI.Xaml.Automation.AutomationProperties.GetAutomationId(b) == "rail-branding-" + row) is { } frame
                ? Descendants(frame).OfType<Microsoft.UI.Xaml.Controls.ToggleSwitch>().FirstOrDefault() : null;
        var logo = Switch("a-logo"); var sponsor = Switch("a-sponsor");
        if (logo is null || sponsor is null) { failures.Add($"{check}: the Logo or Sponsor card switch is missing"); return; }
        if (!logo.IsOn) failures.Add($"{check}: the on-air Logo's switch is off");
        if (sponsor.IsOn) failures.Add($"{check}: the cued Sponsor card's switch is on (cued is not on air)");
        // The core takes the Logo off Program: the switch follows.
        var current = state();
        var without = current with { Instances = [.. current.Instances.Where(i => i.Label != "Logo")] };
        var published = fixture.Publish(without);
        studio.GraphicsPlayout.Observe(published); studio.GraphicsWorkspace.Observe(published);
        await settle();
        logo = Switch("a-logo")!;
        if (logo.IsOn) failures.Add($"{check}: the Logo's switch stayed on after the core took it off Program");
        // The operator flips it: the core does not change, so the switch must snap back to what the core says.
        logo.IsOn = true;
        await settle();
        if (Switch("a-logo") is { IsOn: true }) failures.Add($"{check}: the Logo's switch stayed on after a click the core did not act on (it must show the core's state)");
        var back = fixture.Publish(state());
        studio.GraphicsPlayout.Observe(back); studio.GraphicsWorkspace.Observe(back);
        await settle();
        if (Switch("a-logo") is { IsOn: false }) failures.Add($"{check}: the Logo's switch stayed off after the core put it back on Program");
        checks.Add($"{check}: on air reads on and cued reads off; the switch follows the core off and on, and a click the core does not act on snaps back to the core's state");
    }

    /// <summary>rail-contrast: every visible, enabled text in the rail against its own background. The background is the nearest opaque fill behind the text
    /// (translucent scrims are composited down to it). Text that sits on a picture (an Image earlier in the same panel) is judged over both black and white
    /// beneath its scrim, whichever is worse. Returns a one-line summary (lowest ratio and the text).</summary>
    private static string CheckRailContrast(FrameworkElement page, Controls.GraphicsRailControl rail, List<string> failures, int width)
    {
        var worst = (Ratio: double.MaxValue, Text: "");
        var worstDisabled = (Ratio: double.MaxValue, Text: "", Fore: "", Back: "");
        var count = 0; var disabled = 0; var skipped = 0;
        foreach (var text in Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().Where(t => t.Text.Length > 0 && Visible(t) && t.ActualWidth > 0 && t.ActualHeight > 0))
        {
            if (RailTextExempt(text)) continue;
            if (text.Foreground is not SolidColorBrush) { skipped++; failures.Add($"rail-contrast: at {width} px '{text.Text}' has a {text.Foreground?.GetType().Name ?? "no"} foreground the check cannot measure"); continue; }
            // A disabled control still has to be readable: 3:1 (the non-text and disabled minimum); everything else 4.5:1.
            var isDisabled = RailTextDisabled(text);
            var need = isDisabled ? 3.0 : 4.5;
            var (ratio, foreHex, backHex) = RailTextContrast(text);
            count++; if (isDisabled) { disabled++; if (ratio < worstDisabled.Ratio) worstDisabled = (ratio, text.Text, foreHex, backHex); }
            if (ratio < worst.Ratio) worst = (ratio, text.Text);
            if (ratio < need) failures.Add($"rail-contrast: at {width} px '{text.Text}' ({Hex(text.Foreground)}, tag '{text.Tag}', {(isDisabled ? "disabled" : "enabled")}) is {ratio:F2}:1 on its background, below {need:F1}:1");
        }
        // The disabled read, with the colours it used: the foreground must be the disabled grey, not the button's normal bright text.
        if (disabled > 0 && worstDisabled.Fore.StartsWith("#E9EDEF", StringComparison.Ordinal)) failures.Add($"rail-contrast: at {width} px disabled text '{worstDisabled.Text}' reads the normal bright foreground {worstDisabled.Fore}, not a disabled one, so the 3:1 judgement means nothing");
        var disabledRead = disabled == 0 ? "no disabled text" : $"lowest disabled {worstDisabled.Ratio:F1}:1 '{worstDisabled.Text}' fore {worstDisabled.Fore} on {worstDisabled.Back}";
        return $"{width} px: {count} texts ({disabled} disabled at 3:1: {disabledRead}; {skipped} unmeasurable), lowest {worst.Ratio:F1}:1 '{(worst.Text.Length > 24 ? worst.Text[..24] + "…" : worst.Text)}'";
    }

    private static bool RailTextExempt(FrameworkElement text)
    {
        for (DependencyObject? p = text; p is not null; p = VisualTreeHelper.GetParent(p))
            if (p is UIElement { Opacity: 0 }) return true;   // a transparent layer is not read
        return false;
    }

    private static bool RailTextDisabled(FrameworkElement text)
    {
        for (DependencyObject? p = text; p is not null; p = VisualTreeHelper.GetParent(p))
            if (p is Microsoft.UI.Xaml.Controls.Control { IsEnabled: false }) return true;
        return false;
    }

    /// <summary>rail-text-not-truncated: no visible TextBlock in the rail is trimmed (IsTextTrimmed, or a no-wrap line wider than its box). At 380 and 560
    /// there are no exceptions; at 300 only the entries in <see cref="RailTruncationAllowedAt300"/> may be. Returns a one-line summary.</summary>
    private static async Task<string> CheckRailTruncationAsync(FrameworkElement page, Controls.GraphicsRailControl rail, List<string> failures, int width)
    {
        var trimmed = new List<string>(); var count = 0; var captions = 0;
        foreach (var text in Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().Where(t => t.Text.Length > 0 && Visible(t) && t.ActualWidth > 0 && t.ActualHeight > 0))
        {
            count++;
            var clipped = text.IsTextTrimmed;
            if (!clipped && text.TextWrapping == TextWrapping.NoWrap)
            {
                var (w, h) = (text.ActualWidth, text.ActualHeight);
                text.Measure(new Windows.Foundation.Size(double.PositiveInfinity, double.PositiveInfinity));
                clipped = text.DesiredSize.Width > w + 1;
                text.InvalidateMeasure();
            }
            if (!clipped) continue;
            // Named exception at every width: a SHOW tile caption (a long row name ends in an ellipsis by design) is allowed to trim only while its
            // tooltip and the tile's automation name carry the full name.
            if (text.Tag as string == "rail-tile-name")
            {
                captions++;
                var tile = AncestorsOf(text).OfType<Controls.GraphicsRailTile>().FirstOrDefault();
                if (Microsoft.UI.Xaml.Controls.ToolTipService.GetToolTip(text) as string != text.Text) failures.Add($"rail-text-not-truncated: at {width} px the trimmed tile caption '{text.Text}' has tooltip '{Microsoft.UI.Xaml.Controls.ToolTipService.GetToolTip(text)}', not the full name");
                if (tile is null || !Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(tile).Contains(text.Text, StringComparison.Ordinal)) failures.Add($"rail-text-not-truncated: at {width} px the trimmed tile caption '{text.Text}' is not in its tile's automation name");
                continue;
            }
            trimmed.Add(text.Text);
            var allowed = width == 300 && RailTruncationAllowedAt300.Contains(text.Text);
            if (!allowed) failures.Add($"rail-text-not-truncated: at {width} px '{text.Text}' (tag '{text.Tag}') is trimmed");
        }
        page.UpdateLayout(); await Task.Yield();
        if (captions == 0) failures.Add($"rail-text-not-truncated: at {width} px no tile caption was trimmed, so the long-name path (ellipsis, tooltip, automation name) was not exercised");
        return $"{width} px: {count} texts, {captions} tile caption(s) trimmed with the full name in tooltip and automation name (named exception), {trimmed.Count} other trimmed" + (trimmed.Count > 0 ? $" ({string.Join(", ", trimmed.Select(t => "'" + t + "'"))})" : "");
    }

    /// <summary>The only texts allowed to be trimmed at the 300 px minimum, each with its reason (none today; add a name here only with its reason).</summary>
    private static readonly HashSet<string> RailTruncationAllowedAt300 = new(StringComparer.Ordinal);

    private static double RailLuminance(double r, double g, double b)
    {
        static double F(double v) { var x = v / 255.0; return x <= 0.03928 ? x / 12.92 : Math.Pow((x + 0.055) / 1.055, 2.4); }
        return 0.2126 * F(r) + 0.7152 * F(g) + 0.0722 * F(b);
    }

    private static (double Ratio, string Fore, string Back) RailTextContrast(Microsoft.UI.Xaml.Controls.TextBlock text)
    {
        var fore = (SolidColorBrush)text.Foreground;
        var foreAlpha = fore.Color.A / 255.0 * fore.Opacity;
        // Layers behind the text, nearest first, until an opaque one or a picture.
        var layers = new List<(Windows.UI.Color Color, double Alpha)>();
        var overPicture = false;
        DependencyObject? child = text;
        for (var parent = VisualTreeHelper.GetParent(text); parent is not null; child = parent, parent = VisualTreeHelper.GetParent(parent))
        {
            if (parent is Microsoft.UI.Xaml.Controls.Panel panel)
            {
                var index = panel.Children.IndexOf(child as UIElement);
                if (index > 0 && panel.Children.Take(index).Any(c => c is Microsoft.UI.Xaml.Controls.Image)) { overPicture = true; break; }
            }
            Brush? back = parent switch
            {
                Microsoft.UI.Xaml.Controls.Border b => b.Background,
                Microsoft.UI.Xaml.Controls.Panel p => p.Background,
                Microsoft.UI.Xaml.Controls.Control c => c.Background,
                _ => null,
            };
            if (back is SolidColorBrush solid && solid.Color.A > 0)
            {
                var alpha = solid.Color.A / 255.0 * solid.Opacity * ((UIElement)parent).Opacity;
                layers.Add((solid.Color, alpha));
                if (alpha >= 0.999) break;
            }
        }
        double Ratio(double baseR, double baseG, double baseB)
        {
            double r = baseR, g = baseG, b = baseB;
            for (var i = layers.Count - 1; i >= 0; i--) { var (c, a) = layers[i]; r = c.R * a + r * (1 - a); g = c.G * a + g * (1 - a); b = c.B * a + b * (1 - a); }
            var fr = fore.Color.R * foreAlpha + r * (1 - foreAlpha); var fg = fore.Color.G * foreAlpha + g * (1 - foreAlpha); var fb = fore.Color.B * foreAlpha + b * (1 - foreAlpha);
            var (hi, lo) = (RailLuminance(fr, fg, fb), RailLuminance(r, g, b));
            if (hi < lo) (hi, lo) = (lo, hi);
            return (hi + 0.05) / (lo + 0.05);
        }
        var opaque = layers.Count > 0 && layers[^1].Alpha >= 0.999 && !overPicture;
        // Unknown base (a picture, or nothing opaque found): the worse of black and white. A known opaque base: that one.
        string BackHex()
        {
            double r = 0, g = 0, b = 0;
            for (var i = layers.Count - 1; i >= 0; i--) { var (c, a) = layers[i]; r = c.R * a + r * (1 - a); g = c.G * a + g * (1 - a); b = c.B * a + b * (1 - a); }
            return opaque ? $"#{(int)Math.Round(r):X2}{(int)Math.Round(g):X2}{(int)Math.Round(b):X2}" : "a picture (worst of black and white)";
        }
        return (opaque ? Ratio(0, 0, 0) : Math.Min(Ratio(0, 0, 0), Ratio(255, 255, 255)), Hex(fore), BackHex());
    }

    /// <summary>P6 Back: the nav bar with the Back button visible (longest label) keeps its height, contains the button,
    /// leaves the Studio button visible, does not overlap its neighbours and adds no horizontal scroll.</summary>
    /// <summary>Final review row 26 (W7): the Studio FTB error bar is the only surface for a refused Fade to black. The layout probe has no
    /// core, so a real press through the button's own path (<see cref="StudioViewModel.SetProgramBlackoutAsync"/>) is refused "media core is
    /// offline": the bar must open with that text inside Studio, be captured, and close when the operator closes it.</summary>
    private static async Task CheckProgramBlackoutRefusalBarAsync(StudioWorkspace page, StudioViewModel studio, List<string> failures, List<string> checks, string directory)
    {
        var bar = (Microsoft.UI.Xaml.Controls.InfoBar)page.FindName("ProgramBlackoutRefusalBar");
        var refused = await studio.SetProgramBlackoutAsync(true);
        await Task.Delay(60); page.UpdateLayout();
        if (refused.Ok) failures.Add("ftb-refusal-bar: a Fade to black press with no core was not refused");
        if (!bar.IsOpen) failures.Add("ftb-refusal-bar: the refusal bar did not open after a refused press");
        if (bar.Message != studio.ProgramBlackoutRefusal || !bar.Message.Contains("media core is offline", StringComparison.Ordinal))
            failures.Add($"ftb-refusal-bar: the bar says '{bar.Message}', not the refusal '{studio.ProgramBlackoutRefusal}'");
        var at = bar.TransformToVisual(page).TransformPoint(new(0, 0));
        if (bar.ActualWidth <= 0 || bar.ActualHeight <= 0 || at.X < -1 || at.Y < -1 || at.X + bar.ActualWidth > page.ActualWidth + 1 || at.Y + bar.ActualHeight > page.ActualHeight + 1)
            failures.Add($"ftb-refusal-bar: the bar is not inside Studio ({at.X:F0},{at.Y:F0},{bar.ActualWidth:F0}x{bar.ActualHeight:F0} in {page.ActualWidth:F0}x{page.ActualHeight:F0})");
        var shown = $"{bar.ActualWidth:F0}x{bar.ActualHeight:F0} at {at.X:F0},{at.Y:F0}";
        await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, "studio-ftb-refused.png"));
        studio.HasProgramBlackoutRefusal = false;
        await Task.Delay(30); page.UpdateLayout();
        if (bar.IsOpen || studio.HasProgramBlackoutRefusal) failures.Add("ftb-refusal-bar: closing the bar did not dismiss the refusal");
        checks.Add($"ftb-refusal-bar: a refused Fade to black press opens the Studio error bar with the refusal ('{refused.Error}') inside Studio ({shown}), captured as studio-ftb-refused.png, and closing it dismisses the refusal");
    }

    /// <summary>A scripted licence for the Task 11 bars: a fixed snapshot the probe replaces, nothing else.</summary>
    private sealed class BarsProbeLicence(CoreVideoPro.Licensing.LicenceSnapshot current) : IAccountLicence
    {
        public CoreVideoPro.Licensing.LicenceSnapshot Current { get; private set; } = current;
        public bool HoldsAccountLock => true;
        public event Action<CoreVideoPro.Licensing.LicenceSnapshot>? Changed;
        public void Raise(CoreVideoPro.Licensing.LicenceSnapshot s) { Current = s; Changed?.Invoke(s); }
        public Task<CoreVideoPro.Licensing.RenewalOutcome> RenewNowAsync(CancellationToken ct) => new TaskCompletionSource<CoreVideoPro.Licensing.RenewalOutcome>().Task;
        public Task<DeviceSignInSession> BeginDeviceSignInAsync(CancellationToken ct) => throw new NotSupportedException("the bars probe never signs in");
        public Task<CoreVideoPro.Licensing.SignOutResult> SignOutAsync(bool force, CancellationToken ct) => throw new NotSupportedException("the bars probe never signs out");
    }

    /// <summary>
    /// Task 11: the real compiled Studio's trial bar and licence warning bar over a scripted running licence (the core's fact handed in as
    /// a snapshot would). Not enforced shows neither; Trial shows the trial bar with its exact copy and <c>Add a seat</c>; a licensed run
    /// whose lease turned into a trial shows only the warning; a trial signed out while running shows both. Each bar is inside Studio,
    /// named for UI Automation, and captured. The Studio's own account view model is restored afterwards.
    /// </summary>
    private static async Task CheckLicenceBarsAsync(StudioWorkspace page, StudioViewModel studio, List<string> failures, List<string> checks, string directory)
    {
        var original = studio.Account;
        var trialBar = (Microsoft.UI.Xaml.Controls.InfoBar)page.FindName("TrialWatermarkBar");
        var warningBar = (Microsoft.UI.Xaml.Controls.InfoBar)page.FindName("LicenceWarningBar");
        page.Width = 1424; page.Height = 860;
        await Task.Delay(60); page.UpdateLayout();
        if (trialBar.IsOpen || warningBar.IsOpen) failures.Add("licence-bars: a Studio that is not enforced shows a licence bar");

        var org = new CoreVideoPro.Licensing.OrgRef("o_AAAAAAAAAAAAAAAA", "Northside Studios");
        CoreVideoPro.Licensing.LicenceSnapshot Lease(CoreVideoPro.Licensing.LicenceTier tier, string? trialReason) => new(true, org, null, "venue", tier,
            DateTimeOffset.UtcNow.AddDays(30), DateTimeOffset.UtcNow.AddDays(1), null, null, trialReason, false);
        var signedOut = new CoreVideoPro.Licensing.LicenceSnapshot(false, null, null, null, CoreVideoPro.Licensing.LicenceTier.None, null, null, null, "org-suspended", null, false);

        var states = new (string File, CoreVideoPro.Licensing.LaunchTier Tier, CoreVideoPro.Licensing.LicenceSnapshot Start, CoreVideoPro.Licensing.LicenceSnapshot? Then, bool Trial, string? Warning)[]
        {
            ("task-11-trial-bar.png", CoreVideoPro.Licensing.LaunchTier.Trial, Lease(CoreVideoPro.Licensing.LicenceTier.Trial, "no-free-seats"), null, true, null),
            ("task-11-licence-warning-bar.png", CoreVideoPro.Licensing.LaunchTier.Licensed, Lease(CoreVideoPro.Licensing.LicenceTier.Licensed, null),
                Lease(CoreVideoPro.Licensing.LicenceTier.Trial, "seats-over-limit"), false,
                "Sign in again before your next launch. Your organisation has more machines than seats. This PC will start as a trial next time."),
            ("task-11-both-bars.png", CoreVideoPro.Licensing.LaunchTier.Trial, Lease(CoreVideoPro.Licensing.LicenceTier.Trial, "no-free-seats"), signedOut, true,
                "Sign in again before your next launch. Your organisation is suspended."),
        };
        try
        {
            foreach (var (file, tier, start, then, trial, warning) in states)
            {
                var licence = new BarsProbeLicence(start);
                using var running = new RunningLicence(new CoreVideoPro.Licensing.LaunchLicence(tier, null), licence, _ => Task.CompletedTask,
                    schedule: action => action(), enforcement: "enforced");
                running.ObserveOutputWatermark(tier == CoreVideoPro.Licensing.LaunchTier.Trial ? "on" : "off");
                var opened = new List<string>();
                studio.Account = new AccountViewModel(licence, new Uri(CoreVideoPro.Licensing.LicenceService.ProductionOrigin), action => action(),
                    open: uri => { opened.Add(uri); return Task.CompletedTask; }, running: running);
                if (then is not null) licence.Raise(then);
                await Task.Delay(60); page.UpdateLayout();

                if (trialBar.IsOpen != trial) failures.Add($"{file}: the trial bar is {(trialBar.IsOpen ? "open" : "closed")}");
                if (warningBar.IsOpen != (warning is not null)) failures.Add($"{file}: the licence warning bar is {(warningBar.IsOpen ? "open" : "closed")}");
                if (trialBar.Message != AccountText.TrialBarMessage || !string.IsNullOrEmpty(trialBar.Title) || trialBar.IsClosable ||
                    trialBar.Severity != Microsoft.UI.Xaml.Controls.InfoBarSeverity.Informational)
                    failures.Add($"{file}: the trial bar is '{trialBar.Title}' / '{trialBar.Message}', closable={trialBar.IsClosable}, {trialBar.Severity}");
                if (trialBar.ActionButton is not Microsoft.UI.Xaml.Controls.HyperlinkButton { Content: string link } || link != AccountText.AddSeatLabel)
                    failures.Add($"{file}: the trial bar's link is not '{AccountText.AddSeatLabel}'");
                if (warning is not null && (warningBar.Title != AccountText.LicenceWarningTitle || warningBar.Message != warning || warningBar.IsClosable ||
                    warningBar.Severity != Microsoft.UI.Xaml.Controls.InfoBarSeverity.Warning))
                    failures.Add($"{file}: the warning bar is '{warningBar.Title}' / '{warningBar.Message}', closable={warningBar.IsClosable}, {warningBar.Severity}");
                var shown = new List<string>();
                foreach (var bar in new[] { trialBar, warningBar }.Where(b => b.IsOpen))
                {
                    var at = bar.TransformToVisual(page).TransformPoint(new(0, 0));
                    if (bar.ActualWidth <= 0 || bar.ActualHeight <= 0 || at.X < -1 || at.Y < -1 || at.X + bar.ActualWidth > page.ActualWidth + 1 || at.Y + bar.ActualHeight > page.ActualHeight + 1)
                        failures.Add($"{file}: {bar.Name} is not inside Studio ({at.X:F0},{at.Y:F0},{bar.ActualWidth:F0}x{bar.ActualHeight:F0})");
                    var name = Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(bar);
                    if (string.IsNullOrWhiteSpace(name)) failures.Add($"{file}: {bar.Name} has no UI Automation name");
                    shown.Add($"{bar.Name} '{name}' {bar.ActualWidth:F0}x{bar.ActualHeight:F0} at {at.X:F0},{at.Y:F0}");
                }
                // Landing L3 design review Nice 11: with both open, the Licence warning bar sits above the trial bar.
                if (trialBar.IsOpen && warningBar.IsOpen)
                {
                    var warningTop = warningBar.TransformToVisual(page).TransformPoint(new(0, 0)).Y;
                    var trialTop = trialBar.TransformToVisual(page).TransformPoint(new(0, 0)).Y;
                    if (warningTop + warningBar.ActualHeight > trialTop + 0.5)
                        failures.Add($"{file}: the Licence warning bar ({warningTop:F0}) is not above the trial bar ({trialTop:F0})");
                    else shown.Add($"Licence warning above the trial bar ({warningTop:F0} < {trialTop:F0})");
                }
                if (trialBar.IsOpen && trialBar.ActionButton is Microsoft.UI.Xaml.Controls.Control action && (!action.IsTabStop || action.ActualWidth <= 0))
                    failures.Add($"{file}: 'Add a seat' is not a visible tab stop ({action.ActualWidth:F0} wide, tab stop {action.IsTabStop})");
                // Fix round 1: the link is bound to the live account view model (OneWay), not the placeholder MainWindow replaced.
                // The placeholder's command would open a real browser, so it is never invoked: identity first, then the invoke.
                if (trialBar.IsOpen)
                {
                    var command = (trialBar.ActionButton as Microsoft.UI.Xaml.Controls.HyperlinkButton)?.Command;
                    if (!ReferenceEquals(command, studio.Account.ManageCommand))
                        failures.Add($"{file}: 'Add a seat' is bound to another account view model's command, not the live one");
                    else
                    {
                        command.Execute(null);
                        await Task.Delay(30);
                        if (opened.Count != 1 || opened[0] != "https://manage.corevideo.io/org")
                            failures.Add($"{file}: 'Add a seat' opened [{string.Join(", ", opened)}], not https://manage.corevideo.io/org through the live view model");
                        else shown.Add("Add a seat -> live view model -> https://manage.corevideo.io/org");
                    }
                }
                await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, "studio-" + file));
                await ReviewImageWriter.SaveAsync((FrameworkElement)trialBar.Parent, Path.Combine(directory, file));
                // The bars at 150 % (landing L3: no render of them existed at that scale).
                await ReviewImageWriter.SaveAsync((FrameworkElement)trialBar.Parent, Path.Combine(directory, Path.GetFileNameWithoutExtension(file) + "-150.png"), scale: 1.5);
                checks.Add($"{file}: {string.Join("; ", shown)}");
            }
        }
        finally
        {
            studio.Account = original;
            await Task.Delay(30); page.UpdateLayout();
        }
        if (trialBar.IsOpen || warningBar.IsOpen) failures.Add("licence-bars: restoring the Studio's account left a licence bar open");
        checks.Add("licence-bars: not enforced shows no bar; Trial shows the trial bar (exact copy, Add a seat); a licensed run whose lease became a trial warns only; a trial signed out while running shows both");
    }

    private static async Task CheckBackButtonFitsAsync(StudioWorkspace page, StudioViewModel studio, List<string> failures, string size, string directory, int width, int height)
    {
        var navigation = studio.EditNavigation;
        var property = typeof(Services.EditNavigationService).GetProperty(nameof(Services.EditNavigationService.ReturnPoint))!;
        var bar = (FrameworkElement)page.FindName("NavTitleBar");
        var back = (Microsoft.UI.Xaml.Controls.Button)page.FindName("EditBackButton");
        var scroller = Descendants(bar).OfType<Microsoft.UI.Xaml.Controls.ScrollViewer>().First();
        var barHeight = bar.ActualHeight; var scrollBefore = scroller.ScrollableWidth;
        var wasVisible = back.Visibility;
        property.SetValue(navigation, new Services.EditReturnPoint(CoreVideoPro.WinUI.Models.StudioTab.Overlays, "play", "show", "", null, null));
        await Task.Delay(120); page.UpdateLayout();
        try
        {
            if (back.Visibility != Visibility.Visible || back.ActualWidth <= 0) { failures.Add($"back-button-fits {size}: Back is not visible with a return point"); return; }
            var b = back.TransformToVisual(page).TransformPoint(new(0, 0));
            var barOrigin = bar.TransformToVisual(page).TransformPoint(new(0, 0));
            if (Math.Abs(bar.ActualHeight - barHeight) > 1) failures.Add($"back-button-fits {size}: nav bar height {barHeight:F0} -> {bar.ActualHeight:F0}");
            if (b.X < barOrigin.X - 1 || b.Y < barOrigin.Y - 1 || b.Y + back.ActualHeight > barOrigin.Y + bar.ActualHeight + 1)
                failures.Add($"back-button-fits {size}: Back leaves the nav bar ({b.X:F0},{b.Y:F0},{back.ActualWidth:F0}x{back.ActualHeight:F0})");
            if (scroller.ScrollableWidth > scrollBefore + 1) failures.Add($"back-button-fits {size}: nav scroll grew {scrollBefore:F0} -> {scroller.ScrollableWidth:F0}");
            var neighbours = Descendants(scroller).OfType<ButtonBase>().Where(Visible).Where(x => x != back && x.ActualWidth > 0).ToArray();
            foreach (var other in neighbours)
            {
                var o = other.TransformToVisual(page).TransformPoint(new(0, 0));
                if (Math.Min(b.X + back.ActualWidth, o.X + other.ActualWidth) - Math.Max(b.X, o.X) > 1 &&
                    Math.Min(b.Y + back.ActualHeight, o.Y + other.ActualHeight) - Math.Max(b.Y, o.Y) > 1)
                    failures.Add($"back-button-fits {size}: Back overlaps '{Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(other)}'");
            }
            await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, $"studio-back-{width}x{height}.png"));
        }
        finally
        {
            property.SetValue(navigation, null);
            await Task.Delay(60); page.UpdateLayout();
            if (back.Visibility != wasVisible) failures.Add($"back-button-fits {size}: Back did not hide again");
        }
    }

    /// <summary>#1427: the top-bar Settings button (right-hand, non-scrolling group) must be visible, inside the nav bar,
    /// clear of every other button, and must not make the tab row scroll more than it does without the button.</summary>
    private static async Task<string> CheckSettingsButtonFitsAsync(StudioWorkspace page, List<string> failures, string size, string directory, int width, int height)
    {
        var bar = (FrameworkElement)page.FindName("NavTitleBar");
        var button = (Microsoft.UI.Xaml.Controls.Button)page.FindName("SettingsButton");
        var scroller = Descendants(bar).OfType<Microsoft.UI.Xaml.Controls.ScrollViewer>().First();
        button.Visibility = Visibility.Collapsed;
        await Task.Delay(120); page.UpdateLayout();
        var baseline = scroller.ScrollableWidth;
        button.Visibility = Visibility.Visible;
        await Task.Delay(120); page.UpdateLayout();
        if (button.Visibility != Visibility.Visible || button.ActualWidth <= 0 || button.ActualHeight <= 0)
        {
            failures.Add($"settings-button-fits {size}: Settings is not visible or has no size ({button.ActualWidth:F0}x{button.ActualHeight:F0})");
            return "button not visible";
        }
        var b = button.TransformToVisual(page).TransformPoint(new(0, 0));
        var o0 = bar.TransformToVisual(page).TransformPoint(new(0, 0));
        if (b.X < o0.X - 1 || b.Y < o0.Y - 1 || b.X + button.ActualWidth > o0.X + bar.ActualWidth + 1 || b.Y + button.ActualHeight > o0.Y + bar.ActualHeight + 1)
            failures.Add($"settings-button-fits {size}: Settings leaves the nav bar ({b.X:F0},{b.Y:F0},{button.ActualWidth:F0}x{button.ActualHeight:F0})");
        foreach (var other in Descendants(bar).OfType<ButtonBase>().Where(Visible).Where(x => x != button && x.ActualWidth > 0 && x.ActualHeight > 0))
        {
            var o = other.TransformToVisual(page).TransformPoint(new(0, 0));
            if (Math.Min(b.X + button.ActualWidth, o.X + other.ActualWidth) - Math.Max(b.X, o.X) > 1 &&
                Math.Min(b.Y + button.ActualHeight, o.Y + other.ActualHeight) - Math.Max(b.Y, o.Y) > 1)
                failures.Add($"settings-button-fits {size}: Settings overlaps '{Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(other)}' ({other.Content})");
        }
        if (scroller.ScrollableWidth > baseline + 1) failures.Add($"settings-button-fits {size}: nav scroll grew {baseline:F0} -> {scroller.ScrollableWidth:F0}");
        if (Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(button) != "Settings") failures.Add($"settings-button-fits {size}: automation name is not 'Settings'");
        // Probe numbers for the doc: label shown/hidden, button width, scroll with and without the button.
        var numbers = $"label {((FrameworkElement)page.FindName("SettingsButtonLabel")).Visibility}, button {button.ActualWidth:F0}x{button.ActualHeight:F0} at x={b.X:F0}, tab scroll {baseline:F0} without / {scroller.ScrollableWidth:F0} with";
        await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, $"studio-settings-{width}x{height}.png"));
        return numbers;
    }

    private static void CheckRailFits(FrameworkElement page, Controls.GraphicsRailControl rail, List<string> failures, string size)
    {
        var r = rail.TransformToVisual(page).TransformPoint(new(0, 0));
        if (r.X < -1 || r.Y < -1 || r.X + rail.ActualWidth > page.ActualWidth + 1 || r.Y + rail.ActualHeight > page.ActualHeight + 1)
            failures.Add($"rail-fits {size}: the rail ({r.X:F0},{r.Y:F0},{rail.ActualWidth:F0}x{rail.ActualHeight:F0}) leaves Studio");
        // The rail's scroller has horizontal scrolling off, so ScrollableWidth is always 0: overflow is clipped. Compare the content's extent with the viewport instead.
        var railScroll = Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.ScrollViewer>().Where(Visible).FirstOrDefault(s => s.Tag as string == "rail-scroll");
        if (railScroll is not null && railScroll.ExtentWidth > railScroll.ViewportWidth + 1) failures.Add($"rail-fits {size}: the rail's content is {railScroll.ExtentWidth:F0} px wide in a {railScroll.ViewportWidth:F0} px viewport");
        foreach (var control in Descendants(rail).OfType<ButtonBase>().Where(Visible).Where(e => e.ActualWidth > 0 && e.ActualHeight > 0))
        {
            if (IsInsideHorizontalScroller(control, rail)) continue; // the shot-layout strip scrolls sideways by design
            // Buttons in the scroller are measured against its viewport (without the vertical scrollbar); the title and footer against the rail.
            var inScroller = railScroll is not null && AncestorsOf(control).Contains(railScroll);
            var p = control.TransformToVisual(inScroller ? railScroll! : rail).TransformPoint(new(0, 0));
            var limit = inScroller ? railScroll!.ViewportWidth : rail.ActualWidth;
            if (p.X < -1 || p.X + control.ActualWidth > limit + 1)
                failures.Add($"rail-fits {size}: '{control.Content ?? Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(control)}' is clipped at x={p.X:F0}..{p.X + control.ActualWidth:F0} of {limit:F0}");
        }
    }

    /// <summary>The multiviewer header (incl. the Graphics rail toggle) must stay inside its bar beside the rail.</summary>
    private static void CheckDirectorHeader(FrameworkElement page, List<string> failures, string size)
    {
        var header = (FrameworkElement)page.FindName("DirectorHeader");
        var h = header.TransformToVisual(page).TransformPoint(new(0, 0));
        foreach (var button in Descendants(header).OfType<ButtonBase>().Where(Visible).Where(b => b.ActualWidth > 0))
        {
            var p = button.TransformToVisual(page).TransformPoint(new(0, 0));
            if (p.X < h.X - 1 || p.X + button.ActualWidth > h.X + header.ActualWidth + 1)
                failures.Add($"{size}: multiviewer header button '{Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(button)}' is clipped ({p.X:F0}..{p.X + button.ActualWidth:F0} of header {h.X:F0}..{h.X + header.ActualWidth:F0})");
        }
    }

    private static bool IsInsideHorizontalScroller(DependencyObject element, DependencyObject stop)
    {
        for (var p = VisualTreeHelper.GetParent(element); p is not null && !ReferenceEquals(p, stop); p = VisualTreeHelper.GetParent(p))
            if (p is Microsoft.UI.Xaml.Controls.ScrollViewer { HorizontalScrollMode: not Microsoft.UI.Xaml.Controls.ScrollMode.Disabled, HorizontalScrollBarVisibility: not Microsoft.UI.Xaml.Controls.ScrollBarVisibility.Disabled }) return true;
        return false;
    }

    /// <summary>Enabled as the operator experiences it: the control and every Control above it are enabled.</summary>
    private static bool EffectivelyEnabled(ButtonBase button)
    {
        for (DependencyObject? p = button; p is not null; p = VisualTreeHelper.GetParent(p))
            if (p is Microsoft.UI.Xaml.Controls.Control { IsEnabled: false }) return false;
        return true;
    }

    private static void CheckMultiviewMessagePriority(FrameworkElement page, List<string> failures, string size)
    {
        var host = Descendants(page).OfType<Controls.ShowMultiviewHost>().Single();
        var empty = (FrameworkElement)host.FindName("EmptyState");
        var video = (Controls.VideoSurfaceHost)host.FindName("MultiviewSurfaceHost");
        var originalSurface = host.Surface;
        var originalTiles = host.TileRects;
        var slate = Models.VideoSurfaceState.Slate(Models.VideoSurfaceKind.Multiview, "multiview", "Multiview");
        void Expect(bool assignment, string scenario)
        {
            page.UpdateLayout();
            if ((empty.Visibility == Visibility.Visible) != assignment ||
                (video.Visibility == Visibility.Visible) == assignment)
                failures.Add($"{size}: multiview {scenario} has conflicting or missing messages");
        }
        try
        {
            host.TileRects = [];
            host.Surface = null;
            Expect(true, "unassigned");
            host.Surface = slate;
            Expect(true, "empty preparation");
            host.TileRects = [new MultiviewTile { SourceId = "test-source", Slot = 1, W = 1, H = 1 }];
            Expect(false, "assigned preparation");
            host.TileRects = [];
            host.Surface = slate with { StatusLine = "Renderer failed", DetailLine = "Test renderer failure" };
            Expect(false, "renderer failure");
            if (video.StatusLine != "Renderer failed") failures.Add($"{size}: renderer failure text was lost");
            host.Surface = slate.WithPreviewPixels(new byte[16], 2, 2);
            Expect(false, "available picture");
        }
        finally
        {
            host.Surface = originalSurface;
            host.TileRects = originalTiles;
            page.UpdateLayout();
        }
    }

    private static IEnumerable<DependencyObject> AncestorsOf(DependencyObject child)
    {
        for (var parent = Microsoft.UI.Xaml.Media.VisualTreeHelper.GetParent(child); parent is not null; parent = Microsoft.UI.Xaml.Media.VisualTreeHelper.GetParent(parent)) yield return parent;
    }

    // take-button-taking-label-fits (lossless cold cut): while a cold Take warms, the fixed
    // 84 px Take button reads "Taking…". Its text must render whole inside the button, never
    // clipped. The warming state is set only for this check and cleared before returning.
    private static async Task CheckTakingLabelFitsAsync(StudioWorkspace page, StudioViewModel studio, List<string> failures, List<string> checks, string directory)
    {
        const string check = "take-button-taking-label-fits";
        var footer = (FrameworkElement)page.FindName("FooterTransport");
        try
        {
            studio.ColdTake.IsTakeWarming = true;
            await Task.Delay(30); page.UpdateLayout();
            var take = Descendants(footer).OfType<Microsoft.UI.Xaml.Controls.Button>()
                .FirstOrDefault(button => Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(button) == "Take");
            var label = take is null ? null : Descendants(take).OfType<Microsoft.UI.Xaml.Controls.TextBlock>()
                .FirstOrDefault(text => text.Text == ViewModels.Transport.ColdTakeIndicator.TakingLabel);
            if (take is null || label is null)
            {
                failures.Add($"{check}: no Take button showing '{ViewModels.Transport.ColdTakeIndicator.TakingLabel}' while warming");
                return;
            }
            var natural = new Microsoft.UI.Xaml.Controls.TextBlock
            {
                Text = label.Text, FontSize = label.FontSize, FontWeight = label.FontWeight,
                FontFamily = label.FontFamily, FontStretch = label.FontStretch, CharacterSpacing = label.CharacterSpacing,
            };
            natural.Measure(new Windows.Foundation.Size(double.PositiveInfinity, double.PositiveInfinity));
            // A standalone TextBlock measures within 1 px of the presenter's own text (49.2 vs 50.0
            // observed 2026-12-12); a clipped label would be held to the content box instead.
            var needed = natural.DesiredSize.Width;
            var contentBox = take.ActualWidth - take.Padding.Left - take.Padding.Right - take.BorderThickness.Left - take.BorderThickness.Right;
            var origin = label.TransformToVisual(take).TransformPoint(new(0, 0));
            var inside = origin.X >= -0.5 && origin.X + label.ActualWidth <= take.ActualWidth + 0.5;
            await ReviewImageWriter.SaveAsync(footer, Path.Combine(directory, "studio-footer-take-warming.png"));
            await ReviewImageWriter.SaveAsync(take, Path.Combine(directory, "studio-take-button-warming.png"));
            if (Math.Abs(take.ActualWidth - 84) > 0.5 || needed > contentBox + 0.5 || label.ActualWidth > contentBox + 0.5 || label.ActualWidth + 1.0 < needed || !inside)
                failures.Add($"{check}: '{label.Text}' needs {needed:F1} px; the button is {take.ActualWidth:F1} px with a {contentBox:F1} px content box and the label got {label.ActualWidth:F1} px at x={origin.X:F1}");
            checks.Add($"{check}: '{label.Text}' needs {needed:F1} px and gets {label.ActualWidth:F1} px inside the {take.ActualWidth:F0} px Take button ({contentBox:F1} px content box)");
        }
        finally
        {
            studio.ColdTake.IsTakeWarming = false;
            await Task.Delay(30); page.UpdateLayout();
        }
    }

    // transition-button-smart-move-fits (#1421): the picker button reads "Smart move · 1000 ms" at its
    // widest. Every text must render whole inside the button and the button must stay inside the footer.
    private static async Task CheckTransitionLabelFitsAsync(StudioWorkspace page, StudioViewModel studio, List<string> failures, List<string> checks, string directory)
    {
        const string check = "transition-button-smart-move-fits";
        var footer = (FrameworkElement)page.FindName("FooterTransport");
        var originalMode = studio.TakeTransitionMode;
        var originalMs = studio.SmartMoveDurationMs;
        try
        {
            studio.TakeTransitionMode = "smart-move";
            studio.SmartMoveDurationMs = 1000;
            await Task.Delay(30); page.UpdateLayout();
            var button = Descendants(footer).OfType<Microsoft.UI.Xaml.Controls.Button>()
                .FirstOrDefault(b => Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(b) == "Choose Take transition");
            if (button is null) { failures.Add($"{check}: no Choose Take transition button"); return; }
            var texts = Descendants(button).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().ToList();
            if (!texts.Any(t => t.Text == "Smart move") || !texts.Any(t => t.Text == "· 1000 ms"))
            {
                failures.Add($"{check}: the button reads '{string.Join("|", texts.Select(t => t.Text))}', not 'Smart move' and '· 1000 ms'");
                return;
            }
            var contentBox = button.ActualWidth - button.Padding.Left - button.Padding.Right - button.BorderThickness.Left - button.BorderThickness.Right;
            var used = 0.0;
            foreach (var t in texts)
            {
                var natural = new Microsoft.UI.Xaml.Controls.TextBlock { Text = t.Text, FontSize = t.FontSize, FontWeight = t.FontWeight, FontFamily = t.FontFamily };
                natural.Measure(new Windows.Foundation.Size(double.PositiveInfinity, double.PositiveInfinity));
                if (t.ActualWidth + 1.0 < natural.DesiredSize.Width) failures.Add($"{check}: '{t.Text}' needs {natural.DesiredSize.Width:F1} px and got {t.ActualWidth:F1} px");
                var origin = t.TransformToVisual(button).TransformPoint(new(0, 0));
                if (origin.X < -0.5 || origin.X + t.ActualWidth > button.ActualWidth + 0.5) failures.Add($"{check}: '{t.Text}' sits outside the {button.ActualWidth:F1} px button");
                used += natural.DesiredSize.Width;
            }
            var inFooter = button.TransformToVisual(footer).TransformPoint(new(0, 0));
            if (inFooter.X + button.ActualWidth > footer.ActualWidth + 0.5) failures.Add($"{check}: the button ends at {inFooter.X + button.ActualWidth:F1} px, past the {footer.ActualWidth:F1} px footer");
            await ReviewImageWriter.SaveAsync(button, Path.Combine(directory, "studio-transition-button-smart-move.png"));
            checks.Add($"{check}: texts need {used:F1} px of the {button.ActualWidth:F0} px button ({contentBox:F1} px content box), inside the footer");
        }
        finally
        {
            studio.TakeTransitionMode = originalMode;
            studio.SmartMoveDurationMs = originalMs;
            await Task.Delay(30); page.UpdateLayout();
        }
    }

    private static bool Visible(FrameworkElement e)
    {
        for (DependencyObject? p = e; p is not null; p = VisualTreeHelper.GetParent(p))
            if (p is FrameworkElement { Visibility: Visibility.Collapsed }) return false;
        return true;
    }
    private static IEnumerable<DependencyObject> Descendants(DependencyObject root)
    {
        for (var i = 0; i < VisualTreeHelper.GetChildrenCount(root); i++)
        {
            var child = VisualTreeHelper.GetChild(root, i); yield return child;
            foreach (var descendant in Descendants(child)) yield return descendant;
        }
    }
}
