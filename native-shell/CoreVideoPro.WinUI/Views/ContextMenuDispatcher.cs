using CoreVideoPro.Control;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml;

namespace CoreVideoPro.WinUI.Views;

/// <summary>Where a menu item's action id goes.</summary>
public enum ContextMenuRoute { None, Edit, Local, Playout }

/// <summary>The one dispatcher for every context menu item (P6 Task 7). <c>ui.edit.open</c> / <c>ui.edit.back</c> go to
/// <c>studio.EditNavigation</c>, the same service the control surface calls; a <c>local.*</c> id goes to the owning control's
/// handler; anything else goes to the control-surface action through the operator path
/// (<see cref="GraphicsPlayoutActions.InvokeFromOperatorAsync"/>: the same actions as <c>InvokeAsync</c> plus the operator's
/// confirmations, Clear all and hiding several graphics of a row, and the menu's labelled direction guard). A refusal is shown
/// in <c>studio.CommandStatus</c> (and the owner's own status line when given), never as a modal.</summary>
internal static class ContextMenuDispatcher
{
    public const string EditOpen = "ui.edit.open", EditBack = "ui.edit.back", LocalPrefix = "local.";
    public const string ConfirmBody = "This can't be undone.", ConfirmButton = "Remove";

    /// <summary>The <c>edit://</c> link an Edit… item carries as its one argument.</summary>
    public static string Link(EditTargetKind kind, string id) => new EditLink(kind, id).Format();

    public static ContextMenuRoute RouteOf(string? actionId) => actionId switch
    {
        null or "" => ContextMenuRoute.None,
        EditOpen or EditBack => ContextMenuRoute.Edit,
        _ when actionId.StartsWith(LocalPrefix, StringComparison.Ordinal) => ContextMenuRoute.Local,
        _ => ContextMenuRoute.Playout,
    };

    /// <summary>The confirmation title of a destructive item: its label without the trailing ellipsis.</summary>
    public static string ConfirmTitle(GraphicsMenuItem item) => item.Text.TrimEnd('…');

    /// <summary>Runs <paramref name="item"/>. <paramref name="before"/> runs first for anything that is not an Edit jump (a control
    /// flushes pending edits there, or returns false to stop with its own message). <paramref name="report"/> also receives a refusal.
    /// <paramref name="focusOrigin"/> is the element focus returns to on Back after an Edit… jump.</summary>
    public static async Task<ControlInvokeResult> InvokeAsync(StudioViewModel studio, XamlRoot? root, GraphicsMenuItem item,
        IReadOnlyDictionary<string, Func<IReadOnlyList<object?>, Task>> local, Func<GraphicsMenuItem, Task<bool>>? before = null,
        Action<string>? report = null, object? focusOrigin = null)
    {
        var route = RouteOf(item.ActionId);
        if (!item.Enabled || item.Separator || item.Children is not null || route == ContextMenuRoute.None) return ControlInvokeResult.Success;
        var id = item.ActionId!;
        try
        {
            if (item.Confirm)
            {
                var title = ConfirmTitle(item);
                if (root is null) return Refuse(studio, report, $"{title} needs the window open to ask first.");
                var answer = await GraphicsConfirm.AskAsync(root, title, ConfirmBody, ConfirmButton);
                if (answer == GraphicsConfirmAnswer.Blocked) return Refuse(studio, report, GraphicsConfirm.BlockedReason(title.ToLowerInvariant()));
                if (answer == GraphicsConfirmAnswer.Declined) return ControlInvokeResult.Success;
            }
            var args = item.Args ?? [];
            if (route != ContextMenuRoute.Edit && before is not null && !await before(item)) return ControlInvokeResult.Success;
            ControlInvokeResult result;
            switch (route)
            {
                case ContextMenuRoute.Edit when id == EditBack:
                    result = studio.EditNavigation.Back();
                    break;
                case ContextMenuRoute.Edit:
                    result = EditLink.TryParse(args.Count > 0 ? args[0] as string : null, out var link, out var linkError)
                        ? await studio.EditNavigation.OpenAsync(link!, focusOrigin)
                        : ControlInvokeResult.Fail(linkError!);
                    if (result.Ok && item.DesignRowId is { } rowId) studio.AttachOpenDesignToRow(rowId);
                    break;
                case ContextMenuRoute.Local:
                    if (!local.TryGetValue(id, out var handler)) { result = ControlInvokeResult.Fail($"{item.Text} is not available here."); break; }
                    await handler(args);
                    result = ControlInvokeResult.Success;
                    break;
                default:
                    result = await GraphicsPlayoutActions.InvokeFromOperatorAsync(studio, root, id, [.. args]);
                    break;
            }
            return result.Ok ? result : Refuse(studio, report, result.Error ?? "Refused.");
        }
        catch (Exception ex)
        {
            // Every exception: this runs under an async-void click handler, where an unhandled one crashes the app.
            LogFailure($"context menu '{item.Text}' ({id})", ex);
            return Refuse(studio, report, ex.Message);
        }
    }

    /// <summary>Runs a menu click's work so nothing escapes the async-void handler: any exception is logged to launch.log and
    /// reported (the status line) instead of crashing the app.</summary>
    public static async Task RunGuardedAsync(Func<Task> work, Action<string>? report)
    {
        try { await work(); }
        catch (Exception ex)
        {
            LogFailure("context menu click", ex);
            try { report?.Invoke(ex.Message); } catch { }
        }
    }

    private static void LogFailure(string context, Exception ex)
    {
        try { LaunchLog.WriteException(context, ex); } catch { }
    }

    private static ControlInvokeResult Refuse(StudioViewModel studio, Action<string>? report, string reason)
    {
        studio.CommandStatus = reason;
        report?.Invoke(reason);
        return ControlInvokeResult.Fail(reason);
    }
}
