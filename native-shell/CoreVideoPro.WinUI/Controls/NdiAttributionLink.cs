using CoreVideoPro.WinUI.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>The small "NDI® — ndi.video" link the NDI licence asks for beside every NDI control
/// (docs/reference/ndi-licensing.md). Opens https://ndi.video in the browser; its accessible name
/// is the visible text.</summary>
public sealed class NdiAttributionLink : HyperlinkButton
{
    public NdiAttributionLink()
    {
        DefaultStyleKey = typeof(HyperlinkButton);
        Content = NdiAttribution.LinkText;
        NavigateUri = NdiAttribution.WebsiteUri;
        FontSize = 11;
        Padding = new Thickness(0);
        HorizontalAlignment = HorizontalAlignment.Left;
        Foreground = StudioBrushes.Accent;
        AutomationProperties.SetName(this, NdiAttribution.LinkText);
        AutomationProperties.SetHelpText(this, NdiAttribution.LinkHelpText);
        ToolTipService.SetToolTip(this, NdiAttribution.LinkHelpText);
    }
}
