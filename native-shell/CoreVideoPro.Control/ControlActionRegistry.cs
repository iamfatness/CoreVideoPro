namespace CoreVideoPro.Control;

/// <summary>The authoritative, transport-agnostic catalog of every remotely-invocable action.
/// This is the single source of truth the OSC/HTTP transports validate against and the
/// Bitfocus Companion module is generated from (see <see cref="ControlManifest"/>).
///
/// Action ids are hand-authored and STABLE (never derived from C# method names), so the
/// remote API contract does not break when the ViewModel is refactored. A <see
/// cref="IControlSurface"/> implementation maps each id onto the actual VM command/property.
/// </summary>
public static class ControlActionRegistry
{
    // ---- The switcher lease's graphics allow-list (owner ruling 2026-12-20; third review of #1500) ------------
    // Exempt: overlay play in, play out and take out, and Q&A. Everything else in graphics is covered: authoring, templates, cues,
    // ties, slots, clocks and data change what Show or the next Take does, and an allow-list fails closed.
    // Every native graphics request carries these (GraphicsCommandRequest.Common).
    private static readonly ControlExemptField[] RequestEnvelope =
        [new("schemaVersion"), new("requestId"), new("clientId"), new("coreEpoch")];
    private static readonly ControlExemptField[] InstanceUpdateContent =
        [.. RequestEnvelope, new("instanceId"), new("expectedRevision"), new("target", ["program"]), new("fields")];
    // Owner ruling 2026-12-20: scoreboard and clocks are GFX's too, values only (never configure, layout, ties or which graphic is on air).
    private static readonly string[] ClockTransport = ["start", "pause", "resume", "reset"];
    // The native clock on its instance: start, pause, resume and reset only (configure changes how it reads: covered).
    private static readonly ControlExemptField[] NativeClockValues =
        [.. RequestEnvelope, new("instanceId"), new("expectedRevision"), new("action", ClockTransport)];
    private static readonly ControlExemptField[] ScoreboardValues = [new("rowId"), new("home"), new("away"), new("period")];
    private static readonly ControlExemptField[] PlaylistClockTransport = [new("rowId"), new("action", ClockTransport)];
    private static readonly ControlExemptField[] GameClockSample = [new("rowId"), new("remainingMilliseconds"), new("running")];


    private static readonly IReadOnlyList<ControlAction> AllActions = BuildActions();

    private static readonly IReadOnlyDictionary<string, ControlAction> ById =
        AllActions.ToDictionary(action => action.Id, StringComparer.Ordinal);

    public static IReadOnlyList<ControlAction> Actions => AllActions;

    public static bool TryGet(string actionId, out ControlAction action) => ControlCatalog.StaticOnly.TryGet(actionId, out action);

    public static bool Contains(string actionId) => ControlCatalog.StaticOnly.Contains(actionId);

    /// <summary>Validates and coerces raw positional args (as delivered by a transport) against
    /// the action's param schema. Returns the coerced values, or an error string. Extra trailing
    /// args are ignored; missing REQUIRED args are an error; optional missing args are null.</summary>
    public static bool TryBind(
        string actionId,
        IReadOnlyList<object?> rawArgs,
        out IReadOnlyList<object?> bound,
        out string? error) => ControlCatalog.StaticOnly.TryBind(actionId, rawArgs, out bound, out error);

    private static readonly ControlParam[] None = System.Array.Empty<ControlParam>();

    private static IReadOnlyList<ControlAction> BuildActions()
    {
        var s = ControlParamType.String;
        var i = ControlParamType.Int;
        var d = ControlParamType.Double;
        var b = ControlParamType.Bool;

        return new List<ControlAction>
        {
            // ---- Zoom session -----------------------------------------------------------
            new("zoom.join", "Join Zoom", "Join a Zoom meeting through the embedded Meeting SDK.",
                new[]
                {
                    new ControlParam("meetingUrl", s, true, "Zoom meeting URL or ID"),
                    new ControlParam("displayName", s, false, "Optional participant display name"),
                    new ControlParam("webinar", b, false, "Join as a webinar attendee")
                }),
            new("zoom.speaker.status", "Speaker director status", "Read the directed shot, candidate, previous speaker, manual hold and timing.") { ReadOnly = true },
            new("zoom.speaker.hold", "Hold a guest", "Hold a show guest on all active-speaker layers, including Program.",
                new[] { new ControlParam("participantId", s, true, "Current Zoom guest ID") }),
            new("zoom.speaker.exclude", "Exclude guest from active speaker", "Exclude this meeting guest from all active-speaker layers.",
                new[] { new ControlParam("participantId", s, true, "Current Zoom guest ID") }),
            new("zoom.speaker.include", "Allow guest in active speaker", "Remove an individual meeting exclusion.",
                new[] { new ControlParam("participantId", s, true, "Current Zoom guest ID") }),
            new("zoom.speaker.follow", "Resume speaker follow", "Release the manual hold on active-speaker layers."),
            new("zoom.speaker.timing", "Set speaker timing", "Set speech stability and minimum shot duration for active-speaker layers.",
                new[] { new ControlParam("sensitivityMs", i, true, "0–10000 ms"), new ControlParam("holdMs", i, true, "0–30000 ms") }),
            new("zoom.share.cue", "Cue Zoom share", "Cue the first scene with a visible Zoom share to Preview."),
            new("zoom.leave", "Leave Zoom", "Leave the current embedded Zoom meeting."),

            // ---- Transport --------------------------------------------------------------
            new("transport.ftb.toggle", "Fade to Black", "Fade Program video to black or back in over 300 ms. Audio and output sessions continue."),
            new("transport.ftb.set", "Set Fade to Black", "Set Program blackout; repeated identical requests do not reverse the fade.",
                new[] { new ControlParam("enabled", b, true) }),
            new("transport.take", "Take", "Cut/transition Preview to Program."),
            new("transport.transition.set", "Set transition", "Set the Take transition (cut/fade/dip/wipe/smart-move) and, optionally, its time. Positional [mode, durationMs] or one JSON object {type, durationMs}. Cut, fade, dip and wipe take 0-5000 ms (default 300); Smart move takes 300 | 500 | 750 | 1000.",
                new[] { new ControlParam("mode", s, true, "cut | fade | dip | wipe | smart-move, or JSON {\"type\":\"fade\",\"durationMs\":500}"), new ControlParam("durationMs", i, false, "0-5000 ms; Smart move: 300 | 500 | 750 | 1000") }),
            new("transport.cut", "Cut", "Cut Preview to Program now, whatever transition is selected. The selected transition is unchanged."),
            new("transport.auto", "Auto", "Run the selected transition from Preview to Program (the same as Take)."),
            new("transport.record.toggle", "Record toggle", "Toggle recording."),
            new("transport.record.set", "Record set", "Start or stop recording explicitly.",
                new[] { new ControlParam("on", b, true) }),
            new("transport.stream.toggle", "Stream toggle", "Toggle streaming."),
            new("transport.stream.set", "Stream set", "Start or stop streaming explicitly.",
                new[] { new ControlParam("on", b, true) }),
            new("transport.stream.rtmp.configure", "Configure RTMP destination", "Save RTMP/RTMPS settings without starting streaming. Refused while streaming or transitioning; omitted key retains the saved key, empty clears it.",
                new[] { new ControlParam("enabled", b), new ControlParam("protocol", s), new ControlParam("serverUrl", s), new ControlParam("streamKey", s, false) }),
            new("transport.stream.srt.configure", "Configure SRT destination", "Save SRT settings without starting streaming. Refused while streaming or transitioning; omitted passphrase retains it, empty clears it.",
                new[] { new ControlParam("enabled", b), new ControlParam("mode", s), new ControlParam("host", s), new ControlParam("port", s),
                    new ControlParam("latencyMs", s), new ControlParam("streamId", s), new ControlParam("keyLength", s), new ControlParam("passphrase", s, false) }),
            new("transport.ndi.toggle", "NDI toggle", "Toggle NDI output. Independent of streaming; refused (and left off) when the NDI settings are invalid."),
            new("transport.ndi.set", "NDI set", "Turn NDI output on or off explicitly. Independent of streaming; turning on is refused (and NDI left off) when the NDI settings are invalid.",
                new[] { new ControlParam("on", b, true) }),
            new("transport.ndi.graphicsKey.set", "NDI graphics key", "Turn the NDI graphics key (fill+key: on-air graphics only, BGRA with straight alpha) on or off. It rides with NDI output; omitted name keeps the current one, empty uses \"<NDI program name> Graphics\".",
                new[] { new ControlParam("on", b, true), new ControlParam("name", s, false, "NDI source name for the key") }),
            new("transport.engine.toggle", "Engine toggle", "Toggle the capture engine on/off."),
            new("transport.engine.set", "Engine set", "Turn the capture engine on or off explicitly.",
                new[] { new ControlParam("on", b, true) }),
            new("output.canvas.set", "Set canvas", "Set the Program canvas size (1280x720, 1920x1080, 2560x1440 or 3840x2160). Applies live, outputs keep running at their own render sizes; refused for a size this machine's canvas picker does not offer.",
                new[] { new ControlParam("resolution", s, true, "WIDTHxHEIGHT") }),
            new("transport.virtualcam.toggle", "Virtual camera toggle", "Toggle the virtual camera output."),
            new("transport.virtualcam.set", "Virtual camera set", "Turn the virtual camera on or off explicitly.",
                new[] { new ControlParam("on", b, true) }),
            new("transport.virtualcam.mirror.set", "Virtual camera mirror", "Mirror the virtual camera output horizontally.",
                new[] { new ControlParam("on", b, true) }),
            new("transport.virtualcam.name.set", "Virtual camera name", "Set the virtual camera's display name (blank keeps the default).",
                new[] { new ControlParam("name", s, false) }),

            // ---- Scenes / view ----------------------------------------------------------
            new("scene.select", "Select scene", "Cue a scene to Preview by id. Unknown scene fails and changes nothing; reply includes previewSceneId when applied.",
                new[] { new ControlParam("sceneId", s, true) }),
            new("scene.cueWithRoutes", "Cue scene with routes",
                "Cue a scene to Preview and point named routes at Show Input slots. JSON object: routeId → slot number or null (empty box). Unknown scene, route or slot fails and changes nothing. Reply includes previewSceneId when applied.",
                new[]
                {
                    new ControlParam("sceneId", s, true),
                    new ControlParam("routes", s, true, "JSON object {\"ohg-host\":1,\"ohg-box-1\":null}")
                }),
            new("scene.route.set", "Set scene route",
                "Cue a scene to Preview and point one named route at a Show Input slot. Unknown scene, route or slot fails and changes nothing. Reply includes previewSceneId when applied.",
                new[]
                {
                    new ControlParam("sceneId", s, true),
                    new ControlParam("routeId", s, true, "Route id on that scene (for example ohg-host)"),
                    new ControlParam("slot", i, true, "Show Input slot 1-16")
                }),
            new("scene.route.framing.set", "Frame a scene route",
                "Set one route's framing: scale 1-4 and offsets -1..1 (SourceScale, SourceOffsetX, SourceOffsetY). JSON {sceneId, routeIndex (or routeId), scale, offsetX, offsetY, glideMs?: 0-3000, scope?: scene|source}. scope source frames every route showing the same source. A scene on Program changes on air at once, easing over glideMs; a scene on Preview changes in Preview. Unknown scene or route is refused.",
                new[] { new ControlParam("request", s, true, "JSON {\"sceneId\":\"interview\",\"routeIndex\":0,\"scale\":1.4,\"offsetX\":0.1,\"offsetY\":-0.2,\"glideMs\":800}") }),
            new("scene.list", "List scenes",
                "Read the scene rail in the operator's order (id, name, layout, key: the scene's Remote TD hotkey q..p or \"\", which stays with the scene when it is reordered; hidden multiview-solo scenes excluded) with previewSceneId and activeSceneId. Changes nothing; reply carries data. Catalog scenes can be removed (#1070), so check here before cueing one by id.") { ReadOnly = true },
            new("scene.restoreStarters", "Restore starter scenes",
                "Re-add any removed catalog scene (intro, interview, speaker-slides, panel, closing) at its catalog position with fresh starter routes. Existing scenes, Program and Preview are untouched."),
            new("scene.dynamicGallery.create", "Create CoreVideo Tiles",
                "Create a dynamic CoreVideo Tiles scene and cue it to Preview."),
            new("scene.tiles.autofill.set", "Tiles automatic fill", "Set automatic roster fill for the Tiles scene in Preview.",
                new[] { new ControlParam("enabled", b, true) }),
            new("scene.tiles.slot.assign", "Assign Tiles slot", "Assign a canonical source id to a Preview Tiles slot; blank source clears the assignment.",
                new[] { new ControlParam("slot", d, true, "Integer 1-64"), new ControlParam("sourceId", s, false) }),
            new("scene.tiles.exclusion.set", "Tiles never show", "Exclude or allow a canonical source id in the Preview Tiles scene.",
                new[] { new ControlParam("sourceId", s, true), new ControlParam("excluded", b, true) }),
            new("scene.tiles.background.set", "Tiles background", "Set Preview Tiles color and optional live source. Scene media background remains available beneath it.",
                new[] { new ControlParam("color", s, true), new ControlParam("sourceId", s, false) }),
            new("scene.tiles.override.set", "Pin and crop tile", "Pin a Preview tile rectangle (0-1), set left/right crop percentages and order (0-63). Other tiles fill the largest remaining rectangle.",
                new[] { new ControlParam("sourceId", s, true), new ControlParam("x", d, true), new ControlParam("y", d, true),
                    new ControlParam("width", d, true), new ControlParam("height", d, true), new ControlParam("cropLeft", d, true),
                    new ControlParam("cropRight", d, true), new ControlParam("order", d, true) }),
            new("scene.tiles.override.clear", "Clear tile override", "Return a Preview tile to automatic grid positioning and crop.",
                new[] { new ControlParam("sourceId", s, true) }),
            new("scene.tiles.crop.set", "Crop a tile left/right",
                "Set one Tiles member's left/right source crop (0-45 % each) in the Tiles scene on Preview, keeping its pin and order; saved with the scene like the Tiles editor. JSON {sceneId, sourceId, cropLeft, cropRight}. sceneId must be the Tiles scene in Preview. Unknown scene or member is refused.",
                new[] { new ControlParam("request", s, true, "JSON {\"sceneId\":\"wall\",\"sourceId\":\"zoom:42\",\"cropLeft\":12.5,\"cropRight\":4}") }),
            new("scene.tiles.names.set", "Participant names", "Enable or disable participant names for the Preview scene. Applies immediately if the scene is also on Program, otherwise on the next cut.",
                new[] { new ControlParam("enabled", b, true) }),
            new("tiles.hands.pin", "Pin on hands wall", "Pin a person (label Host, Reader or free text, may be blank) on a raised-hands Tiles wall; saved with the scene. The same person again relabels. A scene that is unknown or not a hands wall is refused. Replies {message}.",
                new[] { new ControlParam("sceneId", s, true), new ControlParam("label", s, false), new ControlParam("displayName", s, true) }),
            new("tiles.hands.unpin", "Unpin from hands wall", "Remove a pinned person from a raised-hands Tiles wall.",
                new[] { new ControlParam("sceneId", s, true), new ControlParam("displayName", s, true) }),
            new("tiles.hands.move", "Reorder hands wall pin", "Move a pinned person to a new place (index from 0, clamped) in a raised-hands Tiles wall's pinned order.",
                new[] { new ControlParam("sceneId", s, true), new ControlParam("displayName", s, true), new ControlParam("index", d, true, "Integer, 0 = first") }),
            new("tiles.hands.add", "Add to hands wall", "Add a person to every raised-hands wall for this show, until removed or the meeting changes.",
                new[] { new ControlParam("displayName", s, true) }),
            new("tiles.hands.remove", "Remove from hands wall", "Remove an added person, or a Mukana person for the current question only, by wall key (see tiles.hands.state).",
                new[] { new ControlParam("key", s, true) }),
            new("tiles.hands.state", "Hands wall state", "List everyone the raised-hands wall considered, as [{key, name, label, reason, sourceId, seated}]. A scene that is unknown or not a hands wall is refused.",
                new[] { new ControlParam("sceneId", s, true) }) { ReadOnly = true },
            new("mukana.names.set", "Use Mukana names on screen", "Turn on-screen names from Mukana registrations on or off (default on). Typed Sources names always win. On air, a changed name waits for Update. Replies {message}.",
                new[] { new ControlParam("enabled", b, true) }),
            new("mukana.names.state", "Mukana names state", "Replies {enabled, connected, registryCount, inputs:[{sourceId, slot, zoomName, name, title, origin (typed|mukana|zoom), pin, how (linked|pin-in-name|null)}]}.",
                System.Array.Empty<ControlParam>()) { ReadOnly = true },
            new("view.setMode", "Set view mode", "Set the operator view (program/preview/program-preview/multiview); programPreview is accepted as a legacy alias.",
                new[] { new ControlParam("mode", s, true, ViewModeContract.SupportedModes) }),

            new("media.rundown.load", "Load Volt clip", "Refresh the local media bin and return the staged clip's source id.",
                [new ControlParam("clip", s, true, "Staged clip key")]),
            new("media.rundown.preview", "Preview Volt clip", "Cue a staged clip to a named scene route on Preview.",
                [new ControlParam("clip", s, true, "Staged clip key"), new ControlParam("scene", s, true, "Scene id"),
                 new ControlParam("route", s, false, "Route id; optional in a scene with one eligible route")]),
            new("media.rundown.take", "Take Volt clip", "Take the specified staged clip when it is still on Preview.",
                [new ControlParam("clip", s, true, "Staged clip key"), new ControlParam("scene", s, true, "Scene id"),
                 new ControlParam("route", s, false, "Route id; optional in a scene with one eligible route")]),

            // ---- Show Inputs ------------------------------------------------------------
            new("input.assign", "Assign input", "Assign a source to a Show Input slot (1-16).",
                new[]
                {
                    new ControlParam("slot", i, true, "1-16"),
                    new ControlParam("sourceId", s, true, "zoom:<pid> | capture:<id> | media:<id>")
                }),
            new("source.capture.online.set", "Connect or take capture offline", "Use the existing capture device controls. Taking a device offline unassigns its inputs; native video readiness remains separately observed.",
                new[] { new ControlParam("sourceId", s, true, "capture:<deviceId>"), new ControlParam("online", b, true) }),
            new("input.unassign", "Unassign show input", "Clear only this input through the same operator command; the source remains available for reassignment.",
                new[] { new ControlParam("slot", i, true) }),
            new("input.name", "Name input source", "Set the display name override for a Show Input's source (blank resets).",
                new[]
                {
                    new ControlParam("slot", i, true, "1-16"),
                    new ControlParam("name", s, false)
                }),
            new("source.dropout.set", "Source on dropout", "Set what a source shows when it stops delivering (hold last frame or black). Zoom-only this slice.",
                new[]
                {
                    new ControlParam("sourceId", s, true, "zoom:<pid>"),
                    new ControlParam("policy", s, true, "hold | black")
                }),
            new("input.preview", "Input to Preview", "Put one Show Input full-frame on Preview (the multiviewer tile click). JSON {slot: 1-16} or the slot number. An empty slot is refused.",
                new[] { new ControlParam("request", s, true, "JSON {\"slot\":3} or 3") }),
            new("input.program", "Input to Program", "Put one Show Input full-frame straight on Program: input.preview, then a cut. An empty slot is refused.",
                new[] { new ControlParam("request", s, true, "JSON {\"slot\":3} or 3") }),
            new("input.inShow.set", "Input in-show", "Add/remove a Show Input slot from the show.",
                new[]
                {
                    new ControlParam("slot", i, true, "1-16"),
                    new ControlParam("on", b, true)
                }),

            // ---- Graphics / overlays ----------------------------------------------------
            new("graphics.lowerThird.toggle", "Lower-third toggle", "Show or hide the Graphics playlist's Guest row for the Program subject.") { Switcher = false, TargetChecked = true },
            new("graphics.lowerThird.set", "Lower-third set", "Show or hide the Graphics playlist's Guest row for the Program subject explicitly.",
                new[] { new ControlParam("on", b, true) }) { Switcher = false, TargetChecked = true },
            new("graphics.caption.set", "Set caption", "Set the caption text (and optional speaker).",
                new[]
                {
                    new ControlParam("text", s, true),
                    new ControlParam("speaker", s, false)
                }),
            new("graphics.graphic.toggle", "Toggle graphic", "Same as graphics.row.toggle: graphicId is a Graphics playlist row id. Hide the row when it is on Program, else Show it. An unknown id is refused.",
                new[] { new ControlParam("graphicId", s, true) }) { Switcher = false, TargetChecked = true },
            new("graphics.automation.configure", "Configure graphics rules", "Save scoped native graphics rules without arming them.",new[] {new ControlParam("request",s,true,"Versioned JSON graphics request")}),
            new("graphics.automation.control", "Control graphics automation", "Select mode, arm/disarm, hold, resume or hide automatic graphics.",new[] {new ControlParam("request",s,true,"Versioned JSON graphics request")}),
            new("graphics.authority.set", "Select graphics authority", "Select the instance authority for a migrated family. \"legacy\" is refused: the legacy lower third was retired in 1.3.",
                new[] {new ControlParam("request", s, true, "Versioned JSON graphics request")}),
            new("graphics.slots.configure", "Configure graphics slots", "Set the show's slot replace timing and whether a Lower third and Tile names hide each other.",
                new[] {new ControlParam("request", s, true, "Versioned JSON graphics request with replaceTiming and lowerThirdSuspendsTileNames")}),
            new("graphics.cut.ties", "Set scene tie entries for the next cut", "Arm (or clear) the suppression of scene-tied graphics for the next cut into a scene; a layout that plays out others uses it.",
                new[] {new ControlParam("request", s, true, "Versioned JSON graphics request with sceneId and suppressEntries")}),
            new("graphics.group.trigger", "Show or hide a graphics slot group", "Show or hide every graphic in a slot group (the Tile names plates) in one atomic command.",
                new[] {new ControlParam("request", s, true, "Versioned JSON graphics request with slotGroup and action (show, hide, hold or follow: hold re-asserts the group hold an operator Hide set, as the console does after a media core restart, refused outside the scenes of the group; follow applies the group's scene ties to the scene on Program now, as the console does after a Participant names change for that scene)")}),
            new("graphics.instance.create", "Create graphic instance", "Create a hidden native graphic; admission is separate from preparation.",
                new[] { new ControlParam("request", s, true, "Versioned JSON graphics request") }),
            new("graphics.instance.update", "Update graphic instance", "Prepare a cue or explicitly update Program without replaying the reveal.",
                new[] { new ControlParam("request", s, true, "Versioned JSON graphics request") }) { Switcher = false, TargetChecked = true, ExemptParam = "request", ExemptFields = InstanceUpdateContent },
            new("graphics.instance.cue", "Cue graphic instance", "Prepare the accepted revision for Preview without changing Program.",
                new[] { new ControlParam("request", s, true, "Versioned JSON graphics request") }),
            new("graphics.instance.trigger", "Trigger graphic instance", "Show after readiness, hide or clear a revision, or pause, resume or restart a Program crawl.",
                new[] { new ControlParam("request", s, true, "Versioned JSON graphics request") }),
            new("graphics.clock.control", "Control graphics clock", "Configure, start, pause, resume or reset the native clock without showing it.",
                new[] { new ControlParam("request", s, true, "Versioned JSON graphics clock request") }) { Switcher = false, TargetChecked = true, ExemptParam = "request", ExemptFields = NativeClockValues },
            new("graphics.instance.remove", "Remove graphic instance", "Remove a hidden native graphic instance.",
                new[] { new ControlParam("request", s, true, "Versioned JSON graphics request") }),
            new("graphics.program.clear", "Clear native graphic instances", "Cancel pending native instance reveals and hide their Program layers.",
                new[] { new ControlParam("request", s, true, "Versioned JSON graphics request; explicit channel all") }),
            new("graphics.template.install", "Import graphics template", "Queue bounded native validation. Read templateInstalls for completion; admission is not installation.",
                new[] { new ControlParam("request", s, true, "Versioned JSON request with a manifest string or a local packagePath archive") }),
            new("graphics.template.remove", "Remove graphics template version", "Remove one installed non-built-in template version no instance uses. Built-ins and in-use versions are refused.",
                new[] { new ControlParam("request", s, true, "Versioned JSON graphics request with templateId and templateVersion") }),
            new("graphics.template.list", "Observe graphics templates", "Read the native versioned catalog and import results without changing graphics.",
                new[] { new ControlParam("request", s, true, "Versioned JSON graphics request") }) { ReadOnly = true },

            new("graphics.template.select", "Select private graphics template", "Browse an installed template without creating a cue or changing Program.",
                new[] { new ControlParam("templateId", s, true), new ControlParam("version", i, true) }),
            new("graphics.cue.create", "Create hidden graphics cue", "Create and select a hidden cue from an installed template and its current private draft. Does not Show.",
                new[] { new ControlParam("templateId", s, true), new ControlParam("version", i, true), new ControlParam("scope", s, true, "global | scene"), new ControlParam("sceneId", s, false) }),
            new("graphics.studio.assign", "Assign lower third to Studio", "Retired in 1.3: always refused (\"Studio look assignment was retired in 1.3. Add the design to Show graphics instead.\"). Lower thirds play from the Graphics playlist's Guest row.",
                new[] { new ControlParam("followProgramSource", b, true) }),
            new("graphics.image.import", "Import local graphics image", "Verify a PNG/JPEG and browse it privately as a full-canvas graphic. Does not create a cue or show it.",
                new[] { new ControlParam("path", s, true) }),

            new("graphics.logo.import", "Upload graphic logo", "Verify a PNG/JPEG and apply it to the selected private logo draft. Does not Cue, Show or Update Program.",
                new[] { new ControlParam("path", s, true) }),

            new("graphics.cue.select", "Select graphics cue", "Select an existing cue for private editing.",
                new[] { new ControlParam("instanceId", s, true) }),
            new("graphics.cue.action", "Apply graphics cue action", "Use the selected workspace cue: cue, show, hide, or update. Each is explicit.",
                new[] { new ControlParam("action", s, true, "cue | show | hide | update") }),
            new("graphics.cue.save", "Save graphics cue", "Save the selected private cue with pinned template and image references.",
                new[] { new ControlParam("name", s, true) }),
            new("graphics.saved.restore", "Restore saved graphics cue", "Restore an unbound saved cue hidden; Cue and Show remain explicit.",
                new[] { new ControlParam("savedId", s, true) }),

            // ---- Graphics playout (issue #1076). Ids are the contract shared by the Graphics tab
            // buttons, the F-key router and Companion; never rename. Play In = take the graphic to
            // Program, To Preview = cue it (rides the next Take), Play Out = hide. --------------
            new("graphics.playlist.list", "List graphics playlist", "Read the playlist rows and the guest entries bound to Show Inputs. Changes nothing; reply carries data.") { ReadOnly = true },
            new("graphics.playlist.row.set", "Save graphics playlist row", "Add or replace one playlist row from its JSON (id, kind, name, hotkey, playOutAfterMs, templateId, templateVersion, fields, style, followSources, showClock). Program and Preview are unchanged.",
                new[] { new ControlParam("rowJson", s, true, "JSON object of one playlist row") }),
            new("graphics.playlist.clock", "Playlist clock transport", "Start, pause, resume or reset a countdown. A saved countdown can run before its graphic is shown.",
                new[] { new ControlParam("rowId", s, true), new ControlParam("action", s, true, "start | pause | resume | reset") }) { Switcher = false, TargetChecked = true, ExemptFields = PlaylistClockTransport },
            new("graphics.playlist.clock.sync", "Sync game clock", "Set remaining milliseconds and running state from one game-clock sample. Keeps the graphic on its current bus.",
                new[] { new ControlParam("rowId", s, true), new ControlParam("remainingMilliseconds", i, true), new ControlParam("running", b, true) }) { Switcher = false, TargetChecked = true, ExemptFields = GameClockSample },
            new("graphics.scoreboard.set", "Set scoreboard", "Set absolute home score, away score and period on a scoreboard row. Updates its current airing or cue.",
                new[] { new ControlParam("rowId", s, true), new ControlParam("home", i, true), new ControlParam("away", i, true), new ControlParam("period", s, true) }) { Switcher = false, TargetChecked = true, ExemptFields = ScoreboardValues },
            new("graphics.playlist.row.remove", "Remove graphics playlist row", "Remove one playlist row by id. An instance it already put on air stays until Play Out.",
                new[] { new ControlParam("rowId", s, true) }),
            new("graphics.playlist.hotkey.set", "Set graphics hotkey", "Assign F1..F12 to a playlist row (blank clears). A key already on another row moves to this one.",
                new[] { new ControlParam("rowId", s, true), new ControlParam("key", s, false, "F1..F12 or blank") }),
            // Graphics operate P2: slots. Saving never changes Program; an on-air graphic uses its new slot from its next Show.
            new("graphics.playlist.slot.set", "Set graphics row slot", "Choose the slot a playlist row claims on Show (blank = automatic, the family default) and whether it stacks instead. Program and Preview are unchanged.",
                new[] { new ControlParam("rowId", s, true), new ControlParam("slot", s, false, "blank = automatic, or lower-third | corner-tl | corner-tr | corner-bl | corner-br | scoreboard | ticker | clock | full-screen | free"),
                    new ControlParam("stack", b, false, "Stack instead: neither replaces nor is replaced") }),
            // Graphics operate P3: scene ties. Saving never changes Program; the ties apply from the next cut.
            new("graphics.playlist.ties.set", "Set graphics row scene ties", "Tie a playlist row to scenes: only = it Shows when Program cuts into one of them and Hides when Program cuts away, except = a global row that is held down in them. A blank mode unties the row (All scenes). Program is unchanged; the ties apply from the next cut.",
                new[] { new ControlParam("rowId", s, true), new ControlParam("mode", s, false, "blank = untie, or only | except"),
                    new ControlParam("sceneIds", s, false, "Comma-separated scene ids (1 to 16); required for only and except") }),
            new("graphics.slots.settings.set", "Set graphics slot settings", "Save the show's slot replace timing and whether a Lower third and Tile names hide each other, and send them to the core. Program is unchanged.",
                new[] { new ControlParam("replaceTiming", s, true, "overlap | wait"), new ControlParam("lowerThirdSuspendsTileNames", b, true) }),
            // Graphics operate P5: show graphics file. Neither action changes Program.
            new("graphics.show.export", "Export show graphics", "Write the show's graphics to a .cvpgraphics file in the graphics folder's exports and return its path. Fonts and sign-ins are never included. Program is unchanged.",
                new[] { new ControlParam("fileName", s, false, "A plain file name (.cvpgraphics is added); the file is always written into the graphics folder's exports and never overwrites; blank = a generated name"),
                    new ControlParam("showName", s, false, "1 to 80 characters; default Show graphics"),
                    new ControlParam("rowIds", s, false, "Comma-separated playlist row ids; blank = the whole show"),
                    new ControlParam("withoutFonts", b, false, "Export without the fonts the file cannot carry") }),
            new("graphics.show.import", "Import show graphics", "Preview a .cvpgraphics file from the exports folder (default) or apply it with per-item choices. Apply needs the packageSha256 from the preview, backs up the current show graphics first, and never changes Program.",
                new[] { new ControlParam("path", s, true, "A file name in the graphics folder's exports, or a path inside it; files elsewhere are refused"),
                    new ControlParam("apply", b, false, "true = apply; default is a dry-run preview"),
                    new ControlParam("packageSha256", s, false, "Required when apply: the packageSha256 the preview returned"),
                    new ControlParam("choicesJson", s, false, "{\"items\":{key:add|replace|skip},\"palette\":replace|keep,\"slotSettings\":replace|keep,\"scenes\":{packageSceneId:targetSceneId|drop}}") }),
            new("graphics.playlist.default", "Install default graphics playlist", "Install the five starter rows (guest, title, logo, LIVE bug, sponsor) when no playlist exists. Refused when one exists.",
                new[] { new ControlParam("starterId", s, false, "Show starter id; default is the first starter") }),
            new("graphics.playIn", "Play In graphic", "Take a playlist row to Program: create or refresh its native instance, cue it, show from the cue. Guest rows take sourceId (zoom:/capture:/media:) or default to the current Program subject.",
                new[] { new ControlParam("rowId", s, true), new ControlParam("sourceId", s, false, "Guest rows: bound source id; blank = current Program subject") }) { Switcher = false, TargetChecked = true },
            new("graphics.toPreview", "Graphic to Preview", "Cue a playlist row to Preview; it rides the next Take. Guest rows take sourceId or default to the current Program subject.",
                new[] { new ControlParam("rowId", s, true), new ControlParam("sourceId", s, false, "Guest rows: bound source id; blank = current Program subject") }),
            new("graphics.playOut", "Play Out graphic", "Hide one graphic on Program: by rowId (+sourceId for a guest entry) or by instanceId. Refused when it is not on Program.",
                new[] { new ControlParam("rowId", s, false), new ControlParam("sourceId", s, false), new ControlParam("instanceId", s, false, "Takes precedence over rowId") }) { Switcher = false, TargetChecked = true },
            new("graphics.preview.remove", "Remove graphic from Preview", "Drop one cued graphic from Preview without touching Program.",
                new[] { new ControlParam("instanceId", s, true) }),
            new("graphics.playOutAll", "Play Out all graphics", "Hide every native graphic instance on Program (playlist, design and automatic alike).") { Switcher = false, TargetChecked = true },
            new("graphics.preview.clear", "Clear graphics Preview", "Drop every cued graphic from Preview; Program is unchanged."),
            new("graphics.strip", "Read graphics strip", "Read the on-air strip (onProgram, onPreview, auto, automationMode, automationArmed) from native instance truth. Changes nothing; reply carries data.") { ReadOnly = true },
            // Shot layouts (#1076 slice 2): one button = a scene on Preview plus its graphics, so one Take carries both.
            new("graphics.layout.list", "List shot layouts", "Read the shot layouts (id, name, sceneId, rowIds, hotkey, playOutOthers) and the scenes they may use. Changes nothing; reply carries data.") { ReadOnly = true },
            new("graphics.layout.set", "Save shot layout", "Add or replace one shot layout from its JSON (id, name, sceneId or blank, rowIds, hotkey Shift+F1..Shift+F11 or blank, playOutOthers). Refused when its scene or a row does not exist. A hotkey held by another layout moves here. Program and Preview are unchanged.",
                new[] { new ControlParam("layoutJson", s, true, "JSON object of one shot layout") }),
            new("graphics.layout.remove", "Remove shot layout", "Remove one shot layout by id. Program and Preview are unchanged.",
                new[] { new ControlParam("layoutId", s, true) }),
            new("graphics.layout.cue", "Cue shot layout", "Select the layout's scene to Preview and cue its playlist rows to Preview, so the next Take carries the picture and the graphics. PlayOutOthers layouts also play out Program graphics the layout does not carry. Refused whole when the scene or a row is missing.",
                new[] { new ControlParam("layoutId", s, true) }),
            new("graphics.layout.take", "Cue and Take shot layout", "graphics.layout.cue followed by the ordinary Take. A layout with no scene and no rows (Clean) only plays out.",
                new[] { new ControlParam("layoutId", s, true) }),
            // Studio graphics rail (P1): the per-row toggle, Update on air and the rail's other controls. Never confirm: confirmation is UI-only.
            new("graphics.row.toggle", "Toggle graphic", "Hide the row when any instance of it is on Program, else Show it (Play In). Guest rows take sourceId like graphics.playIn. A names list hides the visible name; the next toggle shows the next name.",
                new[] { new ControlParam("rowId", s, true), new ControlParam("sourceId", s, false, "Guest rows: bound source id; blank = current Program subject") }) { Switcher = false, TargetChecked = true },
            new("graphics.row.update", "Update graphic on air", "Put a row's edited text on Program without replaying its entrance. A row that is already up to date succeeds and changes nothing. Refused when the row is not on Program or its design changed (Show it again).",
                new[] { new ControlParam("rowId", s, true) }) { Switcher = false, TargetChecked = true },
            new("graphics.show.next", "Show next graphic", "Step through the Studio rail's Show list in playlist order: hide the graphic the last step showed if it is still on Program, then show the next one. After the last graphic it hides that one and says \"End of the Show list.\"; the next step starts at the first again. A refusal stops the step at that graphic. Refused while the media core reconnects.") { Switcher = false, TargetChecked = true },
            new("graphics.tileNames.fixName", "Fix tile name", "Set the Sources name of a person on this show so their tile name plate reads it. Name is 1-128 characters. An unknown source is refused. Changes nothing on Program: a plate on air takes it with Update.",
                new[] { new ControlParam("sourceId", s, true), new ControlParam("name", s, true) }),
            new("graphics.tileNames.person.set", "Show or hide a tile name", "Show (true) or hide (false) one person's plate on a Tile names row. A hidden person keeps no plate until shown again. A row that is not a Tile names row is refused.",
                new[] { new ControlParam("rowId", s, true), new ControlParam("sourceId", s, true), new ControlParam("shown", b, true) }),
            new("graphics.palette.updateOnAir", "Update palette on air", "Carry the show palette to every graphic on Program without replaying entrances."),
            new("graphics.layout.cancel", "Cancel shot layout", "Cancel the shot layout that is cueing or preparing. Program is unchanged."),
            new("graphics.data.publish", "Publish graphics data", "Publish the row's staged local data revision to the graphics that bind it.",
                new[] { new ControlParam("rowId", s, true) }),
            // Q&A and Headline rows (#1424): the ids keep their old names for Companion buttons; the shell runs them on the playlist's feed rows.
            // Q&A queue (remote protocol v0). With a Mukana source connected, a new question waits unapproved (owner ruling
            // 2026-11-14: the operator approves each one) and approval loads it onto the Q&A row. Without one, the row's local queue runs.
            new("qa.list", "List Q&A questions", "Read the Q&A questions: {items: [{id, text, who, approved}], currentId, nextId}. Changes nothing; reply carries data.") { ReadOnly = true },
            new("qa.approve", "Approve Q&A question", "Approve a waiting Mukana question: it becomes the Q&A row's text (not shown). A typed question is already approved. JSON {id} or the id.",
                new[] { new ControlParam("request", s, true, "JSON {\"id\":\"q-3\"} or q-3") }) { Switcher = false, TargetChecked = true },
            new("qa.in", "Show Q&A question", "Show the Q&A row on Program. With an id, that question goes onto the row first; without, the current or next approved one. JSON {id?} or the id.",
                new[] { new ControlParam("request", s, false, "JSON {\"id\":\"q-3\"}, q-3 or blank") }) { Switcher = false, TargetChecked = true },
            new("qa.next", "Next Q&A question", "Put the next approved question on the Q&A row. On air the row changes at once (Update, no entrance replay); off air it is shown.") { Switcher = false, TargetChecked = true },
            new("qa.out", "Hide Q&A question", "Hide the Q&A row.") { Switcher = false, TargetChecked = true },
            new("ohg.gfx.question.in", "Show Q&A question", "Show the Q&A question row on Program. It never approves a question; an empty row is refused.") { Switcher = false, TargetChecked = true },
            new("ohg.gfx.question.out", "Hide Q&A question", "Hide the Q&A question row.") { Switcher = false, TargetChecked = true },
            new("ohg.gfx.headline.in", "Show headline", "Show the Headline row on Program.") { Switcher = false, TargetChecked = true },
            new("ohg.gfx.headline.out", "Hide headline", "Hide the Headline row.") { Switcher = false, TargetChecked = true },

            // ---- Audio ------------------------------------------------------------------
            new("audio.zoomMode.set", "Zoom audio mode", "Choose independently routed ISO stems or Zoom's combined fallback mix.",
                new[] { new ControlParam("mode", s, true, "perGuestIso | programMix") }) { Switcher = false },
            new("audio.monitor.set", "Audio monitor", "Enable/disable the audio monitor.",
                new[] { new ControlParam("on", b, true),
                    new ControlParam("authorityEpoch", s, false),
                    new ControlParam("expectedRevision", d, false),
                    new ControlParam("operationId", s, false) }) { Switcher = false },
            new("settings.programBuffer.set", "Program buffer depth", "Save 2 or 3 frames for the next app launch. Does not change the running buffer. Read saved/session/restart state from /state.",
                [new("frames", ControlParamType.Double, Description: "Exactly 2 or 3; fractional values are rejected.")]),
            new("audio.monitor.volume", "Monitor volume", "Set the audio monitor volume (0.0-1.0).",
                new[] { new ControlParam("volume", d, true, "0.0-1.0"),
                    new ControlParam("authorityEpoch", s, false),
                    new ControlParam("expectedRevision", d, false),
                    new ControlParam("operationId", s, false) }) { Switcher = false },
            new("audio.route.set", "Audio crosspoint", "Set one source-to-bus route at an expected core revision. Read audioRouteAuthorityEpoch and audioRouteRevision from /state.",
                new[] { new ControlParam("sourceId", s, true),
                    new ControlParam("busId", s, true),
                    new ControlParam("enabled", b, true),
                    new ControlParam("gainDb", d, true, "-60 to +10 dB"),
                    new ControlParam("authorityEpoch", s, true),
                    new ControlParam("expectedRevision", d, true),
                    new ControlParam("operationId", s, true) }) { Switcher = false },
            new("audio.strip.set", "Set A1 strip", "Partial update of one mixer strip: JSON {sourceId, faderDb?: -24..24, mute?, pan?: -1..1}. solo is refused (solo-in-place cuts Program; listen with the monitor instead) and so is trimDb (the mixer has one gain stage). Screen-share audio is locked in the mix.",
                new[] { new ControlParam("request", s, true, "JSON {\"sourceId\":\"p1\",\"faderDb\":-3,\"mute\":false}") }) { Switcher = false },
            new("audio.monitor.source.set", "A1 monitor source", "What the A1 monitor carries: pgm (the normal monitor mix), pfl:<sourceId> (that strip pre-fader, monitor only; never Solo, never Program), aux-1, aux-2 or another bus id. JSON {source} or the source.",
                new[] { new ControlParam("request", s, true, "JSON {\"source\":\"aux-1\"} or aux-1") }) { Switcher = false },
            new("audio.masterLimiter.set", "Master limiter", "Enable/disable the master limiter.",
                new[] { new ControlParam("on", b, true) }) { Switcher = false },
            new("audio.mastering.set", "Mastering", "Enable/disable the master-bus mastering chain.",
                new[] { new ControlParam("on", b, true) }) { Switcher = false },
            new("audio.mastering.target", "Mastering target", "Set the mastering loudness target (0=-14 streaming, 1=-16 podcast, 2=-23 broadcast).",
                new[] { new ControlParam("index", i, true, "0-2") }) { Switcher = false },
            new("audio.vst.scan", "Scan VST3 plug-ins", "Scan and validate installed VST3 plug-ins in isolated host processes.") { Switcher = false },

            // ---- Multiview --------------------------------------------------------------
            new("multiview.layout.set", "Multiview layout", "Set the multiview layout mode.",
                new[] { new ControlParam("mode", s, true, "grid | pgmPvwTop | pgmPvwLarge | pgmPvwSide") }),
            new("multiview.tileCount.set", "Multiview tiles", "Set the multiview source tile count.",
                new[] { new ControlParam("count", i, true, "1-16") }),
            new("multiview.showLabels.set", "Multiview labels", "Toggle multiview labels.",
                new[] { new ControlParam("on", b, true) }),
            new("multiview.showTally.set", "Multiview tally", "Toggle multiview tally borders.",
                new[] { new ControlParam("on", b, true) }),
            new("multiview.showMeters.set", "Multiview meters", "Toggle multiview audio meters.",
                new[] { new ControlParam("on", b, true) }),
            new("multiview.showClock.set", "Multiview clock", "Toggle the multiview clock.",
                new[] { new ControlParam("on", b, true) }),

            // ---- Switcher lease (remote protocol v0). Answered by ControlSession, never the surface. -----------
            new("control.lease.acquire", "Take the switcher", "Hold the switcher lease. Succeeds when it is free or already yours; the operator at the CVP machine always succeeds. While held, every switcher action (the manifest Switcher flag: everything that changes Program composition or the next Take) fails with lease-held for other remote clients; reads, audio, overlay graphics, Q&A and the lease actions do not.") { Switcher = false },
            new("control.lease.release", "Release the switcher", "Free the switcher lease. A remote client can release only its own; the operator at the CVP machine can release any.") { Switcher = false },
            new("control.lease.takeover", "Take over the switcher", "Take the switcher lease from whoever holds it. Always succeeds and shows in state.lease on every surface.") { Switcher = false },

            // ---- Panelist tally (#1426) -------------------------------------------------
            new("tally.enabled.set", "Panelist tally page", "Turn the panelist tally page (tally.iamfatness.us) on or off. Uses the show name and tally key saved in Settings > Tally. Off sends one \"off\" so the page reads TALLY OFF. The state is in GET /state tally {enabled, status, sentStatus, viewers, lastSentAgeMs, program, preview, known}: status is the link, sentStatus the last status handed to the publisher.",
                new[] { new ControlParam("on", b, true) }),

            // ---- Account and licence (platform phase 2, contract P3) ----------------------
            new("account.renew", "Check licence now", "Ask for one licence renewal now (Settings > Account > Check now). Returns at once with data {started:true}, or {started:false, reason} where reason is unavailable | loading | not-signed-in | in-progress; the outcome (account-locked when another CoreVideo Pro holds this PC's account) lands in GET /state account.lastRenewal. The state is in GET /state account {signedIn, org, show, product, kind, tier, leaseExpires, renewAfter, lastRenewal:{at, outcome}, runningTier, watermark, enforcement}. Never changes Program or an output, and never carries a token, credential or code.") { Switcher = false },

            // ---- Operator UI ------------------------------------------------------------
            new("ui.edit.open", "Open editor", "Jump the operator UI to the editor for one object: edit://source/<id> | scene/<id> | graphic-row/<id> | design/<id> | audio/<channel>. Selects and reveals it; never changes Program. Unknown ids are refused.",
                new[] { new ControlParam("target", s, true, "edit://<kind>/<id>") }),
            new("ui.edit.back", "Back from editor", "Return the operator UI to where the last Edit jump started. Refused when there is nothing to go back to."),
            new("ui.graphics.tileNames.design", "Design tile names", "Open the Tile names row's name plate in the Designer: the full plate (default) or the compact plate for small tiles. The linked pair is created from the row's current look the first time. UI only: the row and Program are unchanged until Save to Tile names. Opens first and moves to the Graphics tab only when the plates opened; a refusal (no Tile names row, an install refused) moves nothing and is reported on the graphics status line.",
                new[] { new ControlParam("variant", s, false, "full | compact") }),

            // ---- Automation -------------------------------------------------------------
            new("automation.autoAssignInputs.set", "Auto-assign inputs", "Toggle auto-assigning roster participants to Show Inputs.",
                new[] { new ControlParam("on", b, true) }),
            new("automation.lowerThirds.set", "Auto lower-thirds", "Toggle automation lower-thirds.",
                new[] { new ControlParam("on", b, true) }),
            new("automation.captions.set", "Auto captions (unavailable)", "Legacy compatibility: automatic captions are unavailable. Enabling is rejected; false is a no-op.",
                new[] { new ControlParam("on", b, true) }),

            // ---- Browser sources (BR-1) ---------------------------------------------------
            new("browser.add", "Add browser source", "Add a render-only browser source (browser host process).",
                new[]
                {
                    new ControlParam("url", s, true, "http(s)://, file:// or data: URL"),
                    new ControlParam("width", i, false, "preset width (3840/2560/1920/1280/960, within the GPU tier); default 1920"),
                    new ControlParam("height", i, false, "preset height (1080/720/540); default 1080")
                }),
            new("browser.remove", "Remove browser source", "Remove a browser source by id.",
                new[] { new ControlParam("browserId", s, true, "browser:<n>") }),
            new("browser.reload", "Reload browser source", "Reload a browser source's page by id.",
                new[] { new ControlParam("browserId", s, true, "browser:<n>") }),
        };
    }
}
