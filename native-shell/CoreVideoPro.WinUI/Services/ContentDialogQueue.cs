namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// #1670 review: WinUI shows one ContentDialog per window at a time (a second <c>ShowAsync</c> throws). A dialog that arrives
/// while another is open (the import's Convert / Keep original while, say, a remove confirm is up) waits for it to close and
/// is then shown; it is never dropped. Our own dialogs are also shown one at a time. Free of WinUI types so it is tested
/// directly.
/// </summary>
public static class ContentDialogQueue
{
    private static readonly SemaphoreSlim Ours = new(1, 1);

    /// <summary>
    /// Shows a dialog once no other dialog is open. <paramref name="anotherDialogOpen"/> is checked before each try;
    /// <paramref name="isBusyError"/> recognises the error <c>ShowAsync</c> throws when one opened in between (retried too).
    /// Waits <paramref name="poll"/> between checks until <paramref name="giveUpAfter"/>; then throws <see cref="TimeoutException"/>.
    /// </summary>
    public static async Task<T> ShowWhenFreeAsync<T>(
        Func<bool> anotherDialogOpen,
        Func<Task<T>> show,
        Func<Exception, bool> isBusyError,
        TimeSpan poll,
        TimeSpan giveUpAfter,
        Func<TimeSpan, Task>? delay = null)
    {
        delay ??= Task.Delay;
        await Ours.WaitAsync().ConfigureAwait(true);
        try
        {
            var waited = TimeSpan.Zero;
            while (true)
            {
                if (!anotherDialogOpen())
                {
                    try
                    {
                        return await show().ConfigureAwait(true);
                    }
                    catch (Exception error) when (isBusyError(error))
                    {
                    }
                }
                if (waited >= giveUpAfter)
                {
                    throw new TimeoutException($"another dialog stayed open for {giveUpAfter.TotalSeconds:0} s");
                }
                await delay(poll).ConfigureAwait(true);
                waited += poll;
            }
        }
        finally
        {
            Ours.Release();
        }
    }
}
