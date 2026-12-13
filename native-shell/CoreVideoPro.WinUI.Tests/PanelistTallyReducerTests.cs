using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

public sealed class PanelistTallyReducerTests
{
    [Fact]
    public void ListsAreSortedSoEqualityIsStructural()
    {
        var d = PanelistPinDirectory.Build(
            [new PinPerson("zoom:1", "B 9000"), new PinPerson("zoom:2", "A 1000")], [], [], new Dictionary<int, string>());
        var a = PanelistTallyReducer.Reduce(d, new HashSet<string> { "zoom:1", "zoom:2" }, new HashSet<string>());
        var b = PanelistTallyReducer.Reduce(d, new HashSet<string> { "zoom:2", "zoom:1" }, new HashSet<string>());
        Assert.Equal(new[] { 1000, 9000 }, a.Program);
        Assert.True(a.Program.SequenceEqual(b.Program));
    }
}
