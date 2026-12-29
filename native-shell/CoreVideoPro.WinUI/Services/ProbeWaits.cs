using System.Diagnostics;
using System.Runtime.CompilerServices;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// The one way the in-app probes wait (#1661, after #1646's <see cref="ProbeMenus"/>). Every wait is bounded and, when it runs
/// out, says where it was (probe file and line), what it was waiting for (the step, or the condition's source text), how long
/// it waited, what it saw, and how often it re-triggered. A wait whose trigger can be dropped (a focus request on an element
/// that is not ready yet, a layout pass) passes <c>retrigger</c>, which runs again once a second until the condition holds.
/// Never re-trigger the product behaviour under test (focus RETURNING to an owner after a menu closes, a navigation result):
/// those only wait, longer, and report.
/// </summary>
internal static class ProbeWaits
{
    /// <summary>Default bound. CI runners are slow and shared; a passing wait returns as soon as its condition holds.</summary>
    public static readonly TimeSpan DefaultTimeout = TimeSpan.FromSeconds(20);
    public static readonly TimeSpan RetriggerEvery = TimeSpan.FromSeconds(1);

    /// <summary>Waits for <paramref name="ready"/>; throws a precise <see cref="ProbeTimeoutException"/> when <paramref name="timeout"/> runs out.</summary>
    public static async Task UntilAsync(Func<bool> ready, string? step = null, Func<string>? seen = null, Action? retrigger = null,
        TimeSpan? timeout = null, [CallerArgumentExpression(nameof(ready))] string condition = "",
        [CallerFilePath] string file = "", [CallerLineNumber] int line = 0)
    {
        var (ok, elapsed, retriggers) = await PollAsync(ready, retrigger, timeout ?? DefaultTimeout);
        if (ok) return;
        string observed;
        try { observed = seen is null ? "" : "; saw " + seen(); }
        catch (Exception ex) when (ex is not OutOfMemoryException) { observed = "; describing what it saw threw " + ex.GetType().Name; }
        throw new ProbeTimeoutException($"{Where(file, line)}: timed out after {elapsed.TotalSeconds:F1} s waiting for {step ?? Clean(condition)}"
            + observed + (retrigger is null ? "" : $"; re-triggered {retriggers} times"));
    }

    /// <summary>The bool form, for a caller that turns a stall into its own failure message.</summary>
    public static async Task<bool> SettlesAsync(Func<bool> ready, TimeSpan? timeout = null, Action? retrigger = null) =>
        (await PollAsync(ready, retrigger, timeout ?? TimeSpan.FromSeconds(8))).Ok;

    /// <summary>Gives <paramref name="element"/> focus and waits until it (or something inside it) holds it, asking again once a
    /// second: a Focus request on an element mid-layout or not yet loaded is refused or lost.</summary>
    public static Task FocusAsync(UIElement element, FocusState state = FocusState.Programmatic, string? what = null,
        [CallerArgumentExpression(nameof(element))] string expression = "", [CallerFilePath] string file = "", [CallerLineNumber] int line = 0)
    {
        bool Holds()
        {
            if (element.XamlRoot is null) return false;
            for (var current = FocusManager.GetFocusedElement(element.XamlRoot) as DependencyObject; current is not null; current = VisualTreeHelper.GetParent(current))
                if (ReferenceEquals(current, element)) return true;
            return false;
        }
        element.Focus(state);
        return UntilAsync(Holds, $"{what ?? Clean(expression)} to take {state} focus",
            () => $"loaded {(element as FrameworkElement)?.IsLoaded}, focused {(element.XamlRoot is null ? "no window" : FocusManager.GetFocusedElement(element.XamlRoot)?.GetType().Name ?? "nothing")}",
            () => element.Focus(state), file: file, line: line);
    }

    private static async Task<(bool Ok, TimeSpan Elapsed, int Retriggers)> PollAsync(Func<bool> ready, Action? retrigger, TimeSpan timeout)
    {
        var watch = Stopwatch.StartNew();
        var lastTrigger = TimeSpan.Zero;
        var retriggers = 0;
        while (!ready())
        {
            if (watch.Elapsed > timeout) return (ready(), watch.Elapsed, retriggers);
            if (retrigger is not null && watch.Elapsed - lastTrigger >= RetriggerEvery)
            {
                lastTrigger = watch.Elapsed;
                retriggers++;
                retrigger();
            }
            await Task.Delay(20);
        }
        return (true, watch.Elapsed, retriggers);
    }

    private static string Where(string file, int line) => $"{Path.GetFileNameWithoutExtension(file)}:{line}";

    private static string Clean(string condition)
    {
        var text = string.Join(' ', condition.Split((char[])['\r', '\n', '\t'], StringSplitOptions.RemoveEmptyEntries).Select(part => part.Trim()));
        if (text.StartsWith("() =>", StringComparison.Ordinal)) text = text[5..].Trim();
        return text.Length > 300 ? text[..300] + "…" : text;
    }
}

/// <summary>A probe wait that ran out. An <see cref="InvalidOperationException"/>, like every other probe failure, so existing
/// catches still see it.</summary>
internal sealed class ProbeTimeoutException(string message) : InvalidOperationException(message);
