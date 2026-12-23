using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>
/// Builds <c>zoom-media-spine-sync</c> payloads for the native media core.
/// Mirrors <c>src/engine/zoomMediaSpineSync.ts</c> and the live validation harness.
/// </summary>
public static class ZoomMediaSpinePayloadBuilder
{
    // OWNER RULING 2026-12-22: Pro itself pulls up to TEN Zoom video feeds ("10 is ok even
    // if they get dropped to a lower quality, having that flexibility could really help one
    // machine shows"). It replaces the 2026-11-13 ruling (8 feeds, all at 1080P). The core
    // grants 1080P to the first 8 camera feeds in this payload's budget order
    // (ZoomSubscriptionResolutionPolicy kMaxConcurrentFullResolutionCameras, unchanged);
    // the 9th and 10th ask for 720P, and the engine's per-subscription ladder steps any
    // feed Zoom refuses down (1080P -> 720P -> 360P, video_resolution_downgraded) instead of
    // dropping it. Show Inputs and the multiviewer hold 16; ISO stays at 8. History: this
    // was 6, then 8, then 10 (2026-08-09 a seventh camera was silently never subscribed),
    // 8 on 2026-11-13, 10 again on 2026-12-22. A camera-on Zoom source past the budget is
    // named LOUDLY ("no video: subscription limit (10)") on its tile and the PVW cell,
    // never a silent frozen tile.
    public const int DefaultMaxVideoSubscriptions = 10;

    /// <summary>
    /// Synthetic Zoom user id for the meeting-mix subscription. Must be numeric
    /// (the native spine skips a non-numeric id) and must not be a roster guest
    /// (#465: keying mix at <c>participants[0]</c> aliased isolate PCM for that
    /// guest onto the mix target, so their ISO strip measured digital silence).
    /// </summary>
    public const string MeetingMixParticipantId = "0";

    /// <summary>
    /// Subscription kind for the sharer's computer sound (#1460). Keyed at
    /// <see cref="MeetingMixParticipantId"/>, never the sharer's id, so a sharer change continues
    /// on the same ring; the core delivers it as mixer source
    /// <see cref="MixerChannelSetPolicy.ZoomShareAudioSourceId"/>.
    /// </summary>
    public const string ScreenShareAudioKind = "screen-share-audio";

    public sealed record BuildInput
    {
        public IReadOnlyList<MediaCoreParticipantWire> Participants { get; init; } = [];
        public IReadOnlyList<string> DirectorExcludedParticipantIds { get; init; } = [];
        public bool Recording { get; init; }
        public string SelectedBreakoutRoomId { get; init; } = "main";
        public int MaxVideoSubscriptions { get; init; } = DefaultMaxVideoSubscriptions;
        public string SdkVersion { get; init; } = "zoom-engine";
        public bool EngineRunning { get; init; }
        public bool OAuthSignedIn { get; init; }
        public bool SdkRuntimeReady { get; init; } = true;
        /// <summary>
        /// Operator opted in to raw capture (Studio "Engine On" toggle). The native
        /// engine only starts raw recording / requests recording rights when true,
        /// so it no longer fires automatically on meeting join.
        /// </summary>
        public bool StartCapture { get; init; }
        public IReadOnlyList<MediaCoreSceneRouteWire> ProgramSceneRoutes { get; init; } = [];
        public IReadOnlyList<MediaCoreSceneRouteWire> PreviewSceneRoutes { get; init; } = [];

        /// <summary>
        /// The Tiles wall of the PROGRAM scene, or null when Program is not a Tiles scene. A
        /// Tiles scene serialises an EMPTY route list, so without this its members would be
        /// invisible to the video budget.
        /// </summary>
        public MediaCoreTilesLayerWire? ProgramTilesLayer { get; init; }

        /// <summary>The Tiles wall of the PREVIEW scene, or null.</summary>
        public MediaCoreTilesLayerWire? PreviewTilesLayer { get; init; }

        /// <summary>
        /// Bare Zoom participant ids armed for ISO recording. Empty unless "Program + ISOs" is
        /// on (<see cref="IsoSourceSelectionResolver.Resolve"/> returns nothing when disabled).
        /// An ISO guest needs video even when off the wall, or the ISO file has no picture.
        /// </summary>
        public IReadOnlyList<string> IsoParticipantIds { get; init; } = [];

        /// <summary>
        /// Bare Zoom ids latched by <see cref="TilesAudioSourceLatch"/>: Tiles members of a scene
        /// still on its bus, kept as AUDIO sources after their camera goes off (#478 R3).
        /// </summary>
        public IReadOnlyList<string> StickyAudioParticipantIds { get; init; } = [];

        /// <summary>
        /// Ordered Show Input roster that drives the core-composited GPU multiview. Delivered on
        /// this frequent, reliable channel (the production sync only carries it on scene publishes,
        /// which almost never re-run). Null leaves the multiview untouched.
        /// </summary>
        public MediaCoreMultiviewLayout? Multiview { get; init; }

        /// <summary>
        /// #1460: a "Zoom screen share" Show Input is in the show. While someone shares, the share
        /// picture is subscribed at <c>preview</c> even when no scene layer uses share mode, so
        /// the input is warm the moment a layer cuts to it. A share layer on a bus still wins.
        /// </summary>
        public bool ZoomScreenShareInputInShow { get; init; }
    }

    public static IReadOnlyList<MediaCoreParticipantWire> ProjectNativeRoster(
        NativeMediaCoreStateSnapshot? snapshot, string fallbackRoomId, string fallbackRoomName)
    {
        if (snapshot?.MeetingState != "in_meeting") return [];
        var speaker = snapshot.ActiveSpeakerId;
        return snapshot.Participants.Select(participant => new MediaCoreParticipantWire(
            participant.UserId,
            participant.DisplayName,
            participant.Role ?? "guest",
            participant.BreakoutRoomId ?? fallbackRoomId,
            participant.BreakoutRoomName ?? fallbackRoomName,
            string.IsNullOrWhiteSpace(speaker) ? participant.Talking == true : participant.UserId == speaker,
            participant.Muted == true,
            participant.SharingScreen == true,
            LiveProductionSync.NormalizeFeedHealthLabel(participant))).ToArray();
    }

    public static Dictionary<string, object?> Build(BuildInput input)
    {
        var participants = FilterParticipants(input.Participants, input.SelectedBreakoutRoomId)
            .Select(MapParticipant)
            .ToList();
        // ONE source set feeds both the video and the audio lists (#478 owner rule: only
        // sources that are sources; nothing is on air unless it is an input).
        var sources = ZoomSourceSetPolicy.Resolve(new ZoomSourceSetPolicy.Input
        {
            Participants = participants
                .Select(participant => new ZoomSourceSetPolicy.ParticipantState(
                    participant["sdkUserId"]?.ToString() ?? string.Empty,
                    participant["videoOn"] is true,
                    participant["talking"] is true))
                .ToList(),
            ProgramRoutes = input.ProgramSceneRoutes,
            ProgramTiles = input.ProgramTilesLayer,
            PreviewRoutes = input.PreviewSceneRoutes,
            PreviewTiles = input.PreviewTilesLayer,
            StickyAudioParticipantIds = input.StickyAudioParticipantIds,
            WallSources = input.Multiview?.Sources ?? [],
            IsoParticipantIds = input.IsoParticipantIds
        });
        var videoDecision = ZoomSourceSetPolicy.DecideVideo(sources, input.MaxVideoSubscriptions);
        var subscriptions = BuildSubscriptions(
            participants,
            videoDecision.Subscribed,
            ZoomSourceSetPolicy.AudioParticipantIds(sources),
            input.ProgramSceneRoutes, input.PreviewSceneRoutes, input.ZoomScreenShareInputInShow);
        var readiness = BuildReadiness(input);
        var warnings = new List<string>();
        if (videoDecision.OverBudget.Count > 0)
        {
            // Loud, never silent: a routed camera-on guest with no video is a black tile.
            warnings.Add(
                $"No video: subscription limit ({input.MaxVideoSubscriptions}). " +
                $"{videoDecision.OverBudget.Count} routed camera{(videoDecision.OverBudget.Count == 1 ? " is" : "s are")} unsubscribed: " +
                string.Join(", ", videoDecision.OverBudget.Select(candidate =>
                    $"{DisplayName(participants, candidate.ParticipantId)} ({candidate.Purpose})")) + ".");
        }
        if (!input.EngineRunning)
        {
            warnings.Add("Media core is not running.");
        }

        if (!input.OAuthSignedIn)
        {
            warnings.Add("Zoom OAuth sign-in is recommended for external-account meetings.");
        }

        var blocked = !input.EngineRunning || !input.SdkRuntimeReady;
        var summary = blocked
            ? $"Zoom media spine sync blocked; {warnings.Count} warning{(warnings.Count == 1 ? "" : "s")} require attention."
            : $"{participants.Count} Zoom participant{(participants.Count == 1 ? "" : "s")}, {subscriptions.Count} raw subscriptions requested.";

        var payload = new Dictionary<string, object?>
        {
            ["readiness"] = readiness,
            ["participants"] = participants,
            ["subscriptions"] = subscriptions,
            ["startCapture"] = input.StartCapture,
            ["blocked"] = blocked,
            ["warnings"] = warnings,
            ["summary"] = summary,
            // The core's speaker director follows the talker ONLY among these (#478 R1): a
            // non-source never has a subscription, so it could never pass the director's
            // fresh-frame gate and would deadlock speaker-following.
            ["sourceParticipantIds"] = ZoomSourceSetPolicy.SpeakerCandidateIds(sources).ToList(),
            // Keep host audio/video subscribed; this list excludes them only from
            // active-speaker direction. Explicit operator exclusions join the host role.
            ["directorExcludedParticipantIds"] = input.Participants
                .Where(participant => string.Equals(participant.Role, "host", StringComparison.OrdinalIgnoreCase) ||
                                      string.Equals(participant.Role, "director-exclude", StringComparison.OrdinalIgnoreCase))
                .Select(participant => participant.Id)
                .Concat(input.DirectorExcludedParticipantIds)
                .Where(id => !string.IsNullOrWhiteSpace(id))
                .Distinct(StringComparer.Ordinal)
                .ToList(),
            // Structured twin of the warning above, for tests and the support bundle.
            ["videoSubscriptionShortfall"] = videoDecision.OverBudget
                .Select(candidate => new Dictionary<string, object?>
                {
                    ["participantId"] = candidate.ParticipantId,
                    ["purpose"] = candidate.Purpose,
                    ["reason"] = "subscription-limit"
                })
                .ToList()
        };

        if (input.Recording)
        {
            payload["recording"] = new Dictionary<string, object?>
            {
                ["targetFolder"] = MediaCoreProductionSyncContext.DefaultRecordingTargets.TargetFolder,
                ["filenamePrefix"] = MediaCoreProductionSyncContext.DefaultRecordingTargets.FilenamePrefix,
                ["format"] = MediaCoreProductionSyncContext.DefaultRecordingTargets.Format,
                ["quality"] = MediaCoreProductionSyncContext.DefaultRecordingTargets.Quality,
                ["isoParticipantIds"] = MediaCoreProductionSyncContext.DefaultRecordingTargets.IsoParticipantIds
            };
        }

        if (input.Multiview is { } multiview)
        {
            var unsubscribedWallGuests = videoDecision.OverBudget
                .Select(candidate => candidate.ParticipantId)
                .ToHashSet(StringComparer.Ordinal);
            var multiviewPayload = BuildMultiviewPayload(
                multiview,
                unsubscribedWallGuests,
                input.MaxVideoSubscriptions);
            // #478 N4: a BUS source the budget left out (typically a cued Preview guest who is
            // not on the wall) has no wall tile to carry the label, so the PGM/PVW cell names
            // them. Always present (empty = nothing to say) so a notice CLEARS when it resolves.
            multiviewPayload["programNotice"] = BusNotice(
                participants, videoDecision.OverBudget, ZoomSourceSetPolicy.IsProgramPurpose, input.MaxVideoSubscriptions);
            multiviewPayload["previewNotice"] = BusNotice(
                participants, videoDecision.OverBudget, ZoomSourceSetPolicy.IsPreviewPurpose, input.MaxVideoSubscriptions);
            payload["multiview"] = multiviewPayload;
        }

        return payload;
    }

    /// <summary>"no video: A, B (subscription limit 10)" for the over-budget sources on a bus, or "".</summary>
    public static string BusNotice(
        IReadOnlyList<Dictionary<string, object?>> participants,
        IReadOnlyList<ZoomSourceSetPolicy.Source> overBudget,
        Func<string, bool> onBus,
        int maxVideoSubscriptions)
    {
        var names = overBudget
            .Where(source => onBus(source.Purpose))
            .Select(source => DisplayName(participants, source.ParticipantId))
            .ToList();
        return names.Count == 0
            ? string.Empty
            : $"no video: {string.Join(", ", names)} (subscription limit {maxVideoSubscriptions})";
    }

    /// <summary>
    /// The multiview overlay draws each tile's <c>label</c> (core <c>buildMultiviewTiles</c> →
    /// <c>MultiviewOverlayFormatting.ResolveLabel</c>), so a wall guest the budget left out says
    /// so ON the tile instead of sitting there as an unexplained empty box.
    /// </summary>
    public static string UnsubscribedTileLabel(string label, int maxVideoSubscriptions) =>
        $"{label} · no video: subscription limit ({maxVideoSubscriptions})";

    private static string DisplayName(IReadOnlyList<Dictionary<string, object?>> participants, string participantId) =>
        participants
            .FirstOrDefault(participant => participant["sdkUserId"]?.ToString() == participantId)?["displayName"]?.ToString()
        is { Length: > 0 } name
            ? name
            : participantId;

    public static Dictionary<string, object?> BuildFromProductionContext(
        MediaCoreProductionSyncContext context,
        BuildInput options)
    {
        return Build(options with { Participants = context.Participants, Recording = context.Recording });
    }

    /// <summary>
    /// Serializes the multiview layout into the same per-source shape the standalone
    /// <c>set-multiview-layout</c> command uses, so the core can parse both with one helper.
    /// </summary>
    private static Dictionary<string, object?> BuildMultiviewPayload(
        MediaCoreMultiviewLayout multiview,
        IReadOnlySet<string> unsubscribedParticipantIds,
        int maxVideoSubscriptions) =>
        new()
        {
            ["canvasWidth"] = multiview.CanvasWidth,
            ["canvasHeight"] = multiview.CanvasHeight,
            ["cols"] = multiview.Cols,
            ["rows"] = multiview.Rows,
            ["sources"] = multiview.Sources.Select(source => new Dictionary<string, object?>
            {
                ["sourceId"] = source.SourceId,
                ["kind"] = source.Kind,
                ["participantId"] = source.ParticipantId,
                ["captureDeviceId"] = source.CaptureDeviceId,
                ["mediaAssetId"] = source.MediaAssetId,
                ["slot"] = source.Slot,
                ["label"] = string.Equals(source.Kind, "zoom", StringComparison.Ordinal) &&
                            source.ParticipantId is { Length: > 0 } participantId &&
                            unsubscribedParticipantIds.Contains(participantId)
                    ? UnsubscribedTileLabel(source.Label, maxVideoSubscriptions)
                    : source.Label
            }).ToList()
        };

    private static IReadOnlyList<MediaCoreParticipantWire> FilterParticipants(
        IReadOnlyList<MediaCoreParticipantWire> participants,
        string selectedBreakoutRoomId)
    {
        if (selectedBreakoutRoomId.Equals("all", StringComparison.Ordinal))
        {
            return participants;
        }

        return participants
            .Where(participant => participant.BreakoutRoomId.Equals(selectedBreakoutRoomId, StringComparison.Ordinal))
            .ToList();
    }

    private static Dictionary<string, object?> MapParticipant(MediaCoreParticipantWire participant)
    {
        return new Dictionary<string, object?>
        {
            ["sdkUserId"] = participant.Id,
            ["displayName"] = participant.Name,
            ["role"] = MapRole(participant.Role),
            ["videoOn"] = participant.Health != "video-off",
            ["muted"] = participant.IsMuted,
            ["talking"] = participant.IsActiveSpeaker,
            ["sharingScreen"] = participant.IsScreenSharing
            // #765: no audioLevel (the core measures its own) and no networkQuality (the
            // shell only ever had a health label to invent "good" from; the SDK reports it).
        };
    }

    private static string MapRole(string role) => role.ToLowerInvariant() switch
    {
        "host" => "host",
        "presenter" or "panelist" => "panelist",
        _ => "guest"
    };

    private static List<Dictionary<string, object?>> BuildSubscriptions(
        IReadOnlyList<Dictionary<string, object?>> participants,
        IReadOnlyList<ZoomSourceSetPolicy.Source> video,
        IReadOnlyList<string> audioParticipantIds,
        IReadOnlyList<MediaCoreSceneRouteWire> programRoutes,
        IReadOnlyList<MediaCoreSceneRouteWire> previewRoutes,
        bool zoomScreenShareInputInShow)
    {
        var subscriptions = new List<Dictionary<string, object?>>();
        if (participants.Count > 0)
        {
            // The meeting mix is an audio source in its own right. Do not make
            // its lifetime depend on an active-speaker video subscription.
            // Deliberately NOT narrowed to the source set: it is the programMix-mode
            // path (Zoom's own mix), and is left unrouted in perGuestIso mode.
            // Keyed at a synthetic id, not participants[0]: mix subscribe is
            // Zoom's mixed callback (no user id), and sharing a guest's id made
            // that guest's isolate strip silent (#465).
            subscriptions.Add(new Dictionary<string, object?>
            {
                ["participantId"] = MeetingMixParticipantId,
                ["kind"] = "meeting-audio",
                ["purpose"] = "program",
                ["priority"] = 0
            });
        }

        // A guest can share slides with their camera off. Keep the share outside the
        // camera budget and the speaker director's eligible source set.
        var sharer = participants.FirstOrDefault(person => person["sharingScreen"] is true);
        if (sharer is not null)
        {
            var onProgram = programRoutes.Any(route => route.Mode == "screen-share");
            if (onProgram || zoomScreenShareInputInShow || previewRoutes.Any(route => route.Mode == "screen-share"))
            {
                subscriptions.Add(new Dictionary<string, object?>
                {
                    ["participantId"] = sharer["sdkUserId"],
                    ["kind"] = "screen-share",
                    ["purpose"] = onProgram ? "program" : "preview",
                    ["priority"] = 5
                });
            }

            // #1460 owner ruling 2: share audio is ALWAYS in the Program mix while someone
            // shares (not audio-follow-video), so it is subscribed whatever the share routes
            // or Show Inputs are. The A1 "Zoom screen share" strip's fader and mute apply.
            subscriptions.Add(new Dictionary<string, object?>
            {
                ["participantId"] = MeetingMixParticipantId,
                ["kind"] = ScreenShareAudioKind,
                ["purpose"] = "program",
                ["priority"] = 1
            });
        }

        // WHO gets raw video, in what order and at what purpose is ZoomSourceSetPolicy's
        // decision (#478): camera-on sources only, capped, never by roster order.
        for (var index = 0; index < video.Count; index++)
        {
            var candidate = video[index];
            subscriptions.Add(new Dictionary<string, object?>
            {
                ["participantId"] = candidate.ParticipantId,
                ["kind"] = "participant-video",
                ["purpose"] = candidate.Purpose,
                ["priority"] = 10 + index
            });
        }

        // Isolated per-participant AUDIO for the mixer and the per-guest ISO stems: the SAME
        // source set as video (owner ruling, #478, option 1 "sources only"), except that a
        // camera-OFF source keeps its audio — a wall guest with the camera off can still speak.
        // Anyone who is not a source is not subscribed and is inaudible in Program: nothing is
        // on air unless it is an input.
        for (var index = 0; index < audioParticipantIds.Count; index++)
        {
            subscriptions.Add(new Dictionary<string, object?>
            {
                ["participantId"] = audioParticipantIds[index],
                ["kind"] = "participant-audio",
                ["purpose"] = "mix",
                ["priority"] = 40 + index
            });
        }

        return subscriptions;
    }

    private static Dictionary<string, object?> BuildReadiness(BuildInput input)
    {
        var checks = new List<Dictionary<string, object?>>
        {
            Check("sdk-runtime", input.SdkRuntimeReady, "Zoom Meeting SDK runtime",
                input.SdkRuntimeReady ? "Runtime available for spine sync." : "Zoom SDK runtime is not staged."),
            Check("oauth", input.OAuthSignedIn || input.EngineRunning, "OAuth broker",
                input.OAuthSignedIn ? "Signed in with Zoom." : "OAuth sign-in optional for dev joins."),
            Check("raw-video", input.EngineRunning, "Raw participant video",
                input.EngineRunning ? "Raw participant video requested." : "Engine off."),
            Check("raw-audio", input.EngineRunning, "Raw participant audio",
                input.EngineRunning ? "Raw participant audio requested." : "Engine off.")
        };

        var blockers = checks
            .Where(check => check["status"]?.ToString() == "blocked")
            .Select(check => check["detail"]?.ToString() ?? string.Empty)
            .Where(detail => detail.Length > 0)
            .ToList();

        return new Dictionary<string, object?>
        {
            ["status"] = blockers.Count > 0 ? "blocked" : "ready",
            ["platform"] = "windows",
            ["sdkVersion"] = input.SdkVersion,
            ["checks"] = checks,
            ["blockers"] = blockers,
            ["warnings"] = Array.Empty<string>(),
            ["summary"] = blockers.Count > 0
                ? "Zoom SDK media path blocked."
                : "Zoom SDK media path ready for spine sync."
        };
    }

    private static Dictionary<string, object?> Check(
        string id,
        bool ready,
        string label,
        string detail) =>
        new()
        {
            ["id"] = id,
            ["status"] = ready ? "ready" : "blocked",
            ["label"] = label,
            ["detail"] = detail
        };
}
