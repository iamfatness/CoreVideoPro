using System.Collections.ObjectModel;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.ViewModels.ShowInputs;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>
/// Characterization tests for <see cref="ShowInputsCoordinator"/> — the ShowInputs roster /
/// assignment / auto-assign / ISO-selection cluster extracted from the StudioViewModel god object
/// (PR3 strangler). These are the FIRST-EVER coverage of the roster→editor projection: they exist
/// because the coordinator is constructible in isolation (a real <see cref="InMemoryShowInputRosterStore"/>
/// + a fake <see cref="IShowInputsHost"/> + a fake <see cref="IMediaCoreBridge"/>), which
/// StudioViewModel itself is not. They lock the golden-path behavior — the 0xc000027b signature
/// gate, auto-assign of free slots, operator unassign, and the ISO × ShowInputs integration
/// (ISO-4) surviving a roster refresh — BEFORE anyone refactors it further.
/// </summary>
public sealed class ShowInputsCoordinatorTests
{
    [Fact]
    public void RecordingDepartureThenStreamStopKeepsTheOriginalTakeUntilRecordStop()
    {
        var (coordinator, host) = Build();
        host.IsoRecordingEnabled = true;
        host.RoomParticipantsForInputs = [new Participant { Id = "p1", Name = "Guest", Health = FeedHealth.Live }];
        coordinator.RefreshShowInputEditors(force: true);
        coordinator.ShowInputEditors[0].SelectedUnifiedSourceId = "zoom:p1";
        coordinator.ShowInputEditors[0].IsoEnabled = true;
        host.RecordingRequested = true;

        IReadOnlyList<NativeMediaCoreCommand> Commands(bool streaming)
        {
            var targets = coordinator.BuildIsoSourceTargets();
            return MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
            {
                ActiveSceneId = "test", Recording = host.RecordingRequested, Streaming = streaming,
                RecordingTargets = MediaCoreProductionSyncContext.DefaultRecordingTargets with
                { IsoSourceIds = targets.SourceIds, IsoParticipantIds = targets.ParticipantIds }
            });
        }
        var original = Commands(true).Single(c => c.Type == "start-recording-session");
        host.RoomParticipantsForInputs = [];
        coordinator.RefreshShowInputEditors(force: true);
        var afterDeparture = Commands(false).Single(c => c.Type == "start-recording-session");
        Assert.Equal(original.ExtensionData!["sessionId"].GetString(), afterDeparture.ExtensionData!["sessionId"].GetString());
        Assert.Equal(new[] { "zoom:p1" }, afterDeparture.ExtensionData["isoSourceIds"].EnumerateArray().Select(id => id.GetString()));
        host.RecordingRequested = false;
        coordinator.ResetRecordingIsoSelection();
        var stopped = Commands(false);
        Assert.Contains(stopped, c => c.Type == "stop-recording-session");
        Assert.DoesNotContain(stopped, c => c.Type == "start-recording-session");
        host.RecordingRequested = true;
        Assert.Empty(coordinator.BuildIsoSourceTargets().SourceIds);
    }

    [Fact]
    public void CaptureReadoutChangesInvalidateIsoWarningWithoutRosterRebuildOrEngineSync()
    {
        var bridge = new FakeMediaCoreBridge();
        var host = new FakeShowInputsHost();
        var coordinator = new ShowInputsCoordinator(bridge, new InMemoryShowInputRosterStore(), host);
        coordinator.RefreshShowInputEditors();
        var rows = coordinator.ShowInputEditors.ToArray();
        var before = host.IsoReadoutRefreshes;

        coordinator.ApplyCaptureReadout(false); // joined, capture not started
        Assert.Equal(before + 1, host.IsoReadoutRefreshes);
        coordinator.ApplyCaptureReadout(true); // same roster; actual capture starts
        Assert.Equal(before + 2, host.IsoReadoutRefreshes);
        for (var i = 0; i < 1000; i++) coordinator.ApplyCaptureReadout(true);
        Assert.Equal(before + 2, host.IsoReadoutRefreshes);
        coordinator.ApplyCaptureReadout(false);
        coordinator.ApplyCaptureReadout(null); // leave/reconnect loses authority
        Assert.Equal(before + 4, host.IsoReadoutRefreshes);
        Assert.Equal(rows, coordinator.ShowInputEditors);
        Assert.Equal(0, bridge.SyncCalls);
    }

    [Fact]
    public void SnapshotFloodWhileUiIsBlockedAppliesOnlyLatestSourceHealth()
    {
        var bridge = new FakeMediaCoreBridge();
        var host = new FakeShowInputsHost();
        var callbacks = new Queue<Action>();
        var source = new SrtIngestSource { Id = "srt-source-01", Number = 1 };
        host.SrtIngestSources.Add(source);
        _ = new ShowInputsCoordinator(bridge, new InMemoryShowInputRosterStore(), host);
        host.Dispatch = callbacks.Enqueue;
        for (var i = 0; i < 1000; i++)
            bridge.EmitRoster(new NativeMediaCoreStateSnapshot { CaptureDevices = [new NativeCaptureDeviceStatus {
                Id = source.DeviceId, Vendor = "srt", ConnectionState = "receiving", LastFrameAgeMs = i
            }] });
        Assert.Single(callbacks);
        callbacks.Dequeue()();
        Assert.Contains("last frame 999 ms", source.RuntimeHealthLabel);
        Assert.Empty(callbacks);
    }

    [Fact]
    public void SrtHealthFactUpdatesSourceWithoutSceneSyncOrTake()
    {
        var bridge = new FakeMediaCoreBridge();
        var host = new FakeShowInputsHost();
        var source = new SrtIngestSource { Id = "srt-source-01", Number = 1 };
        host.SrtIngestSources.Add(source);
        _ = new ShowInputsCoordinator(bridge, new InMemoryShowInputRosterStore(), host);

        bridge.EmitRoster(new NativeMediaCoreStateSnapshot
        {
            CaptureDevices = [new NativeCaptureDeviceStatus
            {
                Id = source.DeviceId, Vendor = "srt", ConnectionState = "receiving",
                LastFrameAgeMs = 83, CodecDecodeErrors = 2, PacketDecodeErrors = 1,
                DecoderFailures = 0, RttMs = null
            }]
        });
        Assert.Contains("receiving", source.RuntimeHealthLabel);
        Assert.Contains("last frame 83 ms", source.RuntimeHealthLabel);
        Assert.Contains("codec errors 2", source.RuntimeHealthLabel);
        Assert.Contains("packet errors 1", source.RuntimeHealthLabel);
        Assert.Contains("RTT unavailable", source.RuntimeHealthLabel);
        Assert.Equal(0, bridge.SyncCalls);

        bridge.EmitRoster(new NativeMediaCoreStateSnapshot());
        Assert.Contains("Engine off", source.RuntimeHealthLabel);
    }

    [Fact]
    public void ReusedZoomIdClearsOldFormatAndRejectsOldSourceFactWithoutTake()
    {
        var bridge = new FakeMediaCoreBridge();
        var host = new FakeShowInputsHost();
        var coordinator = new ShowInputsCoordinator(bridge, new InMemoryShowInputRosterStore(), host);
        using (ShowInputWriteScope.Enter("test"))
        {
            host.ShowInputs[0].Kind = ShowInputKind.ZoomParticipant;
            host.ShowInputs[0].ParticipantId = "42";
            host.ShowInputs[0].InShow = true;
        }
        bridge.EmitRoster(new NativeMediaCoreStateSnapshot
        {
            MeetingState = "in_meeting", RosterEpoch = "1:1:test", RosterRevision = 1,
            Participants = [new RawParticipantEvent { UserId = "42", DisplayName = "First", VideoOn = true, SourceGeneration = 1 }]
        });
        var row = coordinator.MultiviewInputRows.Rows[0];
        bridge.EmitFormat(new ZoomSourceFormatFact
        {
            ParticipantId = "42", RosterEpoch = "1:1:test", SourceGeneration = 1,
            Width = 1920, Height = 1080, Fps = 30, FrameId = 1, FrameAtMs = 100
        });
        Assert.Equal("1920×1080@30", row.FormatLabel);
        bridge.EmitRoster(new NativeMediaCoreStateSnapshot
        {
            MeetingState = "in_meeting", RosterEpoch = "1:1:test", RosterRevision = 2,
            Participants = [new RawParticipantEvent { UserId = "42", DisplayName = "Second", VideoOn = true, SourceGeneration = 2 }],
            ZoomSubscriptions = [new ZoomMediaSpineSubscription
            {
                ParticipantId = "42", SourceGeneration = 1, Kind = "participant-video",
                DeliveredWidth = 1920, DeliveredHeight = 1080, DeliveredFps = 30,
                LastFrameAtMs = 100, LastFrameAgeMs = 0
            }]
        });
        Assert.Equal("CONNECTING", row.StatusLabel);
        Assert.Equal("—", row.FormatLabel);
        Assert.Equal(2, row.LastAppliedSourceInstance?.Generation);
        bridge.EmitFormat(new ZoomSourceFormatFact
        {
            ParticipantId = "42", RosterEpoch = "1:1:test", SourceGeneration = 1,
            Width = 1920, Height = 1080, Fps = 30, FrameId = 2, FrameAtMs = 200
        });
        Assert.Equal("—", row.FormatLabel);
        bridge.EmitFormat(new ZoomSourceFormatFact
        {
            ParticipantId = "42", RosterEpoch = "1:1:test", SourceGeneration = 2,
            Width = 1280, Height = 720, Fps = 30, FrameId = 1, FrameAtMs = 201
        });
        Assert.Equal("1280×720@30", row.FormatLabel);
        Assert.Equal(0, bridge.SyncCalls);
    }

    [Fact]
    public void TileCropFillsTheWallPanelBeforeClippingOneTile()
    {
        var crop = SourceFramingLayoutService.ResolveTileCrop(
            78, 43, new Windows.Foundation.Rect(0.25, 0.5, 0.25, 0.5));
        var transform = SwapChainPanelTransformPolicy.Resolve(
            crop.Width, crop.Height, 1920, 1080, fillPanelForTileCrop: true);
        Assert.Equal(0, transform.OffsetX);
        Assert.Equal(0, transform.OffsetY);
        Assert.InRange(transform.ScaleX, 0.1624f, 0.1626f);
        Assert.InRange(transform.ScaleY, 0.0795f, 0.0797f);
        var ordinary = SwapChainPanelTransformPolicy.Resolve(
            crop.Width, crop.Height, 1920, 1080, fillPanelForTileCrop: false);
        Assert.Equal(ordinary.ScaleX, ordinary.ScaleY);
        Assert.NotEqual(ordinary.ScaleX, transform.ScaleX);
    }

    [Fact]
    public void VersionedBridgeVideoOffPatchesFixedRowWithoutSceneSyncOrTake()
    {
        var bridge = new FakeMediaCoreBridge();
        var host = new FakeShowInputsHost();
        var coordinator = new ShowInputsCoordinator(bridge, new InMemoryShowInputRosterStore(), host);
        using (ShowInputWriteScope.Enter("test"))
        {
            host.ShowInputs[1].Kind = ShowInputKind.ZoomParticipant;
            host.ShowInputs[1].ParticipantId = "guest-2";
            host.ShowInputs[1].InShow = true;
        }
        coordinator.InitializeShowInputEditors();
        var rows = coordinator.MultiviewInputRows.Rows;
        var row = rows[1];
        bridge.EmitRoster(new NativeMediaCoreStateSnapshot
        {
            MeetingState = "in_meeting", RosterEpoch = "1:1:test", RosterRevision = 7,
            Participants = [new RawParticipantEvent { UserId = "guest-2", DisplayName = "Guest", VideoOn = true }],
            ZoomSubscriptions = [new ZoomMediaSpineSubscription
            {
                ParticipantId = "guest-2", Kind = "participant-video", DeliveredWidth = 1920,
                DeliveredHeight = 1080, DeliveredFps = 30, LastFrameAtMs = 1000, LastFrameAgeMs = 0
            }]
        });
        Assert.Equal("LIVE", row.StatusLabel);
        Assert.Equal("1920×1080@30", row.FormatLabel);
        bridge.EmitRoster(new NativeMediaCoreStateSnapshot
        {
            MeetingState = "in_meeting", RosterEpoch = "1:1:test", RosterRevision = 8,
            Participants = [new RawParticipantEvent { UserId = "guest-2", DisplayName = "Guest", VideoOn = false }]
        });
        Assert.Same(rows, coordinator.MultiviewInputRows.Rows);
        Assert.Same(row, rows[1]);
        Assert.Equal(ShowInputRosterService.MaxMultiviewBoxes, rows.Count);
        Assert.Equal("VIDEO OFF", row.StatusLabel);
        Assert.Equal("—", row.FormatLabel);
        bridge.EmitMultiview(new MultiviewSharedTexture
        {
            Tiles = [new MultiviewTile { Role = "source", Slot = 1, SourceId = "zoom:guest-2",
                X = 0.2, Y = 0.2, W = 0.2, H = 0.25 }]
        });
        Assert.False(row.HasPreviewTile);
        Assert.Equal(8, row.HighestObservationRevision);
        bridge.EmitRoster(new NativeMediaCoreStateSnapshot
        {
            MeetingState = "in_meeting", RosterEpoch = "1:1:test", RosterRevision = 7,
            Participants = [new RawParticipantEvent { UserId = "guest-2", DisplayName = "Guest", VideoOn = true }],
            ZoomSubscriptions = [new ZoomMediaSpineSubscription
            {
                ParticipantId = "guest-2", Kind = "participant-video", DeliveredWidth = 1920,
                DeliveredHeight = 1080, DeliveredFps = 30, LastFrameAtMs = 1000, LastFrameAgeMs = 0
            }]
        });
        Assert.Equal("VIDEO OFF", row.StatusLabel);
        Assert.Equal("—", row.FormatLabel);
        Assert.Equal(0, bridge.SyncCalls);
    }

    [Fact]
    public void FormatFactPatchesSameRowWithoutSnapshotOrSceneSyncAndRejectsOldEpoch()
    {
        var bridge = new FakeMediaCoreBridge();
        var host = new FakeShowInputsHost();
        var coordinator = new ShowInputsCoordinator(bridge, new InMemoryShowInputRosterStore(), host);
        using (ShowInputWriteScope.Enter("test"))
        {
            host.ShowInputs[0].Kind = ShowInputKind.ZoomParticipant;
            host.ShowInputs[0].ParticipantId = "guest";
            host.ShowInputs[0].InShow = true;
        }
        bridge.EmitRoster(new NativeMediaCoreStateSnapshot
        {
            MeetingState = "in_meeting", RosterEpoch = "1:1:test", RosterRevision = 1,
            Participants = [new RawParticipantEvent { UserId = "guest", DisplayName = "Guest", VideoOn = true }]
        });
        var rows = coordinator.MultiviewInputRows.Rows;
        var row = rows[0];
        Assert.Equal("CONNECTING", row.StatusLabel);
        bridge.EmitFormat(new ZoomSourceFormatFact
        {
            ParticipantId = "guest", RosterEpoch = "1:1:test", Width = 1280,
            Height = 720, Fps = 24, FrameId = 2, FrameAtMs = 250
        });
        Assert.Same(rows, coordinator.MultiviewInputRows.Rows);
        Assert.Equal("1280×720@24", row.FormatLabel);
        Assert.Equal("LIVE", row.StatusLabel);
        Assert.Equal(0, bridge.SyncCalls);

        // The next snapshot cannot erase a newer direct fact or roll it back.
        bridge.EmitRoster(new NativeMediaCoreStateSnapshot
        {
            MeetingState = "in_meeting", RosterEpoch = "1:1:test", RosterRevision = 2,
            Participants = [new RawParticipantEvent { UserId = "guest", DisplayName = "Guest", VideoOn = true }],
            ZoomSubscriptions = [new ZoomMediaSpineSubscription
            {
                ParticipantId = "guest", Kind = "participant-video", DeliveredWidth = 640,
                DeliveredHeight = 360, DeliveredFps = 15, LastFrameAtMs = 100, LastFrameAgeMs = 50
            }]
        });
        Assert.Equal("1280×720@24", row.FormatLabel);
        bridge.EmitFormat(new ZoomSourceFormatFact
        {
            ParticipantId = "guest", RosterEpoch = "old", Width = 1920,
            Height = 1080, Fps = 60, FrameId = 3, FrameAtMs = 500
        });
        Assert.Equal("1280×720@24", row.FormatLabel);
        bridge.EmitHealth(new MediaCoreHealth { Stopped = true });
        Assert.Equal("—", row.FormatLabel);
    }

    [Fact]
    public void DeliveredFormatAndAgePatchWithoutRosterRevisionThenEngineOffWipesOldMeeting()
    {
        var bridge = new FakeMediaCoreBridge();
        var host = new FakeShowInputsHost();
        var coordinator = new ShowInputsCoordinator(bridge, new InMemoryShowInputRosterStore(), host);
        using (ShowInputWriteScope.Enter("test"))
        {
            host.ShowInputs[0].Kind = ShowInputKind.ZoomParticipant;
            host.ShowInputs[0].ParticipantId = "guest";
            host.ShowInputs[0].InShow = true;
        }
        var row = coordinator.MultiviewInputRows.Rows[0];
        void Emit(string epoch, long revision, int width, int height, int fps, int frameId, double atMs, double ageMs) =>
            bridge.EmitRoster(new NativeMediaCoreStateSnapshot
            {
                MeetingState = "in_meeting", RosterEpoch = epoch, RosterRevision = revision,
                Participants = [new RawParticipantEvent { UserId = "guest", DisplayName = "Guest", VideoOn = true }],
                ZoomSubscriptions = [new ZoomMediaSpineSubscription
                {
                    ParticipantId = "guest", Kind = "participant-video", DeliveredWidth = width,
                    DeliveredHeight = height, DeliveredFps = fps, LastFrameId = frameId,
                    LastFrameAtMs = atMs, LastFrameAgeMs = ageMs
                }]
            });
        Emit("1:1:test", 7, 1920, 1080, 30, 1, 1000, 100);
        Assert.Equal("1920×1080@30", row.FormatLabel);
        Assert.Equal("", row.ConfiguredCapLabel);
        coordinator.MultiviewInputRows.SetAppliedCameraFps(15);
        Assert.Equal("1920×1080@30", row.FormatLabel);
        Assert.Equal("local max 15 fps", row.ConfiguredCapLabel);
        coordinator.MultiviewInputRows.SetAppliedCameraFps(60);
        Assert.Equal("", row.ConfiguredCapLabel);
        Emit("1:1:test", 7, 1280, 720, 15, 2, 1500, 200);
        Assert.Equal("1280×720@15", row.FormatLabel);
        Assert.Equal("up to 1080p requested", row.ConfiguredCapLabel);
        coordinator.MultiviewInputRows.SetAppliedCameraCap("720p");
        Assert.Equal("1280×720@15", row.FormatLabel);
        Assert.Equal("", row.ConfiguredCapLabel);
        coordinator.MultiviewInputRows.SetAppliedCameraCap("1080p");
        Assert.Equal("up to 1080p requested", row.ConfiguredCapLabel);
        Assert.Equal("LIVE", row.StatusLabel);
        Emit("1:1:test", 7, 1280, 720, 15, 2, 1500, 1501);
        Assert.Equal("STALLED", row.StatusLabel);
        Assert.True(row.FormatStale);
        Emit("1:1:test", 7, 1280, 720, 15, 2, 1500, 200);
        Assert.Equal("STALLED", row.StatusLabel);

        bridge.EmitHealth(new MediaCoreHealth { Stopped = true });
        Assert.Equal("IDLE", row.StatusLabel);
        Assert.Equal("—", row.FormatLabel);
        Assert.Equal(-1, row.FrameAgeMs);
        using (ShowInputWriteScope.Enter("test"))
            host.ShowInputs[0].InShow = false;
        Assert.Equal("—", row.FormatLabel);
        using (ShowInputWriteScope.Enter("test"))
            host.ShowInputs[0].InShow = true;
        Assert.Equal("IDLE", row.StatusLabel);
        Emit("1:1:test", 8, 1280, 720, 15, 3, 2000, 10);
        Assert.Equal("IDLE", row.StatusLabel);
        Emit("1:2:test", 1, 640, 360, 30, 1, 100, 30);
        Assert.Equal("640×360@30", row.FormatLabel);
        Assert.Equal("1:2:test", row.RosterEpoch);
        Assert.Same(row, coordinator.MultiviewInputRows.Rows[0]);
    }

    [Fact]
    public void IsoLifecycleFactsPatchRecWithoutSelectingPreviewOrTaking()
    {
        var bridge = new FakeMediaCoreBridge();
        var host = new FakeShowInputsHost();
        var coordinator = new ShowInputsCoordinator(bridge, new InMemoryShowInputRosterStore(), host);
        using (ShowInputWriteScope.Enter("test"))
        {
            host.ShowInputs[0].Kind = ShowInputKind.ZoomParticipant;
            host.ShowInputs[0].ParticipantId = "guest";
            host.ShowInputs[0].InShow = true;
        }
        var row = coordinator.MultiviewInputRows.Rows[0];
        Assert.Equal("OFF", row.RecLabel);
        bridge.EmitIso(new IsoOutputLifecycleFact("zoom:guest", "session-1", "armed", 1));
        Assert.Equal("ARMED", row.RecLabel);
        bridge.EmitIso(new IsoOutputLifecycleFact("zoom:guest", "session-1", "recording", 2));
        Assert.Equal("RECORDING", row.RecLabel);
        Assert.Equal("REC", row.RecChipLabel);
        bridge.EmitIso(new IsoOutputLifecycleFact("zoom:guest", "session-1", "armed", 1));
        Assert.Equal("RECORDING", row.RecLabel);
        bridge.EmitIso(new IsoOutputLifecycleFact("zoom:guest", "session-1", "error", 3));
        Assert.Equal("ERROR", row.RecLabel);
        bridge.EmitIso(new IsoOutputLifecycleFact("zoom:guest", "session-1", "off", 4));
        Assert.Equal("OFF", row.RecLabel);
        Assert.Equal(0, bridge.SyncCalls);
    }

    [Theory]
    [InlineData("preparing", "healthy", "writing", "armed")]
    [InlineData("producing", "healthy", "writing", "recording")]
    [InlineData("producing", "healthy", "warning", "error")]
    [InlineData("interrupted", "failed", "writing", "error")]
    [InlineData("completed", "healthy", "writing", "off")]
    public void IsoChipUsesObservedWriterLifecycle(string state, string health, string streamStatus, string expected)
    {
        var recording = new NativeMediaCoreRecordingSession
        {
            SessionId = "session", Status = "recording", WriterStatus = "writing",
            TargetFolder = "temp", FilenamePrefix = "test", Format = "mp4", Quality = "high", ProgramPath = "program.mp4",
            Lifecycle = new CoreVideoPro.MediaCore.Contracts.OutputLifecycle
            {
                SessionId = "session", State = state, Health = health,
                DesiredActive = true, Finalized = state == "completed"
            },
            Streams = [new NativeMediaCoreRecordingStream
            {
                Kind = "iso", SourceId = "zoom:guest", Path = "iso.mp4", Status = streamStatus
            }]
        };
        var observed = IsoOutputLifecyclePolicy.Observe(recording);
        Assert.Equal(expected == "off" ? null : expected,
            observed.GetValueOrDefault("zoom:guest").State);
    }

    [Fact]
    public void CompositeLayoutCannotSupplyOrMoveAnIdentityBoundThumbnail()
    {
        var bridge = new FakeMediaCoreBridge();
        var host = new FakeShowInputsHost();
        var coordinator = new ShowInputsCoordinator(bridge, new InMemoryShowInputRosterStore(), host);
        using var previewInterest = new PreviewInterestScope(coordinator);
        using (ShowInputWriteScope.Enter("test"))
        {
            host.ShowInputs[0].Kind = ShowInputKind.ZoomParticipant;
            host.ShowInputs[0].ParticipantId = "guest";
            host.ShowInputs[0].InShow = true;
        }
        bridge.EmitRoster(new NativeMediaCoreStateSnapshot
        {
            MeetingState = "in_meeting", RosterEpoch = "run:1", RosterRevision = 1,
            Participants = [new RawParticipantEvent { UserId = "guest", DisplayName = "Guest", VideoOn = true }]
        });
        var row = coordinator.MultiviewInputRows.Rows[0];
        bridge.EmitMultiview(new MultiviewSharedTexture
        {
            Tiles = [new MultiviewTile { Role = "source", SourceId = "zoom:guest", Slot = 0,
                X = 0.2, Y = 0.5, W = 0.2, H = 0.25, Tally = "pvw" }]
        });
        Assert.False(row.HasPreviewTile); // Metadata alone cannot expose composite pixels.
        bridge.EmitTexture(Texture("guest", "0x123400", 1));
        Assert.True(row.HasPreviewTile);
        var surface = row.PreviewSurface;
        Assert.Equal("source-thumbnail:zoom:guest", surface!.SurfaceKey);
        Assert.Equal(1920, surface.FramingSourceWidth);
        Assert.Equal(1080, surface.FramingSourceHeight);
        Assert.Equal("pvw", row.PreviewTally);
        bridge.EmitMultiview(new MultiviewSharedTexture { Tiles = [] });
        Assert.Same(surface, row.PreviewSurface); // Wall reflow cannot change the source texture.
        Assert.Equal("none", row.PreviewTally);
        using (ShowInputWriteScope.Enter("test")) host.ShowInputs[0].ParticipantId = "other";
        Assert.Null(row.PreviewSurface);
        Assert.False(row.HasPreviewTile);
        Assert.Equal(0, bridge.SyncCalls);
    }

    private sealed class PreviewInterestScope(ShowInputsCoordinator coordinator) : IDisposable
    {
        private readonly ShowInputsCoordinator _coordinator = Start(coordinator);
        private static ShowInputsCoordinator Start(ShowInputsCoordinator owner) { owner.SetPreviewVisible(true); return owner; }
        public void Dispose() => _coordinator.SetPreviewVisible(false);
    }

    private static ParticipantSharedTexture Texture(string id, string handle, ulong epoch = 0) => new()
    {
        ParticipantId = id, SharedHandleHex = handle, SourceEpoch = epoch,
        Width = 1920, Height = 1080, FrameNumber = 12
    };

    [Fact]
    public void RemovalAndSlotReassignmentKeepSurvivingSourceIdentityAndRetireOldHandle()
    {
        var bridge = new FakeMediaCoreBridge();
        var host = new FakeShowInputsHost();
        var coordinator = new ShowInputsCoordinator(bridge, new InMemoryShowInputRosterStore(), host);
        using var previewInterest = new PreviewInterestScope(coordinator);
        using (ShowInputWriteScope.Enter("test"))
            for (var i = 0; i < 3; i++)
            {
                host.ShowInputs[i].Kind = ShowInputKind.ZoomParticipant;
                host.ShowInputs[i].ParticipantId = $"guest-{i}";
                host.ShowInputs[i].InShow = true;
            }
        bridge.EmitRoster(new NativeMediaCoreStateSnapshot
        {
            MeetingState = "in_meeting", RosterEpoch = "run:1", RosterRevision = 1,
            Participants = Enumerable.Range(0, 3).Select(i => new RawParticipantEvent { UserId = $"guest-{i}", DisplayName = $"Guest {i}", VideoOn = true }).ToArray()
        });
        for (var i = 0; i < 3; i++) bridge.EmitTexture(Texture($"guest-{i}", $"0x{i + 1}23400", 1));
        var survivor = coordinator.MultiviewInputRows.Rows[2];
        var surface = survivor.PreviewSurface;
        Assert.NotNull(surface);
        using (ShowInputWriteScope.Enter("test")) host.ShowInputs[0].ParticipantId = null;
        Assert.Null(coordinator.MultiviewInputRows.Rows[0].PreviewSurface);
        Assert.Same(surface, survivor.PreviewSurface);
        Assert.False(coordinator.MultiviewInputRows.TryAcceptSourcePreview(Texture("guest-0", "0x123400", 1)));
        using (ShowInputWriteScope.Enter("test")) host.ShowInputs[1].ParticipantId = "guest-2";
        Assert.Same(surface, coordinator.MultiviewInputRows.Rows[1].PreviewSurface);
        Assert.Same(surface, survivor.PreviewSurface);
        Assert.False(coordinator.MultiviewInputRows.TryAcceptSourcePreview(Texture("guest-2", "0x323400", 1)));
        coordinator.SetPreviewVisible(false);
        Assert.Null(survivor.PreviewSurface);
        Assert.False(coordinator.MultiviewInputRows.TryAcceptSourcePreview(Texture("guest-2", "0x323400", 1)));
        coordinator.SetPreviewVisible(true);
        Assert.Null(survivor.PreviewSurface); // Cached pre-unload pixels are never called live.
        bridge.EmitTexture(Texture("guest-2", "0x423400", 1));
        Assert.Equal(0x423400UL, survivor.PreviewSurface!.PendingSharedHandle!.NtHandle);
    }

    [Fact]
    public void NewTextureBeforeRosterDoesNotWaitForAnotherSourceEpoch()
    {
        var bridge = new FakeMediaCoreBridge(); var host = new FakeShowInputsHost();
        var coordinator = new ShowInputsCoordinator(bridge, new InMemoryShowInputRosterStore(), host);
        using var interest = new PreviewInterestScope(coordinator);
        using (ShowInputWriteScope.Enter("test"))
        { host.ShowInputs[0].Kind = ShowInputKind.ZoomParticipant; host.ShowInputs[0].ParticipantId = "guest"; host.ShowInputs[0].InShow = true; }
        void Roster(long revision, long generation) => bridge.EmitRoster(new NativeMediaCoreStateSnapshot
        { MeetingState = "in_meeting", RosterEpoch = "run:1", RosterRevision = revision,
          Participants = [new RawParticipantEvent { UserId = "guest", DisplayName = "Guest", VideoOn = true, SourceGeneration = generation }] });
        ParticipantSharedTexture Frame(string handle, ulong epoch, long generation) => new()
        { ParticipantId = "guest", SharedHandleHex = handle, Width = 1920, Height = 1080, SourceEpoch = epoch, SourceGeneration = generation };
        Roster(1, 1); bridge.EmitTexture(Frame("0x123400", 10, 1));
        Assert.NotNull(coordinator.MultiviewInputRows.Rows[0].PreviewSurface);
        bridge.EmitTexture(Frame("0x223400", 11, 2)); // Real pixel event outruns metadata delivery.
        Assert.Null(coordinator.MultiviewInputRows.Rows[0].PreviewSurface); // Future pixels stay quarantined.
        Roster(2, 2);
        for (var i = 0; i < 100; i++) bridge.EmitTexture(Frame("0x223400", 11, 2));
        Assert.Equal(0x223400UL, coordinator.MultiviewInputRows.Rows[0].PreviewSurface?.PendingSharedHandle?.NtHandle);
        bridge.EmitTexture(Frame("0x323400", 12, 1)); // A higher native epoch cannot qualify old roster pixels.
        Assert.Equal(0x223400UL, coordinator.MultiviewInputRows.Rows[0].PreviewSurface?.PendingSharedHandle?.NtHandle);
        Roster(3, 3); // Roster first must also recover on the first matching descriptor.
        Assert.Null(coordinator.MultiviewInputRows.Rows[0].PreviewSurface);
        bridge.EmitTexture(Frame("0x423400", 13, 3));
        Assert.Equal(0x423400UL, coordinator.MultiviewInputRows.Rows[0].PreviewSurface?.PendingSharedHandle?.NtHandle);
        Assert.Equal(0, bridge.SyncCalls);
    }

    [Fact]
    public void SourceEpochFenceRejectsOldDescriptorsButResetsWithCoreLifetimeAndSupportsLegacy()
    {
        var bridge = new FakeMediaCoreBridge();
        var host = new FakeShowInputsHost();
        var coordinator = new ShowInputsCoordinator(bridge, new InMemoryShowInputRosterStore(), host);
        using var previewInterest = new PreviewInterestScope(coordinator);
        using (ShowInputWriteScope.Enter("test"))
        {
            host.ShowInputs[0].Kind = ShowInputKind.ZoomParticipant;
            host.ShowInputs[0].ParticipantId = "guest";
            host.ShowInputs[0].InShow = true;
        }
        void Roster(string epoch, long revision, long generation) => bridge.EmitRoster(new NativeMediaCoreStateSnapshot
        {
            MeetingState = "in_meeting", RosterEpoch = epoch, RosterRevision = revision,
            Participants = [new RawParticipantEvent { UserId = "guest", DisplayName = "Guest", VideoOn = true, SourceGeneration = generation }]
        });
        Roster("run:1", 1, 1);
        bridge.EmitTexture(Texture("guest", "0x123400", 10));
        var row = coordinator.MultiviewInputRows.Rows[0];
        Assert.NotNull(row.PreviewSurface);
        Roster("run:1", 2, 2);
        Assert.Null(row.PreviewSurface);
        bridge.EmitTexture(Texture("guest", "0x123400", 10));
        Assert.Null(row.PreviewSurface);
        bridge.EmitTexture(Texture("guest", "0x223400", 11));
        Assert.Equal(0x223400UL, row.PreviewSurface!.PendingSharedHandle!.NtHandle);
        bridge.EmitTexture(Texture("guest", "0x123400", 10));
        Assert.Equal(0x223400UL, row.PreviewSurface.PendingSharedHandle!.NtHandle);
        bridge.EmitHealth(new MediaCoreHealth { Recovering = true });
        Assert.Null(row.PreviewSurface);
        Assert.False(coordinator.MultiviewInputRows.TryAcceptSourcePreview(Texture("guest", "0x223400", 11)));
        bridge.EmitHealth(new MediaCoreHealth());
        Roster("run:2", 1, 1);
        bridge.EmitTexture(Texture("guest", "0x323400", 0));
        Assert.Equal(0x323400UL, row.PreviewSurface!.PendingSharedHandle!.NtHandle);
    }

    [Fact]
    public void CapturePreviewUsesItsOwnFullSizeExportAndClearsOnDisconnectAndStop()
    {
        var bridge = new FakeMediaCoreBridge();
        var host = new FakeShowInputsHost();
        var camera = new CaptureDevice { Id = "cam", NativeDeviceId = "cam", Vendor = "test", Name = "Camera", Inputs = [], SelectedInputId = "cam" };
        host.CaptureDevices.Add(camera);
        var coordinator = new ShowInputsCoordinator(bridge, new InMemoryShowInputRosterStore(), host);
        using var previewInterest = new PreviewInterestScope(coordinator);
        using (ShowInputWriteScope.Enter("test"))
        {
            host.ShowInputs[5].Kind = ShowInputKind.UvcWebcam;
            host.ShowInputs[5].CaptureDeviceId = "cam";
            host.ShowInputs[5].InShow = true;
        }
        camera.ConnectionState = CaptureConnectionState.Connected;
        camera.SignalPresent = true;
        bridge.EmitTexture(Texture("capture:cam", "0x223400", 3));
        var row = coordinator.MultiviewInputRows.Rows[5];
        Assert.Equal("source-thumbnail:capture:cam", row.PreviewSurface!.SurfaceKey);
        camera.SignalPresent = false;
        Assert.Null(row.PreviewSurface);
        camera.SignalPresent = true;
        Assert.Null(row.PreviewSurface); // A fresh descriptor must qualify the reconnect.
        bridge.EmitTexture(Texture("capture:cam", "0x423400", 4));
        Assert.Equal(0x423400UL, row.PreviewSurface!.PendingSharedHandle!.NtHandle);
        bridge.EmitHealth(new MediaCoreHealth { Stopped = true });
        Assert.Null(row.PreviewSurface);
        bridge.EmitHealth(new MediaCoreHealth());
        bridge.EmitTexture(Texture("capture:cam", "0x323400", 1));
        Assert.Equal(0x323400UL, row.PreviewSurface!.PendingSharedHandle!.NtHandle);
    }

    [Fact]
    public void SpeakerOnlyTileFactMovesTheInspectorBorderWithoutSceneSync()
    {
        var bridge = new FakeMediaCoreBridge();
        var host = new FakeShowInputsHost();
        var coordinator = new ShowInputsCoordinator(bridge, new InMemoryShowInputRosterStore(), host);
        using (ShowInputWriteScope.Enter("test"))
        {
            host.ShowInputs[0].Kind = ShowInputKind.ZoomParticipant;
            host.ShowInputs[0].ParticipantId = "guest";
            host.ShowInputs[0].InShow = true;
        }
        void Emit(bool talking) => bridge.EmitMultiview(new MultiviewSharedTexture
        {
            Tiles = [new MultiviewTile
            {
                Role = "source", SourceId = "zoom:guest", Slot = 0,
                X = 0.2, Y = 0.5, W = 0.2, H = 0.25, ActiveSpeaker = talking
            }]
        });
        Emit(false);
        var row = coordinator.MultiviewInputRows.Rows[0];
        Assert.Equal("none", row.PreviewTally);
        Emit(true);
        Assert.Equal("talking", row.PreviewTally);
        Emit(false);
        Assert.Equal("none", row.PreviewTally);
        Assert.Equal(0, bridge.SyncCalls);
    }

    [Theory]
    [InlineData("pgm", false, false, "pgm")]
    [InlineData("pvw", false, false, "pvw")]
    [InlineData("none", true, false, "talking")]
    [InlineData("pgm", true, true, "hold")]
    public void PreviewTallyHonorsProgramPreviewTalkingAndStall(
        string tally, bool talking, bool stalled, string expected)
    {
        Assert.Equal(expected, MultiviewTileCropPolicy.Tally(
            new MultiviewTile { Tally = tally, ActiveSpeaker = talking }, stalled));
    }

    [Fact]
    public void InspectorTilePatchSkipsIdenticalFrameRectsButAdmitsTallyChange()
    {
        var old = new[] { new MultiviewTile
        {
            Role = "source", Slot = 0, SourceId = "zoom:guest", X = 0.2, Y = 0.5,
            W = 0.2, H = 0.25, Tally = "none"
        } };
        var same = new[] { new MultiviewTile
        {
            Role = "source", Slot = 0, SourceId = "zoom:guest", X = 0.2, Y = 0.5,
            W = 0.2, H = 0.25, Tally = "none"
        } };
        var changed = new[] { new MultiviewTile
        {
            Role = "source", Slot = 0, SourceId = "zoom:guest", X = 0.2, Y = 0.5,
            W = 0.2, H = 0.25, Tally = "pvw"
        } };
        Assert.True(MultiviewTileCropPolicy.SameTiles(old, same));
        Assert.False(MultiviewTileCropPolicy.SameTiles(old, changed));
    }

    [Fact]
    public void ProgramTallyChangesStatusChipWithoutReplacingSourceHealth()
    {
        var row = new MultiviewInputRow(6) { StatusLabel = "LIVE", PreviewTally = "pgm" };
        Assert.Equal("PGM", row.StatusChipLabel);
        Assert.Equal("LIVE", row.StatusLabel);
        row.PreviewTally = "none";
        Assert.Equal("LIVE", row.StatusChipLabel);
    }

    [Fact]
    public void CaptureSignalFactPatchesHostUvcFormatWithoutRowClick()
    {
        var bridge = new FakeMediaCoreBridge();
        var host = new FakeShowInputsHost();
        var coordinator = new ShowInputsCoordinator(bridge, new InMemoryShowInputRosterStore(), host);
        using (ShowInputWriteScope.Enter("test"))
        {
            host.ShowInputs[5].Kind = ShowInputKind.UvcWebcam;
            host.ShowInputs[5].CaptureDeviceId = "cam";
            host.ShowInputs[5].InShow = true;
        }
        var row = coordinator.MultiviewInputRows.Rows[5];
        var camera = new CaptureDevice
        {
            Id = "cam", NativeDeviceId = "cam", Vendor = "test", Name = "Host cam",
            Inputs = [], SelectedInputId = "cam"
        };
        host.CaptureDevices.Add(camera);
        camera.ObservedFrameWidth = 1920;
        camera.ObservedFrameHeight = 1080;
        camera.ObservedFrameRate = 60;
        camera.ConnectionState = CaptureConnectionState.Connected;
        camera.SignalPresent = true;
        Assert.Equal("capture:cam", row.SourceId);
        Assert.Equal("1920×1080@60", row.FormatLabel);
        Assert.Equal("LIVE", row.StatusLabel);
        bridge.EmitMultiview(new MultiviewSharedTexture
        {
            Tiles = [new MultiviewTile { Role = "source", Slot = 5, SourceId = "capture:cam",
                X = 0.5, Y = 0.5, W = 0.2, H = 0.25, Tally = "pgm" }]
        });
        Assert.Equal("PGM", row.StatusChipLabel);
        Assert.Equal("pgm", row.PreviewTally);
        bridge.EmitHealth(new MediaCoreHealth { Stopped = true });
        Assert.Equal("—", row.FormatLabel);
        Assert.Equal("IDLE", row.StatusLabel);
        Assert.Equal(0, bridge.SyncCalls);
    }

    private static (ShowInputsCoordinator Coordinator, FakeShowInputsHost Host) Build()
    {
        var host = new FakeShowInputsHost();
        var coordinator = new ShowInputsCoordinator(new FakeMediaCoreBridge(), new InMemoryShowInputRosterStore(), host);
        coordinator.InitializeShowInputEditors();
        return (coordinator, host);
    }

    // ---------------------------------------------------------------- signature gating

    [Fact]
    public void RefreshEditors_SameIdSet_SkipsRebuild_ChangedIdSet_DiffUpdatesInPlace()
    {
        var (coordinator, host) = Build();
        var editorsInstance = coordinator.ShowInputEditors;
        var slotCount = editorsInstance.Count;
        Assert.Equal(host.ShowInputs.Count, slotCount);

        // Initialize already forced one projection. A no-op refresh with the SAME id-set must skip
        // past the signature gate (no readout/readiness pokes) — the 0xc000027b "never rebuild a
        // bound collection at snapshot rate" rule.
        var readinessBefore = host.NotifyShowReadinessCount;
        coordinator.RefreshShowInputEditors();
        Assert.Equal(readinessBefore, host.NotifyShowReadinessCount);

        // Change the id-set the picker depends on → the signature changes → the projection runs
        // (readiness poke fires), diff-updating the SAME collection instance IN PLACE (never
        // replaced; count stable).
        host.RoomParticipantsForInputs = [new Participant { Id = "p1", Name = "Guest 1" }];
        coordinator.RefreshShowInputEditors();
        Assert.Equal(readinessBefore + 1, host.NotifyShowReadinessCount);
        Assert.Same(editorsInstance, coordinator.ShowInputEditors);
        Assert.Equal(slotCount, coordinator.ShowInputEditors.Count);

        // A second refresh with that same (now-current) id-set skips again.
        coordinator.RefreshShowInputEditors();
        Assert.Equal(readinessBefore + 1, host.NotifyShowReadinessCount);
    }

    // ---------------------------------------------------------------- auto-assign

    [Fact]
    public void ReapplyAutoAssign_FillsAFreeSlot_WithARoomParticipant_WhenEnabled()
    {
        var (coordinator, host) = Build();
        host.AutomationAutoAssignInputsEnabled = true;
        host.RoomParticipantsForInputs = [new Participant { Id = "p1", Name = "Guest 1" }];

        coordinator.ReapplyShowInputAutoAssign();

        var assigned = host.ShowInputs.FirstOrDefault(slot => slot.Kind == ShowInputKind.ZoomParticipant);
        Assert.NotNull(assigned);
        Assert.Equal("p1", assigned!.ParticipantId);
        Assert.True(assigned.InShow);
    }

    [Fact]
    public void OnlyConfirmedCamerasTakeFreeInputsOnJoinOrReapply()
    {
        var (coordinator, host) = Build();
        host.AutomationAutoAssignInputsEnabled = true;
        var roster = Enumerable.Range(0, ShowInputRosterService.MaxAutoAssignedZoomSlots)
            .Select(i => new RawParticipantEvent { UserId = $"off{i}", DisplayName = "Listener", VideoOn = false })
            .Append(new RawParticipantEvent { UserId = "share", DisplayName = "Slides", SharingScreen = true })
            .Append(new RawParticipantEvent { UserId = "cam", DisplayName = "Guest", VideoOn = true, NetworkQuality = "low" })
            .ToList();

        void Apply()
        {
            var participants = LiveProductionSync.MapRawParticipants(roster);
            host.RoomParticipantsForInputs = ParticipantMapper.ToParticipants(participants);
            coordinator.SyncShowInputsFromMeeting(participants);
        }
        string?[] Assigned() => host.ShowInputs.Where(s => s.Kind == ShowInputKind.ZoomParticipant)
            .Select(s => s.ParticipantId).ToArray();

        Apply();
        Assert.Equal(new[] { "cam" }, Assigned());
        Assert.Contains(host.RoomParticipantsForInputs, p => p.Id == "share" && p.IsScreenSharing);
        coordinator.ReapplyShowInputAutoAssign();
        Assert.Equal(new[] { "cam" }, Assigned());

        roster[0] = new RawParticipantEvent { UserId = "off0", DisplayName = "Listener", VideoOn = true };
        Apply();
        Assert.Equal(new[] { "cam", "off0" }, Assigned());
        roster[0] = new RawParticipantEvent { UserId = "off0", DisplayName = "Listener", VideoOn = false };
        Apply();
        Assert.Equal(new[] { "cam", "off0" }, Assigned());
        coordinator.UnassignShowInput(coordinator.ShowInputEditors.Single(e => e.ParticipantId == "off0"));
        roster[0] = new RawParticipantEvent { UserId = "off0", DisplayName = "Listener", VideoOn = true };
        Apply();
        Assert.Equal(new[] { "cam" }, Assigned());
    }

    [Fact]
    public void ReplacedManualCameraOffGuestStaysUnassignedWhenCameraComesOn()
    {
        var (coordinator, host) = Build();
        host.AutomationAutoAssignInputsEnabled = true;
        var off = Context("p1") with { HealthLabel = "video-off" };
        host.RoomParticipantsForInputs = [ParticipantMapper.ToParticipant(off)];
        coordinator.SyncShowInputsFromMeeting([off]);
        Assert.All(host.ShowInputs, slot => Assert.Equal(ShowInputKind.Unassigned, slot.Kind));

        coordinator.ShowInputEditors[0].SelectedUnifiedSourceId = "zoom:p1";
        Assert.Equal("p1", host.ShowInputs[0].ParticipantId);
        coordinator.UnassignShowInput(coordinator.ShowInputEditors[0]);
        coordinator.SyncShowInputsFromMeeting([Context("p1")]);
        Assert.All(host.ShowInputs, slot => Assert.Equal(ShowInputKind.Unassigned, slot.Kind));
    }

    [Fact]
    public void ReapplyAutoAssign_Disabled_DoesNotAssignFreeSlots()
    {
        var (coordinator, host) = Build();
        host.AutomationAutoAssignInputsEnabled = false;
        host.RoomParticipantsForInputs = [new Participant { Id = "p1", Name = "Guest 1" }];

        coordinator.ReapplyShowInputAutoAssign();

        Assert.DoesNotContain(host.ShowInputs, slot => slot.Kind == ShowInputKind.ZoomParticipant);
    }

    // ---------------------------------------------------------------- unassign

    [Fact]
    public void UnassignShowInput_ClearsTheSlot()
    {
        var (coordinator, host) = Build();
        host.AutomationAutoAssignInputsEnabled = true;
        host.RoomParticipantsForInputs = [new Participant { Id = "p1", Name = "Guest 1" }];
        coordinator.ReapplyShowInputAutoAssign();

        var editor = coordinator.ShowInputEditors.First(e => e.Kind == ShowInputKind.ZoomParticipant);
        Assert.True(editor.IsAssigned);

        coordinator.UnassignShowInput(editor);

        Assert.False(editor.IsAssigned);
        Assert.Equal(ShowInputKind.Unassigned, editor.Kind);
        Assert.DoesNotContain(host.ShowInputs, slot => slot.Kind == ShowInputKind.ZoomParticipant);
    }

    // The owner's live sequence, 2026-09-12, end to end through the COORDINATOR -
    // not the roster-service leaf. A leaf test cannot catch the regression that
    // actually matters here (dropping the reserved-slots argument at the call
    // site), which is the #481 lesson: test the whole decision.
    //
    //   13:52  operator unassigns slot 4 (mimoLive)
    //   14:00  "LIVE | Admin" joins  ->  roster-sync puts them straight into slot 4
    [Fact]
    public void ARosterSyncNeverRefillsASlotTheOperatorUnassigned()
    {
        var (coordinator, host) = Build();
        host.AutomationAutoAssignInputsEnabled = true;

        // Fill the Zoom budget. Slot 4 will be reserved and the next slot past the budget will be free.
        host.RoomParticipantsForInputs = Enumerable
            .Range(0, ShowInputRosterService.MaxAutoAssignedZoomSlots)
            .Select(index => new Participant { Id = $"p{index}", Name = $"Guest {index}" })
            .ToList();
        coordinator.ReapplyShowInputAutoAssign();

        var cleared = coordinator.ShowInputEditors.First(e => e.SlotNumber == 4);
        var evictedId = cleared.ParticipantId;
        Assert.NotNull(evictedId);
        coordinator.UnassignShowInput(cleared);
        Assert.Equal(ShowInputKind.Unassigned, host.ShowInputs.First(s => s.SlotNumber == 4).Kind);

        // A newcomer joins while everyone else stays.
        var roster = host.RoomParticipantsForInputs
            .Select(participant => Context(participant.Id))
            .Append(Context("p-newcomer"))
            .ToList();

        coordinator.SyncShowInputsFromMeeting(roster);

        var slot4 = host.ShowInputs.First(s => s.SlotNumber == 4);
        Assert.Equal(ShowInputKind.Unassigned, slot4.Kind);
        Assert.Null(slot4.ParticipantId);
        Assert.DoesNotContain(host.ShowInputs, slot => slot.ParticipantId == evictedId);
        Assert.Equal("p-newcomer", host.ShowInputs
            .Single(s => s.SlotNumber == ShowInputRosterService.MaxAutoAssignedZoomSlots + 1).ParticipantId);
    }

    // Owner ruling: sticky until the MEETING ROSTER EMPTIES - not for the app session.
    [Fact]
    public void AnEmptyRosterReleasesTheOperatorsClearedSlots()
    {
        var (coordinator, host) = Build();
        host.AutomationAutoAssignInputsEnabled = true;
        host.RoomParticipantsForInputs = Enumerable
            .Range(0, host.ShowInputs.Count)
            .Select(index => new Participant { Id = $"p{index}", Name = $"Guest {index}" })
            .ToList();
        coordinator.ReapplyShowInputAutoAssign();
        coordinator.UnassignShowInput(coordinator.ShowInputEditors.First(e => e.SlotNumber == 4));

        // The meeting ends - every slot frees, and the reservation is released.
        coordinator.SyncShowInputsFromMeeting([]);

        // A new meeting fills every slot. Slot 4 is an ordinary slot again, so it
        // takes a guest like any other; while reserved it would have stayed empty
        // and one guest would have had nowhere to go.
        coordinator.SyncShowInputsFromMeeting(
            Enumerable.Range(0, host.ShowInputs.Count).Select(index => Context($"q{index}")).ToList());

        var slot4 = host.ShowInputs.First(s => s.SlotNumber == 4);
        Assert.Equal(ShowInputKind.ZoomParticipant, slot4.Kind);
        Assert.False(string.IsNullOrEmpty(slot4.ParticipantId));
    }

    private static CoreVideoPro.MediaCore.Services.LiveProductionSync.LiveProductionParticipantContext Context(string id) =>
        new() { Id = id, Name = id, RoleLabel = "guest" };

    // ---------------------------------------------------------------- ISO × ShowInputs integration

    [Theory]
    [InlineData("capture:cam")]
    [InlineData("zoom:p1")]
    public void ExplicitIsoRearmAfterUnassignDeliversTargetWithoutAnotherUiAction(string sourceId)
    {
        var (coordinator, host) = Build();
        host.IsoRecordingEnabled = true;
        host.RoomParticipantsForInputs = [new Participant { Id = "p1", Name = "Guest", Health = FeedHealth.Live }];
        host.CaptureDevices.Add(new CaptureDevice
        {
            Id = "cam", NativeDeviceId = "cam", Name = "Camera", Vendor = "test",
            Inputs = [], SelectedInputId = "cam"
        });
        coordinator.RefreshShowInputEditors(force: true);
        IReadOnlyList<string> deliveredTargets = [];
        host.SyncRequested = () => deliveredTargets = coordinator.BuildIsoSourceTargets().SourceIds.ToArray();
        var editor = coordinator.ShowInputEditors[0];
        editor.SelectedUnifiedSourceId = sourceId;
        editor.IsoEnabled = true;
        Assert.Contains(sourceId, deliveredTargets);

        for (var cycle = 0; cycle < 3; cycle++)
        {
            coordinator.UnassignShowInput(editor);
            Assert.DoesNotContain(sourceId, deliveredTargets);
            Assert.Contains(sourceId, coordinator.IsoSelectedSourceIds); // Retained preference is not applied state.
            editor.SelectedUnifiedSourceId = sourceId;
            Assert.False(editor.IsoEnabled);
            var readoutsBeforeRearm = host.IsoReadoutRefreshes;
            editor.IsoEnabled = true;
            Assert.Contains(sourceId, deliveredTargets); // No Preview cue or unrelated sync to repair it.
            Assert.True(host.IsoReadoutRefreshes > readoutsBeforeRearm);
        }
    }

    [Fact]
    public void PassiveIsoProjectionDoesNotRequestEngineSync()
    {
        var (coordinator, host) = Build();
        host.RoomParticipantsForInputs = [new Participant { Id = "p1", Name = "Guest" }];
        coordinator.RefreshShowInputEditors(force: true);
        var editor = coordinator.ShowInputEditors[0];
        editor.SelectedUnifiedSourceId = "zoom:p1";
        coordinator.IsoSelectedSourceIds.Add("zoom:p1");
        host.SyncRequested = () => Assert.Fail("Passive projection must not create a sync feedback loop.");
        coordinator.ApplyIsoSelectionToEditors();
        Assert.True(editor.IsoEnabled);
    }

    [Fact]
    public void IsoSelection_SurvivesARosterRefresh_ViaInPlaceReProjection()
    {
        var (coordinator, host) = Build();
        host.AutomationAutoAssignInputsEnabled = true;
        host.RoomParticipantsForInputs = [new Participant { Id = "p1", Name = "Guest 1" }];
        coordinator.ReapplyShowInputAutoAssign();

        var editor = coordinator.ShowInputEditors.First(e => e.Kind == ShowInputKind.ZoomParticipant);
        Assert.True(editor.ShowIsoToggle);
        var sourceId = editor.SourceId;
        Assert.False(string.IsNullOrEmpty(sourceId));

        // Operator toggles ISO on for this source (the TwoWay-bound checkbox → the editor's
        // IsoEnabled setter fires the coordinator's OnShowInputIsoToggled callback, which records
        // the persisted selection).
        editor.IsoEnabled = true;
        Assert.Contains(sourceId!, coordinator.IsoSelectedSourceIds);
        Assert.True(editor.IsoEnabled);

        // Simulate a row losing its ISO flag (as a wholesale rebuild would). The signature-gated
        // roster refresh re-projects the PERSISTED selection back onto the row IN PLACE
        // (ApplyIsoSelectionToEditors) — the ISO × ShowInputs integration must survive roster
        // churn so the isoSourceIds recording selection is never silently dropped.
        editor.SetIsoSelected(false);
        Assert.False(editor.IsoEnabled);

        // A second guest joins → the participant id-set signature changes → the projection runs.
        // p1 is still present, so its row keeps its source (not source-missing).
        host.RoomParticipantsForInputs =
        [
            new Participant { Id = "p1", Name = "Guest 1" },
            new Participant { Id = "p2", Name = "Guest 2" }
        ];
        coordinator.RefreshShowInputEditors();

        Assert.True(editor.IsoEnabled); // re-projected from the persisted selection
        Assert.Contains(sourceId!, coordinator.IsoSelectedSourceIds);

        // And the eligible-present projection that feeds recording still resolves it.
        Assert.Contains(sourceId!, coordinator.ComputeEligiblePresentIsoSourceIds());
    }

    // ---------------------------------------------------------------- persistence: immediate save + load-once
    // Regression cover for the 2026-08-09 live-meeting roster-revert defect. Two of the
    // mechanisms that let a webcam stomp survive: (a) the roster save rode ONLY the
    // coalesced Low-priority ApplyShowInputRefresh, so a crash (four that day) lost the
    // operator's pending change and the relaunch restored the pre-change roster; (b) any
    // future second LoadShowInputRoster would overwrite live operator changes with disk
    // state. The coordinator now saves synchronously on every editor-observed slot change
    // and refuses a second load.

    private static (ShowInputsCoordinator Coordinator, FakeShowInputsHost Host, InMemoryShowInputRosterStore Store) BuildWithStore()
    {
        var host = new FakeShowInputsHost();
        var store = new InMemoryShowInputRosterStore();
        var coordinator = new ShowInputsCoordinator(new FakeMediaCoreBridge(), store, host);
        coordinator.LoadShowInputRoster();
        coordinator.InitializeShowInputEditors();
        return (coordinator, host, store);
    }

    [Fact]
    public void OperatorAssignment_PersistsImmediately_WithoutTheCoalescedRefresh()
    {
        var (coordinator, host, store) = BuildWithStore();
        host.RoomParticipantsForInputs = [new Participant { Id = "p1", Name = "Guest 1" }];
        coordinator.RefreshShowInputEditors();

        var editor = coordinator.ShowInputEditors[0];
        editor.SelectedUnifiedSourceId = "zoom:p1";
        editor.InShow = true;

        // The store must already hold the operator's change — NOTHING else ran (the fake
        // host's OnShowInputChanged is a no-op, standing in for the coalesced dispatcher
        // callback a crash would lose).
        var saved = store.Load();
        Assert.NotNull(saved);
        var slot1 = saved!.Slots.First(record => record.SlotNumber == 1);
        Assert.Equal(ShowInputKind.ZoomParticipant, slot1.Kind);
        Assert.Equal("p1", slot1.ParticipantId);
        Assert.True(slot1.InShow);
    }

    [Fact]
    public void OperatorUnassign_PersistsImmediately()
    {
        var (coordinator, host, store) = BuildWithStore();
        host.AutomationAutoAssignInputsEnabled = true;
        host.RoomParticipantsForInputs = [new Participant { Id = "p1", Name = "Guest 1" }];
        coordinator.ReapplyShowInputAutoAssign();

        var editor = coordinator.ShowInputEditors.First(e => e.Kind == ShowInputKind.ZoomParticipant);
        coordinator.UnassignShowInput(editor);

        var saved = store.Load();
        Assert.NotNull(saved);
        Assert.DoesNotContain(saved!.Slots, record => record.Kind == ShowInputKind.ZoomParticipant);
    }

    [Fact]
    public void AutoAssign_PersistsImmediately()
    {
        var (coordinator, host, store) = BuildWithStore();
        host.AutomationAutoAssignInputsEnabled = true;
        host.RoomParticipantsForInputs = [new Participant { Id = "p1", Name = "Guest 1" }];

        coordinator.ReapplyShowInputAutoAssign();

        // The auto-assign wrote the model directly; the editor VMs observe the model and
        // the coordinator saves synchronously — so a crash right after auto-assign no
        // longer loses the roster either.
        var saved = store.Load();
        Assert.NotNull(saved);
        var assigned = saved!.Slots.FirstOrDefault(record => record.Kind == ShowInputKind.ZoomParticipant);
        Assert.NotNull(assigned);
        Assert.Equal("p1", assigned!.ParticipantId);
    }

    [Fact]
    public void SecondLoad_IsRefused_AndNeverOverwritesLiveOperatorChanges()
    {
        var (coordinator, host, store) = BuildWithStore();
        host.RoomParticipantsForInputs = [new Participant { Id = "p2", Name = "Guest 2" }];
        coordinator.RefreshShowInputEditors();

        // Operator assigns slot 1 live.
        coordinator.ShowInputEditors[0].SelectedUnifiedSourceId = "zoom:p2";

        // Stale disk state appears (another instance / an old file): a webcam in slot 1.
        store.Save(new ShowInputRosterSnapshot
        {
            Slots =
            [
                new ShowInputSlotRecord
                {
                    SlotNumber = 1,
                    Kind = ShowInputKind.UvcWebcam,
                    CaptureDeviceId = "cam-1",
                    InShow = true
                }
            ]
        });

        // Persisted state restores ONLY at startup — a second load must refuse, keeping
        // the operator's live assignment.
        coordinator.LoadShowInputRoster();

        Assert.Equal(ShowInputKind.ZoomParticipant, host.ShowInputs[0].Kind);
        Assert.Equal("p2", host.ShowInputs[0].ParticipantId);
        Assert.Null(host.ShowInputs[0].CaptureDeviceId);
    }

    [Fact]
    public void BuildIsoSourceTargets_Empty_WhenMasterSwitchOff()
    {
        var (coordinator, host) = Build();
        host.AutomationAutoAssignInputsEnabled = true;
        host.RoomParticipantsForInputs = [new Participant { Id = "p1", Name = "Guest 1" }];
        coordinator.ReapplyShowInputAutoAssign();
        var editor = coordinator.ShowInputEditors.First(e => e.Kind == ShowInputKind.ZoomParticipant);
        editor.IsoEnabled = true;

        host.IsoRecordingEnabled = false;
        Assert.Empty(coordinator.BuildIsoSourceTargets().SourceIds);

        host.IsoRecordingEnabled = true;
        // needs the eligible-present projection refreshed so the row is not source-missing
        coordinator.RefreshShowInputEditors(force: true);
        Assert.Contains(editor.SourceId!, coordinator.BuildIsoSourceTargets().SourceIds);
    }

    [Fact]
    public void BuildIsoSourceTargets_VideoOffGuestDoesNotConsumeEightSourceCap()
    {
        var (coordinator, host) = Build();
        host.AutomationAutoAssignInputsEnabled = true;
        host.IsoRecordingEnabled = true;
        List<Participant> Roster(bool firstCameraOn) => Enumerable.Range(1, 9)
            .Select(index => new Participant
            {
                Id = $"p{index}",
                Name = $"Guest {index}",
                Health = index == 1 && !firstCameraOn ? FeedHealth.VideoOff : FeedHealth.Live
            })
            .ToList();

        // All nine seat inside Pro's 10-feed Zoom budget (owner ruling 2026-12-22), slots 1-9 in
        // roster order; ISO stays at 8. Then the slot-1 guest turns their camera off and keeps the slot.
        host.RoomParticipantsForInputs = Roster(firstCameraOn: true);
        coordinator.ReapplyShowInputAutoAssign();
        Assert.Equal(Enumerable.Range(1, 9).Select(index => $"p{index}"), host.ShowInputs.Take(9).Select(s => s.ParticipantId));
        host.RoomParticipantsForInputs = Roster(firstCameraOn: false);
        coordinator.RefreshShowInputEditors(force: true);
        Assert.Equal("p1", host.ShowInputs[0].ParticipantId);
        foreach (var editor in coordinator.ShowInputEditors.Where(editor => editor.Kind == ShowInputKind.ZoomParticipant))
        {
            editor.IsoEnabled = true;
        }

        var targets = coordinator.BuildIsoSourceTargets().SourceIds;

        Assert.Equal(8, targets.Count);
        Assert.DoesNotContain("zoom:p1", targets);
        Assert.Equal(Enumerable.Range(2, 8).Select(index => $"zoom:p{index}"), targets);
    }

    // #1009: Program recording no longer needs a meeting, but a Zoom guest's ISO still does.
    // With Zoom offline (no roster) the guest's ISO does not arm; a local camera's ISO does, and
    // the guest's ISO choice is kept for when the meeting is rejoined.
    [Fact]
    public void BuildIsoSourceTargets_ZoomIsoNeedsTheMeeting_CaptureIsoDoesNot()
    {
        var (coordinator, host) = Build();
        host.IsoRecordingEnabled = true;
        host.RoomParticipantsForInputs = [new Participant { Id = "p1", Name = "Guest", Health = FeedHealth.Live }];
        host.CaptureDevices.Add(new CaptureDevice
        {
            Id = "cam", NativeDeviceId = "cam", Name = "Camera", Vendor = "test",
            Inputs = [], SelectedInputId = "cam"
        });
        coordinator.RefreshShowInputEditors(force: true);
        coordinator.ShowInputEditors[0].SelectedUnifiedSourceId = "zoom:p1";
        coordinator.ShowInputEditors[0].IsoEnabled = true;
        coordinator.ShowInputEditors[1].SelectedUnifiedSourceId = "capture:cam";
        coordinator.ShowInputEditors[1].IsoEnabled = true;
        Assert.Equal(["zoom:p1", "capture:cam"], coordinator.BuildIsoSourceTargets().SourceIds);

        host.RoomParticipantsForInputs = []; // left the meeting
        coordinator.RefreshShowInputEditors(force: true);

        Assert.Equal(["capture:cam"], coordinator.BuildIsoSourceTargets().SourceIds);
        Assert.Contains("zoom:p1", coordinator.IsoSelectedSourceIds);

        host.RoomParticipantsForInputs = [new Participant { Id = "p1", Name = "Guest", Health = FeedHealth.Live }];
        coordinator.RefreshShowInputEditors(force: true);
        Assert.Equal(["zoom:p1", "capture:cam"], coordinator.BuildIsoSourceTargets().SourceIds);
    }

    [Fact]
    public void SameKindReassignmentOfMissingGuestRefreshesIsoEligibilityWithoutRosterChurn()
    {
        var (coordinator, host) = Build();
        host.IsoRecordingEnabled = true;
        host.RoomParticipantsForInputs = Enumerable.Range(1, 8)
            .Select(i => new Participant { Id = "p" + i, Name = "Guest " + i, Health = FeedHealth.Live }).ToArray();
        coordinator.RefreshShowInputEditors(force: true);
        var slots = coordinator.ShowInputEditors.Take(8).ToArray();
        for (var i = 0; i < slots.Length; ++i) {
            slots[i].SelectedUnifiedSourceId = "zoom:" + (i == 7 ? "absent-saved-guest" : "p" + (i + 1));
            coordinator.IsoSelectedSourceIds.Add("zoom:p" + (i + 1));
        }
        coordinator.RefreshShowInputEditors(force: true);
        Assert.True(slots[7].IsSourceMissing);
        Assert.Equal(7, coordinator.BuildIsoSourceTargets().SourceIds.Count);
        IReadOnlyList<string> deliveredTargets = [];
        host.InputChanged = () => deliveredTargets = coordinator.BuildIsoSourceTargets().SourceIds.ToArray();
        // Exactly input.assign's direct same-kind path, without a roster membership change.
        slots[7].Kind = ShowInputKind.ZoomParticipant;
        slots[7].ParticipantId = "p8";
        Assert.Equal(8, deliveredTargets.Count); // Correct before any subsequent UI action.
        slots[7].InShow = true;
        Assert.False(slots[7].IsSourceMissing);
        Assert.Equal(Enumerable.Range(1, 8).Select(i => "zoom:p" + i), coordinator.BuildIsoSourceTargets().SourceIds);
    }

    // ---------------------------------------------------------------- fakes

    private sealed class FakeShowInputsHost : IShowInputsHost
    {
        public ObservableCollection<ShowInputSlot> ShowInputs { get; } =
            new(ShowInputRosterService.CreateDefaultSlots());

        public IReadOnlyList<Participant> RoomParticipantsForInputs { get; set; } = [];

        public ObservableCollection<CaptureDevice> CaptureDevices { get; } = [];

        public ObservableCollection<AudioCaptureDevice> AudioCaptureDevices { get; } = [];

        public IReadOnlyList<MediaBinGroup> MediaBinGroups { get; set; } = [];

        public bool IsoRecordingEnabled { get; set; }

        public bool RecordingRequested { get; set; }

        public bool AutomationAutoAssignInputsEnabled { get; set; }

        public ObservableCollection<SrtIngestSource> SrtIngestSources { get; } = [];

        public bool CanAddSrtIngestSource => SrtIngestSources.Count < MaxSrtIngestSources;

        public int MaxSrtIngestSources => 8;

        public int NotifyShowReadinessCount { get; private set; }

        public string? LastCommandStatus { get; private set; }

        public SrtIngestSource CreateSrtIngestSource(int number) =>
            new() { Id = $"srt-source-{number:00}", Number = number };

        public void RemoveVirtualNetworkIngestDevice(string deviceId) { }

        public string CommandStatus { set => LastCommandStatus = value; }

        public Action? InputChanged { get; set; }
        public void OnShowInputChanged() { InputChanged?.Invoke(); }

        public void SetCaptureDeviceAudioSource(string? captureDeviceId, string? audioDeviceId) { }

        public string ResolveSourceDisplayName(string? sourceId, string derivedName) => derivedName;
        public string DefaultSourceDisplayName(string? sourceId, string raw) => raw;
        public string DefaultSourceSecondaryLine(string? sourceId, string derived) => derived;
        public CoreVideoPro.WinUI.Services.SourceNameInfo SourceNameInfoFor(string? sourceId) => CoreVideoPro.WinUI.Services.SourceNameInfo.None;
        public string? LinkMukanaPin(string? sourceId, int? pin) => null;

        public void SetSourceDisplayName(string? sourceId, string? name) { }
        public string ResolveSourceSecondaryLine(string? sourceId, string derived) => derived;
        public bool UsesDefaultSourceSecondaryLine(string? sourceId) => true;
        public void ApplySourceLowerThirdText(string? sourceId, string? name, string? secondary) { }

        public void EnsureAssignedScreensConnected() { }

        public void NotifyShowReadinessChanged() => NotifyShowReadinessCount++;

        public int IsoReadoutRefreshes { get; private set; }
        public void RefreshIsoReadouts() => IsoReadoutRefreshes++;

        public void RaiseShowInputReadoutsChanged() { }

        public void RefreshMultiviewGridTiles() { }

        public void RefreshPreviewRoutingState() { }

        public void RefreshDualCaptureSourceOptions() { }

        public void RefreshCaptureFleetSummary() { }

        public Action? SyncRequested { get; set; }
        public Task TrySyncMediaCoreAsync()
        {
            SyncRequested?.Invoke();
            return Task.CompletedTask;
        }

        public void SaveProductionOutputPreferences() { }

        public Action<Action>? Dispatch { get; set; }
        public void RunOnUiThread(Action action) { if (Dispatch is { } dispatch) dispatch(action); else action(); }
    }

    private sealed class FakeMediaCoreBridge : IMediaCoreBridge
    {
        public int SyncCalls { get; private set; }
        public void EmitRoster(NativeMediaCoreStateSnapshot snapshot) => SnapshotChanged?.Invoke(snapshot);
        public void EmitFormat(ZoomSourceFormatFact fact) => ZoomSourceFormatReceived?.Invoke(fact);
        public void EmitHealth(MediaCoreHealth health) => HealthChanged?.Invoke(health);
        public void EmitIso(IsoOutputLifecycleFact fact) => OutputLifecycleChanged?.Invoke(fact);
        public void EmitTexture(ParticipantSharedTexture texture) => ParticipantSharedTextureReceived?.Invoke(texture);
        public void EmitMultiview(MultiviewSharedTexture texture) => MultiviewSharedTextureReceived?.Invoke(texture);
        public bool Running => true;

        public NativeMediaCoreProfile? Profile => null;

        public string ProfileSummary => "GPU 1080p60";

        public NativeMediaCoreStateSnapshot? LastSnapshot => null;

#pragma warning disable CS0067 // events are part of the seam surface; the coordinator does not raise them
        public event Action<MediaCoreHealth>? HealthChanged;
        public event Action<string>? StatusChanged;
        public event Action<NativeMediaCoreProfile>? ProfileChanged;
        public event Action<NativeMediaCoreStateSnapshot>? SnapshotChanged;
        public event Action<IsoOutputLifecycleFact>? OutputLifecycleChanged;
        public event Action<ZoomVideoFrame>? ZoomVideoFrameReceived;
        public event Action<ZoomSourceFormatFact>? ZoomSourceFormatReceived;
        public event Action<ProgramTallyFact>? ProgramTallyFactReceived { add { } remove { } }
        public event Action<ProgramFramePreview>? ProgramFramePreviewReceived;
        public event Action<ProgramSharedTexture>? ProgramSharedTextureReceived;
        public event Action<ProgramSharedTexture>? PreviewSharedTextureReceived;
        public event Action<ParticipantSharedTexture>? ParticipantSharedTextureReceived;
        public event Action<MultiviewSharedTexture>? MultiviewSharedTextureReceived;
        public event Action<GraphicsKeyPreviewSharedTexture>? GraphicsKeyPreviewSharedTextureReceived;
#pragma warning restore CS0067

        public void ConfigureZoomSpineSync(Func<CancellationToken, Task<Dictionary<string, object?>>>? payloadFactory) { }

        public Task<NativeMediaCoreProfile?> StartAsync(CancellationToken cancellationToken = default) =>
            Task.FromResult<NativeMediaCoreProfile?>(null);

        public void Stop() { }

        public Task<NativeMediaCoreStateSnapshot> PollSnapshotAsync(CancellationToken cancellationToken = default) =>
            Task.FromResult(new NativeMediaCoreStateSnapshot());

        public Task<NativeMediaCoreStateSnapshot> SyncAsync(
            IReadOnlyList<NativeMediaCoreCommand> commands, double? elapsedMs = null,
            CancellationToken cancellationToken = default)
        {
            SyncCalls++;
            throw new NotSupportedException();
        }

        public Task<RawCaptureSnapshot> StopZoomCaptureAsync(CancellationToken cancellationToken = default) =>
            throw new NotSupportedException();

        public Task<RawCaptureSnapshot> GetZoomSnapshotAsync(CancellationToken cancellationToken = default) =>
            throw new NotSupportedException();

        public Task OpenVstEditorAsync(string selection, CancellationToken cancellationToken = default) =>
            throw new NotSupportedException();

        public Task SetVstParamAsync(string selection, long paramId, double normalized,
            CancellationToken cancellationToken = default) => throw new NotSupportedException();

        public Task SetVstStateAsync(string selection, string stateBase64,
            CancellationToken cancellationToken = default) => throw new NotSupportedException();

        public Task<string?> GetVstStateAsync(string selection, CancellationToken cancellationToken = default) =>
            throw new NotSupportedException();

        public Task SetCaptureAudioSyncOffsetAsync(string deviceId, int offsetMs,
            CancellationToken cancellationToken = default) => throw new NotSupportedException();

        public Task<NativeZoomGuestAvSyncAck> SetZoomGuestAvSyncOffsetAsync(string participantId, int offsetMs,
            CancellationToken cancellationToken = default) => throw new NotSupportedException();

        public Task RegisterCaptureShmAsync(string deviceId, string shmName, int width, int height,
            CancellationToken cancellationToken = default) => throw new NotSupportedException();

        public Task UnregisterCaptureShmAsync(string deviceId, CancellationToken cancellationToken = default) =>
            throw new NotSupportedException();

        public Task<IReadOnlyList<NativeCaptureDeviceStatus>> ConnectNativeCaptureDeviceAsync(
            string deviceId, CancellationToken cancellationToken = default, string? outputSourceId = null) =>
            throw new NotSupportedException();

        public Task<IReadOnlyList<NativeCaptureDeviceStatus>> ListNativeCaptureDevicesAsync(
            CancellationToken cancellationToken = default) => throw new NotSupportedException();

        public Task<IReadOnlyList<NativeCaptureDeviceStatus>> DisconnectNativeCaptureDeviceAsync(
            string deviceId, CancellationToken cancellationToken = default) =>
            Task.FromResult<IReadOnlyList<NativeCaptureDeviceStatus>>([]);

        public Task AddBrowserSourceAsync(string url, int width, int height, int fps,
            CancellationToken cancellationToken = default) => throw new NotSupportedException();

        public Task RemoveBrowserSourceAsync(string browserId, CancellationToken cancellationToken = default) =>
            throw new NotSupportedException();

        public Task ReloadBrowserSourceAsync(string browserId, CancellationToken cancellationToken = default) =>
            throw new NotSupportedException();

        public ValueTask DisposeAsync() => ValueTask.CompletedTask;
    }
}
