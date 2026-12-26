using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>#1562 (owner ruling 2026-12-24): the Studio footer's MEMORY cell and PROGRAM sources line, and the <c>alerts</c> control
/// node, projected from the core's <c>operatorAlerts</c>. A forced low/critical reading and a forced preparation failure
/// each raise them; recovery clears them.</summary>
public sealed class OperatorAlertsPresenterTests
{
    private static string? Names(string id) => id switch { "zoom:7" => "Ana Silva", "media:clip" => "Earth loop", _ => null };

    private static MediaCoreOperatorAlerts Alerts(string level, double freeMb, params (string Id, string Reason)[] sources) => new()
    {
        MemoryLevel = level,
        CommitAvailableMb = freeMb,
        ProgramSourcesNotDrawing = sources.Select(s => new MediaCoreProgramSourceNotDrawing { SourceId = s.Id, Reason = s.Reason, Frames = 30 }).ToList(),
    };

    [Fact]
    public void BeforeTheCoreReportsBothCellsAreBlankAndNormal()
    {
        var alerts = new OperatorAlertsPresenter();
        Assert.False(alerts.Apply(null, Names));
        Assert.Equal("—", alerts.MemoryValue);
        Assert.Equal("—", alerts.SourcesValue);
        Assert.Equal(OperatorAlertLevel.Normal, alerts.MemoryLevel);
        Assert.Equal("unknown", alerts.ToControlState().MemoryLevel);
        Assert.Null(alerts.ToControlState().CommitAvailableMb);
    }

    [Fact]
    public void LowThenCriticalMemoryRaisesTheCellAndRecoveryClearsIt()
    {
        var alerts = new OperatorAlertsPresenter();
        Assert.True(alerts.Apply(Alerts("ok", 16_384), Names));
        Assert.Equal("16.0 GB", alerts.MemoryValue);
        Assert.Equal("free", alerts.MemoryDetail);
        Assert.Equal(OperatorAlertLevel.Normal, alerts.MemoryLevel);

        Assert.True(alerts.Apply(Alerts("low", 1_024), Names));
        Assert.Equal("1.0 GB", alerts.MemoryValue);
        Assert.Equal("Low", alerts.MemoryDetail);
        Assert.Equal(OperatorAlertLevel.Warning, alerts.MemoryLevel);
        Assert.Equal("low", alerts.ToControlState().MemoryLevel);
        Assert.Equal(1_024, alerts.ToControlState().CommitAvailableMb);

        Assert.True(alerts.Apply(Alerts("critical", 978), Names));
        Assert.Equal("1.0 GB", alerts.MemoryValue);
        Assert.Equal("Critical", alerts.MemoryDetail);
        Assert.Equal(OperatorAlertLevel.Error, alerts.MemoryLevel);
        Assert.Equal(978, alerts.ToControlState().CommitAvailableMb);

        Assert.False(alerts.Apply(Alerts("critical", 978), Names)); // unchanged: no push, no property churn
        Assert.True(alerts.Apply(Alerts("ok", 6_000), Names));
        Assert.Equal("5.9 GB", alerts.MemoryValue);
        Assert.Equal("free", alerts.MemoryDetail);
        Assert.Equal(OperatorAlertLevel.Normal, alerts.MemoryLevel);
        Assert.Equal("ok", alerts.ToControlState().MemoryLevel);
    }

    [Fact]
    public void APreparationFailureRaisesTheSourcesCellWithNamesAndRecoveryClearsIt()
    {
        var alerts = new OperatorAlertsPresenter();
        Assert.True(alerts.Apply(Alerts("ok", 16_384), Names));
        Assert.Equal("OK", alerts.SourcesValue);
        Assert.Equal(OperatorAlertLevel.Normal, alerts.SourcesLevel);

        Assert.True(alerts.Apply(Alerts("ok", 16_384, ("zoom:7", "preparation-failed"), ("media:clip", "preparation-residency-capacity"),
            ("zoom:9", "preparation-failed")), Names));
        Assert.Equal("3 not drawing", alerts.SourcesValue);
        Assert.Equal("Ana Silva, Earth loop", alerts.SourcesDetail);
        Assert.Equal(OperatorAlertLevel.Error, alerts.SourcesLevel);
        var control = alerts.ToControlState().ProgramSourcesNotDrawing;
        Assert.Equal(3, control.Count);
        Assert.Equal("zoom:7", control[0].SourceId);
        Assert.Equal("Ana Silva", control[0].Name);
        Assert.Equal("", control[2].Name);
        Assert.Equal("preparation-residency-capacity", control[1].Reason);

        Assert.True(alerts.Apply(Alerts("ok", 16_384), Names));
        Assert.Equal("OK", alerts.SourcesValue);
        Assert.Equal("", alerts.SourcesDetail);
        Assert.Equal(OperatorAlertLevel.Normal, alerts.SourcesLevel);
        Assert.Empty(alerts.ToControlState().ProgramSourcesNotDrawing);
    }

    [Fact]
    public void ANameResolverThatThrowsLeavesTheSourceUnnamed()
    {
        var alerts = new OperatorAlertsPresenter();
        alerts.Apply(Alerts("ok", 8_192, ("zoom:7", "preparation-failed")), _ => throw new InvalidOperationException());
        Assert.Equal("1 not drawing", alerts.SourcesValue);
        Assert.Equal("", alerts.SourcesDetail);
    }

    [Fact]
    public void TheCoreNodeDeserializesFromTheSnapshotWire()
    {
        const string json = """{"memoryLevel":"low","commitAvailableMb":1536,"programSourcesNotDrawing":[{"sourceId":"zoom:7","reason":"preparation-failed","frames":31}]}""";
        var node = System.Text.Json.JsonSerializer.Deserialize<MediaCoreOperatorAlerts>(json,
            new System.Text.Json.JsonSerializerOptions(System.Text.Json.JsonSerializerDefaults.Web))!;
        Assert.Equal("low", node.MemoryLevel);
        Assert.Equal(1536, node.CommitAvailableMb);
        Assert.Equal("zoom:7", Assert.Single(node.ProgramSourcesNotDrawing).SourceId);
        Assert.Equal(31, node.ProgramSourcesNotDrawing[0].Frames);
    }

    // #1612 (d): a stream encoding no Program picture raises the alert in the view model and in control state, and clears
    // when its encode carries Program again.
    [Fact]
    public void AnOutputWithoutAPictureRaisesTheAlertAndRecoveryClearsIt()
    {
        var alerts = new OperatorAlertsPresenter();
        Assert.True(alerts.Apply(Alerts("ok", 16_384), Names));
        Assert.Equal("", alerts.OutputsWithoutPicture);
        Assert.Empty(alerts.ToControlState().OutputsWithoutPicture);

        var blank = Alerts("ok", 16_384) with
        {
            OutputsWithoutPicture = [new MediaCoreOutputWithoutPicture { Destination = "rtmp", BytesPerFrame = 84, FloorBytesPerFrame = 333 }],
        };
        Assert.True(alerts.Apply(blank, Names));
        Assert.Equal("RTMP", alerts.OutputsWithoutPicture);
        Assert.Equal("rtmp", Assert.Single(alerts.ToControlState().OutputsWithoutPicture));
        Assert.False(alerts.Apply(blank, Names)); // unchanged: no push

        Assert.True(alerts.Apply(Alerts("ok", 16_384), Names));
        Assert.Equal("", alerts.OutputsWithoutPicture);
        Assert.Empty(alerts.ToControlState().OutputsWithoutPicture);
    }

    [Fact]
    public void TheOutputsWithoutPictureNodeDeserializesFromTheSnapshotWire()
    {
        const string json = """{"memoryLevel":"ok","commitAvailableMb":9000,"programSourcesNotDrawing":[],"outputsWithoutPicture":[{"destination":"rtmp","bytesPerFrame":84.2,"floorBytesPerFrame":333.3}]}""";
        var node = System.Text.Json.JsonSerializer.Deserialize<MediaCoreOperatorAlerts>(json,
            new System.Text.Json.JsonSerializerOptions(System.Text.Json.JsonSerializerDefaults.Web))!;
        var row = Assert.Single(node.OutputsWithoutPicture);
        Assert.Equal("rtmp", row.Destination);
        Assert.Equal(84.2, row.BytesPerFrame, 3);
    }
}
