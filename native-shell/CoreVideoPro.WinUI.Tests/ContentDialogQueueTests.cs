using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>#1670 review: the import's Convert / Keep original waits for an open dialog to close; it is never dropped.</summary>
public sealed class ContentDialogQueueTests
{
    [Fact]
    public async Task ADialogWaitsWhileAnotherIsOpenThenShows()
    {
        var openChecks = 0;
        var shown = 0;
        var waits = 0;

        var result = await ContentDialogQueue.ShowWhenFreeAsync(
            () => ++openChecks <= 3,  // another dialog is open for the first three checks
            () => { shown++; return Task.FromResult("Convert"); },
            _ => false,
            TimeSpan.FromMilliseconds(500), TimeSpan.FromMinutes(1),
            _ => { waits++; return Task.CompletedTask; });

        Assert.Equal("Convert", result);
        Assert.Equal(1, shown);
        Assert.Equal(3, waits);
    }

    // A dialog that opened between the check and ShowAsync makes ShowAsync throw: that is retried, not lost.
    [Fact]
    public async Task ABusyErrorFromShowIsRetried()
    {
        var tries = 0;

        var result = await ContentDialogQueue.ShowWhenFreeAsync(
            () => false,
            () => ++tries < 3 ? throw new InvalidOperationException("Only a single ContentDialog can be open at any time.") : Task.FromResult(true),
            error => error is InvalidOperationException,
            TimeSpan.FromMilliseconds(500), TimeSpan.FromMinutes(1),
            _ => Task.CompletedTask);

        Assert.True(result);
        Assert.Equal(3, tries);
    }

    [Fact]
    public async Task ADialogBlockedPastTheLimitIsALoudTimeout()
    {
        await Assert.ThrowsAsync<TimeoutException>(() => ContentDialogQueue.ShowWhenFreeAsync(
            () => true,
            () => Task.FromResult(0),
            _ => false,
            TimeSpan.FromSeconds(1), TimeSpan.FromSeconds(3),
            _ => Task.CompletedTask));
    }

    [Fact]
    public async Task AnyOtherErrorFromShowIsNotSwallowed()
    {
        await Assert.ThrowsAsync<ArgumentException>(() => ContentDialogQueue.ShowWhenFreeAsync<int>(
            () => false,
            () => throw new ArgumentException("bad dialog"),
            error => error is InvalidOperationException,
            TimeSpan.FromSeconds(1), TimeSpan.FromSeconds(3),
            _ => Task.CompletedTask));
    }
}
