using Microsoft.UI.Xaml;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>Defers a Design surface's session-driven refresh while that surface is collapsed and not holding the
/// private preview, then refreshes it once when it is shown again. The Design surfaces (builder, Designer,
/// Cues &amp; automation workspace) share one <see cref="CoreVideoPro.MediaCore.Services.GraphicsWorkspaceSession"/>;
/// only one is visible, and a Designer canvas drag raises Changed and PreviewChanged on every pointer move. Without
/// this, the hidden builder and workspace rebuilt their cards, forms and inspectors at pointer rate (about 3.5 of
/// the 4 ms a move cost in the shell, perf/designer-handles).</summary>
internal sealed class GraphicsHiddenRefresh
{
    private readonly UIElement _owner;
    private readonly Func<bool> _canDefer;
    private readonly Action _catchUp;
    private bool _stale;

    /// <param name="owner">The surface; its own <see cref="UIElement.Visibility"/> decides (a parent's does not).</param>
    /// <param name="canDefer">True while the surface does not hold the private preview lease.</param>
    /// <param name="catchUp">The full refresh run once when the surface is shown after a deferral.</param>
    internal GraphicsHiddenRefresh(UIElement owner, Func<bool> canDefer, Action catchUp)
    {
        _owner = owner; _canDefer = canDefer; _catchUp = catchUp;
        owner.RegisterPropertyChangedCallback(UIElement.VisibilityProperty, (_, _) => Shown());
    }

    /// <summary>True (and the surface is marked stale) when the caller should skip its refresh now.</summary>
    internal bool Defer()
    {
        if (_owner.Visibility != Visibility.Collapsed || !_canDefer()) return false;
        _stale = true;
        return true;
    }

    private void Shown()
    {
        if (_owner.Visibility != Visibility.Visible || !_stale) return;
        _stale = false;
        _catchUp();
    }
}
