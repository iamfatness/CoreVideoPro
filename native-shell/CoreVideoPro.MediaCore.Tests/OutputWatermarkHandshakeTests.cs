using System.Diagnostics;
using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Platform phase 2, Task 8: the launch-only trial watermark through the supervisor (contract P2,
/// docs/reference/output-watermark.md "The shell side"). Each core process decides at its first handshake; once the
/// shell clears it, every later respawn handshakes without it; before that, a respawn handshakes with <c>trial</c>.</summary>
public sealed class OutputWatermarkHandshakeTests
{
    // A fake core: traces every request it reads (with its generation), answers handshakes (echoing the watermark the
    // way the real core does) and every other request with ok. Generation 1 exits when the exit file appears.
    private const string FakeCore = """
        const fs = require('node:fs'), readline = require('node:readline');
        const trace = process.env.CVP_WM_TRACE, exitFile = process.env.CVP_WM_EXIT;
        const gen = (fs.existsSync(trace) ? fs.readFileSync(trace, 'utf8').split('\n').filter(l => l.includes('"started"')).length : 0) + 1;
        fs.appendFileSync(trace, JSON.stringify({gen, started: true}) + '\n');
        if (process.env.CVP_WM_BOOTSTRAP === '1')
          console.log(JSON.stringify({id:'handshake',ok:true,type:'handshake',protocolVersion:{major:1,minor:0},profile:{name:'bootstrap-' + gen,renderer:'software',maxProgramResolution:'1920x1080'}}));
        readline.createInterface({input: process.stdin}).on('line', line => {
          const m = JSON.parse(line);
          fs.appendFileSync(trace, JSON.stringify({gen, request: m}) + '\n');
          const r = {id: m.id, ok: true, type: m.type};
          if (m.type === 'handshake') {
            r.protocolVersion = {major:1, minor:0};
            r.profile = {name: 'fake-' + gen, renderer: 'software', maxProgramResolution: '1920x1080'};
            if (m.outputWatermark !== undefined) r.outputWatermark = m.outputWatermark === 'trial' ? 'trial' : 'off';
          }
          if (m.type === 'set-output-watermark') r.state = 'off';
          const delay = m.type === 'handshake' ? Number(process.env.CVP_WM_HANDSHAKE_DELAY_MS || 0) : 0;
          if (delay > 0) setTimeout(() => console.log(JSON.stringify(r)), delay); else console.log(JSON.stringify(r));
        });
        setInterval(() => { if (gen === 1 && exitFile && fs.existsSync(exitFile)) process.exit(23); }, 10);
        """;

    private sealed class Fixture : IAsyncDisposable
    {
        private readonly string _directory = Path.Combine(Path.GetTempPath(), "corevideo-wm-" + Guid.NewGuid().ToString("N"));
        public string Trace => Path.Combine(_directory, "trace.jsonl");
        public string ExitFile => Path.Combine(_directory, "exit-first");
        public MediaCoreSupervisor Supervisor { get; }

        public Fixture(bool outputWatermark, bool bootstrap, int maxRestarts = 0, int handshakeDelayMs = 0)
        {
            Directory.CreateDirectory(_directory);
            var script = Path.Combine(_directory, "fake-core.cjs");
            File.WriteAllText(script, FakeCore);
            Supervisor = new MediaCoreSupervisor(new MediaCoreSupervisorOptions
            {
                Command = "node", Args = [script], WorkingDirectory = Path.GetTempPath(),
                Environment = new Dictionary<string, string>
                {
                    ["CVP_WM_TRACE"] = Trace, ["CVP_WM_EXIT"] = ExitFile, ["CVP_WM_BOOTSTRAP"] = bootstrap ? "1" : "0",
                    ["CVP_WM_HANDSHAKE_DELAY_MS"] = handshakeDelayMs.ToString(System.Globalization.CultureInfo.InvariantCulture)
                },
                // A request-only fake waits this long for a bootstrap line before the explicit handshake.
                HandshakeRequestTimeoutMs = bootstrap ? 30000 : 1000,
                RequestTimeoutMs = 10000, FrameDrainIntervalMs = 100000, MaxRestarts = maxRestarts,
                OutputWatermark = outputWatermark
            });
        }

        public IReadOnlyList<(int Gen, JsonElement Request)> Requests()
        {
            var requests = new List<(int, JsonElement)>();
            // #1618: read shared. File.ReadAllLines denied the fake's appendFileSync (EBUSY), which killed node mid-handshake.
            foreach (var line in SharedFile.ReadAllLines(Trace))  // empty until the fake core starts
            {
                if (string.IsNullOrWhiteSpace(line)) continue;
                using var document = JsonDocument.Parse(line);
                if (document.RootElement.TryGetProperty("request", out var request))
                    requests.Add((document.RootElement.GetProperty("gen").GetInt32(), request.Clone()));
            }
            return requests;
        }

        public IReadOnlyList<JsonElement> Of(string type, int? gen = null) => Requests()
            .Where(r => (gen is null || r.Gen == gen) && r.Request.GetProperty("type").GetString() == type)
            .Select(r => r.Request).ToList();

        public async Task RespawnAsync()
        {
            var replacement = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
            var profiles = 0;
            Supervisor.ProfileChanged += _ => { if (Interlocked.Increment(ref profiles) == 1) replacement.TrySetResult(); };
            await File.WriteAllTextAsync(ExitFile, "exit");
            await replacement.Task.WaitAsync(TimeSpan.FromSeconds(30));
        }

        public async ValueTask DisposeAsync()
        {
            await Supervisor.DisposeAsync();
            try { Directory.Delete(_directory, recursive: true); } catch (IOException) { } catch (UnauthorizedAccessException) { }
        }
    }

    private static string? WatermarkOf(JsonElement handshake) =>
        handshake.TryGetProperty("outputWatermark", out var value) ? value.GetString() : null;

    [Fact]
    public async Task Handshake_carries_trial_only_when_option_set()
    {
        // Trial, against a core that announces itself (as the real core does): the supervisor does not adopt the
        // bootstrap line; it sends the explicit handshake at once, carrying the trial watermark.
        await using (var trial = new Fixture(outputWatermark: true, bootstrap: true))
        {
            var started = Stopwatch.StartNew();
            var profile = await trial.Supervisor.StartAsync().WaitAsync(TimeSpan.FromSeconds(30));
            Assert.True(started.Elapsed < TimeSpan.FromSeconds(15), $"trial start waited {started.Elapsed} for a bootstrap line");
            Assert.Equal("fake-1", profile?.Name);
            var handshake = Assert.Single(trial.Of("handshake"));
            Assert.Equal("trial", WatermarkOf(handshake));
        }

        // Licensed, explicit handshake (request-only core): no outputWatermark field at all.
        await using (var licensed = new Fixture(outputWatermark: false, bootstrap: false))
        {
            Assert.NotNull(await licensed.Supervisor.StartAsync().WaitAsync(TimeSpan.FromSeconds(30)));
            Assert.All(licensed.Of("handshake"), handshake => Assert.Null(WatermarkOf(handshake)));
            Assert.NotEmpty(licensed.Of("handshake"));
        }

        // Licensed, bootstrap core: unchanged from before this task (the bootstrap line is adopted, nothing is sent).
        await using (var licensed = new Fixture(outputWatermark: false, bootstrap: true))
        {
            Assert.Equal("bootstrap-1", (await licensed.Supervisor.StartAsync().WaitAsync(TimeSpan.FromSeconds(30)))?.Name);
            Assert.DoesNotContain(licensed.Requests(), r => r.Request.TryGetProperty("outputWatermark", out _));
            Assert.Empty(licensed.Of("set-output-watermark"));
        }
    }

    [Fact]
    public async Task Trial_launch_handshake_is_the_licensed_effective_handshake_plus_the_watermark()
    {
        // Fix round 1 (I1, spec 8.6). A licensed real core announces itself and the supervisor adopts that line: it is
        // sent no handshake, so it gets no F.0 catalog opt-in. The trial's launch handshake must therefore add exactly
        // one thing to that: the watermark field.
        await using (var licensed = new Fixture(outputWatermark: false, bootstrap: true))
        {
            await licensed.Supervisor.StartAsync().WaitAsync(TimeSpan.FromSeconds(30));
            Assert.Empty(licensed.Of("handshake"));  // licensed-effective: no handshake fields at all
        }

        await using var trial = new Fixture(outputWatermark: true, bootstrap: true);
        await trial.Supervisor.StartAsync().WaitAsync(TimeSpan.FromSeconds(30));
        var handshake = Assert.Single(trial.Of("handshake"));
        Assert.Equal(new[] { "id", "outputWatermark", "type" },
            handshake.EnumerateObject().Select(p => p.Name).OrderBy(n => n, StringComparer.Ordinal));
        Assert.Equal("trial", handshake.GetProperty("outputWatermark").GetString());
        Assert.False(handshake.TryGetProperty("graphicsCatalog", out _));
    }

    [Fact]
    public async Task Clear_landing_during_the_trial_handshake_is_sent_once_when_it_completes()
    {
        await using var trial = new Fixture(outputWatermark: true, bootstrap: true, handshakeDelayMs: 1500);
        var start = trial.Supervisor.StartAsync();
        // Wait until the trial handshake is on the wire but unanswered, then clear.
        var deadline = DateTime.UtcNow.AddSeconds(20);
        while (trial.Of("handshake").Count == 0 && DateTime.UtcNow < deadline) await Task.Delay(20);
        Assert.Single(trial.Of("handshake"));
        Assert.Null(trial.Supervisor.Profile);
        await trial.Supervisor.ClearOutputWatermarkAsync(CancellationToken.None).WaitAsync(TimeSpan.FromSeconds(30));
        Assert.Empty(trial.Of("set-output-watermark"));  // nothing to clear yet: the core has not answered

        await start.WaitAsync(TimeSpan.FromSeconds(30));
        deadline = DateTime.UtcNow.AddSeconds(20);
        while (trial.Of("set-output-watermark").Count == 0 && DateTime.UtcNow < deadline) await Task.Delay(20);
        var clear = Assert.Single(trial.Of("set-output-watermark"));
        Assert.False(clear.GetProperty("enabled").GetBoolean());
        await trial.Supervisor.ClearOutputWatermarkAsync(CancellationToken.None).WaitAsync(TimeSpan.FromSeconds(30));
        await Task.Delay(200);
        Assert.Single(trial.Of("set-output-watermark"));
    }

    [Fact]
    public async Task Clear_sends_set_output_watermark_false_once()
    {
        await using (var trial = new Fixture(outputWatermark: true, bootstrap: true))
        {
            await using var bridge = new MediaCoreBridgeService(trial.Supervisor);
            await trial.Supervisor.StartAsync().WaitAsync(TimeSpan.FromSeconds(30));
            await bridge.ClearOutputWatermarkAsync(CancellationToken.None).WaitAsync(TimeSpan.FromSeconds(30));
            await bridge.ClearOutputWatermarkAsync(CancellationToken.None).WaitAsync(TimeSpan.FromSeconds(30));
            var clear = Assert.Single(trial.Of("set-output-watermark"));
            Assert.False(clear.GetProperty("enabled").GetBoolean());
        }

        // A licensed core never had the watermark: clearing sends nothing.
        await using (var licensed = new Fixture(outputWatermark: false, bootstrap: true))
        {
            await licensed.Supervisor.StartAsync().WaitAsync(TimeSpan.FromSeconds(30));
            await licensed.Supervisor.ClearOutputWatermarkAsync(CancellationToken.None).WaitAsync(TimeSpan.FromSeconds(30));
            Assert.Empty(licensed.Of("set-output-watermark"));
        }
    }

    [Fact]
    public async Task Clear_before_the_core_is_running_sends_nothing_and_the_first_handshake_omits_it()
    {
        await using var trial = new Fixture(outputWatermark: true, bootstrap: true);
        await trial.Supervisor.ClearOutputWatermarkAsync(CancellationToken.None).WaitAsync(TimeSpan.FromSeconds(30));
        Assert.Equal("bootstrap-1", (await trial.Supervisor.StartAsync().WaitAsync(TimeSpan.FromSeconds(30)))?.Name);
        Assert.DoesNotContain(trial.Requests(), r => r.Request.TryGetProperty("outputWatermark", out _));
        Assert.Empty(trial.Of("set-output-watermark"));
    }

    [Fact]
    public async Task Respawn_after_clear_handshakes_without_watermark()
    {
        await using var trial = new Fixture(outputWatermark: true, bootstrap: false, maxRestarts: 1);
        await trial.Supervisor.StartAsync().WaitAsync(TimeSpan.FromSeconds(30));
        Assert.Equal("trial", WatermarkOf(Assert.Single(trial.Of("handshake", gen: 1))));
        await trial.Supervisor.ClearOutputWatermarkAsync(CancellationToken.None).WaitAsync(TimeSpan.FromSeconds(30));
        Assert.Single(trial.Of("set-output-watermark", gen: 1));

        await trial.RespawnAsync();  // generation 1 crashes; the supervisor respawns and handshakes generation 2

        var respawned = trial.Of("handshake", gen: 2);
        Assert.NotEmpty(respawned);
        Assert.All(respawned, handshake => Assert.Null(WatermarkOf(handshake)));
        Assert.Empty(trial.Of("set-output-watermark", gen: 2));
        Assert.Equal(1, trial.Supervisor.Health.RestartCount);
    }

    [Fact]
    public async Task Respawn_before_clear_handshakes_with_trial()
    {
        await using var trial = new Fixture(outputWatermark: true, bootstrap: true, maxRestarts: 1);
        await trial.Supervisor.StartAsync().WaitAsync(TimeSpan.FromSeconds(30));
        Assert.Equal("trial", WatermarkOf(Assert.Single(trial.Of("handshake", gen: 1))));

        await trial.RespawnAsync();

        Assert.Equal("trial", WatermarkOf(Assert.Single(trial.Of("handshake", gen: 2))));
        Assert.Equal("fake-2", trial.Supervisor.Profile?.Name);
    }

    [Theory]
    [InlineData("off", null)]
    [InlineData("on", null)]
    [InlineData("unavailable", "output-watermark-unavailable")]
    [InlineData("unsupported", null)]
    public void Snapshot_output_watermark_fact_parses_all_states(string state, string? reason)
    {
        var fact = reason is null ? $$"""{"state":"{{state}}"}""" : $$"""{"state":"{{state}}","reason":"{{reason}}"}""";
        using var response = JsonDocument.Parse(
            """{"ok":true,"snapshot":{"health":null,"profile":null,"compositor":{"status":"live","outputWatermark":""" + fact + "}}}");
        var snapshot = NativeMediaCoreStateMapper.MapNativeWireStateToSnapshot(0, 0, CoreProtocolParser.TryParseWireState(response)!);
        var parsed = Assert.IsType<OutputWatermarkFact>(snapshot.Compositor.OutputWatermark);
        Assert.Equal(state, parsed.State);
        Assert.Equal(reason, parsed.Reason);

        // A core from before P2 sends no node.
        using var older = JsonDocument.Parse("""{"ok":true,"snapshot":{"health":null,"profile":null,"compositor":{"status":"live"}}}""");
        Assert.Null(NativeMediaCoreStateMapper.MapNativeWireStateToSnapshot(0, 0, CoreProtocolParser.TryParseWireState(older)!).Compositor.OutputWatermark);
    }
}
