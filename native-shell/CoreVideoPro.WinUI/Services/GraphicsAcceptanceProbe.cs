using System.Diagnostics;
using System.Text.Json;
using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Dispatching;

namespace CoreVideoPro.WinUI.Services;

/// <summary>Headless graphics acceptance (W6, <c>--verify-graphics-acceptance core.exe report.json</c>). Owns its own core with the
/// synthetic Zoom engine (never the operator's app, never real Zoom), builds a real <see cref="StudioViewModel"/> over isolated
/// preferences and drives the operator's plain path for every graphic kind through <see cref="StudioControlSurface.InvokeAsync"/>,
/// the method the HTTP <c>/invoke</c> route calls. A path the control surface does not offer (Edit design…, the builder's Save
/// changes, the rail tile's inline EDIT) goes through the same view-model entry the rail or builder uses, and its case says so.
/// Each step is a <see cref="Case"/> (null = pass); a step that cannot be judged without a screen goes to <c>unverified</c> with its
/// reason and is never a pass. Native truth is read from the core's graphics snapshot (<see cref="WaitForState"/>).
/// Later tasks add case files (names scenarios, Fade to black) on this harness: keep <see cref="Case"/>, <see cref="WaitForState"/>
/// and the report shape <c>{passed, core, fakeEngine, cases:[{id, passed, detail}], unverified:[{id, reason}]}</c>.</summary>
internal sealed partial class GraphicsAcceptanceProbe
{
    internal const string SyntheticEngineRequired = "Synthetic engine required; this probe must never join real Zoom";
    private static readonly TimeSpan StepTimeout = TimeSpan.FromSeconds(10);
    private readonly List<object> _cases = [];
    private readonly List<object> _unverified = [];
    private readonly List<string> _setup = [];
    private readonly string _evidence;
    private StudioViewModel _studio = null!;
    private StudioControlSurface _surface = null!;
    private MediaCoreBridgeService _bridge = null!;
    private string? _passDetail;
    private int _failed;

    private GraphicsAcceptanceProbe(string evidence) => _evidence = evidence;

    /// <summary>Runs every case and writes the report. The process exit code is 1 when any case failed or setup failed.</summary>
    internal static async Task RunAsync(string nativePath, string reportPath)
    {
        var report = Path.GetFullPath(reportPath);
        var probe = new GraphicsAcceptanceProbe(Path.GetDirectoryName(report)!);
        var core = Path.GetFullPath(nativePath);
        var fake = Path.Combine(Path.GetDirectoryName(core)!, "corevideo-zoom-engine-fake.exe");
        string? error = null;
        try { await probe.RunAllAsync(core, fake); }
        catch (Exception ex) { error = ex.ToString(); }
        Directory.CreateDirectory(probe._evidence);
        var passed = error is null && probe._failed == 0;
        await File.WriteAllTextAsync(report, JsonSerializer.Serialize(new {
            passed, core, fakeEngine = fake, error, setup = probe._setup, cases = probe._cases, unverified = probe._unverified,
            totals = new { cases = probe._cases.Count, failed = probe._failed, unverified = probe._unverified.Count },
        }, new JsonSerializerOptions { WriteIndented = true }));
        Environment.ExitCode = passed ? 0 : 1;
        await probe.ShutdownAsync();
    }

    private async Task RunAllAsync(string core, string fake)
    {
        if (!File.Exists(fake)) throw new FileNotFoundException(SyntheticEngineRequired, fake);
        // Twelve fake people (W6 Task 6.2: the 12-up wall); the scripted speaker file drives the names hand-over (the roster stays frozen).
        Directory.CreateDirectory(_evidence);
        _speakerFile = Path.Combine(_evidence, "fake-active-speaker.txt");
        var environment = new Dictionary<string, string> {
            ["COREVIDEO_ZOOM_ENGINE_PATH"] = fake, ["COREVIDEO_FAKE_ENGINE_PARTICIPANTS"] = "12", ["COREVIDEO_FAKE_NO_CHURN"] = "1",
            ["COREVIDEO_FAKE_ACTIVE_SPEAKER_FILE"] = _speakerFile,
            ["COREVIDEO_FAKE_ENGINE_RES"] = "2", ["COREVIDEO_ISOLATE_MONITORS"] = "1",
            ["COREVIDEO_GRAPHICS_PACKS_DIR"] = DesignerPreviewProbe.PacksDirectory(core) ?? Path.Combine(Path.GetDirectoryName(core)!, "packs"),
        };
        // Owner-data guard (W6 fix round 1): the core and every child it starts (the browser host and its WebView2 processes, the synthetic
        // Zoom engine) resolve their profile folders inside the evidence folder, and the run refuses to start its core otherwise.
        foreach (var (name, value) in OwnerDataGuard.Redirect(_evidence)) environment[name] = value;
        if (OwnerDataGuard.Refusal(environment, _evidence, Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData)) is { } refusal)
            throw new InvalidOperationException(refusal);
        foreach (var folder in OwnerDataGuard.Variables) Directory.CreateDirectory(environment[folder]);
        _setup.Add($"owner-data guard: {string.Join(", ", OwnerDataGuard.Variables.Select(v => $"{v}={environment[v]}"))} for {string.Join(", ", OwnerDataGuard.Children)}");
        var supervisor = new MediaCoreSupervisor(new() { Command = core, MaxRestarts = 0, Environment = environment });
        _bridge = new MediaCoreBridgeService(supervisor);
        // allowMediaCore: the Program scene, the caption cue and the Web page key reach the core only through the view model's
        // production sync, which an isolated editor probe (allowMediaCore false) never sends.
        // Owner defect 2026-12-02: the owner-shaped run starts on a sanitized copy of the owner's show (GraphicsAcceptanceProbe.OwnerShape.cs).
        _ownerFixture = Environment.GetEnvironmentVariable(OwnerFixtureVariable) is { Length: > 0 } fixture ? Path.GetFullPath(fixture) : null;
        var preferences = _ownerFixture is { } ownerFixture ? OwnerShapedPreferences(ownerFixture) : new InMemoryProductionOutputPreferencesStore();
        _studio = new StudioViewModel(StudioStartupBootstrap.Create(preferences, CoreVideoPro.Licensing.LaunchLicence.NotEnforced, _bridge,
            startInteractiveServices: false, allowMediaCore: true));
        _surface = new StudioControlSurface(_studio, DispatcherQueue.GetForCurrentThread());
        await SetUpShowAsync();
        if (_ownerFixture is not null) { await RunOwnerShapeAsync(); return; }
        // COREVIDEO_GRAPHICS_ACCEPTANCE_KINDS=title,data-crawl runs only those kinds (a focused rerun); the report says so.
        var only = Environment.GetEnvironmentVariable("COREVIDEO_GRAPHICS_ACCEPTANCE_KINDS")?.Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
        if (only is { Length: > 0 }) _setup.Add("focused run: only " + string.Join(", ", only));
        if (only is not { Length: > 0 } || only.Contains("sports")) await Case("sports:scoreboard-and-clock", SportsClockAsync);
        // Opt-in, because the remote feed is read-only but its contents are outside this fixture's control.
        if (only?.Contains("mukana") == true) await Case("mukana:feed-to-program", MukanaQuestionAsync);
        foreach (var kind in Kinds().Where(k => only is not { Length: > 0 } || only.Contains(k.Kind))) await RunKindAsync(kind);
        // Final review row 17: the real core renders the BRANDING rows' thumbnails; "branding" in the focused list runs it alone.
        if (only is not { Length: > 0 } || only.Contains("branding")) await Case("rail:branding-thumbnails", BrandingThumbnailsAsync);
        // I2 proof: the entrance detector catches a deliberate replay (Hide then Show of the Title).
        if (only is not { Length: > 0 } || only.Contains("title")) await Case("harness:entrance-detector", EntranceDetectorAsync);
        // Task 8.3: Q&A without the OHG show engine (this probe has none): Show puts the first question up and Next advances; "qa-local" runs it alone.
        if (only is not { Length: > 0 } || only.Contains("qa-local")) await Case("qa-local:show-first-and-next", QaLocalAsync);
        // Task 8.3 fix round 1: Manage's Show and Cue (then Take) on a fresh Q&A row, with and without questions waiting.
        if (only is not { Length: > 0 } || only.Contains("qa-local")) await Case("qa-local:manage-show-and-cue", QaManageShowCueAsync);
        if (only is not { Length: > 0 } || only.Contains("operator-rehearsal")) {
            await Case("operator-rehearsal:create-test-cue-take", RehearseNewGraphicAsync);
            await Case("operator-rehearsal:question-fit-on-preview", QuestionFitOnPreviewAsync);
        }
        // W6 Task 6.2: automatic names (solo, multi-up, designed plates, hand-over, no double names); "names" in the focused list runs them alone.
        if (only is not { Length: > 0 } || only.Contains("names")) await RunNamesAsync();
        // W6 Task 6.3: Fade to black with graphics on air; "ftb" in the focused list runs it alone (it still needs the show, not the names cases).
        if (only is not { Length: > 0 } || only.Contains("ftb")) await RunFtbAsync();
    }

    private async Task ShutdownAsync()
    {
        try { _surface?.Dispose(); } catch (Exception ex) { LaunchLog.Write("graphics acceptance: surface dispose: " + ex.Message); }
        try { if (_studio is not null) await _studio.DisposeAsync().AsTask().WaitAsync(TimeSpan.FromSeconds(20)); }
        catch (Exception ex) { LaunchLog.Write("graphics acceptance: studio dispose: " + ex.Message); }
        try { if (_bridge is not null) await _bridge.DisposeAsync().AsTask().WaitAsync(TimeSpan.FromSeconds(20)); }
        catch (Exception ex) { LaunchLog.Write("graphics acceptance: bridge dispose: " + ex.Message); }
    }

    // ---- the harness -----------------------------------------------------------------------------------------------------------

    /// <summary>One case. <paramref name="run"/> returns null for a pass (optionally after <see cref="Passed"/> set the evidence line)
    /// or the failure in words. A thrown exception is a failure; nothing is retried.</summary>
    internal async Task Case(string id, Func<Task<string?>> run)
    {
        _passDetail = null;
        string? failure;
        try { failure = await run(); }
        catch (Exception ex) when (ex is not OutOfMemoryException) { failure = "threw " + ex.GetType().Name + ": " + ex.Message; }
        if (failure == UnverifiedMarker) return; // the step recorded itself as unverified
        if (failure is not null) _failed++;
        _cases.Add(new { id, passed = failure is null, detail = failure ?? _passDetail ?? "" });
        LaunchLog.Write($"graphics acceptance: {id}: {(failure is null ? "PASS" : "FAIL")} {failure ?? _passDetail}");
    }

    private const string UnverifiedMarker = "\u0001unverified";

    /// <summary>The evidence line of a passing case; returns null (a pass).</summary>
    internal string? Passed(string detail) { _passDetail = detail; return null; }

    /// <summary>Records <paramref name="id"/> as not judged headlessly, with the reason. Use as the return value of a case body.</summary>
    internal string Unverified(string id, string reason)
    {
        _unverified.Add(new { id, reason });
        LaunchLog.Write($"graphics acceptance: {id}: UNVERIFIED {reason}");
        return UnverifiedMarker;
    }

    /// <summary>Polls the core's graphics snapshot every 50 ms until <paramref name="ready"/> holds; the matching state, or null at the
    /// timeout. Each poll asks the core for a fresh snapshot, so it never judges a stale one.</summary>
    internal async Task<NativeGraphicsState?> WaitForState(Func<NativeGraphicsState, bool> ready, TimeSpan timeout)
    {
        var clock = Stopwatch.StartNew();
        while (true) {
            var state = await GraphicsNowAsync();
            if (state is not null && ready(state)) return state;
            if (clock.Elapsed > timeout) return null;
            await Task.Delay(50);
        }
    }

    private async Task<NativeGraphicsState?> GraphicsNowAsync()
    {
        try { return (await _bridge.SyncAsync([])).Graphics ?? _bridge.LastSnapshot?.Graphics; }
        catch (Exception ex) when (ex is not OutOfMemoryException) { return _bridge.LastSnapshot?.Graphics; }
    }

    /// <summary>A control-surface call (the HTTP /invoke route's method).</summary>
    internal Task<ControlInvokeResult> Invoke(string action, params object?[] args) => _surface.InvokeAsync(action, args);

    private static async Task<bool> Until(Func<bool> ready, TimeSpan timeout)
    {
        var clock = Stopwatch.StartNew();
        while (!ready()) { if (clock.Elapsed > timeout) return false; await Task.Delay(50); }
        return true;
    }

    // ---- the show ----------------------------------------------------------------------------------------------------------------

    private const string FirstPerson = "zoom:101", SecondPerson = "zoom:102";

    /// <summary>Core up, the synthetic meeting joined, two people on Show Inputs 1 and 2, the starter show installed, the Interview
    /// scene on Program. Each step is logged in the report's <c>setup</c> list; a failure stops the run (the report says where).</summary>
    private async Task SetUpShowAsync()
    {
        void Step(string line) { _setup.Add(line); LaunchLog.Write("graphics acceptance: setup: " + line); }
        static void Require(bool ok, string failure) { if (!ok) throw new InvalidOperationException(failure); }
        // COREVIDEO_GRAPHICS_ACCEPTANCE_CANVAS=1920x1080 runs on another Program canvas than the default (a focused rerun); the report says so.
        if (Environment.GetEnvironmentVariable("COREVIDEO_GRAPHICS_ACCEPTANCE_CANVAS") is { Length: > 0 } canvas) _studio.CanvasResolution = canvas;
        await _studio.StartMediaCoreOnLaunchAsync();
        Require(_bridge.Running, "the probe core did not start");
        Step($"core started: {_bridge.ProfileSummary}; Program canvas {_studio.CanvasResolution} at {_studio.CanvasFps} fps");
        // The control surface's zoom.join needs real Zoom credentials; the synthetic engine takes this owned join (as every fake-engine probe does).
        await _bridge.JoinZoomAsync("https://zoom.us/j/1234567890", "Graphics acceptance QA", false, sdkJwt: "synthetic");
        var inMeeting = await Until(() => _studio.Settings.IsInMeeting, TimeSpan.FromSeconds(15));
        var engine = await Invoke("transport.engine.set", true);
        if (!engine.Ok && !_studio.ZoomCaptureSubscribed) {
            // The owned join does not go through Settings, so the engine control may still read "not in a meeting": the engine's own command, as the fake-engine identity probe does.
            await _studio.ToggleEngineCommand.ExecuteAsync(null);
        }
        Step($"synthetic meeting joined (shell in meeting: {inMeeting}); transport.engine.set true: {Describe(engine)}; capture subscribed: {_studio.ZoomCaptureSubscribed}");
        Require(await Until(() => _studio.RoomParticipantsForInputs.Count >= 2, TimeSpan.FromSeconds(20)),
            $"the synthetic roster has {_studio.RoomParticipantsForInputs.Count} people after 20 s");
        foreach (var (slot, person) in new[] { (1, FirstPerson), (2, SecondPerson) }) {
            var assigned = await Invoke("input.assign", slot, person);
            Require(assigned.Ok, $"input.assign {slot} {person}: {assigned.Error}");
            await Invoke("input.inShow.set", slot, true);
        }
        Step("input.assign 1 zoom:101, 2 zoom:102 (In show)");
        Require(await Until(() => _studio.GraphicsWorkspace.State is { CoreEpoch.Length: > 0 }, TimeSpan.FromSeconds(20)), "the core never published graphics");
        // "Name people on screen" is on by default: the solo names step adds the Tile names row to a new show once it has scenes (W1).
        var tileRow = await Until(() => _studio.GraphicsPlayout.Playlist.Any(r => r.Kind == GraphicsPlaylistRow.TileNames), TimeSpan.FromSeconds(30));
        Step(tileRow ? $"Tile names row present: {TileNamesRow()?.Id} ({TileNamesRow()?.SceneTies?.Mode ?? "all scenes"})" : "no Tile names row after 30 s");
        // The starter rows: the empty show's "Add starter graphics" (rail + Add on an empty playlist) runs graphics.playlist.default.
        var before = _studio.GraphicsPlayout.Playlist.Select(r => r.Id).ToArray();
        // The owner-shaped show keeps its own rows (the starter is offered to a new show only).
        var starter = _ownerFixture is null ? await Invoke("graphics.playlist.default", "interview") : CoreVideoPro.Control.ControlInvokeResult.Success;
        if (_ownerFixture is not null) Step($"owner-shaped show: its own rows are kept ({string.Join(", ", before)}); graphics.playlist.default is not run");
        else {
            await Case("setup:starter-rows", () => Task.FromResult(starter.Ok
                ? Passed($"graphics.playlist.default interview on a new show: rows {string.Join(", ", _studio.GraphicsPlayout.Playlist.Select(r => r.Id))}")
                : $"graphics.playlist.default refused on a new show whose only row is the automatic Tile names row ({string.Join(", ", before)}): {starter.Error}"));
        }
        if (!starter.Ok) {
            // So every kind can still be judged: the same starter rows and preset layouts through the library, the existing rows kept.
            var state = _studio.GraphicsWorkspace.State!;
            var existing = _studio.GraphicsPlayout.Playlist;
            var rows = GraphicsWorkspaceLibrary.DefaultPlaylistFor(GraphicsShowStarters.All.First(s => s.Id == "interview"), state)
                .Select(r => existing.Any(e => e.Hotkey.Length > 0 && e.Hotkey == r.Hotkey) ? r with { Hotkey = "" } : r).Where(r => existing.All(e => e.Id != r.Id));
            var saved = await _studio.GraphicsLibrary.SavePlaylistAsync([.. rows, .. existing], _studio.GraphicsPlayout.Layouts.Count == 0 ? GraphicsWorkspaceLibrary.DefaultShotLayouts() : null);
            Require(saved, "the starter rows could not be saved through the library either: " + _studio.GraphicsLibrary.Status);
            Step("starter rows saved through the library instead (setup:starter-rows failed)");
        }
        Step($"rows {string.Join(", ", _studio.GraphicsPlayout.Playlist.Select(r => $"{r.Id}({r.Kind}{(r.Hotkey.Length > 0 ? " " + r.Hotkey : "")})"))}");
        var scene = _studio.Scenes.FirstOrDefault(s => s.Id == "interview")?.Id ?? _studio.Scenes.First().Id;
        var cued = await Invoke("scene.select", scene);
        var take = cued.Ok ? await Invoke("transport.take") : cued;
        Require(await Until(() => _studio.ActiveSceneId == scene, TimeSpan.FromSeconds(10)), $"scene {scene} did not reach Program: {Describe(take)}");
        Step($"scene.select {scene} + transport.take: Program is {_studio.ActiveSceneId}");
        // The cut brings the scene-tied rows (Tile names follows every cut): wait until Program's graphics stop changing, so no later case
        // mistakes the tail of the cut for its own effect.
        var signature = ""; var stable = Stopwatch.StartNew(); var settle = Stopwatch.StartNew();
        while (stable.Elapsed < TimeSpan.FromSeconds(2) && settle.Elapsed < TimeSpan.FromSeconds(20)) {
            var now = await GraphicsNowAsync();
            var next = now is null ? "" : string.Join(",", now.Instances.Select(i => $"{i.InstanceId}:{i.ProgramRevision}:{i.Visibility}"));
            if (next != signature) { signature = next; stable.Restart(); }
            await Task.Delay(100);
        }
        Step($"Program graphics settled after the cut in {settle.Elapsed.TotalSeconds:0.0} s ({(stable.Elapsed >= TimeSpan.FromSeconds(2) ? "stable 2 s" : "still changing at 20 s")})");
    }

    internal GraphicsPlaylistRow? Row(string id) => _studio.GraphicsPlayout.Row(id);
    private GraphicsPlaylistRow? TileNamesRow() => _studio.GraphicsPlayout.Playlist.FirstOrDefault(r => r.Kind == GraphicsPlaylistRow.TileNames);
    internal static string Describe(ControlInvokeResult result) => result.Ok ? "ok" : "refused: " + result.Error;

    /// <summary>The builder's playlist save (GraphicsBuilderControl.SaveAsync calls <see cref="GraphicsWorkspaceLibrary.SavePlaylistAsync"/>); null
    /// when saved, else the library's words.</summary>
    internal async Task<string?> SavePlaylistAsync(IReadOnlyList<GraphicsPlaylistRow> rows) =>
        await _studio.GraphicsLibrary.SavePlaylistAsync(rows) ? null : _studio.GraphicsLibrary.Status;

    // ---- Program truth -------------------------------------------------------------------------------------------------------------

    /// <summary>The native instances of a playlist row (one per person for Guest and Tile names, one per line for a names list).</summary>
    internal IReadOnlyList<NativeGraphicsInstance> InstancesOf(NativeGraphicsState state, string rowId) =>
        [.. state.Instances.Where(i => _studio.GraphicsPlayout.RowOf(i.InstanceId)?.Id == rowId)];

    /// <summary>On Program: a Program revision, not hidden or leaving, not held by a slot rule, a tile plate drawn.</summary>
    internal static bool OnProgram(NativeGraphicsInstance instance) => GraphicsPlayoutService.IsOnProgram(instance);

    /// <summary>Everything Program shows for the instance as JSON (Name, Title and every other field), for a text search.</summary>
    internal static string ProgramText(NativeGraphicsInstance instance) =>
        instance.ProgramFields is { } fields ? JsonSerializer.Serialize(fields) : "";

    internal static string Brief(NativeGraphicsInstance i) =>
        $"{i.InstanceId} vis={i.Visibility} programRevision={i.ProgramRevision} revision={i.Revision}{(i.Tile is { } t ? $" tile={t.State}/drawn={t.Drawn}" : "")}" +
        $"{(i.Preparation != "ready" ? " preparation=" + i.Preparation : "")}{(i.CuePending ? " cuePending cuePreparation=" + i.CuePreparation : "")}" +
        $"{(i.Warning.Length > 0 ? " warning=" + i.Warning : "")}{(i.CueWarning.Length > 0 ? " cueWarning=" + i.CueWarning : "")} program={Clip(ProgramText(i))}";

    internal static string Clip(string text) => text.Length <= 240 ? text : text[..240] + "…";
}

/// <summary>W6 fix round 1: the hard pre-flight guard that keeps a probe's core and its child processes out of the owner's data. Every
/// profile path a child can resolve from LOCALAPPDATA or APPDATA is redirected into the run's evidence folder (<see cref="Redirect"/>), and
/// <see cref="Refusal"/> refuses the run, naming the path, before the core starts if any of them, or the browser host's WebView2 user-data
/// folder (<c>%LOCALAPPDATA%\CoreVideoPro\browser-host</c>, native/browser-host/main.cpp userDataFolder), resolves outside it.</summary>
internal static class OwnerDataGuard
{
    internal const string LocalAppData = "LOCALAPPDATA", AppData = "APPDATA", WebViewUserData = "WEBVIEW2_USER_DATA_FOLDER";
    /// <summary>The app folder override (<see cref="CoreVideoPro.MediaCore.Services.CoreVideoAppData.RootVariable"/>). The browser host
    /// honours it before LOCALAPPDATA, and a probe started from an isolated run inherits one, so the guard sets and checks it too.</summary>
    internal const string AppDataRoot = CoreVideoPro.MediaCore.Services.CoreVideoAppData.RootVariable;
    internal static readonly string[] Variables = [LocalAppData, AppData, AppDataRoot, WebViewUserData];
    /// <summary>Longest WebView2 profile folder the guard accepts (Chromium's user-data folder stays under MAX_PATH).</summary>
    internal const int MaxProfileFolderLength = 248;
    /// <summary>The processes that inherit the core's environment and could resolve a profile path from it.</summary>
    internal static readonly string[] Children = ["corevideo-native.exe", "corevideo-browser-host.exe (and its msedgewebview2 processes)", "corevideo-zoom-engine-fake.exe"];

    /// <summary>The browser host's WebView2 user-data folder (the host's own rule, native/browser-host/main.cpp userDataFolder):
    /// <c>COREVIDEO_APP_DATA_DIR\browser-host</c> when the app folder override is set, else <c>LOCALAPPDATA\CoreVideoPro\browser-host</c>.</summary>
    internal static string BrowserHostUserData(string localAppData, string? appDataRoot = null) =>
        string.IsNullOrEmpty(appDataRoot) ? Path.Combine(localAppData, "CoreVideoPro", "browser-host") : Path.Combine(appDataRoot, "browser-host");

    internal static IEnumerable<(string Name, string Value)> Redirect(string evidence)
    {
        var local = Path.Combine(Path.GetFullPath(evidence), "isolated-localappdata");
        yield return (LocalAppData, local);
        yield return (AppData, Path.Combine(Path.GetFullPath(evidence), "isolated-appdata"));
        var appDataRoot = Path.Combine(local, "CoreVideoPro");
        yield return (AppDataRoot, appDataRoot);
        yield return (WebViewUserData, BrowserHostUserData(local, appDataRoot));
    }

    /// <summary>Null when the child environment keeps every profile path inside <paramref name="evidence"/>; otherwise the refusal, naming the path.</summary>
    internal static string? Refusal(IReadOnlyDictionary<string, string> environment, string evidence, string? ownerLocalAppData, string? ownerAppData)
    {
        var root = Path.GetFullPath(evidence);
        var owner = string.IsNullOrEmpty(ownerLocalAppData) ? null : Path.Combine(Path.GetFullPath(ownerLocalAppData), "CoreVideoPro");
        string? Check(string name, string? value)
        {
            if (string.IsNullOrWhiteSpace(value)) return $"Owner-data guard: {name} is not set for the probe's core, so it would resolve to the owner's folder; the core was not started.";
            string full;
            try { full = Path.GetFullPath(value); } catch (Exception ex) when (ex is ArgumentException or NotSupportedException or PathTooLongException) {
                return $"Owner-data guard: {name} = {value} is not a usable path; the core was not started."; }
            if (!Inside(full, root)) return $"Owner-data guard: {name} resolves to {full}, outside the evidence folder {root}; the core was not started.";
            if (owner is not null && (Inside(full, owner) || Inside(owner, full))) return $"Owner-data guard: {name} resolves to {full}, which overlaps the owner's {owner}; the core was not started.";
            if (!string.IsNullOrEmpty(ownerAppData) && Inside(full, Path.GetFullPath(ownerAppData)) && !Inside(root, Path.GetFullPath(ownerAppData)))
                return $"Owner-data guard: {name} resolves to {full}, inside the owner's {ownerAppData}; the core was not started.";
            return null;
        }
        foreach (var name in Variables)
            if (Check(name, environment.TryGetValue(name, out var value) ? value : null) is { } refusal) return refusal;
        var browser = BrowserHostUserData(environment[LocalAppData], environment[AppDataRoot]);
        // The browser host reads COREVIDEO_APP_DATA_DIR (else LOCALAPPDATA) at any length (browser-host/main.cpp userDataFolder), but the
        // WebView2 profile folder it derives must stay short enough for Chromium: check that folder, naming the variable it came from.
        // AppDataRoot is always set and checked above, so that is the variable the folder comes from.
        if (browser.Length >= MaxProfileFolderLength)
            return $"Owner-data guard: the browser host's WebView2 folder {browser} (from {AppDataRoot}) is {browser.Length} characters, over {MaxProfileFolderLength - 1}. Use a shorter evidence folder; the core was not started.";
        if (Check("the browser host's WebView2 user-data folder", browser) is { } hostRefusal) return hostRefusal;
        if (!string.Equals(Path.GetFullPath(browser), Path.GetFullPath(environment[WebViewUserData]), StringComparison.OrdinalIgnoreCase))
            return $"Owner-data guard: {WebViewUserData} is {environment[WebViewUserData]} but the browser host would use {browser}; the core was not started.";
        return null;
    }

    private static bool Inside(string path, string root)
    {
        var withSeparator = root.EndsWith(Path.DirectorySeparatorChar) ? root : root + Path.DirectorySeparatorChar;
        return path.Equals(root, StringComparison.OrdinalIgnoreCase) || path.StartsWith(withSeparator, StringComparison.OrdinalIgnoreCase);
    }
}
