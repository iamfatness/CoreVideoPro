using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Windows.Foundation;

namespace CoreVideoPro.WinUI.Controls;

// Keep output controls left, manual transport right and telemetry below both.
public sealed class StudioFooterLayoutPanel : Panel
{
    private const double Gap = 12;

    protected override Size MeasureOverride(Size available)
    {
        if (Children.Count != 3) return base.MeasureOverride(available);
        Children[0].Measure(new(double.PositiveInfinity, double.PositiveInfinity));
        Children[1].Measure(new(double.PositiveInfinity, double.PositiveInfinity));
        Children[2].Measure(new(available.Width, double.PositiveInfinity));
        var outputs = Children[0].DesiredSize;
        var transport = Children[1].DesiredSize;
        var actionWidth = outputs.Width + Gap + transport.Width;
        var actionHeight = actionWidth > available.Width
            ? outputs.Height + Gap + transport.Height
            : Math.Max(outputs.Height, transport.Height);
        return new(double.IsInfinity(available.Width) ? actionWidth : available.Width,
            actionHeight + Gap + Children[2].DesiredSize.Height);
    }

    protected override Size ArrangeOverride(Size final)
    {
        if (Children.Count != 3) return base.ArrangeOverride(final);
        var outputs = Children[0].DesiredSize;
        var transport = Children[1].DesiredSize;
        var wrap = outputs.Width + Gap + transport.Width > final.Width;
        var height = wrap ? outputs.Height + Gap + transport.Height : Math.Max(outputs.Height, transport.Height);
        Children[0].Arrange(new(0, wrap ? 0 : height - outputs.Height, outputs.Width, outputs.Height));
        Children[1].Arrange(new(Math.Max(0, final.Width - transport.Width), height - transport.Height, transport.Width, transport.Height));
        Children[2].Arrange(new(0, height + Gap, final.Width, Children[2].DesiredSize.Height));
        return final;
    }
}
