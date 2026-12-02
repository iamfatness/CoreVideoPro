using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Shapes;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>The words the key preview shows in place of a picture. Only measured facts: the core says it cannot (<c>unsupported</c>), the
/// strip says nothing is on Program, or no texture has arrived yet.</summary>
internal static class GraphicsKeyPreviewWords
{
    internal const string Unsupported = "Live key preview is not available on this computer.";
    internal const string Starting = "Starting the key preview…";
    internal const string NothingOnAir = "Nothing on air";

    internal static string Message(string? state, bool hasPicture, bool nothingOnAir) =>
        state == "unsupported" ? Unsupported : nothingOnAir ? NothingOnAir : !hasPicture ? Starting : "";
}

/// <summary>The rail's ON AIR section (W4 Task 4.5, Direction A): the live key picture over a checkerboard, then the existing ON AIR strip
/// (the "N on air · N cued · N armed" count, Hide all with its Ctrl+Shift+F12 confirm, and the on-air chips).
///
/// The picture is the core's own graphics-only key, drawn only while it is leased: <see cref="GraphicsKeyPreviewLease"/> renews once a second
/// while the rail is expanded, the Studio tab is showing and the window is visible, and sends <c>leaseMs:0</c> the moment any of that stops. The
/// surface exists only while the core has a texture to show, so a stopped lease leaves no swap chain behind. A key preview that is not available
/// says so in words; it never shows a stale or invented picture. Detaches on <c>Studio = null</c> (winui-crash-class-0xc000027b.md).</summary>
public sealed class GraphicsRailOnAir : UserControl
{
    public static readonly DependencyProperty StudioProperty = DependencyProperty.Register(nameof(Studio), typeof(StudioViewModel),
        typeof(GraphicsRailOnAir), new PropertyMetadata(null, (d, e) => ((GraphicsRailOnAir)d).OnStudioChanged(e.NewValue)));
    public StudioViewModel? Studio { get => (StudioViewModel?)GetValue(StudioProperty); set => SetValue(StudioProperty, value); }

    internal const string AutomationId = "RailKeyPreview";

    private readonly GraphicsOnAirStripControl _strip = new();
    private readonly AspectGrid _frame = new() { CornerRadius = new CornerRadius(6), Background = new SolidColorBrush(Windows.UI.Color.FromArgb(255, 0x14, 0x17, 0x19)) };
    private readonly Grid _pictureSlot = new();
    private readonly TextBlock _words = new() { FontSize = 10, TextWrapping = TextWrapping.Wrap, TextAlignment = TextAlignment.Center, HorizontalAlignment = HorizontalAlignment.Center,
        VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(6, 0, 6, 0), Foreground = StudioBrushes.Text, IsHitTestVisible = false };
    private readonly Border _wordsPlate = new() { HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center, CornerRadius = new CornerRadius(6),
        Padding = new Thickness(0, 3, 0, 3), Margin = new Thickness(4, 22, 4, 4), Background = new SolidColorBrush(Windows.UI.Color.FromArgb(0xB0, 0, 0, 0)), IsHitTestVisible = false, Visibility = Visibility.Collapsed };
    private StudioViewModel? _attached;
    private GraphicsKeyPreviewLease? _lease;
    private VideoSurfaceHost? _host;
    private string _shownKey = "";
    private XamlRoot? _observedRoot;
    private bool _wasActive;

    public GraphicsRailOnAir()
    {
        _frame.Children.Add(Checkerboard());
        _frame.Children.Add(_pictureSlot);
        _frame.Children.Add(Corner());
        _wordsPlate.Child = _words;
        _frame.Children.Add(_wordsPlate);
        _frame.BorderBrush = StudioBrushes.Border; _frame.BorderThickness = new Thickness(1);
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetAutomationId(_frame, AutomationId);
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(_frame, "Live key preview");
        // Fold ruling (fix round 0b): the preview is a 16:9 box capped at 96 px tall at the left of the ON AIR body, the pills to its right.
        _strip.SetLead(_frame);
        Content = _strip;
        Loaded += (_, _) => Attach(); Unloaded += (_, _) => Detach();
    }

    /// <summary>The strip's status and Edit text requests reach the rail through this control.</summary>
    internal event Action<string>? StatusReported { add => _strip.StatusReported += value; remove => _strip.StatusReported -= value; }
    internal event Action<string>? EditTextRequested { add => _strip.EditTextRequested += value; remove => _strip.EditTextRequested -= value; }
    internal bool TickRunningForProbe => _strip.TickRunningForProbe;
    internal bool IsAttachedForProbe => _attached is not null || _strip.IsAttachedForProbe;
    internal bool LeaseRunningForProbe => _lease?.Running == true;
    internal bool PictureShownForProbe => _host is not null;
    internal string WordsForProbe => _wordsPlate.Visibility == Visibility.Visible ? _words.Text : "";

    /// <summary>Sixteen by nine light and dark cells: the key's clear parts show this, so a graphic with soft edges reads as a graphic.</summary>
    private static Grid Checkerboard()
    {
        var grid = new Grid { IsHitTestVisible = false, Background = new SolidColorBrush(Windows.UI.Color.FromArgb(255, 0x1B, 0x1E, 0x20)) };
        for (var c = 0; c < 16; c++) grid.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        for (var r = 0; r < 9; r++) grid.RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) });
        var light = new SolidColorBrush(Windows.UI.Color.FromArgb(255, 0x26, 0x2A, 0x2D));
        for (var r = 0; r < 9; r++)
            for (var c = 0; c < 16; c++)
                if ((r + c) % 2 == 0) { var cell = new Rectangle { Fill = light }; Grid.SetRow(cell, r); Grid.SetColumn(cell, c); grid.Children.Add(cell); }
        return grid;
    }

    /// <summary>The "KEY · PGM" corner label (Direction A): this is the graphics key of Program, not a picture of Program.</summary>
    private static Border Corner() => new()
    {
        HorizontalAlignment = HorizontalAlignment.Left, VerticalAlignment = VerticalAlignment.Top, Margin = new Thickness(5), Padding = new Thickness(5, 1, 5, 1),
        CornerRadius = new CornerRadius(4), Background = new SolidColorBrush(Windows.UI.Color.FromArgb(0xC0, 0, 0, 0)), IsHitTestVisible = false,
        Child = new TextBlock { Text = "KEY · PGM", FontSize = 9, CharacterSpacing = 120, FontFamily = StudioBrushes.Mono, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.AirText }
    };

    // ---- lifecycle ------------------------------------------------------------------------
    private void OnStudioChanged(object? studio) { if (studio is null) Detach(); else Attach(); }

    private void Attach()
    {
        if (Studio is null || !IsLoaded || ReferenceEquals(_attached, Studio)) return;
        Detach();
        _attached = Studio;
        _strip.Studio = _attached;
        _attached.PropertyChanged += OnStudioProperty;
        _attached.GraphicsKeyPreviewChanged += OnKeyPreviewChanged;
        _observedRoot = XamlRoot;
        if (_observedRoot is not null) _observedRoot.Changed += OnRootChanged;
        _lease = new GraphicsKeyPreviewLease(_attached.SendGraphicsKeyPreviewLeaseAsync, log: LaunchLog.Write);
        Evaluate();
    }

    private void Detach()
    {
        // The zero is queued first (the lease is not active without a Studio), then the lease and every handler go.
        _lease?.Update(default);
        _lease?.Dispose(); _lease = null;
        if (_wasActive) _attached?.GraphicsKeyPreviewLeaseStopped();
        _wasActive = false;
        if (_observedRoot is not null) _observedRoot.Changed -= OnRootChanged;
        _observedRoot = null;
        if (_attached is not null)
        {
            _attached.PropertyChanged -= OnStudioProperty;
            _attached.GraphicsKeyPreviewChanged -= OnKeyPreviewChanged;
        }
        _attached = null;
        _strip.Studio = null;
        RemovePicture();
        _words.Text = ""; _wordsPlate.Visibility = Visibility.Collapsed;
    }

    private void OnStudioProperty(object? sender, System.ComponentModel.PropertyChangedEventArgs e)
    {
        // The strip signature carries the core epoch, so a respawned core arrives as a GraphicsStrip change.
        if (e.PropertyName is nameof(StudioViewModel.ShowGraphicsPanel) or nameof(StudioViewModel.IsStudioTab) or nameof(StudioViewModel.GraphicsStrip)) Evaluate();
    }

    private void OnKeyPreviewChanged() => Evaluate();
    private void OnRootChanged(XamlRoot sender, XamlRootChangedEventArgs args) => Evaluate();

    /// <summary>Whether the picture can be seen. All four must hold; the lease and the surface follow.</summary>
    private void Evaluate()
    {
        if (_attached is not { } studio) return;
        // Minimize: XamlRoot.IsHostVisible goes false and XamlRoot.Changed fires, the same pair VideoSurfaceHost already gates its CPU preview on.
        var conditions = new GraphicsKeyPreviewConditions(true, studio.ShowGraphicsPanel, studio.IsStudioTab, IsLoaded && XamlRoot?.IsHostVisible == true);
        _lease?.CoreEpochChanged(studio.GraphicsCoreEpoch);
        _lease?.Update(conditions);
        if (!conditions.Active && _wasActive) studio.GraphicsKeyPreviewLeaseStopped(); // the exporter is retired: its handle is dead
        _wasActive = conditions.Active;
        RefreshPicture(studio, conditions.Active);
    }

    private void RefreshPicture(StudioViewModel studio, bool active)
    {
        var state = studio.GraphicsKeyPreviewState;
        var texture = studio.GraphicsKeyPreviewTexture;
        if (!active || state == "unsupported" || texture is not { IsValid: true }) RemovePicture();
        else ShowPicture(texture);
        var strip = studio.GraphicsStrip;
        var words = GraphicsKeyPreviewWords.Message(state, _host is not null, strip.OnProgram.Count + strip.Held.Count == 0);
        if (_words.Text != words) _words.Text = words;
        var want = words.Length == 0 ? Visibility.Collapsed : Visibility.Visible;
        if (_wordsPlate.Visibility != want) _wordsPlate.Visibility = want;
    }

    private void ShowPicture(GraphicsKeyPreviewSharedTexture texture)
    {
        var key = $"graphics-key-preview:{texture.Epoch}";
        var signature = $"{key}:{texture.Texture.SharedHandleHex}:{texture.Texture.Width}x{texture.Texture.Height}";
        if (_host is not null && signature == _shownKey) return; // a state refresh never rebinds a live picture
        var handle = new SharedTextureHandle
        {
            NtHandle = CoreProtocolParser.ParseSharedHandleHex(texture.Texture.SharedHandleHex),
            Width = texture.Texture.Width, Height = texture.Texture.Height, Format = texture.Texture.Format, FrameNumber = texture.Texture.FrameNumber
        };
        if (!handle.IsValid) { RemovePicture(); return; }
        if (_host is null)
        {
            _host = new VideoSurfaceHost { IsHitTestVisible = false };
            _host.UseTransparentBackdrop();
            _pictureSlot.Children.Add(_host);
        }
        // No words of the host's own: its placeholder would flash "Waiting for frames" over the checkerboard.
        _host.SurfaceState = (VideoSurfaceState.Waiting(VideoSurfaceKind.Preview, key, "") with { StatusLine = "", DetailLine = "" }).WithSharedHandle(handle);
        _shownKey = signature;
    }

    private void RemovePicture()
    {
        if (_host is null) return;
        _pictureSlot.Children.Remove(_host);
        _host = null; _shownKey = "";
    }
}

/// <summary>A grid that is always 16:9, at most <see cref="MaxHeight16x9"/> tall (fold ruling, fix round 0b): the key preview keeps its box in
/// every state, never a strip, and never takes the rail's height.</summary>
internal sealed class AspectGrid : Grid
{
    public const double MaxHeight16x9 = 96;
    protected override Windows.Foundation.Size MeasureOverride(Windows.Foundation.Size available)
    {
        var width = Math.Min(double.IsFinite(available.Width) && available.Width > 0 ? available.Width : 320, MaxHeight16x9 * 16 / 9);
        var size = new Windows.Foundation.Size(width, width * 9 / 16);
        base.MeasureOverride(size);
        return size;
    }
}
