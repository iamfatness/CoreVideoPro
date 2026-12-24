using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Contracts;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>
/// Builds media-core-sync command batches from production context.
/// Mirrors <c>src/engine/nativeMediaCoreCommands.ts</c>.
/// </summary>
public static class MediaCoreCommandBuilder
{
    public static NativeMediaCoreCommand BuildAudioMonitorControlCommand(
        MediaCoreAudioMonitorWire monitor, ControlOperationIdentity operation) =>
        Command("set-audio-monitor-control", new Dictionary<string, object?>
        {
            ["operationId"] = operation.OperationId,
            ["authorityEpoch"] = operation.AuthorityEpoch,
            ["expectedRevision"] = operation.ExpectedRevision,
            ["enabled"] = monitor.Enabled,
            ["deviceId"] = monitor.DeviceId,
            ["deviceName"] = monitor.DeviceName,
            ["volume"] = Math.Clamp(monitor.Volume, 0, 1)
        });

    public static NativeMediaCoreCommand BuildAudioRouteControlCommand(
        MediaCoreAudioRouteWire route, ControlOperationIdentity operation) =>
        Command("set-audio-route-control", new Dictionary<string, object?>
        {
            ["operationId"] = operation.OperationId,
            ["authorityEpoch"] = operation.AuthorityEpoch,
            ["expectedRevision"] = operation.ExpectedRevision,
            ["sourceId"] = route.SourceId,
            ["busId"] = route.BusId,
            ["enabled"] = route.Enabled,
            ["gainDb"] = route.GainDb
        });

    public static IReadOnlyList<NativeMediaCoreCommand> BuildSyncCommands(MediaCoreProductionSyncContext context)
    {
        var commands = new List<NativeMediaCoreCommand>();
        if (context.TakeTransition is { } transition)
        {
            commands.Add(BuildTakeTransitionCommand(transition));
        }

        commands.AddRange([
            BuildZoomSourceRosterCommand(context.Participants),
            BuildActiveSpeakerCommand(context.Participants),
            BuildScreenShareCommand(context.Participants),
            BuildSceneGraphCommand(context.ActiveSceneId, context.SceneRoutes, context.SceneBackground, context.TilesLayer),
            BuildPreviewSceneCommand(
                context.PreviewSceneId ?? context.ActiveSceneId,
                context.PreviewSceneRoutes,
                context.PreviewSceneBackground,
                context.PreviewColorGrade,
                context.PreviewTilesLayer),
            BuildMultiviewLayoutCommand(
                context.MultiviewSources,
                context.MultiviewCanvasWidth,
                context.MultiviewCanvasHeight,
                context.MultiviewColumns,
                context.MultiviewRows),
            BuildColorGradeCommand(context.ColorGrade),
            Command("set-director-policy", new Dictionary<string, object?>
            {
                ["preferScreenShare"] = context.DirectorPolicy.PreferScreenShare,
                ["panelGuestThreshold"] = Math.Clamp(context.DirectorPolicy.PanelGuestThreshold, 2, 10)
            })
        ]);
        commands.AddRange(BuildSourcePolicyCommands(context.SourcePolicies));
        if (context.BarsToneLevelDbfs is { } barsToneLevel)
        {
            commands.Add(Command("set-bars-tone", new Dictionary<string, object?> { ["levelDbfs"] = barsToneLevel }));
        }
        commands.AddRange([
            BuildOutputProfileCommand(context.CanvasOutputProfile),
            BuildSrtIngestSourcesCommand(context.SrtIngestSources),
            BuildRtmpIngestSourcesCommand(context.RtmpIngestSources),
            BuildBrandKitCommand(context.BrandKit),
            BuildAudioMixCommand(context),
            BuildAudioMonitorCommand(context.AudioMonitor),
            BuildAudioRoutingMatrixCommand(context),
            BuildCaptureAudioSourcesCommand(context.CaptureAudioSources),
            BuildVirtualCameraCommand(context)
        ]);

        commands.AddRange(BuildOverlayCommands(context.Graphics, context.LowerThirdKey,
            context.BrandKit.LowerThirdAppearance?.ShowLogo==true ? context.BrandKit.LogoAssetPath : null));
        commands.AddRange(BuildCaptionCommands(context.CaptionText, context.CaptionSpeaker));
        commands.AddRange(BuildAudioReturnOutputCommands(context));

        if (context.ScanVstPlugins)
        {
            // VST host P1: one-shot plugin discovery (the core spawns
            // corevideo-plugin-host --scan off-thread and publishes
            // audioMixSession.pluginHost).
            commands.Add(Command("scan-vst-plugins", new Dictionary<string, object?>()));
        }

        var mediaPlaybackCommand = BuildMediaPlaybackCommand(context);
        if (mediaPlaybackCommand is not null)
        {
            commands.Add(mediaPlaybackCommand);
        }

        var outputCommand = BuildOutputCommand(context);
        if (outputCommand is not null)
        {
            commands.Add(Command("prepare-encoder-session", new Dictionary<string, object?>
            {
                ["reason"] = "Production outputs armed."
            }));
        }

        // Recording owns the file-writer generation. Arm/finalize it before the
        // repeated program-output assertion so scene/Preview/Take sync cannot
        // open a throwaway Program/ISO generation and immediately replace it.
        commands.AddRange(BuildRecordingCommands(context));

        if (outputCommand is not null)
        {
            commands.Add(outputCommand);
            commands.Add(Command("start-encoder-session", new Dictionary<string, object?>()));
        }
        else
        {
            commands.Add(Command("stop-encoder-session", new Dictionary<string, object?>
            {
                ["reason"] = "Outputs disabled in production state."
            }));
        }
        return commands;
    }

    public static NativeMediaCoreCommand BuildTakeTransitionCommand(MediaCoreTakeTransitionWire transition)
    {
        var fields = new Dictionary<string, object?>
        {
            ["operationId"] = transition.OperationId,
            ["revision"] = transition.Revision,
            ["mode"] = transition.Mode,
            ["durationMs"] = transition.DurationMs,
            ["direction"] = transition.Direction,
            ["dipColor"] = transition.DipColor
        };
        if (transition.GraphicsLayout is { } guard)
        {
            fields["graphicsLayout"] = new
            {
                coreEpoch = guard.CoreEpoch,
                sceneId = guard.SceneId,
                previewRevision = guard.PreviewRevision,
                keepProgramScene = guard.KeepProgramScene,
                playOutOthers = guard.PlayOutOthers,
                cues = guard.Cues.Select(cue => new { instanceId = cue.InstanceId, cueRevision = cue.CueRevision }).ToArray()
            };
        }
        return Command("begin-take-transition", fields);
    }

    public static NativeMediaCoreCommand BuildSceneGraphCommand(
        string sceneId,
        IReadOnlyList<MediaCoreSceneRouteWire> routes,
        MediaCoreSceneBackgroundWire? background = null,
        MediaCoreTilesLayerWire? tiles = null) =>
        Command("load-scene-graph", new Dictionary<string, object?>
        {
            ["sceneId"] = sceneId,
            ["background"] = SerializeSceneBackground(background),
            ["routes"] = routes.Select(SerializeSceneRoute).ToList(),
            ["tiles"] = SerializeTilesLayer(tiles)
        });

    /// <summary>
    /// Builds <c>set-preview-scene</c> — the PREVIEW composite bus. Mirrors load-scene-graph
    /// (same route/background shape) plus a scene-level colorGrade, so the core composites the
    /// full previewed scene into its own shared texture. The core signature-dedups repeated
    /// sends and skips the extra composite for single-passthrough previews.
    /// </summary>
    public static NativeMediaCoreCommand BuildPreviewSceneCommand(
        string sceneId,
        IReadOnlyList<MediaCoreSceneRouteWire> routes,
        MediaCoreSceneBackgroundWire? background = null,
        MediaCoreColorGradeWire? colorGrade = null,
        MediaCoreTilesLayerWire? tiles = null) =>
        Command("set-preview-scene", new Dictionary<string, object?>
        {
            ["sceneId"] = sceneId,
            ["background"] = SerializeSceneBackground(background),
            ["colorGrade"] = colorGrade is null
                ? null
                : new Dictionary<string, object?>
                {
                    ["lut"] = colorGrade.Lut,
                    ["exposure"] = colorGrade.Exposure,
                    ["contrast"] = colorGrade.Contrast,
                    ["saturation"] = colorGrade.Saturation,
                    ["temperature"] = colorGrade.Temperature,
                    ["advanced"] = colorGrade.Advanced
                },
            ["routes"] = routes.Select(SerializeSceneRoute).ToList(),
            ["tiles"] = SerializeTilesLayer(tiles)
        });

    /// <summary>
    /// T1 core wall: the "tiles" node (layerId/order/members/style — see
    /// <c>MediaCoreTilesLayerWire</c>). Instance bounds use rect.w/h, matching the
    /// native wall parser; member layout remains native-owned.
    /// </summary>
    private static Dictionary<string, object?>? SerializeTilesLayer(MediaCoreTilesLayerWire? tiles) =>
        tiles is null
            ? null
            : new Dictionary<string, object?>
            {
                ["layerId"] = tiles.LayerId,
                ["order"] = tiles.Order,
                ["rect"] = tiles.Rect is { } wallRect ? new Dictionary<string, object?> { ["x"] = wallRect.X, ["y"] = wallRect.Y, ["w"] = wallRect.Width, ["h"] = wallRect.Height } : null,
                ["opacity"] = tiles.Opacity,
                ["transparentBackground"] = tiles.TransparentBackground,
                ["members"] = tiles.Members,
                ["overrides"] = tiles.Overrides?.ToDictionary(p => p.Key, p => new Dictionary<string, object?>
                {
                    ["rect"] = p.Value.Rect is { } rect ? new Dictionary<string, object?>
                        { ["x"] = rect.X, ["y"] = rect.Y, ["w"] = rect.Width, ["h"] = rect.Height } : null,
                    ["cropLeftPercent"] = p.Value.CropLeftPercent, ["cropRightPercent"] = p.Value.CropRightPercent, ["z"] = p.Value.Z
                }),
                ["style"] = new Dictionary<string, object?>
                {
                    ["tileAspect"] = tiles.TileAspect,
                    ["customAspectRatio"] = tiles.CustomAspectRatio,
                    ["gutterPercent"] = tiles.GutterPercent,
                    ["marginPercent"] = tiles.MarginPercent,
                    ["backgroundColor"] = tiles.BackgroundColor,
                    ["backgroundSourceId"] = tiles.BackgroundSourceId,
                    ["borderShape"] = tiles.BorderShape,
                    ["borderColor"] = tiles.BorderColor,
                    ["borderThickness"] = tiles.BorderThickness,
                    ["cornerRadius"] = tiles.CornerRadius,
                    ["glowColor"] = tiles.GlowColor,
                    ["glowSize"] = tiles.GlowSize,
                    ["glowIntensity"] = tiles.GlowIntensity,
                    ["glowSoftness"] = tiles.GlowSoftness,
                    ["animateLayout"] = tiles.AnimateLayout,
                    ["animationDurationMs"] = tiles.AnimationDurationMs,
                    ["fillMode"] = tiles.FillMode,
                    ["nameEachTile"] = tiles.NameEachTile
                }
            };

    private static Dictionary<string, object?>? SerializeSceneBackground(MediaCoreSceneBackgroundWire? background) =>
        background is null
            ? null
            : new Dictionary<string, object?>
            {
                ["mediaAssetId"] = background.MediaAssetId,
                ["mediaAssetName"] = background.MediaAssetName,
                ["mediaAssetKind"] = background.MediaAssetKind,
                ["mediaAssetPath"] = background.MediaAssetPath
                // `playing` is NOT sent. A scene background always LOOPS, and a
                // loop is live on either bus by construction (#535 slice 3b,
                // MediaCore::syncMediaTransportsDesired); the core stopped
                // reading the field and the shell hard-coded it to true, so it
                // was pure noise on the wire. `MediaCoreSceneBackgroundWire.Playing`
                // survives only so callers do not have to change.
            };

    private static Dictionary<string, object?> SerializeSceneRoute(MediaCoreSceneRouteWire route)
    {
        var payload = new Dictionary<string, object?>
        {
            ["routeId"] = route.RouteId,
            ["mode"] = route.Mode,
            // #764: no audioRole. The core stores it on SceneRouteState and never reads it; the
            // role is applied shell-side (SceneRoutingService: isolated routes drive ISO audio).
            ["participantId"] = route.ParticipantId,
            ["personId"] = route.PersonId,
            ["captureDeviceId"] = route.CaptureDeviceId,
            ["fitMode"] = route.FitMode,
            ["borderStyle"] = route.BorderStyle,
            ["borderColor"] = route.BorderColor,
            ["borderThickness"] = route.BorderThickness,
            ["sourceScale"] = route.SourceScale,
            ["sourceOffsetX"] = route.SourceOffsetX,
            ["sourceOffsetY"] = route.SourceOffsetY,
            ["opacity"] = route.Opacity,
            ["workspaceAuthored"] = route.WorkspaceAuthored,
            // #764: no ptz{zoom,pan,tilt}. The core has no reader; sourceScale/sourceOffsetX/Y
            // above are the fields it applies.
            ["mediaAssetId"] = route.MediaAssetId,
            ["mediaAssetName"] = route.MediaAssetName,
            ["mediaAssetKind"] = route.MediaAssetKind,
            ["mediaAssetPath"] = route.MediaAssetPath,
            // #535 slice 3b: no mediaPlaybackKey, no mediaAssetPlaying. The core decides a
            // media source's transport state from the buses it is on; the route only names
            // the asset and whether the operator marked it a loop.
            ["mediaAssetLoop"] = route.MediaAssetLoop,
            ["colorGrade"] = route.ColorGrade is null
                ? null
                : new Dictionary<string, object?>
                {
                    ["lut"] = route.ColorGrade.Lut,
                    ["exposure"] = route.ColorGrade.Exposure,
                    ["contrast"] = route.ColorGrade.Contrast,
                    ["saturation"] = route.ColorGrade.Saturation,
                    ["temperature"] = route.ColorGrade.Temperature,
                    ["advanced"] = route.ColorGrade.Advanced
                }
        };

        if (route.FramingGlideMs is { } glideMs)
        {
            payload["framingGlideMs"] = Math.Clamp(glideMs, 0, 3000);
        }

        if (route.RectX is not null && route.RectY is not null &&
            route.RectWidth is not null && route.RectHeight is not null)
        {
            payload["rect"] = new Dictionary<string, object?>
            {
                ["x"] = route.RectX,
                ["y"] = route.RectY,
                ["width"] = route.RectWidth,
                ["height"] = route.RectHeight
            };
        }

        if (route.ZIndex is not null)
        {
            payload["zIndex"] = route.ZIndex;
        }

        return payload;
    }

    /// <summary>
    /// Builds <c>set-multiview-layout</c> from the ordered Show Input roster. The core composites
    /// these into ONE shared texture and computes the grid cells itself; cols/rows are advisory.
    /// An empty source list clears the layout (turns the multiview composite pass off).
    /// </summary>
    public static NativeMediaCoreCommand BuildMultiviewLayoutCommand(
        IReadOnlyList<MediaCoreMultiviewSourceWire> sources,
        int canvasWidth,
        int canvasHeight,
        int columns,
        int rows) =>
        Command("set-multiview-layout", new Dictionary<string, object?>
        {
            ["canvasWidth"] = canvasWidth > 0 ? canvasWidth : 1920,
            ["canvasHeight"] = canvasHeight > 0 ? canvasHeight : 1080,
            ["cols"] = columns,
            ["rows"] = rows,
            ["sources"] = sources.Select(source => new Dictionary<string, object?>
            {
                ["sourceId"] = source.SourceId,
                ["kind"] = source.Kind,
                ["participantId"] = source.ParticipantId,
                ["captureDeviceId"] = source.CaptureDeviceId,
                ["mediaAssetId"] = source.MediaAssetId,
                ["slot"] = source.Slot,
                ["label"] = source.Label
            }).ToList()
        });

    /// <summary>
    /// Builds <c>configure-multiviewer</c> from the operator's multiviewer preferences. This carries
    /// the user-chosen layout mode, tile count, and overlay toggles (labels/tally/meters/clock) to
    /// the core, independent of the source roster carried by <c>set-multiview-layout</c>.
    /// </summary>
    public static NativeMediaCoreCommand BuildConfigureMultiviewerCommand(
        string layoutMode,
        int tileCount,
        bool showLabels,
        bool showTally,
        bool showMeters,
        bool showClock) =>
        Command("configure-multiviewer", new Dictionary<string, object?>
        {
            ["layoutMode"] = layoutMode,
            ["tileCount"] = tileCount,
            ["showLabels"] = showLabels,
            ["showTally"] = showTally,
            ["showMeters"] = showMeters,
            ["showClock"] = showClock
        });

    private static NativeMediaCoreCommand BuildZoomSourceRosterCommand(IReadOnlyList<MediaCoreParticipantWire> participants) =>
        Command("set-zoom-source-roster", new Dictionary<string, object?>
        {
            ["sources"] = participants.Select(participant => new
            {
                sourceId = $"participant:{participant.Id}",
                participantId = participant.Id,
                displayName = participant.Name,
                role = participant.Role,
                breakoutRoomId = participant.BreakoutRoomId,
                breakoutRoomName = participant.BreakoutRoomName,
                hasVideo = !participant.Health.Equals("video-off", StringComparison.Ordinal),
                hasAudio = true,
                isMuted = participant.IsMuted,
                isActiveSpeaker = participant.IsActiveSpeaker,
                isScreenSharing = participant.IsScreenSharing,
                health = participant.Health
            }).ToList()
        });

    private static NativeMediaCoreCommand BuildActiveSpeakerCommand(IReadOnlyList<MediaCoreParticipantWire> participants)
    {
        var activeSpeakerId = participants
            .FirstOrDefault(participant =>
                participant.IsActiveSpeaker &&
                !participant.Health.Equals("video-off", StringComparison.Ordinal))
            ?.Id;

        return Command("set-active-speaker", new Dictionary<string, object?>
        {
            ["participantId"] = activeSpeakerId
        });
    }

    private static NativeMediaCoreCommand BuildScreenShareCommand(IReadOnlyList<MediaCoreParticipantWire> participants)
    {
        var screenShareId = participants
            .FirstOrDefault(participant => participant.IsScreenSharing)
            ?.Id;

        return Command("set-screen-share-source", new Dictionary<string, object?>
        {
            ["participantId"] = screenShareId
        });
    }

    private static NativeMediaCoreCommand BuildColorGradeCommand(MediaCoreColorGradeWire colorGrade) =>
        Command("set-color-grade", new Dictionary<string, object?>
        {
            ["lut"] = colorGrade.Lut,
            ["exposure"] = colorGrade.Exposure,
            ["contrast"] = colorGrade.Contrast,
            ["saturation"] = colorGrade.Saturation,
            ["temperature"] = colorGrade.Temperature,
            ["advanced"] = colorGrade.Advanced
        });

    // #535 slice 4a: one set-source-policy command per entry, ordered by
    // sourceId (ordinal) for determinism. displayName AND dropoutPolicy are
    // both omitted from the payload when null (never sent as an explicit
    // null) — round 2, final review: a policy is Zoom-only this slice, so a
    // capture/media NAME-ONLY entry (DropoutPolicy null) must not send the
    // key at all, or the core's correct refusal for a non-zoom id fires on
    // EVERY sync and permanently degrades programFrame.health.
    private static IEnumerable<NativeMediaCoreCommand> BuildSourcePolicyCommands(
        IReadOnlyDictionary<string, MediaCoreSourcePolicyWire> sourcePolicies) =>
        sourcePolicies.Values
            .OrderBy(policy => policy.SourceId, StringComparer.Ordinal)
            .Select(policy =>
            {
                var payload = new Dictionary<string, object?>
                {
                    ["sourceId"] = policy.SourceId
                };
                if (policy.DropoutPolicy is not null)
                {
                    payload["dropoutPolicy"] = policy.DropoutPolicy;
                }
                if (policy.DisplayName is not null)
                {
                    payload["displayName"] = policy.DisplayName;
                }

                return Command("set-source-policy", payload);
            });

    private static NativeMediaCoreCommand BuildOutputProfileCommand(MediaCoreOutputProfileWire profile) =>
        Command("set-output-profile", new Dictionary<string, object?>
        {
            ["profileId"] = profile.ProfileId,
            ["resolution"] = profile.Resolution,
            ["width"] = profile.Width,
            ["height"] = profile.Height,
            ["fps"] = profile.Fps,
            ["targetBitrateMbps"] = profile.TargetBitrateMbps,
            ["codec"] = profile.Codec
        });

    private static NativeMediaCoreCommand BuildSrtIngestSourcesCommand(IReadOnlyList<MediaCoreSrtIngestSourceWire> sources) =>
        Command("configure-srt-ingest-sources", new Dictionary<string, object?>
        {
            ["sources"] = sources.Select(source => new Dictionary<string, object?>
            {
                ["id"] = source.Id,
                ["deviceId"] = source.DeviceId,
                ["name"] = source.Name,
                ["mode"] = source.Mode,
                ["host"] = source.Host,
                ["port"] = source.Port,
                ["latencyMs"] = source.LatencyMs,
                ["streamId"] = source.StreamId,
                ["passphrase"] = source.Passphrase
            }).ToList()
        });

    private static NativeMediaCoreCommand BuildRtmpIngestSourcesCommand(IReadOnlyList<MediaCoreRtmpIngestSourceWire> sources) =>
        Command("configure-rtmp-ingest-sources", new Dictionary<string, object?>
        {
            ["sources"] = sources.Select(source => new Dictionary<string, object?>
            {
                ["id"] = source.Id,
                ["deviceId"] = source.DeviceId,
                ["name"] = source.Name,
                ["url"] = source.Url
            }).ToList()
        });

    // #764: only what the core applies. logoAssetId/Name/Path had no reader at all; logoText,
    // lowerThirdStyle, captionStyle and defaultOverlayBehavior were stored and echoed back,
    // never rendered. The logo asset reaches the core on the lower-third overlay command
    // (BuildOverlayCommands) and the default-overlay behaviour is applied shell-side.
    private static NativeMediaCoreCommand BuildBrandKitCommand(MediaCoreBrandKitWire brandKit) =>
        Command("set-brand-kit", new Dictionary<string, object?>
        {
            ["name"] = brandKit.Name,
            ["brandColor"] = brandKit.BrandColor,
            ["accentColor"] = brandKit.AccentColor,
            ["backgroundColor"] = brandKit.BackgroundColor,
            ["fontFamily"] = brandKit.FontFamily,
            ["lowerThirdAppearance"] = brandKit.LowerThirdAppearance
        });

    private static NativeMediaCoreCommand BuildAudioMixCommand(MediaCoreProductionSyncContext context) =>
        Command("sync-participant-audio-mix", new Dictionary<string, object?>
        {
            ["limiterEnabled"] = context.AudioLimiterEnabled,
            ["mastering"] = new
            {
                enabled = context.AudioMasteringEnabled,
                targetLufs = context.AudioMasteringTargetLufs,
                ceilingDbfs = context.AudioMasteringCeilingDbfs,
                glueAmount = context.AudioMasteringGlueAmount,
                maxRideDb = context.AudioMasteringMaxRideDb,
                inputGainDb = context.AudioMasteringInputGainDb,
                highPassHz = context.AudioMasteringHighPassHz,
                lowPassHz = context.AudioMasteringLowPassHz,
                lowShelfDb = context.AudioMasteringLowShelfDb,
                presenceDb = context.AudioMasteringPresenceDb,
                highShelfDb = context.AudioMasteringHighShelfDb,
                stereoWidth = context.AudioMasteringStereoWidth,
                // B1 glue dynamics + multiband (master-vst-round2-spec §B1).
                glueRatio = context.AudioMasteringGlueRatio,
                glueAttackMs = context.AudioMasteringGlueAttackMs,
                glueReleaseMs = context.AudioMasteringGlueReleaseMs,
                glueMakeupDb = context.AudioMasteringGlueMakeupDb,
                glueMultiband = context.AudioMasteringGlueMultiband,
                glueBandLowDb = context.AudioMasteringGlueBandLowDb,
                glueBandMidDb = context.AudioMasteringGlueBandMidDb,
                glueBandHighDb = context.AudioMasteringGlueBandHighDb
            },
            ["channels"] = context.AudioMixChannels.Select(channel => new
            {
                participantId = channel.ParticipantId,
                // #764: no inputLevel. The core clamps and stores it but its smart gain uses
                // the level it MEASURES from PCM; echoing the measured level back was a no-op.
                muted = channel.Muted,
                noiseSuppression = channel.NoiseSuppression,
                manualGainDb = channel.ManualGainDb,
                pan = channel.Pan,
                solo = channel.Solo,
                pluginInserts = channel.PluginInserts ?? [],
                insertSettings = channel.InsertSettings ?? new Dictionary<string, Dictionary<string, double>>()
            }).ToList()
        });

    private static NativeMediaCoreCommand BuildAudioMonitorCommand(MediaCoreAudioMonitorWire monitor) =>
        Command("sync-audio-monitor", new Dictionary<string, object?>
        {
            ["enabled"] = monitor.Enabled,
            ["deviceId"] = monitor.DeviceId,
            ["deviceName"] = monitor.DeviceName,
            ["volume"] = Math.Clamp(monitor.Volume, 0, 1)
        });

    private static NativeMediaCoreCommand BuildAudioRoutingMatrixCommand(MediaCoreProductionSyncContext context) =>
        Command("sync-audio-routing-matrix", new Dictionary<string, object?>
        {
            ["sends"] = context.AudioRoutingSends.Select(send => new
            {
                sourceId = send.SourceId,
                busId = send.BusId,
                gainDb = send.GainDb,
                busPluginInserts = send.BusPluginInserts ?? []
            }).ToList(),
            // Bus OUTPUT routing: aux/custom bus mixes summed into fixed buses
            // (subgroup topology). PFL: monitorBusId lets the monitor audition
            // any bus; empty = the normal MON bus.
            ["busSends"] = context.AudioBusSends.Select(send => new
            {
                fromBusId = send.FromBusId,
                toBusId = send.ToBusId,
                gainDb = send.GainDb
            }).ToList(),
            ["monitorBusId"] = context.AudioMonitorListenBusId ?? "",
            // Pre-fader listen: one source id or "" (exactly one at a time; monitor output only).
            ["monitorPflSourceId"] = context.AudioMonitorPflSourceId ?? "",
            // The remote monitor bus "rmon": remote clients' selection only (owner ruling 2026-12-19).
            ["remoteMonitorBusId"] = context.RemoteMonitorBusId ?? "",
            ["remoteMonitorPflSourceId"] = context.RemoteMonitorPflSourceId ?? "",
            // Audio return buses ret-1..ret-4 (#1538, docs/reference/audio-returns.md).
            ["returns"] = context.AudioReturns.Select(ret => new
            {
                busId = ret.BusId,
                mode = ret.Mode,
                exclude = ret.Exclude,
                levelDb = ret.LevelDb,
                muted = ret.Muted
            }).ToList()
        });

    // Audio return device outputs (#1538 spec 6.2): level-triggered, one command per row; a core restart re-opens them.
    internal static IEnumerable<NativeMediaCoreCommand> BuildAudioReturnOutputCommands(MediaCoreProductionSyncContext context) =>
        context.AudioReturnOutputs.Select(output => Command("set-audio-return-output", new Dictionary<string, object?>
        {
            ["busId"] = output.BusId,
            ["deviceId"] = output.DeviceId,
            ["deviceName"] = output.DeviceName,
            ["enabled"] = output.Enabled
        }));

    private static NativeMediaCoreCommand BuildCaptureAudioSourcesCommand(IReadOnlyList<MediaCoreCaptureAudioSourceWire> sources) =>
        Command("sync-capture-audio-sources", new Dictionary<string, object?>
        {
            ["sources"] = sources.Select(source => new
            {
                captureDeviceId = source.CaptureDeviceId,
                audioDeviceId = source.AudioDeviceId,
                audioDeviceName = source.AudioDeviceName,
                audioSourceKind = source.AudioSourceKind,
                nativeAudioDeviceId = source.NativeAudioDeviceId,
                audioDriverName = source.AudioDriverName,
                embedded = source.Embedded,
                audioSyncOffsetMs = source.AudioSyncOffsetMs
            }).ToList()
        });

    private static IEnumerable<NativeMediaCoreCommand> BuildOverlayCommands(
        IReadOnlyList<MediaCoreGraphicWire> graphics,
        MediaCoreLowerThirdKeyWire? lowerThirdKey,string? lowerThirdLogoPath)
    {
        if (lowerThirdKey is { Enabled: true } && !string.IsNullOrWhiteSpace(lowerThirdKey.SourceName))
        {
            yield return Command("set-overlay-asset", new Dictionary<string, object?>
            {
                ["overlayId"] = "key:lower-third",
                ["text"] = lowerThirdKey.SourceName,
                ["position"] = "lower-third",
                ["enabled"] = true,
                ["sourceId"] = lowerThirdKey.SourceId,
                ["sourceName"] = lowerThirdKey.SourceName,
                ["imageUri"] = lowerThirdLogoPath ?? "",
                ["title"] = lowerThirdKey.Title,
                ["org"] = lowerThirdKey.Org,
                ["keyPosition"] = lowerThirdKey.Position,
                ["keyPhase"] = lowerThirdKey.Phase,
                ["buildInMs"] = Math.Clamp(lowerThirdKey.BuildInMs, 50, 2000),
                ["buildOutMs"] = Math.Clamp(lowerThirdKey.BuildOutMs, 50, 2000),
                ["keyer"] = "downstream"
            });
        }
        else
        {
            yield return Command("set-overlay-asset", new Dictionary<string, object?>
            {
                ["overlayId"] = "key:lower-third",
                ["text"] = string.Empty,
                ["position"] = "lower-third",
                ["enabled"] = false,
                ["keyPhase"] = "hidden",
                ["buildInMs"] = 250,
                ["buildOutMs"] = 200,
                ["keyer"] = "downstream"
            });
        }

        foreach (var graphic in graphics)
        {
            // Lower thirds have one canonical keyed overlay above. Older UI
            // paths also store a generic lower-third graphic as show intent;
            // sending that as a second enabled asset made one TAKE visibly
            // build in twice. Explicitly retire the generic asset while its
            // enabled flag continues to drive the canonical key's intent.
            var isCanonicalLowerThirdIntent =
                graphic.Kind.Equals("lower-third", StringComparison.OrdinalIgnoreCase);
            yield return Command("set-overlay-asset", new Dictionary<string, object?>
            {
                ["overlayId"] = graphic.Id,
                ["text"] = graphic.Text,
                ["position"] = graphic.Position,
                ["enabled"] = graphic.Enabled && !isCanonicalLowerThirdIntent
            });
        }
    }

    // #767: no set-caption-enabled. The shell never had a control that could send false (the
    // automation "Captions" toggle drives the caption GRAPHIC, not the core's track), so the
    // command only restated the core's default on every sync.
    // P1 final review C1: the shell is the caption's only writer, so no text means an explicit clear. The core ignores an
    // empty push, which left a hidden Caption row's band on Program; clear=true takes it off (idempotent in the core).
    internal static IEnumerable<NativeMediaCoreCommand> BuildCaptionCommands(string? captionText, string? captionSpeaker)
    {
        if (string.IsNullOrWhiteSpace(captionText))
        {
            yield return Command("push-caption-cue", new Dictionary<string, object?> { ["clear"] = true });
            yield break;
        }
        yield return Command("push-caption-cue", new Dictionary<string, object?>
        {
            ["text"] = captionText.Trim(),
            ["speaker"] = captionSpeaker,
            ["atMs"] = 0
        });
    }

    public static NativeMediaCoreCommand? BuildMediaPlaybackCommand(MediaCoreProductionSyncContext context)
    {
        if (string.IsNullOrWhiteSpace(context.SelectedMediaAssetId))
        {
            return null;
        }

        return Command("set-media-playback", new Dictionary<string, object?>
        {
            ["mediaAssetId"] = context.SelectedMediaAssetId.Trim(),
            ["mediaAssetName"] = context.SelectedMediaAssetName?.Trim() ?? string.Empty,
            ["mediaAssetKind"] = context.SelectedMediaAssetKind?.Trim() ?? string.Empty,
            ["mediaAssetPath"] = context.SelectedMediaAssetPath?.Trim() ?? string.Empty
        });
    }

    /// <summary>
    /// The operator's ONE-SHOT media transport gesture (#535 slice 3b): pause or play one
    /// asset's source on the core, right now. It is deliberately NOT part of the repeating
    /// production sync — that channel carries persisted DESIRED state and re-asserts it every
    /// tick, which would re-pause a clip the core had since resumed. Send it once, through the
    /// bridge's single-command path, and re-arm it if backpressure skips it.
    /// </summary>
    public static NativeMediaCoreCommand BuildMediaTransportCommand(string mediaAssetId, string action) =>
        Command("set-media-transport", new Dictionary<string, object?>
        {
            ["mediaAssetId"] = mediaAssetId?.Trim() ?? string.Empty,
            ["action"] = action
        });

    private static NativeMediaCoreCommand? BuildOutputCommand(MediaCoreProductionSyncContext context)
    {
        if (!context.Recording && !context.Streaming && !context.NdiOutput)
        {
            return null;
        }

        var destinations = new List<string>();
        if (context.Recording)
        {
            destinations.Add("recording");
        }

        if (context.Streaming)
        {
            destinations.AddRange(context.StreamDestinations.Where(destination => !string.IsNullOrWhiteSpace(destination)));
        }

        if (context.NdiOutput)
        {
            destinations.AddRange(context.NdiDestinations.Where(destination => !string.IsNullOrWhiteSpace(destination)));
        }

        if (destinations.Count == 0)
        {
            return null;
        }

        return Command("start-program-output", new Dictionary<string, object?>
        {
            ["destinations"] = destinations.Distinct(StringComparer.Ordinal).ToList(),
            ["streamOutputProfile"] = OutputProfilePayload(context.StreamOutputProfile),
            ["recordingOutputProfile"] = OutputProfilePayload(context.RecordingOutputProfile),
            ["destinationSettings"] = context.StreamDestinationSettings.Select(destination => new Dictionary<string, object?>
            {
                ["id"] = destination.Id,
                ["label"] = destination.Label,
                ["protocol"] = destination.Protocol,
                ["url"] = destination.Url,
                ["streamKey"] = destination.StreamKey,
                ["mode"] = destination.Mode,
                ["host"] = destination.Host,
                ["port"] = destination.Port,
                ["latencyMs"] = destination.LatencyMs,
                ["latencyUs"] = destination.LatencyUs,
                ["passphrase"] = destination.Passphrase,
                ["keyLength"] = destination.KeyLength,
                ["streamId"] = destination.StreamId,
                ["ndiName"] = destination.NdiName,
                ["ndiGroup"] = destination.NdiGroup,
                ["ffmpegBinDirectory"] = destination.FfmpegBinDirectory,
                ["fps"] = destination.Fps,
                ["targetBitrateMbps"] = destination.TargetBitrateMbps,
                ["audioBitrateKbps"] = destination.AudioBitrateKbps,
                ["videoCodec"] = destination.VideoCodec,
                ["encoderMode"] = destination.EncoderMode,
                ["keyframeIntervalSeconds"] = destination.KeyframeIntervalSeconds,
                ["rateControl"] = destination.RateControl,
                ["h264Profile"] = destination.H264Profile,
                ["bFrames"] = destination.BFrames,
                ["allowEnhancedRtmp"] = destination.AllowEnhancedRtmp
            }).ToList(),
            ["isoParticipantIds"] = context.Recording
                ? context.RecordingTargets.IsoParticipantIds
                : Array.Empty<string>(),
            ["isoSourceIds"] = context.Recording
                ? (IReadOnlyList<string>)(context.RecordingTargets.IsoSourceIds ?? [])
                : Array.Empty<string>()
        });
    }

    private static IEnumerable<NativeMediaCoreCommand> BuildRecordingCommands(MediaCoreProductionSyncContext context)
    {
        // Warm the actual recording workload while idle, before streaming occupies
        // encoder slots. Probes are deliberately suspended during live encoding.
        var targets = context.RecordingTargets;
        var isoSourceIds = (IReadOnlyList<string>)(targets.IsoSourceIds ?? []);
        yield return Command("set-recording-targets", new Dictionary<string, object?>
        {
            ["targetFolder"] = targets.TargetFolder,
            ["filenamePrefix"] = targets.FilenamePrefix,
            ["format"] = targets.Format,
            ["quality"] = targets.Quality,
            ["writeQueueDepth"] = targets.WriteQueueDepth,
            ["targetBitrateMbps"] = context.RecordingOutputProfile.TargetBitrateMbps,
            ["audioBitrateKbps"] = context.RecordingOutputProfile.AudioBitrateKbps,
            ["renderProfile"] = OutputProfilePayload(context.RecordingOutputProfile),
            ["isoParticipantIds"] = targets.IsoParticipantIds,
            ["isoSourceIds"] = isoSourceIds
        });

        if (!context.Recording)
        {
            yield return Command("stop-recording-session", new Dictionary<string, object?>
            {
                ["reason"] = "Recording disabled in production state."
            });
            yield break;
        }

        // Session-id suffix: prefer the canonical ISO selection, else the legacy bare ids,
        // else "program" (program-only). Sanitized so a `capture:<id>` never breaks the id.
        //
        // SORTED, deliberately: the core dedups repeated start-recording-session by
        // sessionId, and the resolver emits ids in ROSTER order — so a roster flap
        // that merely REORDERED the same selection minted a "different" session and
        // restarted the writer mid-recording (live meeting 2026-08-09: a burst of
        // 1-second recording shards while the roster settled). Sorting makes the
        // session identity order-insensitive; a genuine selection CHANGE still
        // produces a new id and restarts (which is how ISO writers re-arm).
        var isoSuffixSource = isoSourceIds.Count > 0
            ? isoSourceIds
            : (IReadOnlyList<string>)targets.IsoParticipantIds;
        var isoSuffix = isoSuffixSource.Count > 0
            ? string.Join("-", isoSuffixSource
                .Select(id => id.Replace(':', '-'))
                .OrderBy(id => id, StringComparer.Ordinal))
            : "program";
        var sessionId = $"{targets.FilenamePrefix}-{isoSuffix}";

        yield return Command("start-recording-session", new Dictionary<string, object?>
        {
            ["sessionId"] = sessionId,
            ["targetFolder"] = targets.TargetFolder,
            ["filenamePrefix"] = targets.FilenamePrefix,
            ["format"] = targets.Format,
            ["quality"] = targets.Quality,
            ["writeQueueDepth"] = targets.WriteQueueDepth,
            ["targetBitrateMbps"] = context.RecordingOutputProfile.TargetBitrateMbps,
            ["audioBitrateKbps"] = context.RecordingOutputProfile.AudioBitrateKbps,
            ["renderProfile"] = OutputProfilePayload(context.RecordingOutputProfile),
            ["isoParticipantIds"] = targets.IsoParticipantIds,
            ["isoSourceIds"] = isoSourceIds
        });
    }

    private static Dictionary<string, object?> OutputProfilePayload(MediaCoreOutputProfileWire profile) =>
        new()
        {
            ["profileId"] = profile.ProfileId,
            ["resolution"] = profile.Resolution,
            ["width"] = profile.Width,
            ["height"] = profile.Height,
            ["fps"] = profile.Fps,
            ["targetBitrateMbps"] = profile.TargetBitrateMbps,
            ["audioBitrateKbps"] = profile.AudioBitrateKbps,
            ["codec"] = profile.Codec
        };

    private static NativeMediaCoreCommand BuildVirtualCameraCommand(MediaCoreProductionSyncContext context) =>
        // #764: no width/height/fps. The core pins the virtual camera to the DLL's fixed
        // 1920x1080@60 media type and documents that it ignores any size the shell sends.
        Command("sync-virtual-camera", new Dictionary<string, object?>
        {
            ["on"] = context.VirtualCameraEnabled,
            ["mirror"] = context.VirtualCameraMirror,
            ["framerEnabled"] = context.VirtualCameraFramerEnabled,
            ["deviceName"] = context.VirtualCameraDeviceName
        });

    /// <summary>Root-level <c>set-remote-video-output</c> request (CVP Remote video over WHIP,
    /// docs/reference/remote-video-whip.md). <paramref name="bearerToken"/> goes on the wire only;
    /// the caller must never log this dictionary. Disabled requests carry no URL or token.</summary>
    public static Dictionary<string, object?> BuildRemoteVideoOutputRequest(
        string id,
        bool enabled,
        string? whipUrl,
        string? bearerToken,
        int fps,
        int videoKbps,
        IReadOnlyList<string> tracks)
    {
        var request = new Dictionary<string, object?>
        {
            ["id"] = id,
            ["type"] = "set-remote-video-output",
            ["enabled"] = enabled
        };
        if (!enabled) return request;
        request["whipUrl"] = whipUrl;
        if (!string.IsNullOrEmpty(bearerToken)) request["bearerToken"] = bearerToken;
        request["fps"] = fps;
        request["videoKbps"] = videoKbps;
        request["tracks"] = tracks.ToArray();
        return request;
    }

    private static NativeMediaCoreCommand Command(string type, IReadOnlyDictionary<string, object?> payload) =>
        new()
        {
            Type = type,
            ExtensionData = payload.ToDictionary(
                pair => pair.Key,
                pair => JsonSerializer.SerializeToElement(pair.Value))
        };
}
