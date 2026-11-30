using System.Text.Json;
using System.Text.Json.Nodes;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Controls;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.Views;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using UiControl = Microsoft.UI.Xaml.Controls.Control;

namespace CoreVideoPro.WinUI.Services;

/// <summary>P5 Task 7: Manage's Export… / Import…, the export dialog, the per-item import review and the row menu's Export…, on the compiled controls.
/// Isolated: the graphics document AND the graphics image folder are in the probe's own directory (set by <c>CheckAsync</c>), the dialogs are driven through the
/// path-taking seams (<c>ExportToAsync</c>, <c>OpenImportAsync</c>), never a picker, and the owner's real graphics folder is listed before and after to prove nothing
/// was written there.</summary>
internal static partial class GraphicsWorkspaceLayoutProbe
{
    private static string RealGraphicsFolder() => Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "CoreVideoPro", "graphics");

    private static string ListFolder(string folder) => !Directory.Exists(folder) ? "(absent)" : string.Join("\n", Directory.EnumerateFiles(folder, "*", SearchOption.AllDirectories)
        .Select(f => $"{f}|{new FileInfo(f).Length}|{File.GetLastWriteTimeUtc(f).Ticks}").OrderBy(x => x, StringComparer.Ordinal));

    private static JsonElement TextField(string value) => JsonSerializer.SerializeToElement(value);

    private static GraphicsPlaylistRow ShowRow(string id, string name, GraphicsSceneTies? ties = null) => new()
    {
        Id = id, Kind = GraphicsPlaylistRow.Title, Name = name, Slot = GraphicsSlots.LowerThird, SceneTies = ties,
        Fields = new Dictionary<string, JsonElement> { ["title"] = TextField(name) },
    };

    private static ContentDialog? OpenDialog(XamlRoot root, string title) => VisualTreeHelper.GetOpenPopupsForXamlRoot(root).Where(p => p.IsOpen).Select(p => p.Child)
        .Where(c => c is not null).SelectMany(c => Descendants(c).Prepend(c)).OfType<ContentDialog>().FirstOrDefault(d => d.Title as string == title);

    private static async Task CheckShowFileAsync(OverlaysPage page, StudioViewModel studio, GraphicsPlayoutControl playout, List<string> checks, string directory)
    {
        var library = studio.GraphicsLibrary;
        var originalRows = library.Document.Playlist.ToArray(); var originalLayouts = library.Document.ShotLayouts.ToArray();
        var originalFlag = library.Document.TileNamesMigrated; var originalDismissed = library.Document.SceneTieOfferDismissed;
        var originalDesigns = library.Document.Designs.ToArray();
        var work = Path.Combine(directory, "show-file-probe-" + Guid.NewGuid().ToString("N")[..8]);
        Directory.CreateDirectory(work);
        var real = RealGraphicsFolder(); var realBefore = ListFolder(real);
        // The isolation the brief requires: both the document and the image folder live under the probe's directory.
        var documentFolder = library.GraphicsFolder;
        Require(documentFolder.StartsWith(directory, StringComparison.OrdinalIgnoreCase), "The probe's graphics document is not isolated: " + library.GraphicsFolder);
        Require(studio.GraphicsWorkspace.AssetRootPath.StartsWith(directory, StringComparison.OrdinalIgnoreCase), "The probe's graphics image folder is not isolated: " + studio.GraphicsWorkspace.AssetRootPath);

        var sceneA = studio.Scenes[0];
        async Task SaveShow(GraphicsPlaylistRow[] rows, ShotLayout[]? layouts = null) =>
            Require(await library.SavePlaylistAsync(rows, layouts ?? [], tileNamesMigrated: true, sceneTieOfferDismissed: true), "The probe could not save its show: " + library.Status);
        var baseRows = new[] { ShowRow("probe-show-a", "Show headline"), ShowRow("probe-show-b", "Show ticker", new GraphicsSceneTies { Mode = GraphicsSceneTies.Only, Scenes = [new(sceneA.Id, sceneA.Name)] }), ShowRow("probe-show-c", "Show clock") };
        var baseLayouts = new[] { new ShotLayout { Id = "probe-show-layout", Name = "Probe layout", SceneId = sceneA.Id, RowIds = ["probe-show-a"] } };
        try
        {
            await SaveShow(baseRows, baseLayouts);
            playout.Refresh(); page.UpdateLayout(); await Task.Delay(150);

            // manage-show-file-bar-has-export-and-import
            var exportButton = Button(playout, GraphicsPlayoutControl.ExportButtonText); var importButton = Button(playout, GraphicsPlayoutControl.ImportButtonText);
            await Eventually(() => exportButton.ActualHeight > 0 && importButton.ActualHeight > 0, "Manage's show file bar did not lay out");
            Require(exportButton.IsEnabled && importButton.IsEnabled && Descendants(playout).OfType<TextBlock>().Any(t => t.Text == "Show graphics file" && t.ActualHeight > 0), "The show file bar is missing its label or its buttons are disabled");
            await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, "graphics-show-file-bar.png"));
            checks.Add("manage-show-file-bar-has-export-and-import: Manage's header carries 'Show graphics file' with enabled Export… and Import… buttons");

            // manage-export-writes-cvpgraphics-in-isolated-folder (no picker: the path seam)
            var fileA = Path.Combine(work, "probe-a.cvpgraphics");
            var exported = await playout.ExportToAsync(fileA, new GraphicsShowExportOptions("Probe show", null), withoutFonts: false);
            Require(exported.Ok && File.Exists(fileA) && fileA.StartsWith(directory, StringComparison.OrdinalIgnoreCase), "Export did not write a .cvpgraphics under the probe directory: " + exported.Message);
            Require(playout.ShowFileStatusForProbe == exported.Message && exported.Message.Contains("probe-a.cvpgraphics", StringComparison.Ordinal), "The status line does not report the export: " + playout.ShowFileStatusForProbe);
            Require(ListFolder(real) == realBefore, "Export touched the real graphics folder " + real);
            checks.Add($"manage-export-writes-cvpgraphics-in-isolated-folder: ExportToAsync wrote {Path.GetFileName(fileA)} ({new FileInfo(fileA).Length} bytes) under the probe directory; the status line reads '{exported.Message}'; the real graphics folder ({(Directory.Exists(real) ? "present" : "absent")}) is unchanged");

            // import-review-lists-items-with-status-and-choice: re-importing the file just written is all Same content with Skip.
            var open = playout.OpenImportAsync(fileA);
            await Eventually(() => playout.ImportDialogForProbe is { Dialog.IsLoaded: true }, () => "The import review did not open: " + playout.ShowFileStatusForProbe);
            var review = playout.ImportDialogForProbe!;
            await Task.Delay(150);
            Require(review.Plan.Items.Count == 4 && review.ItemStatuses.Values.All(s => s == "Same content") && review.ItemChoices.Values.All(c => c.SelectedItem as string == "Skip"),
                $"The re-import is not all Same content / Skip: {string.Join(", ", review.ItemStatuses.Select(s => s.Key + "=" + s.Value + "/" + review.ItemChoices[s.Key].SelectedItem))}");
            var texts = Descendants(review.Dialog).OfType<TextBlock>().Select(t => t.Text).ToArray();
            Require(texts.Contains("Graphics") && texts.Contains("Shot layouts") && texts.Contains("Palette") && texts.Contains("Slot settings") && texts.Any(t => t.StartsWith("Probe show · exported ", StringComparison.Ordinal) && t.Contains("CoreVideo Pro", StringComparison.Ordinal)),
                "The review lacks its sections or its header (show name, date, version): " + string.Join(" | ", texts.Take(12)));
            Require(!review.ImportEnabled && review.BlockingText == GraphicsShowFileWords.NothingToImport, $"An all-same import should say '{GraphicsShowFileWords.NothingToImport}' with Import disabled (enabled={review.ImportEnabled}, text='{review.BlockingText}')");
            await ReviewImageWriter.SaveAsync(review.Dialog, Path.Combine(directory, "graphics-import-all-same-content.png"));
            checks.Add($"import-review-lists-items-with-status-and-choice: re-importing the written file lists {review.Plan.Items.Count} items (rows and the layout), every one 'Same content' with 'Skip' chosen, the header names the show, export date and app version, and Import is off with '{GraphicsShowFileWords.NothingToImport}'");

            // import-review-keyboard-reaches-every-choice: Tab order covers every ComboBox and RadioButtons; focus stays on the changed ComboBox.
            {
                var choosers = review.Choosers.ToArray();
                Require(choosers.OfType<ComboBox>().Count() >= 4 && choosers.OfType<RadioButtons>().Count() == 2, $"The review has {choosers.OfType<ComboBox>().Count()} ComboBoxes and {choosers.OfType<RadioButtons>().Count()} RadioButtons");
                foreach (var chooser in choosers)
                    Require(chooser.IsTabStop || chooser is RadioButtons, $"{Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(chooser)} is not a tab stop");
                // WinUI Desktop refuses TryMoveFocus(Next) under a SearchRoot, so the order is judged from the tree: Tab visits tab stops in
                // document order unless a TabIndex overrides it, so every chooser must take focus, none may override the order, and the order
                // must read top to bottom like the screen.
                UiControl? Focused() => FocusManager.GetFocusedElement(page.XamlRoot) is DependencyObject d ? Ancestors(d).OfType<UiControl>().FirstOrDefault(c => choosers.Contains(c)) : null;
                var ys = new List<double>();
                foreach (var chooser in choosers)
                {
                    Require(chooser.TabIndex == int.MaxValue && chooser.IsEnabled && chooser.Visibility == Visibility.Visible, $"{Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(chooser)} overrides the tab order or is hidden");
                    Require(chooser.Focus(FocusState.Keyboard) && ReferenceEquals(Focused(), chooser), $"{Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(chooser)} cannot take keyboard focus");
                    ys.Add(chooser.TransformToVisual(review.Dialog).TransformPoint(new(0, 0)).Y);
                }
                // choosers are listed items first, then Palette, Slot settings and Scenes; the screen order is Palette and Slot settings below the items and the scenes after them.
                var itemYs = choosers.Select((c, i) => (c, y: ys[i])).Where(t => t.c is ComboBox cb && Equals(cb.Tag?.ToString()?.StartsWith("choice:row:") == true || cb.Tag?.ToString()?.StartsWith("choice:layout:") == true, true)).Select(t => t.y).ToArray();
                Require(itemYs.Zip(itemYs.Skip(1), (x, y) => x <= y).All(ok => ok), "The item choosers are not in top-to-bottom order");
                var reached = choosers;
                // Focus stays on the changed ComboBox after the re-plan.
                var changed = review.ItemChoices.Values.First();
                changed.Focus(FocusState.Keyboard);
                changed.SelectedItem = "Add";
                await Eventually(() => review.Plan.Changes > 0 && review.ImportEnabled, "Choosing Add did not re-plan");
                await review.WhenIdleAsync();
                Require(ReferenceEquals(Focused(), changed), $"Focus left the changed ComboBox after the re-plan (now on {Focused()?.GetType().Name ?? "nothing"})");
                Require(review.ItemChoices.Values.Count(c => ReferenceEquals(c, changed)) == 1 && !review.BlockingVisible, "The re-plan rebuilt the line or left a blocking text");
                await ReviewImageWriter.SaveAsync(review.Dialog, Path.Combine(directory, "graphics-import-one-added.png"));
                changed.SelectedItem = "Skip"; await review.WhenIdleAsync();
                checks.Add($"import-review-keyboard-reaches-every-choice: each of the {choosers.Length} choosers ({choosers.OfType<ComboBox>().Count()} ComboBoxes, 2 RadioButtons) takes keyboard focus in tree order with no TabIndex override, and focus stayed on the changed ComboBox after the re-plan, which updated the texts in place");
            }
            review.Dialog.Hide(); await open;
            Require(playout.ImportDialogForProbe is null, "The review stayed registered after it closed");

            // Unmatched scene: a file whose row ties to a scene this show doesn't have.
            var ghostRow = ShowRow("probe-show-ghost", "Ghost tied", new GraphicsSceneTies { Mode = GraphicsSceneTies.Only, Scenes = [new("ghost-stage", "Ghost stage")] });
            await SaveShow([.. baseRows, ghostRow], baseLayouts);
            var fileB = Path.Combine(work, "probe-b.cvpgraphics");
            Require((await playout.ExportToAsync(fileB, new GraphicsShowExportOptions("Ghost show", null), false)).Ok, "The ghost-scene file could not be written: " + playout.ShowFileStatusForProbe);
            await SaveShow(baseRows, baseLayouts);
            var beforeApply = library.Document;
            var actions = new List<string>(); studio.GraphicsActionObserverForProbe = action => actions.Add(action);
            var programScene = studio.ActiveSceneId;
            string Facts() => string.Join("|", studio.GraphicsStrip.OnProgram.Concat(studio.GraphicsStrip.OnPreview).Concat(studio.GraphicsStrip.Held).Select(i => $"{i.InstanceId}:{i.Revision}:{i.Visibility}")) + "#" + studio.GraphicsStrip.OnProgram.Count;
            var factsBefore = Facts();
            open = playout.OpenImportAsync(fileB);
            await Eventually(() => playout.ImportDialogForProbe is { Dialog.IsLoaded: true }, () => "The ghost import review did not open: " + playout.ShowFileStatusForProbe);
            review = playout.ImportDialogForProbe!; await Task.Delay(150);
            var ghostScene = review.SceneChoices.Single(s => s.Key == "ghost-stage"); // import-review-unmatched-scene-offers-drop-tie
            var options = ghostScene.Value.Items.Cast<ComboBoxItem>().Select(i => i.Content as string).ToArray();
            Require(options.Last() == GraphicsShowImportDialog.DropTie && options.Length == studio.GraphicsTieScenes.Count + 1 && (ghostScene.Value.SelectedItem as ComboBoxItem)?.Content as string == GraphicsShowImportDialog.DropTie,
                $"The unmatched scene does not default to Drop tie (options: {string.Join(", ", options)}; selected '{(ghostScene.Value.SelectedItem as ComboBoxItem)?.Content}')");
            Require(Descendants(review.Dialog).OfType<TextBlock>().Any(t => t.Text == "Ghost stage") && Descendants(review.Dialog).OfType<TextBlock>().Any(t => t.Text == "Used by Ghost tied"), "The unmatched scene line does not name the scene and the row that uses it");
            Require(review.NoteLines.Any(n => n == GraphicsShowFileWords.TieDropped("Ghost tied")), "The review has no note that Ghost tied loses its tie: " + string.Join(" | ", review.NoteLines));
            await ReviewImageWriter.SaveAsync(review.Dialog, Path.Combine(directory, "graphics-import-review-unmatched-scene.png"));
            checks.Add("import-review-unmatched-scene-offers-drop-tie: the package scene 'Ghost stage' is missing here, so its line lists 'Used by Ghost tied', defaults to 'Drop tie' (offered last after this show's scenes) and a note says Ghost tied then shows in all scenes");

            // import-apply-writes-backup-and-leaves-program
            Require(review.ImportEnabled, "Import is disabled for a New row: " + review.BlockingText);
            var apply = review.Dialog.PrimaryButtonText == "Import" ? Descendants(review.Dialog).OfType<Button>().FirstOrDefault(b => b.Name == "PrimaryButton") : null;
            Require(apply is not null, "The review has no Import button");
            // import-review-cannot-close-while-applying: hold apply, then try Close (Hide, the path Escape takes) mid-apply.
            review.ApplyGateForProbe = new TaskCompletionSource();
            Invoke(apply!);
            await Eventually(() => review.IsApplyingForProbe, () => "The review never started applying");
            await Task.Delay(100);
            Require(!review.CloseEnabledForProbe, "The Cancel button stayed enabled while the import was applying");
            review.Dialog.Hide(); await Task.Delay(250);
            Require(review.Dialog.IsLoaded && playout.ImportDialogForProbe is not null && !open.IsCompleted, "Close during apply closed the review");
            review.ApplyGateForProbe.SetResult();
            await open;
            var after = library.Document;
            Require(!ReferenceEquals(after, beforeApply) && after.Playlist.Any(r => r.Name == "Ghost tied" && r.SceneTies is null), "Import did not add Ghost tied untied: " + playout.ShowFileStatusForProbe);
            var backups = Directory.Exists(Path.Combine(documentFolder, "backups")) ? Directory.GetFiles(Path.Combine(documentFolder, "backups"), "before-import-*.cvpgraphics") : [];
            Require(backups.Length == 1 && playout.ShowFileStatusForProbe.Contains(Path.GetFileName(backups[0]), StringComparison.Ordinal) && playout.ShowFileStatusForProbe.Contains("Nothing on Program changed", StringComparison.Ordinal),
                $"The success line does not name the backup (backups: {string.Join(",", backups.Select(Path.GetFileName))}; status '{playout.ShowFileStatusForProbe}')");
            await Task.Delay(300);
            Require(!actions.Contains("graphics.instance.trigger") && !actions.Contains("graphics.palette.updateOnAir"), "Import sent a trigger or a palette update on air (sent: " + string.Join(", ", actions) + ")");
            Require(studio.ActiveSceneId == programScene && Facts() == factsBefore, "Import moved Program: '" + factsBefore + "' -> '" + Facts() + "'");
            Require(ListFolder(real) == realBefore, "Import touched the real graphics folder " + real);
            studio.GraphicsActionObserverForProbe = null;
            playout.Refresh(); page.UpdateLayout(); await Task.Delay(150);
            await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, "graphics-import-success-status.png"));
            checks.Add("import-review-cannot-close-while-applying: with apply held, Cancel is disabled and Hide (the Escape path) leaves the review open; once apply finishes the review closes and the status line names the backup");
            checks.Add($"import-apply-writes-backup-and-leaves-program: Import added the row untied, wrote {Path.GetFileName(backups[0])} before saving, the status line names it and says nothing on Program changed; no graphics.instance.trigger or palette update on air was sent (sent: {(actions.Count == 0 ? "nothing" : string.Join(", ", actions.Distinct()))}); the Program scene '{programScene}' and the strip are unchanged");

            // import-review-blocked-import-shows-reason: a needed design set to Skip.
            {
                var seed = GraphicsDesignSeeds.Manifest("lower-third", "design-probe-show-d4e5f6", 1, "Probe show strap");
                var design = new GraphicsDesign("design-probe-show-d4e5f6", "Probe show strap", "lower-third", "design-probe-show-d4e5f6", 1, JsonSerializer.SerializeToElement(seed), [], DateTimeOffset.UtcNow);
                Require(await library.SaveDesignsAsync([.. originalDesigns, design], "Probe design stored."), "The probe design could not be stored: " + library.Status);
                var designRow = ShowRow("probe-show-d", "Strap row") with { TemplateId = design.TemplateId, TemplateVersion = 1 };
                await SaveShow([.. baseRows, designRow], baseLayouts);
                var fileC = Path.Combine(work, "probe-c.cvpgraphics");
                var wrote = await playout.ExportToAsync(fileC, new GraphicsShowExportOptions("Design show", null), false);
                Require(wrote.Ok, "The design file could not be written: " + wrote.Message);
                Require(await library.SaveDesignsAsync(originalDesigns, "Probe design removed."), "The probe design could not be removed");
                await SaveShow(baseRows, baseLayouts);
                open = playout.OpenImportAsync(fileC);
                await Eventually(() => playout.ImportDialogForProbe is { Dialog.IsLoaded: true }, () => "The design import review did not open: " + playout.ShowFileStatusForProbe);
                review = playout.ImportDialogForProbe!; await Task.Delay(150);
                Require(Descendants(review.Dialog).OfType<TextBlock>().Any(t => t.Text == "Templates"), "The review has no Templates section for the design");
                var designChoice = review.ItemChoices.Single(c => c.Key.StartsWith("design:", StringComparison.Ordinal)).Value;
                designChoice.SelectedItem = "Skip";
                await Eventually(() => !review.ImportEnabled && review.BlockingVisible, "Skipping a needed design did not block Import");
                await review.WhenIdleAsync();
                var reason = GraphicsShowFileWords.NeedsTemplate("Strap row", "Probe show strap");
                Require(review.BlockingText == reason && !review.ImportEnabled, $"The blocked reason reads '{review.BlockingText}', expected '{reason}'");
                var primary = Descendants(review.Dialog).OfType<Button>().First(b => b.Name == "PrimaryButton");
                Require(ToolTipService.GetToolTip(primary) as string == reason, "The disabled Import button carries no tooltip with the reason");
                await ReviewImageWriter.SaveAsync(review.Dialog, Path.Combine(directory, "graphics-import-review-blocked.png"));
                checks.Add($"import-review-blocked-import-shows-reason: setting the needed design 'Probe show strap' to Skip disables Import, shows '{reason}' in the dialog and carries it as the button's tooltip");
                designChoice.SelectedItem = "Add"; await Eventually(() => review.ImportEnabled, "Choosing Add did not unblock Import"); await review.WhenIdleAsync();
                await ReviewImageWriter.SaveAsync(review.Dialog, Path.Combine(directory, "graphics-import-review-populated.png"));
                review.Dialog.Hide(); await open;
                await library.SaveDesignsAsync(originalDesigns, "Probe design removed.");
            }

            // Can't import: a pinned template that clashes with a design here (hand-built package against a stand-in catalog).
            {
                var seed = GraphicsDesignSeeds.Manifest("lower-third", "design-probe-clash-a1a1a1", 1, "Clash");
                var clashDesign = new GraphicsDesign("design-probe-clash-a1a1a1", "Clash", "lower-third", "design-probe-clash-a1a1a1", 1, JsonSerializer.SerializeToElement(seed), [], DateTimeOffset.UtcNow);
                var pinSeed = GraphicsDesignSeeds.Manifest("lower-third", "design-probe-clash-a1a1a1", 1, "Clash pin"); pinSeed["probeVariant"] = "other";
                var source = new GraphicsShowDocument { Playlist = [ShowRow("probe-pinned", "Pinned row") with { TemplateId = "design-probe-clash-a1a1a1", TemplateVersion = 1 }],
                    Templates = [new GraphicsSavedTemplate("design-probe-clash-a1a1a1", 1, new string((char)97, 64), JsonSerializer.SerializeToElement(pinSeed))] };
                var plan = GraphicsShowExport.Select(source, new GraphicsShowExportOptions("Clash show", null), new GraphicsShowExportContext(
                    // A stand-in core catalog: with none, export cannot tell a pin from a style pack template and refuses (final review I1).
                    [new NativeGraphicsTemplate { TemplateId = "compact-solid", TemplateVersion = 1, Name = "compact-solid", Family = "lower-third", Runtime = "compatibility" }],
                    [], new Dictionary<string, string>(), library.EffectivePalette, "probe", DateTimeOffset.UtcNow));
                Require(plan.Refusal is null, "The hand-built clash package was refused: " + plan.Refusal);
                var fileD = Path.Combine(work, "probe-d.cvpgraphics");
                await GraphicsShowPackageWriter.WriteAsync(plan, fileD, true);
                Require(await library.SaveDesignsAsync([.. originalDesigns, clashDesign], "Probe clash design stored."), "The clash design could not be stored: " + library.Status);
                open = playout.OpenImportAsync(fileD);
                await Eventually(() => playout.ImportDialogForProbe is { Dialog.IsLoaded: true }, () => "The clash review did not open: " + playout.ShowFileStatusForProbe);
                review = playout.ImportDialogForProbe!; await Task.Delay(150);
                Require(review.RefusedLines.Count == 1 && review.RefusedLines[0] == "Pinned row: " + GraphicsShowFileWords.Different("design-probe-clash-a1a1a1", 1), "The Can't import line reads: " + string.Join(" | ", review.RefusedLines));
                Require(Descendants(review.Dialog).OfType<TextBlock>().Any(t => t.Text == "Can't import" && t.ActualHeight > 0), "The review has no Can't import header");
                await ReviewImageWriter.SaveAsync(review.Dialog, Path.Combine(directory, "graphics-import-review-cant-import.png"));
                checks.Add("import-review-cant-import-lists-refused-items-with-reasons: a row whose pinned template clashes with a design here is listed under Can't import with 'Pinned row: A different template ... is installed here.' and has no choice");
                review.Dialog.Hide(); await open;
                await library.SaveDesignsAsync(originalDesigns, "Probe clash design removed.");
            }

            // A reader refusal never opens the dialog; its exact reason goes to the status line.
            {
                var damaged = Path.Combine(work, "damaged.cvpgraphics");
                await File.WriteAllBytesAsync(damaged, [1, 2, 3, 4, 5, 6, 7, 8]);
                await playout.OpenImportAsync(damaged);
                Require(playout.ImportDialogForProbe is null && playout.ShowFileStatusForProbe.Length > 0 && VisualTreeHelper.GetOpenPopupsForXamlRoot(page.XamlRoot).All(p => !p.IsOpen || OpenDialog(page.XamlRoot, GraphicsShowImportDialog.Title) is null),
                    "A damaged file opened the review or left no reason: '" + playout.ShowFileStatusForProbe + "'");
                checks.Add($"import-damaged-file-never-opens-the-review: a damaged file goes straight to the status line with the reader's reason ('{playout.ShowFileStatusForProbe}')");
            }

            // row-menu-export-opens-choose-graphics-with-row-checked: through the row menu's own dispatcher.
            {
                var row = library.Document.Playlist.Single(r => r.Id == "probe-show-b");
                var exportItem = GraphicsRowMenuBuilder.BuildItems(row, false, false, false).Single(i => i.ActionId == GraphicsRowMenuBuilder.Export);
                var menuTask = playout.RunRowMenuForProbeAsync(row.Id, exportItem);
                await Eventually(() => playout.ExportDialogForProbe is { Dialog.IsLoaded: true }, "The row menu's Export… did not open the export dialog");
                var dialog = playout.ExportDialogForProbe!; await Task.Delay(250);
                Require(dialog.Mode.SelectedIndex == 1 && dialog.RowBoxes.Where(b => b.IsChecked == true).Select(b => (string)b.Tag).SequenceEqual(["probe-show-b"]) && dialog.RowBoxes.Count == 3,
                    "Export… on a row did not open Choose graphics with only that row ticked");
                Require(!dialog.FontsBlockVisible && dialog.PrimaryEnabled && dialog.NameBox.Text == GraphicsShowExportDialog.DefaultName, "A show with no unlicensed fonts should export with no fonts block (primary enabled)");
                await ReviewImageWriter.SaveAsync(dialog.Dialog, Path.Combine(directory, "graphics-export-dialog-choose-graphics.png"));
                dialog.RowBoxes.Single(b => (string)b.Tag == "probe-show-b").IsChecked = false;
                await Eventually(() => !dialog.PrimaryEnabled && dialog.Reason == GraphicsShowExportDialog.NoRowsReason, () => "Unticking every row did not disable Export with its reason: " + dialog.Reason);
                checks.Add("row-menu-export-opens-choose-graphics-with-row-checked: the row menu's Export… (run through the shared dispatcher) opens 'Export show graphics' on Choose graphics with only 'Show ticker' ticked (of 3 rows), no fonts block; unticking every row turns Export off with 'Tick at least one graphic to export.'");
                dialog.Dialog.Hide(); await menuTask;
                Require(playout.ExportDialogForProbe is null, "The export dialog stayed registered after it closed");
            }

            // Export dialog: the fonts block (a design with a font the app does not ship).
            {
                var seed = GraphicsDesignSeeds.Manifest("lower-third", "design-probe-font-b2b2b2", 1, "Probe font strap");
                void Typeface(JsonNode? node)
                {
                    if (node is JsonObject obj) { if (obj.ContainsKey("text") || obj.ContainsKey("fontSize")) obj["font"] = "Probe Display Face"; foreach (var kv in obj.ToArray()) Typeface(kv.Value); }
                    else if (node is JsonArray array) foreach (var item in array) Typeface(item);
                }
                Typeface(seed);
                var fontDesign = new GraphicsDesign("design-probe-font-b2b2b2", "Probe font strap", "lower-third", "design-probe-font-b2b2b2", 1, JsonSerializer.SerializeToElement(seed), [], DateTimeOffset.UtcNow);
                Require(await library.SaveDesignsAsync([.. originalDesigns, fontDesign], "Probe font design stored."), "The font design could not be stored: " + library.Status);
                await SaveShow([.. baseRows, ShowRow("probe-show-f", "Font row") with { TemplateId = fontDesign.TemplateId, TemplateVersion = 1 }], baseLayouts);
                var fontsTask = playout.ExportWithPickerAsync(null);
                await Eventually(() => playout.ExportDialogForProbe is { Dialog.IsLoaded: true }, "The export dialog did not open");
                var dialog = playout.ExportDialogForProbe!;
                await Eventually(() => dialog.FontsBlockVisible, "The fonts block did not appear for an unlicensed font");
                await Task.Delay(250);
                Require(!dialog.PrimaryEnabled && dialog.Reason == GraphicsShowExportDialog.FontsReason, $"Export should be off with the fonts reason (enabled={dialog.PrimaryEnabled}, reason='{dialog.Reason}')");
                Require(Descendants(dialog.Dialog).OfType<TextBlock>().Any(t => t.Text == "Fonts not included") && Descendants(dialog.Dialog).OfType<TextBlock>().Any(t => t.Text.Contains("Probe Display Face", StringComparison.Ordinal)), "The fonts block does not name the family");
                await ReviewImageWriter.SaveAsync(dialog.Dialog, Path.Combine(directory, "graphics-export-dialog-fonts.png"));
                dialog.WithoutFontsBox.IsChecked = true;
                await Eventually(() => dialog.PrimaryEnabled && dialog.Reason.Length == 0, () => "Ticking 'Export without these fonts' did not enable Export: " + dialog.Reason);
                dialog.WithoutFontsBox.IsChecked = false; await Eventually(() => !dialog.PrimaryEnabled, "Unticking did not disable Export");
                checks.Add("manage-export-dialog-fonts-block-gates-export: with a design that uses 'Probe Display Face' the dialog shows 'Fonts not included', Export is off with 'Tick Export without these fonts to continue.' until the box is ticked");
                dialog.Dialog.Hide(); await fontsTask;
                // Without the box, the service refuses; with it, the file is written.
                var fileF = Path.Combine(work, "probe-f.cvpgraphics");
                var refused = await playout.ExportToAsync(fileF, new GraphicsShowExportOptions("Fonts show", null), false);
                Require(!refused.Ok && !File.Exists(fileF) && refused.Message.Contains("Probe Display Face", StringComparison.Ordinal), "Export wrote a file or stayed silent when a font could not travel: " + refused.Message);
                var allowed = await playout.ExportToAsync(fileF, new GraphicsShowExportOptions("Fonts show", null), true);
                Require(allowed.Ok && File.Exists(fileF), "Export without the fonts did not write: " + allowed.Message);
                Require(await library.SaveDesignsAsync(originalDesigns, "Probe font design removed."), "The font design could not be removed");
            }

            // Narrow and small captures of the review and the export dialog.
            {
                await SaveShow([.. baseRows], baseLayouts);
                var narrow = Path.Combine(work, "probe-narrow.cvpgraphics");
                Require((await playout.ExportToAsync(narrow, new GraphicsShowExportOptions("Narrow", null), false)).Ok, "The narrow file could not be written");
                // The dialogs size to the window, so the window is what shrinks (restored below to the probe's usual 1920x1080).
                var appWindow = Microsoft.UI.Windowing.AppWindow.GetFromWindowId(page.XamlRoot.ContentIslandEnvironment.AppWindowId);
                foreach (var (width, height, label) in new[] { (1280, 720, "1280x720"), (480, 700, "minimum-width") })
                {
                    appWindow.Resize(new Windows.Graphics.SizeInt32(width, height)); await Task.Delay(300); page.UpdateLayout();
                    Require(page.XamlRoot.Size.Width <= width + 1 || label != "minimum-width", $"The window did not shrink to {label} (root {page.XamlRoot.Size.Width}x{page.XamlRoot.Size.Height})");
                    open = playout.OpenImportAsync(narrow);
                    await Eventually(() => playout.ImportDialogForProbe is { Dialog.IsLoaded: true }, "The narrow review did not open");
                    review = playout.ImportDialogForProbe!; await Task.Delay(200);
                    review.ItemChoices.Values.First().SelectedItem = "Add"; await review.WhenIdleAsync();
                    await ReviewImageWriter.SaveAsync(review.Dialog, Path.Combine(directory, $"graphics-import-review-{label}.png"));
                    var content = Descendants(review.Dialog).OfType<ScrollViewer>().First();
                    Require(content.ScrollableWidth < 2, $"The review scrolls sideways at {label} (scrollable width {content.ScrollableWidth:F0})");
                    review.Dialog.Hide(); await open;
                    var exportTask = playout.ExportWithPickerAsync(null);
                    await Eventually(() => playout.ExportDialogForProbe is { Dialog.IsLoaded: true }, "The narrow export dialog did not open");
                    var exportDialog = playout.ExportDialogForProbe!; await Task.Delay(200);
                    await ReviewImageWriter.SaveAsync(exportDialog.Dialog, Path.Combine(directory, $"graphics-export-dialog-{label}.png"));
                    Require(Descendants(exportDialog.Dialog).OfType<ScrollViewer>().First().ScrollableWidth < 2, $"The export dialog scrolls sideways at {label}");
                    exportDialog.Dialog.Hide(); await exportTask;
                }
                appWindow.MoveAndResize(new Windows.Graphics.RectInt32(-20000, -20000, 1920, 1080)); await Task.Delay(300); page.UpdateLayout();
                checks.Add("import-and-export-dialogs-fit-1280x720-and-the-minimum-width: both dialogs lay out at a 1280x720 window and at a 480x700 window with no sideways scrolling");
            }

            Require(ListFolder(real) == realBefore, "The show file checks changed the real graphics folder " + real);
            checks.Add("show-file-probe-never-touches-the-real-graphics-folder: the owner's %LOCALAPPDATA%\\CoreVideoPro\\graphics listing is identical before and after every export and import in the probe");
        }
        finally
        {
            studio.GraphicsActionObserverForProbe = null;
            await library.SaveDesignsAsync(originalDesigns, "Probe designs restored.");
            await library.SavePlaylistAsync(originalRows, originalLayouts, tileNamesMigrated: originalFlag, sceneTieOfferDismissed: originalDismissed);
            await Task.Delay(100); playout.Refresh(); page.UpdateLayout();
        }
    }

    /// <summary>The export summary with feed addresses. It runs at the end of the data checks, which already saved two feeds (a credentialed pull feed and a push
    /// feed) with staged data in the isolated document, so no feed is added or leaked here.</summary>
    private static async Task CheckShowFileFeedsAsync(OverlaysPage page, StudioViewModel studio, GraphicsPlayoutControl playout, List<string> checks, string directory)
    {
        var library = studio.GraphicsLibrary;
        var originalRows = library.Document.Playlist.ToArray(); var originalLayouts = library.Document.ShotLayouts.ToArray();
        var originalFlag = library.Document.TileNamesMigrated; var originalDismissed = library.Document.SceneTieOfferDismissed;
        var work = Path.Combine(directory, "show-file-feeds-" + Guid.NewGuid().ToString("N")[..8]); Directory.CreateDirectory(work);
        var real = RealGraphicsFolder(); var realBefore = ListFolder(real);
        try
        {
            var pull = ShowRow("probe-feed-a", "Feed headline") with { DataBinding = new GraphicsDataBinding("probe-feed", "id", ["line"], null, 5, 1) };
            var push = ShowRow("probe-feed-b", "Feed ticker") with { DataBinding = new GraphicsDataBinding("probe-push", "id", ["line"], null, 5, 1) };
            Require(await library.SavePlaylistAsync([pull, push], [], tileNamesMigrated: true, sceneTieOfferDismissed: true), "The probe could not save its feed rows: " + library.Status);
            playout.Refresh(); page.UpdateLayout(); await Task.Delay(150);
            var task = playout.ExportWithPickerAsync(null);
            await Eventually(() => playout.ExportDialogForProbe is { Dialog.IsLoaded: true }, () => "The export dialog did not open: " + playout.ShowFileStatusForProbe);
            var dialog = playout.ExportDialogForProbe!;
            await Eventually(() => dialog.FeedLines.Count == 2, () => "The export summary lists " + dialog.FeedLines.Count + " feeds");
            await Task.Delay(250);
            var lines = dialog.FeedLines;
            Require(lines.Contains("Probe HTTPS feed: https://example.com/fixture") && lines.Contains("Probe WebSocket feed: wss://example.com/fixture"), "The summary does not list every feed address in full: " + string.Join(" | ", lines));
            var boxes = dialog.FeedBoxes;
            Require(boxes.Count == 2 && boxes.All(b => b.IsChecked != true), "An address with no secret in it should default to included (the secret rule itself is unit-tested)");
            Require(dialog.NoteLines.Contains(GraphicsShowFileWords.AuthorizeFeedOnOtherPc("Probe HTTPS feed")), "The note that the sign-in is not included is missing: " + string.Join(" | ", dialog.NoteLines));
            // The operator can change the default: leave the HTTPS address out; its note follows.
            var pullBox = boxes[Array.FindIndex(lines.ToArray(), l => l.StartsWith("Probe HTTPS feed:", StringComparison.Ordinal))];
            pullBox.IsChecked = true;
            await Eventually(() => dialog.NoteLines.Contains(GraphicsShowFileWords.FeedAddressLeftOut("Probe HTTPS feed")), () => "The note did not follow the changed box: " + string.Join(" | ", dialog.NoteLines));
            await Task.Delay(250);
            await ReviewImageWriter.SaveAsync(dialog.Dialog, Path.Combine(directory, "graphics-export-dialog-feeds.png"));
            checks.Add("manage-export-dialog-lists-feed-addresses-with-leave-out: the export summary lists 'Probe HTTPS feed: https://example.com/fixture' and 'Probe WebSocket feed: wss://example.com/fixture' in full, each with a 'Leave out address' box (unticked by default), the sign-in note, and ticking one rewrites its note to the left-out wording");
            dialog.Dialog.Hide(); await task;
            // The written file follows the per-feed choice (the path seam carries the options the dialog built).
            var file = Path.Combine(work, "probe-feeds.cvpgraphics");
            var written = await playout.ExportToAsync(file, new GraphicsShowExportOptions("Feeds show", null, new Dictionary<string, bool> { ["probe-feed"] = true, ["probe-push"] = false }), false);
            Require(written.Ok, "The feed export failed: " + written.Message);
            var readBack = await GraphicsShowPackageReader.ReadAsync(file);
            Require(readBack.Content.Feeds.Single(f => f.Id == "probe-feed").AddressLeftOut && readBack.Content.Feeds.Single(f => f.Id == "probe-feed").Endpoint is null &&
                readBack.Content.Feeds.Single(f => f.Id == "probe-push").Endpoint == "wss://example.com/fixture", "The exported file does not follow the per-feed Leave out choice");
            Require(!File.ReadAllText(file, System.Text.Encoding.Latin1).Contains("177e7ce868d94c47af4eeb2736dd7bea", StringComparison.Ordinal), "The credential reference is in the file");
            checks.Add("export-honours-per-feed-leave-out: the file written with the HTTPS address left out and the WebSocket address included carries exactly that, and no credential reference");
            // Importing a feed this show does not have (a hand-built package, no core needed): the left-out feed is listed as address needed,
            // the one that had a sign-in asks to be authorized again.
            var remote = new GraphicsFeedDefinition("probe-remote", "Probe remote", "custom-json", "https://api.example.com/remote", "id", true, 15, 3) { CredentialReference = "0123456789abcdef0123456789abcdef" };
            var source = new GraphicsShowDocument
            {
                Playlist = [ShowRow("probe-remote-row", "Remote row") with { DataBinding = new GraphicsDataBinding("probe-remote", "id", ["a"], null, 5, 1) }],
                DataSources = [new GraphicsDataSource("probe-remote", "Probe remote", 1, DateTimeOffset.UnixEpoch, new GraphicsLocalData([new("id", "text")], [new("a", ["a"])]))],
                Feeds = [remote],
            };
            var plan = GraphicsShowExport.Select(source, new GraphicsShowExportOptions("Remote show", null, new Dictionary<string, bool> { ["probe-remote"] = true }),
                new GraphicsShowExportContext([], [], new Dictionary<string, string>(), library.EffectivePalette, "probe", DateTimeOffset.UtcNow));
            Require(plan.Refusal is null, "The hand-built feed package was refused: " + plan.Refusal);
            var remoteFile = Path.Combine(work, "probe-remote.cvpgraphics");
            await GraphicsShowPackageWriter.WriteAsync(plan, remoteFile, true);
            var open = playout.OpenImportAsync(remoteFile);
            await Eventually(() => playout.ImportDialogForProbe is { Dialog.IsLoaded: true }, () => "The feed import review did not open: " + playout.ShowFileStatusForProbe);
            var review = playout.ImportDialogForProbe!; await Task.Delay(200);
            Require(review.NoteLines.Contains("Probe remote: " + GraphicsShowFileWords.AddressNeeded + ".") && review.NoteLines.Contains(GraphicsShowFileWords.AuthorizeFeed("Probe remote")),
                "The review does not say address needed and Authorize: notes [" + string.Join(" | ", review.NoteLines) + "]");
            await ReviewImageWriter.SaveAsync(review.Dialog, Path.Combine(directory, "graphics-import-review-feed-notes.png"));
            checks.Add("import-review-feed-notes-say-address-needed-and-authorize: importing a feed whose address was left out and that had a sign-in lists 'Probe remote: address needed.' and 'Authorize Probe remote on this PC.' under Notes");
            review.Dialog.Hide(); await open;
            Require(ListFolder(real) == realBefore, "The feed checks changed the real graphics folder " + real);
        }
        finally
        {
            await library.SavePlaylistAsync(originalRows, originalLayouts, tileNamesMigrated: originalFlag, sceneTieOfferDismissed: originalDismissed);
            await Task.Delay(100); playout.Refresh(); page.UpdateLayout();
        }
    }

    private static IEnumerable<DependencyObject> Ancestors(DependencyObject node)
    {
        for (var current = node; current is not null; current = VisualTreeHelper.GetParent(current)) yield return current;
    }
}
