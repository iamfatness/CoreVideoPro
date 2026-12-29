using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// #1704: the one way a probe finds a scene's button on the Studio rail. The rail is a virtualizing <c>ItemsRepeater</c>: a row
/// scrolled out of view is recycled, and the recycled button stays in the visual tree with its last scene id until the repeater
/// hands it a new row. A plain tree search can return such a pooled button. Its menu is then built for whichever scene the
/// repeater gives it next, which made the on-air Remove… check read another scene's menu on a PC whose rail realized fewer rows.
/// <see cref="SceneButton"/> realizes the scene's row (<c>GetOrCreateElement</c>), scrolls it into view, and returns its button
/// only while the repeater still says that row is the scene's index, so a probe sees what an operator can actually click.
/// </summary>
internal static class ProbeRail
{
    public const string RepeaterName = "SceneRailRepeater";

    /// <summary>The scene's realized rail button, or null when the rail, the scene or its realized row is not there (yet).</summary>
    public static Button? SceneButton(FrameworkElement root, IReadOnlyList<string> railIds, string sceneId)
    {
        var repeater = Descendants(root).OfType<ItemsRepeater>().FirstOrDefault(r => r.Name == RepeaterName);
        var index = IndexOf(railIds, sceneId);
        if (repeater is null || index < 0 || !repeater.IsLoaded) return null;
        var element = repeater.GetOrCreateElement(index);
        element.StartBringIntoView(new BringIntoViewOptions { AnimationDesired = false });
        if (repeater.GetElementIndex(element) != index) return null;
        return Descendants(element).Prepend(element).OfType<Button>()
            .FirstOrDefault(b => b.CommandParameter as string == sceneId && b.ContextFlyout is MenuFlyout);
    }

    /// <summary>Every button on the rail as "sceneId@index" (index -1: a recycled, unrealized button), for a failure message.</summary>
    public static string Describe(FrameworkElement root)
    {
        var repeater = Descendants(root).OfType<ItemsRepeater>().FirstOrDefault(r => r.Name == RepeaterName);
        if (repeater is null) return "no " + RepeaterName;
        return string.Join(", ", Descendants(repeater).OfType<Button>().Where(b => b.ContextFlyout is MenuFlyout).Select(b =>
        {
            DependencyObject? node = b;
            while (node is not null && !ReferenceEquals(VisualTreeHelper.GetParent(node), repeater)) node = VisualTreeHelper.GetParent(node);
            return $"{b.CommandParameter}@{(node is UIElement element ? repeater.GetElementIndex(element) : -2)}";
        }));
    }

    private static int IndexOf(IReadOnlyList<string> ids, string id)
    {
        for (var i = 0; i < ids.Count; i++) if (string.Equals(ids[i], id, StringComparison.Ordinal)) return i;
        return -1;
    }

    private static IEnumerable<DependencyObject> Descendants(DependencyObject root)
    {
        for (var i = 0; i < VisualTreeHelper.GetChildrenCount(root); i++)
        {
            var child = VisualTreeHelper.GetChild(root, i);
            yield return child;
            foreach (var nested in Descendants(child)) yield return nested;
        }
    }
}
