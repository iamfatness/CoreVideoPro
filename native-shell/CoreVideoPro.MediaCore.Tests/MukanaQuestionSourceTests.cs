using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

public class MukanaQuestionSourceTests
{
    [Fact]
    public void EventLinkAndRestLinkResolveToTheSameQuestionRequest()
    {
        var attendee = MukanaQuestionSource.QuestionEndpoint("https://mukana.pxclabs.com/?event=officehours#officehours");
        Assert.Equal("https://hoka.pxclabs.com/phpsdk/php-panel-rest.php?event=officehours&req=question", attendee.AbsoluteUri);
        Assert.Equal(attendee, MukanaQuestionSource.QuestionEndpoint(attendee.AbsoluteUri));
        Assert.Throws<ArgumentException>(() => MukanaQuestionSource.QuestionEndpoint("https://mukana.pxclabs.com/"));
    }

    // Owner's link 2026-12-07: Mukana's attendee/operator pages live under page paths (full.html), not only "/".
    // Polling the page itself returns HTML, so every Mukana page must map to the question feed.
    [Theory]
    [InlineData("https://mukana.pxclabs.com/full.html?event=officehours#officehours")]
    [InlineData("https://mukana.pxclabs.com/full.html?event=officehours")]
    [InlineData("https://MUKANA.pxclabs.com/index.html?event=officehours")]
    [InlineData("https://mukana.pxclabs.com/some/page.html?event=officehours&theme=dark#x")]
    public void AnyMukanaPageLinkResolvesToTheQuestionFeed(string link)
    {
        Assert.Equal(
            "https://hoka.pxclabs.com/phpsdk/php-panel-rest.php?event=officehours&req=question",
            MukanaQuestionSource.QuestionEndpoint(link).AbsoluteUri);
    }

    // Owner 2026-12-07: nightly shows met the server's time window, shown only as "idle".
    // The operator must see Mukana's own reason, never a bare idle.
    [Theory]
    [InlineData("""{"status":200,"detail":"This page is only available between 1200 and 1900 UTC. It is currently 0138"}""",
        "Mukana feed closed: This page is only available between 1200 and 1900 UTC. It is currently 0138")]
    [InlineData("""{"status":"off_hours"}""", "Mukana event is idle.")]
    [InlineData("""{"status":200,"detail":"   "}""", "Mukana event is idle.")]
    public void DormantStatusCarriesMukanasReason(string body, string expected)
    {
        Assert.Null(MukanaQuestionSource.Parse(body, out var dormant));
        Assert.True(dormant);
        Assert.Equal(expected, MukanaQuestionSource.DormantStatus(body));
    }

    [Theory]
    [InlineData("""{"q":"Who is next?","n":"Alex"}""")]
    [InlineData("""{"q":{"q":"Who is next?","n":"Alex"}}""")]
    public void LiveAndRelayPayloadsProduceTheSameRowFields(string body)
    {
        Assert.Equal(new GraphicsFeedQuestion("Who is next?", "from Alex") { Asker = "Alex" }, MukanaQuestionSource.Parse(body, out var dormant));
        Assert.False(dormant);
    }

    [Theory]
    [InlineData("""{"status":"off_hours"}""", true)]
    [InlineData("""{"q":null}""", false)]
    [InlineData("""{"q":""}""", false)]
    public void ClearedAndIdleResponsesWithdrawOnlyTheOffer(string body, bool expectedDormant)
    {
        Assert.Null(MukanaQuestionSource.Parse(body, out var dormant));
        Assert.Equal(expectedDormant, dormant);
    }

    [Fact]
    public void DisconnectPersistsAndPreventsAnOldConfigFromReconnecting()
    {
        var folder = Directory.CreateTempSubdirectory();
        try
        {
            using var source = new MukanaQuestionSource(_ => { }, () => { });
            source.Load(folder.FullName);
            source.Disconnect();
            using var reopened = new MukanaQuestionSource(_ => { }, () => { });
            reopened.Load(folder.FullName);
            reopened.ApplyLegacy(new Uri("https://example.invalid/?event=qa&req=question"));
            Assert.Null(reopened.Endpoint);
        }
        finally { folder.Delete(true); }
    }
    [Fact]
    public void DisconnectRetriesWhileThePrefsFileIsBrieflyLocked()
    {
        var folder = Directory.CreateTempSubdirectory();
        try
        {
            using var source = new MukanaQuestionSource(_ => { }, () => { });
            source.Load(folder.FullName);
            var prefs = Path.Combine(folder.FullName, "mukana-question-source.json");
            File.WriteAllText(prefs, "\"https://example.invalid/?event=qa\"");
            // The lock is released when the first retry is reported (#1403), not after a wall-clock delay that
            // a busy CI machine can stretch past the whole retry budget.
            using var held = new FileStream(prefs, FileMode.Open, FileAccess.Read, FileShare.None);
            var retries = new List<int>();
            source.SaveRetrying = attempt => { retries.Add(attempt); held.Dispose(); };
            source.Disconnect();
            Assert.Equal([0], retries);
            Assert.Equal("null", File.ReadAllText(prefs));
        }
        finally { folder.Delete(true); }
    }

    [Fact]
    public void DisconnectReportsALockThatOutlastsTheRetries()
    {
        var folder = Directory.CreateTempSubdirectory();
        try
        {
            using var source = new MukanaQuestionSource(_ => { }, () => { });
            source.Load(folder.FullName);
            var prefs = Path.Combine(folder.FullName, "mukana-question-source.json");
            File.WriteAllText(prefs, "\"https://example.invalid/?event=qa\"");
            Exception? error;
            using (new FileStream(prefs, FileMode.Open, FileAccess.Read, FileShare.None))
                error = Record.Exception(source.Disconnect);
            // Windows reports a locked destination as access denied; the dialog shows either as a message.
            Assert.True(error is IOException or UnauthorizedAccessException, error?.GetType().Name ?? "no exception");
            Assert.Equal("\"https://example.invalid/?event=qa\"", File.ReadAllText(prefs));
            Assert.Empty(Directory.GetFiles(folder.FullName, "*.tmp"));
        }
        finally { folder.Delete(true); }
    }

    // Plan 2 Task 5: the qs_liveQ record's l (location) and tag (topic), keys from ohglobal/MukanaAPI src/server.ts:176-177.
    [Theory]
    [InlineData("""{"q":"Why?","n":"Jeff Veley","l":"Henderson, TX","tag":"General Questions"}""")]
    [InlineData("""{"q":{"q":"Why?","n":"Jeff Veley","l":"Henderson, TX","tag":"General Questions","v":3,"ts":1}}""")]
    public void ParseCarriesLocationTopicAndFlag(string body)
    {
        var question = MukanaQuestionSource.Parse(body, out _)!;
        Assert.Equal(("Why?", "from Jeff Veley"), (question.Text, question.Title));
        Assert.Equal(("Jeff Veley", "Henderson, TX", "General Questions"), (question.Asker, question.Location, question.Topic));
        var fields = question.Fields();
        Assert.Equal(["asker", "flag", "location", "name", "title", "topic"], fields.Keys.Order(StringComparer.Ordinal));
        Assert.Equal(("Why?", "from Jeff Veley", "Jeff Veley", "Henderson, TX", "flag-us", "General Questions"),
            (fields["name"], fields["title"], fields["asker"], fields["location"], fields["flag"], fields["topic"]));
    }

    [Theory]
    [InlineData("""{"q":"Why?","n":"Jeff Veley"}""")]
    [InlineData("""{"q":"Why?","n":"Jeff Veley","l":5,"tag":null}""")]
    [InlineData("""{"q":"Why?","n":"Jeff Veley","l":{"city":"Henderson"},"tag":["General Questions"]}""")]
    public void ParseWithoutStringLocationOrTopicGivesEmpty(string body)
    {
        var question = MukanaQuestionSource.Parse(body, out _)!;
        Assert.Equal(("Why?", "from Jeff Veley"), (question.Text, question.Title));
        Assert.Equal(("", ""), (question.Location, question.Topic));
        var fields = question.Fields();
        Assert.Equal(("", "", ""), (fields["location"], fields["flag"], fields["topic"]));
    }
}
