using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Models;
using System.Globalization;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>Grade controls and native observations only; never processes pixels.</summary>
public sealed partial class ColorGradeEditorViewModel : ObservableObject
{
    public static IReadOnlyList<string> LutOptions { get; } =
        ["none", "neutral", "warm-film", "cool-broadcast", "punch"];

    public ColorGradeEditorViewModel(string sourceId, string sourceName, ColorGrade grade, long appliedRevision = 0)
    {
        SourceId = sourceId; SourceName = sourceName; _appliedRevision = appliedRevision;
        _lut = grade.Lut; _exposure = grade.Exposure; _contrast = grade.Contrast;
        _saturation = grade.Saturation; _temperature = grade.Temperature;
        InitializeAdvancedGrade(grade.Advanced);
        _nativeSurface = WaitingSurface();
    }
    public string InstanceId { get; } = Guid.NewGuid().ToString("N");
    public string SourceId { get; }
    public string SourceName { get; }
    public string HeaderTitle => $"Color grade - {SourceName}";
    public long Revision { get; private set; }
    [ObservableProperty, NotifyPropertyChangedFor(nameof(Summary))] private string _lut;
    [ObservableProperty, NotifyPropertyChangedFor(nameof(Summary))] private int _exposure;
    [ObservableProperty, NotifyPropertyChangedFor(nameof(Summary))] private int _contrast;
    [ObservableProperty, NotifyPropertyChangedFor(nameof(Summary))] private int _saturation;
    [ObservableProperty, NotifyPropertyChangedFor(nameof(Summary))] private int _temperature;
    [ObservableProperty] private bool _liveEditing = true;
    [ObservableProperty] private bool _compareOriginal;
    [ObservableProperty, NotifyPropertyChangedFor(nameof(HasPreview))] private VideoSurfaceState _nativeSurface;
    [ObservableProperty] private string _previewStatus = "Waiting for native grading preview.";
    public string Summary => CurrentGrade.Summary;
    public bool HasPreview => NativeSurface.PendingSharedHandle is { IsValid: true };
    public ColorGrade CurrentGrade => new() { Lut = Lut, Exposure = Exposure, Contrast = Contrast,
        Saturation = Saturation, Temperature = Temperature, Advanced = GradeDocument?.Copy() };
    public ColorGrade PreviewGrade => CompareOriginal ? new() { Lut = "none" } : CurrentGrade;
    public event EventHandler? PreviewRequested;
    public event EventHandler<ColorGrade>? GradeChanged;
    public event EventHandler<ColorGrade>? GradeSaved;
    public event EventHandler? Closed;
    partial void OnLutChanging(string value) => RememberGrade();
    partial void OnLutChanged(string value) => OnGradeEdited();
    partial void OnExposureChanging(int value) => RememberGrade();
    partial void OnExposureChanged(int value) => OnGradeEdited();
    partial void OnContrastChanging(int value) => RememberGrade();
    partial void OnContrastChanged(int value) => OnGradeEdited();
    partial void OnSaturationChanging(int value) => RememberGrade();
    partial void OnSaturationChanged(int value) => OnGradeEdited();
    partial void OnTemperatureChanging(int value) => RememberGrade();
    partial void OnTemperatureChanged(int value) => OnGradeEdited();
    partial void OnCompareOriginalChanged(bool value) => RequestPreview();
    partial void OnLiveEditingChanged(bool value) { if (value) QueueLiveGrade(); }
    private void OnGradeEdited()
    {
        if (_restoringGrade) return;
        RequestPreview();
        if (LiveEditing) QueueLiveGrade();
    }
    private long _firstGraphicsRevision;
    private long _displayedGraphicsRevision = -1;
    /// <summary>The newest graphics draft revision whose native pixels the surface shows (-1: none yet). Only moves
    /// forward; the Designer canvas holds its selection outline until this reaches <see cref="Revision"/>.</summary>
    public long DisplayedGraphicsRevision => _displayedGraphicsRevision;

    private void RequestPreview(bool keepGraphicsFrame = false)
    {
        ++Revision;
        ContinuousGraphicsPreview = keepGraphicsFrame;
        ScopeSurface = VideoSurfaceState.Waiting(VideoSurfaceKind.Participant,$"grade:scopes:{InstanceId}","Scopes");
        if (!keepGraphicsFrame)
        {
            _firstGraphicsRevision = Revision;
            NativeSurface = WaitingSurface();
        }
        PreviewStatus = CompareOriginal ? "Preparing original source comparison (monitor only)." : "Applying draft to native preview.";
        PreviewRequested?.Invoke(this, EventArgs.Empty);
    }
    public void SetNativeUnavailable(string reason)
    {
        _firstGraphicsRevision = Revision;
        ContinuousGraphicsPreview = false;
        NativeSurface = WaitingSurface() with { StatusLine = reason };
        PreviewStatus = reason;
        ScopeSurface = VideoSurfaceState.Waiting(VideoSurfaceKind.Participant,$"grade:scopes:{InstanceId}","Scopes"); ScopeStatus = reason;
    }
    public void ObserveNativePreview(GradePreviewObservation observation)
    {
        if (observation.InstanceId != InstanceId || observation.SourceId != SourceId) return;
        if (ContinuousGraphicsPreview)
        {
            // The pointer can be ahead of a completed native frame. Accept only forward
            // progress within this private edit, and hold its pixels during preparation.
            if (observation.Revision < _firstGraphicsRevision || observation.Revision < _displayedGraphicsRevision ||
                observation.Revision > Revision ||
                (observation.Revision != Revision && observation.Status != "ready") ||
                (observation.Status == "preparing" && HasPreview)) return;
        }
        else if (observation.Revision != Revision) return;

        ObserveScopes(observation);
        var label = observation.Status switch {
            "ready" => CompareOriginal ? "Original source — monitor comparison only" : "Native graded source",
            "stale" => "Source is not advancing — last native image held",
            "held" => "Source unavailable — last native image held",
            "preparing" => "Preparing native grading preview",
            _ => $"Native preview unavailable: {observation.Reason}"
        };
        PreviewStatus = label;
        if (observation.Status is "held" or "stale") PreviewStatus += $" · source unchanged {observation.SourceAgeMs/1000d:0.0}s";
        if (observation.Status is not ("ready" or "held" or "stale") || observation.Texture is not { } texture ||
            string.IsNullOrEmpty(texture.SharedHandleHex) ||
            !ulong.TryParse(texture.SharedHandleHex.Replace("0x", "", StringComparison.OrdinalIgnoreCase),
                NumberStyles.HexNumber, CultureInfo.InvariantCulture, out var handle) || handle == 0)
        {
            if (ContinuousGraphicsPreview && observation.Revision < Revision) return;
            if (observation.Status == "unavailable") _firstGraphicsRevision = Revision;
            NativeSurface = WaitingSurface() with { StatusLine = label }; return;
        }
        if (LowerThirdPreview?.Graphics is not null) _displayedGraphicsRevision = observation.Revision;
        NativeSurface = WaitingSurface() with { StatusLine = string.IsNullOrWhiteSpace(observation.Reason) ? label : $"{label} · {observation.Reason}",
            PendingSharedHandle = new SharedTextureHandle { NtHandle = handle, Width = texture.Width,
                Height = texture.Height, Format = texture.Format, FrameNumber = texture.FrameNumber } };
        ObserveGradeAuthority(observation);
    }
    private VideoSurfaceState WaitingSurface() => VideoSurfaceState.Waiting(VideoSurfaceKind.Participant,
        $"grade:{InstanceId}", SourceName);
    [RelayCommand(CanExecute = nameof(CanSubmitGrade))] private async Task Save()
    {
        var grade = CurrentGrade;
        if (await SubmitGradeAsync(grade)) GradeSaved?.Invoke(this, grade);
    }
    [RelayCommand] private void Close() => Closed?.Invoke(this, EventArgs.Empty);
}
