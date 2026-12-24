using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

public sealed partial class SceneCanvasLayerViewModel : ObservableObject
{
    private const string CaptureValuePrefix = "capture:";
    private const string MediaValuePrefix = "media:";
    private readonly Action<SceneCanvasLayerViewModel> _onChanged;
    private SourceRoute _route;
    private IReadOnlyList<Participant> _participants;
    private IReadOnlyList<CaptureDevice> _captureDevices;
    private IReadOnlyList<ShowInputSlot> _showInputs;
    private IReadOnlyList<MediaAsset> _mediaAssets;
    private bool _suppressChangeNotification;
    private bool _operatorPickingSource;
    private bool _pendingSourceOptionsRefresh;

    public SceneCanvasLayerViewModel(
        int layerIndex,
        SourceRoute route,
        IReadOnlyList<Participant> participants,
        IReadOnlyList<CaptureDevice> captureDevices,
        IReadOnlyList<ShowInputSlot> showInputs,
        IReadOnlyList<MediaAsset> mediaAssets,
        Action<SceneCanvasLayerViewModel> onChanged)
    {
        LayerIndex = layerIndex;
        _route = route;
        _onChanged = onChanged;
        _participants = participants;
        _captureDevices = captureDevices;
        _showInputs = showInputs;
        _mediaAssets = mediaAssets;

        _mode = SceneRoutingService.ModeToWire(route.Mode);
        _participantId = ResolveSourceId(route, participants, captureDevices, showInputs, mediaAssets);
        _audioRole = SceneRoutingService.AudioRoleToWire(route.AudioRole);
        _x = route.CanvasRect?.X ?? 0;
        _y = route.CanvasRect?.Y ?? 0;
        _width = route.CanvasRect?.Width ?? 1;
        _height = route.CanvasRect?.Height ?? 1;
        _fitMode = SceneRoutingService.NormalizeFitMode(route.FitMode);
        _borderStyle = SceneRoutingService.NormalizeBorderStyle(route.BorderStyle);
        _borderColor = SceneRoutingService.NormalizeBorderColor(route.BorderColor);
        _borderThickness = Math.Clamp(route.BorderThickness, 0, 12);
        _sourceScale = SceneRoutingService.NormalizeSourceScale(route.SourceScale);
        _sourceOffsetX = SceneRoutingService.NormalizeSourceOffset(route.SourceOffsetX);
        _sourceOffsetY = SceneRoutingService.NormalizeSourceOffset(route.SourceOffsetY);
        _opacityPercent = Math.Clamp(route.Opacity, 0, 1.0) * 100;
        ParticipantOptions = BuildSourceOptions(_mode, participants, captureDevices, showInputs, mediaAssets);
    }

    public int LayerIndex { get; private set; }
    public string ItemId => _route.Id;
    public SourceRoute Route => _route;
    public bool IsTilesWall => ItemId.StartsWith("tiles:", StringComparison.Ordinal);
    public string DisplayName => string.IsNullOrWhiteSpace(_route.DisplayName) ? (IsTilesWall ? "CoreVideo Tiles" : ParticipantOptions.FirstOrDefault(p => p.Value == ParticipantId)?.Label ?? LayerLabel) : _route.DisplayName;
    public bool IsOrdinarySource => !IsTilesWall;
    public string SourceKindLabel => IsTilesWall ? "Tiles wall" : _route.Graphic is {} graphic ? graphic.Kind=="text"?"Text":"Color background" : ParticipantId.StartsWith("media:",StringComparison.Ordinal) ? "Image / media" :
        Mode switch { "screen-share" => "Screen share", "active-speaker" => "Active speaker", "spotlight" => "Spotlight", "capture-input" => "Camera", _ => "Show source" };
    public string SourceGlyph => IsTilesWall ? "\uE80A" : _route.Graphic?.Kind=="text" ? "\uE8D2" : _route.Graphic?.Kind=="color"?"\uE790":ParticipantId.StartsWith("media:",StringComparison.Ordinal)?"\uEB9F":Mode == "screen-share" ? "\uE7F4" : "\uE714";
    public string SourceSummary => SourceKindLabel + (IsTilesWall?string.Empty:Surface.HasFrames||Surface.AwaitingDirect3D?" · Video":Surface.MediaAssetPath is not null?" · Available":" · Waiting");
    private int _lastAvailability;
    partial void OnSurfaceChanged(VideoSurfaceState value)
    {
        var state=value.HasFrames||value.AwaitingDirect3D?2:value.MediaAssetPath is not null?1:0;
        if(state==_lastAvailability)return;_lastAvailability=state;OnPropertyChanged(nameof(SourceSummary));
    }
    public bool EditorUnlocked => !EditorLocked;
    public double CanvasPixelWidth {get;private set;}=1920;
    public double CanvasPixelHeight {get;private set;}=1080;
    public double MinimumPixelWidth=>24;
    public double MinimumPixelHeight=>24;
    public string TransformValidationMessage {get;private set;}=string.Empty;
    public double PixelX {get=>X*CanvasPixelWidth;set=>SetPixelValue(value,'x');}
    public double PixelY {get=>Y*CanvasPixelHeight;set=>SetPixelValue(value,'y');}
    public double PixelWidth {get=>Width*CanvasPixelWidth;set=>SetPixelValue(value,'w');}
    public double PixelHeight {get=>Height*CanvasPixelHeight;set=>SetPixelValue(value,'h');}
    private void SetPixelValue(double value,char field)
    {
        var current=field=='x'?PixelX:field=='y'?PixelY:field=='w'?PixelWidth:PixelHeight;
        if(double.IsFinite(value)&&Math.Abs(value-current)<.000000001)return;
        var normalized=value/(field is 'x' or 'w'?CanvasPixelWidth:CanvasPixelHeight);
        var x=field=='x'?normalized:X;var y=field=='y'?normalized:Y;
        var w=field=='w'?normalized:Width;var h=field=='h'?normalized:Height;
        if(EditorLocked||!double.IsFinite(normalized)||x<0||y<0||w<24/CanvasPixelWidth||h<24/CanvasPixelHeight||x+w>1.00000001||y+h>1.00000001)
        {
            TransformValidationMessage="Position and size must fit inside the canvas; minimum size is 24 × 24 pixels.";
            foreach(var p in new[]{nameof(PixelX),nameof(PixelY),nameof(PixelWidth),nameof(PixelHeight),nameof(TransformValidationMessage)})OnPropertyChanged(p);
            return;
        }
        TransformValidationMessage=string.Empty;OnPropertyChanged(nameof(TransformValidationMessage));
        if(!IsTilesWall)_route.WorkspaceAuthored=true;
        if(field=='x')X=normalized;else if(field=='y')Y=normalized;else if(field=='w')Width=normalized;else Height=normalized;
    }
    public void SetCanvasDimensions(double width,double height)
    {
        if(width<=0||height<=0||CanvasPixelWidth==width&&CanvasPixelHeight==height)return;
        CanvasPixelWidth=width;CanvasPixelHeight=height;
        foreach(var property in new[]{nameof(CanvasPixelWidth),nameof(CanvasPixelHeight),nameof(MinimumPixelWidth),nameof(MinimumPixelHeight),nameof(PixelX),nameof(PixelY),nameof(PixelWidth),nameof(PixelHeight)})OnPropertyChanged(property);
    }
    public bool Visible => _route.Visible;
    public bool EditorLocked => _route.EditorLocked;
    public bool IsHidden=>!Visible;
    public string VisibilityActionName=>(Visible?"Hide ":"Show ")+DisplayName;
    public string LockActionName=>(EditorLocked?"Unlock ":"Lock ")+DisplayName;
    public string LockGlyph=>EditorLocked?"\uE72E":"\uE785";
    public void SetLayerIndex(int index) { LayerIndex = index; OnPropertyChanged(nameof(LayerLabel)); }

    public string LayerLabel => $"Source {LayerIndex + 1}";

    public IReadOnlyList<RouteSelectOption> ModeOptions { get; } = SceneRoutingService.RouteModeOptions;

    public IReadOnlyList<RouteSelectOption> AudioRoleOptions { get; } = SceneRoutingService.AudioRoleOptions;

    public IReadOnlyList<RouteSelectOption> FitModeOptions { get; } =
    [
        new() { Value = "fill", Label = "Fill / crop" },
        new() { Value = "fit", Label = "Fit / letterbox" },
        new() { Value = SourceRouteVisualDefaults.FitBlurMode, Label = "Fit + blur" },
        new() { Value = "stretch", Label = "Stretch" }
    ];

    public string FramingSummary =>
        $"Center cut | zoom {SourceScale:0.##} | pan {SourceOffsetX:0.##} | tilt {SourceOffsetY:0.##}";

    public IReadOnlyList<RouteSelectOption> BorderStyleOptions { get; } =
    [
        new() { Value = "accent", Label = "Accent" },
        new() { Value = "solid", Label = "Custom color" },
        new() { Value = "program", Label = "Program amber" },
        new() { Value = "warning", Label = "Warning red" },
        new() { Value = "none", Label = "None" }
    ];

    public IReadOnlyList<RouteSelectOption> ParticipantOptions { get; private set; } = [];

    // S3b canvas↔card selection sync: set by the canvas editor control; the
    // card border mirrors it. UI-only state — deliberately NOT wired into
    // ApplyVisualChange (selection must never push a scene sync).
    [ObservableProperty]
    private bool _isSelected;

    partial void OnIsSelectedChanged(bool value) => OnPropertyChanged(nameof(CardBorderBrush));

    private static readonly Microsoft.UI.Xaml.Media.Brush SelectedCardBrush =
        new Microsoft.UI.Xaml.Media.SolidColorBrush(Windows.UI.Color.FromArgb(255, 68, 193, 161));

    private static readonly Microsoft.UI.Xaml.Media.Brush DefaultCardBrush =
        new Microsoft.UI.Xaml.Media.SolidColorBrush(Windows.UI.Color.FromArgb(255, 37, 48, 58));

    public Microsoft.UI.Xaml.Media.Brush CardBorderBrush => IsSelected ? SelectedCardBrush : DefaultCardBrush;

    public string SourceColorGradeId => ResolveColorGradeSourceId(_route) ?? ParticipantId;

    public string ColorGradeSummary => _route.ColorGrade?.Summary ?? "Neutral";

    [ObservableProperty]
    private string _mode;

    [ObservableProperty]
    private string _participantId;

    [ObservableProperty]
    private string _audioRole;

    [ObservableProperty]
    private double _x;

    [ObservableProperty]
    private double _y;

    [ObservableProperty]
    private double _width;

    [ObservableProperty]
    private double _height;

    [ObservableProperty]
    private string _fitMode;

    [ObservableProperty]
    private string _borderStyle;

    [ObservableProperty]
    private string _borderColor;

    [ObservableProperty]
    private double _borderThickness;

    [ObservableProperty]
    private double _sourceScale;

    [ObservableProperty]
    private double _sourceOffsetX;

    [ObservableProperty]
    private double _sourceOffsetY;

    // Per-layer opacity as a percentage; visibility is a separate persisted flag.
    [ObservableProperty]
    private double _opacityPercent = 100;

    public string OpacityLabel => $"{OpacityPercent:0}%";

    [ObservableProperty]
    private VideoSurfaceState _surface = VideoSurfaceState.Waiting(
        VideoSurfaceKind.Multiview,
        "scene-layer",
        "Source preview");

    public bool IsParticipantPickerEnabled => Mode is "fixed" or "spotlight" or "capture-input" or "active-speaker" or "screen-share";

    partial void OnModeChanged(string value)
    {
        // Choosing an automatic route is explicit intent to stop pinning a source.
        // A mode refresh during snapshot hydration must not make that decision.
        if (!_suppressChangeNotification && value is "active-speaker" or "screen-share" or "spotlight" or "none")
        {
            _suppressChangeNotification = true;
            try
            {
                ParticipantId = string.Empty;
                if (value == "screen-share") FitMode = "fit";
            }
            finally { _suppressChangeNotification = false; }
        }
        RefreshSourceOptions();
        OnPropertyChanged(nameof(IsParticipantPickerEnabled));
        if (_suppressChangeNotification)
        {
            return;
        }

        ApplyRoute();
        _onChanged(this);
    }

    public bool TrySelectSourceOption(RouteSelectOption? option) =>
        option is not null && TrySelectSource(option.Value);

    public bool IsOperatorPickingSource => _operatorPickingSource;

    public void BeginOperatorSourcePick() => _operatorPickingSource = true;

    public void EndOperatorSourcePick()
    {
        _operatorPickingSource = false;
        if (!_pendingSourceOptionsRefresh)
            return;
        _pendingSourceOptionsRefresh = false;
        RefreshSourceOptions();
    }

    public bool TryCommitSourceOption(RouteSelectOption? option, bool operatorGesture)
    {
        if (!LayerSourceSelectionPolicy.ShouldCommit(operatorGesture, option?.Value))
            return false;
        return TrySelectSourceOption(option);
    }

    public bool TrySelectSource(string? value)
    {
        if (_suppressChangeNotification || value is null ||
            !ParticipantOptions.Any(option => option.Value == value)) return false;
        if (value is "active-speaker" or "screen-share")
            Mode = value;
        else
            ParticipantId = value;
        return true;
    }

    partial void OnParticipantIdChanged(string value)
    {
        if (_suppressChangeNotification)
        {
            return;
        }

        // #1460 review: picking the Zoom screen share INPUT fits the layer exactly like picking
        // the Automatic - Screen Share mode (OnModeChanged), so slides are not cropped. Only on
        // the pick; a later fit the operator chooses stands (a refresh runs suppressed).
        if (TryParseShowInputValue(value, out var pickedSlot) &&
            _showInputs.FirstOrDefault(slot => slot.SlotNumber == pickedSlot) is { Kind: ShowInputKind.ZoomScreenShare })
        {
            _suppressChangeNotification = true;
            try { FitMode = "fit"; }
            finally { _suppressChangeNotification = false; }
        }

        ApplyRoute();
        _onChanged(this);
    }

    partial void OnAudioRoleChanged(string value)
    {
        if (_suppressChangeNotification)
        {
            return;
        }

        ApplyRoute();
        _onChanged(this);
    }

    // S3: the layer card's numeric X/Y/W/H fields edit the rect directly.
    // Canvas drags go through SetCanvasRect, which sets these silently.
    partial void OnXChanged(double value) {OnPropertyChanged(nameof(PixelX));ApplyVisualChange();}

    partial void OnYChanged(double value) {OnPropertyChanged(nameof(PixelY));ApplyVisualChange();}

    partial void OnWidthChanged(double value) {OnPropertyChanged(nameof(PixelWidth));ApplyVisualChange();}

    partial void OnHeightChanged(double value) {OnPropertyChanged(nameof(PixelHeight));ApplyVisualChange();}

    partial void OnFitModeChanged(string value) => ApplyVisualChange();

    partial void OnBorderStyleChanged(string value) => ApplyVisualChange();

    partial void OnBorderColorChanged(string value) => ApplyVisualChange();

    partial void OnBorderThicknessChanged(double value) => ApplyVisualChange();

    partial void OnSourceScaleChanged(double value) => ApplyVisualChange();

    partial void OnSourceOffsetXChanged(double value) => ApplyVisualChange();

    partial void OnSourceOffsetYChanged(double value) => ApplyVisualChange();

    partial void OnOpacityPercentChanged(double value)
    {
        OnPropertyChanged(nameof(OpacityLabel));
        ApplyVisualChange();
    }

    [RelayCommand]
    private void ResetFraming()
    {
        SourceScale = SourceRouteVisualDefaults.SourceScale;
        SourceOffsetX = SourceRouteVisualDefaults.SourceOffsetX;
        SourceOffsetY = SourceRouteVisualDefaults.SourceOffsetY;
        FitMode = SourceRouteVisualDefaults.FitMode;
        // Reset hands the fit back to the default rule (#1383): a portrait clip
        // returns to Fit + blur on the next pass instead of staying an explicit Fill.
        _route.FitModeExplicit = false;
    }

    public void SyncFromRoute(
        SourceRoute route,
        IReadOnlyList<Participant> participants,
        IReadOnlyList<CaptureDevice> captureDevices,
        IReadOnlyList<ShowInputSlot> showInputs,
        IReadOnlyList<MediaAsset> mediaAssets)
    {
        _suppressChangeNotification = true;
        try
        {
            _route = route;
            _participants = participants;
            _captureDevices = captureDevices;
            _showInputs = showInputs;
            _mediaAssets = mediaAssets;
            Mode = SceneRoutingService.ModeToWire(_route.Mode);
            RefreshSourceOptions();
            ParticipantId = ResolveSourceId(_route, participants, captureDevices, showInputs, mediaAssets);
            AudioRole = SceneRoutingService.AudioRoleToWire(_route.AudioRole);
            X = _route.CanvasRect?.X ?? 0;
            Y = _route.CanvasRect?.Y ?? 0;
            Width = _route.CanvasRect?.Width ?? 1;
            Height = _route.CanvasRect?.Height ?? 1;
            FitMode = SceneRoutingService.NormalizeFitMode(_route.FitMode);
            BorderStyle = SceneRoutingService.NormalizeBorderStyle(_route.BorderStyle);
            BorderColor = SceneRoutingService.NormalizeBorderColor(_route.BorderColor);
            BorderThickness = Math.Clamp(_route.BorderThickness, 0, 12);
            SourceScale = SceneRoutingService.NormalizeSourceScale(_route.SourceScale);
            SourceOffsetX = SceneRoutingService.NormalizeSourceOffset(_route.SourceOffsetX);
            SourceOffsetY = SceneRoutingService.NormalizeSourceOffset(_route.SourceOffsetY);
            OpacityPercent = Math.Clamp(_route.Opacity, 0, 1.0) * 100;
            OnPropertyChanged(nameof(DisplayName)); OnPropertyChanged(nameof(Visible)); OnPropertyChanged(nameof(EditorLocked)); OnPropertyChanged(nameof(EditorUnlocked));
            foreach(var property in new[]{nameof(IsHidden),nameof(VisibilityActionName),nameof(LockActionName),nameof(LockGlyph)})OnPropertyChanged(property);
            OnPropertyChanged(nameof(SourceKindLabel)); OnPropertyChanged(nameof(SourceGlyph));
            OnPropertyChanged(nameof(SourceSummary));
            OnPropertyChanged(nameof(SourceColorGradeId));
            OnPropertyChanged(nameof(ColorGradeSummary));
            OnPropertyChanged(nameof(FramingSummary));
        }
        finally
        {
            _suppressChangeNotification = false;
        }
    }

    public void SetCanvasRect(double x, double y, double width, double height, bool notify = true)
    {
        if(!IsTilesWall)_route.WorkspaceAuthored=true;
        // Set silently: the numeric rect fields (S3) hook OnX/Y/Width/HeightChanged
        // for direct edits, and letting those fire here would apply/notify four
        // times per drag move instead of once below.
        _suppressChangeNotification = true;
        try
        {
            X = x;
            Y = y;
            Width = width;
            Height = height;
        }
        finally
        {
            _suppressChangeNotification = false;
        }

        ApplyRoute();
        if (notify)
        {
            _onChanged(this);
        }
    }

    public void SetSourceOffset(double sourceOffsetX, double sourceOffsetY, bool notify = true)
    {
        _suppressChangeNotification = true;
        try
        {
            SourceOffsetX = SceneRoutingService.NormalizeSourceOffset(sourceOffsetX);
            SourceOffsetY = SceneRoutingService.NormalizeSourceOffset(sourceOffsetY);
        }
        finally
        {
            _suppressChangeNotification = false;
        }

        ApplyRoute();
        if (notify)
        {
            _onChanged(this);
        }
    }

    public void SetSurface(VideoSurfaceState? surface)
    {
        Surface = surface ?? VideoSurfaceState.Waiting(
            VideoSurfaceKind.Multiview,
            $"scene-layer-{LayerIndex + 1}",
            LayerLabel);
    }

    public void ApplyRoute()
    {
        _route.Mode = SceneRoutingService.ModeFromWire(Mode);
        // R1: one line handles both set AND clear — the role survives only
        // while the picker holds a "role:" value; picking a person, input,
        // media, or capture source converts the layer back to a normal route.
        _route.ProductionRoleId = ProductionRoleService.RoleIdFromOption(ParticipantId);
        _route.ShowInputSlotNumber = TryParseShowInputValue(ParticipantId, out var slotNumber)
            ? slotNumber
            : null;

        if (_route.ShowInputSlotNumber is { } showInputSlotNumber &&
            _showInputs.FirstOrDefault(slot => slot.SlotNumber == showInputSlotNumber) is { } showInput)
        {
            _route.ParticipantId = showInput.Kind == ShowInputKind.ZoomParticipant ? showInput.ParticipantId : null;
            _route.CaptureDeviceId = showInput.Kind is ShowInputKind.Blackmagic or ShowInputKind.Aja or ShowInputKind.UvcWebcam or ShowInputKind.Screen or ShowInputKind.SrtIngest or ShowInputKind.Ndi or ShowInputKind.RtmpIngest or ShowInputKind.Browser or ShowInputKind.BarsTone
                ? showInput.CaptureDeviceId
                : null;
            // #1460: a share-input layer is stored bound to the INPUT (Fixed + slot, no ids), so it
            // follows a later reassignment of that input; ResolveRouteFromShowInput turns it into
            // the screen-share mode at sync (ShowInputRosterService.ApplySlotRoute).
            _route.Mode = showInput.Kind is ShowInputKind.ZoomParticipant or ShowInputKind.ZoomScreenShare
                ? SourceRouteMode.Fixed
                : SourceRouteMode.CaptureDevice;
        }
        else
        {
            if (ProductionRoleService.IsRoleOption(ParticipantId))
            {
                // Role route: no concrete participant is stored — the sync-time
                // resolver maps the role to its current holder.
                _route.Mode = SourceRouteMode.Fixed;
                _route.ParticipantId = null;
                _route.CaptureDeviceId = null;
                _route.ShowInputSlotNumber = null;
                _route.SpotlightIndex = null;
            }
            else if (TryParseMediaAssetValue(ParticipantId, out var mediaAssetId))
            {
                _route.Mode = SourceRouteMode.Fixed;
                _route.ParticipantId = ShowInputRosterService.ToMediaSourceId(mediaAssetId);
                _route.CaptureDeviceId = null;
                _route.ShowInputSlotNumber = null;
                _route.SpotlightIndex = null;
            }
            else if (TryParseCaptureDeviceValue(ParticipantId, out var captureDeviceId))
            {
                _route.Mode = SourceRouteMode.CaptureDevice;
                _route.ParticipantId = null;
                _route.CaptureDeviceId = captureDeviceId;
            }
            else if (Mode is "fixed" or "spotlight")
            {
                _route.ParticipantId = ParticipantId;
                _route.CaptureDeviceId = null;
            }
            else if (Mode is "active-speaker" or "screen-share" &&
                _participants.Any(participant => string.Equals(participant.Id, ParticipantId, StringComparison.Ordinal)))
            {
                _route.Mode = SourceRouteMode.Fixed;
                _route.ParticipantId = ParticipantId;
                _route.CaptureDeviceId = null;
            }
            else if (Mode is "capture-input")
            {
                _route.ParticipantId = null;
                _route.CaptureDeviceId = ParticipantId;
            }
            else
            {
                _route.ParticipantId = null;
                _route.CaptureDeviceId = null;
            }
        }

        SetModeSilently(SceneRoutingService.ModeToWire(_route.Mode));

        _route.AudioRole = SceneRoutingService.AudioRoleFromWire(AudioRole);
        _route.CanvasRect = new NormalizedCanvasRect
        {
            X = X,
            Y = Y,
            Width = Width,
            Height = Height
        };
        _route.CanvasRect.Clamp(_route.WorkspaceAuthored||IsTilesWall?24/CanvasPixelWidth:.08,_route.WorkspaceAuthored||IsTilesWall?24/CanvasPixelHeight:.08);
        var fitMode = SceneRoutingService.NormalizeFitMode(FitMode);
        // A different value here is the operator's choice (the inspector or the
        // Studio layer menu); SyncFromRoute sets FitMode with notifications off.
        if (!string.Equals(_route.FitMode, fitMode, StringComparison.Ordinal)) _route.FitModeExplicit = true;
        _route.FitMode = fitMode;
        _route.BorderStyle = SceneRoutingService.NormalizeBorderStyle(BorderStyle);
        _route.BorderColor = SceneRoutingService.NormalizeBorderColor(BorderColor);
        _route.BorderThickness = Math.Clamp(BorderThickness, 0, 12);
        _route.SourceScale = SceneRoutingService.NormalizeSourceScale(SourceScale);
        _route.SourceOffsetX = SceneRoutingService.NormalizeSourceOffset(SourceOffsetX);
        _route.SourceOffsetY = SceneRoutingService.NormalizeSourceOffset(SourceOffsetY);
        _route.Opacity = Math.Clamp(OpacityPercent / 100.0, 0, 1.0);
        _route.SourceFramingModified = SceneRoutingService.HasModifiedSourceFraming(
            _route.FitMode,
            _route.SourceScale,
            _route.SourceOffsetX,
            _route.SourceOffsetY);
        // Scene order belongs to the workspace, independent of the route lookup index.
        OnPropertyChanged(nameof(SourceColorGradeId));
        OnPropertyChanged(nameof(ColorGradeSummary));
        OnPropertyChanged(nameof(FramingSummary));
    }

    private void ApplyVisualChange()
    {
        if (_suppressChangeNotification)
        {
            return;
        }

        ApplyRoute();
        _onChanged(this);
    }

    private void RefreshSourceOptions()
    {
        var options = BuildSourceOptions(Mode, _participants, _captureDevices, _showInputs, _mediaAssets);
        // Replacing an unchanged list makes ComboBox clear/reselect its value.
        // Preserve the selection and identity of missing/offline sources as well.
        if (ParticipantOptions.Count == options.Count &&
            ParticipantOptions.Zip(options).All(pair => pair.First.Value == pair.Second.Value && pair.First.Label == pair.Second.Label))
            return;
        // Hold the open list still; a replace would select the blank placeholder.
        if (_operatorPickingSource)
        {
            _pendingSourceOptionsRefresh = true;
            return;
        }
        ParticipantOptions = options;
        OnPropertyChanged(nameof(ParticipantOptions));
    }

    private void SetModeSilently(string mode)
    {
        if (string.Equals(Mode, mode, StringComparison.Ordinal))
        {
            return;
        }

        _suppressChangeNotification = true;
        try
        {
            Mode = mode;
        }
        finally
        {
            _suppressChangeNotification = false;
        }
    }

    private static string ResolveSourceId(
        SourceRoute route,
        IReadOnlyList<Participant> participants,
        IReadOnlyList<CaptureDevice> captureDevices,
        IReadOnlyList<ShowInputSlot> showInputs,
        IReadOnlyList<MediaAsset> mediaAssets)
    {
        // Automatic routing owns source resolution; cached participant IDs are not pins.
        if (route.Mode is SourceRouteMode.ActiveSpeaker or SourceRouteMode.ScreenShare or SourceRouteMode.None)
            return string.Empty;

        // R1: role-targeted routes pick as "role:<id>" — the participant is
        // resolved from the role holder at sync time, never stored here.
        if (!string.IsNullOrWhiteSpace(route.ProductionRoleId))
        {
            return ProductionRoleService.ToOptionValue(route.ProductionRoleId);
        }

        if (route.ShowInputSlotNumber is { } slotNumber)
        {
            return FormatShowInputValue(slotNumber);
        }

        if (ShowInputRosterService.TryGetMediaAssetId(route.ParticipantId, out var mediaAssetId))
        {
            return FormatMediaAssetValue(mediaAssetId);
        }

        return route.Mode == SourceRouteMode.CaptureDevice
            ? FormatCaptureDeviceValue(route.CaptureDeviceId ?? string.Empty)
            : route.ParticipantId ?? string.Empty;
    }

    private static IReadOnlyList<RouteSelectOption> BuildSourceOptions(
        string mode,
        IReadOnlyList<Participant> participants,
        IReadOnlyList<CaptureDevice> captureDevices,
        IReadOnlyList<ShowInputSlot> showInputs,
        IReadOnlyList<MediaAsset> mediaAssets)
    {
        var showInputOptions = showInputs
            // #1538 phase 2: an audio-only input (the Zoom feed) is never a picture source.
            .Where(slot => !ShowInputRosterService.IsAudioOnlyKind(slot.Kind))
            .Select(slot => new RouteSelectOption
            {
                Value = FormatShowInputValue(slot.SlotNumber),
                Label = !slot.IsAssigned
                    ? $"{slot.SlotLabel} — Unassigned"
                    : $"{slot.SlotLabel} — {ResolveShowInputSourceLabel(slot, participants, captureDevices)}{(slot.InShow ? "" : " · Not in show")}"
            })
            .ToList();

        var captureOptions = captureDevices
            .Select(device => new RouteSelectOption
            {
                Value = FormatCaptureDeviceValue(device.Id),
                Label = $"{device.Name} - {device.FormatLabel}"
            });

        var participantOptions = participants
            .Select(participant => new RouteSelectOption
            {
                Value = participant.Id,
                Label = participant.Name
            });

        var mediaOptions = mediaAssets
            .Where(IsVisualMediaAsset)
            .Select(asset => new RouteSelectOption
            {
                Value = FormatMediaAssetValue(asset.Id),
                Label = $"Media - {asset.Name}"
            });

        // R1: role targets — valid for fixed-style routes; picking one converts
        // the layer to a role route, picking a person converts it back.
        var roleOptions = ProductionRoleService.Roles
            .Select(role => new RouteSelectOption
            {
                Value = ProductionRoleService.ToOptionValue(role.Value),
                Label = $"Role: {role.Label}"
            });

        var automaticLabel = mode switch
        {
            "active-speaker" => "Automatic - Active Speaker",
            "screen-share" => "Automatic - Screen Share",
            "spotlight" => "Automatic - Spotlight",
            _ => "Choose a source"
        };
        return new[] { new RouteSelectOption { Value = string.Empty, Label = automaticLabel } }
            .Concat(SceneRoutingService.RouteModeOptions.Where(option =>
                option.Value != mode && option.Value is "active-speaker" or "screen-share"))
            .Concat(showInputOptions)
            .Concat(roleOptions)
            .Concat(captureOptions)
            .Concat(mediaOptions)
            .Concat(participantOptions)
            .ToList();
    }

    private static string FormatShowInputValue(int slotNumber) => $"input-{slotNumber:00}";

    private static string FormatMediaAssetValue(string value) =>
        string.IsNullOrWhiteSpace(value) || value.StartsWith(MediaValuePrefix, StringComparison.OrdinalIgnoreCase)
            ? value
            : $"{MediaValuePrefix}{value}";

    private static string FormatCaptureDeviceValue(string value) =>
        string.IsNullOrWhiteSpace(value) || value.StartsWith(CaptureValuePrefix, StringComparison.OrdinalIgnoreCase)
            ? value
            : $"{CaptureValuePrefix}{value}";

    private static bool TryParseShowInputValue(string? value, out int slotNumber)
    {
        slotNumber = 0;
        return value is { Length: 8 } &&
            value.StartsWith("input-", StringComparison.OrdinalIgnoreCase) &&
            int.TryParse(value[6..], out slotNumber);
    }

    private static bool TryParseCaptureDeviceValue(string? value, out string captureDeviceId)
    {
        captureDeviceId = string.Empty;
        if (string.IsNullOrWhiteSpace(value) ||
            !value.StartsWith(CaptureValuePrefix, StringComparison.OrdinalIgnoreCase))
        {
            return false;
        }

        captureDeviceId = value[CaptureValuePrefix.Length..];
        return captureDeviceId.Length > 0;
    }

    private static bool TryParseMediaAssetValue(string? value, out string mediaAssetId)
    {
        mediaAssetId = string.Empty;
        if (string.IsNullOrWhiteSpace(value) ||
            !value.StartsWith(MediaValuePrefix, StringComparison.OrdinalIgnoreCase))
        {
            return false;
        }

        mediaAssetId = value[MediaValuePrefix.Length..];
        return mediaAssetId.Length > 0;
    }

    private static bool IsVisualMediaAsset(MediaAsset asset) =>
        asset.Kind.Equals("video", StringComparison.OrdinalIgnoreCase) ||
        asset.Kind.Equals("image", StringComparison.OrdinalIgnoreCase) ||
        asset.Kind.Equals("lower-third", StringComparison.OrdinalIgnoreCase);

    private static string ResolveShowInputSourceLabel(
        ShowInputSlot slot,
        IReadOnlyList<Participant> participants,
        IReadOnlyList<CaptureDevice> captureDevices)
    {
        if (slot.Kind == ShowInputKind.ZoomParticipant &&
            slot.ParticipantId is { Length: > 0 } participantId)
        {
            return participants.FirstOrDefault(participant => participant.Id == participantId)?.Name ??
                participantId;
        }

        if (slot.CaptureDeviceId is { Length: > 0 } captureDeviceId)
        {
            return captureDevices.FirstOrDefault(device => device.Id == captureDeviceId)?.Name ??
                captureDeviceId;
        }

        return slot.KindLabel;
    }

    private static string? ResolveColorGradeSourceId(SourceRoute route)
    {
        if (route.Mode == SourceRouteMode.CaptureDevice && route.CaptureDeviceId is { Length: > 0 } captureDeviceId)
        {
            return FormatCaptureDeviceValue(captureDeviceId);
        }

        return route.ParticipantId;
    }
}
