using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

// #1640: Settings shows the depth Program runs at (programBuffer.effectiveFrames), not only the setting.
public sealed class ProgramBufferRunningFramesTests
{
    private static JsonElement Node(string json) => JsonDocument.Parse(json).RootElement.Clone();

    [Fact]
    public void FourKWithTheSettingAtTwoReadsThree() =>
        Assert.Equal(3, ProgramBufferPreference.RunningFrames(Node("""{ "requestedFrames": 2, "effectiveFrames": 3, "activeFrames": 3 }""")));

    [Fact]
    public void TenEightyReadsTheSetting() =>
        Assert.Equal(2, ProgramBufferPreference.RunningFrames(Node("""{ "requestedFrames": 2, "effectiveFrames": 2 }""")));

    [Fact]
    public void NoBufferOrAnOlderCoreReadsNothing()
    {
        Assert.Null(ProgramBufferPreference.RunningFrames(null));
        Assert.Null(ProgramBufferPreference.RunningFrames(Node("""{ "requestedFrames": 3, "activeFrames": 3 }""")));
        Assert.Null(ProgramBufferPreference.RunningFrames(Node("""{ "effectiveFrames": 0 }""")));
        Assert.Null(ProgramBufferPreference.RunningFrames(Node("""{ "effectiveFrames": "three" }""")));
        Assert.Null(ProgramBufferPreference.RunningFrames(Node("[]")));
    }
}
