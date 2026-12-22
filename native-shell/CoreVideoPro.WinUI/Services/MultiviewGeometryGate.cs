using CoreVideoPro.Control;

namespace CoreVideoPro.WinUI.Services;

/// <summary>Decides when <c>state.multiview</c> needs a feedback push: only when the rounded geometry changed by value
/// (or appeared / went away). Multiview surface updates arrive at frame rate; feeding them to the 150 ms feedback
/// debounce would restart it forever and starve every other feedback (Companion, OSC, the remote pages).</summary>
internal sealed class MultiviewGeometryGate
{
    private ControlMultiviewState? _last;
    private bool _seen;

    /// <summary>True when <paramref name="next"/> differs from the last value it was given.</summary>
    public bool Changed(ControlMultiviewState? next)
    {
        if (_seen && RemoteControlRules.SameGeometry(_last, next)) return false;
        _last = next;
        _seen = true;
        return true;
    }
}
