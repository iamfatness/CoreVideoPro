using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels.ShowInputs;
using System.ComponentModel;

namespace CoreVideoPro.WinUI.ViewModels;

public sealed class ShowInputSlotViewModel : INotifyPropertyChanged
{
    private readonly ShowInputSlot _slot;
    private readonly Action _onChanged;
    private readonly Action<string?, string?> _onAudioDeviceChanged;
    // (canonical source id, derived name) -> effective display name (override or derived).
    private readonly Func<string?, string, string> _resolveDisplayName;
    // (canonical source id, new name | null-to-reset) -> persist the override.
    private readonly Action<string?, string?> _setDisplayName;
    private readonly Func<string?, string, string> _resolveSecondary;
    private readonly Func<string?, bool> _usesDefaultSecondary;
    private readonly Action<string?, string?, string?> _applyText;
    // #1425: (canonical source id, raw derived name) -> on-air default (Mukana registration, else cleaned Zoom name).
    private readonly Func<string?, string, string> _defaultName;
    // #1425: (canonical source id, derived secondary line) -> on-air default line (Mukana location, else the derived line).
    private readonly Func<string?, string, string> _defaultLine;
    // #1425: (canonical source id) -> where its shown name comes from; (id, pin | null) -> link result (error sentence or null).
    private readonly Func<string?, SourceNameInfo> _nameInfo;
    private readonly Func<string?, int?, string?> _linkMukanaPin;
    // ISO-4: (canonical source id, enabled) -> update the operator's ISO selection.
    private readonly Action<string?, bool> _onIsoToggled;
    private IReadOnlyList<Participant> _participants = [];
    private IReadOnlyList<CaptureDevice> _captureDevices = [];
    private IReadOnlyList<AudioCaptureDevice> _audioDevices = [];
    private IReadOnlyList<MediaAsset> _mediaAssets = [];
    private bool _suppressChangedCallback;
    // #1460: the slot holding the Zoom screen share input (one per show), or null.
    private int? _zoomScreenShareSlotNumber;
    // #1538 phase 2: the slot holding the Zoom feed input (one per show), or null.
    private int? _zoomFeedSlotNumber;
    private bool _isoEnabled;
    private bool _suppressIsoCallback;
    private NativeMediaCoreSourceHealth? _captureDropout;

    public MultiviewInputRow Inspector { get; }

    public ShowInputSlotViewModel(
        ShowInputSlot slot,
        Action onChanged,
        Action<string?, string?>? onAudioDeviceChanged = null,
        Func<string?, string, string>? resolveDisplayName = null,
        Action<string?, string?>? setDisplayName = null,
        Action<string?, bool>? onIsoToggled = null,
        MultiviewInputRow? inspector = null,
        Func<string?, string, string>? resolveSecondary = null,
        Func<string?, bool>? usesDefaultSecondary = null,
        Action<string?, string?, string?>? applyText = null,
        Func<string?, string, string>? defaultName = null,
        Func<string?, string, string>? defaultLine = null,
        Func<string?, SourceNameInfo>? nameInfo = null,
        Func<string?, int?, string?>? linkMukanaPin = null)
    {
        _slot = slot;
        _onChanged = onChanged;
        _onAudioDeviceChanged = onAudioDeviceChanged ?? ((_, _) => { });
        _resolveDisplayName = resolveDisplayName ?? ((_, derived) => derived);
        _setDisplayName = setDisplayName ?? ((_, _) => { });
        _resolveSecondary = resolveSecondary ?? ((_, derived) => derived);
        _usesDefaultSecondary = usesDefaultSecondary ?? (_ => true);
        _applyText = applyText ?? ((id, name, _) => _setDisplayName(id, name));
        _defaultName = defaultName ?? ((_, raw) => raw);
        _defaultLine = defaultLine ?? ((_, derived) => derived);
        _nameInfo = nameInfo ?? (_ => SourceNameInfo.None);
        _linkMukanaPin = linkMukanaPin ?? ((_, _) => null);
        _onIsoToggled = onIsoToggled ?? ((_, _) => { });
        Inspector = inspector ?? new MultiviewInputRow(slot.SlotNumber);
        _slot.PropertyChanged += (_, _) =>
        {
            // Re-raise the VM's bound properties on ANY underlying model change. The roster
            // restore (ShowInputRosterStore.ApplyTo) and slot swaps mutate the MODEL
            // directly; without this, a row realized before the restore kept rendering the
            // default empty slot ("Select a source" + a greyed stale checkbox) until some
            // later refresh happened to run — the intermittent stale row the old auto-pick
            // used to paper over.
            OnSlotPropertyChanged();
            if (!_suppressChangedCallback)
            {
                _onChanged();
            }
        };
    }

    public int SlotNumber => _slot.SlotNumber;

    // Lifecycle L1 (source-lifecycle-spec 3.2): detach the slot entirely -
    // Kind=Unassigned nulls the ids (model OnKindChanged) and the slot leaves
    // the show. Idempotent.
    public void Unassign()
    {
        using var _ = ShowInputWriteScope.Enter("operator-unassign");
        _slot.InShow = false;
        _slot.Kind = ShowInputKind.Unassigned;
        _onChanged();
    }

    public string SlotLabel => _slot.SlotLabel;

    public ShowInputKind Kind
    {
        get => _slot.Kind;
        set
        {
            if (_slot.Kind == value)
            {
                return;
            }

            using (ShowInputWriteScope.Enter("operator-picker"))
            {
                _slot.Kind = value;
            }
            // Pass ALL the retained lists. This previously passed only participants +
            // capture devices, so the optional audioDevices/mediaAssets params defaulted
            // to [] -- switching a slot's TYPE to "Media asset" wiped the media list (an
            // empty source dropdown that still DISPLAYED the previous device's text) and
            // dropped the audio-device options. (owner: "trying to add a media input but
            // none are showing and it has a webcam name", 2026-07-11)
            RefreshSourceOptions(_participants, _captureDevices, _audioDevices, _mediaAssets, _zoomScreenShareSlotNumber, _zoomFeedSlotNumber);
            OnSlotPropertyChanged();
        }
    }

    public string? ParticipantId
    {
        get => _slot.ParticipantId;
        set
        {
            if (_slot.ParticipantId == value)
            {
                return;
            }

            ApplyDirectSourceAssignment(() => _slot.ParticipantId = value);
        }
    }

    public string? CaptureDeviceId
    {
        get => _slot.CaptureDeviceId;
        set
        {
            if (_slot.CaptureDeviceId == value)
            {
                return;
            }

            ApplyDirectSourceAssignment(() => {
                _slot.CaptureDeviceId = value;
                SyncAudioDeviceFromCaptureDevice();
            });
        }
    }

    // Direct assignments (including the control API) must refresh availability before
    // publishing their changed callback. A same-kind replacement otherwise retains the
    // old missing-source flag and silently excludes the new source from ISO targets.
    private void ApplyDirectSourceAssignment(Action assign)
    {
        var wasSuppressed = _suppressChangedCallback;
        _suppressChangedCallback = true;
        try {
            using var scope = ShowInputWriteScope.Enter("operator-picker");
            assign();
            RefreshSourceOptions(_participants, _captureDevices, _audioDevices, _mediaAssets, _zoomScreenShareSlotNumber, _zoomFeedSlotNumber);
        } finally { _suppressChangedCallback = wasSuppressed; }
        OnSlotPropertyChanged();
        if (!wasSuppressed) _onChanged();
    }

    public string? AudioDeviceId
    {
        get => _slot.AudioDeviceId;
        set
        {
            if (_slot.AudioDeviceId == value)
            {
                return;
            }

            _slot.AudioDeviceId = string.IsNullOrWhiteSpace(value) ? null : value;
            _onAudioDeviceChanged(CaptureDeviceId, _slot.AudioDeviceId);
            OnSlotPropertyChanged();
        }
    }

    public bool InShow
    {
        get => _slot.InShow;
        set
        {
            if (_slot.InShow == value)
            {
                return;
            }

            using (ShowInputWriteScope.Enter("operator-inshow"))
            {
                _slot.InShow = value;
            }
            OnSlotPropertyChanged();
        }
    }

    public bool IsSourcePickerEnabled => _slot.IsSourcePickerEnabled;

    public bool ShowInShowToggle => true;

    /// <summary>ISO-4: this source is eligible for per-source ISO recording — an assigned,
    /// video-bearing Zoom guest or capture device (media playout is a non-goal). Drives
    /// visibility of the per-row "ISO" toggle.</summary>
    public bool ShowIsoToggle => IsAssigned && Kind switch
    {
        ShowInputKind.ZoomParticipant or ShowInputKind.Blackmagic or ShowInputKind.Aja or
        ShowInputKind.UvcWebcam or ShowInputKind.Screen or ShowInputKind.SrtIngest or ShowInputKind.Ndi or ShowInputKind.RtmpIngest or
        ShowInputKind.Browser or ShowInputKind.BarsTone => true,
        _ => false
    };

    /// <summary>ISO-4: whether this source is selected for ISO recording. TwoWay-bound to the
    /// per-row "ISO" checkbox; toggling raises the ISO callback so the StudioViewModel updates
    /// (and persists) the operator's ISO selection. Re-projected in place from the persisted
    /// selection via <see cref="SetIsoSelected"/> on every roster apply.</summary>
    public bool IsoEnabled
    {
        get => _isoEnabled;
        set
        {
            if (_isoEnabled == value)
            {
                return;
            }

            _isoEnabled = value;
            OnPropertyChanged(nameof(IsoEnabled));
            if (!_suppressIsoCallback)
            {
                _onIsoToggled(SourceId, value);
            }
        }
    }

    /// <summary>Set the ISO-selected state WITHOUT firing the toggle callback (used when the
    /// StudioViewModel re-projects the persisted selection onto the row).</summary>
    public void SetIsoSelected(bool enabled)
    {
        if (_isoEnabled == enabled)
        {
            return;
        }

        _suppressIsoCallback = true;
        try
        {
            _isoEnabled = enabled;
            OnPropertyChanged(nameof(IsoEnabled));
        }
        finally
        {
            _suppressIsoCallback = false;
        }
    }

    public bool ShowAudioDevicePicker => _slot.IsAudioPickerEnabled;

    public string? SelectedSourceId
    {
        get => Kind is ShowInputKind.ZoomParticipant or ShowInputKind.Media ? ParticipantId
            : Kind == ShowInputKind.ZoomScreenShare ? ShowInputRosterService.ZoomScreenShareSourceId
            : Kind == ShowInputKind.ZoomFeed ? ShowInputRosterService.ZoomFeedSourceId
            : CaptureDeviceId;
        set
        {
            if (Kind is ShowInputKind.ZoomScreenShare or ShowInputKind.ZoomFeed)
            {
                return; // #1460 / #1538: the kind is the whole binding; there is nothing to pick.
            }

            if (Kind is ShowInputKind.ZoomParticipant or ShowInputKind.Media)
            {
                ParticipantId = value;
            }
            else
            {
                CaptureDeviceId = value;
            }
        }
    }

    /// <summary>The canonical source id for this slot's assigned source (zoom:/capture:/media:),
    /// or null when unassigned. Key for the display-name override.</summary>
    public string? SourceId => ShowInputRosterService.SlotSourceId(_slot);

    /// <summary>SRC-1: single unified picker — get is the canonical source id; set parses the
    /// canonical id, infers the Kind (zoom:/media:/capture:-with-device-lookup) and assigns
    /// kind + id together, so the operator never touches a TYPE dropdown. Hint rows and
    /// unknown values are ignored.</summary>
    public string? SelectedUnifiedSourceId
    {
        get => SourceId;
        set
        {
            if (value is null ||
                ShowInputRosterService.IsHintSourceId(value) ||
                string.Equals(SourceId, value, StringComparison.Ordinal))
            {
                // Snap the ComboBox back onto the model value (hint rows are informational).
                OnPropertyChanged(nameof(SelectedUnifiedSourceId));
        OnPropertyChanged(nameof(SelectedUnifiedSourceLabel));
                return;
            }

            if (string.Equals(value, ShowInputRosterService.ZoomScreenShareSourceId, StringComparison.Ordinal))
            {
                // One per show: refuse it unless this slot is offered it (a stale list or a
                // second slot must not create a duplicate share input).
                if (!UnifiedSourceOptions.Any(option =>
                        string.Equals(option.Value, value, StringComparison.Ordinal)))
                {
                    OnPropertyChanged(nameof(SelectedUnifiedSourceId));
                    OnPropertyChanged(nameof(SelectedUnifiedSourceLabel));
                    return;
                }

                using var _ = ShowInputWriteScope.Enter("operator-picker");
                _slot.Kind = ShowInputKind.ZoomScreenShare;
            }
            else if (string.Equals(value, ShowInputRosterService.ZoomFeedSourceId, StringComparison.Ordinal))
            {
                // #1538 phase 2: one Zoom feed input per show, refused from a stale list like the share input.
                if (!UnifiedSourceOptions.Any(option =>
                        string.Equals(option.Value, value, StringComparison.Ordinal)))
                {
                    OnPropertyChanged(nameof(SelectedUnifiedSourceId));
                    OnPropertyChanged(nameof(SelectedUnifiedSourceLabel));
                    return;
                }

                using var _ = ShowInputWriteScope.Enter("operator-picker");
                _slot.Kind = ShowInputKind.ZoomFeed;
            }
            else if (value.StartsWith(ShowInputRosterService.ZoomSourcePrefix, StringComparison.Ordinal))
            {
                using var _ = ShowInputWriteScope.Enter("operator-picker");
                _slot.Kind = ShowInputKind.ZoomParticipant;
                _slot.ParticipantId = value[ShowInputRosterService.ZoomSourcePrefix.Length..];
            }
            else if (value.StartsWith(ShowInputRosterService.MediaSourcePrefix, StringComparison.Ordinal))
            {
                using var _ = ShowInputWriteScope.Enter("operator-picker");
                _slot.Kind = ShowInputKind.Media;
                // Media slots store the full "media:<assetId>" id in ParticipantId.
                _slot.ParticipantId = value;
            }
            else if (value.StartsWith(ShowInputRosterService.CaptureSourcePrefix, StringComparison.Ordinal))
            {
                var deviceId = value[ShowInputRosterService.CaptureSourcePrefix.Length..];
                var device = _captureDevices.FirstOrDefault(item =>
                    string.Equals(item.Id, deviceId, StringComparison.Ordinal));
                using (ShowInputWriteScope.Enter("operator-picker"))
                {
                    _slot.Kind = device is null
                        ? ShowInputKind.UvcWebcam
                        : ShowInputRosterService.InferCaptureDeviceKind(device);
                    _slot.CaptureDeviceId = deviceId;
                }
                SyncAudioDeviceFromCaptureDevice();
            }
            else
            {
                OnPropertyChanged(nameof(SelectedUnifiedSourceId));
        OnPropertyChanged(nameof(SelectedUnifiedSourceLabel));
                return;
            }

            RefreshSourceOptions(_participants, _captureDevices, _audioDevices, _mediaAssets, _zoomScreenShareSlotNumber, _zoomFeedSlotNumber);
            OnSlotPropertyChanged();
        }
    }

    public IReadOnlyList<ShowInputSourceOption> UnifiedSourceOptions { get; private set; } = [];

    /// <summary>#1460: one share input per show; offered only while no OTHER slot holds it.</summary>
    private bool OffersZoomScreenShare =>
        _zoomScreenShareSlotNumber is null || _zoomScreenShareSlotNumber == SlotNumber ||
        Kind == ShowInputKind.ZoomScreenShare;

    /// <summary>#1538 phase 2: one Zoom feed input per show; offered only while no OTHER slot holds it.</summary>
    private bool OffersZoomFeed =>
        _zoomFeedSlotNumber is null || _zoomFeedSlotNumber == SlotNumber || Kind == ShowInputKind.ZoomFeed;

    /// <summary>Button-face label for the picker. An unavailable saved binding is presented
    /// as an inactive saved source while the slot is out of show, and as an actionable offline
    /// state only while the slot is enabled.</summary>
    public string SelectedUnifiedSourceLabel
    {
        get
        {
            if (_isSourceMissing)
            {
                var name = string.Equals(SourceId,_lastAvailableSourceId,StringComparison.Ordinal) ? _lastAvailableSourceName : null;
                if (!string.IsNullOrWhiteSpace(name))
                    return InShow ? $"{name} · Offline" : $"{name} · Not in show";
                return InShow
                    ? "Source offline — choose or reconnect"
                    : "Not in show · saved source";
            }

            return ShowInputRosterService.UnifiedSourceDisplayLabel(UnifiedSourceOptions, SourceId) ?? "Select a source";
        }
    }

    private bool _isSourceMissing;
    // Operator label only, never a video fallback or a lower-third override. A
    // different assignment cannot inherit the departed source's remembered name.
    private string? _lastAvailableSourceId, _lastAvailableSourceName;

    public string AssignmentHint => !IsAssigned ? "Choose a source for this input."
        : IsSourceMissing ? "Saved assignment retained. Reconnect this source or choose a replacement; another source is never substituted automatically."
        : !InShow ? "Assigned, but hidden from the show. Enable In show to include this input."
        : "Assigned and included in the show. Unassign clears only this input; the source remains available.";

    /// <summary>True when the slot is assigned but its source is no longer available
    /// (device unplugged, guest left, asset removed). The binding is KEPT — the source
    /// re-attaches when it returns; we never silently substitute another source.</summary>
    public bool IsSourceMissing => _isSourceMissing;

    /// <summary>An unavailable source is an operator warning only when the slot is enabled.
    /// Disabled slots retain their binding quietly so they can reconnect later.</summary>
    public bool ShowSourceUnavailableWarning => InShow && _isSourceMissing;

    /// <summary>Keep all ten slots visible while dimming idle and out-of-show rows.</summary>
    public double RowOpacity => !IsAssigned ? 0.55 : !InShow ? 0.72 : 1.0;

    public string KindLabel => _slot.KindLabel;

    public string OverviewName => !string.IsNullOrWhiteSpace(DisplayName) ? DisplayName
        : IsAssigned ? SelectedUnifiedSourceLabel : SlotLabel;
    public string AudioSummary => Kind == ShowInputKind.ZoomParticipant ? "Zoom source audio"
        : Kind == ShowInputKind.ZoomScreenShare ? "Zoom screen-share audio (A1 strip)"
        : Kind == ShowInputKind.ZoomFeed ? "Zoom feed (A1 strip)"
        : AudioDeviceOptions.FirstOrDefault(option => option.Value == AudioDeviceId)?.Label
          ?? (Kind == ShowInputKind.Media ? "Media audio" : "No paired microphone");

    /// <summary>Assigned rows carry the full control set (name, audio, grade, unassign);
    /// unassigned rows collapse to just the picker — visual hierarchy, not a wall of
    /// dead controls.</summary>
    public bool IsAssigned => _slot.IsAssigned;

    public bool ShowSourcePolicies =>
        (Kind == ShowInputKind.ZoomParticipant && !string.IsNullOrWhiteSpace(ParticipantId)) ||
        (SourceId?.StartsWith("capture:", StringComparison.Ordinal) == true);

    private NativeMediaCoreSourceHealth? CaptureDropout =>
        SourceId?.StartsWith("capture:", StringComparison.Ordinal) == true &&
        string.Equals(_captureDropout?.SourceId, SourceId, StringComparison.Ordinal)
            ? _captureDropout : null;
    public bool CaptureDropoutPolicyApplies => CaptureDropout?.DropoutPolicyApplies == true;
    public string CaptureDropoutStatusText => CaptureDropoutPresentation.Status(CaptureDropout);
    public bool ShowCaptureDropoutStatus => !string.IsNullOrEmpty(CaptureDropoutStatusText);

    public void ApplyCaptureDropout(NativeMediaCoreSourceHealth? source)
    {
        var previousApplies = CaptureDropoutPolicyApplies;
        var previousText = CaptureDropoutStatusText;
        _captureDropout = source;
        if (previousApplies != CaptureDropoutPolicyApplies)
        {
            OnPropertyChanged(nameof(CaptureDropoutPolicyApplies));
        }
        if (!string.Equals(previousText, CaptureDropoutStatusText, StringComparison.Ordinal))
        {
            OnPropertyChanged(nameof(CaptureDropoutStatusText));
            OnPropertyChanged(nameof(ShowCaptureDropoutStatus));
        }
    }
    public bool CanEditLowerThirdText => IsAssigned && Kind != ShowInputKind.Media;

    /// <summary>Sets the name from a dialog that showed <paramref name="shownDefault"/> when it opened (#1425): a name equal to that
    /// or to the current default stores no override.</summary>
    public void SetDisplayNameFromDialog(string? value, string? shownDefault)
    {
        if (Services.OnAirNames.IsDefaultText(value, shownDefault)) value = DerivedSourceName();
        DisplayName = value ?? string.Empty;
    }

    /// <summary>Editable display name for the assigned source. Defaults to the derived
    /// Zoom/UVC/asset name; setting it stores the operator override (feeding the auto
    /// lower-thirds and multiview labels). Setting it blank resets to the derived name.</summary>
    public string DisplayName
    {
        get => _resolveDisplayName(SourceId, DerivedSourceName());
        set
        {
            var derived = DerivedSourceName();
            var trimmed = value?.Trim() ?? string.Empty;
            // Persist blank (or "same as derived") as a reset so we never store a redundant override.
            _setDisplayName(SourceId, string.Equals(trimmed, derived, StringComparison.Ordinal) ? null : trimmed);
            OnPropertyChanged(nameof(DisplayName));
            OnPropertyChanged(nameof(OverviewName));
            OnPropertyChanged(nameof(AudioSummary));
            OnPropertyChanged(nameof(NameOriginCaption));
            OnPropertyChanged(nameof(NameOriginTooltip));
        }
    }

    /// <summary>Where the shown name comes from right now (#1425). Read when the flyout opens and for the row tooltip.</summary>
    public SourceNameInfo NameInfo => _nameInfo(SourceId);

    /// <summary>Row tooltip: where the name comes from; empty for a plain Zoom or device name.</summary>
    public string NameOriginCaption => SourceNameWords.Caption(NameInfo);

    /// <summary>The caption as a tooltip value; null (no tooltip) when there is nothing to say.</summary>
    public string? NameOriginTooltip => NameOriginCaption is { Length: > 0 } caption ? caption : null;

    /// <summary>Links or unlinks (null) a Mukana PIN for this input. Error sentence, or null on success.</summary>
    public string? LinkMukanaPin(int? pin) => _linkMukanaPin(SourceId, pin);

    public bool IsDisplayNameEditable => !string.IsNullOrEmpty(SourceId);

    public string DefaultDisplayName => DerivedSourceName();
    public bool UsesDefaultSecondaryLine => _usesDefaultSecondary(SourceId);
    public string SecondaryLine => _resolveSecondary(SourceId, DefaultSecondaryLine);
    public string DefaultSecondaryLine
    {
        get
        {
            var participant = Kind == ShowInputKind.ZoomParticipant ? _participants.FirstOrDefault(p => p.Id == ParticipantId) : null;
            var derived = participant is null ? string.Empty : SourceLowerThirdText.Preview(
                string.IsNullOrWhiteSpace(participant.Title) ? participant.RoleLabel : participant.Title,
                string.IsNullOrWhiteSpace(participant.BreakoutRoomName) ? participant.RoleLabel : participant.BreakoutRoomName);
            return _defaultLine(SourceId, derived);
        }
    }

    /// <summary>The on-air defaults behind this row changed (#1425: a Mukana registration, a PIN link or the names switch).
    /// Raises the name and secondary line readouts; no collection is touched.</summary>
    public void NotifyOnAirNamesChanged()
    {
        OnPropertyChanged(nameof(DisplayName));
        OnPropertyChanged(nameof(DefaultDisplayName));
        OnPropertyChanged(nameof(OverviewName));
        OnPropertyChanged(nameof(NameOriginCaption));
        OnPropertyChanged(nameof(NameOriginTooltip));
        OnPropertyChanged(nameof(DefaultSecondaryLine));
        OnPropertyChanged(nameof(SecondaryLine));
    }
    /// <summary><paramref name="shownDefaultName"/> and <paramref name="shownDefaultLine"/> are the defaults the dialog showed when it
    /// opened (#1425). A name or line equal to either those or the current default is not typed text and stores no override, so a
    /// Mukana change while the dialog was open cannot turn the old default into typed text.</summary>
    public void ApplyLowerThirdText(string name, string secondary, bool useDefault, string? shownDefaultName = null, string? shownDefaultLine = null)
    {
        var defaultLine = DefaultSecondaryLine;
        var line = useDefault || Services.OnAirNames.IsDefaultText(secondary, shownDefaultLine, defaultLine) ? null : secondary;
        _applyText(SourceId, Services.OnAirNames.IsDefaultText(name, shownDefaultName, DefaultDisplayName) ? null : name, line);
        OnPropertyChanged(nameof(SecondaryLine));
        OnPropertyChanged(nameof(UsesDefaultSecondaryLine));
        OnPropertyChanged(nameof(DisplayName));
        OnPropertyChanged(nameof(OverviewName));
        OnPropertyChanged(nameof(AudioSummary));
        OnPropertyChanged(nameof(NameOriginCaption));
        OnPropertyChanged(nameof(NameOriginTooltip));
    }

    /// <summary>The on-air default name: the raw derived name through the view model's name book (#1425). Typed text layers over
    /// it in <see cref="DisplayName"/>; a name equal to it is stored as no override.</summary>
    private string DerivedSourceName() => _defaultName(SourceId, RawSourceName());

    private string RawSourceName() => Kind switch
    {
        ShowInputKind.ZoomParticipant when ParticipantId is { Length: > 0 } pid =>
            _participants.FirstOrDefault(p => string.Equals(p.Id, pid, StringComparison.Ordinal))?.Name ?? string.Empty,
        ShowInputKind.Media when ShowInputRosterService.TryGetMediaAssetId(ParticipantId, out var assetId) =>
            _mediaAssets.FirstOrDefault(a => string.Equals(a.Id, assetId, StringComparison.Ordinal))?.Name ?? string.Empty,
        ShowInputKind.ZoomScreenShare => ShowInputRosterService.ZoomScreenShareLabel,
        ShowInputKind.ZoomFeed => ShowInputRosterService.ZoomFeedLabel,
        ShowInputKind.Blackmagic or ShowInputKind.Aja or ShowInputKind.UvcWebcam or ShowInputKind.Screen or ShowInputKind.SrtIngest or ShowInputKind.Ndi or ShowInputKind.RtmpIngest or ShowInputKind.Browser or ShowInputKind.BarsTone
            when CaptureDeviceId is { Length: > 0 } deviceId =>
            _captureDevices.FirstOrDefault(d => string.Equals(d.Id, deviceId, StringComparison.Ordinal))?.Name ?? string.Empty,
        _ => string.Empty
    };

    public string? SourceColorGradeId =>
        Kind is ShowInputKind.ZoomParticipant or ShowInputKind.Media
            ? ParticipantId
            : string.IsNullOrWhiteSpace(CaptureDeviceId) ? null : $"capture:{CaptureDeviceId}";

    public IReadOnlyList<ShowInputKindOption> KindOptions { get; } = ShowInputRosterService.KindOptions;

    public IReadOnlyList<ShowInputSourceOption> SourceOptions { get; private set; } = [];

    public IReadOnlyList<ShowInputSourceOption> AudioDeviceOptions { get; private set; } = [];

    public void RefreshSourceOptions(
        IReadOnlyList<Participant> participants,
        IReadOnlyList<CaptureDevice> captureDevices,
        IReadOnlyList<AudioCaptureDevice>? audioDevices = null,
        IReadOnlyList<MediaAsset>? mediaAssets = null,
        int? zoomScreenShareSlotNumber = null,
        int? zoomFeedSlotNumber = null)
    {
        _zoomScreenShareSlotNumber = zoomScreenShareSlotNumber;
        _zoomFeedSlotNumber = zoomFeedSlotNumber;
        _participants = participants;
        _captureDevices = captureDevices;
        _audioDevices = audioDevices ?? [];
        _mediaAssets = mediaAssets ?? [];
        var wasSuppressed = _suppressChangedCallback;
        _suppressChangedCallback = true;
        try
        {
            SourceOptions = ShowInputRosterService.BuildSourceOptions(Kind, participants, captureDevices, _mediaAssets);
            AudioDeviceOptions = ShowInputRosterService.BuildAudioSourceOptions(_audioDevices);

            // SRC-1: ONE grouped picker; the slot's kind follows the picked source. NO silent
            // auto-pick: the old fallback here substituted the FIRST available source whenever
            // the current one wasn't in the rebuilt list, so a device blip (or the old
            // type-switch flow) could re-point a slot at something the operator never chose —
            // mid-show. A gone source now remains as a saved-unavailable entry and the binding
            // is kept so it re-attaches when the source returns.
            var unified = ShowInputRosterService.BuildUnifiedSourceOptions(
                participants, captureDevices, _mediaAssets, offerZoomScreenShare: OffersZoomScreenShare, offerZoomFeed: OffersZoomFeed);
            _isSourceMissing = SourceId is { Length: > 0 } assignedId &&
                !unified.Any(option => string.Equals(option.Value, assignedId, StringComparison.Ordinal));
            if (!_isSourceMissing)
            {
                _lastAvailableSourceId=SourceId;
                _lastAvailableSourceName=ShowInputRosterService.UnifiedSourceDisplayLabel(unified,SourceId);
            }
            UnifiedSourceOptions = _isSourceMissing
                ? ShowInputRosterService.BuildUnifiedSourceOptions(
                    participants, captureDevices, _mediaAssets,
                    SourceId, _resolveDisplayName(SourceId, DerivedSourceName()), OffersZoomScreenShare, OffersZoomFeed)
                : unified;

            SyncAudioDeviceFromCaptureDevice();
            if (!ShowAudioDevicePicker ||
                (!string.IsNullOrWhiteSpace(AudioDeviceId) && !AudioDeviceOptions.Any(option => option.Value == AudioDeviceId)))
            {
                _slot.AudioDeviceId = null;
            }
        }
        finally
        {
            _suppressChangedCallback = wasSuppressed;
        }

        OnPropertyChanged(nameof(SourceOptions));
        OnPropertyChanged(nameof(UnifiedSourceOptions));
        OnPropertyChanged(nameof(SelectedUnifiedSourceId));
        OnPropertyChanged(nameof(SelectedUnifiedSourceLabel));
        OnPropertyChanged(nameof(AssignmentHint));
        OnPropertyChanged(nameof(IsSourceMissing));
        OnPropertyChanged(nameof(ShowSourceUnavailableWarning));
        OnPropertyChanged(nameof(RowOpacity));
        OnPropertyChanged(nameof(KindLabel));
        OnPropertyChanged(nameof(IsAssigned));
        OnPropertyChanged(nameof(ShowSourcePolicies));
        OnPropertyChanged(nameof(CaptureDropoutPolicyApplies));
        OnPropertyChanged(nameof(CaptureDropoutStatusText));
        OnPropertyChanged(nameof(ShowCaptureDropoutStatus));
        OnPropertyChanged(nameof(CanEditLowerThirdText));
        OnPropertyChanged(nameof(AudioDeviceOptions));
        OnPropertyChanged(nameof(SelectedSourceId));
        OnPropertyChanged(nameof(IsSourcePickerEnabled));
        OnPropertyChanged(nameof(AudioDeviceId));
        OnPropertyChanged(nameof(ShowAudioDevicePicker));
        OnPropertyChanged(nameof(SourceColorGradeId));
        OnPropertyChanged(nameof(SourceId));
        OnPropertyChanged(nameof(DisplayName));
        OnPropertyChanged(nameof(OverviewName));
        OnPropertyChanged(nameof(AudioSummary));
        OnPropertyChanged(nameof(IsDisplayNameEditable));
        OnPropertyChanged(nameof(ShowIsoToggle));
    }

    private void SyncAudioDeviceFromCaptureDevice()
    {
        if (string.IsNullOrWhiteSpace(CaptureDeviceId))
        {
            _slot.AudioDeviceId = null;
            return;
        }

        var captureDevice = _captureDevices.FirstOrDefault(device =>
            string.Equals(device.Id, CaptureDeviceId, StringComparison.Ordinal));
        _slot.AudioDeviceId = ShowAudioDevicePicker ? captureDevice?.AssignedAudioDeviceId : null;
    }

    private void OnSlotPropertyChanged()
    {
        OnPropertyChanged(nameof(AssignmentHint));
        OnPropertyChanged(nameof(Kind));
        OnPropertyChanged(nameof(KindLabel));
        OnPropertyChanged(nameof(SelectedUnifiedSourceId));
        OnPropertyChanged(nameof(SelectedUnifiedSourceLabel));
        OnPropertyChanged(nameof(IsSourceMissing));
        OnPropertyChanged(nameof(ShowSourceUnavailableWarning));
        OnPropertyChanged(nameof(RowOpacity));
        OnPropertyChanged(nameof(IsAssigned));
        OnPropertyChanged(nameof(ShowSourcePolicies));
        OnPropertyChanged(nameof(CaptureDropoutPolicyApplies));
        OnPropertyChanged(nameof(CaptureDropoutStatusText));
        OnPropertyChanged(nameof(ShowCaptureDropoutStatus));
        OnPropertyChanged(nameof(CanEditLowerThirdText));
        OnPropertyChanged(nameof(ParticipantId));
        OnPropertyChanged(nameof(CaptureDeviceId));
        OnPropertyChanged(nameof(AudioDeviceId));
        OnPropertyChanged(nameof(InShow));
        OnPropertyChanged(nameof(IsSourcePickerEnabled));
        OnPropertyChanged(nameof(ShowAudioDevicePicker));
        OnPropertyChanged(nameof(ShowInShowToggle));
        OnPropertyChanged(nameof(SelectedSourceId));
        OnPropertyChanged(nameof(SourceColorGradeId));
        OnPropertyChanged(nameof(SourceId));
        OnPropertyChanged(nameof(DisplayName));
        OnPropertyChanged(nameof(OverviewName));
        OnPropertyChanged(nameof(AudioSummary));
        OnPropertyChanged(nameof(IsDisplayNameEditable));
        OnPropertyChanged(nameof(ShowIsoToggle));
    }

    private void OnPropertyChanged(string propertyName) =>
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(propertyName));

    public event PropertyChangedEventHandler? PropertyChanged;
}
