namespace CoreVideoPro.Control.Osc;

/// <summary>Encodes a <see cref="ControlState"/> into the OSC feedback messages a control surface
/// polls/subscribes to for button lighting. Booleans are sent as int 0/1 (broadest Companion
/// compatibility); the field names under <c>/cvp/state/</c> are IDENTICAL to the camelCased
/// <see cref="ControlState"/> property names used by the HTTP/WS JSON, so OSC and HTTP clients see
/// the same feedback names.</summary>
public static class OscFeedback
{
    public static IReadOnlyList<OscMessage> Encode(ControlState state, OscAddressMap addressMap)
    {
        OscMessage Flag(string field, bool on) => new(addressMap.StateAddress(field), on ? 1 : 0);
        OscMessage Str(string field, string value) => new(addressMap.StateAddress(field), value ?? string.Empty);

        var messages = new List<OscMessage>
        {
            Flag("recording", state.Recording),
            Flag("streaming", state.Streaming),
            // NDI output is its own output, not a stream destination.
            Flag("ndi", state.NdiOutputOn),
            Flag("engineOn", state.EngineOn),
            Flag("canTake", state.CanTake),
            Flag("lowerThirdOnAir", state.LowerThirdOnAir),
            Str("zoomStatus", state.ZoomStatus),
            Str("engineStatus", state.EngineStatus),
            Str("commandStatus", state.CommandStatus),
            Str("activeSceneId", state.ActiveSceneId),
            Str("previewSceneId", state.PreviewSceneId),
            Flag("previewTilesNamesOn", state.PreviewTilesNamesOn),
            Str("viewMode", state.ViewMode),
            Str("multiviewLayoutMode", state.MultiviewLayoutMode),
            new(addressMap.StateAddress("multiviewTileCount"), state.MultiviewTileCount),
            Flag("automationOn", state.AutomationOn),
            Flag("autoTake", state.AutoTake),
            Flag("autoAssignInputs", state.AutoAssignInputs),
            Flag("autoLowerThirds", state.AutoLowerThirds),
            Flag("autoCaptions", state.AutoCaptions),
            Flag("audioMonitorOn", state.AudioMonitorOn),
            new(addressMap.StateAddress("audioMonitorVolume"), (float)state.AudioMonitorVolume),
            Flag("masterLimiterOn", state.MasterLimiterOn),
        };

        foreach (var input in state.Inputs)
        {
            messages.Add(new OscMessage(addressMap.StateAddress($"input/{input.Slot}/inShow"), input.InShow ? 1 : 0));
            messages.Add(new OscMessage(addressMap.StateAddress($"input/{input.Slot}/kind"), input.Kind ?? string.Empty));
            messages.Add(new OscMessage(addressMap.StateAddress($"input/{input.Slot}/source"), input.SourceId ?? string.Empty));
            messages.Add(new OscMessage(addressMap.StateAddress($"input/{input.Slot}/name"), input.Name ?? string.Empty));
        }

        // Graphics playout (issue #1076): per-row lighting plus strip counts.
        var strip = state.GraphicsStrip ?? ControlGraphicsStrip.Empty;
        messages.Add(new OscMessage(addressMap.StateAddress("graphics/onProgramCount"), strip.OnProgram.Count));
        messages.Add(new OscMessage(addressMap.StateAddress("graphics/onPreviewCount"), strip.OnPreview.Count));
        messages.Add(Str("graphics/automationMode", strip.AutomationMode));
        messages.Add(Flag("graphics/automationArmed", strip.AutomationArmed));
        foreach (var row in state.GraphicsPlaylist ?? [])
        {
            messages.Add(Flag($"graphics/row/{row.Id}/onProgram", strip.OnProgram.Any(i => i.RowId == row.Id)));
            messages.Add(Flag($"graphics/row/{row.Id}/onPreview", strip.OnPreview.Any(i => i.RowId == row.Id)));
            messages.Add(Flag($"graphics/row/{row.Id}/updatePending", row.UpdatePending));
            messages.Add(Flag($"graphics/row/{row.Id}/held", row.Held));
            messages.Add(Flag($"graphics/row/{row.Id}/armed", row.Armed));
            messages.Add(Str($"graphics/row/{row.Id}/hotkey", row.Hotkey));
            messages.Add(Str($"graphics/row/{row.Id}/name", row.Name));
        }
        foreach (var layout in state.GraphicsLayouts ?? [])
        {
            messages.Add(Str($"graphics/layout/{layout.Id}/name", layout.Name));
            messages.Add(Str($"graphics/layout/{layout.Id}/scene", layout.SceneId));
            messages.Add(Str($"graphics/layout/{layout.Id}/hotkey", layout.Hotkey));
            messages.Add(Flag($"graphics/layout/{layout.Id}/onPreview", layout.SceneId.Length > 0 && string.Equals(layout.SceneId, state.PreviewSceneId, StringComparison.Ordinal)));
        }

        messages.Add(Str("ohg/health/engine", state.OhgEngineHealth));
        messages.Add(Str("ohg/shadow/lastCommand", state.OhgShadowLastCommand));

        foreach (var (field, value) in state.OhgFields ?? EmptyOhgFields)
        {
            switch (value.ValueKind)
            {
                case System.Text.Json.JsonValueKind.True:
                    messages.Add(new OscMessage(addressMap.StateAddress(field), 1));
                    break;
                case System.Text.Json.JsonValueKind.False:
                    messages.Add(new OscMessage(addressMap.StateAddress(field), 0));
                    break;
                case System.Text.Json.JsonValueKind.Number:
                    if (value.TryGetInt32(out var intValue))
                    {
                        messages.Add(new OscMessage(addressMap.StateAddress(field), intValue));
                    }
                    else
                    {
                        messages.Add(new OscMessage(addressMap.StateAddress(field), (float)value.GetDouble()));
                    }
                    break;
                case System.Text.Json.JsonValueKind.String:
                    messages.Add(new OscMessage(addressMap.StateAddress(field), value.GetString() ?? string.Empty));
                    break;
                default:
                    // Null/other kinds are omitted (spec §7).
                    break;
            }
        }

        return messages;
    }

    private static readonly IReadOnlyDictionary<string, System.Text.Json.JsonElement> EmptyOhgFields =
        new Dictionary<string, System.Text.Json.JsonElement>();
}
