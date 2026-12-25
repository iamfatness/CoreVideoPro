using System.Globalization;
using System.Windows.Input;
using CoreVideoPro.Control;
using CoreVideoPro.Control.Gateway;
using CoreVideoPro.WinUI.ViewModels;

namespace CoreVideoPro.WinUI.Services;

/// <summary>One person in the Studio Remote flyout: role tag, name, <c>SWITCHER</c> on the lease holder, otherwise how many
/// pages they have open or <c>account</c>; Release on the lease holder, Revoke on an invite.</summary>
public sealed record RemotePersonRow(
    string Id,
    string RoleTag,
    string Name,
    bool IsSwitcher,
    string Detail,
    bool CanRelease,
    bool CanRevoke,
    string RevokeLabel,
    ICommand ReleaseCommand,
    ICommand RevokeCommand)
{
    public bool HasDetail => Detail.Length > 0;
    public bool IsNotSwitcher => !IsSwitcher;
    public string AccessibleName => IsSwitcher ? $"{RoleTag} {Name}, switcher{(HasDetail ? ", " + Detail : "")}" : $"{RoleTag} {Name}, {Detail}";
    public string ReleaseAccessibleName => $"Release {Name}'s switcher";
    public string RevokeAccessibleName => RevokeLabel == RemoteChipPresenter.ConfirmRevokeLabel ? $"Confirm revoke {Name}'s invite" : $"Revoke {Name}'s invite";
}

/// <summary>One line of LAST REMOTE ACTIONS: local time, role tag, short label.</summary>
public sealed record RemoteActionRow(string Time, string RoleTag, string Label);

/// <summary>
/// The Studio top bar's REMOTE chip and its flyout (owner-approved mockup 2026-12-24 "RemoteOpen"). Pure projection of the
/// gateway link, its presence frame, the switcher lease and the remote action ring:
/// <list type="bullet">
/// <item>Hidden while Remote is off or not connected, and while nobody is connected (unless a remote client still holds the
/// lease, so the operator can always see and clear it).</item>
/// <item><c>REMOTE · n</c> while people are connected; solid <c>REMOTE TD · name</c> while a remote client holds the lease.</item>
/// <item>The flyout: <c>REMOTE · SHOW</c>, <c>n connected</c>, one row per person, the last remote actions, and Take back
/// control (Release control once the local operator holds it).</item>
/// </list>
/// UI thread only. <see cref="Apply"/> returns true only when something shown changed.
/// </summary>
public sealed class RemoteChipPresenter
{
    public const string ConfirmRevokeLabel = "Confirm";
    public const int ActionRows = 5;
    /// <summary>A Revoke press arms the row; a second press within this window revokes.</summary>
    public static readonly TimeSpan RevokeConfirmWindow = TimeSpan.FromSeconds(5);

    private readonly ICommand _release;
    private readonly ICommand _revoke;
    private string _signature = "";
    private (string Id, DateTimeOffset At)? _revokeArmed;

    public RemoteChipPresenter(ICommand release, ICommand revoke)
    {
        _release = release;
        _revoke = revoke;
    }

    public bool ChipVisible { get; private set; }
    /// <summary>A remote client holds the switcher lease: the chip is solid.</summary>
    public bool ChipSwitching { get; private set; }
    public string ChipText { get; private set; } = "";
    public string ChipAccessibleName { get; private set; } = "";
    public string Header { get; private set; } = "REMOTE";
    public string ConnectedText { get; private set; } = "";
    public IReadOnlyList<RemotePersonRow> People { get; private set; } = [];
    public IReadOnlyList<RemoteActionRow> Actions { get; private set; } = [];
    public bool HasActions => Actions.Count > 0;
    /// <summary>The local operator holds the lease: the bottom button releases it instead.</summary>
    public bool LocalHoldsSwitcher { get; private set; }
    public string TakeBackLabel => LocalHoldsSwitcher ? "Release control" : "Take back control";

    /// <summary>Projects one view. <paramref name="toLocal"/> converts a UTC time to the operator's clock (tests pin it).</summary>
    public bool Apply(bool linkConnected, string? showId, IReadOnlyList<GatewayPresenceClient> presence, ControlLeaseState? lease,
        IReadOnlyList<ControlRemoteAction> actions, DateTimeOffset now, Func<DateTimeOffset, DateTimeOffset>? toLocal = null)
    {
        toLocal ??= at => at.ToLocalTime();
        if (_revokeArmed is { } armed && (now - armed.At > RevokeConfirmWindow || !presence.Any(p => p.Id == armed.Id))) _revokeArmed = null;

        var remoteHolder = lease is { Local: false } ? lease : null;
        var people = new List<RemotePersonRow>();
        foreach (var person in presence)
        {
            var id = person.Id ?? "";
            var holds = remoteHolder is not null && id.Length > 0 && id == remoteHolder.HolderId;
            people.Add(Row(id, person.Role, person.Name, holds, holds ? "" : Detail(person), person.IsInvite));
        }

        // A holder who left keeps the lease (no expiry): still listed, so Release is always reachable.
        if (remoteHolder is not null && !presence.Any(p => p.Id == remoteHolder.HolderId))
        {
            people.Insert(0, Row(remoteHolder.HolderId, remoteHolder.Role, remoteHolder.HolderName, true, "not connected", false));
        }
        else
        {
            people = people.OrderByDescending(p => p.IsSwitcher).ToList(); // stable: the gateway's order otherwise
        }

        var visible = linkConnected && (presence.Count > 0 || remoteHolder is not null);
        var chip = remoteHolder is not null
            ? $"REMOTE {RoleTag(remoteHolder.Role)} · {remoteHolder.HolderName}"
            : $"REMOTE · {presence.Count}";
        var accessible = remoteHolder is not null
            ? $"Remote: {remoteHolder.HolderName} is switching, {presence.Count} connected"
            : $"Remote: {presence.Count} connected";
        var header = string.IsNullOrWhiteSpace(showId) ? "REMOTE" : $"REMOTE · {showId.Trim().ToUpperInvariant()}";
        var connected = $"{presence.Count} connected";
        var actionRows = actions.Take(ActionRows)
            .Select(a => new RemoteActionRow(toLocal(a.At).ToString("HH:mm:ss", CultureInfo.InvariantCulture), RoleTag(a.Role), a.Label))
            .ToList();
        var localHolds = lease is { Local: true };

        var signature = string.Join("\u001f", new[]
        {
            visible ? "1" : "0", remoteHolder is not null ? "1" : "0", chip, accessible, header, connected, localHolds ? "1" : "0",
            string.Join("\u001e", people.Select(p => $"{p.Id}|{p.RoleTag}|{p.Name}|{p.IsSwitcher}|{p.Detail}|{p.CanRelease}|{p.CanRevoke}|{p.RevokeLabel}")),
            string.Join("\u001e", actionRows.Select(a => $"{a.Time}|{a.RoleTag}|{a.Label}")),
        });
        if (signature == _signature) return false;
        _signature = signature;
        ChipVisible = visible;
        ChipSwitching = remoteHolder is not null;
        ChipText = chip;
        ChipAccessibleName = accessible;
        Header = header;
        ConnectedText = connected;
        People = people;
        Actions = actionRows;
        LocalHoldsSwitcher = localHolds;
        return true;
    }

    /// <summary>A Revoke press on <paramref name="id"/>. The first press arms the row (its button reads Confirm); a second press
    /// within <see cref="RevokeConfirmWindow"/> returns true: revoke now. Call <see cref="Apply"/> after it to show the change.</summary>
    public bool PressRevoke(string id, DateTimeOffset now)
    {
        if (string.IsNullOrEmpty(id)) return false;
        if (_revokeArmed is { } armed && armed.Id == id && now - armed.At <= RevokeConfirmWindow)
        {
            _revokeArmed = null;
            return true;
        }
        _revokeArmed = (id, now);
        _signature = ""; // the label changes on the next Apply
        return false;
    }

    /// <summary>TD, A1, A2, GFX, PRODUCER, EIC, TALENT (the Settings > Remote labels, upper-cased).</summary>
    public static string RoleTag(string? role) => RemoteCrewRow.RoleLabel(role ?? "").ToUpperInvariant();

    /// <summary><c>account</c> for a signed-in person, else <c>1 page</c> / <c>n pages</c>.</summary>
    public static string Detail(GatewayPresenceClient person) =>
        person.Via == "account" ? "account" : person.Pages == 1 ? "1 page" : $"{person.Pages} pages";

    private RemotePersonRow Row(string id, string role, string name, bool holds, string detail, bool invite) =>
        new(id, RoleTag(role), name, holds, detail, holds && id.Length > 0, invite,
            _revokeArmed is { } armed && armed.Id == id ? ConfirmRevokeLabel : "Revoke", _release, _revoke);
}
