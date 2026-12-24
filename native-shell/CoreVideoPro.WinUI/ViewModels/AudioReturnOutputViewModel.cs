using System.Collections.ObjectModel;
using System.Globalization;
using CommunityToolkit.Mvvm.ComponentModel;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Models;
using Microsoft.UI.Xaml.Media;
using Windows.UI;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>
/// One audio return device output row on the Output page (#1538 spec §6.2, docs/reference/audio-returns.md): a return
/// bus (RET 1..RET 4) played into an audio device. The operator picks the device and switches it on; status, latency
/// and the counters are the core's measured <c>audioRoutingMatrix.returnOutputs[]</c> entry, never the shell's intent.
/// The chosen device is kept by id: a device that disappears mid-show stays the target (the core shows the error and
/// retries until it is back), it is never swapped for another device.
/// </summary>
public sealed partial class AudioReturnOutputViewModel : ObservableObject
{
    private bool _settingDevices;

    public AudioReturnOutputViewModel(int number)
    {
        Number = number;
        BusId = $"ret-{number}";
        Label = $"RET {number}";
    }

    public int Number { get; }
    public string BusId { get; }
    public string Label { get; }

    /// <summary>Devices the output can open: real endpoints only (the "system default" entry has no device id and a
    /// return must never follow the default device around).</summary>
    public ObservableCollection<AudioRenderDevice> Devices { get; } = [];

    [ObservableProperty]
    private AudioRenderDevice? _selectedDevice;

    /// <summary>The target device's id (the core's endpoint id) and name; empty = none chosen.</summary>
    [ObservableProperty]
    [NotifyPropertyChangedFor(nameof(CanTurnOn))]
    private string _deviceId = string.Empty;

    [ObservableProperty]
    private string _deviceName = string.Empty;

    [ObservableProperty]
    [NotifyPropertyChangedFor(nameof(StatusLabel), nameof(IsError), nameof(LatencyLabel), nameof(ModeLabel), nameof(StatusBrush))]
    private bool _isOn;

    [ObservableProperty]
    [NotifyPropertyChangedFor(nameof(StatusLabel), nameof(IsError), nameof(LatencyLabel), nameof(ModeLabel), nameof(StatusBrush))]
    private NativeMediaCoreAudioReturnOutput? _core;

    public bool CanTurnOn => DeviceId.Length > 0;

    public bool IsError => IsOn && Core?.State == "error";

    public string StatusLabel => !IsOn
        ? "Off"
        : Core is null
            ? "Starting"
            : Core.State switch
            {
                "running" => "Live",
                "starting" => "Starting",
                "error" => string.IsNullOrWhiteSpace(Core.Error) ? "Error" : $"Error · {Core.Error}",
                _ => "Off",
            };

    /// <summary>Red for an error, green while live, muted otherwise.</summary>
    public Brush StatusBrush => new SolidColorBrush(IsError
        ? Color.FromArgb(255, 229, 67, 63)
        : IsOn && Core is { State: "running" }
            ? Color.FromArgb(255, 34, 200, 110)
            : Color.FromArgb(255, 140, 154, 148));

    public string ModeLabel => IsOn && Core is { State: "running" } core ? (core.Exclusive ? "Exclusive" : "Shared") : string.Empty;

    public string LatencyLabel => IsOn && Core is { State: "running", LatencyMs: > 0 } core
        ? core.LatencyMs.ToString("0.0", CultureInfo.InvariantCulture) + " ms"
        : "—";

    /// <summary>The <c>set-audio-return-output</c> wire for this row.</summary>
    public MediaCoreAudioReturnOutputWire ToWire() => new(BusId, DeviceId, DeviceName, IsOn && DeviceId.Length > 0);

    /// <summary>Replaces the device list and re-selects the target by id. A target that is not in the list stays the
    /// target (no selection shown).</summary>
    public void SetDevices(IEnumerable<AudioRenderDevice> devices)
    {
        _settingDevices = true;
        try
        {
            Devices.Clear();
            foreach (var device in devices.Where(device => !string.IsNullOrWhiteSpace(device.NativeDeviceId)))
                Devices.Add(device);
            SelectedDevice = Devices.FirstOrDefault(device =>
                string.Equals(device.NativeDeviceId, DeviceId, StringComparison.OrdinalIgnoreCase));
        }
        finally
        {
            _settingDevices = false;
        }
    }

    /// <summary>Restores a saved target (no operator edit).</summary>
    public void RestoreDevice(string deviceId, string deviceName)
    {
        DeviceId = deviceId ?? string.Empty;
        DeviceName = deviceName ?? string.Empty;
        SetDevices(Devices.ToList());
    }

    partial void OnSelectedDeviceChanged(AudioRenderDevice? value)
    {
        if (_settingDevices || value is null) return;
        DeviceName = value.Name;
        DeviceId = value.NativeDeviceId;
    }
}
