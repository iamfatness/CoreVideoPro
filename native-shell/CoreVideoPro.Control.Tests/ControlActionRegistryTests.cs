using CoreVideoPro.Control;
using Xunit;

namespace CoreVideoPro.Control.Tests;

public sealed class ControlActionRegistryTests
{
    [Fact]
    public void InvalidDestinationBindingDoesNotEchoMisplacedCredentials()
    {
        Assert.False(ControlActionRegistry.TryBind("transport.stream.rtmp.configure",
            ["secret-sentinel", "rtmps", "rtmps://example.test/live", "key-sentinel"], out _, out var error));
        Assert.Contains("enabled", error);
        Assert.DoesNotContain("sentinel", error);
    }

    [Fact]
    public void RegistryExposesUiEditOpenAndBack()
    {
        var open = Assert.Single(ControlActionRegistry.Actions, a => a.Id == "ui.edit.open");
        var p = Assert.Single(open.Params);
        Assert.Equal("target", p.Name);
        Assert.Equal(ControlParamType.String, p.Type);
        Assert.True(p.Required);
        var back = Assert.Single(ControlActionRegistry.Actions, a => a.Id == "ui.edit.back");
        Assert.Empty(back.Params);
    }

    [Fact]
    public void Actions_HaveUniqueDotNamespacedIds()
    {
        var ids = ControlActionRegistry.Actions.Select(a => a.Id).ToList();
        Assert.Equal(ids.Count, ids.Distinct(StringComparer.Ordinal).Count());
        Assert.All(ids, id => Assert.Matches("^[a-z][a-zA-Z0-9]*(\\.[a-z][a-zA-Z0-9]*)+$", id));
    }

    [Fact]
    public void TryBind_CoercesArgumentTypes()
    {
        // transport.record.set expects a single bool.
        Assert.True(ControlActionRegistry.TryBind("transport.record.set", new object?[] { 1 }, out var bound, out _));
        Assert.True(Assert.IsType<bool>(bound[0]));

        // input.assign expects (int slot, string sourceId); a float slot coerces to int.
        Assert.True(ControlActionRegistry.TryBind("input.assign", new object?[] { 3.0f, "zoom:p-1" }, out var assign, out _));
        Assert.Equal(3, Assert.IsType<int>(assign[0]));
        Assert.Equal("zoom:p-1", assign[1]);

        // audio.monitor.volume expects a double; an int coerces.
        Assert.True(ControlActionRegistry.TryBind("audio.monitor.volume", new object?[] { 1 }, out var vol, out _));
        Assert.Equal(1.0, Assert.IsType<double>(vol[0]));

        Assert.True(ControlActionRegistry.TryBind("audio.zoomMode.set", new object?[] { "perGuestIso" }, out var zoomMode, out _));
        Assert.Equal("perGuestIso", zoomMode[0]);
    }

    // #1073: the Tiles "name each tile" option beside the other scene.tiles.* actions,
    // one required bool, exposed in the control state as previewTilesNamesOn.
    [Fact]
    public void TilesNamesSet_IsRegisteredWithOneRequiredBoolAndExposedInState()
    {
        Assert.True(ControlActionRegistry.TryGet("scene.tiles.names.set", out var descriptor));
        var parameter = Assert.Single(descriptor.Params);
        Assert.Equal("enabled", parameter.Name);
        Assert.Equal(ControlParamType.Bool, parameter.Type);
        Assert.True(parameter.Required);
        Assert.True(ControlActionRegistry.TryBind("scene.tiles.names.set", new object?[] { 1 }, out var bound, out _));
        Assert.True(Assert.IsType<bool>(bound[0]));
        Assert.False(ControlActionRegistry.TryBind("scene.tiles.names.set", System.Array.Empty<object?>(), out _, out var error));
        Assert.NotNull(error);

        Assert.Contains("previewTilesNamesOn", ControlManifest.StateFields);
        var on = ControlState.Empty with { PreviewTilesNamesOn = true };
        var message = Assert.Single(Osc.OscFeedback.Encode(on, new Osc.OscAddressMap()),
            m => m.Address.EndsWith("/previewTilesNamesOn", StringComparison.Ordinal));
        Assert.Equal(1, Assert.IsType<int>(message.Args[0]));
    }

    [Fact]
    public void TryBind_RejectsMissingRequiredArg()
    {
        Assert.False(ControlActionRegistry.TryBind("scene.select", System.Array.Empty<object?>(), out _, out var error));
        Assert.Contains("sceneId", error);
        Assert.True(ControlActionRegistry.TryBind("scene.cueWithRoutes",
            new object?[] { "interview", """{"ohg-host":1}""" }, out var cue, out _));
        Assert.Equal("interview", cue[0]);
        Assert.Equal("""{"ohg-host":1}""", cue[1]);
        Assert.True(ControlActionRegistry.TryBind("scene.route.set",
            new object?[] { "interview", "ohg-host", 2 }, out var one, out _));
        Assert.Equal(2, one[2]);
    }

    [Fact]
    public void TryBind_AllowsMissingOptionalArg()
    {
        // input.name: (int slot required, string name optional) — omitting the name is a reset.
        Assert.True(ControlActionRegistry.TryBind("input.name", new object?[] { 2 }, out var bound, out _));
        Assert.Equal(2, bound[0]);
        Assert.Null(bound[1]);

        Assert.True(ControlActionRegistry.TryBind("zoom.join", new object?[] { "https://zoom.us/j/123" }, out var join, out _));
        Assert.Equal("https://zoom.us/j/123", join[0]);
        Assert.Null(join[1]);
        Assert.Null(join[2]);

        Assert.True(ControlActionRegistry.TryBind("audio.monitor.set",
            new object?[] { true }, out var legacyMonitor, out _));
        Assert.Equal(4, legacyMonitor.Count);
        Assert.Null(legacyMonitor[1]);
        Assert.True(ControlActionRegistry.TryBind("audio.monitor.volume",
            new object?[] { 0.5, "core-1", 2, "client-a" }, out var versionedMonitor, out _));
        Assert.Equal("core-1", versionedMonitor[1]);
        Assert.Equal(2.0, versionedMonitor[2]);
        Assert.Equal("client-a", versionedMonitor[3]);
    }

    [Fact]
    public void MonitorStateExposesAppliedEpochAndRevisionForSecondClient()
    {
        var state = new ControlState
        {
            AudioMonitorOn = true, AudioMonitorVolume = 0.5,
            AudioMonitorAuthorityEpoch = "core-1", AudioMonitorRevision = 3,
            AudioMonitorLastResult = "applied"
        };
        var json = System.Text.Json.JsonSerializer.Serialize(state);
        using var document = System.Text.Json.JsonDocument.Parse(json);
        Assert.Equal("core-1", document.RootElement.GetProperty("AudioMonitorAuthorityEpoch").GetString());
        Assert.Equal(3, document.RootElement.GetProperty("AudioMonitorRevision").GetInt64());
    }

    [Fact]
    public void AudioRouteActionRequiresRevisionAndStatePublishesAppliedSends()
    {
        Assert.False(ControlActionRegistry.TryBind("audio.route.set",
            new object?[] { "zoom:42", "mon", true, -6 }, out _, out _));
        Assert.True(ControlActionRegistry.TryBind("audio.route.set",
            new object?[] { "zoom:42", "mon", true, -6, "core-1", 2, "client-b" },
            out var bound, out _));
        Assert.Equal(2.0, bound[5]);
        var state = new ControlState
        {
            AudioRouteAuthorityEpoch = "core-1", AudioRouteRevision = 3,
            AudioRoutes = [new ControlAudioRouteState("zoom:42", "mon", -6)]
        };
        var json = System.Text.Json.JsonSerializer.Serialize(state);
        using var document = System.Text.Json.JsonDocument.Parse(json);
        Assert.Equal(3, document.RootElement.GetProperty("AudioRouteRevision").GetInt64());
        Assert.Equal("zoom:42", document.RootElement.GetProperty("AudioRoutes")[0]
            .GetProperty("SourceId").GetString());
    }

    [Fact]
    public void TryBind_RejectsUnknownAction()
    {
        Assert.False(ControlActionRegistry.TryBind("bogus.action", System.Array.Empty<object?>(), out _, out var error));
        Assert.Contains("Unknown action", error);
    }

    [Fact]
    public void CoreActions_ArePresent()
    {
        foreach (var id in new[]
        {
            "zoom.join", "zoom.leave", "transport.take", "transport.record.toggle", "transport.stream.set", "scene.select",
            "scene.cueWithRoutes", "scene.route.set",
            "scene.list", "scene.restoreStarters",
            "scene.dynamicGallery.create",
            "input.assign", "input.name", "source.dropout.set", "graphics.lowerThird.toggle", "audio.zoomMode.set", "audio.monitor.set",
            "multiview.layout.set", "automation.autoAssignInputs.set"
        })
        {
            Assert.True(ControlActionRegistry.Contains(id), $"missing action {id}");
        }
    }

    [Theory]
    [InlineData("program", "program")]
    [InlineData("preview", "preview")]
    [InlineData("program-preview", "program-preview")]
    [InlineData("programPreview", "program-preview")]
    [InlineData("multiview", "multiview")]
    public void ViewMode_AcceptsAdvertisedModesAndLegacyAlias(string requested, string canonical)
    {
        Assert.True(ViewModeContract.TryNormalize(requested, out var actual));
        Assert.Equal(canonical, actual);
    }

    [Theory]
    [InlineData("")]
    [InlineData("Program")]
    [InlineData("programPreviewWrong")]
    public void ViewMode_RejectsUnsupportedValue(string requested)
    {
        Assert.False(ViewModeContract.TryNormalize(requested, out _));
    }

    // Graphics playout (issue #1076): the ids are the contract the UI, hotkeys and Companion
    // share. Names and arg order are pinned here so a rename cannot slip through.
    [Fact]
    public void GraphicsPlayoutActions_ArePresentWithTheirParams()
    {
        static ControlAction Get(string id) { Assert.True(ControlActionRegistry.TryGet(id, out var action), $"missing action {id}"); return action; }
        static void Params(string id, params (string Name, ControlParamType Type, bool Required)[] expected)
        {
            var action = Get(id);
            Assert.Equal(expected, action.Params.Select(p => (p.Name, p.Type, p.Required)).ToArray());
        }
        var s = ControlParamType.String;
        Params("graphics.playlist.list");
        Params("graphics.playlist.row.set", ("rowJson", s, true));
        Params("graphics.playlist.row.remove", ("rowId", s, true));
        Params("graphics.playlist.hotkey.set", ("rowId", s, true), ("key", s, false));
        Params("graphics.playlist.default", ("starterId", s, false));
        Params("graphics.playIn", ("rowId", s, true), ("sourceId", s, false));
        Params("graphics.toPreview", ("rowId", s, true), ("sourceId", s, false));
        Params("graphics.playOut", ("rowId", s, false), ("sourceId", s, false), ("instanceId", s, false));
        Params("graphics.preview.remove", ("instanceId", s, true));
        Params("graphics.playOutAll");
        Params("graphics.preview.clear");
        Params("graphics.strip");
        // Shot layouts (slice 2).
        Params("graphics.layout.list");
        Params("graphics.layout.set", ("layoutJson", s, true));
        Params("graphics.layout.remove", ("layoutId", s, true));
        Params("graphics.layout.cue", ("layoutId", s, true));
        Params("graphics.layout.take", ("layoutId", s, true));
        Assert.False(ControlActionRegistry.TryBind("graphics.layout.cue", System.Array.Empty<object?>(), out _, out var layoutError));
        Assert.Contains("layoutId", layoutError);

        Assert.True(ControlActionRegistry.TryBind("graphics.playIn", new object?[] { "guest" }, out var playIn, out _));
        Assert.Equal("guest", playIn[0]); Assert.Null(playIn[1]);
        Assert.True(ControlActionRegistry.TryBind("graphics.playOut", System.Array.Empty<object?>(), out var playOut, out _));
        Assert.Equal(3, playOut.Count); Assert.All(playOut, Assert.Null);
        Assert.False(ControlActionRegistry.TryBind("graphics.preview.remove", System.Array.Empty<object?>(), out _, out var error));
        Assert.Contains("instanceId", error);
        // Existing graphics ids are untouched.
        foreach (var id in new[] { "graphics.lowerThird.toggle", "graphics.lowerThird.set", "graphics.instance.cue", "graphics.cue.action" })
            Assert.True(ControlActionRegistry.Contains(id), id);
    }

    [Fact]
    public void RegistryExposesTheFiveNewGraphicsIds()
    {
        var s = ControlParamType.String;
        void Params(string id, params (string Name, ControlParamType Type, bool Required)[] expected)
        {
            Assert.True(ControlActionRegistry.TryGet(id, out var action), $"missing action {id}");
            Assert.Equal(expected, action.Params.Select(p => (p.Name, p.Type, p.Required)).ToArray());
        }
        Params("graphics.row.toggle", ("rowId", s, true), ("sourceId", s, false));
        Params("graphics.row.update", ("rowId", s, true));
        Params("graphics.palette.updateOnAir");
        Params("graphics.layout.cancel");
        Params("graphics.data.publish", ("rowId", s, true));
        Assert.False(ControlActionRegistry.TryBind("graphics.row.update", System.Array.Empty<object?>(), out _, out var error));
        Assert.Contains("rowId", error);
    }

    [Fact]
    public void RegistryExposesTheTiesId()
    {
        var s = ControlParamType.String;
        Assert.True(ControlActionRegistry.TryGet("graphics.playlist.ties.set", out var action), "missing action graphics.playlist.ties.set");
        Assert.Equal([("rowId", s, true), ("mode", s, false), ("sceneIds", s, false)], action.Params.Select(p => (p.Name, p.Type, p.Required)).ToArray());
        var ids = ControlActionRegistry.Actions.Select(a => a.Id).ToList();
        Assert.Equal(ids.IndexOf("graphics.playlist.slot.set") + 1, ids.IndexOf("graphics.playlist.ties.set"));
        // An untie needs only the row: mode and sceneIds are optional.
        Assert.True(ControlActionRegistry.TryBind("graphics.playlist.ties.set", new object?[] { "title" }, out _, out _));
        Assert.False(ControlActionRegistry.TryBind("graphics.playlist.ties.set", Array.Empty<object?>(), out _, out _));
    }

    [Fact]
    public void RegistryExposesTheSlotIds()
    {
        var s = ControlParamType.String; var b = ControlParamType.Bool;
        void Params(string id, params (string Name, ControlParamType Type, bool Required)[] expected)
        {
            Assert.True(ControlActionRegistry.TryGet(id, out var action), $"missing action {id}");
            Assert.Equal(expected, action.Params.Select(p => (p.Name, p.Type, p.Required)).ToArray());
        }
        Params("graphics.playlist.slot.set", ("rowId", s, true), ("slot", s, false), ("stack", b, false));
        Params("graphics.slots.settings.set", ("replaceTiming", s, true), ("lowerThirdSuspendsTileNames", b, true));
        // The slot ids sit right after graphics.playlist.hotkey.set in the registry (manifest order).
        var ids = ControlActionRegistry.Actions.Select(a => a.Id).ToList();
        var hotkey = ids.IndexOf("graphics.playlist.hotkey.set");
        Assert.Equal(["graphics.playlist.slot.set", "graphics.playlist.ties.set", "graphics.slots.settings.set"], ids.Skip(hotkey + 1).Take(3));
        Assert.True(ControlActionRegistry.TryBind("graphics.playlist.slot.set", new object?[] { "guest" }, out var bound, out _));
        Assert.Equal("guest", bound[0]); Assert.Null(bound[1]); Assert.Null(bound[2]);
        Assert.False(ControlActionRegistry.TryBind("graphics.slots.settings.set", new object?[] { "wait" }, out _, out var error));
        Assert.Contains("lowerThirdSuspendsTileNames", error);
    }

    [Fact]
    public void RegistryExposesShowExportAndImport()
    {
        var s = ControlParamType.String; var b = ControlParamType.Bool;
        void Params(string id, params (string Name, ControlParamType Type, bool Required)[] expected)
        {
            Assert.True(ControlActionRegistry.TryGet(id, out var action), $"missing action {id}");
            Assert.Equal(expected, action.Params.Select(p => (p.Name, p.Type, p.Required)).ToArray());
        }
        Params("graphics.show.export", ("fileName", s, false), ("showName", s, false), ("rowIds", s, false), ("withoutFonts", b, false));
        Params("graphics.show.import", ("path", s, true), ("apply", b, false), ("packageSha256", s, false), ("choicesJson", s, false));
        var ids = ControlActionRegistry.Actions.Select(a => a.Id).ToList();
        Assert.Equal(["graphics.slots.settings.set", "graphics.show.export", "graphics.show.import"], ids.Skip(ids.IndexOf("graphics.slots.settings.set")).Take(3));
        Assert.True(ControlActionRegistry.TryGet("graphics.show.export", out var export));
        Assert.Equal("Export show graphics", export.Title);
        Assert.Equal("Write the show's graphics to a .cvpgraphics file in the graphics folder's exports and return its path. Fonts and sign-ins are never included. Program is unchanged.", export.Description);
        Assert.True(ControlActionRegistry.TryGet("graphics.show.import", out var import));
        Assert.Equal("Import show graphics", import.Title);
        Assert.Equal("Preview a .cvpgraphics file from the exports folder (default) or apply it with per-item choices. Apply needs the packageSha256 from the preview, backs up the current show graphics first, and never changes Program.", import.Description);
        Assert.False(ControlActionRegistry.TryBind("graphics.show.import", Array.Empty<object?>(), out _, out _));
        Assert.True(ControlActionRegistry.TryBind("graphics.show.export", Array.Empty<object?>(), out _, out _));
    }

    [Fact]
    public void GraphicsStripAndPlaylistSerializeForFeedback()
    {
        var state = new ControlState
        {
            GraphicsStrip = new ControlGraphicsStrip
            {
                OnProgram = [new ControlGraphicsStripItem("playlist-guest-abc", "guest", "zoom:7", "Guest name · Ada", "playlist", "visible")],
                OnPreview = [new ControlGraphicsStripItem("playlist-title", "title", "", "Show title", "playlist", "hidden")],
                Auto = [new ControlGraphicsStripItem("graphic-auto", "", "", "Auto LT", "auto", "visible")],
                AutomationMode = "automatic", AutomationArmed = true
            },
            GraphicsPlaylist = [new ControlGraphicsPlaylistRow("guest", "guest", "Guest name", "F1", 8000)],
            GraphicsLayouts = [new ControlGraphicsLayout("open", "Open", "intro", "Shift+F1")]
        };
        var json = System.Text.Json.JsonSerializer.Serialize(state);
        using var document = System.Text.Json.JsonDocument.Parse(json);
        var strip = document.RootElement.GetProperty("GraphicsStrip");
        var chip = strip.GetProperty("OnProgram")[0];
        Assert.Equal("playlist-guest-abc", chip.GetProperty("InstanceId").GetString());
        Assert.Equal("guest", chip.GetProperty("RowId").GetString());
        Assert.Equal("zoom:7", chip.GetProperty("SourceId").GetString());
        Assert.Equal("Guest name · Ada", chip.GetProperty("Label").GetString());
        Assert.Equal("playlist", chip.GetProperty("Owner").GetString());
        Assert.Equal("visible", chip.GetProperty("Visibility").GetString());
        Assert.Equal("playlist-title", strip.GetProperty("OnPreview")[0].GetProperty("InstanceId").GetString());
        Assert.Equal("auto", strip.GetProperty("Auto")[0].GetProperty("Owner").GetString());
        Assert.Equal("automatic", strip.GetProperty("AutomationMode").GetString());
        Assert.True(strip.GetProperty("AutomationArmed").GetBoolean());
        var row = document.RootElement.GetProperty("GraphicsPlaylist")[0];
        Assert.Equal(("guest", "guest", "Guest name", "F1", 8000), (row.GetProperty("Id").GetString(), row.GetProperty("Kind").GetString(),
            row.GetProperty("Name").GetString(), row.GetProperty("Hotkey").GetString(), row.GetProperty("PlayOutAfterMs").GetInt32()));
        // Empty by default: a client can always read the arrays.
        var empty = System.Text.Json.JsonDocument.Parse(System.Text.Json.JsonSerializer.Serialize(ControlState.Empty)).RootElement;
        Assert.Equal(0, empty.GetProperty("GraphicsStrip").GetProperty("OnProgram").GetArrayLength());
        Assert.Equal("manual", empty.GetProperty("GraphicsStrip").GetProperty("AutomationMode").GetString());
        Assert.Equal(0, empty.GetProperty("GraphicsPlaylist").GetArrayLength());
        var layout = document.RootElement.GetProperty("GraphicsLayouts")[0];
        Assert.Equal(("open", "Open", "intro", "Shift+F1"), (layout.GetProperty("Id").GetString(), layout.GetProperty("Name").GetString(), layout.GetProperty("SceneId").GetString(), layout.GetProperty("Hotkey").GetString()));
        Assert.Equal(0, empty.GetProperty("GraphicsLayouts").GetArrayLength());
    }

    // #1070: the rail read and the catalog restore take no arguments and bind with none.
    [Fact]
    public void SceneReadAndRestoreActionsTakeNoArgs()
    {
        foreach (var id in new[] { "scene.list", "scene.restoreStarters" })
        {
            Assert.True(ControlActionRegistry.TryGet(id, out var descriptor), id);
            Assert.Empty(descriptor.Params);
            Assert.True(ControlActionRegistry.TryBind(id, System.Array.Empty<object?>(), out var bound, out var error), error);
            Assert.Empty(bound);
        }
        Assert.True(ControlActionRegistry.TryGet("scene.list", out var list));
        Assert.Contains("multiview-solo", list.Description);
        Assert.True(ControlActionRegistry.TryGet("scene.select", out var select));
        Assert.Contains("Unknown scene fails", select.Description);
    }

    [Fact]
    public void NdiActionsAreRegisteredAndTheOldKeyIdIsGone()
    {
        Assert.True(ControlActionRegistry.TryGet("transport.ndi.set", out var set));
        var on = Assert.Single(set.Params);
        Assert.Equal(("on", ControlParamType.Bool, true), (on.Name, on.Type, on.Required));

        Assert.True(ControlActionRegistry.TryGet("transport.ndi.toggle", out var toggle));
        Assert.Empty(toggle.Params);

        Assert.True(ControlActionRegistry.TryGet("transport.ndi.graphicsKey.set", out var key));
        Assert.Equal(
            new[] { ("on", ControlParamType.Bool, true), ("name", ControlParamType.String, false) },
            key.Params.Select(p => (p.Name, p.Type, p.Required)).ToArray());

        Assert.False(ControlActionRegistry.Contains("transport.stream.ndi.graphicsKey.set"));
    }

    [Fact]
    public void NdiOutputStateIsPublishedOnOscAsZeroOrOne()
    {
        Assert.Contains("ndi", ControlManifest.StateFields);
        var map = new Osc.OscAddressMap();
        foreach (var on in new[] { false, true })
        {
            var message = Assert.Single(Osc.OscFeedback.Encode(ControlState.Empty with { NdiOutputOn = on }, map),
                m => m.Address == "/cvp/state/ndi");
            Assert.Equal(on ? 1 : 0, Assert.IsType<int>(message.Args[0]));
        }
    }
}
