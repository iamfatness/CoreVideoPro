using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>
/// T1.5 (#432): while Engine (Zoom capture) is off in a meeting, the bridge must keep polling
/// the core. It used to poll only the Zoom roster there, so the shell's copy of core state froze
/// (<c>/snapshot</c> aged, the program frame count stopped) until Engine On.
/// </summary>
public sealed class MediaCoreBridgePollTests
{
    [Theory]
    [InlineData(false, "in_meeting", true)]    // Engine off in a meeting: core AND roster
    [InlineData(false, "in-meeting", true)]    // the engine's hyphenated spelling
    [InlineData(true, "in_meeting", false)]    // Engine on: the spine carries the roster
    [InlineData(false, "idle", false)]         // no meeting: nothing to refresh
    [InlineData(false, null, false)]
    public void PollPlan_AlwaysPollsTheCore(bool spineConfigured, string? meetingState, bool refreshRoster)
    {
        var plan = MediaCorePollPolicy.Plan(spineConfigured, meetingState);

        Assert.True(plan.PollCoreSnapshot);
        Assert.Equal(refreshRoster, plan.RefreshZoomRoster);
    }

    [Fact]
    public async Task EngineOffInAMeeting_KeepsPollingTheCoreAtTheNormalCadence()
    {
        var directory = Path.Combine(Path.GetTempPath(), "corevideo-poll-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(directory);
        try
        {
            var script = Path.Combine(directory, "poll-core.cjs");
            var trace = Path.Combine(directory, "trace.txt");
            // A fake core: answers the handshake, reports an in-meeting roster, and answers each
            // media-core-sync with a wire state whose frame count advances.
            await File.WriteAllTextAsync(script, """
                const fs = require('node:fs'), readline = require('node:readline');
                const trace = process.env.COREVIDEO_POLL_TRACE;
                const profile = {name:'poll-fake',renderer:'software',maxProgramResolution:'1920x1080'};
                let frames = 0;
                console.log(JSON.stringify({id:'handshake',ok:true,type:'handshake',protocolVersion:{major:1,minor:0},profile}));
                readline.createInterface({input:process.stdin}).on('line', line => {
                  const m = JSON.parse(line);
                  fs.appendFileSync(trace, m.type + '\n');
                  let response = {id:m.id, ok:true, type:m.type};
                  if (m.type === 'handshake') response = {...response, protocolVersion:{major:1,minor:0}, profile};
                  if (m.type === 'zoom-snapshot') response.snapshot = {meetingState:'in_meeting', participants:[{userId:'p1',displayName:'Guest'}]};
                  if (m.type === 'media-core-sync') {
                    frames += 15;
                    response.state = {health:{frameCount:frames}, profile, meetingState:'in_meeting', programFrameCount:frames};
                  }
                  console.log(JSON.stringify(response));
                });
                """);
            await using var bridge = new MediaCoreBridgeService(new MediaCoreSupervisor(new MediaCoreSupervisorOptions
            {
                Command = "node", Args = [script], WorkingDirectory = Path.GetTempPath(),
                Environment = new Dictionary<string, string> { ["COREVIDEO_POLL_TRACE"] = trace },
                HandshakeRequestTimeoutMs = 5000, RequestTimeoutMs = 3000, FrameDrainIntervalMs = 100000
            }));
            Assert.NotNull(await bridge.StartAsync());

            // Joined, Engine never turned on: no spine payload factory is configured.
            await bridge.GetZoomSnapshotAsync();
            Assert.Equal("in_meeting", bridge.LastSnapshot?.MeetingState);
            var before = await ReadTraceLinesAsync(trace);
            var syncsBefore = before.Count(line => line == "media-core-sync");

            // The property is "the poll keeps running with Engine off" — the defect polled the core
            // ZERO times here. Wait for polls against a generous deadline instead of counting them in
            // a fixed window: a CI runner saw 2 polls in 1.75 s where this machine sees ~7.
            var deadline = DateTime.UtcNow + TimeSpan.FromSeconds(15);
            string[] after;
            int polls;
            do
            {
                await Task.Delay(TimeSpan.FromMilliseconds(250));
                after = await ReadTraceLinesAsync(trace);
                polls = after.Count(line => line == "media-core-sync") - syncsBefore;
            }
            // The fake traces a request when it RECEIVES it, before the bridge applies the reply,
            // so also wait for the applied snapshot to carry the advanced frame count.
            // A received request can lead the applied state under CI load. Wait for a fresh
            // applied readback as well, rather than sampling its age at an arbitrary instant.
            while ((polls < 4 || after.Count(line => line == "zoom-snapshot") < 3 ||
                    (bridge.LastSnapshot?.ProgramFrameCount ?? 0) < 60 ||
                    bridge.LastSnapshot?.RawReceivedUtc is not { } receivedUtc ||
                    DateTimeOffset.UtcNow - receivedUtc >= TimeSpan.FromSeconds(2)) &&
                   DateTime.UtcNow < deadline);

            Assert.True(polls >= 4, $"expected the core to keep being polled with Engine off, saw {polls} media-core-sync request(s) in 15 s");
            // The roster is still refreshed while capture is off.
            Assert.True(after.Count(line => line == "zoom-snapshot") >= 3);

            var snapshot = bridge.LastSnapshot!;
            Assert.Equal("in_meeting", snapshot.MeetingState);
            Assert.NotNull(snapshot.RawReceivedUtc);
            // 2 s = the /snapshot envelope's own "stale" threshold.
            Assert.True(DateTimeOffset.UtcNow - snapshot.RawReceivedUtc!.Value < TimeSpan.FromSeconds(2),
                $"the core snapshot is stale: received {snapshot.RawReceivedUtc:O}");
            Assert.True(snapshot.ProgramFrameCount >= 60);
        }
        finally
        {
            try { Directory.Delete(directory, recursive: true); }
            catch (IOException) { /* node may still hold the trace until process teardown */ }
        }
    }

    // #1415: a program-tally-fact that shows Program on another scene (a cold Take's hold releasing)
    // makes the bridge poll the snapshot at once. The fake core emits each fact 120 ms after a poll
    // reply, so the 250 ms timer's next poll is ~125 ms away; the event-driven poll arrives within a
    // few ms. Before #1415 every gap was the timer's.
    [Fact]
    public async Task AProgramTallyFactShowingANewScenePollsTheSnapshotAtOnce()
    {
        var directory = Path.Combine(Path.GetTempPath(), "corevideo-cutpoll-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(directory);
        try
        {
            var script = Path.Combine(directory, "cut-core.cjs");
            var trace = Path.Combine(directory, "trace.txt");
            await File.WriteAllTextAsync(script, """
                const fs = require('node:fs'), readline = require('node:readline');
                const trace = process.env.COREVIDEO_POLL_TRACE;
                const profile = {name:'cut-fake',renderer:'software',maxProgramResolution:'1920x1080'};
                let facts = 0, pending = false;
                console.log(JSON.stringify({id:'handshake',ok:true,type:'handshake',protocolVersion:{major:1,minor:0},profile}));
                readline.createInterface({input:process.stdin}).on('line', line => {
                  const m = JSON.parse(line);
                  let response = {id:m.id, ok:true, type:m.type};
                  if (m.type === 'handshake') response = {...response, protocolVersion:{major:1,minor:0}, profile};
                  if (m.type === 'media-core-sync') {
                    fs.appendFileSync(trace, 'sync ' + Date.now() + '\n');
                    response.state = {health:{frameCount:1}, profile, programFrameCount:1};
                    if (!pending && facts < 8) {
                      pending = true;
                      setTimeout(() => {
                        pending = false;
                        facts += 1;
                        fs.appendFileSync(trace, 'fact ' + Date.now() + '\n');
                        console.log(JSON.stringify({type:'program-tally-fact', coreEpoch:'e1', stagedQpcMs:1,
                          program:{revision:facts, sceneId: facts % 2 ? 'a' : 'b', sources:[]},
                          preview:{revision:facts, sceneId:'p', sources:[]}}));
                      }, 120);
                    }
                  }
                  console.log(JSON.stringify(response));
                });
                """);
            await using var bridge = new MediaCoreBridgeService(new MediaCoreSupervisor(new MediaCoreSupervisorOptions
            {
                Command = "node", Args = [script], WorkingDirectory = Path.GetTempPath(),
                Environment = new Dictionary<string, string> { ["COREVIDEO_POLL_TRACE"] = trace },
                HandshakeRequestTimeoutMs = 5000, RequestTimeoutMs = 3000, FrameDrainIntervalMs = 100000
            }));
            Assert.NotNull(await bridge.StartAsync());

            var gaps = new List<long>();
            var deadline = DateTime.UtcNow + TimeSpan.FromSeconds(15);
            while (DateTime.UtcNow < deadline)
            {
                await Task.Delay(TimeSpan.FromMilliseconds(200));
                gaps.Clear();
                var lines = await ReadTraceLinesAsync(trace);
                var factCount = 0;
                for (var i = 0; i < lines.Length; i++)
                {
                    if (!lines[i].StartsWith("fact ", StringComparison.Ordinal)) continue;
                    // The first fact of a core only records the scene on air (nothing to catch up on).
                    if (++factCount == 1) continue;
                    var factAt = long.Parse(lines[i][5..]);
                    var next = lines.Skip(i + 1).FirstOrDefault(l => l.StartsWith("sync ", StringComparison.Ordinal));
                    if (next is not null) gaps.Add(long.Parse(next[5..]) - factAt);
                }
                if (gaps.Count >= 5) break;
            }
            Assert.True(gaps.Count >= 5, $"too few scene-change facts were followed by a poll: {gaps.Count}");
            // Each scene change is followed by a poll well before the timer's (~125 ms away). The median,
            // not every gap, so one scheduler hiccup on a loaded runner cannot fail it.
            var median = gaps.OrderBy(g => g).ElementAt(gaps.Count / 2);
            Assert.True(median < 60, $"the snapshot was not polled at the cut: gaps {string.Join(",", gaps)} ms");
        }
        finally
        {
            try { Directory.Delete(directory, recursive: true); }
            catch (IOException) { /* node may still hold the trace until process teardown */ }
        }
    }

    // File.ReadAllLinesAsync uses FileShare.Read; the fake core appends with
    // fs.appendFileSync. On Windows that races as IOException "used by another process".
    // The fake creates the trace on its first traced request, so a missing file means "no lines
    // yet": a runner where node starts slowly used to throw FileNotFoundException here.
    private static async Task<string[]> ReadTraceLinesAsync(string path)
    {
        for (var attempt = 0; ; attempt++)
        {
            if (!File.Exists(path)) return [];
            try
            {
                await using var stream = new FileStream(
                    path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
                using var reader = new StreamReader(stream);
                var text = await reader.ReadToEndAsync();
                return text.Split(['\r', '\n'], StringSplitOptions.RemoveEmptyEntries);
            }
            catch (FileNotFoundException) { return []; }
            catch (IOException) when (attempt < 8)
            {
                await Task.Delay(50);
            }
        }
    }
}
