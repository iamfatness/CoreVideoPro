using System.Text.Json;
using System.Text.Json.Nodes;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>#1420 O1 (spec 8, "Upgrade, keep deliberate choices"): rows on built-in pack looks are re-pinned to the newest shipped
/// version; a row whose Motion is the old built-in default (Fade 300/200 at 1.0x) becomes Pack motion; every deliberate choice is kept;
/// the show is backed up first; one launch.log line lists every row changed and kept; a row on air or cued waits for the next launch.</summary>
public sealed class GraphicsPackMotionMigrationTests : IDisposable
{
    private readonly string _directory = Path.Combine(Path.GetTempPath(), "cvp-pack-motion-migration-" + Guid.NewGuid().ToString("N"));
    public void Dispose() { try { Directory.Delete(_directory, true); } catch (DirectoryNotFoundException) { } }

    private static readonly JsonSerializerOptions Web = new(JsonSerializerDefaults.Web);
    private static string Hash(string text) => Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(System.Text.Encoding.UTF8.GetBytes(text))).ToLowerInvariant();

    private static NativeGraphicsTemplate Pack(string id, int version, string pack = "studio-hour", string tileName = "") => new()
    {
        SchemaVersion = 1, TemplateId = id, TemplateVersion = version, Name = id, Family = tileName.Length > 0 ? "tile-name" : "lower-third",
        Runtime = "declarative", BuiltIn = true, Pack = new() { Id = pack, Name = pack }, TileName = tileName, ManifestHash = Hash(id + "@" + version),
        Definition = JsonSerializer.SerializeToElement(new { templateId = id, templateVersion = version, metadata = new { pack } }),
    };
    /// <summary>An old version the shell reinstalled from a show pin: the core lists it as an operator import (no pack, not built in); its
    /// document still names the pack it shipped in (<c>metadata.pack</c>).</summary>
    private static NativeGraphicsTemplate Import(string id, int version, string pack = "studio-hour") => Pack(id, version, pack) with { BuiltInWire = false, Pack = null };

    private const string DesignId = "design-lower-third-a1b2c3";
    private static readonly IReadOnlyList<NativeGraphicsTemplate> Catalog = [
        Import("studio-hour-lower-third", 1), Pack("studio-hour-lower-third", 2),
        Import("studio-hour-tile-name", 1), Pack("studio-hour-tile-name", 2, tileName: "full"), Pack("studio-hour-tile-name-compact", 2, tileName: "compact"),
        GraphicsWireCatalog.Curated("centered-title"),
        new() { TemplateId = DesignId, TemplateVersion = 1, Name = "Lower third", Family = "lower-third", Runtime = "declarative", ManifestHash = Hash(DesignId),
            Definition = JsonSerializer.SerializeToElement(new { templateId = DesignId, templateVersion = 1 }) },
    ];

    private static NativeGraphicsAnimations Slide => GraphicsBuilder.MotionFor("slide-left", 300)!;
    private static NativeGraphicsAnimations Cut => GraphicsBuilder.MotionFor("cut", 300)!;
    private static NativeGraphicsAnimations SlowFade => GraphicsBuilder.PackFade with {
        In = GraphicsBuilder.PackFade.In with { DurationMs = 600 }, Out = GraphicsBuilder.PackFade.Out with { DurationMs = 400 } };

    private static GraphicsPlaylistRow Row(string id, string name, string template = "studio-hour-lower-third", NativeGraphicsAnimations? motion = null,
        double? speed = null, string kind = GraphicsPlaylistRow.Guest, int version = 1) =>
        new() { Id = id, Kind = kind, Name = name, TemplateId = template, TemplateVersion = version, Motion = motion, MotionSpeed = speed };
    private static GraphicsPlaylistRow TileRow() => Row("tile-names", "Tile names", "studio-hour-tile-name", kind: GraphicsPlaylistRow.TileNames);
    private static readonly IReadOnlySet<string> NoneOnAir = new HashSet<string>(StringComparer.Ordinal);

    [Fact] public void DefaultFadeBecomesPackMotionAndRowsRepin()
    {
        // The v1.4.0 Builder wrote a fade with direction "left" and layers "own": the default all the same.
        var v14Fade = GraphicsBuilder.PackFade with { In = GraphicsBuilder.PackFade.In with { Direction = "left" }, Layers = "own" };
        var rows = new[] { Row("guest", "Guest", motion: v14Fade), TileRow(), Row("plain", "Plain"),
            Row("image", "Image", template: "") with { Kind = GraphicsPlaylistRow.Logo, Image = new("studio-hour-lower-third", 1, "logo") } };
        var (migrated, log) = GraphicsPackMotionMigration.Migrate(rows, Catalog, NoneOnAir);
        var guest = migrated.Single(r => r.Id == "guest");
        Assert.Equal((2, null, null), (guest.TemplateVersion, guest.Motion, guest.MotionSpeed));
        Assert.Equal(2, migrated.Single(r => r.Id == "tile-names").TemplateVersion);   // the Tile names row is re-pinned too
        Assert.Equal(2, migrated.Single(r => r.Id == "plain").TemplateVersion);
        Assert.Equal(2, migrated.Single(r => r.Id == "image").Image!.TemplateVersion);
        Assert.True(migrated.Where(r => r.Id != "image").All(r => r.IsValid));
        Assert.Equal(rows[3] with { Image = rows[3].Image! with { TemplateVersion = 2 } }, migrated[3]);   // only the image's pin moved
        var line = Assert.Single(log);
        Assert.Contains("Guest (v1→v2, Fade→Pack motion)", line);
        Assert.Contains("Tile names (v1→v2)", line);

        // Idempotent: the upgraded rows have nothing left to change.
        Assert.Equal("changed: none; kept: none", Assert.Single(GraphicsPackMotionMigration.Migrate(migrated, Catalog, NoneOnAir).Log));
    }

    [Fact] public void DeliberateChoicesAreKept()
    {
        var rows = new[] { Row("slide", "Slide row", motion: Slide), Row("cut", "Cut row", motion: Cut), Row("slow", "Slow row", motion: SlowFade),
            Row("fast", "Fast row", motion: GraphicsBuilder.PackFade, speed: 1.5) };
        var (migrated, log) = GraphicsPackMotionMigration.Migrate(rows, Catalog, NoneOnAir);
        foreach (var before in rows)
        {
            var after = migrated.Single(r => r.Id == before.Id);
            Assert.Equal(2, after.TemplateVersion);
            Assert.Equal(before.Motion, after.Motion);
            Assert.Equal(before.MotionSpeed, after.MotionSpeed);
        }
        Assert.EndsWith("kept: Slide row (Slide), Cut row (Cut), Slow row (Fade 600 ms), Fast row (speed 1.5×)", Assert.Single(log));
    }

    [Fact] public void CuratedAndDesignRowsAreUntouched()
    {
        var rows = new[] { Row("title", "Title", "centered-title", GraphicsBuilder.PackFade, kind: GraphicsPlaylistRow.Title),
            Row("design", "Design", DesignId, GraphicsBuilder.PackFade), Row("newest", "Newest", motion: GraphicsBuilder.PackFade, version: 2) };
        var (migrated, log) = GraphicsPackMotionMigration.Migrate(rows, Catalog, NoneOnAir);
        for (var i = 0; i < rows.Length; i++) Assert.Same(rows[i], migrated[i]);   // a row already on the newest version is a choice made in this build
        Assert.Equal("changed: none; kept: none", Assert.Single(log));
    }

    [Fact] public async Task OnAirOrCuedRowsWaitForTheNextLaunch()
    {
        var rows = new[] { Row("live", "Live", motion: GraphicsBuilder.PackFade), Row("guest", "Guest", motion: GraphicsBuilder.PackFade) };
        var onAir = new HashSet<string>(StringComparer.Ordinal) { "live" };
        var (migrated, log) = GraphicsPackMotionMigration.Migrate(rows, Catalog, onAir);
        Assert.Same(rows[0], migrated[0]);
        Assert.Equal("changed: Guest (v1→v2, Fade→Pack motion); kept: none; waits for next launch: Live (on air or cued)", Assert.Single(log));

        // Saved: the other rows are upgraded, the flag stays false, and the next launch upgrades the waiting row and sets it.
        var library = await SavedShow(rows);
        var lines = new List<string>();
        await GraphicsPackMotionMigration.ApplyAsync(library, Catalog, onAir, lines.Add, new DateTime(2026, 12, 15, 9, 0, 0));
        Assert.False(library.Document.PackMotionMigrated);
        Assert.Equal((1, 2), (library.Document.Playlist[0].TemplateVersion, library.Document.Playlist[1].TemplateVersion));
        lines.Clear();
        await GraphicsPackMotionMigration.ApplyAsync(library, Catalog, NoneOnAir, lines.Add, new DateTime(2026, 12, 16, 9, 0, 0));
        Assert.True(library.Document.PackMotionMigrated);
        Assert.Equal((2, null), (library.Document.Playlist[0].TemplateVersion, library.Document.Playlist[0].Motion));
        Assert.Equal("changed: Live (v1→v2, Fade→Pack motion); kept: none", lines.Last());
        Assert.Single(Backups());   // one backup per show, kept from the first run
    }

    [Fact] public void OneLogLineListsEveryChangedAndKeptRow()
    {
        var rows = new[] { Row("guest", "Guest", motion: GraphicsBuilder.PackFade), TileRow(), Row("slide", "Slide", motion: Slide),
            Row("fast", "Fast", motion: GraphicsBuilder.PackFade, speed: 1.5), Row("slow-slide", "Slow slide", motion: Slide, speed: 0.5),
            Row("title", "Title", "centered-title", kind: GraphicsPlaylistRow.Title), Row("live", "Live", motion: Cut) };
        var (_, log) = GraphicsPackMotionMigration.Migrate(rows, Catalog, new HashSet<string>(StringComparer.Ordinal) { "live" });
        Assert.Equal("changed: Guest (v1→v2, Fade→Pack motion), Tile names (v1→v2), Slide (v1→v2), Fast (v1→v2), Slow slide (v1→v2); " +
            "kept: Slide (Slide), Fast (speed 1.5×), Slow slide (Slide, speed 0.5×); waits for next launch: Live (on air or cued)", Assert.Single(log));
    }

    [Fact] public async Task BackupIsWrittenBeforeTheSaveAndAFailedBackupStopsTheUpgrade()
    {
        var rows = new[] { Row("guest", "Guest", motion: GraphicsBuilder.PackFade), TileRow() };
        var library = await SavedShow(rows);
        var path = library.DocumentPath;
        var before = await File.ReadAllBytesAsync(path);

        // A directory squatting on the timestamped name makes the copy fail: nothing is saved and the flag stays false.
        var stamp = new DateTime(2026, 12, 15, 9, 30, 0);
        var blocker = path + "." + GraphicsPackMotionMigration.BackupTag + "-" + stamp.ToString("yyyyMMddHHmmss") + ".bak";
        Directory.CreateDirectory(blocker);
        var log = new List<string>();
        Assert.Equal("", await GraphicsPackMotionMigration.ApplyAsync(library, Catalog, NoneOnAir, log.Add, stamp));
        Assert.Equal(before, await File.ReadAllBytesAsync(path));
        Assert.False(library.Document.PackMotionMigrated);
        Assert.StartsWith("not run: the pre-upgrade backup could not be written", Assert.Single(log));
        Directory.Delete(blocker);

        // Then it runs: the backup is the document as it was, and its line comes before the one summary line.
        log.Clear();
        var notice = await GraphicsPackMotionMigration.ApplyAsync(library, Catalog, NoneOnAir, log.Add, stamp);
        var backup = Assert.Single(Backups());
        Assert.Equal("default.json.pre-pack-motion-20261215093000.bak", Path.GetFileName(backup));
        Assert.Equal(before, await File.ReadAllBytesAsync(backup));
        Assert.Equal(["backup written: " + backup, "changed: Guest (v1→v2, Fade→Pack motion), Tile names (v1→v2); kept: none"], log);
        Assert.True(library.Document.PackMotionMigrated);
        Assert.Contains("default.json.pre-pack-motion-20261215093000.bak", notice);
    }

    [Fact] public async Task RunsOnceThenTheFlagHoldsIt()
    {
        Assert.DoesNotContain("packMotionMigrated", JsonSerializer.Serialize(new GraphicsShowDocument(), GraphicsDocumentStore.JsonOptions), StringComparison.Ordinal);
        Assert.False(GraphicsPackMotionMigration.CatalogReady([Import("studio-hour-lower-third", 1)]));   // packs not loaded yet: wait
        Assert.True(GraphicsPackMotionMigration.CatalogReady(Catalog));

        var library = await SavedShow([Row("plain", "Plain")]);
        var log = new List<string>();
        await GraphicsPackMotionMigration.ApplyAsync(library, Catalog, NoneOnAir, log.Add, DateTime.Now);
        Assert.True(library.Document.PackMotionMigrated);
        var saved = await File.ReadAllBytesAsync(library.DocumentPath);
        Assert.Contains("\"packMotionMigrated\": true", System.Text.Encoding.UTF8.GetString(saved), StringComparison.Ordinal);
        Assert.True((await new GraphicsDocumentStore(library.DocumentPath).LoadAsync()).Document.PackMotionMigrated);

        // A later catalog with a newer version does not run it again: the flag holds it.
        log.Clear();
        Assert.Equal("", await GraphicsPackMotionMigration.ApplyAsync(library, [.. Catalog, Pack("studio-hour-lower-third", 3)], NoneOnAir, log.Add, DateTime.Now));
        Assert.Empty(log);
        Assert.Equal(saved, await File.ReadAllBytesAsync(library.DocumentPath));
    }

    // Found by the real-app check on a copy of the owner's show: the core loads its packs one at a time and publishes after each, so a run
    // after News: Signal loaded upgraded only its rows and set the flag, leaving the Studio Hour and Office Hours rows on v1 for good.
    [Fact] public async Task RowsOfAPackStillLoadingWaitForTheNextLaunch()
    {
        IReadOnlyList<NativeGraphicsTemplate> partial = [Import("studio-hour-lower-third", 1), Import("news-signal-tile-name", 1, "news-signal"),
            Pack("news-signal-tile-name", 2, "news-signal", "full"), Pack("news-signal-tile-name-compact", 2, "news-signal", "compact")];
        var rows = new[] { Row("guest", "Guest", motion: GraphicsBuilder.PackFade), Row("tile-names", "Tile names", "news-signal-tile-name", kind: GraphicsPlaylistRow.TileNames) };
        var library = await SavedShow(rows, partial);
        Assert.Equal(["studio-hour"], GraphicsPackMotionMigration.PacksNotLoaded(library.Document, partial));

        var log = new List<string>();
        await GraphicsPackMotionMigration.ApplyAsync(library, partial, NoneOnAir, log.Add, new DateTime(2026, 12, 15, 9, 0, 0));
        Assert.Equal("changed: Tile names (v1→v2); kept: none; waits for next launch: Guest (pack studio-hour not loaded)", log.Last());
        Assert.False(library.Document.PackMotionMigrated);
        Assert.Equal(1, library.Document.Playlist.Single(r => r.Id == "guest").TemplateVersion);

        // The next launch, with every pack listed, upgrades it and sets the flag.
        IReadOnlyList<NativeGraphicsTemplate> full = [.. partial, Pack("studio-hour-lower-third", 2)];
        _state = _state with { Templates = full }; _session!.Observe(_state);
        Assert.Empty(GraphicsPackMotionMigration.PacksNotLoaded(library.Document, full));
        log.Clear();
        await GraphicsPackMotionMigration.ApplyAsync(library, full, NoneOnAir, log.Add, new DateTime(2026, 12, 16, 9, 0, 0));
        Assert.Equal("changed: Guest (v1→v2, Fade→Pack motion); kept: none", log.Last());
        Assert.True(library.Document.PackMotionMigrated);
    }

    // ---- fix round 1 ------------------------------------------------------------------------------------------------------------

    // Review I1: the plan is made after the backup, from the document and the on-air set as they are then. An operator save that lands
    // while the backup is written survives, and a row taken to air in that window waits.
    [Fact] public async Task AnOperatorEditDuringTheBackupSurvivesAndARowTakenThenWaits()
    {
        var rows = new[] { Row("guest", "Guest", motion: GraphicsBuilder.PackFade), Row("live", "Live", motion: GraphicsBuilder.PackFade), TileRow() };
        var library = await SavedShow(rows);
        var takenToAir = false;
        var log = new List<string>();
        void Log(string line)
        {
            log.Add(line);
            if (!line.StartsWith("backup written: ", StringComparison.Ordinal)) return;
            // The backup has finished; before the upgrade saves, the operator renames Guest, adds a row and takes Live to air.
            var edited = library.Document.Playlist.Select(r => r.Id == "guest" ? r with { Name = "Guest renamed" } : r)
                .Append(Row("added", "Added", "centered-title", kind: GraphicsPlaylistRow.Title)).ToArray();
            Assert.True(library.SavePlaylistAsync(edited).GetAwaiter().GetResult(), library.Status);
            takenToAir = true;
        }
        IReadOnlySet<string> OnAir() => takenToAir ? new HashSet<string>(StringComparer.Ordinal) { "live" } : NoneOnAir;
        await GraphicsPackMotionMigration.ApplyAsync(library, Catalog, OnAir, Log, new DateTime(2026, 12, 15, 9, 0, 0));
        var after = library.Document.Playlist;
        Assert.Contains(after, r => r.Id == "added");
        var guest = after.Single(r => r.Id == "guest");
        Assert.Equal(("Guest renamed", 2, null), (guest.Name, guest.TemplateVersion, guest.Motion));
        Assert.Equal(1, after.Single(r => r.Id == "live").TemplateVersion);
        Assert.False(library.Document.PackMotionMigrated);
        Assert.Equal("changed: Guest renamed (v1→v2, Fade→Pack motion), Tile names (v1→v2); kept: none; waits for next launch: Live (on air or cued)", log.Last());
    }

    // Review m1: a row re-pinned while the session has no full row for the new version gets no pin; the flag stays false so the next
    // launch, with the full catalog, pins it.
    [Fact] public async Task AMissingNewPinKeepsTheFlagFalse()
    {
        IReadOnlyList<NativeGraphicsTemplate> summaryOnly = [Import("studio-hour-lower-third", 1), Pack("studio-hour-lower-third", 2) with { Definition = null }];
        var library = await SavedShow([Row("guest", "Guest", motion: GraphicsBuilder.PackFade)], summaryOnly);
        var log = new List<string>();
        await GraphicsPackMotionMigration.ApplyAsync(library, summaryOnly, NoneOnAir, log.Add, new DateTime(2026, 12, 15, 9, 0, 0));
        Assert.Equal(2, library.Document.Playlist.Single().TemplateVersion);
        Assert.False(library.Document.PackMotionMigrated);
        Assert.Equal("changed: Guest (v1→v2, Fade→Pack motion); kept: none; not pinned yet: studio-hour-lower-third@2 (retries next launch)", log.Last());

        // Next launch: the full row is there; nothing left to re-pin, the save pins it and the flag is set.
        _state = _state with { Templates = Catalog }; _session!.Observe(_state);
        log.Clear();
        await GraphicsPackMotionMigration.ApplyAsync(library, Catalog, NoneOnAir, log.Add, new DateTime(2026, 12, 16, 9, 0, 0));
        Assert.Contains(library.Document.Templates, t => t.TemplateId == "studio-hour-lower-third" && t.TemplateVersion == 2);
        Assert.True(library.Document.PackMotionMigrated);
    }

    // Review m2: a row with no pin whose template the catalog does not list at all (a pack still loading) waits instead of being skipped.
    [Fact] public void AnUnpinnedRowOfAnUnlistedTemplateWaits()
    {
        IReadOnlyList<NativeGraphicsTemplate> partial = [Pack("news-signal-tile-name", 2, "news-signal", "full")];
        var rows = new[] { Row("guest", "Guest", "oh2-qa-question"), Row("title", "Title", "centered-title", kind: GraphicsPlaylistRow.Title) };
        var (_, log) = GraphicsPackMotionMigration.Migrate(rows, [.. partial, GraphicsWireCatalog.Curated("centered-title")], NoneOnAir, pins: []);
        Assert.Equal("changed: none; kept: none; waits for next launch: Guest (template oh2-qa-question not listed)", Assert.Single(log));
        Assert.Equal(["template oh2-qa-question"], GraphicsPackMotionMigration.PacksNotLoaded(new GraphicsShowDocument { Playlist = rows }, [.. partial, GraphicsWireCatalog.Curated("centered-title")]));
    }

    // Review m5: the default timing on whole layers is a deliberate layers choice and is kept.
    [Fact] public void ADefaultTimedFadeOnWholeLayersIsKept()
    {
        var whole = GraphicsBuilder.PackFade with { Layers = "whole" };
        var (migrated, log) = GraphicsPackMotionMigration.Migrate([Row("guest", "Guest", motion: whole)], Catalog, NoneOnAir);
        Assert.Equal(whole, migrated.Single().Motion);
        Assert.Equal("changed: Guest (v1→v2); kept: Guest (Fade, whole graphic)", Assert.Single(log));
    }

    // Review I2: the WinUI step's gate, as a pure decision.
    private static PackMotionGateInput Gate(GraphicsShowDocument? document = null) => new()
    {
        Document = document ?? new GraphicsShowDocument { TileNamesRepaired = true, TileNamesPlacementNormalized = true },
        TemplatesComplete = true, Catalog = Catalog,
    };

    [Fact] public void TheGateWaitsForTheEarlierStepsInOrder()
    {
        Assert.Equal(PackMotionGate.Run, GraphicsPackMotionMigration.Gate(Gate()));
        Assert.Equal(PackMotionGate.Done, GraphicsPackMotionMigration.Gate(Gate() with { Document = Gate().Document with { PackMotionMigrated = true } }));
        // The Tile names repair: pending until its flags are set or its task has finished.
        var unrepaired = Gate(new GraphicsShowDocument { TileNamesRepaired = true });
        Assert.Equal(PackMotionGate.WaitEarlierSteps, GraphicsPackMotionMigration.Gate(unrepaired));
        Assert.Equal(PackMotionGate.Run, GraphicsPackMotionMigration.Gate(unrepaired with { TileNamesRepairTaskCompleted = true }));
        // Solo names: needed and not yet attempted, or running; then its repair the same way.
        Assert.Equal(PackMotionGate.WaitEarlierSteps, GraphicsPackMotionMigration.Gate(Gate() with { SoloNamesNeeded = true }));
        Assert.Equal(PackMotionGate.WaitEarlierSteps, GraphicsPackMotionMigration.Gate(Gate() with { SoloNamesNeeded = true, SoloNamesAttempted = true, SoloNamesRunning = true }));
        Assert.Equal(PackMotionGate.Run, GraphicsPackMotionMigration.Gate(Gate() with { SoloNamesNeeded = true, SoloNamesAttempted = true }));
        Assert.Equal(PackMotionGate.WaitEarlierSteps, GraphicsPackMotionMigration.Gate(Gate() with { SoloNamesRepairNeeded = true }));
        Assert.Equal(PackMotionGate.WaitEarlierSteps, GraphicsPackMotionMigration.Gate(Gate() with { SoloNamesRepairNeeded = true, SoloNamesRepairAttempted = true, SoloNamesRepairRunning = true }));
        Assert.Equal(PackMotionGate.Run, GraphicsPackMotionMigration.Gate(Gate() with { SoloNamesRepairNeeded = true, SoloNamesRepairAttempted = true }));
    }

    [Fact] public void TheGateWaitsForTheCatalogAndThePacksAtMostThirtySecondsAndNeverRunsOnAHostedConsole()
    {
        Assert.Equal(PackMotionGate.WaitCatalog, GraphicsPackMotionMigration.Gate(Gate() with { TemplatesComplete = false }));
        Assert.Equal(PackMotionGate.WaitCatalog, GraphicsPackMotionMigration.Gate(Gate() with { Catalog = [Import("studio-hour-lower-third", 1)] }));
        // A show saved on Studio Hour while only News: Signal is listed: wait for its pack (the caller starts its clock), at most 30 s.
        var row = Row("guest", "Guest");
        var pin = new GraphicsSavedTemplate("studio-hour-lower-third", 1, "h", JsonSerializer.SerializeToElement(new { metadata = new { pack = "studio-hour" } }));
        var show = new GraphicsShowDocument { TileNamesRepaired = true, TileNamesPlacementNormalized = true, Playlist = [row], Templates = [pin] };
        var loading = Gate(show) with { Catalog = [Pack("news-signal-tile-name", 2, "news-signal", "full")] };
        Assert.Equal(PackMotionGate.WaitPacks, GraphicsPackMotionMigration.Gate(loading));
        Assert.Equal(PackMotionGate.WaitPacks, GraphicsPackMotionMigration.Gate(loading with { WaitedForPacks = TimeSpan.FromSeconds(29) }));
        Assert.Equal(TimeSpan.FromSeconds(30), GraphicsPackMotionMigration.PackWait);
        Assert.Equal(PackMotionGate.Run, GraphicsPackMotionMigration.Gate(loading with { WaitedForPacks = TimeSpan.FromSeconds(30) }));
        Assert.Equal(PackMotionGate.Run, GraphicsPackMotionMigration.Gate(loading with { Catalog = Catalog }));
        // A hosted, read-only console never runs it (the caller logs the line once).
        Assert.Equal(PackMotionGate.NotRunHostedReadOnly, GraphicsPackMotionMigration.Gate(Gate() with { HostedReadOnly = true }));
        Assert.Equal(PackMotionGate.WaitEarlierSteps, GraphicsPackMotionMigration.Gate(Gate() with { HostedReadOnly = true, SoloNamesNeeded = true }));
    }

    // ---- the owner-shaped show (Fixtures/owner-show-2026-12.json, sanitized; memory "test with a real upgraded show") ----------

    [Fact] public async Task UpgradeOnTheOwnerShapedShowKeepsDeliberateChoices()
    {
        Directory.CreateDirectory(_directory);
        var path = Path.Combine(_directory, "default.json");
        File.Copy(Path.Combine(AppContext.BaseDirectory, "Fixtures", "owner-show-2026-12.json"), path);
        var fixture = (await new GraphicsDocumentStore(path).LoadAsync()).Document;
        var (shipped, files) = ShippedCatalog();
        // The core lists the shipped packs plus the show's old pins reinstalled as imports (curated looks and the logo as they are).
        var catalog = shipped.Concat(fixture.Templates.Where(p => !shipped.Any(t => t.TemplateId == p.TemplateId && t.TemplateVersion == p.TemplateVersion))
            .Select(PinRow)).ToArray();
        _state = new NativeGraphicsState { CoreEpoch = "core-a", SchemaVersion = 1, Templates = catalog };
        var session = new GraphicsWorkspaceSession(Invoke, () => _state); session.Observe(_state);
        var library = new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(path), session);
        await library.LoadAsync();
        var before = library.Document;
        Assert.False(before.PackMotionMigrated);
        Assert.Empty(GraphicsPackMotionMigration.PacksNotLoaded(before, catalog));
        // Mid-load (only the first packs listed) the gate names the packs the show still needs.
        Assert.Equal(["oh2", "studio-hour"], GraphicsPackMotionMigration.PacksNotLoaded(before,
            catalog.Where(t => t.Pack?.Id is not ("oh2" or "studio-hour")).ToArray()));

        var log = new List<string>();
        var notice = await GraphicsPackMotionMigration.ApplyAsync(library, catalog, NoneOnAir, log.Add, new DateTime(2026, 12, 15, 10, 0, 0));
        Assert.Equal(2, log.Count);
        Assert.StartsWith("backup written: ", log[0]);
        Assert.NotEqual("", notice);
        var after = library.Document;
        Assert.True(after.PackMotionMigrated);

        // Every pack row is re-pinned to the newest shipped version, and its pin is the shipped file (hash and document).
        var hashes = ShippedHashes();
        var packRows = before.Playlist.Where(r => shipped.Any(t => t.TemplateId == r.TemplateId)).ToArray();
        Assert.Equal(["qa-question", "news-signal-anchor", "tile-names", "news-signal-clock-bug", "guest-fade", "guest-slide", "clock-fast"], packRows.Select(r => r.Id));
        foreach (var row in packRows)
        {
            var now = after.Playlist.Single(r => r.Id == row.Id);
            Assert.Equal(shipped.Where(t => t.TemplateId == row.TemplateId).Max(t => t.TemplateVersion), now.TemplateVersion);
            // Owner ruling 2026-12-17: Office Hours ships its v1.4.0 documents as version 1 (authored motion, no roles), so the owner's
            // Q&A row is already on the newest version and is left exactly as it was (template, version, Motion null, fields).
            if (row.Id == "qa-question") { Assert.Equal(row, now); Assert.Equal(1, now.TemplateVersion); }
            else Assert.True(now.TemplateVersion > row.TemplateVersion, row.Id);
            var key = now.TemplateId + "@" + now.TemplateVersion;
            var pin = after.Templates.Single(t => t.TemplateId == now.TemplateId && t.TemplateVersion == now.TemplateVersion);
            Assert.Equal(hashes[key], pin.ManifestHash);
            Assert.True(JsonNode.DeepEquals(JsonNode.Parse(File.ReadAllText(files[key])), JsonNode.Parse(pin.Definition.GetRawText())), key + ": the pin is not the shipped file");
        }
        // Curated looks, the imported logo and the designs are untouched.
        foreach (var row in before.Playlist.Except(packRows)) Assert.Equal(row, after.Playlist.Single(r => r.Id == row.Id));
        Assert.Equal(before.Designs.Count, after.Designs.Count);

        // Deliberate choices are kept; the old default Fade becomes Pack motion; the owner's own rows (all Motion null) stay null.
        Assert.Null(after.Playlist.Single(r => r.Id == "guest-fade").Motion);
        Assert.Equal(before.Playlist.Single(r => r.Id == "guest-slide").Motion, after.Playlist.Single(r => r.Id == "guest-slide").Motion);
        var fast = after.Playlist.Single(r => r.Id == "clock-fast");
        Assert.Equal((before.Playlist.Single(r => r.Id == "clock-fast").Motion, 1.5), (fast.Motion, fast.MotionSpeed!.Value));
        Assert.Equal("fade", fast.Motion!.In.Type);
        foreach (var id in new[] { "qa-question", "news-signal-anchor", "tile-names", "news-signal-clock-bug" }) Assert.Null(after.Playlist.Single(r => r.Id == id).Motion);
        Assert.Contains("Guest fade (v1→v2, Fade→Pack motion)", log[1]);
        Assert.DoesNotContain("Q&A question", log[1]);   // not changed, not kept: nothing to do for the owner's Office Hours Q&A
        Assert.EndsWith("kept: Guest slide (Slide), Clock fast fade (speed 1.5×)", log[1]);

        // The Tile names row still resolves its pair: the row's own News: Signal look, now at v2.
        var tile = after.Playlist.Single(r => r.Kind == GraphicsPlaylistRow.TileNames);
        Assert.Equal(("news-signal-tile-name", 2, "news-signal-tile-name-compact", 2, true, "news-signal", GraphicsTileNames.LookRow),
            GraphicsTileNames.Templates(tile, catalog, after.Playlist));

        // The saved document loads and validates.
        var reloaded = await new GraphicsDocumentStore(path).LoadAsync();
        Assert.False(reloaded.ReadOnly);
        Assert.True(reloaded.Document.PackMotionMigrated);
        Assert.All(reloaded.Document.Playlist, r => Assert.True(r.IsValid, r.Id));

        // The operator's first action: Show on the Guest row plays the pack's own motion.
        var service = new GraphicsPlayoutService(library, Invoke, () => _state, (_, _) => Task.CompletedTask, () => DateTime.UtcNow);
        var guest = after.Playlist.Single(r => r.Id == "news-signal-anchor");
        var shown = await service.PlayInAsync(GraphicsPlayoutService.EntryFor(guest));
        Assert.True(shown.Accepted, shown.Reason + " " + service.Status);
        var create = Assert.Single(Bodies("graphics.instance.create"));
        Assert.Equal(("studio-hour-lower-third-2-line", 2), (create.GetProperty("templateId").GetString(), create.GetProperty("templateVersion").GetInt32()));
        Assert.Equal("own", create.GetProperty("animations").GetProperty("layers").GetString());
        Assert.Equal("studio-hour", create.GetProperty("motionStyle").GetString());
        Assert.Contains(Bodies("graphics.instance.trigger"), b => b.GetProperty("action").GetString() == "show");
    }

    // ---- helpers ------------------------------------------------------------------------------------------------------------------

    private GraphicsWorkspaceSession? _session;
    private async Task<GraphicsWorkspaceLibrary> SavedShow(IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<NativeGraphicsTemplate>? catalog = null)
    {
        _state = new NativeGraphicsState { CoreEpoch = "core-a", SchemaVersion = 1, Templates = catalog ?? Catalog };
        var session = _session = new GraphicsWorkspaceSession(Invoke, () => _state); session.Observe(_state);
        var library = new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(Path.Combine(_directory, "default.json")), session);
        Assert.True(await library.SavePlaylistAsync(rows), library.Status);
        return library;
    }
    private string[] Backups() => Directory.GetFiles(_directory, "default.json." + GraphicsPackMotionMigration.BackupTag + "-*.bak");

    private static string PacksRoot => Path.Combine(ControlRepoPaths.Root, "native", "resources", "graphics-packs");
    private static Dictionary<string, string> ShippedHashes() =>
        JsonNode.Parse(File.ReadAllText(Path.Combine(ControlRepoPaths.Root, "contracts", "graphics-pack-template-hashes.json")))!["rows"]!.AsObject()
            .ToDictionary(p => p.Key, p => (string)p.Value!, StringComparer.Ordinal);

    /// <summary>Every shipped pack template as the core publishes its catalog row: the document plus the core's keys (runtime, pack, builtIn,
    /// tileName, packageRoot, manifestHash from the shipped hash file), read through the shell's own row reader.</summary>
    private static (NativeGraphicsTemplate[] Catalog, Dictionary<string, string> Files) ShippedCatalog()
    {
        var hashes = ShippedHashes();
        var files = new Dictionary<string, string>(StringComparer.Ordinal);
        var catalog = new List<NativeGraphicsTemplate>();
        foreach (var dir in Directory.GetDirectories(PacksRoot).Where(d => File.Exists(Path.Combine(d, "pack.json"))))
        {
            var pack = JsonNode.Parse(File.ReadAllText(Path.Combine(dir, "pack.json")))!;
            foreach (var entry in pack["templates"]!.AsArray())
            {
                var file = Path.Combine(dir, (string)entry!);
                var row = JsonNode.Parse(File.ReadAllText(file))!.AsObject();
                var key = $"{(string)row["templateId"]!}@{(int)row["templateVersion"]!}";
                files[key] = file;
                row["runtime"] = "declarative"; row["builtIn"] = true; row["manifestHash"] = hashes[key]; row["packageRoot"] = dir;
                row["pack"] = new JsonObject { ["id"] = (string)pack["id"]!, ["name"] = (string)pack["name"]!, ["genre"] = (string?)pack["genre"] ?? "" };
                if ((string?)row["metadata"]?["tileName"] is { } tileName) row["tileName"] = tileName;
                catalog.Add(NativeGraphicsTemplateCatalogConverter.ReadRow(JsonSerializer.SerializeToElement(row), Web));
            }
        }
        return ([.. catalog], files);
    }

    /// <summary>A show pin as the core lists it once reinstalled: the pinned document, not built in, no pack.</summary>
    private static NativeGraphicsTemplate PinRow(GraphicsSavedTemplate pin)
    {
        var row = JsonNode.Parse(pin.Definition.GetRawText())!.AsObject();
        row["runtime"] = "declarative"; row["manifestHash"] = pin.ManifestHash; row["packageRoot"] = pin.PackageRoot;
        return NativeGraphicsTemplateCatalogConverter.ReadRow(JsonSerializer.SerializeToElement(row), Web);
    }

    // ---- a minimal media core: create / update / cue / trigger, recorded --------------------------------------------------------------

    private NativeGraphicsState _state = new();
    private readonly List<(string Action, JsonElement Body)> _commands = [];
    private IEnumerable<JsonElement> Bodies(string action) { lock (_commands) return _commands.Where(c => c.Action == action).Select(c => c.Body).ToArray(); }

    private Task<NativeGraphicsOperationResult> Invoke(string action, string body, CancellationToken cancellation)
    {
        var input = JsonDocument.Parse(body).RootElement.Clone(); lock (_commands) _commands.Add((action, input));
        var id = input.TryGetProperty("instanceId", out var rawId) ? rawId.GetString()! : "";
        long revision = 1;
        NativeGraphicsInstance[] Map(Func<NativeGraphicsInstance, NativeGraphicsInstance> change) => _state.Instances.Select(i => i.InstanceId == id ? change(i) : i).ToArray();
        string? Style(string? current) => input.TryGetProperty("motionStyle", out var style) ? (style.ValueKind == JsonValueKind.String ? style.GetString() : null) : current;
        switch (action)
        {
            case "graphics.instance.create":
                _state = _state with { Instances = [.. _state.Instances, new() { InstanceId = id, Revision = 1, TemplateId = input.GetProperty("templateId").GetString()!,
                    TemplateVersion = input.GetProperty("templateVersion").GetInt32(), Scope = "global", MotionStyle = Style(null),
                    Animations = JsonSerializer.Deserialize<NativeGraphicsAnimations>(input.GetProperty("animations"), Web)!,
                    Fields = JsonSerializer.Deserialize<NativeGraphicsFields>(input.GetProperty("fields"), Web)! }] };
                break;
            case "graphics.instance.update":
                revision = _state.Instances.Single(i => i.InstanceId == id).Revision + 1;
                _state = _state with { Instances = Map(i => i with { Revision = revision, MotionStyle = Style(i.MotionStyle),
                    Fields = JsonSerializer.Deserialize<NativeGraphicsFields>(input.GetProperty("fields"), Web)!,
                    ProgramRevision = input.GetProperty("target").GetString() == "program" ? revision : i.ProgramRevision }) };
                break;
            case "graphics.instance.cue":
                var expected = input.GetProperty("expectedRevision").GetInt64();
                _state = _state with { Instances = Map(i => i with { CueRevision = expected, Cued = true, CueOwner = input.TryGetProperty("cueOwner", out var owner) ? owner.GetString()! : "" }) };
                break;
            case "graphics.instance.trigger":
                _state = input.GetProperty("action").GetString() switch
                {
                    "show" => _state with { Instances = Map(i => i with { ProgramRevision = i.CueRevision == 0 ? i.Revision : i.CueRevision, ProgramTemplateVersion = i.TemplateVersion,
                        ProgramMotionStyle = i.MotionStyle, Visibility = "visible", CueRevision = 0, Cued = false }) },
                    "hide" => _state with { Instances = Map(i => i with { ProgramRevision = 0, Visibility = "hidden" }) },
                    _ => _state,
                };
                break;
        }
        return Task.FromResult(new NativeGraphicsOperationResult { Accepted = true, InstanceId = id, CurrentRevision = revision, Reason = "accepted" });
    }
}
