using System.Text.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

public static class NativeMediaCoreStateMapper
{
    public static bool IsNativeMediaCoreWireState(JsonElement value)
    {
        return value.ValueKind == JsonValueKind.Object &&
               value.TryGetProperty("health", out _) &&
               value.TryGetProperty("profile", out _) &&
               !value.TryGetProperty("diagnostics", out _);
    }

    /// <summary>
    /// Maps the core's own state onto the shell's snapshot record. The base is a NEUTRAL
    /// snapshot (idle, no recording, no senders, no preview), never one derived from the
    /// commands the shell sent: a node the core did not publish must read as absent, not as
    /// the healthy outcome the shell asked for (#740). The commands are deliberately not a
    /// parameter, so nothing here can turn desired state into observed state.
    /// </summary>
    public static NativeMediaCoreStateSnapshot MapNativeWireStateToSnapshot(
        double elapsedMs,
        int frameNumber,
        NativeMediaCoreWireState wire)
    {
        var baseSnapshot = new NativeMediaCoreStateSnapshot();
        var outputProfile = wire.OutputProfile ?? baseSnapshot.OutputProfile;
        var outputs = (wire.Outputs ?? baseSnapshot.Outputs)
            .Select(AsDestination)
            .Where(destination => destination is not null)
            .Select(destination => destination!)
            .ToList();

        var programFrameCount = Math.Max(
            wire.ProgramFrameCount ?? 0,
            wire.Health?.FrameCount ?? 0);
        programFrameCount = Math.Max(programFrameCount, wire.EncoderSession?.ProgramFrameCount ?? 0);

        var encoderSession = wire.EncoderSession ?? baseSnapshot.EncoderSession;
        var outputSenderSession = wire.OutputSenderSession ?? baseSnapshot.OutputSenderSession;
        var virtualCamera = wire.VirtualCamera ?? baseSnapshot.VirtualCamera;
        var recording = wire.Recording is not null
            ? wire.Recording with
            {
                TotalBytesWritten = Math.Max(
                    wire.Recording.TotalBytesWritten,
                    wire.Health?.RecordingBytesWritten ?? 0)
            }
            // The core omits the node until its first recording session. No node, no
            // recording: a start-recording-session command is a request, not evidence.
            : null;

        var compositorRenderer = wire.CompositorRenderer ??
                                 wire.Health?.Renderer ??
                                 wire.Profile?.Renderer ??
                                 "software";
        var programFrameHealth = NormalizeProgramFrameHealth(wire.Health?.ProgramFrameHealth);
        var compositorStatus = programFrameCount > 0 ? programFrameHealth : "idle";

        var warnings = baseSnapshot.Warnings.ToList();
        // The core always sends the key; it is an empty string until a file exists.
        if (!string.IsNullOrWhiteSpace(wire.Health?.RecordingArtifactPath) && recording?.Active == true)
        {
            warnings.Insert(0, $"Recording artifact: {wire.Health!.RecordingArtifactPath}");
        }

        if (wire.Health?.Messages is not null)
        {
            foreach (var message in wire.Health.Messages.Where(message => !string.IsNullOrWhiteSpace(message)))
            {
                if (!warnings.Contains(message))
                {
                    warnings.Add(message);
                }
            }
        }

        var outputHealth = BuildOutputHealth(outputs, outputSenderSession, recording, encoderSession.Warnings);
        // Absent on most live ticks (the buffered GPU path skips the CPU readback). Absent
        // or undecodable means no preview pixels, never generated ones.
        var programFramePreview = wire.ProgramFramePreview is not null
            ? DecodeProgramFramePreview(wire.ProgramFramePreview)
            : null;

        var programFrame = wire.ProgramFrame ?? (programFrameCount > 0
            ? new NativeMediaCoreProgramFrame
            {
                FrameNumber = programFrameCount,
                TimestampMs = elapsedMs,
                RenderPlanId = wire.RenderPlanId ?? baseSnapshot.ProgramFrame?.RenderPlanId ?? $"native-plan-{frameNumber}",
                // Legacy cores do not provide rendered attribution. Never turn
                // acknowledged scene state into proof of the last rendered scene.
                SceneId = null,
                Width = outputProfile.Width,
                Height = outputProfile.Height,
                Fps = outputProfile.Fps,
                LayerCount = baseSnapshot.RenderPlan.Layers.Count,
                ColorGrade = baseSnapshot.RenderPlan.ColorGrade,
                Health = programFrameHealth
            }
            : null);

        var audioMixSession = wire.AudioMixSession ?? baseSnapshot.AudioMixSession;
        var audioRoutingMatrix = wire.AudioRoutingMatrix ?? baseSnapshot.AudioRoutingMatrix;
        var captureAudioSources = wire.CaptureAudioSources ?? baseSnapshot.CaptureAudioSources;
        // Capture-device health is scoped to the source row. Optional local
        // inputs (for example a silent GoXLR channel) must not poison the Zoom
        // Program mix or recording proof, which already report their own real
        // PCM/writer evidence. Required-path failures belong in the native mix
        // warning itself, not inferred here from an unrelated capture warning.
        var captionTrack = wire.CaptionTrack ?? baseSnapshot.CaptionTrack;
        var brandKit = wire.BrandKit ?? baseSnapshot.BrandKit;
        var overlayState = wire.OverlayState ?? baseSnapshot.OverlayState;
        var mediaPlayback = wire.MediaPlayback ?? baseSnapshot.MediaPlayback;
        // #535 slice 3b: the core's media transport rows are the shell's play-state truth.
        var mediaSources = wire.MediaSources ?? baseSnapshot.MediaSources;
        var mergedWarnings = warnings
            .Concat(audioMixSession.Warnings.Where(warning => !warnings.Contains(warning)))
            .Concat(captionTrack.Warnings.Where(warning => !warnings.Contains(warning)))
            .Concat(brandKit.Warnings.Where(warning => !warnings.Contains(warning)))
            .Concat(overlayState.Warnings.Where(warning => !warnings.Contains(warning)))
            .Concat(mediaPlayback.Warnings.Where(warning => !warnings.Contains(warning)))
            .Distinct()
            .ToList();

        var compositor = (wire.Compositor ?? baseSnapshot.Compositor) with
        {
            Status = compositorStatus,
            RenderPlanId = programFrame?.RenderPlanId,
            ProgramFrameCount = programFrameCount,
            LastFrame = programFrame
        };

        var programTransport = baseSnapshot.ProgramTransport with
        {
            Status = programFrame is null ? "idle" : "publishing",
            FrameNumber = programFrame?.FrameNumber,
            RenderPlanId = programFrame?.RenderPlanId,
            TimestampMs = programFrame?.TimestampMs
        };

        var diagnostics = baseSnapshot.Diagnostics with
        {
            GeneratedAtMs = elapsedMs,
            SceneId = wire.SceneId ?? baseSnapshot.SceneId,
            RouteCount = wire.RouteCount ?? baseSnapshot.RouteCount,
            FrameCount = baseSnapshot.FrameCount,
            ProgramFrameCount = programFrameCount,
            Outputs = outputs,
            OutputProfile = outputProfile,
            OutputHealth = outputHealth,
            OutputSenderSession = outputSenderSession,
            Compositor = compositor,
            ProgramFrame = programFrame,
            ProgramFramePreview = programFramePreview,
            ProgramTransport = programTransport,
            EncoderSession = encoderSession,
            Recording = recording,
            AudioMixSession = audioMixSession,
            AudioObservation = wire.AudioObservation,
            AppliedControlRevision = wire.AppliedControlRevision ?? baseSnapshot.AppliedControlRevision,
            AudioRoutingMatrix = audioRoutingMatrix,
            CaptureAudioSources = captureAudioSources,
            CaptionTrack = captionTrack,
            BrandKit = brandKit,
            OverlayState = overlayState,
            MediaPlayback = mediaPlayback,
            Warnings = mergedWarnings
        };

        return baseSnapshot with
        {
            ProgramBlackout = wire.ProgramBlackout,
            ProgramBlackoutOpacity = wire.ProgramBlackoutOpacity,
            CaptureDevices = wire.CaptureDevices ?? baseSnapshot.CaptureDevices,
            ProgramBuffer = wire.ProgramBuffer is { ValueKind: JsonValueKind.Object } programBuffer ? programBuffer.Clone() : null,
            PreviewScene = wire.PreviewScene,
            PreviewFrame = wire.PreviewFrame,
            PreviewPlacement = wire.PreviewPlacement,
            ProgramPlacement = wire.ProgramPlacement,
            TallyPreview = wire.TallyPreview,
            SceneId = wire.SceneId ?? baseSnapshot.SceneId,
            // Lossless cold cut Task 7: absent on an older core, never borrowed from the base.
            OnAirSceneId = wire.OnAirSceneId,
            TakeTransition = wire.TakeTransition,
            RouteCount = wire.RouteCount ?? baseSnapshot.RouteCount,
            OverlayCount = wire.OverlayCount ?? baseSnapshot.OverlayCount,
            Outputs = outputs,
            OutputProfile = outputProfile,
            IsoParticipantIds = wire.IsoParticipantIds ?? baseSnapshot.IsoParticipantIds,
            ZoomGuestAvSync = wire.ZoomGuestAvSync ?? baseSnapshot.ZoomGuestAvSync,
            ZoomGuestAvSyncRevision = wire.ZoomGuestAvSyncRevision ?? baseSnapshot.ZoomGuestAvSyncRevision,
            ProgramFrame = programFrame,
            ProgramFramePreview = programFramePreview,
            ProgramFrameCount = programFrameCount,
            Compositor = compositor,
            ProgramTransport = programTransport,
            EncoderSession = encoderSession,
            OutputSenderSession = outputSenderSession,
            VirtualCamera = virtualCamera,
            OutputHealth = outputHealth,
            Recording = recording,
            AudioMixSession = audioMixSession,
            AudioObservation = wire.AudioObservation,
            AppliedControlRevision = wire.AppliedControlRevision ?? baseSnapshot.AppliedControlRevision,
            AudioRoutingMatrix = audioRoutingMatrix,
            CaptureAudioSources = captureAudioSources,
            CaptionTrack = captionTrack,
            BrandKit = brandKit,
            OverlayState = overlayState,
            Graphics = wire.Graphics,
            ColourSample = wire.ColourSample,
            // #761: the director recommendation is a core node, never a shell guess; absent
            // stays null so the automation path falls back to its explicit count-only heuristic.
            AutoProduction = wire.AutoProduction,
            MediaPlayback = mediaPlayback,
            MediaSources = mediaSources,
            Diagnostics = diagnostics,
            Warnings = mergedWarnings,
            MeetingState = wire.MeetingState ?? baseSnapshot.MeetingState,
            BreakoutRoomId = wire.BreakoutRoomId ?? baseSnapshot.BreakoutRoomId,
            BreakoutRoomName = wire.BreakoutRoomName ?? baseSnapshot.BreakoutRoomName,
            ActiveSpeakerId = wire.ActiveSpeakerId ?? baseSnapshot.ActiveSpeakerId,
            SpeakerControl = wire.SpeakerControl,
            ScreenShare = wire.ScreenShare,
            ZoomFeed = wire.ZoomFeed,
            OperatorAlerts = wire.OperatorAlerts,
            RenderTiming = wire.RenderTiming,
            // Absent on an older core: no browser sources reported, never borrowed from the base.
            BrowserSources = wire.BrowserSources ?? [],
            // #766: the roster fact travels with the participants it versions. A snapshot with
            // no epoch or revision 0 carries no roster fact and is neither a barrier nor stale.
            RosterEpoch = wire.RosterEpoch,
            RosterRevision = wire.RosterRevision ?? 0,
            Participants = wire.Participants is { Count: > 0 } participants
                ? participants
                : baseSnapshot.Participants
        };
    }

    private static string? AsDestination(string value) =>
        value is "rtmp" or "ndi" or "ndi-graphics" or "srt" or "webrtc" or "recording" ? value : null;

    private static string NormalizeProgramFrameHealth(string? health) =>
        health switch
        {
            "degraded" => "degraded",
            "dropped" => "failed",
            "failed" => "failed",
            "error" => "failed",
            "live" => "live",
            // A missing or unrecognised health string is not evidence of a healthy frame.
            _ => "unknown"
        };

    private static NativeMediaCoreAudioMixSession CopyAudioMixSession(
        NativeMediaCoreAudioMixSession session,
        IReadOnlyList<string> warnings) =>
        new()
        {
            Status = session.Status,
            MasterLevel = session.MasterLevel,
            LoudnessLufs = session.LoudnessLufs,
            MasterMeter = session.MasterMeter,
            PluginHost = session.PluginHost,
            LimiterEnabled = session.LimiterEnabled,
            LimiterActive = session.LimiterActive,
            MasteringEnabled = session.MasteringEnabled,
            MasteringRideDb = session.MasteringRideDb,
            MixedFrameCount = session.MixedFrameCount,
            MonitorEnabled = session.MonitorEnabled,
            MonitorStatus = session.MonitorStatus,
            MonitorDeviceId = session.MonitorDeviceId,
            MonitorDeviceName = session.MonitorDeviceName,
            MonitorVolume = session.MonitorVolume,
            MonitorFramesPlayed = session.MonitorFramesPlayed,
            Participants = session.Participants,
            Summary = session.Summary,
            Warnings = warnings
        };

    private static NativeMediaCoreProgramFramePreview? DecodeProgramFramePreview(NativeMediaCoreProgramFramePreview preview)
    {
        if (preview.Bgra is { Length: > 0 })
        {
            return preview;
        }

        if (string.IsNullOrWhiteSpace(preview.BgraBase64))
        {
            return null;
        }

        try
        {
            var bgra = Convert.FromBase64String(preview.BgraBase64);
            if (bgra.Length != preview.Width * preview.Height * 4)
            {
                return null;
            }

            return preview with { Bgra = bgra };
        }
        catch (FormatException)
        {
            return null;
        }
    }

    private static IReadOnlyList<NativeMediaCoreOutputHealth> BuildOutputHealth(
        IReadOnlyList<string> outputs,
        NativeMediaCoreOutputSenderSession? senderSession,
        NativeMediaCoreRecordingSession? recording,
        IReadOnlyList<string> encoderWarnings)
    {
        var health = new List<NativeMediaCoreOutputHealth>();
        foreach (var destination in outputs)
        {
            if (destination == "recording")
            {
                var status = recording?.Status switch
                {
                    "failed" => "failed",
                    "warning" => "warning",
                    _ when recording?.WriterStatus == "warning" => "warning",
                    _ when recording?.Active == true => "live",
                    _ => "idle"
                };
                health.Add(new NativeMediaCoreOutputHealth
                {
                    Destination = destination,
                    Status = status,
                    Message = recording?.Error ?? recording?.Warning ?? recording?.ProgramPath ?? "Recording idle.",
                    DroppedFrames = recording?.TotalDroppedFrames ?? 0
                });
                continue;
            }

            var sender = senderSession?.Senders.FirstOrDefault(item => item.Destination == destination);
            health.Add(new NativeMediaCoreOutputHealth
            {
                Destination = destination,
                Status = sender?.Status switch
                {
                    "failed" => "failed",
                    "warning" => "warning",
                    "live" => "live",
                    // #759: connecting is not on air. Folding "starting" into "live" made
                    // every output readout claim live before any media was accepted and
                    // left the bridge's "Starting:" branch unreachable.
                    "starting" => "starting",
                    _ => "idle"
                },
                Message = FormatOutputSenderHealthMessage(destination, sender),
                DroppedFrames = 0
            });
        }

        foreach (var warning in encoderWarnings)
        {
            health.Add(new NativeMediaCoreOutputHealth
            {
                Destination = "recording",
                Status = "warning",
                Message = warning,
                DroppedFrames = 0
            });
        }

        return health;
    }

    private static string FormatOutputSenderHealthMessage(string destination, NativeMediaCoreOutputSender? sender)
    {
        if (sender is null)
        {
            return $"{destination.ToUpperInvariant()} sender idle.";
        }

        var parts = new[] { sender.Warning, sender.LastError, sender.LastResultCode, sender.RuntimeDetail }
            .Where(static part => !string.IsNullOrWhiteSpace(part))
            .Distinct(StringComparer.Ordinal)
            .ToList();
        return parts.Count > 0
            ? string.Join(" ", parts)
            : $"{destination.ToUpperInvariant()} sender {sender.Status}.";
    }
}
