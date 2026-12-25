using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>The sampler's pure half: PDH GPU instance names, Task Manager's adapter rule, the adapter choice, CPU shares and the
/// CoreVideo process tree.</summary>
public sealed class PerformanceCounterMathTests
{
    private const string Nvidia = "luid_0x00000000_0x0000D1B6";
    private const string Intel = "luid_0x00000000_0x00011A2F";

    private static GpuEngineInstance Engine(string text)
    {
        Assert.True(PerformanceCounterMath.TryParseEngine(text, out var engine), text);
        return engine;
    }

    [Fact]
    public void ParsesEngineAndAdapterInstanceNames()
    {
        var engine = Engine("pid_1234_luid_0x00000000_0x0000d1b6_phys_0_eng_3_engtype_VideoDecode");
        Assert.Equal(new GpuEngineInstance(1234, Nvidia, 0, 3, "VideoDecode"), engine);
        Assert.Equal("3D", Engine("pid_8_luid_0x00000000_0x0000D1B6_phys_0_eng_0_engtype_3D").EngineType);
        Assert.Equal("Copy_2", Engine("pid_8_luid_0x00000000_0x0000D1B6_phys_0_eng_5_engtype_Copy_2").EngineType);
        Assert.False(PerformanceCounterMath.TryParseEngine("_Total", out _));
        Assert.False(PerformanceCounterMath.TryParseEngine("pid_x_luid_0x0_0x1_phys_0_eng_0_engtype_3D", out _));
        Assert.False(PerformanceCounterMath.TryParseEngine(null, out _));

        Assert.Equal(Nvidia, PerformanceCounterMath.AdapterLuid("luid_0x00000000_0x0000D1B6_phys_0"));
        Assert.Null(PerformanceCounterMath.AdapterLuid("_Total"));
        Assert.Equal(Nvidia, PerformanceCounterMath.LuidKey(0, 0xD1B6));
    }

    [Fact]
    public void AnAdapterIsAsBusyAsItsBusiestEngineSummedOverProcesses()
    {
        var samples = new[]
        {
            (Engine("pid_10_luid_0x00000000_0x0000D1B6_phys_0_eng_0_engtype_3D"), 20.0),
            (Engine("pid_11_luid_0x00000000_0x0000D1B6_phys_0_eng_0_engtype_3D"), 15.0),   // 3D total 35
            (Engine("pid_10_luid_0x00000000_0x0000D1B6_phys_0_eng_4_engtype_VideoEncode"), 31.0),
            (Engine("pid_10_luid_0x00000000_0x00011A2F_phys_0_eng_0_engtype_3D"), 90.0),   // another adapter
        };
        Assert.Equal(35.0, PerformanceCounterMath.BusiestEnginePercent(samples, Nvidia));
        Assert.Equal(90.0, PerformanceCounterMath.BusiestEnginePercent(samples, Intel));
        Assert.Null(PerformanceCounterMath.BusiestEnginePercent(samples, "luid_0x00000000_0x00000001"));
        var over = new[] { (Engine("pid_1_luid_0x00000000_0x0000D1B6_phys_0_eng_0_engtype_3D"), 70.0), (Engine("pid_2_luid_0x00000000_0x0000D1B6_phys_0_eng_0_engtype_3D"), 60.0) };
        Assert.Equal(100.0, PerformanceCounterMath.BusiestEnginePercent(over, Nvidia));
    }

    [Fact]
    public void TheAdapterIsTheOneCoreVideoUsesElseAdapterZero()
    {
        var samples = new[]
        {
            (Engine("pid_10_luid_0x00000000_0x0000D1B6_phys_0_eng_0_engtype_3D"), 20.0),
            (Engine("pid_99_luid_0x00000000_0x00011A2F_phys_0_eng_0_engtype_3D"), 80.0),
        };
        Assert.Equal(Nvidia, PerformanceCounterMath.ChooseAdapter(samples, new HashSet<int> { 10, 11 }, Intel));
        Assert.Equal(Intel, PerformanceCounterMath.ChooseAdapter(samples, new HashSet<int> { 5 }, Intel));
        Assert.Null(PerformanceCounterMath.ChooseAdapter([], new HashSet<int> { 5 }, null));
    }

    [Fact]
    public void CpuSharesAreOfEveryLogicalCpu()
    {
        Assert.Equal(12.5, PerformanceCounterMath.CpuSharePercent(busyDelta100Ns: 5_000_000, wallDelta100Ns: 5_000_000, logicalCpus: 8));
        Assert.Equal(100, PerformanceCounterMath.CpuSharePercent(80_000_000, 5_000_000, 8));
        Assert.Null(PerformanceCounterMath.CpuSharePercent(1, 0, 8));
        Assert.Equal(38, PerformanceCounterMath.SystemCpuPercent(idleDelta: 62, kernelDelta: 70, userDelta: 30));
        Assert.Null(PerformanceCounterMath.SystemCpuPercent(0, 0, 0));
    }

    [Fact]
    public void TheProcessTreeIsTheShellAndEveryDescendant()
    {
        var parents = new Dictionary<int, int>
        {
            [100] = 4,      // the shell
            [200] = 100,    // corevideo-native
            [300] = 200,    // a Zoom engine
            [301] = 200,    // ffmpeg
            [400] = 300,    // its child
            [500] = 4,      // unrelated
            [600] = 600,    // self-parented (pid reuse): never loops
        };
        Assert.Equal(new HashSet<int> { 100, 200, 300, 301, 400 }, PerformanceCounterMath.ProcessTree(100, parents));
    }
}
