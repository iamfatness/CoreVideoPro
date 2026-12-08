using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>The Studio graphics rail's visual system (owner verdict on 1.3.0: "looks bad"; see
/// .superpowers/sdd/programme-final/rail-redesign/). One place for the rail's grid, type scale and controls so the
/// ON AIR chips, the row cards, shot layouts and EDIT read as one panel in the Studio's language (the Scenes column):
/// a 4 px grid; type at 9 (badges), 11 (secondary), 12 (controls), 13 (names) and 14 (the panel title); one filled
/// button family on the Studio's control plate; tinted fills for on air (red) and cued (green) like the Scenes cards.
/// Only the look lives here: no behaviour, wording or automation names.</summary>
internal static class GraphicsRailLook
{
    /// <summary>Rail panel padding and the gap between its sections.</summary>
    public const double PanelPadding = 12, SectionGap = 20, HeaderGap = 8, CardGap = 6;
    /// <summary>Row card grid: one 64x36 picture tile (thumbnail, F-key tag in its top-left corner, tally dot top-right), the
    /// text column, then the buttons. Sub-lines of text (hint, refusal, notes) start at <see cref="TextInset"/>, under the name;
    /// grouped controls (guest lines, countdown, Q&amp;A) start at <see cref="GroupInset"/>, under the tile, so they keep the width
    /// they need at the 300 px minimum. The F-key rides on the tile (as vMix numbers its inputs) because a separate key column
    /// left the name about 30 px wide at 300 px.</summary>
    public const double HeadSpacing = 10, CardPadX = 10, CardPadY = 8;
    public const double GroupInset = 0;
    public const double TextInset = GraphicsPlayoutControl.ThumbWidth + HeadSpacing;
    public const double ControlHeight = 26, CardRadius = 8, ControlRadius = 6;
    public const double NameSize = 13, SecondarySize = 11, ControlSize = 12, BadgeSize = 9;

    /// <summary>The picture tile (Direction A): radius 8, a 2 px tally border, a name strip at 12 px (name) over 11 px (state).</summary>
    public const double TileRadius = 8, TileTallyThickness = 2, TileNameSize = 12, TileStateSize = 11;

    /// <summary>The tile's border colour: red on air, green cued, amber while armed or held (up, waiting), the hairline otherwise.
    /// Changed (amber Update) never recolours the border: on air stays red and the Update button carries the amber.</summary>
    public static Brush TallyBorder(CoreVideoPro.MediaCore.Services.GraphicsTileTallyKind kind) => kind switch
    {
        CoreVideoPro.MediaCore.Services.GraphicsTileTallyKind.OnAir => StudioBrushes.Air,
        CoreVideoPro.MediaCore.Services.GraphicsTileTallyKind.Cued => StudioBrushes.Preview,
        CoreVideoPro.MediaCore.Services.GraphicsTileTallyKind.Armed or CoreVideoPro.MediaCore.Services.GraphicsTileTallyKind.Held => StudioBrushes.Pending,
        _ => StudioBrushes.Border,
    };

    /// <summary>One rail section below ON AIR (W4): a hairline on top, then the section's header and body.</summary>
    public static Border Section(UIElement body) => new()
    {
        BorderBrush = StudioBrushes.Border, BorderThickness = new Thickness(0, 1, 0, 0), Padding = new Thickness(0, SectionGap - 6, 0, 0), Child = body,
    };

    /// <summary>A section header line (W4, mockup Direction A): the mono header the probe reads (Tag "section-header"), a muted note beside it
    /// ("follows Program", "stays up") and optional actions on the right.</summary>
    public static Grid SectionHeader(string title, string note, params UIElement[] actions)
    {
        var line = new Grid { ColumnSpacing = 8, MinHeight = 22 };
        line.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        line.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        line.Children.Add(GraphicsOnAirStripControl.SectionHeader(title, StudioBrushes.Muted));
        if (note.Length > 0)
        {
            var text = new TextBlock { Text = note, FontSize = SecondarySize, Foreground = StudioBrushes.Muted, VerticalAlignment = VerticalAlignment.Center, TextTrimming = TextTrimming.CharacterEllipsis, Tag = "section-note" };
            Grid.SetColumn(text, 1); line.Children.Add(text);
        }
        for (var i = 0; i < actions.Length; i++)
        {
            line.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
            Grid.SetColumn((FrameworkElement)actions[i], 2 + i); line.Children.Add(actions[i]);
        }
        return line;
    }

    /// <summary>The rail's one button: a filled Studio control plate with a hairline, 26 px tall.</summary>
    public static Button Button(string label) => Restyle(new Button { Content = label });

    /// <summary>A square glyph button (✕ Remove cue) on the same plate.</summary>
    public static Button IconButton(string glyph)
    {
        var button = Restyle(new Button { Content = glyph });
        button.Width = ControlHeight; button.Padding = new Thickness(0); button.FontSize = 11;
        return button;
    }

    /// <summary>Disabled rail buttons stay readable (3:1 or better): the theme's disabled text and fill are replaced with a mid grey on the control plate.</summary>
    private static Brush DisabledText => new SolidColorBrush(Windows.UI.Color.FromArgb(255, 0x8A, 0x94, 0x9C));

    /// <summary>The rail's switch: the tally red when on (no theme blue anywhere in the rail), the hairline track when off.</summary>
    public static ToggleSwitch TallySwitch(ToggleSwitch toggle)
    {
        var red = StudioBrushes.Air;
        foreach (var key in new[] { "ToggleSwitchFillOn", "ToggleSwitchFillOnPointerOver", "ToggleSwitchFillOnPressed", "ToggleSwitchStrokeOn", "ToggleSwitchStrokeOnPointerOver", "ToggleSwitchStrokeOnPressed" })
            toggle.Resources[key] = red;
        var knob = new SolidColorBrush(Microsoft.UI.Colors.White);
        foreach (var key in new[] { "ToggleSwitchKnobFillOn", "ToggleSwitchKnobFillOnPointerOver", "ToggleSwitchKnobFillOnPressed" }) toggle.Resources[key] = knob;
        return toggle;
    }

    /// <summary>Gives an existing button the rail's look (it keeps its content, handlers and names).</summary>
    public static Button Restyle(Button button)
    {
        button.Resources["ButtonForegroundDisabled"] = DisabledText;
        button.Resources["ButtonBackgroundDisabled"] = StudioBrushes.ControlFill;
        button.Resources["ButtonBorderBrushDisabled"] = StudioBrushes.Border;
        button.FontSize = ControlSize; button.FontWeight = Microsoft.UI.Text.FontWeights.SemiBold;
        button.Padding = new Thickness(10, 3, 10, 4); button.MinHeight = ControlHeight; button.MinWidth = 0;
        button.CornerRadius = new CornerRadius(ControlRadius);
        button.Background = StudioBrushes.ControlFill; button.Foreground = StudioBrushes.Text;
        button.BorderBrush = StudioBrushes.Border; button.BorderThickness = new Thickness(1);
        button.VerticalAlignment = VerticalAlignment.Center;
        return button;
    }

    /// <summary>A filled state button (amber Update): the fill carries the meaning, the text stays dark for contrast.</summary>
    public static Button Fill(Button button, Brush fill)
    {
        button.Background = fill; button.BorderThickness = new Thickness(0);
        button.Foreground = new SolidColorBrush(Windows.UI.Color.FromArgb(255, 0x1A, 0x12, 0x02));
        return button;
    }

    /// <summary>The "Changed · Update" strip's fill under a tile caption (amber tint).</summary>
    public static Brush ChangedTint => new SolidColorBrush(Windows.UI.Color.FromArgb(255, 0x2B, 0x20, 0x0A));

    private static Brush Scrim => new SolidColorBrush(Windows.UI.Color.FromArgb(0xE6, 0x0A, 0x0B, 0x0C));

    /// <summary>The row's picture tile: the 64x36 thumbnail host with the F-key tag in its top-left corner (none without a hotkey).
    /// The tally dot goes in with <see cref="AddDot"/>.</summary>
    public static Grid Tile(FrameworkElement thumbnail, string hotkey)
    {
        var tile = new Grid { Width = GraphicsPlayoutControl.ThumbWidth, Height = GraphicsPlayoutControl.ThumbHeight, VerticalAlignment = VerticalAlignment.Center };
        tile.Children.Add(thumbnail);
        // A kind label (WEB, CC, TILES) sits low in the slot, clear of the F-key tag in the corner.
        if (hotkey.Length > 0 && thumbnail is Panel host && host.Children.OfType<TextBlock>().FirstOrDefault() is { } kind)
        { kind.VerticalAlignment = VerticalAlignment.Bottom; kind.Margin = new Thickness(0, 0, 0, 5); }
        if (hotkey.Length > 0)
            tile.Children.Add(new Border
            {
                Tag = "row-hotkey", Background = Scrim, CornerRadius = new CornerRadius(4, 0, 4, 0), Padding = new Thickness(4, 1, 5, 2),
                HorizontalAlignment = HorizontalAlignment.Left, VerticalAlignment = VerticalAlignment.Top, IsHitTestVisible = false,
                Child = new TextBlock { Text = hotkey, FontSize = 10, FontFamily = StudioBrushes.Mono, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text }
            });
        return tile;
    }

    /// <summary>Puts the tally dot in the tile's top-right corner on a small dark well, so it reads on any picture.</summary>
    public static void AddDot(Grid tile, Microsoft.UI.Xaml.Shapes.Ellipse dot)
    {
        dot.HorizontalAlignment = HorizontalAlignment.Center; dot.VerticalAlignment = VerticalAlignment.Center;
        tile.Children.Add(new Border
        {
            Width = 14, Height = 14, CornerRadius = new CornerRadius(7), Background = Scrim, IsHitTestVisible = false,
            HorizontalAlignment = HorizontalAlignment.Right, VerticalAlignment = VerticalAlignment.Top, Margin = new Thickness(0, 3, 3, 0), Child = dot
        });
    }

    /// <summary>A secondary line (caption, current text, guest title): 11 px muted, one line.</summary>
    public static TextBlock Secondary(string text) => new() { Text = text, FontSize = SecondarySize, Foreground = StudioBrushes.Muted, TextTrimming = TextTrimming.CharacterEllipsis };

    private static Style? _field, _combo;
    /// <summary>EDIT's form controls in the Studio field style (the theme's StudioField; a matching ComboBox), with small muted
    /// headers. Styles, not local values: the amber "edits not on air" outline is set and cleared on top of them.</summary>
    public static void StyleForm(Panel form)
    {
        var header = Application.Current?.Resources.TryGetValue("StudioFieldHeaderTemplate", out var t) == true ? t as DataTemplate : null;
        _field ??= Application.Current?.Resources.TryGetValue("StudioField", out var s) == true ? s as Style : null;
        _combo ??= ComboStyle();
        foreach (var child in form.Children)
        {
            switch (child)
            {
                case TextBox box:
                    if (_field is not null && box.Style is null) box.Style = _field;
                    if (header is not null && box.Header is string) box.HeaderTemplate = header;
                    break;
                case ComboBox combo:
                    if (combo.Style is null) combo.Style = _combo;
                    if (header is not null && combo.Header is string) combo.HeaderTemplate = header;
                    break;
                case ToggleSwitch toggle:
                    if (header is not null && toggle.Header is string) toggle.HeaderTemplate = header;
                    break;
                case Button button when button.Content is string:
                    Restyle(button); button.MinHeight = 32;
                    break;
            }
        }
    }

    private static Style ComboStyle()
    {
        var style = new Style(typeof(ComboBox));
        style.Setters.Add(new Setter(Microsoft.UI.Xaml.Controls.Control.BackgroundProperty, StudioBrushes.Field));
        style.Setters.Add(new Setter(Microsoft.UI.Xaml.Controls.Control.ForegroundProperty, StudioBrushes.Text));
        style.Setters.Add(new Setter(Microsoft.UI.Xaml.Controls.Control.BorderBrushProperty, StudioBrushes.Border));
        style.Setters.Add(new Setter(Microsoft.UI.Xaml.Controls.Control.BorderThicknessProperty, new Thickness(1)));
        style.Setters.Add(new Setter(Microsoft.UI.Xaml.Controls.Control.CornerRadiusProperty, new CornerRadius(8)));
        style.Setters.Add(new Setter(Microsoft.UI.Xaml.Controls.Control.FontSizeProperty, 12d));
        style.Setters.Add(new Setter(Microsoft.UI.Xaml.Controls.Control.PaddingProperty, new Thickness(10, 6, 0, 7)));
        return style;
    }
}
