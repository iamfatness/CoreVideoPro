namespace CoreVideoPro.WinUI.Controls;

/// <summary>Bounded per-move shell timings for a canvas drag (diagnostics only; never shown as a claim).</summary>
internal sealed class GraphicsMoveTimings
{
    internal const int Capacity = 4096;
    private readonly Queue<double> _ms = new();
    internal void Add(double ms) { if (_ms.Count == Capacity) _ms.Dequeue(); _ms.Enqueue(ms); }
    internal void Reset() => _ms.Clear();
    internal double[] Read() => [.. _ms];
}
