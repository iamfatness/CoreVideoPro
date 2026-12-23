using CoreVideoPro.WinUI.Services;
using Microsoft.UI;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>
/// A QR code of <see cref="Payload"/> (the sign-in panel's <c>verification_uri_complete</c>, Task 10): dark modules on a white plate
/// with the standard four-module quiet zone, whole-DIP modules (at least 4) so the edges stay sharp, about 164 px across for the
/// activate link. Drawn as one vector path of row runs, rebuilt only when the payload changes. Empty payload: nothing drawn.
/// The payload embeds the user code; it is drawn, never logged.
/// </summary>
public sealed partial class QrCodeView : UserControl
{
    /// <summary>The plate's target side in DIPs, quiet zone included; the module size is the largest whole DIP that fits.</summary>
    public const double TargetSize = 168;

    public const int QuietZone = 4;

    public static readonly DependencyProperty PayloadProperty = DependencyProperty.Register(
        nameof(Payload), typeof(string), typeof(QrCodeView), new PropertyMetadata("", (d, _) => ((QrCodeView)d).Render()));

    public QrCodeView()
    {
        IsTabStop = false;
        UseLayoutRounding = true;
        AutomationProperties.SetName(this, "Sign-in QR code");
    }

    public string Payload
    {
        get => (string)GetValue(PayloadProperty);
        set => SetValue(PayloadProperty, value);
    }

    /// <summary>The symbol drawn now (null when empty), for the layout probe.</summary>
    internal QrCode? Symbol { get; private set; }

    /// <summary>Module size in DIPs, for the layout probe.</summary>
    internal int ModuleSize { get; private set; }

    /// <summary>
    /// The symbol for <paramref name="payload"/>, or null (empty, or any failure, logged by its type only: the payload embeds the code).
    /// The panel's code, Copy and Open stay whatever happens here.
    /// </summary>
    internal static QrCode? TryEncode(string payload, Func<string, QrCode> encode, Action<string> log)
    {
        if (string.IsNullOrEmpty(payload)) return null;
        try
        {
            return encode(payload);
        }
        catch (Exception ex)
        {
            try
            {
                log($"licence: QR code not drawn ({ex.GetType().Name})");
            }
            catch (Exception)
            {
            }
            return null;
        }
    }

    private void Render()
    {
        if (TryEncode(Payload, QrCode.Encode, LaunchLog.Write) is not { } symbol)
        {
            Symbol = null;
            Content = null;
            return;
        }

        var module = Math.Max(4, (int)Math.Floor(TargetSize / (symbol.Size + QuietZone * 2)));
        var geometry = new GeometryGroup { FillRule = FillRule.Nonzero };
        for (var y = 0; y < symbol.Size; y++)
        {
            for (var x = 0; x < symbol.Size; x++)
            {
                if (!symbol[y, x]) continue;
                var start = x;
                while (x + 1 < symbol.Size && symbol[y, x + 1]) x++;
                geometry.Children.Add(new RectangleGeometry { Rect = new Windows.Foundation.Rect(start * module, y * module, (x - start + 1) * module, module) });
            }
        }

        var side = symbol.Size * module;
        Symbol = symbol;
        ModuleSize = module;
        Content = new Border
        {
            Background = new SolidColorBrush(Colors.White),
            Padding = new Thickness(QuietZone * module),
            CornerRadius = new CornerRadius(4),
            HorizontalAlignment = HorizontalAlignment.Center,
            VerticalAlignment = VerticalAlignment.Center,
            Child = new Microsoft.UI.Xaml.Shapes.Path
            {
                Data = geometry,
                Fill = new SolidColorBrush(Colors.Black),
                Width = side,
                Height = side,
                Stretch = Stretch.None,
            },
        };
    }
}
