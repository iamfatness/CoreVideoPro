using CoreVideoPro.MediaCore.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Controls;

// TextChanged arrives after rendering. Track intent synchronously so a model
// refresh cannot erase it in that gap; keep model/visual-tree work out of
// TextChanging itself. Each inspector owns and retires its own bindings.
internal sealed class GraphicsTextFieldBinding : IDisposable
{
    private readonly TextBox _text;
    private readonly Func<string?> _read;
    private readonly Func<string, bool> _write;
    private readonly Action _beginGesture, _endGesture;
    private bool _refreshing, _pending, _disposed, _gestureActive, _commitQueued;

    internal GraphicsTextFieldBinding(TextBox text, Func<string?> read, Func<string, bool> write, Action beginGesture, Action endGesture)
    {
        _text = text; _read = read; _write = write; _beginGesture = beginGesture; _endGesture = endGesture;
        text.TextChanging += OnTextChanging;
        text.TextChanged += OnTextChanged;
        text.LostFocus += OnLostFocus;
        text.GotFocus += OnGotFocus;
    }

    private void OnTextChanging(TextBox sender, TextBoxTextChangingEventArgs args)
    {
        if (!_disposed && !_refreshing) _pending = true;
    }

    private void OnTextChanged(object sender, TextChangedEventArgs args) => CommitPending();
    private void OnGotFocus(object sender, RoutedEventArgs args) { if (!_disposed && !_gestureActive) { _gestureActive = true; _lastText = _text.Text; _lastWrite = 0; _cutNext = false; _beginGesture(); } }
    private void OnLostFocus(object sender, RoutedEventArgs args)
    {
        if (_disposed) return;
        CommitPending();
        if (_gestureActive) { _gestureActive = false; _endGesture(); }
    }

    internal void CommitPending()
    {
        if (_disposed || !_pending) return;
        _pending = false;
        var text = _text.Text;
        // Each keystroke edits the draft live; the focus-long gesture is cut into one undo step per word or per burst of
        // typing (GraphicsTypingUndo), so one Undo takes back a word, never a keystroke and never the whole field.
        var now = Environment.TickCount64;
        if (_gestureActive && (_cutNext || (_lastWrite != 0 && now - _lastWrite >= (long)GraphicsTypingUndo.Pause.TotalMilliseconds))) { _endGesture(); _beginGesture(); }
        if (!_write(text)) { _pending = true; return; }
        _cutNext = GraphicsTypingUndo.EndsWord(_lastText, text); _lastText = text; _lastWrite = now;
    }
    private bool _cutNext; private string? _lastText; private long _lastWrite;

    internal void Refresh()
    {
        if (_disposed) return;
        if (_pending) {
            // Retry after a busy session becomes editable, outside Refresh's
            // visual-tree traversal. A rejected edit remains local intent.
            if (!_commitQueued) {
                _commitQueued = _text.DispatcherQueue.TryEnqueue(() => { _commitQueued = false; CommitPending(); });
            }
            return;
        }
        if (_text.FocusState != FocusState.Unfocused || _read() is not { } value || value == _text.Text) return;
        _refreshing = true;
        try { _text.Text = value; }
        finally { _refreshing = false; }
    }

    public void Dispose()
    {
        if (_disposed) return;
        _disposed = true; _pending = false;
        if (_gestureActive) { _gestureActive = false; _endGesture(); }
        _text.TextChanging -= OnTextChanging;
        _text.TextChanged -= OnTextChanged;
        _text.LostFocus -= OnLostFocus;
        _text.GotFocus -= OnGotFocus;
    }
}
