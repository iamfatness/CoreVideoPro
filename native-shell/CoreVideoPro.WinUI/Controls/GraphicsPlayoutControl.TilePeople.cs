using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.Views;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>P4 Task 9: a Tile names row's people list, in the rail and in Manage. Every routed person is listed, honestly: the name and where it
/// came from ("from Sources" / "from Zoom"), a chip per junk flag, the core's tile state ("tile too small" / "not in this scene", nothing when
/// the plate is shown), and the reason a person has no plate (no name, video off, no room, tile name hidden). Each has Fix name… and Hide /
/// Show tile name. Rows are keyed by source id and written in place: a snapshot tick never rebuilds the list (operator-stutter rule,
/// winui-crash-class-0xc000027b.md), and focus on a button survives a refresh.</summary>
public sealed partial class GraphicsPlayoutControl
{
    internal sealed class PersonView
    {
        public required string SourceId { get; init; }
        public required Border Panel { get; init; }
        public required TextBlock Name { get; init; }
        public required TextBlock Origin { get; init; }
        public required StackPanel Flags { get; init; }
        public required TextBlock State { get; init; }
        public required Button Fix { get; init; }
        public required Button Hide { get; init; }
        public string Signature { get; set; } = "";
    }

    internal sealed class TilePeopleView
    {
        public required Expander Expander { get; init; }
        public required TextBlock Summary { get; init; }
        public required StackPanel List { get; init; }
        public required TextBlock Empty { get; init; }
        public Dictionary<string, PersonView> Persons { get; } = new(StringComparer.Ordinal);
        public string Signature { get; set; } = "";
    }

    /// <summary>Whether the people expander is open: it survives a card rebuild and a mode change (per control, not per card).</summary>
    private bool _tilePeopleExpanded;
    /// <summary>Probe seams: the people list of a row and its expander.</summary>
    internal TilePeopleView? TilePeopleForProbe(string rowId) => _rowViews.TryGetValue(rowId, out var view) ? view.People : null;
    internal void ExpandTilePeopleForProbe(string rowId, bool expanded) { if (TilePeopleForProbe(rowId) is { } people) { _tilePeopleExpanded = expanded; people.Expander.IsExpanded = expanded; } }

    private FrameworkElement TilePeopleExpander(RowView view, GraphicsPlaylistRow row)
    {
        // The header wraps (two lines at the rail's minimum width) rather than cutting "1 no name" off.
        var summary = new TextBlock { Text = "People", FontSize = 12, Foreground = StudioBrushes.Text, TextWrapping = TextWrapping.Wrap, VerticalAlignment = VerticalAlignment.Center };
        var list = new StackPanel { Spacing = 6, Padding = new Thickness(0, 4, 0, 0) };
        var empty = new TextBlock { Text = "Nobody is routed yet. Assign a person to a Show Input and they appear here.", FontSize = 11, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap };
        var body = new StackPanel { Spacing = 6 }; body.Children.Add(empty); body.Children.Add(list);
        var expander = new Expander
        {
            Tag = "tile-names-people", Header = summary, Content = body, IsExpanded = _tilePeopleExpanded,
            HorizontalAlignment = HorizontalAlignment.Stretch, HorizontalContentAlignment = HorizontalAlignment.Stretch,
            Margin = new Thickness(0), Padding = new Thickness(8, 6, 8, 8),
        };
        AutomationProperties.SetName(expander, "People on " + row.Name);
        expander.Expanding += (_, _) => _tilePeopleExpanded = true;
        expander.Collapsed += (_, _) => _tilePeopleExpanded = false;
        var people = new TilePeopleView { Expander = expander, Summary = summary, List = list, Empty = empty };
        view.People = people; view.Focusables["tile-people"] = expander;
        return expander;
    }

    /// <summary>Writes the people into the existing list: a person who joined is inserted, one who left is removed, the rest are rewritten
    /// only where their words changed. Cheap on a refresh that changed nothing (one string compare).</summary>
    private void SyncTilePeople(RowView view, GraphicsPlaylistRow row, GraphicsPlayoutService playout)
    {
        if (view.People is not { } people) return;
        var list = playout.TilePeople(row.Id);
        var signature = string.Join('\u001e', list.Select(p => p.Signature));
        if (signature == people.Signature) return;
        people.Signature = signature;
        // Header: how many people, and what needs the operator.
        var flagged = list.Count(p => p.Flags.Count > 0); var noName = list.Count(p => !p.HasName);
        var header = "People · " + list.Count + (flagged > 0 ? $" · {flagged} flagged" : "") + (noName > 0 ? $" · {noName} no name" : "");
        if (people.Summary.Text != header) people.Summary.Text = header;
        people.Summary.Foreground = flagged + noName > 0 ? StudioBrushes.Pending : StudioBrushes.Text;
        var emptyWanted = list.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        if (people.Empty.Visibility != emptyWanted) people.Empty.Visibility = emptyWanted;

        var keep = list.Select(p => p.SourceId).ToHashSet(StringComparer.Ordinal);
        foreach (var gone in people.Persons.Keys.Where(id => !keep.Contains(id)).ToArray())
        {
            var removed = people.Persons[gone]; people.Persons.Remove(gone); people.List.Children.Remove(removed.Panel);
            view.Focusables.Remove("tile-fix:" + gone); view.Focusables.Remove("tile-hide:" + gone);
        }
        var focused = XamlRoot is null ? null : Microsoft.UI.Xaml.Input.FocusManager.GetFocusedElement(XamlRoot) as UIElement;
        for (var index = 0; index < list.Count; index++)
        {
            var person = list[index];
            if (!people.Persons.TryGetValue(person.SourceId, out var personView))
            {
                personView = BuildPerson(view, row, person); people.Persons[person.SourceId] = personView;
                view.Focusables["tile-fix:" + person.SourceId] = personView.Fix; view.Focusables["tile-hide:" + person.SourceId] = personView.Hide;
                people.List.Children.Insert(Math.Min(index, people.List.Children.Count), personView.Panel);
            }
            else
            {
                var at = people.List.Children.IndexOf(personView.Panel);
                if (at != index) people.List.Children.Move((uint)at, (uint)Math.Min(index, people.List.Children.Count - 1));
            }
            WritePerson(personView, person);
        }
        // A button that held focus and lost it to a reorder gets it back (focus survives a refresh).
        if (focused is not null && focused.FocusState == FocusState.Unfocused && people.Persons.Values.Any(p => ReferenceEquals(p.Fix, focused) || ReferenceEquals(p.Hide, focused)))
            focused.Focus(FocusState.Programmatic);
    }

    private PersonView BuildPerson(RowView view, GraphicsPlaylistRow row, GraphicsTilePerson person)
    {
        var sourceId = person.SourceId; var rowId = row.Id;
        var name = new TextBlock { FontSize = 12, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text, TextTrimming = TextTrimming.CharacterEllipsis, VerticalAlignment = VerticalAlignment.Center };
        var origin = new TextBlock { FontSize = 10, Foreground = StudioBrushes.Muted, VerticalAlignment = VerticalAlignment.Center, TextTrimming = TextTrimming.CharacterEllipsis };
        var line = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 }; line.Children.Add(name); line.Children.Add(origin);
        var flags = new StackPanel { Spacing = 3, HorizontalAlignment = HorizontalAlignment.Left };
        var state = new TextBlock { FontSize = 11, TextWrapping = TextWrapping.Wrap };
        var fix = StudioBrushes.ChipButton(GraphicsOperateWords.FixName); fix.Tag = "tile-fix";
        var hide = StudioBrushes.ChipButton(GraphicsOperateWords.HideTileName); hide.Tag = "tile-hide";
        fix.Click += (_, _) => _ = ContextMenuDispatcher.RunGuardedAsync(async () =>
        {
            if (_attached is not { } studio) return;
            await TileNameFix.AskAsync(studio, XamlRoot, sourceId, studio.TileNameCurrent(sourceId));
            Refresh();
        }, text => _status.Text = text);
        hide.Click += (_, _) => _ = ContextMenuDispatcher.RunGuardedAsync(async () =>
        {
            if (_attached is not { } studio) return;
            // The label the operator saw is not trusted: read whether this person is hidden now, then flip it.
            var hidden = studio.GraphicsPlayout.TilePeople(rowId).FirstOrDefault(p => p.SourceId == sourceId)?.Hidden == true;
            await Invoke(SourceMenuBuilder.TileNamePerson, rowId, sourceId, hidden);
        }, text => _status.Text = text);
        var buttons = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6 }; buttons.Children.Add(fix); buttons.Children.Add(hide);
        var stack = new StackPanel { Spacing = 3 };
        stack.Children.Add(line); stack.Children.Add(flags); stack.Children.Add(state); stack.Children.Add(buttons);
        var panel = new Border { Tag = "tile-person:" + sourceId, Child = stack, Padding = new Thickness(8, 6, 8, 6), CornerRadius = new CornerRadius(6), Background = StudioBrushes.Field };
        return new PersonView { SourceId = sourceId, Panel = panel, Name = name, Origin = origin, Flags = flags, State = state, Fix = fix, Hide = hide };
    }

    /// <summary>Writes one person's words into the existing elements, only where they differ.</summary>
    private static void WritePerson(PersonView view, GraphicsTilePerson person)
    {
        if (view.Signature == person.Signature) return;
        view.Signature = person.Signature;
        Set(view.Name, person.Display);
        view.Name.Foreground = person.HasName ? StudioBrushes.Text : StudioBrushes.Muted;
        Set(view.Origin, person.OriginText);
        view.Origin.Visibility = person.OriginText.Length == 0 ? Visibility.Collapsed : Visibility.Visible;
        // One chip per junk flag: amber text on the field colour (well above 4.5:1), the words, never colour alone.
        var texts = person.FlagTexts;
        while (view.Flags.Children.Count > texts.Count) view.Flags.Children.RemoveAt(view.Flags.Children.Count - 1);
        for (var i = 0; i < texts.Count; i++)
        {
            if (i < view.Flags.Children.Count) { var chip = (TextBlock)((Border)view.Flags.Children[i]).Child; if (chip.Text != texts[i]) chip.Text = texts[i]; }
            else view.Flags.Children.Add(FlagChip(texts[i]));
        }
        view.Flags.Visibility = texts.Count == 0 ? Visibility.Collapsed : Visibility.Visible;
        // The tile state ("tile too small", "not in this scene") and the reason a person has no plate share one line.
        // A title waiting for the next Show (review fix round 2) is amber like a reason: it is not on air yet.
        var why = person.ReasonText.Length > 0 ? person.ReasonText : person.PendingText.Length > 0 ? person.PendingText : person.TileStateText;
        Set(view.State, why);
        view.State.Foreground = person.ReasonText.Length > 0 && person.Reason != "hidden" || person.ReasonText.Length == 0 && person.PendingText.Length > 0 ? StudioBrushes.Pending : StudioBrushes.Muted;
        view.State.Visibility = why.Length == 0 ? Visibility.Collapsed : Visibility.Visible;
        // Fix name… always; Hide / Show tile name only for a person who has a name (or is hidden, so it can be shown again).
        var hideText = person.Hidden ? GraphicsOperateWords.ShowTileName : GraphicsOperateWords.HideTileName;
        if (view.Hide.Content as string != hideText) view.Hide.Content = hideText;
        view.Hide.Visibility = person.HasName || person.Hidden ? Visibility.Visible : Visibility.Collapsed;
        AutomationProperties.SetName(view.Fix, GraphicsOperateWords.FixName.TrimEnd('…') + " for " + person.Display);
        AutomationProperties.SetName(view.Hide, hideText + " for " + person.Display);
        ToolTipService.SetToolTip(view.Fix, "Type the name this person's tile name plate shows. It is saved as their Sources name; a plate on air takes it with Update.");
        ToolTipService.SetToolTip(view.Hide, person.Hidden ? "Show this person's tile name again." : "Take this person's tile name off; the others stay.");
        ToolTipService.SetToolTip(view.Panel, person.SourceId);
    }

    private static void Set(TextBlock block, string text) { if (block.Text != text) block.Text = text; }

    private static Border FlagChip(string text) => new()
    {
        Background = StudioBrushes.SurfaceRaised, BorderBrush = StudioBrushes.Pending, BorderThickness = new Thickness(1), CornerRadius = new CornerRadius(4),
        Padding = new Thickness(6, 1, 6, 1), HorizontalAlignment = HorizontalAlignment.Left,
        Child = new TextBlock { Text = text, FontSize = 10, Foreground = StudioBrushes.Pending, TextTrimming = TextTrimming.CharacterEllipsis },
    };
}
