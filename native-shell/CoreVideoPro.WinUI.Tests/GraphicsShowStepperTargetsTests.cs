using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>Fifth review of #1500: graphics.show.next is judged on the rows the NEXT step touches (the one it hides and the one it shows),
/// never on every row of the playlist.</summary>
public sealed class GraphicsShowStepperTargetsTests
{
    [Fact]
    public async Task TheNextStepTouchesTheLastShownRowAndTheNextOne()
    {
        var rows = new[]
        {
            new GraphicsPlaylistRow { Id = "a", Name = "A", Kind = GraphicsPlaylistRow.Title },
            new GraphicsPlaylistRow { Id = "b", Name = "B", Kind = GraphicsPlaylistRow.Title },
            new GraphicsPlaylistRow { Id = "c", Name = "C", Kind = GraphicsPlaylistRow.Title },
        };
        var show = GraphicsShowStepper.ShowRows(rows);
        Assert.NotEmpty(show);
        var stepper = new GraphicsShowStepper();
        Assert.Equal(new[] { show[0].Id }, stepper.RowsTouchedByNextStep(rows));
        var up = new HashSet<string>();
        await stepper.StepAsync(new GraphicsShowStepContext(rows, up.Contains, "", (_, a) => { up.Add((string)a[0]!); return Task.FromResult(ControlInvokeResult.Success); }, _ => { }));
        Assert.Equal(show.Count > 1 ? new[] { show[0].Id, show[1].Id } : new[] { show[0].Id }, stepper.RowsTouchedByNextStep(rows));
    }
}
