using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.ViewModels.Transport;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

public sealed class StudioViewModelAudioStatusTests
{
    [Theory]
    [InlineData(false, false)]
    [InlineData(true, true)]
    public void ResolveMixerMute_OnlyFollowsOperatorMute(bool mixMuted, bool expected) =>
        Assert.Equal(expected, StudioViewModel.ResolveMixerMute(mixMuted));

    [Fact]
    public void BuildAudioMixChannelWire_ZoomMuteThenUnmuteNeedsNoPreviewSync()
    {
        const string sourceId = "16796672";
        var strip = new ParticipantAudioMix
        {
            ParticipantId = sourceId, OutputLevel = 0, GainDb = 0,
            NoiseSuppression = false, Status = "native-pcm", Muted = false
        };
        var strips = new Dictionary<string, ParticipantAudioMix> { [sourceId] = strip };
        var guest = new Participant { Id = sourceId, IsMuted = true };
        var roster = new Dictionary<string, Participant> { [sourceId] = guest };

        // The sync made while Zoom says muted must not latch that source state
        // into the core mixer. A later unmute can resume on the next PCM packet.
        Assert.False(StudioViewModel.BuildAudioMixChannelWire(sourceId, strips, roster).Muted);
        roster[sourceId] = new Participant { Id = sourceId, IsMuted = false };
        Assert.False(StudioViewModel.BuildAudioMixChannelWire(sourceId, strips, roster).Muted);

        strip.Muted = true; // The operator's own mute still gates this channel.
        Assert.True(StudioViewModel.BuildAudioMixChannelWire(sourceId, strips, roster).Muted);
    }

    // #481/#608: the mixer mute follows the operator's strip. A Zoom mute
    // changes the source indicator and raw PCM availability, not this setting.
    [Fact]
    public void LiveCase485_BuildAudioMixChannelsOmitsNonSourceZoomGuests()
    {
        var roster = new[]
        {
            new Participant { Id = "16778240", Name = "Host" },
            new Participant { Id = "16791552", Name = "Program" },
            new Participant { Id = "16788480", Name = "Off wall" }
        };
        var sources = new HashSet<string>(StringComparer.Ordinal) { "16791552" };
        var channels = ProductionStateHelper.BuildAudioMixChannels(roster, zoomSourceParticipantIds: sources);
        Assert.Equal(["16791552"], channels.Select(channel => channel.ParticipantId).ToArray());
    }

    [Fact]
    public void LiveCase485_CameraOffSourceOnTheWallHasAStrip()
    {
        var roster = new[]
        {
            new Participant { Id = "wall-off", Name = "Wall off", Health = FeedHealth.VideoOff },
            new Participant { Id = "comms", Name = "Comms", Health = FeedHealth.VideoOff }
        };
        var sources = new HashSet<string>(StringComparer.Ordinal) { "wall-off" };
        var channels = ProductionStateHelper.BuildAudioMixChannels(roster, zoomSourceParticipantIds: sources);
        Assert.Equal(["wall-off"], channels.Select(channel => channel.ParticipantId).ToArray());
    }

    [Fact]
    public void LiveCase485_A1SettingsSurviveLeavingAndRejoiningTheSourceSet()
    {
        var prior = new ParticipantAudioMix
        {
            ParticipantId = "16778240",
            OutputLevel = 40,
            GainDb = 6,
            ManualGainDb = 6,
            Pan = -0.25,
            Solo = false,
            NoiseSuppression = false,
            Status = "native-pcm",
            Muted = true,
            PluginInserts = ["eq"]
        };
        var remembered = StudioViewModel.RememberMixerChannelSettings(
            new Dictionary<string, ParticipantAudioMix>(StringComparer.Ordinal),
            [prior]);
        var afterDrop = StudioViewModel.RememberMixerChannelSettings(remembered, []);
        Assert.True(afterDrop["16778240"].Muted);
        Assert.Equal(6, afterDrop["16778240"].GainDb);
        Assert.Equal(-0.25, afterDrop["16778240"].Pan);
        Assert.Equal(["eq"], afterDrop["16778240"].PluginInserts);

        var restored = StudioViewModel.MergeNativeAudioChannel(
            new NativeMediaCoreParticipantAudioChannel
            {
                ParticipantId = "16778240",
                OutputLevel = 50,
                GainDb = 0,
                RmsDbfs = -20,
                PeakDbfs = -12,
                InputRmsDbfs = -20,
                InputPeakDbfs = -12,
                Status = "cleaning"
            },
            afterDrop["16778240"],
            sourceMuted: false);
        Assert.True(restored.Muted);
        Assert.Equal(6, restored.ManualGainDb);
        Assert.Equal(-0.25, restored.Pan);
        Assert.Equal(["eq"], restored.PluginInserts);
    }

    [Fact]
    public void LiveCase485_A1SettingsDoNotFollowAReusedZoomIdAfterMeetingEnd()
    {
        var prior = new ParticipantAudioMix
        {
            ParticipantId = "16778240",
            OutputLevel = 40,
            GainDb = 6,
            ManualGainDb = 6,
            Pan = -0.25,
            NoiseSuppression = false,
            Status = "native-pcm",
            Muted = true
        };
        var inMeeting = StudioViewModel.RememberMixerChannelSettings(
            new Dictionary<string, ParticipantAudioMix>(StringComparer.Ordinal),
            [prior]);
        Assert.True(inMeeting["16778240"].Muted);

        var afterLeave = new Dictionary<string, ParticipantAudioMix>(StringComparer.Ordinal);
        var leftoverRoster = new[] { new Participant { Id = "16778240", Name = "Someone else" } };
        var leftover = ProductionStateHelper.BuildAudioMixChannels(
            leftoverRoster,
            afterLeave,
            zoomSourceParticipantIds: new HashSet<string>(StringComparer.Ordinal));
        Assert.DoesNotContain(leftover, channel => channel.ParticipantId == "16778240");
        var nextMeeting = StudioViewModel.RememberMixerChannelSettings(afterLeave, leftover);
        Assert.False(nextMeeting.ContainsKey("16778240"));
    }

    [Fact]
    public void ResolveMergedChannelMute_NewChannelStartsUnmutedEvenIfGuestWasZoomMutedOnArrival()
    {
        // No prior at all - the channel has never appeared in this session.
        Assert.False(StudioViewModel.ResolveMergedChannelMute(null));
    }

    [Fact]
    public void ResolveMergedChannelMute_ZoomMuteNeverLatchesIntoA1Mute()
    {
        // A channel that arrived while the guest was Zoom-muted, and stayed
        // that way (SourceMuted = true), but the A1 never touched Muted.
        var priorZoomMutedOnly = new ParticipantAudioMix
        {
            ParticipantId = "guest-1",
            OutputLevel = 0,
            GainDb = 0,
            NoiseSuppression = false,
            Status = "native-pcm",
            SourceMuted = true,
            Muted = false,
        };

        Assert.False(StudioViewModel.ResolveMergedChannelMute(priorZoomMutedOnly));
    }

    [Fact]
    public void ResolveMergedChannelMute_A1MuteSurvivesRebuilds()
    {
        var priorA1Muted = new ParticipantAudioMix
        {
            ParticipantId = "guest-1",
            OutputLevel = 0,
            GainDb = 0,
            NoiseSuppression = false,
            Status = "native-pcm",
            SourceMuted = false,
            Muted = true,
        };

        Assert.True(StudioViewModel.ResolveMergedChannelMute(priorA1Muted));
    }

    [Fact]
    public void ResolveMergedChannelMute_A1UnmuteSurvivesRebuilds()
    {
        var priorA1Unmuted = new ParticipantAudioMix
        {
            ParticipantId = "guest-1",
            OutputLevel = 0,
            GainDb = 0,
            NoiseSuppression = false,
            Status = "native-pcm",
            SourceMuted = true,  // still Zoom-muted...
            Muted = false,       // ...but the A1 explicitly unmuted the strip.
        };

        Assert.False(StudioViewModel.ResolveMergedChannelMute(priorA1Unmuted));
    }

    // #481 review round 1 (MAJOR finding): ResolveMergedChannelMute(prior) alone
    // takes no native channel and no Zoom mute, so a regression that restores
    // `?? nativeChannel.Muted` at the call site could not fail any test above -
    // they never construct a native channel at all. These drive the WHOLE merge
    // (StudioViewModel.MergeNativeAudioChannel) through the exact live sequence
    // from the #481 meeting: a channel arrives while the guest is Zoom-muted
    // (the core echoes that as nativeChannel.Muted), then the guest unmutes in
    // Zoom before another mixer command reaches the core.
    private static NativeMediaCoreParticipantAudioChannel NativeChannel(bool muted) => new()
    {
        ParticipantId = "guest-1",
        Status = "native-pcm",
        Muted = muted,
    };

    [Fact]
    public void MergeNativeAudioChannel_Rebuild1_ArrivesZoomMutedButA1MuteStaysFalse()
    {
        // The core's FIRST wire for this guest: EFFECTIVE mute (Zoom mute folded
        // in) reads true, there is no prior, and the roster agrees the guest is
        // Zoom-muted right now.
        var result = StudioViewModel.MergeNativeAudioChannel(
            NativeChannel(muted: true), prior: null, sourceMuted: true);

        Assert.False(result.Muted);
        Assert.True(result.SourceMuted);
        Assert.False(StudioViewModel.ResolveMixerMute(result.Muted));
    }

    [Fact]
    public void MergeNativeAudioChannel_Rebuild2_GuestUnmutesInZoomBeforeCoreWireCatchesUp_ChannelGoesLive()
    {
        var rebuild1 = StudioViewModel.MergeNativeAudioChannel(
            NativeChannel(muted: true), prior: null, sourceMuted: true);

        // The guest unmutes in Zoom - the ROSTER already reflects it - but the
        // core has not sent a fresh wire yet, so nativeChannel.Muted is STILL true
        // (the stale echo of the old effective mute). This is exactly the shape
        // that would fool `prior?.Muted ?? nativeChannel.Muted`.
        var rebuild2 = StudioViewModel.MergeNativeAudioChannel(
            NativeChannel(muted: true), prior: rebuild1, sourceMuted: false);

        Assert.False(rebuild2.Muted);
        Assert.False(rebuild2.SourceMuted);
        Assert.False(StudioViewModel.ResolveMixerMute(rebuild2.Muted));
    }

    [Fact]
    public void MergeNativeAudioChannel_A1MuteSurvivesTwoRebuilds()
    {
        var priorA1Muted = new ParticipantAudioMix
        {
            ParticipantId = "guest-1",
            OutputLevel = 0,
            GainDb = 0,
            NoiseSuppression = false,
            Status = "native-pcm",
            SourceMuted = false,
            Muted = true,
        };

        // Two rebuilds, each reporting a DIFFERENT native/Zoom state - none of it
        // should move the A1's own mute.
        var rebuild1 = StudioViewModel.MergeNativeAudioChannel(
            NativeChannel(muted: false), priorA1Muted, sourceMuted: false);
        Assert.True(rebuild1.Muted);

        var rebuild2 = StudioViewModel.MergeNativeAudioChannel(
            NativeChannel(muted: true), rebuild1, sourceMuted: true);
        Assert.True(rebuild2.Muted);
    }

    [Fact]
    public void MergeNativeAudioChannel_A1UnmuteSurvivesTwoRebuilds()
    {
        var priorA1Unmuted = new ParticipantAudioMix
        {
            ParticipantId = "guest-1",
            OutputLevel = 0,
            GainDb = 0,
            NoiseSuppression = false,
            Status = "native-pcm",
            SourceMuted = true,   // still Zoom-muted...
            Muted = false,        // ...but the A1 explicitly unmuted the strip.
        };

        var rebuild1 = StudioViewModel.MergeNativeAudioChannel(
            NativeChannel(muted: true), priorA1Unmuted, sourceMuted: true);
        Assert.False(rebuild1.Muted);

        var rebuild2 = StudioViewModel.MergeNativeAudioChannel(
            NativeChannel(muted: true), rebuild1, sourceMuted: false);
        Assert.False(rebuild2.Muted);
    }

    // #481 review round 1 (MINOR finding): SourceMuted must never carry a Zoom
    // mute forward from `prior` on its own - the caller resolves it fresh from
    // the roster every rebuild (false on a roster miss, never `prior.SourceMuted`),
    // and MergeNativeAudioChannel must honor exactly whatever it is handed.
    [Fact]
    public void MergeNativeAudioChannel_SourceMutedNeverCarriesForwardFromPrior()
    {
        var priorZoomMuted = new ParticipantAudioMix
        {
            ParticipantId = "guest-1",
            OutputLevel = 0,
            GainDb = 0,
            NoiseSuppression = false,
            Status = "native-pcm",
            SourceMuted = true,
            Muted = false,
        };

        // Simulates a roster-miss rebuild: the caller resolves sourceMuted to
        // false (unknown is not evidence of a mute), independent of prior.
        var result = StudioViewModel.MergeNativeAudioChannel(
            NativeChannel(muted: false), priorZoomMuted, sourceMuted: false);

        Assert.False(result.SourceMuted);
    }

    [Theory]
    [InlineData(-60, -20, false, -60)]
    [InlineData(-60, -20, true, -20)]
    [InlineData(-6, -6, false, -6)]
    public void ResolveChannelMeterLevel_ShowsInputMeterOnlyWhileMuted(
        double outputTruePeakDb,
        double inputTruePeakDb,
        bool effectiveMuted,
        double expectedSourceDb) =>
        Assert.Equal(
            AudioMeterScale.ToLevel(expectedSourceDb),
            AudioMeterScale.ResolveChannelMeterLevel(outputTruePeakDb, inputTruePeakDb, effectiveMuted));

    [Fact]
    public void FormatAudioMixerFailureStatus_PreservesLoadFailureDetail()
    {
        var status = StudioViewModel.FormatAudioMixerFailureStatus(
            new InvalidOperationException("Failed to load audio mixer XAML."));

        Assert.Equal("Audio mixer failed to open: Failed to load audio mixer XAML.", status);
    }

    [Fact]
    public void FormatAudioMixerActionFailureStatus_PreservesRuntimeFailureDetail()
    {
        var status = StudioViewModel.FormatAudioMixerActionFailureStatus(
            new InvalidOperationException("Mixer channel disappeared while updating gain."));

        Assert.Equal("Audio mixer action failed: Mixer channel disappeared while updating gain.", status);
    }

    [Theory]
    [InlineData("local-machine-audio", true)]
    [InlineData("capture:uvc-01", true)]
    [InlineData("media", true)]
    // FADER LAW (2026-08-09): zoom-mix IS a concrete PCM source — it is the
    // audible Zoom path (Z1 routes zoom-mix → program), and excluding it left
    // the meeting mix with no fader: muting every strip did not silence master.
    // Only role ALIASES (active-speaker / screen-share) stay excluded.
    [InlineData("zoom-mix", true)]
    [InlineData("active-speaker", false)]
    [InlineData("screen-share", false)]
    public void IsConcreteAudioMixSourceId_TreatsMediaAsMixerChannelButKeepsPlaceholdersOut(
        string sourceId,
        bool expected)
    {
        Assert.Equal(expected, StudioViewModel.IsConcreteAudioMixSourceId(sourceId));
    }

    [Fact]
    public void ResolveSceneMediaAudioSourceIds_AddsGenericMediaMixerChannelForMediaRoutes()
    {
        var sourceIds = StudioViewModel.ResolveSceneMediaAudioSourceIds(
            [
                new SourceRoute
                {
                    Id = "media-route",
                    Mode = SourceRouteMode.Fixed,
                    ParticipantId = ShowInputRosterService.ToMediaSourceId("clip-intro")
                },
                new SourceRoute
                {
                    Id = "guest-route",
                    Mode = SourceRouteMode.Fixed,
                    ParticipantId = "guest-1"
                }
            ]);

        Assert.Equal(["media"], sourceIds);
    }

    [Theory]
    [InlineData(ShowInputKind.ZoomParticipant, true)]
    [InlineData(ShowInputKind.ZoomScreenShare, true)]
    [InlineData(ShowInputKind.UvcWebcam, false)]
    [InlineData(ShowInputKind.Blackmagic, false)]
    [InlineData(ShowInputKind.SrtIngest, false)]
    [InlineData(ShowInputKind.Media, false)]
    [InlineData(ShowInputKind.Unassigned, false)]
    public void IsShowInputAudioSource_OnlyTreatsZoomInputsAsImplicitAudioSources(
        ShowInputKind kind,
        bool expected)
    {
        var slot = new ShowInputSlot
        {
            SlotNumber = 1,
            Kind = kind,
            ParticipantId = kind is ShowInputKind.ZoomParticipant or ShowInputKind.Media ? "source-1" : null,
            CaptureDeviceId = kind is ShowInputKind.UvcWebcam or ShowInputKind.Blackmagic or ShowInputKind.SrtIngest ? "capture-1" : null,
            InShow = true
        };

        Assert.Equal(expected, StudioViewModel.IsShowInputAudioSource(slot));
    }

    [Fact]
    public void FormatMixerLufsLabel_UsesLufsUnitsNotDbfs()
    {
        var label = StudioViewModel.FormatMixerLufsLabel(-18.37);

        Assert.Equal("-18.4 LUFS", label);
        Assert.DoesNotContain("dBFS", label, StringComparison.OrdinalIgnoreCase);
    }

    [Fact]
    public void FormatStreamingFailureStatus_LeadsWithFfmpegActionAndRemovesMediaCorePrefix()
    {
        var status = TransportStatusFormatter.FormatStreamingFailureStatus(
            "start",
            new InvalidOperationException("media-core sync failed: start-program-output failed. ffmpeg.exe was not found in C:\\ffmpeg\\bin."));

        Assert.StartsWith(
            "Streaming start failed: FFmpeg is not ready. Choose the FFmpeg bin folder in Settings > FFmpeg.",
            status);
        Assert.DoesNotContain("media-core sync failed", status, StringComparison.OrdinalIgnoreCase);
        Assert.Contains("ffmpeg.exe was not found", status, StringComparison.OrdinalIgnoreCase);
    }

    [Fact]
    public void FormatStreamingFailureStatus_LeadsWithRtmpActionForConnectionFailures()
    {
        var status = TransportStatusFormatter.FormatStreamingFailureStatus(
            "start",
            new InvalidOperationException("media-core sync failed: RTMP sender exited. Connection refused ffmpeg exited with code 1"));

        // A refusal by the far end is named as such. It used to lead with
        // "Check the server URL, stream key, and network." - see
        // FormatStreamingFailureStatus_ADestinationRefusalDoesNotLeadWithTheStreamKey
        // for why that ordering cost an operator real time.
        Assert.StartsWith(
            "Streaming start failed: The streaming destination refused the connection.",
            status);
        Assert.Contains("Connection refused", status, StringComparison.Ordinal);
    }

    // Owner report 2026-09-12: a stream that would not start was reported as
    // "Check the server URL, stream key, and network.", so a CORRECT stream key
    // was re-entered for two minutes. FFmpeg's own stderr said the destination
    // refused the connection ("Error opening output rtmp://... I/O error") with
    // the very key that worked minutes later. The message must not lead the
    // operator to their credentials when the evidence says the destination
    // refused us.
    [Fact]
    public void FormatStreamingFailureStatus_ADestinationRefusalDoesNotLeadWithTheStreamKey()
    {
        var status = TransportStatusFormatter.FormatStreamingFailureStatus(
            "start",
            new InvalidOperationException(
                "FFmpeg process exited before accepting program frames. Exit code 1. " +
                "ffmpeg: [out#0/flv] Error opening output rtmp://a.rtmp.youtube.com/live2/<stream-key>: I/O error"));

        Assert.DoesNotContain(
            "RTMP output failed. Check the server URL, stream key, and network.",
            status,
            StringComparison.Ordinal);
        Assert.Contains("refused the connection", status, StringComparison.Ordinal);
        // FFmpeg's own words must survive into the operator-visible string - they
        // are the whole reason the failure is diagnosable at all.
        Assert.Contains("I/O error", status, StringComparison.Ordinal);
    }

    [Fact]
    public void FormatStreamingFailureStatus_AnEnhancedRtmpRefusalPointsAtTheCheckboxNotTheKey()
    {
        var status = TransportStatusFormatter.FormatStreamingFailureStatus(
            "start",
            new InvalidOperationException("RTMP output failed. H.265 over RTMP needs Enhanced RTMP; enable it in Stream settings or choose H.264."));
        // Exact string, not fragments: the core's sentence must appear exactly
        // once, with no leftover "RTMP output failed." wrapper and no generic
        // key/URL advice appended after it.
        Assert.Equal(
            "Streaming start failed: H.265 over RTMP needs Enhanced RTMP; enable it in Stream settings or choose H.264.",
            status);
        Assert.DoesNotContain("stream key", status, StringComparison.OrdinalIgnoreCase);
        Assert.DoesNotContain("server URL", status, StringComparison.OrdinalIgnoreCase);
    }

    [Fact]
    public void FormatStreamingFailureStatus_ANoHardwareEncoderRefusalNamesTheCodec()
    {
        var status = TransportStatusFormatter.FormatStreamingFailureStatus(
            "start",
            new InvalidOperationException("RTMP output failed. AV1 needs a hardware encoder on the GPU-direct path and this machine cannot provide one (no-hardware-encoder). Choose H.264 or stream from a machine with an NVIDIA RTX 40-series or newer."));
        Assert.Equal(
            "Streaming start failed: AV1 needs a hardware encoder on the GPU-direct path and this machine cannot provide one (no-hardware-encoder). Choose H.264 or stream from a machine with an NVIDIA RTX 40-series or newer.",
            status);
        Assert.DoesNotContain("stream key", status, StringComparison.OrdinalIgnoreCase);
    }

    // 2026-09-20: AV1's hardware MFT binds and runs at the correct cadence but
    // emits near-empty access units, so the stream is ~18 kbit/s against 6 Mbps.
    // It ships REFUSED with its own named reason, and that reason must reach the
    // operator verbatim - never the generic key/URL advice.
    [Fact]
    public void FormatStreamingFailureStatus_ANotDeliverableCodecRefusalNamesTheReason()
    {
        var status = TransportStatusFormatter.FormatStreamingFailureStatus(
            "start",
            new InvalidOperationException("RTMP output failed. AV1 does not produce a usable stream on this machine's hardware encoder (near-empty access units, ~18 kbit/s against the configured bitrate). Choose H.264 or H.265."));
        // Exact string, not fragments: a substring assertion here passes with and
        // without the fix, which is the failure mode this branch already hit once.
        Assert.Equal(
            "Streaming start failed: AV1 does not produce a usable stream on this machine's hardware encoder (near-empty access units, ~18 kbit/s against the configured bitrate). Choose H.264 or H.265.",
            status);
        Assert.DoesNotContain("stream key", status, StringComparison.OrdinalIgnoreCase);
        Assert.DoesNotContain("server URL", status, StringComparison.OrdinalIgnoreCase);
        Assert.Equal("Codec refused", TransportStatusFormatter.FormatOutputStatusBrief(status));
    }

    [Fact]
    public void FormatStreamingFailureStatus_AGpuEncoderStartFailureQuotesTheDetail()
    {
        var status = TransportStatusFormatter.FormatStreamingFailureStatus(
            "start",
            new InvalidOperationException("RTMP output failed. The H.265 hardware encoder failed to start (set-bframes-off). The stream was not started."));
        Assert.Equal(
            "Streaming start failed: The H.265 hardware encoder failed to start (set-bframes-off). The stream was not started.",
            status);
        Assert.DoesNotContain("stream key", status, StringComparison.OrdinalIgnoreCase);
    }

    // A stream start races Program's first composed pixels. The owner hit this
    // twice on 2026-09-12 (frame-pixels-missing at 13:55:54 and 13:56:41) and read
    // it as "the encoder will not start". A destination that has not produced
    // pixels YET has not failed - it is warming - and must be waited for, not
    // rolled back on the first poll.
    [Theory]
    [InlineData("Streaming start failed: Program video is not ready. Put a valid source on Program before streaming. frame-pixels-missing RTMP sender is waiting for composed BGRA program pixels.")]
    [InlineData("Streaming start failed: Program video is not ready. waiting-for-frame RTMP sender is waiting for a program frame.")]
    public void IsStreamingStartStillWarming_TrueWhileProgramPixelsHaveNotArrived(string status)
    {
        Assert.True(TransportStatusFormatter.IsStreamingStartStillWarming(status));
    }

    // Everything that is a real refusal or a misconfiguration must NOT be waited
    // out - waiting on those just delays an honest answer.
    [Theory]
    [InlineData("Streaming start failed: The streaming destination refused the connection. ffmpeg: Error opening output: I/O error")]
    [InlineData("Streaming start failed: RTMP settings are incomplete. Configure the server URL and stream key before streaming.")]
    [InlineData("Streaming start failed: FFmpeg is not ready. Choose the FFmpeg bin folder in Settings > FFmpeg.")]
    [InlineData("Streaming start failed: No stream destination is selected. Enable RTMP, SRT, or HLS before streaming.")]
    [InlineData("")]
    public void IsStreamingStartStillWarming_FalseForRealFailures(string status)
    {
        Assert.False(TransportStatusFormatter.IsStreamingStartStillWarming(status));
    }

    [Fact]
    public void FormatStreamingFailureStatus_RemovesNestedNativeSyncPrefixes()
    {
        var status = TransportStatusFormatter.FormatStreamingFailureStatus(
            "start",
            new InvalidOperationException("media-core sync failed: native-media-core-sync failed: start-program-output failed. missing:ffmpeg executable"));

        Assert.StartsWith(
            "Streaming start failed: FFmpeg is not ready. Choose the FFmpeg bin folder in Settings > FFmpeg.",
            status);
        Assert.Contains("FFmpeg executable was not found", status, StringComparison.Ordinal);
        Assert.DoesNotContain("media-core", status, StringComparison.OrdinalIgnoreCase);
        Assert.DoesNotContain("start-program-output", status, StringComparison.OrdinalIgnoreCase);
        Assert.DoesNotContain("missing:ffmpeg", status, StringComparison.OrdinalIgnoreCase);
    }

    [Fact]
    public void FormatStreamingFailureStatus_PrioritizesFfmpegRuntimeOverRtmpContext()
    {
        var status = TransportStatusFormatter.FormatStreamingFailureStatus(
            "start",
            new InvalidOperationException("media-core sync failed: start-program-output failed: RTMP sender requires FFmpeg runtime on this machine (ffmpeg.exe was not found)."));

        Assert.StartsWith(
            "Streaming start failed: FFmpeg is not ready. Choose the FFmpeg bin folder in Settings > FFmpeg.",
            status);
        Assert.Equal("FFmpeg not ready", TransportStatusFormatter.FormatOutputStatusBrief(status));
    }

    [Fact]
    public void FormatStreamingFailureStatus_MapsMissingRtmpConfiguration()
    {
        var status = TransportStatusFormatter.FormatStreamingFailureStatus(
            "start",
            new InvalidOperationException("Configure RTMP server URL before streaming."));

        Assert.StartsWith(
            "Streaming start failed: RTMP settings are incomplete. Configure the server URL and stream key before streaming.",
            status);
        Assert.Equal("RTMP settings missing", TransportStatusFormatter.FormatOutputStatusBrief(status));
    }

    [Fact]
    public void FormatStreamingFailureStatus_MapsNoSelectedDestination()
    {
        var status = TransportStatusFormatter.FormatStreamingFailureStatus(
            "start",
            new InvalidOperationException("Select at least one stream destination."));

        Assert.StartsWith(
            "Streaming start failed: No stream destination is selected. Enable RTMP, SRT, or HLS before streaming.",
            status);
        Assert.Equal("No stream destination", TransportStatusFormatter.FormatOutputStatusBrief(status));
    }

    [Fact]
    public void FormatStreamingFailureStatus_MapsUnavailableNdiOutput()
    {
        var status = TransportStatusFormatter.FormatStreamingFailureStatus(
            "start",
            new InvalidOperationException("NDI output is selected, but no NDI sender module is available in this build."));

        Assert.StartsWith(
            "Streaming start failed: NDI output is not available. Install NDI Tools or the NDI Runtime from ndi.video, or use a build with NDI output enabled.",
            status);
        Assert.Equal("NDI unavailable", TransportStatusFormatter.FormatOutputStatusBrief(status));
    }

    [Fact]
    public void FormatStreamingFailureStatus_MapsTheCoreMissingRuntimeSentence()
    {
        // The core's runtime-missing warning (NdiRuntimeCandidates.h, ndiRuntimeMissingWarning).
        var status = TransportStatusFormatter.FormatStreamingFailureStatus(
            "start",
            new InvalidOperationException("NDI output needs the NDI runtime. Install NDI Tools or the NDI Runtime from ndi.video, then restart CoreVideo Pro."));

        Assert.StartsWith(
            "Streaming start failed: NDI output is not available. Install NDI Tools or the NDI Runtime from ndi.video, or use a build with NDI output enabled.",
            status);
    }

    [Fact]
    public void FormatStreamingFailureStatus_MapsMissingNdiProfileCapability()
    {
        var status = TransportStatusFormatter.FormatStreamingFailureStatus(
            "start",
            new InvalidOperationException("NDI output is selected, but the native media core profile is missing ndi-output."));

        Assert.StartsWith(
            "Streaming start failed: NDI output is not available. Install NDI Tools or the NDI Runtime from ndi.video, or use a build with NDI output enabled.",
            status);
        Assert.Equal("NDI unavailable", TransportStatusFormatter.FormatOutputStatusBrief(status));
    }

    [Fact]
    public void FormatStreamingFailureStatus_MapsUnavailableSrtOutput()
    {
        var status = TransportStatusFormatter.FormatStreamingFailureStatus(
            "start",
            new InvalidOperationException("srt-output-unavailable: SRT output sender is not available in this build."));

        Assert.StartsWith(
            "Streaming start failed: SRT output is not available in this build. Use RTMP/NDI or install a build with SRT output enabled.",
            status);
        Assert.Equal("SRT unavailable", TransportStatusFormatter.FormatOutputStatusBrief(status));
    }

    [Fact]
    public void ValidateStreamDestinationCapabilities_BlocksSelectedUnsupportedOutputs()
    {
        var profile = new NativeMediaCoreProfile
        {
            Name = "CoreVideo Pro Native Media Core",
            Renderer = "d3d11",
            MaxProgramResolution = "1920x1080",
            MaxProgramFps = 60,
            MaxParticipantFeeds = 8,
            MaxIsoRecordings = 8,
            Capabilities = ["rtmp-output"]
        };

        Assert.Null(TransportStatusFormatter.ValidateStreamDestinationCapabilities(true, false, profile));
        Assert.Equal(
            "SRT output is selected, but the native media core profile is missing srt-output.",
            TransportStatusFormatter.ValidateStreamDestinationCapabilities(false, true, profile));
        Assert.Equal(
            "HLS output is selected, but the native media core profile is missing hls-output.",
            TransportStatusFormatter.ValidateStreamDestinationCapabilities(false, false, profile, hlsEnabled: true));
    }

    [Fact]
    public void FormatStreamingFailureStatus_MapsSenderNotArmed()
    {
        var status = TransportStatusFormatter.FormatStreamingFailureStatus(
            "start",
            new InvalidOperationException("Selected stream destinations (NDI) did not arm a native output sender. Sender state idle:0."));

        Assert.StartsWith(
            "Streaming start failed: Native output sender did not start. Check Stream settings and open Health for sender diagnostics.",
            status);
        Assert.Equal("Stream sender not armed", TransportStatusFormatter.FormatOutputStatusBrief(status));
    }

    [Fact]
    public void FormatStreamingFailureStatus_ExplainsHlsOriginPutRejection()
    {
        var status = TransportStatusFormatter.FormatStreamingFailureStatus(
            "start", new InvalidOperationException("HLS output Error opening output: I/O error"));
        Assert.Contains("HLS origin refused an HTTP PUT", status);
    }

    [Fact]
    public void TryFormatStreamingStartNoSenderFailure_ReportsIdleNativeSenderForRequestedDestination()
    {
        var snapshot = new NativeMediaCoreStateSnapshot
        {
            OutputSenderSession = new NativeMediaCoreOutputSenderSession
            {
                Status = "idle",
                ActiveSenderCount = 0
            },
            OutputHealth =
            [
                new NativeMediaCoreOutputHealth
                {
                    Destination = "srt",
                    Status = "idle",
                    Message = "SRT sender idle."
                }
            ]
        };

        Assert.True(TransportStatusFormatter.TryFormatStreamingStartNoSenderFailure(snapshot, ["srt"], out var failureStatus));
        Assert.Contains("Selected stream destinations (SRT) did not arm a native output sender.", failureStatus, StringComparison.Ordinal);
        Assert.Equal("Stream sender not armed", TransportStatusFormatter.FormatOutputStatusBrief(failureStatus));
    }

    // NDI is its own output: an idle NDI sender is not a stream sender, and the stream's
    // no-sender failure names only the platforms it asked for.
    [Fact]
    public void TryFormatStreamingStartNoSenderFailure_IgnoresNdi()
    {
        var snapshot = new NativeMediaCoreStateSnapshot
        {
            OutputSenderSession = new NativeMediaCoreOutputSenderSession
            {
                Status = "idle",
                ActiveSenderCount = 1,
                Senders =
                [
                    new NativeMediaCoreOutputSender
                    {
                        SenderId = "ndi:program",
                        Destination = "ndi",
                        Status = "idle"
                    }
                ]
            }
        };

        Assert.True(TransportStatusFormatter.TryFormatStreamingStartNoSenderFailure(snapshot, ["rtmp"], out var failureStatus));
        Assert.Contains("Selected stream destinations (RTMP) did not arm a native output sender.", failureStatus, StringComparison.Ordinal);
        Assert.DoesNotContain("NDI", failureStatus, StringComparison.OrdinalIgnoreCase);

        Assert.True(TransportStatusFormatter.TryFormatStreamingStartNoSenderFailure(snapshot, ["rtmp", "ndi", "ndi-graphics"], out failureStatus));
        Assert.Contains("Selected stream destinations (RTMP) did not arm a native output sender.", failureStatus, StringComparison.Ordinal);
        Assert.DoesNotContain("NDI", failureStatus, StringComparison.OrdinalIgnoreCase);

        Assert.False(TransportStatusFormatter.TryFormatStreamingStartNoSenderFailure(snapshot, ["ndi"], out _));
    }

    [Fact]
    public void TryFormatStreamingStartNoSenderFailure_ReportsUnavailableWarningSender()
    {
        var snapshot = new NativeMediaCoreStateSnapshot
        {
            OutputSenderSession = new NativeMediaCoreOutputSenderSession
            {
                Status = "warning",
                ActiveSenderCount = 1,
                Senders =
                [
                    new NativeMediaCoreOutputSender
                    {
                        SenderId = "srt:program",
                        Destination = "srt",
                        Status = "warning",
                        LastResultCode = "srt-output-unavailable",
                        Warning = "SRT output is selected, but no SRT sender module is available in this build."
                    }
                ]
            }
        };

        Assert.True(TransportStatusFormatter.TryFormatStreamingStartNoSenderFailure(snapshot, ["srt"], out var failureStatus));
        Assert.Equal("SRT unavailable", TransportStatusFormatter.FormatOutputStatusBrief(failureStatus));
    }

    [Fact]
    public void FormatStreamingFailureStatus_RemovesRtmpSenderWrappers()
    {
        var status = TransportStatusFormatter.FormatStreamingFailureStatus(
            "start",
            new InvalidOperationException("media-core request failed: program-output failed: output sender failed during sync: RTMP sender URL must include a host and application path."));

        Assert.StartsWith(
            "Streaming start failed: RTMP output failed. Check the server URL, stream key, and network.",
            status);
        Assert.Contains("RTMP sender URL must include a host and application path.", status, StringComparison.Ordinal);
        Assert.DoesNotContain("media-core request failed", status, StringComparison.OrdinalIgnoreCase);
        Assert.DoesNotContain("program-output failed", status, StringComparison.OrdinalIgnoreCase);
        Assert.DoesNotContain("output sender failed", status, StringComparison.OrdinalIgnoreCase);
    }

    [Fact]
    public void FormatStreamingFailureStatus_RemovesRtmpSenderFailedWrapper()
    {
        var status = TransportStatusFormatter.FormatStreamingFailureStatus(
            "start",
            new InvalidOperationException("media-core sync failed: RTMP sender failed: FFmpeg exited with code 1 after ingest rejected credentials."));

        Assert.StartsWith(
            "Streaming start failed: RTMP output failed. Check the server URL, stream key, and network.",
            status);
        Assert.Contains("FFmpeg exited with code 1 after ingest rejected credentials.", status, StringComparison.Ordinal);
        Assert.DoesNotContain("media-core", status, StringComparison.OrdinalIgnoreCase);
        Assert.DoesNotContain("RTMP sender failed", status, StringComparison.OrdinalIgnoreCase);
    }

    [Fact]
    public void FormatStreamingFailureStatus_MapsProgramFrameReadiness()
    {
        var status = TransportStatusFormatter.FormatStreamingFailureStatus(
            "start",
            new InvalidOperationException("media-core sync failed: output sender failed: RTMP sender is waiting for a program frame."));

        Assert.StartsWith(
            "Streaming start failed: Program video is not ready. Put a valid source on Program before streaming.",
            status);
        Assert.Contains("RTMP sender is waiting for a program frame.", status, StringComparison.Ordinal);
    }

    [Fact]
    public void FormatStreamingFailureStatus_MapsWrappedInFlightSyncToBusyStatus()
    {
        var status = TransportStatusFormatter.FormatStreamingFailureStatus(
            "start",
            new InvalidOperationException("media-core sync in flight; skipped for backpressure"));

        Assert.StartsWith(
            "Streaming start failed: Media core is busy applying changes. Wait a moment and try Stream again.",
            status);
        Assert.DoesNotContain("media-core sync in flight", status, StringComparison.OrdinalIgnoreCase);
        Assert.DoesNotContain("backpressure", status, StringComparison.OrdinalIgnoreCase);
    }

    [Fact]
    public void FormatOutputStatusBrief_CollapsesStreamingSettingsFailure()
    {
        var fullStatus = TransportStatusFormatter.FormatStreamingFailureStatus(
            "settings",
            new InvalidOperationException("media-core sync failed: output sender failed during sync: RTMP sender exited. Connection refused"));

        Assert.Equal("Destination refused", TransportStatusFormatter.FormatOutputStatusBrief(fullStatus));
        Assert.True(TransportStatusFormatter.ShouldShowOutputStatusDetails(fullStatus));
    }

    [Fact]
    public void FormatOutputStatusBrief_CollapsesInvalidStreamingSettingsStoppedStatus()
    {
        var fullStatus = TransportStatusFormatter.FormatStreamingFailureStatus(
            "settings",
            new InvalidOperationException("Configure RTMP stream key before streaming.")) + " Streaming stopped.";

        Assert.Equal("RTMP settings missing", TransportStatusFormatter.FormatOutputStatusBrief(fullStatus));
        Assert.True(TransportStatusFormatter.ShouldShowOutputStatusDetails(fullStatus));
        Assert.Contains("Streaming stopped", fullStatus, StringComparison.Ordinal);
    }

    [Fact]
    public void FormatOutputStatusBrief_SurfacesActionableStreamingFailureAndKeepsDetailsAvailable()
    {
        var fullStatus = TransportStatusFormatter.FormatStreamingFailureStatus(
            "start",
            new InvalidOperationException("media-core sync failed: start-program-output failed. RTMP sender exited. Connection refused ffmpeg exited with code 1"));

        Assert.Equal("Destination refused", TransportStatusFormatter.FormatOutputStatusBrief(fullStatus));
        Assert.True(TransportStatusFormatter.ShouldShowOutputStatusDetails(fullStatus));
        Assert.Contains("Connection refused", fullStatus, StringComparison.Ordinal);
        Assert.DoesNotContain("media-core sync failed", fullStatus, StringComparison.OrdinalIgnoreCase);
    }

    [Fact]
    public void FormatOutputStatusBrief_SurfacesProgramReadinessFailure()
    {
        var fullStatus = TransportStatusFormatter.FormatStreamingFailureStatus(
            "start",
            new InvalidOperationException("media-core sync failed: output sender failed: RTMP sender is waiting for a program frame."));

        Assert.Equal("Program video not ready", TransportStatusFormatter.FormatOutputStatusBrief(fullStatus));
        Assert.True(TransportStatusFormatter.ShouldShowOutputStatusDetails(fullStatus));
    }

    [Fact]
    public void FormatOutputStatusBrief_SurfacesBusyMediaCoreStreamingFailure()
    {
        var fullStatus = TransportStatusFormatter.FormatStreamingFailureStatus(
            "start",
            new InvalidOperationException("media-core sync in flight; skipped for backpressure"));

        Assert.Equal("Media core busy", TransportStatusFormatter.FormatOutputStatusBrief(fullStatus));
        Assert.True(TransportStatusFormatter.ShouldShowOutputStatusDetails(fullStatus));
    }

    [Fact]
    public void FormatRecordingFailureStatus_SurfacesProgramReadinessFailure()
    {
        var fullStatus = TransportStatusFormatter.FormatRecordingFailureStatus(
            "start",
            new InvalidOperationException("media-core sync failed: output sender failed: recording is waiting for a program frame."));

        Assert.StartsWith(
            "Recording start failed: Program video is not ready. Put a valid source on Program before recording.",
            fullStatus);
        Assert.Equal("Program video not ready", TransportStatusFormatter.FormatOutputStatusBrief(fullStatus));
        Assert.DoesNotContain("media-core sync failed", fullStatus, StringComparison.OrdinalIgnoreCase);
    }

    [Fact]
    public void FormatRecordingFailureStatus_SurfacesBusyMediaCoreFailure()
    {
        var fullStatus = TransportStatusFormatter.FormatRecordingFailureStatus(
            "start",
            new InvalidOperationException("media-core sync in flight; skipped for backpressure"));

        Assert.StartsWith(
            "Recording start failed: Media core is busy applying changes. Wait a moment and try Record again.",
            fullStatus);
        Assert.Equal("Media core busy", TransportStatusFormatter.FormatOutputStatusBrief(fullStatus));
        Assert.DoesNotContain("backpressure", fullStatus, StringComparison.OrdinalIgnoreCase);
    }

    [Fact]
    public void FormatRecordingFailureStatus_SurfacesTargetFailures()
    {
        var fullStatus = TransportStatusFormatter.FormatRecordingFailureStatus(
            "start",
            new IOException("media-core request failed: target folder path is not writable or disk is full."));

        Assert.StartsWith(
            "Recording start failed: Recording target is not ready. Check the folder path and disk space.",
            fullStatus);
        Assert.Equal("Recording target not ready", TransportStatusFormatter.FormatOutputStatusBrief(fullStatus));
        Assert.Contains("disk is full", fullStatus, StringComparison.OrdinalIgnoreCase);
    }

    [Fact]
    public void FormatStreamingFailureStatus_SurfacesNativeMediaCoreFailures()
    {
        var fullStatus = TransportStatusFormatter.FormatStreamingFailureStatus(
            "start",
            new InvalidOperationException("media-core request failed: native media core process exited while applying start-program-output."));

        Assert.StartsWith(
            "Streaming start failed: Media core failed while starting stream. Open Details for the native error.",
            fullStatus);
        Assert.Equal("Native core exited", TransportStatusFormatter.FormatOutputStatusBrief(fullStatus));
        Assert.True(TransportStatusFormatter.ShouldShowOutputStatusDetails(fullStatus));
        Assert.Contains("native media core process exited", fullStatus, StringComparison.OrdinalIgnoreCase);
        Assert.DoesNotContain("media-core request failed", fullStatus, StringComparison.OrdinalIgnoreCase);
    }

    [Fact]
    public void FormatOutputStatusBrief_SurfacesNativeMediaCorePipeFailures()
    {
        var fullStatus = TransportStatusFormatter.FormatStreamingFailureStatus(
            "start",
            new IOException("media-core request failed: JSON-RPC broken pipe while applying start-program-output."));

        Assert.Equal("Native core pipe failed", TransportStatusFormatter.FormatOutputStatusBrief(fullStatus));
        Assert.True(TransportStatusFormatter.ShouldShowOutputStatusDetails(fullStatus));
        Assert.Contains("broken pipe", fullStatus, StringComparison.OrdinalIgnoreCase);
        Assert.DoesNotContain("media-core request failed", fullStatus, StringComparison.OrdinalIgnoreCase);
    }

    [Fact]
    public void FormatOutputStatusBrief_DoesNotShowDetailsForShortIdleStatus()
    {
        Assert.Equal("Outputs idle", TransportStatusFormatter.FormatOutputStatusBrief("Outputs idle"));
        Assert.False(TransportStatusFormatter.ShouldShowOutputStatusDetails("Outputs idle"));
    }

    [Theory]
    [InlineData("RTMP output failed: FFmpeg exited with code 1.", "RTMP output failed")]
    [InlineData("RTMP output warning: RTMP sender is retrying after connection refused.", "Stream warning")]
    [InlineData("Output warning: RTMP sender needs a configured RTMP/RTMPS server URL and stream key.", "RTMP output warning")]
    [InlineData("Output failed: FFmpeg stdin write failed; the RTMP process stopped or rejected frames.", "RTMP output failed")]
    public void FormatOutputStatusBrief_CollapsesStreamOutputHealthStatus(string status, string expected)
    {
        Assert.Equal(expected, TransportStatusFormatter.FormatOutputStatusBrief(status));
        Assert.True(TransportStatusFormatter.ShouldShowOutputStatusDetails(status));
    }

    [Theory]
    [InlineData(true, false)]
    [InlineData(false, false)]
    public void ResolveStreamingStateAfterFailedRetry_NeverRearmsOutput(bool requestedStarting, bool expectedStreaming)
    {
        Assert.Equal(expectedStreaming, TransportStatusFormatter.ResolveStreamingStateAfterFailedRetry(requestedStarting));
    }

    [Theory]
    [InlineData(true, "Streaming start failed: Media core is busy applying changes. Wait a moment and try Stream again.", "Media core busy")]
    [InlineData(false, "Streaming stop failed: Media core is busy applying changes. Wait a moment and try Stream again.", "Stream stop failed")]
    public void FormatStreamSyncRetryExhaustedStatus_ShowsActionableBusyState(
        bool requestedStarting,
        string expectedStatus,
        string expectedBrief)
    {
        var status = TransportStatusFormatter.FormatStreamSyncRetryExhaustedStatus(requestedStarting);

        Assert.Equal(expectedStatus, status);
        Assert.Equal(expectedBrief, TransportStatusFormatter.FormatOutputStatusBrief(status));
        Assert.True(TransportStatusFormatter.ShouldShowOutputStatusDetails(status));
    }

    [Theory]
    [InlineData(true, false)]
    [InlineData(false, true)]
    public void ResolveRecordingStateAfterFailedRetry_RollsBackRequestedState(bool requestedStarting, bool expectedRecording)
    {
        Assert.Equal(expectedRecording, TransportStatusFormatter.ResolveRecordingStateAfterFailedRetry(requestedStarting));
    }

    [Theory]
    [InlineData(true, "Recording start failed: Media core is busy applying changes. Wait a moment and try Record again.", "Media core busy")]
    [InlineData(false, "Recording stop failed: Media core is busy applying changes. Wait a moment and try Record again.", "Recording stop failed")]
    public void FormatRecordingSyncRetryExhaustedStatus_ShowsActionableBusyState(
        bool requestedStarting,
        string expectedStatus,
        string expectedBrief)
    {
        var status = TransportStatusFormatter.FormatRecordingSyncRetryExhaustedStatus(requestedStarting);

        Assert.Equal(expectedStatus, status);
        Assert.Equal(expectedBrief, TransportStatusFormatter.FormatOutputStatusBrief(status));
        Assert.True(TransportStatusFormatter.ShouldShowOutputStatusDetails(status));
    }

    [Fact]
    public void TryFormatStreamingStartHealthFailure_IgnoresNdiUnavailableSessionWarning()
    {
        const string ndiWarning = "NDI output is selected, but no NDI sender module is available in this build.";
        var snapshot = new NativeMediaCoreStateSnapshot
        {
            OutputSenderSession = new NativeMediaCoreOutputSenderSession
            {
                Status = "warning",
                Warnings = [ndiWarning],
                Senders =
                [
                    new NativeMediaCoreOutputSender { SenderId = "ndi:program", Destination = "ndi", Status = "warning", Warning = ndiWarning }
                ]
            }
        };

        Assert.False(TransportStatusFormatter.TryFormatStreamingStartHealthFailure(snapshot, out _));

        var withRealWarning = new NativeMediaCoreStateSnapshot
        {
            OutputSenderSession = new NativeMediaCoreOutputSenderSession
            {
                Status = "warning",
                Warnings = [ndiWarning, "Stream key rejected."],
                Senders = snapshot.OutputSenderSession.Senders
            }
        };
        Assert.True(TransportStatusFormatter.TryFormatStreamingStartHealthFailure(withRealWarning, out var failureStatus));
        Assert.Contains("Stream key rejected.", failureStatus, StringComparison.Ordinal);
        Assert.DoesNotContain("NDI", failureStatus, StringComparison.Ordinal);
    }

    [Fact]
    public void TryFormatStreamingStartNoSenderFailure_SenderStateCountsStreamSendersOnly()
    {
        var snapshot = new NativeMediaCoreStateSnapshot
        {
            OutputSenderSession = new NativeMediaCoreOutputSenderSession
            {
                Status = "idle",
                ActiveSenderCount = 2,
                Senders =
                [
                    new NativeMediaCoreOutputSender { SenderId = "ndi", Destination = "ndi", Status = "live" },
                    new NativeMediaCoreOutputSender { SenderId = "ndi-graphics", Destination = "ndi-graphics", Status = "live" }
                ]
            }
        };

        Assert.True(TransportStatusFormatter.TryFormatStreamingStartNoSenderFailure(snapshot, ["rtmp"], out var failureStatus));
        Assert.Contains("Sender state idle:0.", failureStatus, StringComparison.Ordinal);
    }

    [Fact]
    public void TryFormatStreamingStartHealthFailure_MapsNativeOutputWarningsToStartFailure()
    {
        var snapshot = new NativeMediaCoreStateSnapshot
        {
            OutputHealth =
            [
                new NativeMediaCoreOutputHealth
                {
                    Destination = "rtmp",
                    Status = "warning",
                    Message = "RTMP sender requires FFmpeg runtime on this machine (ffmpeg.exe was not found)."
                }
            ]
        };

        Assert.True(TransportStatusFormatter.TryFormatStreamingStartHealthFailure(snapshot, out var failureStatus));
        Assert.StartsWith(
            "Streaming start failed: FFmpeg is not ready. Choose the FFmpeg bin folder in Settings > FFmpeg.",
            failureStatus);
        Assert.Equal("FFmpeg not ready", TransportStatusFormatter.FormatOutputStatusBrief(failureStatus));
    }

    [Fact]
    public void TryFormatStreamingStartHealthFailure_UsesSenderResultAndRuntimeDetail()
    {
        var snapshot = new NativeMediaCoreStateSnapshot
        {
            OutputSenderSession = new NativeMediaCoreOutputSenderSession
            {
                Status = "warning",
                ActiveSenderCount = 1,
                Senders =
                [
                    new NativeMediaCoreOutputSender
                    {
                        SenderId = "srt:program",
                        Destination = "srt",
                        Status = "warning",
                        LastResultCode = "srt-output-unavailable",
                        RuntimeDetail = "SRT sender module runtime-missing on this machine."
                    }
                ]
            }
        };

        Assert.True(TransportStatusFormatter.TryFormatStreamingStartHealthFailure(snapshot, out var failureStatus));
        Assert.StartsWith(
            "Streaming start failed: SRT output is not available in this build.",
            failureStatus);
        Assert.Contains("srt-output-unavailable", failureStatus, StringComparison.OrdinalIgnoreCase);
        Assert.Contains("runtime-missing", failureStatus, StringComparison.OrdinalIgnoreCase);
        Assert.Equal("SRT unavailable", TransportStatusFormatter.FormatOutputStatusBrief(failureStatus));
    }

    [Fact]
    public void TryFormatStreamingStartHealthFailure_PrefersSenderDetailOverGenericOutputHealth()
    {
        var snapshot = new NativeMediaCoreStateSnapshot
        {
            OutputHealth =
            [
                new NativeMediaCoreOutputHealth
                {
                    Destination = "srt",
                    Status = "warning",
                    Message = "SRT sender warning."
                }
            ],
            OutputSenderSession = new NativeMediaCoreOutputSenderSession
            {
                Status = "warning",
                ActiveSenderCount = 1,
                Senders =
                [
                    new NativeMediaCoreOutputSender
                    {
                        SenderId = "srt:program",
                        Destination = "srt",
                        Status = "warning",
                        LastResultCode = "srt-output-unavailable",
                        RuntimeDetail = "SRT sender module runtime-missing on this machine."
                    }
                ]
            }
        };

        Assert.True(TransportStatusFormatter.TryFormatStreamingStartHealthFailure(snapshot, out var failureStatus));
        Assert.StartsWith(
            "Streaming start failed: SRT output is not available in this build.",
            failureStatus);
        Assert.DoesNotContain("SRT sender warning.", failureStatus, StringComparison.Ordinal);
        Assert.Contains("runtime-missing", failureStatus, StringComparison.OrdinalIgnoreCase);
    }

    [Fact]
    public void TryFormatRecordingStartHealthFailure_MapsNativeOutputWarningsToStartFailure()
    {
        var snapshot = new NativeMediaCoreStateSnapshot
        {
            OutputHealth =
            [
                new NativeMediaCoreOutputHealth
                {
                    Destination = "recording",
                    Status = "failed",
                    Message = "Recording target folder path is not writable."
                }
            ]
        };

        Assert.True(TransportStatusFormatter.TryFormatRecordingStartHealthFailure(snapshot, out var failureStatus));
        Assert.StartsWith(
            "Recording start failed: Recording target is not ready. Check the folder path and disk space.",
            failureStatus);
        Assert.Equal("Recording target not ready", TransportStatusFormatter.FormatOutputStatusBrief(failureStatus));
    }

    [Fact]
    public void TryFormatRecordingStartHealthFailure_MapsRecordingSessionError()
    {
        var snapshot = new NativeMediaCoreStateSnapshot
        {
            Recording = new NativeMediaCoreRecordingSession
            {
                SessionId = "session-1",
                Active = true,
                Status = "failed",
                WriterStatus = "failed",
                TargetFolder = @"C:\recordings",
                FilenamePrefix = "show",
                Format = "mkv",
                Quality = "high",
                ProgramPath = @"C:\recordings\show.mkv",
                Error = "Native media core process exited while starting recording."
            }
        };

        Assert.True(TransportStatusFormatter.TryFormatRecordingStartHealthFailure(snapshot, out var failureStatus));
        Assert.StartsWith(
            "Recording start failed: Media core failed while starting recording. Open Details for the native error.",
            failureStatus);
        Assert.Equal("Native core exited", TransportStatusFormatter.FormatOutputStatusBrief(failureStatus));
    }

    [Fact]
    public void TryFormatRecordingStartHealthFailure_DoesNotCancelForSoftwareIsoCapacityNotice()
    {
        const string notice = "1 ISO source will record on the CPU software encoder, not the GPU (7 on hardware).";
        var snapshot = new NativeMediaCoreStateSnapshot
        {
            Recording = new NativeMediaCoreRecordingSession
            {
                SessionId = "capacity-notice-session",
                Active = true,
                Status = "warning",
                WriterStatus = "preparing",
                TargetFolder = @"C:\recordings",
                FilenamePrefix = "show",
                Format = "mp4",
                Quality = "high",
                ProgramPath = @"C:\recordings\show.mp4",
                Warning = notice
            },
            OutputHealth =
            [
                new NativeMediaCoreOutputHealth
                {
                    Destination = "recording",
                    Status = "warning",
                    Message = notice
                }
            ]
        };

        Assert.False(TransportStatusFormatter.TryFormatRecordingStartHealthFailure(snapshot, out var failureStatus));
        Assert.Equal(string.Empty, failureStatus);
        Assert.Equal(notice, snapshot.Recording.Warning);
        Assert.Equal(notice, snapshot.OutputHealth[0].Message);
    }

    [Fact]
    public void TryFormatStreamingStartHealthFailure_IgnoresIdleOutputSnapshot()
    {
        var snapshot = new NativeMediaCoreStateSnapshot
        {
            OutputHealth =
            [
                new NativeMediaCoreOutputHealth
                {
                    Destination = "rtmp",
                    Status = "idle",
                    Message = "RTMP idle."
                }
            ]
        };

        Assert.False(TransportStatusFormatter.TryFormatStreamingStartHealthFailure(snapshot, out var failureStatus));
        Assert.Equal(string.Empty, failureStatus);
    }

    [Fact]
    public void TryFormatRecordingStartHealthFailure_IgnoresIdleOutputSnapshot()
    {
        var snapshot = new NativeMediaCoreStateSnapshot
        {
            OutputHealth =
            [
                new NativeMediaCoreOutputHealth
                {
                    Destination = "recording",
                    Status = "idle",
                    Message = "Recording idle."
                }
            ]
        };

        Assert.False(TransportStatusFormatter.TryFormatRecordingStartHealthFailure(snapshot, out var failureStatus));
        Assert.Equal(string.Empty, failureStatus);
    }


    [Fact]
    public void FormatAudioMonitorEngineStatus_UsesFramesAndMonitorStateWithoutMasterPercent()
    {
        var audio = new NativeMediaCoreAudioMixSession
        {
            Status = "live",
            Summary = "Program audio routed",
            MasterLevel = 87,
            MixedFrameCount = 960,
            MonitorEnabled = true,
            MonitorStatus = "playing",
            MonitorFramesPlayed = 480
        };

        var status = StudioViewModel.FormatAudioMonitorEngineStatus(audio);

        Assert.Equal("960 mixed frames - monitor 480 playback frames", status);
        Assert.DoesNotContain("% master", status, StringComparison.Ordinal);
    }

    [Fact]
    public void FormatAudioMonitorEngineStatus_ReportsMutedWithoutSyntheticMasterLevel()
    {
        var audio = new NativeMediaCoreAudioMixSession
        {
            Status = "live",
            Summary = "Program audio routed",
            MasterLevel = 72,
            MixedFrameCount = 480,
            MonitorEnabled = false,
            MonitorStatus = "muted"
        };

        var status = StudioViewModel.FormatAudioMonitorEngineStatus(audio);

        Assert.Equal("480 mixed frames - monitor muted", status);
        Assert.DoesNotContain("72", status, StringComparison.Ordinal);
    }

    [Fact]
    public void FormatAudioMonitorEngineStatus_ShowsMonBusSignalWhenMonitorIsMuted()
    {
        var audio = new NativeMediaCoreAudioMixSession
        {
            Status = "live",
            Summary = "Program audio routed",
            MixedFrameCount = 480,
            MonitorEnabled = false,
            MonitorStatus = "muted"
        };
        var capture = new NativeMediaCoreCaptureAudioSources
        {
            Status = "ready",
            Summary = "Capture audio routed",
            RoutedMonitorFrames = 480
        };

        var status = StudioViewModel.FormatAudioMonitorEngineStatus(audio, capture);

        Assert.Equal("480 mixed frames - monitor muted - MON bus has 480 frames ready", status);
    }

    [Fact]
    public void FormatAudioMonitorEngineStatus_ShowsHardwarePlaybackGap()
    {
        var audio = new NativeMediaCoreAudioMixSession
        {
            Status = "live",
            Summary = "Program audio routed",
            MixedFrameCount = 960,
            MonitorEnabled = true,
            MonitorStatus = "armed",
            MonitorFramesPlayed = 0
        };
        var capture = new NativeMediaCoreCaptureAudioSources
        {
            Status = "ready",
            Summary = "Capture audio routed",
            RoutedMonitorFrames = 960
        };

        var status = StudioViewModel.FormatAudioMonitorEngineStatus(audio, capture);

        Assert.Equal("960 mixed frames - monitor armed, waiting for audio - MON bus 960 frames, no hardware playback frames", status);
    }

    [Fact]
    public void FormatAudioMonitorEngineStatus_ShowsZeroVolumeMonitorState()
    {
        var audio = new NativeMediaCoreAudioMixSession
        {
            Status = "live",
            Summary = "Program audio routed",
            MixedFrameCount = 960,
            MonitorEnabled = true,
            MonitorStatus = "volume-zero",
            MonitorFramesPlayed = 0
        };
        var capture = new NativeMediaCoreCaptureAudioSources
        {
            Status = "ready",
            Summary = "Capture audio routed",
            RoutedMonitorFrames = 960
        };

        var status = StudioViewModel.FormatAudioMonitorEngineStatus(audio, capture);

        Assert.Equal("960 mixed frames - monitor volume at 0% - MON bus 960 frames, no hardware playback frames", status);
    }

    [Fact]
    public void FormatStudioMonitorSummary_SeparatesMissingMonBusFromOutputDevice()
    {
        var audio = new NativeMediaCoreAudioMixSession
        {
            Status = "live",
            Summary = "Program audio routed",
            MixedFrameCount = 960,
            MonitorEnabled = true,
            MonitorStatus = "armed"
        };
        var capture = new NativeMediaCoreCaptureAudioSources
        {
            Status = "ready",
            Summary = "Capture audio routed",
            RoutedMonitorFrames = 0
        };

        var status = StudioViewModel.FormatStudioMonitorSummary(audio, capture, true, "Studio Headphones");

        Assert.Equal("Monitor armed, waiting for audio - Studio Headphones - no PCM on MON bus", status);
    }

    [Fact]
    public void FormatStudioMonitorSummary_ShowsWhenPcmExistsButMonBusIsUnrouted()
    {
        var audio = new NativeMediaCoreAudioMixSession
        {
            Status = "live",
            Summary = "Program audio routed",
            MixedFrameCount = 960,
            MonitorEnabled = true,
            MonitorStatus = "armed"
        };
        var capture = new NativeMediaCoreCaptureAudioSources
        {
            Status = "ready",
            Summary = "Capture audio routed",
            CaptureFramesReceived = 960,
            RoutedMasterFrames = 960,
            RoutedMonitorFrames = 0
        };

        var status = StudioViewModel.FormatStudioMonitorSummary(audio, capture, true, "Studio Headphones");

        Assert.Equal("Monitor armed, waiting for audio - Studio Headphones - no PCM on MON bus; source PCM 960, PGM 960", status);
    }

    [Fact]
    public void FormatStudioMonitorSummary_ReportsFallbackPlaybackWhenMonBusIsUnrouted()
    {
        var audio = new NativeMediaCoreAudioMixSession
        {
            Status = "live",
            Summary = "Program audio routed",
            MixedFrameCount = 960,
            MonitorEnabled = true,
            MonitorStatus = "playing",
            MonitorFramesPlayed = 480
        };
        var capture = new NativeMediaCoreCaptureAudioSources
        {
            Status = "ready",
            Summary = "Capture audio routed",
            CaptureFramesReceived = 960,
            RoutedMasterFrames = 960,
            RoutedMonitorFrames = 0
        };

        var status = StudioViewModel.FormatStudioMonitorSummary(audio, capture, true, "Studio Headphones");

        Assert.Equal("Monitor 480 playback frames - Studio Headphones - fallback monitor mix 480 frames; no routed MON bus", status);
    }

    [Fact]
    public void FormatAudioMonitorEngineStatus_ShowsWhenPcmExistsButMonBusIsUnrouted()
    {
        var audio = new NativeMediaCoreAudioMixSession
        {
            Status = "live",
            Summary = "Program audio routed",
            MixedFrameCount = 960,
            MonitorEnabled = true,
            MonitorStatus = "armed"
        };
        var capture = new NativeMediaCoreCaptureAudioSources
        {
            Status = "ready",
            Summary = "Capture audio routed",
            CaptureFramesReceived = 960,
            RoutedMasterFrames = 960,
            RoutedMonitorFrames = 0
        };

        var status = StudioViewModel.FormatAudioMonitorEngineStatus(audio, capture);

        Assert.Equal("960 mixed frames - monitor armed, waiting for audio - no PCM on MON bus; source PCM 960, PGM 960", status);
    }

    [Fact]
    public void FormatAudioMonitorEngineStatus_ReportsFallbackPlaybackWhenMonBusIsUnrouted()
    {
        var audio = new NativeMediaCoreAudioMixSession
        {
            Status = "live",
            Summary = "Program audio routed",
            MixedFrameCount = 960,
            MonitorEnabled = true,
            MonitorStatus = "playing",
            MonitorFramesPlayed = 480
        };
        var capture = new NativeMediaCoreCaptureAudioSources
        {
            Status = "ready",
            Summary = "Capture audio routed",
            CaptureFramesReceived = 960,
            RoutedMasterFrames = 960,
            RoutedMonitorFrames = 0
        };

        var status = StudioViewModel.FormatAudioMonitorEngineStatus(audio, capture);

        Assert.Equal("960 mixed frames - monitor 480 playback frames - fallback monitor mix 480 frames; no routed MON bus", status);
    }

    [Fact]
    public void FormatAudioProofSummary_ShowsNoPcmPath()
    {
        var audio = new NativeMediaCoreAudioMixSession
        {
            Status = "idle",
            Summary = "No PCM",
            MonitorStatus = "muted"
        };
        var capture = new NativeMediaCoreCaptureAudioSources
        {
            Status = "waiting",
            Summary = "Waiting",
            SourceCount = 1,
            StreamingCount = 1,
            Sources =
            [
                new NativeMediaCoreCaptureAudioSource
                {
                    CaptureDeviceId = "local-machine-audio",
                    AudioDeviceName = "Desk Mix",
                    AudioSourceKind = "loopback",
                    Paired = true,
                    CaptureStreaming = true
                }
            ]
        };

        var status = StudioViewModel.FormatAudioProofSummary(audio, capture);

        Assert.Equal("sources 1/1 | PCM none | mix none | PGM none | MON none | monitor off | check source PCM - Desk Mix (loopback, streaming, no frames)", status);
    }

    [Fact]
    public void FormatAudioProofSummary_UsesStateWordsNotCounters()
    {
        // Spec 4.4: the transport bar shows state words; raw frame counters
        // live in the telemetry log line, not the operator UI.
        var audio = new NativeMediaCoreAudioMixSession
        {
            Status = "live",
            Summary = "Live",
            MixedFrameCount = 3672480,
            MonitorEnabled = true,
            MonitorFramesPlayed = 48960,
            MonitorStatus = "playing"
        };
        var capture = new NativeMediaCoreCaptureAudioSources
        {
            Status = "ready",
            Summary = "Ready",
            SourceCount = 1,
            StreamingCount = 1,
            CaptureFramesReceived = 18620640,
            RoutedMasterFrames = 480,
            RoutedMonitorFrames = 480
        };

        var status = StudioViewModel.FormatAudioProofSummary(audio, capture);

        Assert.Equal("sources 1/1 | PCM live | mix live | PGM live | MON live | playback live", status);
        Assert.DoesNotContain("3672480", status);
    }

    [Fact]
    public void FormatAudioProofSummary_ShowsMonitorOffWhenMonBusHasSignal()
    {
        var audio = new NativeMediaCoreAudioMixSession
        {
            Status = "live",
            Summary = "Program audio routed",
            MixedFrameCount = 960,
            MonitorEnabled = false,
            MonitorStatus = "muted"
        };
        var capture = new NativeMediaCoreCaptureAudioSources
        {
            Status = "ready",
            Summary = "Capture audio routed",
            SourceCount = 1,
            StreamingCount = 1,
            CaptureFramesReceived = 960,
            RoutedMasterFrames = 960,
            RoutedMonitorFrames = 960,
            Sources =
            [
                new NativeMediaCoreCaptureAudioSource
                {
                    CaptureDeviceId = "local-machine-audio",
                    AudioDeviceName = "Desk Mix",
                    AudioSourceKind = "wasapi-loopback",
                    Paired = true,
                    CaptureStreaming = true,
                    CaptureFramesReceived = 960
                }
            ]
        };

        var status = StudioViewModel.FormatAudioProofSummary(audio, capture);

        Assert.Equal("sources 1/1 | PCM live | mix live | PGM live | MON live | monitor off - Desk Mix (wasapi-loopback, live)", status);
    }

    [Fact]
    public void FormatAudioProofSummary_ShowsMonitorPlaybackGap()
    {
        var audio = new NativeMediaCoreAudioMixSession
        {
            Status = "live",
            Summary = "Program audio routed",
            MixedFrameCount = 960,
            MonitorEnabled = true,
            MonitorStatus = "armed"
        };
        var capture = new NativeMediaCoreCaptureAudioSources
        {
            Status = "ready",
            Summary = "Capture audio routed",
            SourceCount = 1,
            StreamingCount = 1,
            CaptureFramesReceived = 960,
            RoutedMasterFrames = 960,
            RoutedMonitorFrames = 960,
            Sources =
            [
                new NativeMediaCoreCaptureAudioSource
                {
                    CaptureDeviceId = "local-machine-audio",
                    AudioDeviceName = "Desk Mix",
                    AudioSourceKind = "wasapi-loopback",
                    Paired = true,
                    CaptureStreaming = true,
                    CaptureFramesReceived = 960
                }
            ]
        };

        var status = StudioViewModel.FormatAudioProofSummary(audio, capture);

        Assert.Equal("sources 1/1 | PCM live | mix live | PGM live | MON live | playback none (armed, waiting for audio) | check monitor output - Desk Mix (wasapi-loopback, live)", status);
    }

    [Fact]
    public void FormatCaptureAudioSourceStatus_ShortensPacketlessLoopbackWarning()
    {
        var status = StudioViewModel.FormatCaptureAudioSourceStatus(new NativeMediaCoreCaptureAudioSource
        {
            CaptureDeviceId = "local-machine-audio",
            SourceId = "local-machine-audio",
            AudioDeviceName = "Game (TC-HELICON GoXLR)",
            AudioSourceKind = "wasapi-loopback",
            Paired = true,
            CaptureStreaming = true,
            EmptyPacketPolls = 12,
            CaptureSampleRate = 48000,
            CaptureChannels = 2,
            EndpointName = "Game (TC-HELICON GoXLR)",
            LastError = "GetNextPacketSize hr=0x88890004",
            Warning = "WASAPI capture is open on 'Game (TC-HELICON GoXLR)' ({0.0.0.00000000}.{e05ed7eb-60cc-4d05-82f9-341ed8b4e6b4}) but the endpoint has not produced loopback packets."
        });

        Assert.Equal(
            "Game (TC-HELICON GoXLR) (wasapi-loopback) -> local-machine-audio: loopback idle - play audio through this output or choose an input, 0 frames, 12 silent polls 48000 Hz/2 ch via Game (TC-HELICON GoXLR), GetNextPacketSize hr=0x88890004, issue: no loopback packets from selected output; play audio through that output or choose another source",
            status);
    }

    [Fact]
    public void FormatCaptureAudioSourceWarningForOperator_TruncatesUnexpectedWarnings()
    {
        var warning = new string('x', 180);

        var formatted = StudioViewModel.FormatCaptureAudioSourceWarningForOperator(warning);

        Assert.Equal(140, formatted.Length);
        Assert.EndsWith("...", formatted);
    }

    [Fact]
    public void FormatCaptureAudioSourceStatus_ShowsQueuedAndUnderrunEvidence()
    {
        var status = StudioViewModel.FormatCaptureAudioSourceStatus(new NativeMediaCoreCaptureAudioSource
        {
            CaptureDeviceId = "local-machine-audio",
            SourceId = "local-machine-audio",
            AudioDeviceName = "Desk Mix",
            AudioSourceKind = "wasapi-loopback",
            Paired = true,
            CaptureStreaming = true,
            CaptureFramesReceived = 960,
            CaptureFramesRendered = 480,
            CaptureQueuedFrames = 480,
            CaptureUnderrunCount = 2,
            CaptureSampleRate = 48000,
            CaptureChannels = 2,
            PeakDbfs = -12,
            RmsDbfs = -18,
            SignalPresent = true,
            EndpointName = "Speakers"
        });

        Assert.Equal(
            "Desk Mix (wasapi-loopback) -> local-machine-audio: streaming, 960 frames, rendered 480, queued 480, underruns 2, peak -12.0 dBFS, rms -18.0 dBFS 48000 Hz/2 ch via Speakers",
            status);
    }

    [Fact]
    public void FormatCaptureAudioSourceStatus_ShowsCaptureTimingEvidence()
    {
        var status = StudioViewModel.FormatCaptureAudioSourceStatus(new NativeMediaCoreCaptureAudioSource
        {
            CaptureDeviceId = "local-machine-audio",
            SourceId = "local-machine-audio",
            AudioDeviceName = "Desk Mix",
            AudioSourceKind = "wasapi-loopback",
            Paired = true,
            CaptureStreaming = true,
            CaptureFramesReceived = 960,
            CaptureStartedAtMs = 1000,
            CaptureLastFrameAtMs = 2450,
            CaptureLastFrameAgeMs = 38,
            CaptureStoppedAtMs = 3200,
            CaptureSampleRate = 48000,
            CaptureChannels = 2,
            PeakDbfs = -12,
            RmsDbfs = -18,
            SignalPresent = true,
            EndpointName = "Speakers"
        });

        Assert.Equal(
            "Desk Mix (wasapi-loopback) -> local-machine-audio: streaming, 960 frames, started 1000ms, last PCM 2450ms, age 38ms, stopped 3200ms, peak -12.0 dBFS, rms -18.0 dBFS 48000 Hz/2 ch via Speakers",
            status);
    }

    [Fact]
    public void BuildCaptureAudioSourceTelemetry_IncludesFreshnessAndQueueEvidence()
    {
        var method = typeof(StudioViewModel).GetMethod(
            "BuildCaptureAudioSourceTelemetry",
            System.Reflection.BindingFlags.NonPublic | System.Reflection.BindingFlags.Static);
        Assert.NotNull(method);

        var telemetry = Assert.IsType<string>(method.Invoke(null,
        [
            new NativeMediaCoreCaptureAudioSources
            {
                Status = "warning",
                Summary = "capture stale",
                SourceCount = 1,
                StreamingCount = 1,
                Sources =
                [
                    new NativeMediaCoreCaptureAudioSource
                    {
                        CaptureDeviceId = "local-machine-audio",
                        SourceId = "local-machine-audio",
                        AudioSourceKind = "wasapi-loopback",
                        Paired = true,
                        CaptureStreaming = true,
                        CaptureFramesReceived = 960,
                        CaptureFramesRendered = 480,
                        CaptureQueuedFrames = 240,
                        CaptureUnderrunCount = 2,
                        CaptureLastFrameAgeMs = 1500,
                        EmptyPacketPolls = 4,
                        SignalPresent = true,
                        PeakDbfs = -12,
                        RmsDbfs = -18,
                        CaptureSampleRate = 48000,
                        CaptureChannels = 2,
                        EndpointName = "Speakers",
                        Warning = "Audio capture PCM is stale"
                    }
                ]
            }
        ]));

        Assert.Contains("rendered=480", telemetry, StringComparison.Ordinal);
        Assert.Contains("queued=240", telemetry, StringComparison.Ordinal);
        Assert.Contains("underruns=2", telemetry, StringComparison.Ordinal);
        Assert.Contains("ageMs=1500", telemetry, StringComparison.Ordinal);
        Assert.Contains("warning=Audio capture PCM is stale", telemetry, StringComparison.Ordinal);
    }

    [Fact]
    public void FormatAudioProofSummary_ShowsMonitorPlaybackWorking()
    {
        var audio = new NativeMediaCoreAudioMixSession
        {
            Status = "live",
            Summary = "Program audio routed",
            MixedFrameCount = 960,
            MonitorEnabled = true,
            MonitorStatus = "playing",
            MonitorFramesPlayed = 480
        };
        var capture = new NativeMediaCoreCaptureAudioSources
        {
            Status = "ready",
            Summary = "Capture audio routed",
            SourceCount = 1,
            StreamingCount = 1,
            CaptureFramesReceived = 960,
            RoutedMasterFrames = 960,
            RoutedMonitorFrames = 480
        };

        var status = StudioViewModel.FormatAudioProofSummary(audio, capture);

        Assert.Equal("sources 1/1 | PCM live | mix live | PGM live | MON live | playback live", status);
    }

    [Fact]
    public void FormatAudioProofSummary_ShowsStreamAndRecordingAudioProof()
    {
        var audio = new NativeMediaCoreAudioMixSession
        {
            Status = "live",
            Summary = "Program audio routed",
            MixedFrameCount = 960,
            MonitorEnabled = true,
            MonitorStatus = "playing",
            MonitorFramesPlayed = 480
        };
        var capture = new NativeMediaCoreCaptureAudioSources
        {
            Status = "ready",
            Summary = "Capture audio routed",
            SourceCount = 1,
            StreamingCount = 1,
            CaptureFramesReceived = 960,
            RoutedMasterFrames = 960,
            RoutedMonitorFrames = 480
        };
        var senders = new NativeMediaCoreOutputSenderSession
        {
            Status = "live",
            ActiveSenderCount = 1,
            Senders =
            [
                new NativeMediaCoreOutputSender
                {
                    SenderId = "rtmp",
                    Destination = "rtmp",
                    Status = "live",
                    AudioFramesSent = 960,
                    AudioBytesSent = 7680,
                    AudioChannels = 2,
                    AudioSampleRate = 48000
                }
            ]
        };
        var recording = BuildRecordingSession(new NativeMediaCoreRecordingProof
        {
            AudioPacketsObserved = 2,
            AudioPresent = true,
            AudioSampleCount = 960,
            AudioChannels = 2,
            AudioSampleRate = 48000
        });

        var status = StudioViewModel.FormatAudioProofSummary(audio, capture, senders, recording);

        Assert.Equal("sources 1/1 | PCM live | mix live | PGM live | MON live | playback live | stream audio 960 frames @ 48000 Hz | record audio 960 samples @ 48000 Hz", status);
    }

    [Fact]
    public void FormatAudioProofSummary_FlagsStreamAndRecordingAudioGaps()
    {
        var audio = new NativeMediaCoreAudioMixSession
        {
            Status = "live",
            Summary = "Program audio routed",
            MixedFrameCount = 960,
            MonitorEnabled = true,
            MonitorStatus = "playing",
            MonitorFramesPlayed = 480
        };
        var capture = new NativeMediaCoreCaptureAudioSources
        {
            Status = "ready",
            Summary = "Capture audio routed",
            SourceCount = 1,
            StreamingCount = 1,
            CaptureFramesReceived = 960,
            RoutedMasterFrames = 960,
            RoutedMonitorFrames = 480
        };
        var senders = new NativeMediaCoreOutputSenderSession
        {
            Status = "live",
            ActiveSenderCount = 1,
            Senders =
            [
                new NativeMediaCoreOutputSender
                {
                    SenderId = "rtmp",
                    Destination = "rtmp",
                    Status = "live",
                    AudioFramesSent = 0
                }
            ]
        };
        var recording = BuildRecordingSession(new NativeMediaCoreRecordingProof
        {
            AudioPacketsObserved = 0,
            AudioPresent = false,
            AudioSampleCount = 0
        });

        var status = StudioViewModel.FormatAudioProofSummary(audio, capture, senders, recording);

        Assert.Equal("sources 1/1 | PCM live | mix live | PGM live | MON live | playback live | stream audio none | record audio none | check stream audio; check recording audio", status);
    }

    [Fact]
    public void FormatAudioProofSummary_FlagsMissingRecordingProofTelemetry()
    {
        var audio = new NativeMediaCoreAudioMixSession
        {
            Status = "live",
            Summary = "Program audio routed",
            MixedFrameCount = 960,
            MonitorEnabled = true,
            MonitorStatus = "playing",
            MonitorFramesPlayed = 480
        };
        var capture = new NativeMediaCoreCaptureAudioSources
        {
            Status = "ready",
            Summary = "Capture audio routed",
            SourceCount = 1,
            StreamingCount = 1,
            CaptureFramesReceived = 960,
            RoutedMasterFrames = 960,
            RoutedMonitorFrames = 480
        };
        var recording = BuildRecordingSession(null);

        var status = StudioViewModel.FormatAudioProofSummary(audio, capture, recording: recording);

        Assert.Equal("sources 1/1 | PCM live | mix live | PGM live | MON live | playback live | record proof missing | check recording proof", status);
    }

    [Fact]
    public void BuildAudioMeterSourceSummary_LabelsCaptureSourceDrivingMeters()
    {
        var audio = new NativeMediaCoreAudioMixSession
        {
            Status = "live",
            Summary = "Program audio routed",
            MixedFrameCount = 960,
            Participants =
            [
                new NativeMediaCoreParticipantAudioChannel
                {
                    ParticipantId = "local-machine-audio",
                    InputLevel = 72,
                    OutputLevel = 64,
                    GainDb = 0,
                    RmsDbfs = -18.2,
                    PeakDbfs = -7.4,
                    Status = "balanced"
                }
            ]
        };
        var capture = new NativeMediaCoreCaptureAudioSources
        {
            Status = "ready",
            Summary = "Capture audio routed",
            SourceCount = 1,
            StreamingCount = 1,
            CaptureFramesReceived = 960,
            Sources =
            [
                new NativeMediaCoreCaptureAudioSource
                {
                    CaptureDeviceId = "local-machine-audio",
                    SourceId = "local-machine-audio",
                    AudioDeviceName = "Desk Mix",
                    AudioSourceKind = "wasapi-loopback",
                    Paired = true,
                    CaptureStreaming = true,
                    CaptureFramesReceived = 960
                }
            ]
        };

        var status = StudioViewModel.BuildAudioMeterSourceSummary(audio, capture);

        Assert.Equal("Meters: Desk Mix [loopback] 64% peak -7.4 dBFS; monitor listens to MON bus.", status);
    }

    [Fact]
    public void FormatAudioProofSummary_ShowsProgramRoutingGap()
    {
        var audio = new NativeMediaCoreAudioMixSession
        {
            Status = "live",
            Summary = "PCM received",
            MixedFrameCount = 960,
            MonitorEnabled = true,
            MonitorStatus = "armed"
        };
        var capture = new NativeMediaCoreCaptureAudioSources
        {
            Status = "ready",
            Summary = "Capture audio ready",
            SourceCount = 1,
            StreamingCount = 1,
            CaptureFramesReceived = 960,
            RoutedMasterFrames = 0,
            RoutedMonitorFrames = 0
        };

        var status = StudioViewModel.FormatAudioProofSummary(audio, capture);

        Assert.Equal("sources 1/1 | PCM live | mix live | PGM none | MON none | playback none (armed, waiting for audio) | route source to PGM", status);
    }

    [Fact]
    public void FormatAudioProofSummary_ShowsMonitorRoutingGap()
    {
        var audio = new NativeMediaCoreAudioMixSession
        {
            Status = "live",
            Summary = "Program audio routed",
            MixedFrameCount = 960,
            MonitorEnabled = true,
            MonitorStatus = "armed"
        };
        var capture = new NativeMediaCoreCaptureAudioSources
        {
            Status = "ready",
            Summary = "Capture audio ready",
            SourceCount = 1,
            StreamingCount = 1,
            CaptureFramesReceived = 960,
            RoutedMasterFrames = 960,
            RoutedMonitorFrames = 0
        };

        var status = StudioViewModel.FormatAudioProofSummary(audio, capture);

        Assert.Equal("sources 1/1 | PCM live | mix live | PGM live | MON none | playback none (armed, waiting for audio) | route source to MON", status);
    }

    [Fact]
    public void FormatAudioProofSummary_DoesNotReportMonitorRoutingGapWhenFallbackPlaybackWorks()
    {
        var audio = new NativeMediaCoreAudioMixSession
        {
            Status = "live",
            Summary = "Program audio routed",
            MixedFrameCount = 960,
            MonitorEnabled = true,
            MonitorStatus = "playing",
            MonitorFramesPlayed = 480
        };
        var capture = new NativeMediaCoreCaptureAudioSources
        {
            Status = "ready",
            Summary = "Capture audio ready",
            SourceCount = 1,
            StreamingCount = 1,
            CaptureFramesReceived = 960,
            RoutedMasterFrames = 960,
            RoutedMonitorFrames = 0
        };

        var status = StudioViewModel.FormatAudioProofSummary(audio, capture);

        Assert.Equal("sources 1/1 | PCM live | mix live | PGM live | MON none | playback live", status);
    }

    [Fact]
    public void FormatAudioProofSummary_ShowsFallbackMonitorFramesSeparatelyFromRoutedMon()
    {
        var audio = new NativeMediaCoreAudioMixSession
        {
            Status = "live",
            Summary = "Program mix balanced",
            MixedFrameCount = 960,
            MonitorEnabled = true,
            MonitorStatus = "playing",
            MonitorFramesPlayed = 480
        };
        var capture = new NativeMediaCoreCaptureAudioSources
        {
            Status = "ready",
            Summary = "Capture audio ready",
            SourceCount = 1,
            StreamingCount = 1,
            CaptureFramesReceived = 960,
            RoutedMasterFrames = 960,
            RoutedMonitorFrames = 0,
            FallbackMonitorFrames = 480,
            MonitorFramesPlayed = 480
        };

        var status = StudioViewModel.FormatAudioProofSummary(audio, capture);

        Assert.Equal("sources 1/1 | PCM live | mix live | PGM live | MON fallback | playback live", status);
    }

    [Fact]
    public void BuildWaitingForPcmAudioMixChannel_ClearsStaleMeterSignalButPreservesOperatorControls()
    {
        var prior = new ParticipantAudioMix
        {
            ParticipantId = "local-machine-audio",
            OutputLevel = 74,
            GainDb = 2,
            ManualGainDb = 3.5,
            Pan = -0.25,
            Solo = true,
            NoiseSuppression = true,
            Muted = true,
            Status = "native-pcm",
            Lufs = -18.2,
            TruePeakDb = -4.5,
            PluginInserts = ["Compressor"]
        };

        var waiting = StudioViewModel.BuildWaitingForPcmAudioMixChannel("local-machine-audio", prior);

        Assert.Equal("local-machine-audio", waiting.ParticipantId);
        Assert.Equal(0, waiting.OutputLevel);
        Assert.Equal(0, waiting.GainDb);
        Assert.Equal(-120, waiting.Lufs);
        Assert.Equal(-120, waiting.TruePeakDb);
        Assert.Equal("waiting-for-pcm", waiting.Status);
        Assert.Equal(3.5, waiting.ManualGainDb);
        Assert.Equal(-0.25, waiting.Pan);
        Assert.True(waiting.Solo);
        Assert.True(waiting.NoiseSuppression);
        Assert.True(waiting.Muted);
        Assert.Equal(["Compressor"], waiting.PluginInserts);
    }

    [Fact]
    public void IsLocalAudioSourceConfigured_RejectsEnabledSourceWithoutSelectedDevice()
    {
        var configured = StudioViewModel.IsLocalAudioSourceConfigured(
            localAudioSourceEnabled: true,
            selectedLocalAudioCaptureDeviceId: "",
            audioCaptureDevices:
            [
                AudioDevice("loopback-1")
            ]);

        Assert.False(configured);
    }

    [Fact]
    public void IsLocalAudioSourceConfigured_RejectsStaleSelectedDevice()
    {
        var configured = StudioViewModel.IsLocalAudioSourceConfigured(
            localAudioSourceEnabled: true,
            selectedLocalAudioCaptureDeviceId: "missing",
            audioCaptureDevices:
            [
                AudioDevice("loopback-1")
            ]);

        Assert.False(configured);
    }

    [Fact]
    public void IsLocalAudioSourceConfigured_AcceptsEnabledDiscoveredDevice()
    {
        var configured = StudioViewModel.IsLocalAudioSourceConfigured(
            localAudioSourceEnabled: true,
            selectedLocalAudioCaptureDeviceId: "loopback-1",
            audioCaptureDevices:
            [
                AudioDevice("loopback-1")
            ]);

        Assert.True(configured);
    }

    [Fact]
    public void IsLocalAudioSourceConfigured_AcceptsSavedDefaultRenderLoopbackBeforeDiscovery()
    {
        var configured = StudioViewModel.IsLocalAudioSourceConfigured(
            localAudioSourceEnabled: true,
            selectedLocalAudioCaptureDeviceId: "default-render-loopback",
            audioCaptureDevices: []);

        Assert.True(configured);
    }

    [Fact]
    public void ResolveLocalAudioSourceDeviceId_PrefersDefaultLoopbackWhenSelectionIsEmpty()
    {
        var selected = StudioViewModel.ResolveLocalAudioSourceDeviceId(
            selectedDeviceId: "",
            [
                AudioDevice("mic-1", "wasapi-input", "Studio Mic", isDefault: true),
                AudioDevice("loopback-1", "wasapi-loopback", "Speakers"),
                AudioDevice("loopback-2", "wasapi-loopback", "Headphones", isDefault: true)
            ]);

        Assert.Equal("loopback-2", selected);
    }

    [Fact]
    public void ResolveLocalAudioSourceDeviceId_PreservesExplicitMicSelection()
    {
        var selected = StudioViewModel.ResolveLocalAudioSourceDeviceId(
            selectedDeviceId: "mic-1",
            [
                AudioDevice("mic-1", "wasapi-input", "Studio Mic"),
                AudioDevice("loopback-1", "wasapi-loopback", "Speakers")
            ]);

        Assert.Equal("mic-1", selected);
    }

    [Fact]
    public void ResolveLocalAudioSourceDeviceId_PreservesExplicitNonDefaultLoopback()
    {
        var selected = StudioViewModel.ResolveLocalAudioSourceDeviceId(
            selectedDeviceId: "chat",
            [
                AudioDevice("chat", "wasapi-loopback", "Chat"),
                AudioDevice("system", "wasapi-loopback", "System", isDefault: true)
            ]);

        Assert.Equal("chat", selected);
    }

    [Fact]
    public void ResolveAudioMonitorDeviceId_SelectsFirstAvailableRenderDevice()
    {
        var selected = StudioViewModel.ResolveAudioMonitorDeviceId(
            selectedDeviceId: "missing",
            [
                new AudioRenderDevice { Id = "render-2", NativeDeviceId = "native-render-2", Name = "Headphones B" },
                new AudioRenderDevice { Id = "render-1", NativeDeviceId = "native-render-1", Name = "Headphones A" }
            ]);

        Assert.Equal("render-1", selected);
    }

    [Fact]
    public void ResolveLocalAudioRoutingSourceLabel_UsesSelectedDeviceName()
    {
        var label = StudioViewModel.ResolveLocalAudioRoutingSourceLabel("Speakers (Realtek WASAPI loopback)");

        Assert.Equal("Local machine audio - Speakers (Realtek WASAPI loopback)", label);
    }

    [Fact]
    public void ResolveLocalAudioRoutingSourceLabel_ShowsMissingSelection()
    {
        var label = StudioViewModel.ResolveLocalAudioRoutingSourceLabel("");

        Assert.Equal("Local machine audio - No local audio input selected", label);
    }

    [Fact]
    public void FormatLocalAudioSourceStatus_WaitsForNativeEvidenceWhenSourceIsMissing()
    {
        var status = StudioViewModel.FormatLocalAudioSourceStatus(
            "loopback-game",
            "Game audio loopback",
            new NativeMediaCoreCaptureAudioSources
            {
                Status = "ready",
                Summary = "No local machine audio source yet."
            });

        Assert.Equal("Local source waiting for native PCM evidence - Game audio loopback", status);
    }

    [Fact]
    public void FormatLocalAudioSourceStatus_ShowsOpenStreamWithoutPcmFrames()
    {
        var status = StudioViewModel.FormatLocalAudioSourceStatus(
            "loopback-game",
            "Game audio loopback",
            new NativeMediaCoreCaptureAudioSources
            {
                Status = "warning",
                Summary = "1 source streaming, 0 PCM frames.",
                Sources =
                [
                    new NativeMediaCoreCaptureAudioSource
                    {
                        CaptureDeviceId = "local-machine-audio",
                        AudioDeviceId = "loopback-game",
                        AudioDeviceName = "Game audio loopback",
                        AudioSourceKind = "wasapi-loopback",
                        CaptureStreaming = true,
                        CaptureFramesReceived = 0,
                        EmptyPacketPolls = 7,
                        CaptureSampleRate = 48000,
                        CaptureChannels = 2,
                        EndpointName = "Game output",
                        Warning = "Audio capture stream is open but no PCM frames have arrived."
                    }
                ],
                Warnings = ["local-machine-audio: Audio capture stream is open but no PCM frames have arrived."]
            });

        Assert.Contains("Local source Game audio loopback", status, StringComparison.Ordinal);
        Assert.Contains("loopback idle", status, StringComparison.Ordinal);
        Assert.Contains("7 silent polls", status, StringComparison.Ordinal);
        Assert.Contains("no PCM frames", status, StringComparison.Ordinal);
    }

    [Fact]
    public void FormatLocalAudioSourceStatus_ShowsSilentPcmLevelEvidence()
    {
        var status = StudioViewModel.FormatLocalAudioSourceStatus(
            "loopback-game",
            "Game audio loopback",
            new NativeMediaCoreCaptureAudioSources
            {
                Status = "warning",
                Summary = "1 source streaming, silent PCM.",
                Sources =
                [
                    new NativeMediaCoreCaptureAudioSource
                    {
                        CaptureDeviceId = "local-machine-audio",
                        AudioDeviceId = "loopback-game",
                        AudioDeviceName = "Game audio loopback",
                        AudioSourceKind = "wasapi-loopback",
                        CaptureStreaming = true,
                        CaptureFramesReceived = 960,
                        CaptureSampleRate = 48000,
                        CaptureChannels = 2,
                        PeakDbfs = -120,
                        RmsDbfs = -120,
                        SignalPresent = false,
                        EndpointName = "Game output",
                        Warning = "Audio capture is receiving silent PCM frames; check the selected endpoint or play audio through it."
                    }
                ],
                Warnings = ["local-machine-audio: Audio capture is receiving silent PCM frames."]
            });

        Assert.Contains("silent PCM", status, StringComparison.Ordinal);
        Assert.Contains("peak -120.0 dBFS", status, StringComparison.Ordinal);
        Assert.Contains("silent PCM from selected source", status, StringComparison.Ordinal);
    }

    [Fact]
    public void FormatLocalAudioSourceRecommendation_NamesAlternateWhenLoopbackHasNoPackets()
    {
        var recommendation = StudioViewModel.FormatLocalAudioSourceRecommendation(
            "loopback-game",
            "Game audio loopback",
            [
                AudioDevice("loopback-game", "wasapi-loopback", "Game output"),
                AudioDevice("mic-1", "wasapi-input", "Studio Mic")
            ],
            new NativeMediaCoreCaptureAudioSources
            {
                Status = "warning",
                Summary = "1 source streaming, 0 PCM frames.",
                Sources =
                [
                    new NativeMediaCoreCaptureAudioSource
                    {
                        CaptureDeviceId = "local-machine-audio",
                        AudioDeviceId = "loopback-game",
                        AudioDeviceName = "Game audio loopback",
                        AudioSourceKind = "wasapi-loopback",
                        CaptureStreaming = true,
                        CaptureFramesReceived = 0,
                        EndpointName = "Game output"
                    }
                ]
            });

        Assert.Contains("No audio detected", recommendation, StringComparison.Ordinal);
        Assert.Contains("Play audio through Game output", recommendation, StringComparison.Ordinal);
        Assert.Contains("Try Studio Mic", recommendation, StringComparison.Ordinal);
    }

    [Fact]
    public void FormatLocalAudioSourceRecommendation_UsesPlainLanguageAndAlternateSource()
    {
        var recommendation = StudioViewModel.FormatLocalAudioSourceRecommendation(
            "loopback-game",
            "Game audio loopback",
            [
                AudioDevice("loopback-game", "wasapi-loopback", "Game output"),
                AudioDevice("loopback-chat", "wasapi-loopback", "Chat output", isDefault: true)
            ],
            new NativeMediaCoreCaptureAudioSources
            {
                Status = "warning",
                Summary = "1 source streaming, silent PCM.",
                Sources =
                [
                    new NativeMediaCoreCaptureAudioSource
                    {
                        CaptureDeviceId = "local-machine-audio",
                        AudioDeviceId = "loopback-game",
                        AudioDeviceName = "Game audio loopback",
                        AudioSourceKind = "wasapi-loopback",
                        CaptureStreaming = true,
                        CaptureFramesReceived = 960,
                        PeakDbfs = -120,
                        RmsDbfs = -120,
                        SignalPresent = false,
                        EndpointName = "Game output"
                    }
                ]
            });

        Assert.Contains("No audio signal detected from Game output", recommendation, StringComparison.Ordinal);
        Assert.Contains("Check that the device is active", recommendation, StringComparison.Ordinal);
        Assert.DoesNotContain("PCM", recommendation, StringComparison.OrdinalIgnoreCase);
        Assert.DoesNotContain("dBFS", recommendation, StringComparison.OrdinalIgnoreCase);
        Assert.Contains("Try Chat output", recommendation, StringComparison.Ordinal);
    }

    [Fact]
    public void FormatLocalAudioSourceRecommendation_ConfirmsLiveSignal()
    {
        var recommendation = StudioViewModel.FormatLocalAudioSourceRecommendation(
            "loopback-game",
            "Game audio loopback",
            [AudioDevice("loopback-game", "wasapi-loopback", "Game output")],
            new NativeMediaCoreCaptureAudioSources
            {
                Status = "ready",
                Summary = "1 source streaming, signal present.",
                Sources =
                [
                    new NativeMediaCoreCaptureAudioSource
                    {
                        CaptureDeviceId = "local-machine-audio",
                        AudioDeviceId = "loopback-game",
                        AudioDeviceName = "Game audio loopback",
                        AudioSourceKind = "wasapi-loopback",
                        CaptureStreaming = true,
                        CaptureFramesReceived = 960,
                        PeakDbfs = -18.2,
                        RmsDbfs = -24,
                        SignalPresent = true,
                        EndpointName = "Game output"
                    }
                ]
            });

        Assert.Equal(string.Empty, recommendation);
    }

    [Fact]
    public void EnsureDefaultLocalAudioRoutingSends_AddsProgramAndMonitorBeforeMatrixRowExists()
    {
        var sends = StudioViewModel.EnsureDefaultLocalAudioRoutingSends(
            [],
            localAudioConfigured: true,
            localRoutingRowExists: false);

        Assert.Collection(
            sends,
            send => Assert.Equal(("local-machine-audio", "master", 0), (send.SourceId, send.BusId, send.GainDb)),
            send => Assert.Equal(("local-machine-audio", "pgm-l", 0), (send.SourceId, send.BusId, send.GainDb)),
            send => Assert.Equal(("local-machine-audio", "pgm-r", 0), (send.SourceId, send.BusId, send.GainDb)),
            send => Assert.Equal(("local-machine-audio", "stream", 0), (send.SourceId, send.BusId, send.GainDb)),
            send => Assert.Equal(("local-machine-audio", "mon", 0), (send.SourceId, send.BusId, send.GainDb)));
    }

    [Fact]
    public void EnsureDefaultLocalAudioRoutingSends_RestoresSilentLocalRowAfterMatrixRowExists()
    {
        var sends = StudioViewModel.EnsureDefaultLocalAudioRoutingSends(
            [],
            localAudioConfigured: true,
            localRoutingRowExists: true);

        Assert.Collection(
            sends,
            send => Assert.Equal(("local-machine-audio", "master", 0), (send.SourceId, send.BusId, send.GainDb)),
            send => Assert.Equal(("local-machine-audio", "pgm-l", 0), (send.SourceId, send.BusId, send.GainDb)),
            send => Assert.Equal(("local-machine-audio", "pgm-r", 0), (send.SourceId, send.BusId, send.GainDb)),
            send => Assert.Equal(("local-machine-audio", "stream", 0), (send.SourceId, send.BusId, send.GainDb)),
            send => Assert.Equal(("local-machine-audio", "mon", 0), (send.SourceId, send.BusId, send.GainDb)));
    }

    [Fact]
    public void EnsureDefaultLocalAudioRoutingSends_CompletesMissingProgramAndMonitorRoutes()
    {
        var sends = StudioViewModel.EnsureDefaultLocalAudioRoutingSends(
            [new MediaCoreAudioRoutingSendWire("local-machine-audio", "mon", -6)],
            localAudioConfigured: true,
            localRoutingRowExists: false);

        Assert.Collection(
            sends,
            send => Assert.Equal(("local-machine-audio", "mon", -6), (send.SourceId, send.BusId, send.GainDb)),
            send => Assert.Equal(("local-machine-audio", "master", 0), (send.SourceId, send.BusId, send.GainDb)),
            send => Assert.Equal(("local-machine-audio", "pgm-l", 0), (send.SourceId, send.BusId, send.GainDb)),
            send => Assert.Equal(("local-machine-audio", "pgm-r", 0), (send.SourceId, send.BusId, send.GainDb)),
            send => Assert.Equal(("local-machine-audio", "stream", 0), (send.SourceId, send.BusId, send.GainDb)));
    }

    [Fact]
    public void EnsureDefaultLocalAudioRoutingSends_DoesNotDuplicateExistingLocalBusRoutes()
    {
        var sends = StudioViewModel.EnsureDefaultLocalAudioRoutingSends(
            [
                new MediaCoreAudioRoutingSendWire("local-machine-audio", "master", -3),
                new MediaCoreAudioRoutingSendWire("local-machine-audio", "pgm-l", -2),
                new MediaCoreAudioRoutingSendWire("local-machine-audio", "pgm-r", -2),
                new MediaCoreAudioRoutingSendWire("local-machine-audio", "stream", -1),
                new MediaCoreAudioRoutingSendWire("local-machine-audio", "mon", -6)
            ],
            localAudioConfigured: true,
            localRoutingRowExists: true);

        Assert.Collection(
            sends,
            send => Assert.Equal(("local-machine-audio", "master", -3), (send.SourceId, send.BusId, send.GainDb)),
            send => Assert.Equal(("local-machine-audio", "pgm-l", -2), (send.SourceId, send.BusId, send.GainDb)),
            send => Assert.Equal(("local-machine-audio", "pgm-r", -2), (send.SourceId, send.BusId, send.GainDb)),
            send => Assert.Equal(("local-machine-audio", "stream", -1), (send.SourceId, send.BusId, send.GainDb)),
            send => Assert.Equal(("local-machine-audio", "mon", -6), (send.SourceId, send.BusId, send.GainDb)));
    }

    [Fact]
    public void EnsureDefaultZoomAudioRoutingSends_RoutesTheMeetingMixNotIsoParticipants()
    {
        // Z1 (docs/zoom-audio-spec.md): ISO participant streams default UNROUTED
        // (routing them alongside the meeting mix summed the same voice twice at
        // ~110ms skew - the measured internal echo). The MEETING MIX carries the
        // program defaults; operator ISO overrides survive untouched.
        var sends = StudioViewModel.EnsureDefaultZoomAudioRoutingSends(
            [new MediaCoreAudioRoutingSendWire("16778240", "master", -6)],
            ["16778240", "16785408", "16778240", ""],
            ZoomAudioMode.ProgramMix);

        // The deliberate ISO route survives; no OTHER participant sends appear.
        Assert.Contains(sends, send => send.SourceId == "16778240" && send.BusId == "master" && send.GainDb == -6);
        Assert.DoesNotContain(sends, send => send.SourceId == "16785408");
        Assert.DoesNotContain(sends, send => send.SourceId == "16778240" && send.BusId != "master");

        // zoom-mix gets the full program default set.
        foreach (var busId in new[] { "master", "pgm-l", "pgm-r", "stream", "mon" })
        {
            Assert.Contains(sends, send => send.SourceId == "zoom-mix" && send.BusId == busId && send.GainDb == 0);
        }
        Assert.Equal(6, sends.Count);
    }

    [Fact]
    public void EnsureDefaultZoomAudioRoutingSends_PerGuestIsoRoutesStemsAndDropsTheMixFromProgram()
    {
        // Owner decision 2026-08-09: per-guest ISO mode routes each guest's
        // isolated stem through their own strip and REMOVES zoom-mix from the
        // program buses — summing both doubles every voice (Z1 measured the
        // internal echo at ~110ms skew).
        var sends = StudioViewModel.EnsureDefaultZoomAudioRoutingSends(
            [
                new MediaCoreAudioRoutingSendWire("zoom-mix", "master", 0),
                new MediaCoreAudioRoutingSendWire("16778240", "master", -6),  // operator's custom gain
            ],
            ["16778240", "16785408"]);

        Assert.DoesNotContain(sends, send => send.SourceId == "zoom-mix");
        // The operator's deliberate gain survives; the missing buses complete at 0.
        Assert.Contains(sends, send => send.SourceId == "16778240" && send.BusId == "master" && send.GainDb == -6);
        foreach (var busId in new[] { "pgm-l", "pgm-r", "stream", "mon" })
        {
            Assert.Contains(sends, send => send.SourceId == "16778240" && send.BusId == busId && send.GainDb == 0);
        }
        foreach (var busId in new[] { "master", "pgm-l", "pgm-r", "stream", "mon" })
        {
            Assert.Contains(sends, send => send.SourceId == "16785408" && send.BusId == busId && send.GainDb == 0);
        }
    }

    [Fact]
    public void EnsureDefaultZoomAudioRoutingSends_FlippingBackToProgramMixRestoresTheZ1Shape()
    {
        // The seeder synthesizes per sync, so flip-back = run the ProgramMix
        // branch over matrix-only sends: stems stop being generated, zoom-mix
        // completes onto every program bus.
        var matrixOnly = new List<MediaCoreAudioRoutingSendWire>();
        var sends = StudioViewModel.EnsureDefaultZoomAudioRoutingSends(
            matrixOnly, ["16778240"], ZoomAudioMode.ProgramMix);

        Assert.DoesNotContain(sends, send => send.SourceId == "16778240");
        foreach (var busId in new[] { "master", "pgm-l", "pgm-r", "stream", "mon" })
        {
            Assert.Contains(sends, send => send.SourceId == "zoom-mix" && send.BusId == busId);
        }
    }

    // #1460 owner ruling 2: share audio is ALWAYS in the Program mix while someone shares, and
    // the core's FADER LAW drops a source with no strip or sends. So the share strip's row exists
    // in every mode, even with no share Show Input and no participants.
    [Theory]
    [InlineData(ZoomAudioMode.PerGuestIso, false)]
    [InlineData(ZoomAudioMode.ProgramMix, true)]
    public void AudioRoutingMatrixAlwaysHasTheZoomShareAudioRow(ZoomAudioMode mode, bool defaultUnrouted)
    {
        var sources = new List<RoutingSource>();
        StudioViewModel.AddFixedAudioRoutingSources(sources, mode);

        var row = Assert.Single(sources, source => source.Id == "zoom-share-audio");
        Assert.Equal("Zoom screen share", row.Label);
        Assert.Equal(defaultUnrouted, row.DefaultUnrouted);
        Assert.Contains(sources, source => source.Id == "zoom-mix");
        Assert.Contains(sources, source => source.Id == "media");
    }

    [Fact]
    public void ZoomShareAudioStripAlwaysExistsOnTheMixer()
    {
        Assert.Contains("zoom-share-audio", StudioViewModel.AlwaysPresentAudioSourceIds());
        Assert.True(StudioViewModel.IsConcreteAudioMixSourceId("zoom-share-audio"));
    }

    [Fact]
    public void EnsureDefaultZoomShareAudioRoutingSends_PerGuestIsoSeedsProgramWithNoParticipants()
    {
        // Separate from the participant seeder, which returns early with an empty roster.
        var sends = StudioViewModel.EnsureDefaultZoomShareAudioRoutingSends(
            [new MediaCoreAudioRoutingSendWire("zoom-share-audio", "master", -4)],
            ZoomAudioMode.PerGuestIso,
            operatorOwnsRouting: false);

        Assert.Contains(sends, send => send.SourceId == "zoom-share-audio" && send.BusId == "master" && send.GainDb == -4);
        foreach (var busId in new[] { "pgm-l", "pgm-r", "stream", "mon" })
        {
            Assert.Contains(sends, send => send.SourceId == "zoom-share-audio" && send.BusId == busId && send.GainDb == 0);
        }
        Assert.Equal(5, sends.Count);
        Assert.Empty(StudioViewModel.EnsureDefaultZoomAudioRoutingSends([], [], ZoomAudioMode.PerGuestIso));
    }

    [Fact]
    public void EnsureDefaultZoomShareAudioRoutingSends_ProgramMixWaitsOnTheMixedAudioCheck()
    {
        // #1460: Zoom's mixed audio may already carry share audio; seeding here could double it.
        Assert.False(StudioViewModel.SeedsZoomShareAudioProgramSends(ZoomAudioMode.ProgramMix));
        Assert.True(StudioViewModel.SeedsZoomShareAudioProgramSends(ZoomAudioMode.PerGuestIso));
        var existing = new List<MediaCoreAudioRoutingSendWire> { new("zoom-mix", "master", 0) };
        Assert.Same(existing, StudioViewModel.EnsureDefaultZoomShareAudioRoutingSends(existing, ZoomAudioMode.ProgramMix, operatorOwnsRouting: false));
    }

    // #1460 review fix 2: the share strip's default Program sends are seeded only while the
    // operator has never touched the row; after that their routing stands (and persists).
    [Fact]
    public void EnsureDefaultZoomShareAudioRoutingSends_AnOperatorUnrouteSticks()
    {
        // The operator unrouted "stream": the row's sends are what the matrix now carries.
        List<MediaCoreAudioRoutingSendWire> rowSends =
        [
            new("zoom-share-audio", "master", 0), new("zoom-share-audio", "pgm-l", 0),
            new("zoom-share-audio", "pgm-r", 0), new("zoom-share-audio", "mon", 0)
        ];

        var nextSync = StudioViewModel.EnsureDefaultZoomShareAudioRoutingSends(rowSends, ZoomAudioMode.PerGuestIso, operatorOwnsRouting: true);
        Assert.DoesNotContain(nextSync, send => send.SourceId == "zoom-share-audio" && send.BusId == "stream");
        Assert.Equal(4, nextSync.Count);

        // Fully unrouted by the operator: still nothing re-seeded.
        Assert.Empty(StudioViewModel.EnsureDefaultZoomShareAudioRoutingSends([], ZoomAudioMode.PerGuestIso, operatorOwnsRouting: true));
        // A fresh show (never touched) still gets the defaults; programMix still seeds nothing.
        Assert.Equal(5, StudioViewModel.EnsureDefaultZoomShareAudioRoutingSends([], ZoomAudioMode.PerGuestIso, operatorOwnsRouting: false).Count);
        Assert.Empty(StudioViewModel.EnsureDefaultZoomShareAudioRoutingSends([], ZoomAudioMode.ProgramMix, operatorOwnsRouting: false));
    }

    [Fact]
    public void AnOperatorOwnedZoomShareRowStagesNoDefaultsOnTheMatrix()
    {
        var sources = new List<RoutingSource>();
        StudioViewModel.AddFixedAudioRoutingSources(sources, ZoomAudioMode.PerGuestIso, zoomShareAudioRoutingOwned: true);
        Assert.True(Assert.Single(sources, source => source.Id == "zoom-share-audio").DefaultUnrouted);
        Assert.True(StudioViewModel.ZoomShareAudioRowSource(ZoomAudioMode.PerGuestIso, owned: true, "x").DefaultUnrouted);
        Assert.False(StudioViewModel.ZoomShareAudioRowSource(ZoomAudioMode.PerGuestIso, owned: false, "x").DefaultUnrouted);
        Assert.True(StudioViewModel.ZoomShareAudioRowSource(ZoomAudioMode.ProgramMix, owned: false, "x").DefaultUnrouted);
    }

    [Fact]
    public void ZoomShareAudioUnrouteSurvivesARebuildAndASaveAndReload()
    {
        // Fresh show, perGuestIso: the row stages the five default Program sends.
        var matrix = new AudioRoutingMatrixViewModel();
        matrix.Build(ShareRowSources(owned: false));
        Assert.Equal(5, matrix.RowSends("zoom-share-audio")!.Count);

        // The operator unroutes stream; a rebuild (every sync path) keeps it unrouted.
        Assert.True(matrix.SetRouted("zoom-share-audio", "stream", false));
        var owned = StudioViewModel.CaptureZoomShareAudioRouting(matrix);
        Assert.NotNull(owned);
        matrix.Build(ShareRowSources(owned: true));
        Assert.DoesNotContain(matrix.RowSends("zoom-share-audio")!, send => send.BusId == "stream");

        // Save + reload through the preferences serializer, then a fresh matrix (restart).
        var json = ProductionOutputPreferencesSerializer.Serialize(new ProductionOutputPreferences { ZoomShareAudioRouting = owned });
        var reloaded = ProductionOutputPreferencesSerializer.Deserialize(json)!.ZoomShareAudioRouting;
        Assert.NotNull(reloaded);
        var restarted = new AudioRoutingMatrixViewModel();
        restarted.Build(ShareRowSources(owned: true));
        Assert.Empty(restarted.RowSends("zoom-share-audio")!);
        Assert.True(StudioViewModel.RestoreZoomShareAudioRouting(restarted, reloaded!));
        var restored = restarted.RowSends("zoom-share-audio")!;
        Assert.DoesNotContain(restored, send => send.BusId == "stream");
        Assert.Equal(["master", "mon", "pgm-l", "pgm-r"], restored.Select(send => send.BusId).Order().ToArray());

        // A never-touched show has no persisted routing.
        Assert.Null(ProductionOutputPreferencesSerializer.Deserialize(
            ProductionOutputPreferencesSerializer.Serialize(new ProductionOutputPreferences()))!.ZoomShareAudioRouting);
    }

    private static List<RoutingSource> ShareRowSources(bool owned)
    {
        var sources = new List<RoutingSource>();
        StudioViewModel.AddFixedAudioRoutingSources(sources, ZoomAudioMode.PerGuestIso, zoomShareAudioRoutingOwned: owned);
        return sources;
    }

    [Fact]
    public void EnsureDefaultZoomAudioRoutingSends_NoParticipantsLeavesSendsUntouched()
    {
        var existing = new List<MediaCoreAudioRoutingSendWire> { new("media", "master", 0) };
        var sends = StudioViewModel.EnsureDefaultZoomAudioRoutingSends(existing, []);
        Assert.Same(existing, sends);
    }

    [Fact]
    public void EnsureDefaultCaptureAudioRoutingSends_AddsProgramStreamAndMonitorRoutesForCaptureSources()
    {
        var sends = StudioViewModel.EnsureDefaultCaptureAudioRoutingSends(
            [],
            [
                new MediaCoreCaptureAudioSourceWire(
                    "uvc-01",
                    "mic-01",
                    "USB Mic",
                    0,
                    "wasapi-input",
                    @"\\\\?\\SWD#MMDEVAPI#mic-01",
                    "WASAPI",
                    false)
            ]);

        Assert.Collection(
            sends,
            send => Assert.Equal(("capture:uvc-01", "master", 0), (send.SourceId, send.BusId, send.GainDb)),
            send => Assert.Equal(("capture:uvc-01", "pgm-l", 0), (send.SourceId, send.BusId, send.GainDb)),
            send => Assert.Equal(("capture:uvc-01", "pgm-r", 0), (send.SourceId, send.BusId, send.GainDb)),
            send => Assert.Equal(("capture:uvc-01", "stream", 0), (send.SourceId, send.BusId, send.GainDb)),
            send => Assert.Equal(("capture:uvc-01", "mon", 0), (send.SourceId, send.BusId, send.GainDb)));
    }

    [Fact]
    public void EnsureDefaultCaptureAudioRoutingSends_PreservesExistingCaptureRoutesAndAddsMissingBuses()
    {
        var sends = StudioViewModel.EnsureDefaultCaptureAudioRoutingSends(
            [
                new MediaCoreAudioRoutingSendWire("capture:uvc-01", "master", -3),
                new MediaCoreAudioRoutingSendWire("local-machine-audio", "mon", -6)
            ],
            [
                new MediaCoreCaptureAudioSourceWire(
                    "uvc-01",
                    "mic-01",
                    "USB Mic",
                    0,
                    "wasapi-input",
                    @"\\\\?\\SWD#MMDEVAPI#mic-01",
                    "WASAPI",
                    false),
                new MediaCoreCaptureAudioSourceWire(
                    "local-machine-audio",
                    "loopback",
                    "System audio",
                    0,
                    "wasapi-loopback",
                    "default-render",
                    "WASAPI",
                    false)
            ]);

        Assert.Contains(sends, send => send.SourceId == "capture:uvc-01" && send.BusId == "master" && send.GainDb == -3);
        Assert.Contains(sends, send => send.SourceId == "capture:uvc-01" && send.BusId == "stream" && send.GainDb == 0);
        Assert.Contains(sends, send => send.SourceId == "capture:uvc-01" && send.BusId == "mon" && send.GainDb == 0);
        Assert.Contains(sends, send => send.SourceId == "local-machine-audio" && send.BusId == "mon" && send.GainDb == -6);
        Assert.Contains(sends, send => send.SourceId == "local-machine-audio" && send.BusId == "master" && send.GainDb == 0);
        Assert.Equal(10, sends.Count);
    }

    [Fact]
    public void EnsureDefaultMediaAudioRoutingSends_AddsProgramStreamAndMonitorRoutes()
    {
        var sends = StudioViewModel.EnsureDefaultMediaAudioRoutingSends(
            [new MediaCoreAudioRoutingSendWire("media", "mon", -6)],
            mediaAudioConfigured: true);

        Assert.Collection(
            sends,
            send => Assert.Equal(("media", "mon", -6), (send.SourceId, send.BusId, send.GainDb)),
            send => Assert.Equal(("media", "master", 0), (send.SourceId, send.BusId, send.GainDb)),
            send => Assert.Equal(("media", "pgm-l", 0), (send.SourceId, send.BusId, send.GainDb)),
            send => Assert.Equal(("media", "pgm-r", 0), (send.SourceId, send.BusId, send.GainDb)),
            send => Assert.Equal(("media", "stream", 0), (send.SourceId, send.BusId, send.GainDb)));
    }

    [Fact]
    public void EnsureDefaultMediaAudioRoutingSends_LeavesMatrixUnchangedWithoutMedia()
    {
        var existing = new MediaCoreAudioRoutingSendWire("guest-1", "master", -3);

        var sends = StudioViewModel.EnsureDefaultMediaAudioRoutingSends(
            [existing],
            mediaAudioConfigured: false);

        Assert.Equal([existing], sends);
    }

    [Theory]
    [InlineData(-1, 0)]
    [InlineData(0.625, 0.63)]
    [InlineData(2, 1)]
    [InlineData(double.NaN, 0.75)]
    public void NormalizeAudioMonitorVolume_ClampsSavedOperatorVolume(double value, double expected)
    {
        Assert.Equal(expected, StudioViewModel.NormalizeAudioMonitorVolume(value));
    }

    [Fact]
    public void IsConfiguredCaptureAudioSource_RejectsPlaceholderSources()
    {
        var source = new MediaCoreCaptureAudioSourceWire(
            "uvc-01",
            AudioDeviceId: null,
            AudioDeviceName: null,
            AudioSyncOffsetMs: 0);

        Assert.False(StudioViewModel.IsConfiguredCaptureAudioSource(source));
    }

    [Theory]
    [InlineData("uvc-01", "mic-1", null, false)]
    [InlineData("uvc-01", null, @"\\?\SWD#MMDEVAPI#mic-1", false)]
    [InlineData("uvc-01", null, null, true)]
    [InlineData("local-machine-audio", null, null, false)]
    public void IsConfiguredCaptureAudioSource_AcceptsSourcesThatCanProducePcm(
        string captureDeviceId,
        string? audioDeviceId,
        string? nativeAudioDeviceId,
        bool embedded)
    {
        var source = new MediaCoreCaptureAudioSourceWire(
            captureDeviceId,
            audioDeviceId,
            AudioDeviceName: null,
            AudioSyncOffsetMs: 0,
            NativeAudioDeviceId: nativeAudioDeviceId,
            Embedded: embedded);

        Assert.True(StudioViewModel.IsConfiguredCaptureAudioSource(source));
    }

    [Fact]
    public void ResolveCaptureAudioAssignment_PreservesExistingValidAssignment()
    {
        var capture = BuildCaptureDevice("uvc-01", "Elgato HD60", "uvc");
        var assigned = new AudioCaptureDevice
        {
            Id = "mic-01",
            NativeDeviceId = @"\\?\SWD#MMDEVAPI#mic-01",
            Name = "USB Mic"
        };
        capture.AssignedAudioDeviceId = assigned.Id;

        var resolved = StudioViewModel.ResolveCaptureAudioAssignment(
            capture,
            new Dictionary<string, AudioCaptureDevice>(StringComparer.Ordinal) { [assigned.Id] = assigned },
            [assigned]);

        Assert.Same(assigned, resolved);
    }

    [Fact]
    public void ResolveCaptureAudioAssignment_AutoSelectsAvailableEmbeddedCaptureAudio()
    {
        var capture = BuildCaptureDevice("decklink-1", "DeckLink Mini Recorder", "blackmagic");
        var embedded = new AudioCaptureDevice
        {
            Id = "embedded-decklink-1",
            NativeDeviceId = "decklink-native",
            Name = "DeckLink Mini Recorder embedded audio",
            SourceKind = "embedded-capture-audio",
            DriverName = "Blackmagic DeckLink",
            LinkedCaptureDeviceId = capture.Id,
            IsAvailable = true
        };

        var resolved = StudioViewModel.ResolveCaptureAudioAssignment(
            capture,
            new Dictionary<string, AudioCaptureDevice>(StringComparer.Ordinal),
            [embedded]);

        Assert.Same(embedded, resolved);
    }

    [Fact]
    public void ResolveCaptureAudioAssignment_IgnoresUnavailableEmbeddedCaptureAudio()
    {
        var capture = BuildCaptureDevice("decklink-1", "DeckLink Mini Recorder", "blackmagic");
        var embedded = new AudioCaptureDevice
        {
            Id = "embedded-decklink-1",
            NativeDeviceId = "decklink-native",
            Name = "DeckLink Mini Recorder embedded audio",
            SourceKind = "embedded-capture-audio",
            DriverName = "Blackmagic DeckLink",
            LinkedCaptureDeviceId = capture.Id,
            IsAvailable = false
        };

        var resolved = StudioViewModel.ResolveCaptureAudioAssignment(
            capture,
            new Dictionary<string, AudioCaptureDevice>(StringComparer.Ordinal),
            [embedded]);

        Assert.Null(resolved);
    }

    [Theory]
    [InlineData(10, 50)]
    [InlineData(350.4, 350)]
    [InlineData(350.5, 351)]
    [InlineData(9999, 2000)]
    public void NormalizeLowerThirdTimingMs_ClampsOperatorTiming(double value, int expected)
    {
        Assert.Equal(expected, StudioViewModel.NormalizeLowerThirdTimingMs(value));
    }

    [Fact]
    public void NormalizeLowerThirdTimingMs_DefaultsNonFiniteOperatorTiming()
    {
        Assert.Equal(250, StudioViewModel.NormalizeLowerThirdTimingMs(double.NaN));
        Assert.Equal(250, StudioViewModel.NormalizeLowerThirdTimingMs(double.PositiveInfinity));
        Assert.Equal(250, StudioViewModel.NormalizeLowerThirdTimingMs(double.NegativeInfinity));
    }

    [Theory]
    [InlineData(0, 250, 250)]
    [InlineData(100, 250, 150)]
    [InlineData(249, 250, 1)]
    [InlineData(250, 250, 0)]
    [InlineData(500, 250, 0)]
    [InlineData(25, 10, 25)]
    [InlineData(25, 9999, 1975)]
    public void RemainingLowerThirdPhaseDelayMs_UsesCurrentNormalizedDuration(
        long elapsedMs,
        double currentDurationMs,
        int expected)
    {
        Assert.Equal(expected, StudioViewModel.RemainingLowerThirdPhaseDelayMs(elapsedMs, currentDurationMs));
    }

    [Fact]
    public async Task RetryLowerThirdPhaseSyncAsync_WaitsForInFlightSyncBeforeStartingPhase()
    {
        var attempts = 0;

        await StudioViewModel.RetryLowerThirdPhaseSyncAsync(
            () =>
            {
                attempts++;
                return attempts < 3
                    ? Task.FromException(new MediaCoreSyncInFlightException())
                    : Task.CompletedTask;
            },
            CancellationToken.None,
            retryDelayMs: 1);

        Assert.Equal(3, attempts);
    }

    [Fact]
    public async Task RetryDeferredProductionSyncAsync_WaitsForPatchAndInFlightSync()
    {
        var patchChecks = 0;
        var syncAttempts = 0;

        var synced = await StudioViewModel.RetryDeferredProductionSyncAsync(
            () => true,
            () => ++patchChecks < 3,
            () =>
            {
                syncAttempts++;
                return syncAttempts < 3
                    ? Task.FromException(new MediaCoreSyncInFlightException())
                    : Task.CompletedTask;
            },
            CancellationToken.None,
            retryDelayMs: 1);

        Assert.True(synced);
        Assert.Equal(3, syncAttempts);
        Assert.True(patchChecks >= 5);
    }

    [Fact]
    public async Task RetryDeferredProductionSyncAsync_StopsWhenCoreStops()
    {
        var runningChecks = 0;
        var syncAttempts = 0;

        var synced = await StudioViewModel.RetryDeferredProductionSyncAsync(
            () => ++runningChecks < 3,
            () => true,
            () =>
            {
                syncAttempts++;
                return Task.CompletedTask;
            },
            CancellationToken.None,
            retryDelayMs: 1);

        Assert.False(synced);
        Assert.Equal(0, syncAttempts);
    }

    [Fact]
    public async Task RetryDeferredProductionSyncAsync_RetriesFullStateAfterBoundedQueuePressure()
    {
        var attempts = 0;
        var synced = await StudioViewModel.RetryDeferredProductionSyncAsync(
            () => true, () => false,
            () => ++attempts == 1
                ? Task.FromException(new MediaCoreCommandOverloadedException())
                : Task.CompletedTask,
            CancellationToken.None, retryDelayMs: 1);
        Assert.True(synced);
        Assert.Equal(2, attempts);
    }

    [Theory]
    [InlineData(false, false, "Audition")]
    [InlineData(false, true, "Pause audition")]
    [InlineData(true, false, "Resume Program")]
    [InlineData(true, true, "Pause Program")]
    public void FormatMediaPlaybackActionLabel_UsesCurrentBus(
        bool isOnProgram,
        bool playing,
        string expected)
    {
        Assert.Equal(expected, StudioViewModel.FormatMediaPlaybackActionLabel(isOnProgram, playing));
    }

    [Theory]
    [InlineData(null, false, false, false, "No media asset selected")]
    [InlineData("Clip", false, false, false, "Clip ready to cue")]
    [InlineData("Clip", false, true, false, "Clip cued in Preview")]
    [InlineData("Clip", true, true, true, "Playing Clip on Program")]
    [InlineData("Clip", true, true, false, "Clip paused on Program")]
    public void FormatSelectedMediaAssetSummary_UsesCurrentWorkflowState(
        string? assetName,
        bool isOnProgram,
        bool isCuedInPreview,
        bool playing,
        string expected)
    {
        Assert.Equal(
            expected,
            StudioViewModel.FormatSelectedMediaAssetSummary(
                assetName,
                isOnProgram,
                isCuedInPreview,
                playing));
    }

    [Theory]
    [InlineData(@"C:\media\still.jpg", false, "Still")]
    [InlineData(@"C:\media\still.PNG", false, "Still")]
    [InlineData(@"C:\media\clip.mp4", true, "Play")]
    public void MediaAsset_PlaybackControlsMatchAssetType(
        string filePath,
        bool expectedSupportsPlayback,
        string expectedLabel)
    {
        var asset = new MediaAsset
        {
            Id = "asset",
            Name = "Asset",
            Kind = "media",
            FilePath = filePath
        };

        Assert.Equal(expectedSupportsPlayback, asset.SupportsPlayback);
        Assert.Equal(expectedLabel, asset.PlaybackLabel);
    }

    [Theory]
    [InlineData(true, ProductionMode.Manual, false, false, false, true)]
    [InlineData(false, ProductionMode.SetAndForget, true, false, false, true)]
    [InlineData(false, ProductionMode.SetAndForget, true, true, false, false)]
    [InlineData(false, ProductionMode.SetAndForget, false, false, true, true)]
    [InlineData(false, ProductionMode.Manual, true, false, false, false)]
    public void ShouldEnableProgramLowerThird_LetsManualOutOverrideAutomation(
        bool manuallyEnabled,
        ProductionMode productionMode,
        bool automationLowerThirdsEnabled,
        bool automationSuppressed,
        bool graphicLowerThirdEnabled,
        bool expected)
    {
        Assert.Equal(
            expected,
            StudioViewModel.ShouldEnableProgramLowerThird(
                manuallyEnabled,
                productionMode,
                automationLowerThirdsEnabled,
                automationSuppressed,
                graphicLowerThirdEnabled));
    }

    [Theory]
    [InlineData(false, "LT in")]
    [InlineData(true, "LT out")]
    public void FormatStudioLowerThirdActionLabel_MakesFooterActionExplicit(bool isVisible, string expected)
    {
        Assert.Equal(expected, StudioViewModel.FormatStudioLowerThirdActionLabel(isVisible));
    }

    [Theory]
    [InlineData("building-in", "Building in")]
    [InlineData("building-out", "Building out")]
    [InlineData("on-air", "On")]
    [InlineData("", "On")]
    public void FormatLowerThirdPhaseLabel_UsesOperatorFacingLabels(string phase, string expected)
    {
        Assert.Equal(expected, StudioViewModel.FormatLowerThirdPhaseLabel(phase));
    }

    [Fact]
    public void FormatNativeLowerThirdStatus_UsesNativeOverlayEvidence()
    {
        var status = StudioViewModel.FormatNativeLowerThirdStatus(new NativeMediaCoreOverlayState
        {
            Status = "live",
            OverlayCount = 1,
            LowerThirdCount = 1,
            OnAirCount = 1,
            Summary = "1 lower-third overlay, 1 on-air, 0 building.",
            Overlays =
            [
                new NativeMediaCoreOverlayAssetState
                {
                    OverlayId = "key:lower-third",
                    Kind = "lower-third",
                    Position = "lower-third",
                    SourceId = "p2",
                    SourceName = "David Chen",
                    Title = "Chief Product Officer",
                    KeyPosition = "lower-left",
                    KeyPhase = "on-air",
                    Keyer = "downstream",
                    KeyProgress = 1,
                    BuildInMs = 350,
                    BuildOutMs = 275,
                    Visible = true
                }
            ]
        });

        Assert.Equal("Native: On for David Chen - Chief Product Officer; build 350 ms / out 275 ms.", status);
    }

    [Fact]
    public void FormatNativeMediaPlaybackStatus_ReportsTheCoresTransportStateWithNoPlaybackKey()
    {
        // #535 slice 3b: the core's status IS the selected asset's transport state
        // ("cued"|"live"|"paused"|"ended"|"unavailable"). The playback key is retired.
        var status = StudioViewModel.FormatNativeMediaPlaybackStatus(new NativeMediaCoreMediaPlaybackState
        {
            Status = "live",
            MediaAssetId = "clip-intro",
            MediaAssetName = "Intro Sting",
            MediaAssetKind = "stinger",
            MediaAssetPath = @"C:\media\intro.mp4",
            MediaPlaybackKey = string.Empty,
            Playing = true,
            Summary = "Intro Sting live."
        });

        Assert.Equal("Native: Intro Sting live.", status);
    }

    [Fact]
    public void FormatNativeMediaPlaybackStatus_ReportsASelectionWithNoTransportAsUnavailable()
    {
        var status = StudioViewModel.FormatNativeMediaPlaybackStatus(new NativeMediaCoreMediaPlaybackState
        {
            Status = "unavailable",
            MediaAssetId = "clip-intro",
            MediaAssetName = "Intro Sting",
            MediaPlaybackKey = string.Empty,
            Playing = false,
            Summary = "Intro Sting unavailable."
        });

        Assert.Equal("Native: Intro Sting unavailable.", status);
    }

    [Fact]
    public void FormatNativeMediaPlaybackStatus_IdleSaysNothingIsRouted()
    {
        var status = StudioViewModel.FormatNativeMediaPlaybackStatus(new NativeMediaCoreMediaPlaybackState
        {
            Status = "idle",
            Playing = false,
            Summary = "No media asset selected."
        });

        Assert.Equal("Native: no media asset routed to Program.", status);
    }

    [Fact]
    public void FormatNativeCoreRuntimeStatus_ShowsPathAndAudioCapabilities()
    {
        var status = StudioViewModel.FormatNativeCoreRuntimeStatus(
            @"C:\repo\native\build-dev\corevideo-native.exe",
            new NativeMediaCoreProfile
            {
                Name = "CoreVideo Native",
                Renderer = "d3d11",
                MaxProgramResolution = "1920x1080",
                MaxProgramFps = 60,
                MaxParticipantFeeds = 10,
                MaxIsoRecordings = 8,
                Capabilities = ["local-audio-capture", "audio-monitor-output"]
            });

        Assert.Contains(@"C:\repo\native\build-dev\corevideo-native.exe", status);
        Assert.Contains("CoreVideo Native", status);
        Assert.Contains("local audio on", status);
        Assert.Contains("monitor output on", status);
    }

    [Fact]
    public void FormatNativeCoreRuntimeStatus_ShowsHandshakePending()
    {
        var status = StudioViewModel.FormatNativeCoreRuntimeStatus(null, null);

        Assert.Equal("Native core: not resolved; profile waiting for handshake.", status);
    }

    [Fact]
    public void FormatNativeAudioRuntimeStatus_ShowsReadyWhenNativeAudioCapabilitiesExist()
    {
        var status = StudioViewModel.FormatNativeAudioRuntimeStatus(new NativeMediaCoreProfile
        {
            Name = "CoreVideo Native",
            Renderer = "d3d11",
            MaxProgramResolution = "1920x1080",
            MaxProgramFps = 60,
            MaxParticipantFeeds = 10,
            MaxIsoRecordings = 8,
            Capabilities = ["audio-mixer", "local-audio-capture", "audio-monitor-output"]
        });

        Assert.Equal(
            "Audio runtime: ready - native mixer, WASAPI capture, and monitor output are enabled.",
            status);
    }

    [Fact]
    public void FormatNativeAudioRuntimeStatus_NamesMissingAudioCapabilities()
    {
        var status = StudioViewModel.FormatNativeAudioRuntimeStatus(new NativeMediaCoreProfile
        {
            Name = "CoreVideo Native",
            Renderer = "d3d11",
            MaxProgramResolution = "1920x1080",
            MaxProgramFps = 60,
            MaxParticipantFeeds = 10,
            MaxIsoRecordings = 8,
            Capabilities = ["audio-mixer"]
        });

        Assert.Equal(
            "Audio runtime: blocked - native profile missing local-audio-capture, audio-monitor-output.",
            status);
    }

    [Fact]
    public void FormatNativeAudioRuntimeStatus_ShowsHandshakePending()
    {
        Assert.Equal(
            "Audio runtime: waiting for native profile handshake.",
            StudioViewModel.FormatNativeAudioRuntimeStatus(null));
    }

    [Theory]
    [InlineData(0, 0.5)]
    [InlineData(4.14, 4.1)]
    [InlineData(4.15, 4.2)]
    [InlineData(120, 80)]
    public void NormalizeStreamTargetBitrateMbps_ClampsOperatorBitrate(double value, double expected)
    {
        Assert.Equal(expected, StudioViewModel.NormalizeStreamTargetBitrateMbps(value));
    }

    [Theory]
    [InlineData(6, "6.0 Mbps (6000 kbps)")]
    [InlineData(4.15, "4.2 Mbps (4200 kbps)")]
    [InlineData(double.NaN, "8.2 Mbps (8200 kbps)")]
    public void FormatStreamBitrateSummary_ShowsOperatorMbpsAndKbps(double value, string expected)
    {
        Assert.Equal(expected, StudioViewModel.FormatStreamBitrateSummary(value));
    }

    [Theory]
    [InlineData(6, "6 Mbps")]
    [InlineData(4.15, "4.2 Mbps")]
    [InlineData(double.NaN, "8.2 Mbps")]
    public void FormatTransportStreamConfigLabel_ShowsIdleFooterBitrate(double value, string expected)
    {
        Assert.Equal(expected, StudioViewModel.FormatTransportStreamConfigLabel(value));
    }

    [Theory]
    [InlineData("mp4", 18, "MP4 18 Mbps")]
    [InlineData("mov", 4.15, "MOV 4.2 Mbps")]
    [InlineData("bad", double.NaN, "MP4 8.2 Mbps")]
    public void FormatTransportRecordingConfigLabel_ShowsIdleFooterFormatAndBitrate(
        string format,
        double value,
        string expected)
    {
        Assert.Equal(expected, StudioViewModel.FormatTransportRecordingConfigLabel(format, value));
    }

    private static NativeMediaCoreRecordingSession BuildRecordingSession(NativeMediaCoreRecordingProof? proof) =>
        new()
        {
            SessionId = "recording",
            Active = true,
            Status = "recording",
            WriterStatus = "writing",
            StartedAtMs = 1000,
            ElapsedMs = 2000,
            TargetFolder = "Recordings",
            FilenamePrefix = "show",
            Format = "mp4",
            Quality = "high",
            EstimatedDiskRateMBps = 4.99,
            ProgramPath = "Recordings/show-program-0.mp4",
            Proof = proof
        };

    private static CaptureDevice BuildCaptureDevice(string id, string name, string vendor) =>
        new()
        {
            Id = id,
            NativeDeviceId = $"native-{id}",
            Vendor = vendor,
            Name = name,
            Inputs = [new CaptureDeviceInput { Id = "default", Label = "Default" }],
            SelectedInputId = "default"
        };

    private static AudioCaptureDevice AudioDevice(
        string id,
        string sourceKind = "wasapi-loopback",
        string name = "Loopback",
        bool isDefault = false) =>
        new()
        {
            Id = id,
            NativeDeviceId = $"native-{id}",
            Name = name,
            SourceKind = sourceKind,
            IsDefault = isDefault
        };
}
