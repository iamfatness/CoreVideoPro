namespace CoreVideoPro.WinUI.Services;

/// <summary>The attribution the standard NDI SDK licence asks for (docs/reference/ndi-licensing.md):
/// the trademark line in the About box, and a link to ndi.video next to every place the operator
/// turns on or picks NDI. One copy of the words, shared by every surface; the Mac shell carries the
/// same strings in NdiAttribution.swift.</summary>
public static class NdiAttribution
{
    public const string WebsiteUrl = "https://ndi.video";
    public static Uri WebsiteUri { get; } = new(WebsiteUrl);

    /// <summary>The small link shown beside NDI controls. The ® marks the first use on that surface.</summary>
    public const string LinkText = "NDI® — ndi.video";

    /// <summary>Screen-reader help for the link (its name is the visible text).</summary>
    public const string LinkHelpText = "Opens ndi.video in your browser.";

    /// <summary>The trademark line for the About box.</summary>
    public const string TrademarkNotice = "NDI® is a registered trademark of Vizrt NDI AB.";
}
