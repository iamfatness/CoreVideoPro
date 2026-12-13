using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.ViewModels;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

public sealed class ShowInputSlotViewModelTests
{
    [Fact]
    public void SourcePolicyVisibilityFollowsAssignmentWithoutDiscardingUnavailableGuest()
    {
        var slot = new ShowInputSlot { SlotNumber = 1 };
        var editor = new ShowInputSlotViewModel(slot, () => { });
        var changes = new List<string?>();
        editor.PropertyChanged += (_, args) => changes.Add(args.PropertyName);
        Assert.False(editor.ShowSourcePolicies);
        slot.Kind = ShowInputKind.ZoomParticipant;
        slot.ParticipantId = "guest-42";
        Assert.True(editor.ShowSourcePolicies);
        Assert.Contains(nameof(editor.ShowSourcePolicies), changes);
        editor.RefreshSourceOptions([], []);
        Assert.True(editor.IsSourceMissing);
        Assert.True(editor.ShowSourcePolicies);
        Assert.Equal("zoom:guest-42", editor.SourceId);
        editor.Unassign();
        Assert.False(editor.ShowSourcePolicies);
        slot.Kind = ShowInputKind.UvcWebcam;
        slot.CaptureDeviceId = "camera";
        Assert.True(editor.ShowSourcePolicies);
        Assert.False(editor.CaptureDropoutPolicyApplies);
    }

    [Fact]
    public void ChangingKindRefreshesSourceOptionsForSelectedInputType()
    {
        var slot = new ShowInputSlot { SlotNumber = 1 };
        var editor = new ShowInputSlotViewModel(slot, () => { });
        var devices = new[]
        {
            Device("cam-uvc", "USB Capture", "uvc"),
            Device("srt-ingest-01", "SRT 1", "srt"),
            Device("decklink", "DeckLink", "blackmagic")
        };

        editor.RefreshSourceOptions([], devices);

        // SRC-1: kind changes filter the per-kind options but NEVER auto-select a source
        // (the old auto-pick could silently re-point a slot mid-show). Selection is an
        // explicit operator action via the unified picker; the kind then follows the pick.
        editor.Kind = ShowInputKind.UvcWebcam;
        Assert.Equal(["cam-uvc"], editor.SourceOptions.Select(option => option.Value));
        Assert.Null(editor.SelectedSourceId);

        editor.SelectedUnifiedSourceId = "capture:srt-ingest-01";
        Assert.Equal(ShowInputKind.SrtIngest, editor.Kind);
        Assert.Equal(["srt-ingest-01"], editor.SourceOptions.Select(option => option.Value));
        Assert.Equal("srt-ingest-01", editor.SelectedSourceId);
    }

    [Fact]
    public void DisplayName_DefaultsToDerivedNameAndPersistsOverrideKeyedByCanonicalSourceId()
    {
        var overrides = new Dictionary<string, string>(StringComparer.Ordinal);
        var slot = new ShowInputSlot { SlotNumber = 1 };
        var editor = new ShowInputSlotViewModel(
            slot,
            () => { },
            resolveDisplayName: (sourceId, derived) =>
                sourceId is not null && overrides.TryGetValue(sourceId, out var name) ? name : derived,
            setDisplayName: (sourceId, name) =>
            {
                if (sourceId is null)
                {
                    return;
                }

                if (string.IsNullOrWhiteSpace(name))
                {
                    overrides.Remove(sourceId);
                }
                else
                {
                    overrides[sourceId] = name;
                }
            });

        editor.RefreshSourceOptions([], [Device("cam-uvc", "USB Capture", "uvc")]);
        // SRC-1: explicit pick (no auto-select); kind is inferred from the source.
        editor.SelectedUnifiedSourceId = "capture:cam-uvc";
        Assert.Equal(ShowInputKind.UvcWebcam, editor.Kind);

        // Defaults to the derived device name.
        Assert.Equal("capture:cam-uvc", editor.SourceId);
        Assert.Equal("USB Capture", editor.DisplayName);
        Assert.True(editor.IsDisplayNameEditable);

        // Setting a name stores an override keyed by the canonical source id.
        editor.DisplayName = "Main Camera";
        Assert.Equal("Main Camera", overrides["capture:cam-uvc"]);
        Assert.Equal("Main Camera", editor.DisplayName);

        // Clearing it (or matching the derived name) resets to the derived name.
        editor.DisplayName = "  ";
        Assert.False(overrides.ContainsKey("capture:cam-uvc"));
        Assert.Equal("USB Capture", editor.DisplayName);
    }

    [Fact]
    public void DisplayName_IsNotEditableWhenUnassigned()
    {
        var editor = new ShowInputSlotViewModel(new ShowInputSlot { SlotNumber = 2 }, () => { });
        Assert.Null(editor.SourceId);
        Assert.False(editor.IsDisplayNameEditable);
    }

    [Fact]
    public void DirectCaptureReplacementPublishesCurrentAvailabilityAndRetainsDeviceOptions()
    {
        var slot = new ShowInputSlot { SlotNumber = 1, Kind = ShowInputKind.UvcWebcam, CaptureDeviceId = "absent" };
        ShowInputSlotViewModel? editor = null;
        var observed = new List<(string? Id, bool Missing)>();
        editor = new ShowInputSlotViewModel(slot, () => observed.Add((editor!.SourceId, editor.IsSourceMissing)));
        editor.RefreshSourceOptions([], [Device("live", "Live webcam", "uvc")]);
        Assert.True(editor.IsSourceMissing);
        observed.Clear();
        editor.CaptureDeviceId = "live";
        Assert.Equal(new[] { ((string?)"capture:live", false) }, observed);
        Assert.Contains(editor.UnifiedSourceOptions, option => option.Value == "capture:live");
        observed.Clear();
        editor.CaptureDeviceId = "absent-again";
        Assert.Equal(new[] { ((string?)"capture:absent-again", true) }, observed);
        Assert.Equal("capture:absent-again", editor.SourceId); // Never silently substitute the live device.
    }

    // #1425 Task 6: the on-air default (Mukana registration, else the cleaned Zoom name) comes from the view model's
    // name book through two delegates; typed text still layers over it and a default is never stored as typed.
    private const string BillRaw = "Bill Davis | 1685 | Austin";

    private static (ShowInputSlotViewModel Editor, Dictionary<string, string> Typed, List<(string? Id, string? Name, string? Line)> Applied)
        MukanaEditor()
    {
        var typed = new Dictionary<string, string>(StringComparer.Ordinal);
        var applied = new List<(string? Id, string? Name, string? Line)>();
        var slot = new ShowInputSlot { SlotNumber = 1, Kind = ShowInputKind.ZoomParticipant, ParticipantId = "42" };
        var editor = new ShowInputSlotViewModel(
            slot,
            () => { },
            resolveDisplayName: (id, derived) => id is not null && typed.TryGetValue(id, out var t) ? t : derived,
            setDisplayName: (id, name) =>
            {
                applied.Add((id, name, null));
                if (id is null) return;
                if (name is null) typed.Remove(id); else typed[id] = name;
            },
            applyText: (id, name, line) => applied.Add((id, name, line)),
            defaultName: (id, raw) => id == "zoom:42" && raw == BillRaw ? "Bill Davis" : raw,
            defaultLine: (id, derived) => id == "zoom:42" ? "Austin" : derived);
        editor.RefreshSourceOptions([new Participant { Id = "42", Name = BillRaw, Title = "Guest" }], []);
        return (editor, typed, applied);
    }

    [Fact]
    public void DisplayName_returns_mukana_default()
    {
        var (editor, _, _) = MukanaEditor();

        Assert.Equal("Bill Davis", editor.DisplayName);
        Assert.Equal("Bill Davis", editor.DefaultDisplayName);
    }

    [Fact]
    public void DisplayName_set_to_default_stores_no_override()
    {
        var (editor, typed, applied) = MukanaEditor();

        editor.DisplayName = "Bill Davis";

        Assert.Equal(("zoom:42", (string?)null, (string?)null), applied.Single());
        Assert.Empty(typed);
    }

    [Fact]
    public void ApplyLowerThirdText_default_name_stores_no_override()
    {
        var (editor, _, applied) = MukanaEditor();

        editor.ApplyLowerThirdText("Bill Davis", "", useDefault: true);

        Assert.Equal(("zoom:42", (string?)null, (string?)null), applied.Single());
    }

    [Fact]
    public void Apply_with_default_shown_at_open_stores_no_override_after_the_book_changes()
    {
        var mukana = true;   // the link is removed (or the switch turned off) while the flyout is open
        var applied = new List<(string? Id, string? Name, string? Line)>();
        var slot = new ShowInputSlot { SlotNumber = 1, Kind = ShowInputKind.ZoomParticipant, ParticipantId = "42" };
        var editor = new ShowInputSlotViewModel(slot, () => { },
            applyText: (id, name, line) => applied.Add((id, name, line)),
            defaultName: (id, raw) => mukana ? "William Davis" : "Will",
            defaultLine: (id, derived) => mukana ? "Austin" : derived);
        editor.RefreshSourceOptions([new Participant { Id = "42", Name = "Will", Title = "Guest" }], []);
        var shownName = editor.DefaultDisplayName;
        var shownLine = editor.DefaultSecondaryLine;
        mukana = false;

        editor.ApplyLowerThirdText("William Davis", "Austin", useDefault: false, shownName, shownLine);

        Assert.Equal(("zoom:42", (string?)null, (string?)null), applied.Single());
    }

    [Fact]
    public void Apply_with_genuinely_typed_text_still_stores_it()
    {
        var (editor, _, applied) = MukanaEditor();

        editor.ApplyLowerThirdText("Billy", "Chair", useDefault: false, "Bill Davis", "Austin");

        Assert.Equal(("zoom:42", (string?)"Billy", (string?)"Chair"), applied.Single());
    }

    [Fact]
    public void DefaultSecondaryLine_is_mukana_location()
    {
        var (editor, _, _) = MukanaEditor();

        Assert.Equal("Austin", editor.DefaultSecondaryLine);
        Assert.Equal("Austin", editor.SecondaryLine);
    }

    private static CaptureDevice Device(string id, string name, string vendor) =>
        new()
        {
            Id = id,
            NativeDeviceId = $"native-{id}",
            Name = name,
            Vendor = vendor,
            Inputs = [new CaptureDeviceInput { Id = "input-1", Label = "Input 1" }],
            SelectedInputId = "input-1",
            Width = 1920,
            Height = 1080,
            FrameRate = 60,
            ConnectionState = CaptureConnectionState.Detected,
            SignalPresent = false
        };

    [Fact]
    public void TypingAName_RaisesTheOriginCaptionAndTooltip()
    {
        var slot = new ShowInputSlot { SlotNumber = 1 };
        var editor = new ShowInputSlotViewModel(slot, () => { });
        var changes = new List<string?>();
        editor.PropertyChanged += (_, args) => changes.Add(args.PropertyName);
        editor.DisplayName = "Typed";
        Assert.Contains(nameof(editor.NameOriginCaption), changes);
        Assert.Contains(nameof(editor.NameOriginTooltip), changes);
        changes.Clear();
        editor.ApplyLowerThirdText("Other", "", true);
        Assert.Contains(nameof(editor.NameOriginCaption), changes);
        Assert.Contains(nameof(editor.NameOriginTooltip), changes);
    }
}
