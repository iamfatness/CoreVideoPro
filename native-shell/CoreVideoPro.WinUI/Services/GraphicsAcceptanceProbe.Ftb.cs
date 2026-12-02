using System.Diagnostics;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.Services;

/// <summary>W6 Task 6.3: Fade to black with graphics on air. Owner ruling (1.3.0): "the fade to black needs to be over everything, the graphics
/// are over it". The black draws above every graphic and the graphics stay on air underneath (the core's <c>programBlackout</c> plan layer), so
/// the snapshot's judgement is: <c>programBlackout</c> / <c>programBlackoutOpacity</c> reach 1 within 500 ms of <c>transport.ftb.set true</c>, every
/// graphic keeps its <c>programRevision</c>, visibility and <c>entrances</c>; a cued graphic keeps its <c>cueRevision</c>; and FTB off restores
/// Program with the same revisions and no replayed entrance. Each case records the state BEFORE and waits for the change, so a wait never
/// accepts the initial state. Cases: <c>ftb:graphics-under-black</c>, <c>ftb:preview-not-blacked</c>, <c>ftb:release-keeps-graphics</c>,
/// <c>ftb:ndi-key-faded</c> (always unverified: the core publishes no key-fade field, and the pixels are Task 6.5's NDI capture).</summary>
internal sealed partial class GraphicsAcceptanceProbe
{
    private static readonly TimeSpan FtbReach = TimeSpan.FromMilliseconds(500);
    private const string FtbTitleRow = "title";

    private sealed record FtbMark(long ProgramRevision, string Visibility, long Entrances);

    private async Task RunFtbAsync()
    {
        void Step(string line) { _setup.Add("ftb: " + line); LaunchLog.Write("graphics acceptance: setup: ftb: " + line); }
        _namesRow = TileNamesRow()?.Id ?? "";
        if (_namesRow.Length == 0 || Row(FtbTitleRow) is null) {
            foreach (var id in FtbCaseIds) await Case(id, () => Task.FromResult<string?>("setup: the show has no Tile names row or no Title row"));
            return;
        }
        try {
            // Start from a known picture: FTB off, Tile names up on the two-up, the Title on Program.
            if (await FtbSetAsync(false) is { } off) Step("could not start with FTB off: " + off);
            if (await EnsureNamesUpAsync("ftb") is { } notUp) Step("Tile names not up: " + notUp);
            if (_studio.ActiveSceneId != "interview" && await TakeAsync("interview") is { } cut) Step("Take to interview: " + cut);
            var shown = await Invoke("graphics.row.toggle", FtbTitleRow, "", "show");
            await SettleAsync();
            Step($"Take to interview, Title shown: {Describe(shown)}");
            await Case("ftb:graphics-under-black", FtbGraphicsUnderBlackAsync);
            await Case("ftb:preview-not-blacked", FtbPreviewNotBlackedAsync);
            await Case("ftb:release-keeps-graphics", FtbReleaseKeepsGraphicsAsync);
            await Case("ftb:ndi-key-faded", FtbNdiKeyFadedAsync);
        } finally {
            var restore = await FtbSetAsync(false);
            Step("restored FTB off: " + (restore ?? "ok"));
            await Invoke("graphics.row.toggle", FtbTitleRow, "", "hide");
        }
    }

    private static readonly string[] FtbCaseIds = ["ftb:graphics-under-black", "ftb:preview-not-blacked", "ftb:release-keeps-graphics", "ftb:ndi-key-faded"];

    private async Task<NativeMediaCoreStateSnapshot?> CoreSnapshotAsync()
    {
        try { return await _bridge.SyncAsync([]); }
        catch (Exception ex) when (ex is not OutOfMemoryException) { return _bridge.LastSnapshot; }
    }

    /// <summary>The operator's FTB command; null when the core acknowledged it, else the refusal.</summary>
    private async Task<string?> FtbSetAsync(bool on)
    {
        // The shell refuses while another media-core sync is in flight ("skipped for backpressure"); that is a busy core, not an FTB verdict,
        // so the command is repeated for up to 3 s. Any other refusal, or a busy core past 3 s, is returned as the failure.
        var result = await Invoke("transport.ftb.set", on); var retry = Stopwatch.StartNew();
        while (!result.Ok && result.Error?.Contains("in flight", StringComparison.Ordinal) == true && retry.Elapsed < TimeSpan.FromSeconds(3)) {
            await Task.Delay(100); result = await Invoke("transport.ftb.set", on);
        }
        return result.Ok ? null : $"transport.ftb.set {on} refused: {result.Error}";
    }

    /// <summary>Waits for FTB to be fully on or fully off; the elapsed time, or null at the timeout.</summary>
    private async Task<TimeSpan?> WaitFtbAsync(bool on, TimeSpan timeout, Stopwatch since)
    {
        while (true) {
            var snapshot = await CoreSnapshotAsync();
            if (snapshot is not null && snapshot.ProgramBlackout == on && (on ? snapshot.ProgramBlackoutOpacity >= 1.0 : snapshot.ProgramBlackoutOpacity <= 0.0)) return since.Elapsed;
            if (since.Elapsed > timeout) return null;
            await Task.Delay(20);
        }
    }

    private static string FtbBrief(NativeMediaCoreStateSnapshot? s) => s is null ? "no snapshot" : $"programBlackout={s.ProgramBlackout} opacity={s.ProgramBlackoutOpacity:0.###}";

    /// <summary>The graphics that must stay on air through FTB: the Title and every drawn Tile names plate. Null with a reason when there are none.</summary>
    private (Dictionary<string, FtbMark>? Marks, string? Failure) FtbOnAirGraphics(NativeGraphicsState? state)
    {
        if (state is null) return (null, "no graphics snapshot");
        var title = InstancesOf(state, FtbTitleRow).Where(OnProgram).ToList();
        var plates = DrawnPlates(state);
        if (title.Count == 0) return (null, "the Title is not on Program: " + string.Join(" | ", InstancesOf(state, FtbTitleRow).Select(Brief)));
        if (plates.Count == 0) return (null, "no Tile names plate is drawn on Program: " + DrawnSummary(state));
        var marks = title.Concat(plates).ToDictionary(i => i.InstanceId, i => new FtbMark(i.ProgramRevision, i.Visibility, i.Entrances), StringComparer.Ordinal);
        if (marks.Values.Any(m => m.ProgramRevision <= 0)) return (null, "an on-air graphic has ProgramRevision 0");
        return (marks, null);
    }

    /// <summary>The first graphic whose Program revision, visibility or entrance count differs from <paramref name="marks"/>, else null.</summary>
    private static string? FtbDrift(Dictionary<string, FtbMark> marks, NativeGraphicsState state)
    {
        foreach (var (id, was) in marks) {
            var now = state.Instances.FirstOrDefault(i => i.InstanceId == id);
            if (now is null) return $"{id} is gone from the snapshot";
            if (now.ProgramRevision != was.ProgramRevision) return $"{id} programRevision {was.ProgramRevision} -> {now.ProgramRevision}";
            if (now.Visibility != was.Visibility) return $"{id} visibility {was.Visibility} -> {now.Visibility}";
            if (now.Entrances != was.Entrances) return $"{id} entrances {was.Entrances} -> {now.Entrances} (an entrance replayed)";
        }
        return null;
    }

    private static string FtbMarks(Dictionary<string, FtbMark> marks) =>
        string.Join(", ", marks.Select(m => $"{m.Key.Split(':').Last()} rev {m.Value.ProgramRevision} {m.Value.Visibility} entrances {m.Value.Entrances}"));

    private async Task<string?> FtbGraphicsUnderBlackAsync()
    {
        var beforeSnapshot = await CoreSnapshotAsync();
        if (beforeSnapshot?.ProgramBlackout != false || beforeSnapshot.ProgramBlackoutOpacity != 0) return "FTB was not off before the case: " + FtbBrief(beforeSnapshot);
        var (marks, failure) = FtbOnAirGraphics(await GraphicsNowAsync());
        if (marks is null) return "before FTB: " + failure;
        var clock = Stopwatch.StartNew();
        if (await FtbSetAsync(true) is { } refused) return refused;
        if (await WaitFtbAsync(true, FtbReach, clock) is not { } reached)
            return $"FTB was not fully on within {FtbReach.TotalMilliseconds:0} ms of transport.ftb.set true: {FtbBrief(await CoreSnapshotAsync())}";
        // The graphics stay on air under the black: the same revisions, visibility and entrances for 1 s after the black is full.
        var (drift, samples) = await HoldAsync(TimeSpan.FromSeconds(1), s => FtbDrift(marks, s));
        if (drift is not null) return $"a graphic changed under the black: {drift}";
        return Passed($"transport.ftb.set true: programBlackout true, opacity 1 after {reached.TotalMilliseconds:0} ms (before: off, 0). Title and plates stayed on air under the black: {FtbMarks(marks)} ({Cadence(samples)})");
    }

    private async Task<string?> FtbPreviewNotBlackedAsync()
    {
        var now = await CoreSnapshotAsync();
        if (now?.ProgramBlackout != true) return "FTB is not on for the case: " + FtbBrief(now);
        // Cue a shot layout: its graphics are prepared for Preview and the next Take, never Program.
        var before = await GraphicsNowAsync();
        var cueBefore = before?.Instances.ToDictionary(i => i.InstanceId, i => i.CueRevision, StringComparer.Ordinal) ?? [];
        bool Newly(NativeGraphicsInstance i) => i.CueRevision > 0 && (!cueBefore.TryGetValue(i.InstanceId, out var was) || i.CueRevision != was);
        string? cuedLayout = null; var tried = new List<string>();
        foreach (var layout in _studio.GraphicsPlayout.Layouts) {
            var cue = await Invoke("graphics.layout.cue", layout.Id);
            tried.Add($"{layout.Id}: {Describe(cue)}");
            if (!cue.Ok) continue;
            if (await WaitForState(s => s.Instances.Any(Newly), TimeSpan.FromSeconds(5)) is not null) { cuedLayout = layout.Id; break; }
        }
        if (cuedLayout is null) return "no shot layout produced a newly cued graphic (CueRevision moved above 0): " + string.Join("; ", tried);
        await SettleAsync();
        var settled = await GraphicsNowAsync();
        var cued = settled?.Instances.Where(i => i.CueRevision > 0 && (!cueBefore.TryGetValue(i.InstanceId, out var was) || i.CueRevision != was))
            .ToDictionary(i => i.InstanceId, i => i.CueRevision, StringComparer.Ordinal) ?? [];
        if (cued.Count == 0) return "the cued graphics did not survive settling";
        // FTB is a Program black: it must neither clear the cue nor change it while it is on.
        var (drift, samples) = await HoldAsync(TimeSpan.FromSeconds(1), s => {
            foreach (var (id, revision) in cued) {
                var i = s.Instances.FirstOrDefault(x => x.InstanceId == id);
                if (i is null || i.CueRevision != revision || i.CueRevision <= 0) return $"{id} cueRevision {revision} -> {(i is null ? "gone" : i.CueRevision.ToString())} under FTB";
            }
            return null;
        });
        if (drift is not null) return drift;
        var after = await CoreSnapshotAsync();
        if (after?.ProgramBlackout != true) return "FTB is no longer on after the cue: " + FtbBrief(after);
        Unverified("ftb:preview-pixels", "the core publishes no Preview blackout field (programBlackout is the only blackout in the snapshot, and the black layer is appended to the Program plan alone, MediaCore.cpp buildCompositorRenderPlan); that the Preview picture is not black is a pixel judgement the probe cannot make");
        return Passed($"FTB on ({FtbBrief(after)}); graphics.layout.cue {cuedLayout}: {string.Join(", ", cued.Select(c => $"{c.Key.Split(':').Last()} cueRevision {c.Value}"))} unchanged for 1 s under FTB ({Cadence(samples)}). Preview blackout is not observable in the snapshot (ftb:preview-pixels unverified)");
    }

    private async Task<string?> FtbReleaseKeepsGraphicsAsync()
    {
        var now = await CoreSnapshotAsync();
        if (now?.ProgramBlackout != true || now.ProgramBlackoutOpacity < 1.0) return "FTB is not fully on for the case: " + FtbBrief(now);
        var (marks, failure) = FtbOnAirGraphics(await GraphicsNowAsync());
        if (marks is null) return "under FTB: " + failure;
        var clock = Stopwatch.StartNew();
        if (await FtbSetAsync(false) is { } refused) return refused;
        if (await WaitFtbAsync(false, TimeSpan.FromSeconds(2), clock) is not { } reached)
            return "FTB did not release within 2 s: " + FtbBrief(await CoreSnapshotAsync());
        var (drift, samples) = await HoldAsync(TimeSpan.FromSeconds(1.5), s => FtbDrift(marks, s));
        if (drift is not null) return "releasing FTB changed a graphic: " + drift;
        // The revisions are the same, so the same pictures are back; the entrance counter proves nothing replayed.
        return Passed($"transport.ftb.set false: programBlackout false, opacity 0 after {reached.TotalMilliseconds:0} ms (before: on, 1). Same revisions, visibility and entrances before and after: {FtbMarks(marks)} ({Cadence(samples)})");
    }

    private async Task<string?> FtbNdiKeyFadedAsync()
    {
        const string id = "ftb:ndi-key-faded";
        var started = await Invoke("transport.ndi.set", true);
        var profile = _bridge.Profile;
        var capability = profile is null ? "no profile"
            : profile.CapabilityStates.TryGetValue("ndi-graphics-output", out var state) ? $"{state.State}{(state.Detail.Length > 0 ? " (" + state.Detail + ")" : "")}"
            : $"not listed (the core lists: {string.Join(", ", profile.Capabilities.Concat(profile.CapabilityStates.Keys).Where(c => c.Contains("ndi", StringComparison.OrdinalIgnoreCase)).Distinct())})";
        if (!started.Ok) return Unverified(id, $"NDI could not start headlessly on this machine ({started.Error}); the fade of the NDI graphics key under FTB was not judged");
        try {
            var key = await Invoke("transport.ndi.graphicsKey.set", true);
            if (!key.Ok) return Unverified(id, $"the NDI graphics key could not start ({key.Error}); the core's ndi-graphics-output capability is {capability}; the fade of the key under FTB was not judged");
            IEnumerable<NativeMediaCoreOutputSender> Senders() => _bridge.LastSnapshot?.OutputSenderSession.Senders ?? [];
            var live = await Until(() => Senders().Any(s => s.Destination == "ndi-graphics" && s.Status == "live" && s.FramesSent > 0), TimeSpan.FromSeconds(10));
            var senders = string.Join("; ", Senders().Select(s => $"{s.Destination} {s.Status} framesSent={s.FramesSent}{(s.Warning is { Length: > 0 } w ? " warning=" + w : "")}"));
            if (!live) return Unverified(id, $"the ndi-graphics sender never reported live frames (senders: {(senders.Length == 0 ? "none" : senders)}), so the NDI runtime is not usable headlessly here; the key fade was not judged");
            // 9e2a4324 (and 4bff3681) changed the compositor's key pass only: no sender or snapshot field reports the key's alpha, so the fade
            // cannot be read from the snapshot. The sender is live; the pixels (a graphic's key alpha at half and full black) are Task 6.5's NDI capture.
            return Unverified(id, $"the ndi-graphics sender is live ({senders}) but the core publishes no key-fade field (9e2a4324 changed D3D11CompositorAdapter's key pass and its unit test, not the snapshot); the key's alpha under FTB is judged on received NDI pixels by the Task 6.5 capture");
        } finally {
            await Invoke("transport.ndi.graphicsKey.set", false);
            await Invoke("transport.ndi.set", false);
        }
    }
}
