using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Controls;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.Views;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Services;

/// <summary>Edit round trip (2026-11-30) on the compiled builder: the operator's plain path "Edit design… on a row, change it, Save
/// changes" for the rows whose binding the builder form does not show. <c>GraphicsEditRoundTripTests</c> covers every kind x path in
/// MediaCore; this check proves the real control (LoadRow + SaveAsync) feeds those rules. No native instance is created.</summary>
internal static partial class GraphicsWorkspaceLayoutProbe
{
    private static bool VisibleInTree(Microsoft.UI.Xaml.DependencyObject? element)
    {
        for (; element is not null; element = Microsoft.UI.Xaml.Media.VisualTreeHelper.GetParent(element))
            if (element is Microsoft.UI.Xaml.UIElement { Visibility: Microsoft.UI.Xaml.Visibility.Collapsed }) return false;
        return true;
    }

    private static async Task CheckEditRoundTripAsync(OverlaysPage page, StudioViewModel studio, List<string> checks)
    {
        var advanced = studio.GraphicsDesignAdvanced;
        var before = studio.GraphicsLibrary.Document.Playlist.ToArray();
        static Dictionary<string, System.Text.Json.JsonElement> Fields(string name, string title) => new(StringComparer.Ordinal) {
            ["name"] = System.Text.Json.JsonSerializer.SerializeToElement(name), ["title"] = System.Text.Json.JsonSerializer.SerializeToElement(title) };
        var except = new GraphicsSceneTies { Mode = GraphicsSceneTies.Except, Scenes = [new GraphicsSceneTie("probe-clean", "Clean")] };
        GraphicsPlaylistRow[] rows = [
            new() { Id = "probe-qa", Kind = GraphicsPlaylistRow.Title, Name = "Q&A question", Feed = GraphicsPlaylistRow.QuestionFeed, TemplateId = "compact-solid", TemplateVersion = 1,
                Fields = Fields("What is next?", "from Ada"), Slot = GraphicsSlots.LowerThird },
            new() { Id = "probe-panel", Kind = GraphicsPlaylistRow.Title, Name = "Panelists", Hotkey = "F7", TemplateId = "compact-solid", TemplateVersion = 1, Fields = Fields("", ""),
                Variants = [new() { Id = "ada", Name = "Ada", Title = "CTO" }, new() { Id = "bo", Name = "Bo", Title = "CFO" }], SceneTies = except, Stack = true }];
        studio.GraphicsDesignAdvanced = false;
        try {
            Require(await studio.GraphicsLibrary.SavePlaylistAsync([.. before.Where(r => r.Feed is null), .. rows]), "The edit round-trip rows were not saved: " + studio.GraphicsLibrary.Status);
            var builder = Descendants(page).OfType<GraphicsBuilderControl>().Single();
            foreach (var row in rows) {
                studio.OpenGraphicInDesign(row.Id);
                var name = Descendants(builder).OfType<TextBox>().Single(box => box.Header?.ToString() == "Name in the playlist");
                await Eventually(() => name.Text == row.Name && Descendants(builder).OfType<Button>().Any(b => b.Content?.ToString() == "Save changes"), $"Edit design… on {row.Name} did not open it in the builder");
                // Review round 1: a feed row offers no names list or Names from Sources (they would be ignored) and says why; a names-list row keeps both.
                var feedNote = MediaCore.Services.GraphicsBuilder.FeedNote(row);
                var follow = Descendants(builder).OfType<ToggleSwitch>().Single(t => t.Header?.ToString() == "Names from Sources");
                var names = Descendants(builder).OfType<TextBox>().Single(t => t.Header?.ToString() == "Names list (optional)");
                Require(VisibleInTree(follow) == (feedNote is null) && VisibleInTree(names) == (feedNote is null),
                    $"{row.Name}: Names from Sources is {(VisibleInTree(follow) ? "shown" : "hidden")} and the names list is {(VisibleInTree(names) ? "shown" : "hidden")}");
                Require(feedNote is null || Descendants(builder).OfType<TextBlock>().Any(t => t.Text == feedNote && VisibleInTree(t)), $"{row.Name}: the builder does not say its text comes from the feed");
                name.Text = row.Name + " v2";
                var save = Descendants(builder).OfType<Button>().Single(b => b.Content?.ToString() == "Save changes");
                await Eventually(() => save.IsEnabled, $"Save changes stayed disabled after renaming {row.Name}");
                Invoke(save);
                await Eventually(() => studio.GraphicsLibrary.Document.Playlist.FirstOrDefault(r => r.Id == row.Id)?.Name == row.Name + " v2",
                    () => $"Save changes did not save {row.Name}: {studio.GraphicsLibrary.Status}");
                var saved = studio.GraphicsLibrary.Document.Playlist.Single(r => r.Id == row.Id);
                Require(saved.Kind == row.Kind && saved.Feed == row.Feed && saved.Slot == row.Slot && saved.Stack == row.Stack && saved.Hotkey == row.Hotkey &&
                    Equals(saved.SceneTies?.Mode, row.SceneTies?.Mode) && saved.Variants.Select(v => v.Id + v.Name + v.Title).SequenceEqual(row.Variants.Select(v => v.Id + v.Name + v.Title)),
                    $"Save changes on {row.Name} changed what the row is: kind {saved.Kind}, feed {saved.Feed ?? "none"}, slot {saved.Slot ?? "auto"}, stack {saved.Stack}, " +
                    $"ties {saved.SceneTies?.Mode ?? "none"}, names {saved.Variants.Count}");
            }
            Require(studio.GraphicsWorkspace.State?.Instances.Count == 0, "The edit round-trip check created native instances.");
            checks.Add("edit-round-trip: Edit design… then Save changes in the compiled builder keeps the Q&A question row's feed and slot, and a names-list row's names, Stack and All-except ties (kind and id unchanged); the Q&A row hides Names from Sources and the names list and says its text comes from the Q&A question feed");
        } finally {
            await studio.GraphicsLibrary.SavePlaylistAsync(before);
            if (Descendants(page).OfType<GraphicsBuilderControl>().Single() is var b && Descendants(b).OfType<Button>().FirstOrDefault(x => x.Content?.ToString() == "New graphic") is { } fresh) Invoke(fresh);
            studio.GraphicsDesignAdvanced = advanced;
        }
    }
}
