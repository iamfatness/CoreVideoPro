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
        Assert.Equal(new GraphicsFeedQuestion("Who is next?", "from Alex"), MukanaQuestionSource.Parse(body, out var dormant));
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
}
