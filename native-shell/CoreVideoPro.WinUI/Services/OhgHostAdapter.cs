using System.Text.Json;
using CoreVideoPro.ShowEngine;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// Applies the show engine's host commands to the shell (spec §8), through
/// <see cref="IOhgHostFacade"/>. Task 11 subscribes it to <c>ShowEngineBridge.HostCommand</c>
/// and marshals each call onto the <c>DispatcherQueue</c> — this class assumes it is already on
/// the UI thread and never marshals for itself.
///
/// **Three laws it enforces:**
/// 1. <see cref="ApplyAsync"/> NEVER throws. A malformed argument is a refusal string, not an
///    exception — the engine is a separate process and a protocol drift must not fail-fast a
///    live show (and a throwing <c>TryEnqueue</c> callback kills the process with no managed
///    log; see CLAUDE.md).
/// 2. It never blocks on a task. Takes are async, and <c>.GetAwaiter().GetResult()</c> on the
///    UI thread is a deadlock.
/// 3. In shadow mode (<c>shell.DriveHost == false</c>, the default) every command is recorded to
///    <see cref="ShadowLog"/> and NOTHING on the show is touched. The single exception is
///    <see cref="IOhgHostFacade.ReportStatus"/>, which is operator-visible text rather than show
///    state.
///
/// The <c>log</c> delegate receives every refusal and every status line, so Task 11 can route
/// them into the launch log.
///
/// **Wire shapes** come from <c>show-engine/src/host/stdioHostAdapter.ts</c> (the arg tuples) and
/// <c>protocol.ts</c> (whose <c>mapReplacer</c> serializes any <c>Map</c> as a [key, value] pair
/// array — which is why <c>applyLook</c>'s <c>boxes</c> and <c>setGallery</c>'s cells arrive as
/// arrays of two-element arrays). Field names are read from the engine's own types:
/// <c>LookPlacement</c> (<c>hostAdapter.ts</c>), <c>ProgramSource</c> (<c>contracts.ts</c>),
/// <c>Nameplate</c> (<c>lookDirector.ts</c>), <c>QuestionOverlay</c>
/// (<c>overlayDirector.ts</c>) and <c>HeadlinePayload</c> (<c>hostAdapter.ts</c>).
///
/// **Q&amp;A question and Headline (P1 Task 12).** <c>setQuestion</c>/<c>setHeadline</c> carry DATA plus a visibility
/// REQUEST; the rail rows own what is on air. The adapter forwards data only when it changed, and a show/hide request
/// only on an EDGE of the engine's own request. The engine re-sends both whenever any overlay changes (a nameplate,
/// a vote count), so a level-triggered adapter would re-show a row the operator had hidden; edge-triggered, an
/// operator Hide stands until the engine's request actually goes down and up again. Nothing here touches captions.
/// </summary>
public sealed class OhgHostAdapter
{
    private const int ShadowLogCapacity = 50;

    internal const string GalleryNote = "gallery: cell order not applied (Tiles has no explicit order API)";

    /// <summary>#767: the shell has no per-input lower-third title line, so a nameplate's
    /// `location` is not applied. The facade used to answer that call with a silent SUCCESS;
    /// now the gap is operator-visible, once per adapter lifetime (same shape as
    /// <see cref="GalleryNote"/>), and the name line is still applied. Refusing instead would
    /// make every setNameplates a refusal and drown the real "slot unassigned" ones.</summary>
    internal const string NameplateLocationNote =
        "nameplates: location line not applied (the shell has no per-input lower-third title)";

    private readonly IOhgHostFacade _facade;
    private readonly ShowShellConfig _shell;
    private readonly Action<string> _log;

    private readonly List<string> _shadowLog = new();

    /// <summary>lookId → the preset scene to cue for it. <c>setPreview</c>'s <c>{kind:"look"}</c>
    /// carries only the id, so this is the only place the shell can learn which scene that is.
    ///
    /// <para>SEEDED FROM THE CONFIG at construction, and updated by every <c>applyLook</c>. Both
    /// sources are needed and neither is redundant (Task 13, fix round 1): the engine emits the
    /// <c>setPreview</c> for a look BEFORE the <c>applyLook</c> that first names its preset — same
    /// tick, one <c>seq</c> apart — so an <c>applyLook</c>-only map refused the FIRST cue of every
    /// look on every show, which the cross-process conformance run caught and no single-sided test
    /// could. The config seed answers that first cue; <c>applyLook</c> keeps the map live, so a
    /// look whose preset changed engine-side without a config round trip still resolves.</para></summary>
    private readonly Dictionary<string, string> _lookPresets;

    /// <summary>Reported (preset, sorted missing-route-set) keys — a scene that is simply missing
    /// a route would otherwise repeat its warning on every look change.</summary>
    private readonly HashSet<string> _reportedMissingRoutes = new(StringComparer.Ordinal);

    /// <summary>The last feed data forwarded and the last visibility request seen, per feed (edge detection, see the
    /// class summary). Start empty and hidden, so a show's first all-empty overlay tick forwards nothing.</summary>
    private readonly Dictionary<string, (string Name, string Title, bool Visible)> _feedState = new(StringComparer.Ordinal);

    internal const string QuestionFeed = "ohg.question", HeadlineFeed = "ohg.headline";

    private bool _reportedGalleryNote;
    private bool _reportedNameplateLocationNote;

    /// <param name="lookPresets">lookId → scenePreset, from <c>config.engine.looks[]</c> via
    /// <see cref="ShowConfigLooks.PresetsByLookId"/>. Null or empty is legal (an unconfigured look
    /// is refused at use time, not here) but costs the first cue of each look — see
    /// <see cref="_lookPresets"/>.</param>
    public OhgHostAdapter(
        IOhgHostFacade facade,
        ShowShellConfig shell,
        Action<string> log,
        IReadOnlyDictionary<string, string>? lookPresets = null)
    {
        _facade = facade ?? throw new ArgumentNullException(nameof(facade));
        _shell = shell ?? throw new ArgumentNullException(nameof(shell));
        _log = log ?? throw new ArgumentNullException(nameof(log));
        _lookPresets = lookPresets is null
            ? new Dictionary<string, string>(StringComparer.Ordinal)
            : new Dictionary<string, string>(lookPresets, StringComparer.Ordinal);
    }

    /// <summary>False = shadow mode: commands are recorded, never applied.</summary>
    public bool DriveHost => _shell.DriveHost;

    /// <summary>The newest <see cref="ShadowLogCapacity"/> recorded commands, oldest first.</summary>
    public IReadOnlyList<string> ShadowLog => _shadowLog;

    /// <summary>The most recently recorded command, or null.</summary>
    public string? ShadowLastCommand { get; private set; }

    /// <summary>Apply one host command. Never throws. Returns the refusal text, or null when the
    /// command was applied (possibly partially, with the shortfall reported).</summary>
    public async Task<string?> ApplyAsync(ShowEngineHostCommand command)
    {
        if (command is null)
        {
            return Refuse("unknown host command '<null>'");
        }

        try
        {
            // setGallery is recorded in BOTH modes (spec §8: "recorded to the shadow list
            // regardless of driveHost") — it is the one command 7a cannot apply at all.
            var isGallery = string.Equals(command.Name, "setGallery", StringComparison.Ordinal);
            if (!DriveHost || isGallery)
            {
                Record(command);
            }

            if (isGallery)
            {
                if (!_reportedGalleryNote)
                {
                    _reportedGalleryNote = true;
                    Status(GalleryNote);
                }

                return null;
            }

            if (!DriveHost)
            {
                // Shadow mode: recorded above, nothing else happens. Note that args are not even
                // parsed — shadow mode records what the engine SAID, verbatim.
                return IsKnownCommand(command.Name) ? null : Refuse($"unknown host command '{command.Name}'");
            }

            return command.Name switch
            {
                "assignSlot" => ApplyAssignSlot(command.Args),
                "applyLook" => ApplyLook(command.Args),
                "setPreview" => ApplySetPreview(command.Args),
                "cut" => await ApplyTakeAsync("cut", "cut").ConfigureAwait(true),
                "auto" => await ApplyAutoAsync(command.Args).ConfigureAwait(true),
                "setNameplates" => ApplySetNameplates(command.Args),
                "setQuestion" => await ApplySetQuestionAsync(command.Args).ConfigureAwait(true),
                "setHeadline" => await ApplySetHeadlineAsync(command.Args).ConfigureAwait(true),
                _ => Refuse($"unknown host command '{command.Name}'")
            };
        }
        catch (Exception ex)
        {
            // A protocol drift, a wrong arity, a wrong JSON type — never a crash, never silence.
            return Refuse($"{command.Name}: malformed args: {ex.Message}");
        }
    }

    private static bool IsKnownCommand(string name) => name switch
    {
        "assignSlot" or "applyLook" or "setPreview" or "cut" or "auto" or "setGallery"
            or "setNameplates" or "setQuestion" or "setHeadline" => true,
        _ => false
    };

    // ---- the §8 rows ----------------------------------------------------------------

    private string? ApplyAssignSlot(JsonElement args)
    {
        var slot = RequiredInt(args, 0, "slot");
        var participantId = OptionalString(Arg(args, 1), "participantId");

        return _facade.AssignZoomParticipant(slot, participantId)
            ? null
            : Refuse($"assignSlot: slot {slot} is outside 1..{_facade.ShowInputCount}");
    }

    private string? ApplyLook(JsonElement args)
    {
        var placement = RequiredObject(args, 0, "placement");
        var lookId = RequiredString(placement, "lookId");
        var scenePreset = RequiredString(placement, "scenePreset");

        if (!_facade.SceneExists(scenePreset))
        {
            // Refuse the WHOLE command: a look half-applied onto whatever scene happens to be
            // cued is worse than not applying it.
            return Refuse($"applyLook: preset scene '{scenePreset}' does not exist");
        }

        var routes = RoutesForLook(placement);
        _lookPresets[lookId] = scenePreset;

        var missing = _facade.CueSceneWithRoutes(scenePreset, routes);
        ReportMissingRoutes(scenePreset, missing, $"look '{lookId}': preset '{scenePreset}'");
        return null;
    }

    private string? ApplySetPreview(JsonElement args)
    {
        var source = RequiredObject(args, 0, "source");
        var kind = RequiredString(source, "kind");

        string sceneId;
        var routes = new Dictionary<string, int?>(StringComparer.Ordinal);

        switch (kind)
        {
            case "look":
            {
                var lookId = RequiredString(source, "lookId");
                if (!_lookPresets.TryGetValue(lookId, out var preset))
                {
                    // Neither the config's looks[] nor any applyLook has named a scene for this id.
                    return Refuse($"setPreview: look '{lookId}' has no configured scene preset");
                }

                sceneId = preset;
                break;
            }

            case "slot":
            {
                var slot = RequiredInt(source, "slot");
                if (slot < 1)
                {
                    // The engine's parseProgramSource refuses this too; the adapter parses the
                    // source itself, so it must refuse it here as well rather than trusting.
                    return Refuse("setPreview: slot must be >= 1");
                }

                if (string.IsNullOrEmpty(_shell.Presets.Solo))
                {
                    return Refuse("setPreview: no solo preset configured");
                }

                sceneId = _shell.Presets.Solo!;
                routes["ohg-box-1"] = slot;
                break;
            }

            case "activeSpeaker":
            case "black":
            case "gallery":
            {
                var configured = kind switch
                {
                    "activeSpeaker" => _shell.Presets.ActiveSpeaker,
                    "black" => _shell.Presets.Black,
                    _ => _shell.Presets.Gallery
                };

                if (string.IsNullOrEmpty(configured))
                {
                    return Refuse($"setPreview: no {kind} preset configured");
                }

                sceneId = configured!;
                break;
            }

            default:
                return Refuse($"setPreview: unknown source kind '{kind}'");
        }

        if (!_facade.SceneExists(sceneId))
        {
            return Refuse($"setPreview: preset scene '{sceneId}' does not exist");
        }

        var missing = _facade.CueSceneWithRoutes(sceneId, routes);
        ReportMissingRoutes(sceneId, missing, $"setPreview: preset '{sceneId}'");
        return null;
    }

    private async Task<string?> ApplyTakeAsync(string commandName, string transition)
    {
        if (!_facade.CanTake)
        {
            return Refuse($"{commandName}: take unavailable");
        }

        var ok = await _facade.TakeAsync(transition).ConfigureAwait(true);
        return ok ? null : Refuse($"{commandName}: take refused by the shell");
    }

    private async Task<string?> ApplyAutoAsync(JsonElement args)
    {
        var requested = OptionalString(Arg(args, 0), "transition");
        var transition = requested ?? _shell.DefaultTransition;

        if (!_facade.IsKnownTransition(transition))
        {
            return Refuse($"auto: unknown transition '{transition}'");
        }

        return await ApplyTakeAsync("auto", transition).ConfigureAwait(true);
    }

    private string? ApplySetNameplates(JsonElement args)
    {
        var plates = RequiredArray(args, 0, "plates");
        var unassigned = new List<int>();
        var anyLocation = false;

        foreach (var plate in plates.EnumerateArray())
        {
            var slot = RequiredInt(plate, "slot");
            var name = RequiredString(plate, "name");
            var location = RequiredString(plate, "location");
            anyLocation |= !string.IsNullOrWhiteSpace(location);

            if (!_facade.SetInputDisplayName(slot, name))
            {
                unassigned.Add(slot);
            }
        }

        if (anyLocation && !_reportedNameplateLocationNote)
        {
            _reportedNameplateLocationNote = true;
            Status(NameplateLocationNote);
        }

        if (unassigned.Count == 0)
        {
            return null;
        }

        var ids = string.Join(", ", unassigned);
        return Refuse(unassigned.Count == 1
            ? $"setNameplates: slot {ids} is not assigned"
            : $"setNameplates: slots {ids} are not assigned");
    }

    /// <summary><c>setQuestion(question|null, visible)</c>. An engine built before Task 12 sends one argument (the question
    /// only while it was on screen); without the second argument a question counts as a show request.</summary>
    private Task<string?> ApplySetQuestionAsync(JsonElement args)
    {
        var question = Arg(args, 0);
        var hasQuestion = question.ValueKind is not (JsonValueKind.Null or JsonValueKind.Undefined);
        var text = hasQuestion ? RequiredString(question, "text") : string.Empty;
        var asker = hasQuestion ? RequiredString(question, "askerName") : string.Empty;
        var flag = Arg(args, 1);
        var visible = flag.ValueKind == JsonValueKind.Undefined ? hasQuestion : ReadBool(flag, "visible") && hasQuestion;
        return ApplyFeedAsync("setQuestion", QuestionFeed, text.Trim().Length == 0 ? "" : text,
            text.Trim().Length == 0 || asker.Trim().Length == 0 ? "" : "from " + asker.Trim(), visible);
    }

    /// <summary><c>setHeadline({text, visible})</c>: the headline line goes to the Headline row's name.</summary>
    private Task<string?> ApplySetHeadlineAsync(JsonElement args)
    {
        var headline = RequiredObject(args, 0, "headline");
        var text = RequiredString(headline, "text");
        if (!headline.TryGetProperty("visible", out var flag))
        {
            throw new FormatException("missing 'visible'");
        }

        return ApplyFeedAsync("setHeadline", HeadlineFeed, text, "", ReadBool(flag, "visible") && text.Trim().Length > 0);
    }

    private async Task<string?> ApplyFeedAsync(string command, string feed, string name, string title, bool visible)
    {
        var last = _feedState.TryGetValue(feed, out var state) ? state : (Name: "", Title: "", Visible: false);
        _feedState[feed] = (name, title, visible);

        if (name != last.Name || title != last.Title)
        {
            _facade.OfferFeedData(feed, new Dictionary<string, string>(StringComparer.Ordinal) { ["name"] = name, ["title"] = title });
        }

        if (visible == last.Visible)
        {
            return null;
        }

        var refusal = await _facade.RequestFeedRowAsync(feed, visible).ConfigureAwait(true);
        return refusal is null ? null : Refuse($"{command}: {refusal}");
    }

    // ---- route naming (spec D11) ----------------------------------------------------

    /// <summary>
    /// The route ids a <c>LookPlacement</c> addresses: <c>"ohg-box-&lt;box&gt;"</c> for every box
    /// in the placement, plus <c>"ohg-host"</c> / <c>"ohg-reader"</c> whenever the placement
    /// CARRIES that chair — seated or not. A null value is not "leave it alone", it is
    /// <b>clear it</b>: <c>OhgRouteSlotWriter</c> turns a null slot into Mode None with the
    /// participant/role/spotlight ids cleared, exactly like an empty box.
    ///
    /// <para>An earlier cut wrote a chair key only when the chair was seated, which made a look
    /// with <c>readerSlot: null</c> INHERIT the previous look's reader — the same defect the
    /// "a route to an unassigned slot MUST clear ParticipantId" rule exists for, one level up:
    /// the previous guest stayed on air through a look that does not seat them.</para>
    /// </summary>
    public static IReadOnlyDictionary<string, int?> RoutesForLook(JsonElement placement)
    {
        var routes = new Dictionary<string, int?>(StringComparer.Ordinal);

        if (placement.ValueKind == JsonValueKind.Object
            && placement.TryGetProperty("boxes", out var boxes)
            && boxes.ValueKind == JsonValueKind.Array)
        {
            // A ReadonlyMap<number, number|null> on the wire (protocol.ts mapReplacer):
            // [[box, slot|null], …].
            foreach (var pair in boxes.EnumerateArray())
            {
                if (pair.ValueKind != JsonValueKind.Array || pair.GetArrayLength() < 2)
                {
                    throw new FormatException("boxes entries must be [box, slot|null] pairs");
                }

                var box = ReadInt(pair[0], "box");
                routes[$"ohg-box-{box}"] = ReadOptionalInt(pair[1], "slot");
            }
        }

        AddChair(routes, placement, "hostSlot", "ohg-host");
        AddChair(routes, placement, "readerSlot", "ohg-reader");
        return routes;
    }

    /// <summary>Write the chair's route whenever the placement carries the field AT ALL. The
    /// ABSENCE of the key is the only thing that means "this look does not address that chair";
    /// a present-but-null value means "unseat it", and must reach the route writer as null.</summary>
    private static void AddChair(Dictionary<string, int?> routes, JsonElement placement, string field, string routeId)
    {
        if (placement.ValueKind != JsonValueKind.Object || !placement.TryGetProperty(field, out var value))
        {
            return;
        }

        routes[routeId] = ReadOptionalInt(value, field);
    }

    // ---- shadow log -----------------------------------------------------------------

    /// <summary>The shadow-log line for a command: <c>"&lt;seq&gt; &lt;name&gt;(&lt;args json&gt;)"</c>,
    /// with the args exactly as the engine serialized them.</summary>
    public static string FormatForShadow(ShowEngineHostCommand command)
        => $"{command.Seq} {command.Name}({command.Args.GetRawText()})";

    private void Record(ShowEngineHostCommand command)
    {
        var line = FormatForShadow(command);
        _shadowLog.Add(line);
        if (_shadowLog.Count > ShadowLogCapacity)
        {
            _shadowLog.RemoveRange(0, _shadowLog.Count - ShadowLogCapacity);
        }

        ShadowLastCommand = line;
    }

    // ---- reporting ------------------------------------------------------------------

    private void ReportMissingRoutes(string sceneId, IReadOnlyList<string>? missing, string prefix)
    {
        if (missing is null || missing.Count == 0)
        {
            return;
        }

        var sorted = missing.OrderBy(id => id, StringComparer.Ordinal).ToArray();
        var ids = string.Join(", ", sorted);
        if (!_reportedMissingRoutes.Add($"{sceneId} {ids}"))
        {
            return;
        }

        Status($"{prefix} has no route(s) {ids}");
    }

    private string Refuse(string text)
    {
        _log(text);
        return text;
    }

    private void Status(string line)
    {
        _log(line);
        _facade.ReportStatus(line);
    }

    // ---- argument parsing (every failure becomes "<name>: malformed args: …") --------

    private static JsonElement Arg(JsonElement args, int index)
    {
        if (args.ValueKind != JsonValueKind.Array)
        {
            throw new FormatException($"expected an args array, got {args.ValueKind}");
        }

        return index < args.GetArrayLength() ? args[index] : default;
    }

    private static JsonElement RequiredArg(JsonElement args, int index, string name)
    {
        var value = Arg(args, index);
        if (value.ValueKind == JsonValueKind.Undefined)
        {
            throw new FormatException($"missing '{name}' at index {index}");
        }

        return value;
    }

    private static JsonElement RequiredObject(JsonElement args, int index, string name)
    {
        var value = RequiredArg(args, index, name);
        if (value.ValueKind != JsonValueKind.Object)
        {
            throw new FormatException($"'{name}' must be an object, got {value.ValueKind}");
        }

        return value;
    }

    private static JsonElement RequiredArray(JsonElement args, int index, string name)
    {
        var value = RequiredArg(args, index, name);
        if (value.ValueKind != JsonValueKind.Array)
        {
            throw new FormatException($"'{name}' must be an array, got {value.ValueKind}");
        }

        return value;
    }

    private static int RequiredInt(JsonElement args, int index, string name)
        => ReadInt(RequiredArg(args, index, name), name);

    private static int RequiredInt(JsonElement owner, string field)
    {
        if (owner.ValueKind != JsonValueKind.Object || !owner.TryGetProperty(field, out var value))
        {
            throw new FormatException($"missing '{field}'");
        }

        return ReadInt(value, field);
    }

    private static string RequiredString(JsonElement owner, string field)
    {
        if (owner.ValueKind != JsonValueKind.Object || !owner.TryGetProperty(field, out var value))
        {
            throw new FormatException($"missing '{field}'");
        }

        if (value.ValueKind != JsonValueKind.String)
        {
            throw new FormatException($"'{field}' must be a string, got {value.ValueKind}");
        }

        return value.GetString() ?? throw new FormatException($"'{field}' must be a string");
    }

    private static string? OptionalString(JsonElement value, string name) => value.ValueKind switch
    {
        JsonValueKind.String => value.GetString(),
        JsonValueKind.Null or JsonValueKind.Undefined => null,
        _ => throw new FormatException($"'{name}' must be a string or null, got {value.ValueKind}")
    };

    private static bool ReadBool(JsonElement value, string name) => value.ValueKind switch
    {
        JsonValueKind.True => true,
        JsonValueKind.False => false,
        _ => throw new FormatException($"'{name}' must be a boolean, got {value.ValueKind}")
    };

    private static int ReadInt(JsonElement value, string name)
    {
        if (value.ValueKind != JsonValueKind.Number || !value.TryGetInt32(out var parsed))
        {
            throw new FormatException($"'{name}' must be an integer, got {value.ValueKind}");
        }

        return parsed;
    }

    private static int? ReadOptionalInt(JsonElement value, string name) => value.ValueKind switch
    {
        JsonValueKind.Null or JsonValueKind.Undefined => null,
        _ => ReadInt(value, name)
    };
}
