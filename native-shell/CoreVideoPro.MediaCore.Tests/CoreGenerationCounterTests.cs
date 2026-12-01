using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

public sealed class CoreGenerationCounterTests
{
    [Fact]
    public void EverySpawnIsANewGeneration()
    {
        var counter = new CoreGenerationCounter();
        Assert.Equal(0, counter.Current);
        Assert.Equal(1, counter.Next());
        Assert.Equal(2, counter.Next());
        Assert.Equal(2, counter.Current);
    }

    [Fact]
    public void AHostedCoreIsANewGenerationOnlyWhenItsPidChanges()
    {
        var counter = new CoreGenerationCounter();
        Assert.Equal(0, counter.ObservePid(0)); // no reply yet
        Assert.Equal(1, counter.ObservePid(4100));
        Assert.Equal(1, counter.ObservePid(4100));
        Assert.Equal(1, counter.ObservePid(0)); // a reply without a pid never rolls the generation back or forward
        Assert.Equal(2, counter.ObservePid(5200));
    }
}
