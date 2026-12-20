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

    /// <summary>For an action that takes one JSON object (<see cref="ExemptParam"/>): it is outside the lease only for a call whose
    /// object carries nothing but these content fields (an allow-list, third review of #1500: it fails closed). Any other field, known
    /// or not, a value outside a field's <see cref="ControlExemptField.Values"/>, or an argument that is not a JSON object covers the
    /// call, and so does judging the action without its arguments. Exported in the manifest and generated into the gateway and pages.</summary>
    public IReadOnlyList<ControlExemptField>? ExemptFields { get; init; }

    /// <summary>This exempt action acts on a graphics target (a playlist row, instance or feed row) that CVP must resolve at dispatch: a
    /// target that drives the switcher (Tile names, scene ties, a slot group) makes the call a switcher call
    /// (<see cref="IControlLeaseTargets"/>). Only these actions are ever resolved; never audio, reads or control actions.</summary>
    public bool TargetChecked { get; init; }

    /// <summary>The parameter <see cref="ExemptFields"/> applies to: its JSON object's fields. Null: the fields are the action's own
    /// positional parameters (values only: a value outside a field's <see cref="ControlExemptField.Values"/>, or more arguments than the
    /// action takes, covers the call).</summary>
    public string? ExemptParam { get; init; }

    /// <summary>Changes nothing; it only answers with data. Never covered by the lease, and a reply that changes nothing publishes no
    /// frame. The one copy of the reads (<see cref="ControlLease.ReadOnlyActionIds"/> is derived from it).</summary>
    public bool ReadOnly { get; init; }
}

/// <summary>One content field of <see cref="ControlAction.ExemptFields"/>; when <paramref name="Values"/> is given, the field must
/// equal one of them.</summary>
public sealed record ControlExemptField(string Name, IReadOnlyList<string>? Values = null);
