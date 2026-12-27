using System.Diagnostics;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// The one way the in-app probes open a menu or flyout (#1646, after #1624). A single <c>ShowAt</c> can be dropped: a previous
/// popup is still closing, the owner was recycled by a list between lookups, or the owner is not loaded yet. Every probe that
/// opened a menu with one ShowAt and one wait was a CI flake waiting to happen ("menu did not open after 'Cue'").
/// <see cref="OpenAsync{TFlyout}"/> looks the owner up again on every attempt, shows the flyout, waits up to
/// <see cref="Attempt"/> for it to be usable, closes it and retries, for at most <see cref="Total"/>; then it throws naming
/// what it was opening, the attempts, the time and what it last saw. Never use it to prove a menu does NOT open.
/// </summary>
internal static class ProbeMenus
{
    public static readonly TimeSpan Attempt = TimeSpan.FromSeconds(1);
    public static readonly TimeSpan Total = TimeSpan.FromSeconds(8);

    /// <summary>Opens <paramref name="flyoutOf"/>(owner) on the element <paramref name="owner"/> returns and waits for
    /// <paramref name="ready"/>. <paramref name="beforeShow"/> runs on the owner before each ShowAt (focus, for example);
    /// <paramref name="show"/> replaces the plain ShowAt (placement options).</summary>
    public static async Task<TFlyout> OpenAsync<TFlyout>(string what, Func<FrameworkElement?> owner, Func<FrameworkElement, TFlyout?> flyoutOf,
        Func<TFlyout, bool> ready, Func<TFlyout, string>? describe = null, Action<FrameworkElement>? beforeShow = null,
        Action<TFlyout, FrameworkElement>? show = null) where TFlyout : FlyoutBase
    {
        var watch = Stopwatch.StartNew();
        var attempts = 0;
        var last = "no attempt";
        while (watch.Elapsed < Total)
        {
            attempts++;
            var element = owner();
            if (element is null || !element.IsLoaded || element.XamlRoot is null)
            {
                last = element is null ? "owner not found" : $"owner loaded {element.IsLoaded}, in a window {element.XamlRoot is not null}";
                await Task.Delay(100);
                continue;
            }
            var flyout = flyoutOf(element);
            if (flyout is null) { last = $"owner {element.GetType().Name} has no flyout"; await Task.Delay(100); continue; }
            if (flyout.IsOpen) await CloseQuietlyAsync(flyout);
            beforeShow?.Invoke(element);
            if (show is null) flyout.ShowAt(element); else show(flyout, element);
            var attempt = Stopwatch.StartNew();
            while (attempt.Elapsed < Attempt)
            {
                if (flyout.IsOpen && ready(flyout)) return flyout;
                await Task.Delay(20);
            }
            last = $"open {flyout.IsOpen}, owner {element.GetType().Name} {element.ActualWidth:F0}x{element.ActualHeight:F0}"
                + (describe is null ? "" : ", " + describe(flyout));
            await CloseQuietlyAsync(flyout);
            await Task.Delay(150);
        }
        throw new InvalidOperationException($"{what}: the menu did not open after {attempts} attempts in {watch.Elapsed.TotalSeconds:F1} s; last: {last}");
    }

    /// <summary>A context menu (the owner's <c>ContextFlyout</c>, or <paramref name="flyoutOf"/>) open with items. Add
    /// <paramref name="ready"/> to wait for something more specific.</summary>
    public static Task<MenuFlyout> OpenContextMenuAsync(string what, Func<FrameworkElement?> owner, Func<MenuFlyout, bool>? ready = null,
        Func<FrameworkElement, MenuFlyout?>? flyoutOf = null, Action<FrameworkElement>? beforeShow = null) =>
        OpenAsync(what, owner, flyoutOf ?? (element => element.ContextFlyout as MenuFlyout),
            flyout => flyout.Items.Count > 0 && (ready?.Invoke(flyout) ?? true), Describe, beforeShow);

    /// <summary>Opens the menu and returns its loaded top-level item whose text starts with <paramref name="textStart"/>.</summary>
    public static async Task<(MenuFlyoutItem Item, MenuFlyout Menu)> ItemAsync(string what, Func<FrameworkElement?> owner, string textStart,
        Func<FrameworkElement, MenuFlyout?>? flyoutOf = null)
    {
        var menu = await OpenContextMenuAsync($"{what} ('{textStart}')", owner, flyout => Find(flyout, textStart) is { IsLoaded: true }, flyoutOf);
        return (Find(menu, textStart)!, menu);
    }

    /// <summary>A click flyout whose content is a panel built by the code under test: open once its content is loaded.</summary>
    public static Task<Flyout> OpenFlyoutAsync(string what, FrameworkElement owner, Flyout flyout) =>
        OpenAsync(what, () => owner, _ => flyout, f => f.Content is FrameworkElement { IsLoaded: true },
            f => $"content {(f.Content as FrameworkElement)?.GetType().Name ?? "none"} loaded {(f.Content as FrameworkElement)?.IsLoaded}");

    /// <summary>Hides <paramref name="flyout"/> and waits (bounded) until it reports closed.</summary>
    public static async Task CloseAsync(FlyoutBase flyout, string what)
    {
        if (!flyout.IsOpen) return;
        flyout.Hide();
        var watch = Stopwatch.StartNew();
        while (flyout.IsOpen)
        {
            if (watch.Elapsed > TimeSpan.FromSeconds(3)) throw new InvalidOperationException($"{what}: the menu did not close within 3 s");
            await Task.Delay(20);
        }
    }

    public static string Describe(MenuFlyout flyout) =>
        $"items [{string.Join(" | ", flyout.Items.Select(i => (i as MenuFlyoutItem)?.Text ?? (i as MenuFlyoutSubItem)?.Text ?? (i is MenuFlyoutSeparator ? "—" : i.GetType().Name)))}]";

    private static MenuFlyoutItem? Find(MenuFlyout flyout, string textStart) =>
        flyout.Items.OfType<MenuFlyoutItem>().FirstOrDefault(i => i.Text.StartsWith(textStart, StringComparison.Ordinal));

    private static async Task CloseQuietlyAsync(FlyoutBase flyout)
    {
        if (!flyout.IsOpen) return;
        flyout.Hide();
        var watch = Stopwatch.StartNew();
        while (flyout.IsOpen && watch.ElapsedMilliseconds < 1000) await Task.Delay(20);
    }
}
