using CoreVideoPro.MediaCore.Services;
using Microsoft.UI.Dispatching;

namespace CoreVideoPro.WinUI.Services;

/// <summary>Re-renders a graphics surface when <see cref="GraphicsPlayoutService.RefusalChanged"/> fires and again when
/// the refusal expires (<see cref="GraphicsPlayoutService.RefusalVisible"/> later), so an inline refusal appears and clears
/// on its own. The event is marshalled to the UI thread; the single one-shot timer stops on <see cref="Detach"/>
/// (nothing may outlive the shutdown path: winui-crash-class-0xc000027b.md).</summary>
internal sealed class GraphicsRefusalWatcher
{
    private readonly DispatcherQueue _queue;
    private readonly Action _refresh;
    private GraphicsPlayoutService? _service;
    private DispatcherQueueTimer? _timer;

    public GraphicsRefusalWatcher(DispatcherQueue queue, Action refresh) => (_queue, _refresh) = (queue, refresh);

    public void Attach(GraphicsPlayoutService service)
    {
        if (ReferenceEquals(_service, service)) return;
        Detach();
        _service = service; service.RefusalChanged += OnRefusalChanged;
    }

    public void Detach()
    {
        if (_service is not null) _service.RefusalChanged -= OnRefusalChanged;
        _service = null;
        if (_timer is not null) { _timer.Stop(); _timer = null; }
    }

    private void OnRefusalChanged(string rowId) => _queue.TryEnqueue(() =>
    {
        if (_service is null) return;
        _refresh();
        _timer ??= CreateTimer();
        _timer.Stop(); _timer.Start(); // restarts from the newest refusal
    });

    private DispatcherQueueTimer CreateTimer()
    {
        var timer = _queue.CreateTimer();
        timer.IsRepeating = false;
        timer.Interval = GraphicsPlayoutService.RefusalVisible + TimeSpan.FromMilliseconds(250);
        timer.Tick += (_, _) => { if (_service is not null) _refresh(); };
        return timer;
    }
}
