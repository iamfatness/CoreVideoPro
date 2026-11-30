using CommunityToolkit.Mvvm.ComponentModel;
using CoreVideoPro.Control;
using CoreVideoPro.WinUI.Models;

namespace CoreVideoPro.WinUI.Services;

/// <summary>A surface that can select and reveal one object of its kind (P6). <see cref="RevealAsync"/> returns
/// null when the object is selected and scrolled into view, else the refusal text the operator sees.</summary>
public interface IEditRevealSurface
{
    EditTargetKind Kind { get; }
    Task<string?> RevealAsync(string id);
}

/// <summary>Everything <see cref="EditNavigationService"/> may touch. It deliberately has no Take, Show or
/// Hide member and <see cref="ActiveSceneId"/> is read-only, so navigation can never change Program.</summary>
public interface IEditNavigationHost
{
    StudioTab ActiveTab { get; set; }
    string GraphicsMode { get; set; }
    string AudioTabMode { get; }
    void SetAudioTabMode(string mode);
    string PreviewSceneId { get; }
    string ActiveSceneId { get; }
    /// <summary>Cue a scene to Preview, through the same command the scene rail uses. Like a rail click, this pauses Magic Scene
    /// Set &amp; Forget (automation would otherwise re-cue Preview and Take over the edit); the service makes that pause visible and
    /// Back restores it.</summary>
    void CueScene(string sceneId);
    /// <summary>True while Magic Scene Set &amp; Forget is driving the show.</summary>
    bool AutomationRunning { get; }
    /// <summary>Turn Set &amp; Forget back on (Back after an edit cue paused it).</summary>
    void ResumeAutomation();
    bool SceneExists(string id);
    bool RowExists(string id);
    /// <summary>Open a design in the Designer. Null when opened, else the reason; an unknown id gives
    /// <c>"No design '&lt;id&gt;'."</c> and changes nothing.</summary>
    Task<string?> OpenDesignAsync(string designId);
    int? ResolveSourceSlot(string id);
    string? ResolveAudioChannel(string id);
    void SetStatus(string text);
    event Action<StudioTab>? ActiveTabChanged;
}

/// <summary>Where the operator started before the first Edit… jump. <see cref="SceneCuedByEdit"/> is the scene
/// the jump chain cued to Preview (null when none), so Back re-cues <see cref="PreviewSceneId"/> only while
/// Preview still shows that scene. <see cref="ResumeAutomation"/> is true when an edit cue paused Set &amp; Forget, so Back turns it
/// back on when it re-cues (navigation never changes the automation mode silently).</summary>
public sealed record EditReturnPoint(StudioTab Tab, string GraphicsMode, string AudioTabMode, string PreviewSceneId, string? SceneCuedByEdit,
    WeakReference<object>? Focus, bool ResumeAutomation = false);

/// <summary>P6 jump-to-edit: opens an <see cref="EditLink"/> on the surface that edits it and keeps ONE return
/// point (where the operator started), so Back goes home in one step. Back restores the tab and modes and
/// re-cues the old Preview only when Preview has not changed since the jump; it never overwrites a later
/// operator choice and never touches Program. Spec section 6.6.</summary>
public sealed partial class EditNavigationService : ObservableObject
{
    private const string ModeManage = "manage", ModeDesign = "design", AudioShow = "show";
    public const string AutomationPausedStatus = "Automation paused for editing. Back resumes Set & Forget.",
        AutomationPausedNoBackStatus = "Automation paused for editing. Turn Set & Forget back on in Automation.",
        AutomationResumedStatus = "Set & Forget resumed.",
        AutomationStaysPausedStatus = "Automation stays paused: Preview changed after the edit. Turn Set & Forget back on in Automation.";
    private readonly IEditNavigationHost _host;
    private readonly Dictionary<EditTargetKind, IEditRevealSurface> _surfaces = [];
    private (EditTargetKind Kind, string Id)? _pending;
    private StudioTab? _target;
    private int _selfNavigation;
    private int _generation;
    private EditReturnPoint? _returnPoint;

    [ObservableProperty] private bool _canGoBack;
    [ObservableProperty] private string _backLabel = "";

    public EditNavigationService(IEditNavigationHost host)
    {
        _host = host;
        _host.ActiveTabChanged += OnHostTabChanged;
    }

    /// <summary>The one return point, or null when Back has nothing to do. The view reads its
    /// <see cref="EditReturnPoint.Focus"/> before calling <see cref="Back"/>.</summary>
    public EditReturnPoint? ReturnPoint
    {
        get => _returnPoint;
        private set
        {
            _returnPoint = value;
            CanGoBack = value is not null;
            BackLabel = value is null ? "" : "Back to " + TabLabel(value.Tab);
        }
    }

    /// <summary>The label of the nav button that selects <paramref name="tab"/>. Mind the naming trap: the
    /// "Sources" button selects <see cref="StudioTab.Inputs"/>; <see cref="StudioTab.Sources"/> is Scenes.</summary>
    public static string TabLabel(StudioTab tab) => tab switch
    {
        StudioTab.Studio => "Studio",
        StudioTab.Settings => "Zoom",
        StudioTab.Sources => "Scenes",
        StudioTab.Inputs => "Sources",
        StudioTab.Routing => "Routing",
        StudioTab.Overlays => "Graphics",
        StudioTab.Audio => "Audio",
        StudioTab.Media => "Media",
        StudioTab.Automation => "Automation",
        StudioTab.OhgShow => "OHG Show",
        StudioTab.Comms => "Comms",
        _ => tab.ToString(),
    };

    public static StudioTab LandingTab(EditTargetKind kind) => kind switch
    {
        EditTargetKind.Source => StudioTab.Inputs,
        EditTargetKind.Scene => StudioTab.Sources,
        EditTargetKind.GraphicRow or EditTargetKind.Design => StudioTab.Overlays,
        EditTargetKind.Audio => StudioTab.Audio,
        _ => throw new ArgumentOutOfRangeException(nameof(kind)),
    };

    public void Register(IEditRevealSurface surface)
    {
        _surfaces[surface.Kind] = surface;
        if (_pending is { } pending && pending.Kind == surface.Kind)
        {
            _pending = null;
            _ = DeliverAsync(surface, pending.Id);
        }
    }

    public void Unregister(IEditRevealSurface surface)
    {
        if (_surfaces.TryGetValue(surface.Kind, out var current) && ReferenceEquals(current, surface))
            _surfaces.Remove(surface.Kind);
    }

    public async Task<ControlInvokeResult> OpenAsync(EditLink link, object? focusOrigin = null)
    {
        var id = link.Id;
        var revealId = id;
        // 1. Validate first: an unknown target is refused and nothing changes.
        switch (link.Kind)
        {
            case EditTargetKind.Source:
                // The validated slot is the identity. A roster refresh between validation and delivery (a pending reveal waits
                // for the Sources surface to register) can rename or clear the source id; addressing the slot never goes stale.
                if (_host.ResolveSourceSlot(id) is not { } slot) return Refuse($"No Show Input holds '{id}'.");
                revealId = "input-" + slot;
                break;
            case EditTargetKind.Scene when !_host.SceneExists(id):
                return Refuse($"No scene '{id}'.");
            case EditTargetKind.GraphicRow when !_host.RowExists(id):
                return Refuse($"No graphics row '{id}'.");
            case EditTargetKind.Audio:
                if (_host.ResolveAudioChannel(id) is not { } channel) return Refuse($"No audio channel '{id}'.");
                revealId = channel;
                break;
        }

        var tab = LandingTab(link.Kind);
        var generation = ++_generation;
        _pending = null;
        // 2. One return point: captured only when leaving a non-target tab with none held.
        var captured = _host.ActiveTab != tab && _returnPoint is null ? Capture(focusOrigin) : null;

        if (link.Kind == EditTargetKind.Design)
        {
            // The design's own open is its validation and its reveal; a refusal commits nothing.
            var refusal = await _host.OpenDesignAsync(id);
            if (refusal is not null) return Refuse(refusal);
            if (generation != _generation) return ControlInvokeResult.Success;
        }

        if (captured is not null) ReturnPoint = captured;
        _target = tab;
        // 3. Tab and mode from the landing table.
        _selfNavigation++;
        try
        {
            switch (link.Kind)
            {
                case EditTargetKind.GraphicRow when _host.GraphicsMode != ModeManage: _host.GraphicsMode = ModeManage; break;
                case EditTargetKind.Design when _host.GraphicsMode != ModeDesign: _host.GraphicsMode = ModeDesign; break;
                case EditTargetKind.Audio when _host.AudioTabMode != AudioShow: _host.SetAudioTabMode(AudioShow); break;
            }
            _host.ActiveTab = tab;
        }
        finally { _selfNavigation--; }
        if (link.Kind == EditTargetKind.Scene) CueForEdit(id);
        if (link.Kind == EditTargetKind.Design) return ControlInvokeResult.Success;

        // 4. Reveal after the newly visible tab has had a chance to measure, or hold the id until its surface registers.
        if (!_surfaces.ContainsKey(link.Kind))
        {
            _pending = (link.Kind, revealId);
            return ControlInvokeResult.Success;
        }
        await Task.Yield();
        if (generation != _generation) return ControlInvokeResult.Success; // a newer link or Back superseded this one
        if (!_surfaces.TryGetValue(link.Kind, out var surface))
        {
            _pending = (link.Kind, revealId);
            return ControlInvokeResult.Success;
        }
        // 5. A surface refusal is shown; the tab stays and Back stays available.
        var reason = await RevealSafelyAsync(surface, revealId);
        return reason is null ? ControlInvokeResult.Success : Refuse(reason);
    }

    public ControlInvokeResult Back()
    {
        if (_returnPoint is not { } point) return ControlInvokeResult.Fail("Nothing to go back to.");
        _generation++;
        _pending = null;
        _selfNavigation++;
        try
        {
            if (_host.GraphicsMode != point.GraphicsMode) _host.GraphicsMode = point.GraphicsMode;
            if (_host.AudioTabMode != point.AudioTabMode) _host.SetAudioTabMode(point.AudioTabMode);
            _host.ActiveTab = point.Tab;
        }
        finally { _selfNavigation--; }
        // Re-cue only while Preview still shows what the jump cued: a later operator choice always wins.
        var recue = point.SceneCuedByEdit is { } cued && _host.PreviewSceneId == cued
            && point.PreviewSceneId != cued && _host.SceneExists(point.PreviewSceneId);
        if (recue) _host.CueScene(point.PreviewSceneId);
        // An edit cue that paused Set & Forget is undone together with the cue; if the operator has since chosen Preview, say so.
        if (point.ResumeAutomation && !_host.AutomationRunning)
        {
            if (recue) { _host.ResumeAutomation(); _host.SetStatus(AutomationResumedStatus); }
            else _host.SetStatus(AutomationStaysPausedStatus);
        }
        Clear();
        return ControlInvokeResult.Success;
    }

    private void CueForEdit(string sceneId)
    {
        if (_host.PreviewSceneId == sceneId) return;
        // The jump chain owns Preview while it still shows what the chain left there (the start, or its last cue).
        var owned = _returnPoint is { } point && _host.PreviewSceneId == (point.SceneCuedByEdit ?? point.PreviewSceneId);
        var wasRunning = _host.AutomationRunning;
        _host.CueScene(sceneId);
        var paused = wasRunning && !_host.AutomationRunning;
        if (owned && _host.PreviewSceneId == sceneId)
            ReturnPoint = _returnPoint! with { SceneCuedByEdit = sceneId, ResumeAutomation = _returnPoint!.ResumeAutomation || paused };
        // Never silent: the cue's own "queued on preview" line is replaced by the pause, and the line says how it comes back.
        if (paused) _host.SetStatus(_returnPoint is { ResumeAutomation: true } ? AutomationPausedStatus : AutomationPausedNoBackStatus);
    }

    private EditReturnPoint Capture(object? focusOrigin) =>
        new(_host.ActiveTab, _host.GraphicsMode, _host.AudioTabMode, _host.PreviewSceneId, null,
            focusOrigin is null ? null : new WeakReference<object>(focusOrigin));

    private void OnHostTabChanged(StudioTab tab)
    {
        if (_selfNavigation > 0) return;
        if (tab != _target) _pending = null;
        if (_returnPoint is { } point && tab != point.Tab && tab != _target) Clear();
    }

    private void Clear()
    {
        ReturnPoint = null;
        _target = null;
    }

    private ControlInvokeResult Refuse(string reason)
    {
        _host.SetStatus(reason);
        return ControlInvokeResult.Fail(reason);
    }

    private async Task DeliverAsync(IEditRevealSurface surface, string id)
    {
        if (await RevealSafelyAsync(surface, id) is { } reason) _host.SetStatus(reason);
    }

    private static async Task<string?> RevealSafelyAsync(IEditRevealSurface surface, string id)
    {
        try { return await surface.RevealAsync(id); }
        catch (Exception ex) when (ex is not OutOfMemoryException) { return "Could not show it: " + ex.Message; }
    }
}
