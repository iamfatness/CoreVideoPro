using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Final review I7 (ruling): the install path retries the transient "busy" refusal (at most 3 tries over 2 s or less), then
/// shows the plain sentence, so the first "Design tile names…" press right after a Guest action or a re-pin does not answer "busy".</summary>
public sealed class GraphicsTemplateInstallBusyTests
{
    private sealed class FakeCore
    {
        public readonly Queue<NativeGraphicsOperationResult> InstallReplies = new();
        public int Installs;
        public bool Installed;
        public readonly List<TimeSpan> Waits = [];

        public Task<NativeGraphicsOperationResult> Send(string action, Dictionary<string, object?> body, CancellationToken _)
        {
            if (action == "graphics.template.install")
            {
                Installs++;
                var reply = InstallReplies.Count > 0 ? InstallReplies.Dequeue() : new() { Accepted = true };
                if (reply.Accepted) Installed = true;
                return Task.FromResult(reply);
            }
            return Task.FromResult(new NativeGraphicsOperationResult { Accepted = true });
        }

        public NativeGraphicsState State() => new()
        {
            SchemaVersion = 1, CoreEpoch = "core",
            Templates = Installed ? [new NativeGraphicsTemplate { TemplateId = "design-x", TemplateVersion = 2 }] : [],
        };

        public Task Delay(TimeSpan wait, CancellationToken _) { Waits.Add(wait); return Task.CompletedTask; }
    }

    private static Task<(NativeGraphicsTemplate? Installed, NativeGraphicsOperationResult? Refusal)> Run(FakeCore core) =>
        GraphicsTemplateInstall.RunAsync(core.Send, core.State, core.Delay, () => DateTime.UtcNow, "{}", "", "design-x", 2, CancellationToken.None);

    private static TimeSpan BusyWaits(FakeCore core) => core.Waits.Where(w => w != TimeSpan.FromMilliseconds(50)).Aggregate(TimeSpan.Zero, (a, b) => a + b);

    [Theory]
    [InlineData("template-library-busy")]
    [InlineData("template-import-busy")]
    [InlineData("graphics-command-overloaded")]
    public async Task ABusyRefusalIsRetriedAndTheInstallLands(string code)
    {
        var core = new FakeCore();
        core.InstallReplies.Enqueue(new() { Accepted = false, Reason = code });
        core.InstallReplies.Enqueue(new() { Accepted = false, Reason = code });

        var (installed, refusal) = await Run(core);

        Assert.Null(refusal);
        Assert.NotNull(installed);
        Assert.Equal(3, core.Installs);
        Assert.True(BusyWaits(core) <= TimeSpan.FromSeconds(2), $"busy retries waited {BusyWaits(core)}");
    }

    [Fact]
    public async Task StillBusyAfterThreeTriesShowsThePlainSentence()
    {
        var core = new FakeCore();
        for (var i = 0; i < 5; i++) core.InstallReplies.Enqueue(new() { Accepted = false, Reason = "template-library-busy" });

        var (installed, refusal) = await Run(core);

        Assert.Null(installed);
        Assert.Equal(GraphicsInstallReasons.Busy, refusal?.Reason);
        Assert.Equal(GraphicsTemplateInstall.BusyTries, core.Installs);
        Assert.Equal(3, GraphicsTemplateInstall.BusyTries);
        Assert.True(BusyWaits(core) <= TimeSpan.FromSeconds(2), $"busy retries waited {BusyWaits(core)}");
    }

    [Fact]
    public async Task AnyOtherRefusalIsNotRetried()
    {
        var core = new FakeCore();
        core.InstallReplies.Enqueue(new() { Accepted = false, Reason = "template-manifest-size" });

        var (_, refusal) = await Run(core);

        Assert.Equal(1, core.Installs);
        Assert.StartsWith("This design is too large", refusal?.Reason);
    }
}
