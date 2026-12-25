using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Windows.Foundation;

namespace CoreVideoPro.WinUI.Controls;

// Keep output controls left, manual transport right and telemetry below both. An optional fourth child (the performance
// cells while the telemetry row cannot hold them, docs/reference/studio-status-strip.md) sits between outputs and transport,
// bottom-aligned, when it fits there; otherwise on its own line above the telemetry. An empty fourth child takes no space.
public sealed class StudioFooterLayoutPanel : Panel
{
    private const double Gap = 12;
    private const double MiddleGap = 24;

    private readonly record struct Plan(bool Wrap, bool ExtraInMiddle, bool ExtraOwnLine, double ActionHeight);

    private Plan Layout(double width)
    {
        var outputs = Children[0].DesiredSize;
        var transport = Children[1].DesiredSize;
        var extra = Children.Count > 3 ? Children[3].DesiredSize : default;
        var hasExtra = extra.Width > 0 && extra.Height > 0;
        var wrap = outputs.Width + Gap + transport.Width > width;
        var middle = hasExtra && !wrap && outputs.Width + MiddleGap + extra.Width + MiddleGap + transport.Width <= width;
        var height = wrap ? outputs.Height + Gap + transport.Height : Math.Max(outputs.Height, transport.Height);
        if (middle) height = Math.Max(height, extra.Height);
        return new(wrap, middle, hasExtra && !middle, height);
    }

    protected override Size MeasureOverride(Size available)
    {
        if (Children.Count is not (3 or 4)) return base.MeasureOverride(available);
        Children[0].Measure(new(double.PositiveInfinity, double.PositiveInfinity));
        Children[1].Measure(new(double.PositiveInfinity, double.PositiveInfinity));
        Children[2].Measure(new(available.Width, double.PositiveInfinity));
        if (Children.Count > 3) Children[3].Measure(new(double.PositiveInfinity, double.PositiveInfinity));
        var outputs = Children[0].DesiredSize;
        var transport = Children[1].DesiredSize;
        var actionWidth = outputs.Width + Gap + transport.Width;
        var plan = Layout(available.Width);
        var ownLine = plan.ExtraOwnLine ? Children[3].DesiredSize.Height + Gap : 0;
        return new(double.IsInfinity(available.Width) ? actionWidth : available.Width,
            plan.ActionHeight + ownLine + Gap + Children[2].DesiredSize.Height);
    }

    protected override Size ArrangeOverride(Size final)
    {
        if (Children.Count is not (3 or 4)) return base.ArrangeOverride(final);
        var outputs = Children[0].DesiredSize;
        var transport = Children[1].DesiredSize;
        var plan = Layout(final.Width);
        var height = plan.ActionHeight;
        Children[0].Arrange(new(0, plan.Wrap ? 0 : height - outputs.Height, outputs.Width, outputs.Height));
        Children[1].Arrange(new(Math.Max(0, final.Width - transport.Width), height - transport.Height, transport.Width, transport.Height));
        var top = height + Gap;
        if (Children.Count > 3)
        {
            var extra = Children[3].DesiredSize;
            if (plan.ExtraInMiddle)
            {
                Children[3].Arrange(new(outputs.Width + MiddleGap, height - extra.Height, extra.Width, extra.Height));
            }
            else if (plan.ExtraOwnLine)
            {
                Children[3].Arrange(new(0, top, extra.Width, extra.Height));
                top += extra.Height + Gap;
            }
            else
            {
                Children[3].Arrange(new(0, 0, 0, 0));
            }
        }
        Children[2].Arrange(new(0, top, final.Width, Children[2].DesiredSize.Height));
        return final;
    }
}
