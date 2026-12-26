using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Views;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>P6 Task 15: one sweep over every context-menu builder and every context permutation. Each menu, after the renderer's
/// access-key pass, has a unique access key on every non-separator item of every level; no item has a Program-changing action
/// without saying so (video, graphics and audio); every disabled item says why; every enabled Remove confirms.</summary>
public sealed class ContextMenuSweepTests
{
    private static readonly bool[] Bools = [false, true];
    private static GraphicsPlaylistRow Row(string kind) => new() { Id = "r", Kind = kind, Name = "Row", TemplateId = "lower-third", TemplateVersion = 1 };

    internal static IEnumerable<(string Name, IReadOnlyList<GraphicsMenuItem> Items)> AllMenus()
    {
        foreach (var kind in new[] { GraphicsPlaylistRow.Title, GraphicsPlaylistRow.Guest, GraphicsPlaylistRow.Caption })
        foreach (var onProgram in Bools) foreach (var onPreview in Bools) foreach (var dirty in Bools) foreach (var design in new string?[] { null, "d1" })
            yield return ($"row/{kind}/pgm={onProgram}/pvw={onPreview}/dirty={dirty}/design={design}", GraphicsRowMenuBuilder.BuildItems(Row(kind), onProgram, onPreview, dirty, design));
        foreach (var kind in new[] { GraphicsPlaylistRow.Title, GraphicsPlaylistRow.Caption })
        foreach (var dirty in Bools) foreach (var armed in Bools) foreach (var inRail in Bools) foreach (var design in new string?[] { null, "d1" })
        {
            yield return ($"chip/{kind}/dirty={dirty}/armed={armed}/rail={inRail}", GraphicsRowMenuBuilder.BuildChipItems(Row(kind), dirty, armed, "graphics:r", inRail, design));
            yield return ($"chip-null/dirty={dirty}/armed={armed}/rail={inRail}", GraphicsRowMenuBuilder.BuildChipItems(null, dirty, armed, "graphics:x", inRail, design));
        }

        foreach (var slot in new int?[] { null, 3 }) foreach (var assigned in Bools) foreach (var editable in Bools) foreach (var iso in Bools) foreach (var isoOn in Bools)
        foreach (var audio in new string?[] { null, "zoom:a" }) foreach (var scene in new string?[] { null, "scene-1" }) foreach (var onProgram in Bools)
        {
            var source = new SourceMenuContext("capture:c", "Camera", slot, assigned, editable, iso, isoOn, audio, scene, scene is null ? null : "route-1", onProgram);
            yield return ($"source/{slot}/{assigned}/{editable}/{iso}/{isoOn}/{audio}/{scene}/{onProgram}", SourceMenuBuilder.BuildItems(source));
            yield return ($"tile/{slot}/{assigned}/{editable}/{iso}/{isoOn}/{audio}/{scene}/{onProgram}", MultiviewTileMenuBuilder.BuildItems(source));
        }

        foreach (var onProgram in Bools) foreach (var onPreview in Bools) foreach (var refusal in new string?[] { null, "last scene" })
        foreach (var tied in new IReadOnlyList<(string, string)>?[] { null, [], [("r1", "Title")] })
        foreach (var (index, count) in new[] { (-1, 0), (0, 1), (0, 3), (1, 3), (2, 3) }) // #1610 Move up / Move down
            yield return ($"scene/{onProgram}/{onPreview}/{refusal}/{tied?.Count}/{index}of{count}", SceneMenuBuilder.BuildItems(new SceneMenuContext("s", "Scene", onProgram, onPreview, refusal, tied, Index: index, Count: count)));

        var hit = new SourceMenuContext("capture:c", "Camera", 2, true, true, true, false, "zoom:a", "s", "route-1", true);
        foreach (var program in Bools) foreach (var blackout in Bools) foreach (var canTake in Bools) foreach (var h in new SourceMenuContext?[] { null, hit })
        foreach (var onAir in new[] { 0, 2 }) foreach (var sources in new[] { 0, 2 })
        {
            var air = Enumerable.Range(0, onAir).Select(i => ($"graphics:{i}", $"Row {i}", GraphicsRowMenuBuilder.BuildChipItems(Row(GraphicsPlaylistRow.Title), i == 0, i == 1, $"graphics:{i}", false))).ToArray();
            var scene = Enumerable.Range(0, sources).Select(i => hit with { SourceId = "src" + i, Name = "Src " + i }).ToArray();
            yield return ($"monitor/{program}/{blackout}/{canTake}/{h is not null}/{onAir}/{sources}", MonitorMenuBuilder.BuildItems(new MonitorMenuContext(program, "s", blackout, canTake, air, h, scene)));
        }

        foreach (var muted in Bools) foreach (var solo in Bools)
        foreach (var buses in new (string, string, bool)[][] { [], [("master", "Master", true), ("pgm-l", "Program L", false), ("mon", "Monitor", true), ("comms", "Comms", false)] })
            yield return ($"audio/{muted}/{solo}/{buses.Length}", AudioStripMenuBuilder.BuildItems(new AudioStripMenuContext("zoom:a", muted, solo, buses)));

        foreach (var cued in Bools) foreach (var taking in Bools) foreach (var blocked in Bools)
            yield return ($"layout/{cued}/{taking}/{blocked}", ShotLayoutMenuBuilder.BuildItems(new ShotLayoutMenuContext("l", cued, taking, blocked)));

        yield return ("overlay/empty", OverlayLayerMenuBuilder.BuildItems([], [], [("Zoom", "zoom")], [("Full", "full")]));
        yield return ("overlay/full", OverlayLayerMenuBuilder.BuildItems([("Lower third page", "b1")], [("Clip", "m1")], [("Zoom", "zoom"), ("Camera", "capture")], [("Full", "full"), ("Corner", "corner")]));
    }

    internal static IEnumerable<GraphicsMenuItem> Flatten(IEnumerable<GraphicsMenuItem> items) =>
        items.SelectMany(i => new[] { i }.Concat(i.Children is null ? [] : Flatten(i.Children)));

    private static void CheckLevel(string menu, IReadOnlyList<GraphicsMenuItem> level)
    {
        var keys = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var item in level.Where(i => !i.Separator))
        {
            Assert.True(item.AccessKey is { Length: 1 }, $"{menu}: '{item.Text}' has no access key");
            Assert.True(keys.Add(item.AccessKey!), $"{menu}: access key {item.AccessKey} repeated on one level ('{item.Text}')");
            if (item.Children is { } children) CheckLevel(menu, children);
        }
    }

    [Fact]
    public void EveryBuilderEveryContextHasAccessKeysAndNoSafetyViolations()
    {
        var count = 0;
        foreach (var (name, items) in AllMenus())
        {
            count++;
            Assert.NotEmpty(items);
            CheckLevel(name, ContextMenuKeys.AssignAccessKeys(items));
            var violations = ContextMenuSafety.Violations(items).ToList();
            Assert.True(violations.Count == 0, $"{name}: Program-changing items not labelled: {string.Join(", ", violations)}");
            foreach (var item in Flatten(items).Where(i => !i.Separator))
            {
                Assert.True(item.Text.Length > 0, $"{name}: empty label");
                Assert.True(item.Enabled || item.DisabledReason is { Length: > 0 } || item.Text == OverlayLayerMenuBuilder.EmptyMediaText, $"{name}: '{item.Text}' is disabled without a reason");
                if (item.Text.StartsWith("Remove", StringComparison.Ordinal) && item.Enabled)
                    Assert.True(item.Confirm || item.ActionId is "local.remove" or "local.scene.remove" or "local.source.removeFromScene" or "graphics.layout.remove" or "local.layout.remove" or "local.overlay.remove"
                        // Remove cue (fix round 1) takes a cue off Preview; nothing is deleted and a Cue puts it back, so it does not confirm.
                        or "local.removeCue",
                        $"{name}: '{item.Text}' ({item.ActionId}) removes without a confirmation");
            }
        }
        Assert.True(count > 500, "sweep enumerated too few contexts: " + count);
    }

    [Fact]
    public void TheSweepSeesEveryProgramChangingActionTheMenusUse()
    {
        var seen = new HashSet<string>();
        foreach (var (_, items) in AllMenus())
            foreach (var item in Flatten(items).Where(i => i.ActionId is { } id && ContextMenuSafety.ProgramChangingIds.Contains(id)))
                seen.Add(item.ActionId!);
        Assert.Contains("transport.take", seen);
        Assert.Contains("transport.ftb.toggle", seen);
        Assert.Contains("graphics.row.toggle", seen);
        Assert.Contains("local.scene.take", seen);
        Assert.Contains("graphics.layout.take", seen);
    }
}
