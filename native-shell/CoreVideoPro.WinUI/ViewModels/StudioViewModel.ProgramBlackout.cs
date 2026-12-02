using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.ViewModels;

public sealed partial class StudioViewModel
{
    [ObservableProperty]
    [NotifyPropertyChangedFor(nameof(ProgramBlackoutBrush))]
    private bool _programBlackout;
    public Microsoft.UI.Xaml.Media.SolidColorBrush ProgramBlackoutBrush => new(ProgramBlackout
        ? Windows.UI.Color.FromArgb(255, 240, 82, 82) : Windows.UI.Color.FromArgb(255, 65, 72, 78));
    [ObservableProperty] private string _programBlackoutLabel = "Fade to Black";

    private ProgramBlackoutAdmission? _programBlackoutAdmission;
    private ProgramBlackoutAdmission BlackoutAdmission
    {
        get
        {
            if (_programBlackoutAdmission is not null) return _programBlackoutAdmission;
            var admission = new ProgramBlackoutAdmission(new BridgeBlackoutCore(_bridge), () => ProgramBlackout);
            admission.Acknowledged += ApplyProgramBlackoutSnapshot;
            admission.RefusalNoticeChanged += () =>
            {
                OnPropertyChanged(nameof(ProgramBlackoutRefusal));
                OnPropertyChanged(nameof(HasProgramBlackoutRefusal));
            };
            return _programBlackoutAdmission = admission;
        }
    }

    /// <summary>The last FTB refusal, shown in the Studio console (an error bar over the monitors) until the next press
    /// succeeds or the operator closes it.</summary>
    public string ProgramBlackoutRefusal => _programBlackoutAdmission?.RefusalNotice ?? "";
    public bool HasProgramBlackoutRefusal
    {
        get => _programBlackoutAdmission?.RefusalNotice is not null;
        set { if (!value) _programBlackoutAdmission?.DismissNotice(); }
    }

    /// <summary>Final review I5: a respawned core is given back the operator's black. Called at each core handshake (with no
    /// snapshot: the cached one is the old core's) and with each published snapshot.</summary>
    private void ObserveProgramBlackoutCore(NativeMediaCoreStateSnapshot? snapshot) =>
        BlackoutAdmission.ObserveCore(snapshot, mayReassert: !_bridge.Supervisor.HostedReadOnly);

    private void ApplyProgramBlackoutSnapshot(NativeMediaCoreStateSnapshot snapshot)
    {
        ProgramBlackout = snapshot.ProgramBlackout == true;
        ProgramBlackoutLabel = snapshot.ProgramBlackout switch
        {
            true when snapshot.ProgramBlackoutOpacity < .999 => "Fading to black",
            true => "BLACK · Restore",
            false when snapshot.ProgramBlackoutOpacity > .001 => "Restoring picture",
            _ => "Fade to Black"
        };
    }

    // Concurrent executions are allowed so a quick second press (button or Ctrl+Shift+B) queues instead of being refused
    // by CanExecute while the first is in flight; the admission serializes them in press order.
    [RelayCommand(AllowConcurrentExecutions = true)]
    private async Task ToggleProgramBlackout() => await SetProgramBlackoutAsync(null);

    // All callers share admission and native observation, including remote set/toggle.
    public async Task<ControlInvokeResult> SetProgramBlackoutAsync(bool? enabled)
    {
        var result = await BlackoutAdmission.SetAsync(enabled);
        CommandStatus = result.Ok
            ? (ProgramBlackout ? "Fading Program to black — audio continues" : "Restoring Program picture")
            : result.Error ?? "FTB unavailable";
        if (!result.Ok) LaunchLog.Write($"ftb: refused: {result.Error}");
        return result;
    }

    private sealed class BridgeBlackoutCore(MediaCoreBridgeService bridge) : IProgramBlackoutCore
    {
        public bool Running => bridge.Running;
        public int Generation => bridge.CoreGeneration;
        public NativeMediaCoreStateSnapshot? LastSnapshot => bridge.LastSnapshot;
        public Task<NativeMediaCoreStateSnapshot> SendOnStopLaneAsync(IReadOnlyList<NativeMediaCoreCommand> commands) =>
            bridge.SyncWithStopIntentAsync(commands, stopIntent: true);
    }
}
