using System.Collections.Concurrent;
using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Xunit;
namespace CoreVideoPro.WinUI.Tests;

/// <summary>perf/designer-delta-edits: the coordinator sends a property edit as a delta only against a base the core
/// acknowledged holding, and falls back to the whole document on a mismatch, a failure or a core restart.</summary>
public sealed class GradePreviewDeltaTests
{
    private sealed class Core : IGradePreviewTransport
    {
        public event Action<GradePreviewObservation>? GradePreviewReceived;
        public event Action<MediaCoreHealth>? HealthChanged;
        public readonly ConcurrentQueue<NativeGraphicsScratch?> Sent = new();
        public bool MismatchNext, HoldsDeltas = true;
        public Task SetGradePreviewAsync(string instanceId, string sourceId, long revision, bool enabled,
            MediaCoreColorGradeWire grade, CancellationToken cancellationToken = default) => Task.CompletedTask;
        public Task RenewGradePreviewAsync(string instanceId, string sourceId, long revision, MediaCoreColorGradeWire grade,
            CancellationToken cancellationToken = default) => Task.CompletedTask;
        public Task<string?> SetGradePreviewAcknowledgedAsync(string instanceId, string sourceId, long revision, bool enabled,
            MediaCoreColorGradeWire grade, CancellationToken cancellationToken = default)
        {
            var scratch = grade.LowerThirdPreview?.Graphics?.Scratch;
            Sent.Enqueue(scratch);
            if (scratch?.Base is not null && MismatchNext) { MismatchNext = false; throw new GradePreviewBaseMismatchException("base"); }
            return Task.FromResult(HoldsDeltas ? scratch?.Hash : null);
        }
        public void Recover() => HealthChanged?.Invoke(new() { Recovering = true });
        public void Unused() => GradePreviewReceived?.Invoke(new());
    }

    private static readonly JsonElement Empty = JsonSerializer.SerializeToElement(new { });
    private static readonly JsonElement Template = JsonDocument.Parse("""
    {"schemaVersion":1,"templateId":"card","templateVersion":1,"name":"Card","family":"title","canvas":{"width":1920,"height":1080},"bounds":{"width":640,"height":200},"brandTokens":[],"fields":[],"layers":[{"id":"plate","type":"rect","x":0,"y":0,"width":640,"height":200,"fill":"#102030"},{"id":"label","type":"text","text":"Hello there, this is a fixed text layer","fontSize":30,"color":"#FFFFFF","width":600,"height":60}],"animations":{"in":{"type":"none"},"out":{"type":"none"}}}
    """).RootElement.Clone();
    private static NativeGraphicsScratch Moved(double x) => GraphicsTemplateEditor.Set(NativeGraphicsScratch.From(Template), "plate", "x", JsonSerializer.SerializeToElement(x));
    private static void Show(ColorGradeEditorViewModel editor, NativeGraphicsScratch scratch) =>
        editor.SetLowerThirdPreview(new(null, Graphics: new NativeGraphicsPreview("card", 1, Empty, Empty, new(), Scratch: scratch)), continuous: true);

    [Fact]
    public void PropertyEditsTravelAsDeltasAgainstTheAcknowledgedBaseAndFallBackToTheWholeDocument()
    {
        var core = new Core(); var clock = new ManualClock();
        var editor = new ColorGradeEditorViewModel("preview:lower-third", "Graphics", new() { Lut = "none" });
        Show(editor, Moved(0));
        using var coordinator = new GradePreviewCoordinator(core, editor, action => action(), clock);
        clock.Step(0);
        Assert.True(core.Sent.TryDequeue(out var first));
        Assert.NotNull(first!.Manifest);                          // the first send is the whole document
        Assert.Null(first.Base);

        Show(editor, Moved(12)); clock.Step(16);
        Assert.True(core.Sent.TryDequeue(out var delta));
        Assert.Null(delta!.Manifest);                             // a delta against the acknowledged base
        Assert.Equal(first.Hash, delta.Base);
        Assert.Equal(Moved(12).Hash, delta.Hash);
        Assert.Single(delta.Ops!);

        core.MismatchNext = true;
        Show(editor, Moved(24)); clock.Step(16);
        Assert.True(core.Sent.TryDequeue(out var refused));
        Assert.NotNull(refused!.Base);
        clock.Step(16);                                           // resent at once, whole
        Assert.True(core.Sent.TryDequeue(out var resent));
        Assert.NotNull(resent!.Manifest);
        Assert.Equal(Moved(24).Hash, resent.Hash);

        Show(editor, Moved(36)); clock.Step(16);
        Assert.True(core.Sent.TryDequeue(out var again));
        Assert.Equal(resent.Hash, again!.Base);

        core.Recover();                                           // a restarted core holds nothing
        Show(editor, Moved(48)); clock.Step(16);
        Assert.True(core.Sent.TryDequeue(out var afterRestart));
        Assert.NotNull(afterRestart!.Manifest);
        Assert.Null(afterRestart.Base);
    }

    [Fact]
    public void ACoreThatDoesNotAcknowledgeABaseAlwaysGetsTheWholeDocument()
    {
        var core = new Core { HoldsDeltas = false }; var clock = new ManualClock();
        var editor = new ColorGradeEditorViewModel("preview:lower-third", "Graphics", new() { Lut = "none" });
        Show(editor, Moved(0));
        using var coordinator = new GradePreviewCoordinator(core, editor, action => action(), clock);
        clock.Step(0);
        for (var i = 1; i <= 3; ++i) { Show(editor, Moved(i * 10)); clock.Step(16); }
        Assert.Equal(4, core.Sent.Count);
        Assert.All(core.Sent, scratch => { Assert.NotNull(scratch!.Manifest); Assert.Null(scratch.Base); });
    }

    private sealed class ManualClock : TimeProvider, ITimer
    {
        private TimerCallback? _tick; private object? _state; private long _milliseconds; private long? _due;
        public override long TimestampFrequency => 1000;
        public override long GetTimestamp() => _milliseconds;
        public override ITimer CreateTimer(TimerCallback callback, object? state, TimeSpan dueTime, TimeSpan period)
        { _tick = callback; _state = state; Change(dueTime, period); return this; }
        public bool Change(TimeSpan dueTime, TimeSpan period)
        { _due = dueTime == Timeout.InfiniteTimeSpan ? null : _milliseconds + (long)Math.Ceiling(dueTime.TotalMilliseconds); return true; }
        public void Step(int milliseconds)
        {
            _milliseconds += milliseconds;
            for (var guard = 0; guard < 100 && _tick is not null && _due is { } due && due <= _milliseconds; ++guard) { _due = null; _tick(_state); }
        }
        public void Dispose() { _tick = null; _due = null; }
        public ValueTask DisposeAsync() { Dispose(); return ValueTask.CompletedTask; }
    }
}
