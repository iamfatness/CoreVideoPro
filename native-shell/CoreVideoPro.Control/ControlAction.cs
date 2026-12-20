namespace CoreVideoPro.Control;

/// <summary>The wire type of a control-action parameter. Kept intentionally small so it
/// maps cleanly onto OSC type tags (i/f/s/T/F) and JSON.</summary>
public enum ControlParamType
{
    String,
    Int,
    Double,
    Bool
}

/// <summary>One typed parameter of a control action.</summary>
public sealed record ControlParam(
    string Name,
    ControlParamType Type,
    bool Required = true,
    string? Description = null);

/// <summary>A remotely-invocable operator action, identified by a STABLE dot-namespaced id
/// (e.g. <c>transport.take</c>) that is decoupled from the C# command method name. The id is
/// also the OSC address (with '.'→'/' and a leading '/cvp/'): <c>transport.take</c> ⇄
/// <c>/cvp/transport/take</c>. Params are positional (OSC args / JSON array order).</summary>
public sealed record ControlAction(
    string Id,
    string Title,
    string Description,
    IReadOnlyList<ControlParam> Params)
{
    public ControlAction(string id, string title, string description)
        : this(id, title, description, System.Array.Empty<ControlParam>())
    {
    }

    /// <summary>Covered by the switcher lease (remote protocol v0, section 1): while another remote client holds the lease this
    /// action fails with <c>lease-held</c>. True by default, so a new action is covered unless the registry marks it. False only for
    /// actions that change neither Program composition nor what the next Take does: audio, the lease actions, overlay graphics play
    /// in/out/update and authoring, and Q&amp;A (owner ruling 2026-12-20). Reads are never covered (<see cref="ControlLease.ReadOnlyActionIds"/>).
    /// Exported as <c>Switcher</c> in contracts/control.manifest.json, which the gateway and the pages are generated from.</summary>
    public bool Switcher { get; init; } = true;

    /// <summary>For an action that is not <see cref="Switcher"/> in itself: the arguments that make one call of it a switcher
    /// action (it then changes Preview or the next Take). Any one rule that matches covers the call. Exported as <c>SwitcherWhen</c>
    /// in the manifest and generated into the gateway and the pages, so every copy applies the same rule.</summary>
    public IReadOnlyList<ControlLeaseCondition>? SwitcherWhen { get; init; }

    /// <summary>Changes nothing; it only answers with data. Never covered by the lease, and a reply that changes nothing publishes no
    /// frame. The one copy of the reads (<see cref="ControlLease.ReadOnlyActionIds"/> is derived from it).</summary>
    public bool ReadOnly { get; init; }
}

/// <summary>One argument rule of <see cref="ControlAction.SwitcherWhen"/>: the string parameter <paramref name="Param"/> holds a JSON
/// object; the call is covered when its <paramref name="Field"/> is present (not null, empty, false or an empty list) and, when
/// <paramref name="Values"/> is given, equal to one of them. A parameter that is not a JSON object covers the call (never waved
/// through).</summary>
public sealed record ControlLeaseCondition(string Param, string Field, IReadOnlyList<string>? Values = null);
