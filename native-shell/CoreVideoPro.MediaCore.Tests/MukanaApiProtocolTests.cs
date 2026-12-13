using System.Text.Json;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Owner ruling 2026-12-08: questions and hands come from the owner's MukanaAPI server (WebSocket, long-poll fallback).
/// Message shapes are taken from ohglobal/MukanaAPI src/server.ts, not guessed.</summary>
public class MukanaApiProtocolTests
{
    [Theory]
    [InlineData("http://192.168.1.20:3001", "http://192.168.1.20:3001/")]
    [InlineData("  http://192.168.1.20:3001/  ", "http://192.168.1.20:3001/")]
    [InlineData("ws://studio-pc:3001", "http://studio-pc:3001/")]
    [InlineData("wss://mukana-api.example.com", "https://mukana-api.example.com/")]
    [InlineData("https://mukana-api.example.com", "https://mukana-api.example.com/")]
    [InlineData("https://proxy.example.com/mukana?x=1#frag", "https://proxy.example.com/mukana/")]
    [InlineData("http://localhost:3001/api/poll/question?lastId=1", "http://localhost:3001/")]
    public void AnyAddressOffThePxclabsHostsIsAMukanaApiServer(string link, string server)
    {
        var resolved = MukanaQuestionSource.Resolve(link);
        Assert.Equal(server, resolved.AbsoluteUri);
        Assert.True(MukanaApi.IsApiServer(resolved));
    }

    [Theory]
    [InlineData("https://mukana.pxclabs.com/full.html?event=officehours#officehours")]
    [InlineData("https://hoka.pxclabs.com/phpsdk/php-panel-rest.php?event=officehours")]
    [InlineData("https://hoka.pxclabs.com/phpsdk/php-panel-rest.php?event=officehours&req=question")]
    public void PxclabsLinksStayOnTheLegacyFeed(string link)
    {
        var resolved = MukanaQuestionSource.Resolve(link);
        Assert.Equal("https://hoka.pxclabs.com/phpsdk/php-panel-rest.php?event=officehours&req=question", resolved.AbsoluteUri);
        Assert.False(MukanaApi.IsApiServer(resolved));
    }

    // An explicit PHP-panel feed URL (req=question) on another host is still the legacy feed: the acceptance probe's
    // loopback fixture and OHG-imported REST URLs use it.
    [Fact]
    public void AnExplicitQuestionFeedUrlStaysLegacy()
    {
        var resolved = MukanaQuestionSource.Resolve("http://127.0.0.1:5000/feed?event=qa&req=question");
        Assert.False(MukanaApi.IsApiServer(resolved));
        Assert.Equal("http://127.0.0.1:5000/feed?event=qa&req=question", resolved.AbsoluteUri);
    }

    [Theory]
    [InlineData("")]
    [InlineData("not a link")]
    [InlineData("ftp://192.168.1.20:3001")]
    [InlineData("ws://user:pw@studio-pc:3001")]
    [InlineData("https://mukana.pxclabs.com/full.html")]
    public void UnusableInputIsRefusedWithAnOperatorMessage(string link)
    {
        var refused = Assert.Throws<ArgumentException>(() => MukanaQuestionSource.Resolve(link));
        Assert.False(string.IsNullOrWhiteSpace(refused.Message));
    }

    [Fact]
    public void SocketAndPollAddressesFollowTheServer()
    {
        Assert.Equal("ws://studio-pc:3001/", MukanaApi.SocketAddress(new Uri("http://studio-pc:3001/")).AbsoluteUri);
        Assert.Equal("wss://proxy.example.com/mukana/", MukanaApi.SocketAddress(new Uri("https://proxy.example.com/mukana/")).AbsoluteUri);
        // No lastId on the first request: an empty lastId never equals the server's null id and would answer at once, forever.
        Assert.Equal("http://studio-pc:3001/api/poll/question?timeout=25000&sendUnchanged=true",
            MukanaApi.PollAddress(new Uri("http://studio-pc:3001/"), null, TimeSpan.FromSeconds(25)).AbsoluteUri);
        Assert.Equal("http://studio-pc:3001/api/poll/question?timeout=25000&sendUnchanged=true",
            MukanaApi.PollAddress(new Uri("http://studio-pc:3001/"), "", TimeSpan.FromSeconds(25)).AbsoluteUri);
        Assert.Equal("https://proxy.example.com/mukana/api/poll/question?lastId=-Nx%2F1%20a&timeout=25000&sendUnchanged=true",
            MukanaApi.PollAddress(new Uri("https://proxy.example.com/mukana/"), "-Nx/1 a", TimeSpan.FromSeconds(25)).AbsoluteUri);
    }

    [Fact]
    public void OpeningMessagesOptInToClearsAndHandsThenAskForTheCurrentQuestion()
    {
        var messages = MukanaApi.OpeningMessages.Select(m => JsonDocument.Parse(m).RootElement).ToArray();
        Assert.Contains(messages, m => m.GetProperty("type").GetString() == "subscribe" &&
            m.GetProperty("event").GetString() == "question-cleared" && m.GetProperty("enabled").GetBoolean());
        Assert.Contains(messages, m => m.GetProperty("type").GetString() == "subscribe" &&
            m.GetProperty("event").GetString() == "hands-state-all" && m.GetProperty("enabled").GetBoolean());
        // The server pushes question-changed only on change, so the current question is requested once on connect.
        var last = messages[^1];
        Assert.Equal("request", last.GetProperty("type").GetString());
        Assert.Equal("active-question", last.GetProperty("endpoint").GetString());
    }

    [Fact]
    public void QuestionChangedBroadcastBecomesTheRowOffer()
    {
        var message = MukanaApi.ParseMessage("""
            {"type":"broadcast","event":"question-changed","data":{"id":"-Nq1","name":"John Doe","question":"What is\nthe future of AI?","location":"Helsinki","tag":"technology","timestamp":1702468800000}}
            """);
        Assert.Equal(MukanaApiMessageKind.Question, message.Kind);
        Assert.Equal(new GraphicsFeedQuestion("What is the future of AI?", "from John Doe") { Asker = "John Doe", Location = "Helsinki", Topic = "technology" }, message.Question);
    }

    [Theory]
    [InlineData("""{"type":"broadcast","event":"question-changed","data":null}""")]
    [InlineData("""{"type":"broadcast","event":"question-changed","data":{"id":"-Nq1","name":"A","question":"   "}}""")]
    [InlineData("""{"type":"response","id":"cvp-active-question","endpoint":"active-question","data":{"active":null}}""")]
    public void ClearedQuestionsWithdrawTheOffer(string json)
    {
        var message = MukanaApi.ParseMessage(json);
        Assert.Equal(MukanaApiMessageKind.Question, message.Kind);
        Assert.Null(message.Question);
    }

    [Fact]
    public void ActiveQuestionResponseCarriesTheCurrentQuestion()
    {
        var message = MukanaApi.ParseMessage("""
            {"type":"response","id":"cvp-active-question","endpoint":"active-question","data":{"active":{"id":"-Nq2","name":"","question":"Who is next?","location":"","tag":"","timestamp":1,"status":"active","hands":[]}}}
            """);
        Assert.Equal(MukanaApiMessageKind.Question, message.Kind);
        Assert.Equal(new GraphicsFeedQuestion("Who is next?", ""), message.Question);
    }

    [Theory]
    [InlineData("""{"type":"response","id":"cvp-active-question","endpoint":"active-question","data":null,"error":"Not authenticated with Firebase"}""", "Not authenticated with Firebase")]
    [InlineData("""{"type":"error","error":"Unknown subscription event: hands-state-all"}""", "Unknown subscription event: hands-state-all")]
    public void ServerErrorsAreReported(string json, string error)
    {
        var message = MukanaApi.ParseMessage(json);
        Assert.Equal(MukanaApiMessageKind.Error, message.Kind);
        Assert.Equal(error, message.Error);
    }

    [Fact]
    public void HandsStateAllBecomesTypedHandsInTheHostsOrder()
    {
        var message = MukanaApi.ParseMessage("""
            {"type":"broadcast","event":"hands-state-all","data":{"questionId":"-Nq1","timestamp":"2024-12-13T14:30:00.000Z","panelists":[
              {"PanelName":"Alice","PanelPIN":1234,"PanelLoc":"","Status":"a"},
              {"PanelName":"Cat","PanelPIN":null,"PanelLoc":"","Status":"q"},
              {"PanelName":"Dee","PanelPIN":42,"PanelLoc":"","Status":"c"},
              {"PanelName":"Bob","PanelPIN":5678,"PanelLoc":"Leeds","Status":"r"},
              {"PanelName":"Eve","PanelPIN":7,"PanelLoc":"","Status":"raised"},
              {"PanelName":"Fay","PanelPIN":8,"PanelLoc":"","Status":"zz"}]}}
            """);
        Assert.Equal(MukanaApiMessageKind.Hands, message.Kind);
        Assert.Equal("-Nq1", message.Hands!.QuestionId);
        Assert.Equal(
            [new MukanaHand("Alice", 1234, "", MukanaHandStatus.Active), new MukanaHand("Cat", null, "", MukanaHandStatus.Queued),
             new MukanaHand("Dee", 42, "", MukanaHandStatus.Called), new MukanaHand("Bob", 5678, "Leeds", MukanaHandStatus.Raised),
             new MukanaHand("Eve", 7, "", MukanaHandStatus.Raised), new MukanaHand("Fay", 8, "", MukanaHandStatus.Unknown)],
            message.Hands.Panelists);
    }

    [Fact]
    public void EmptyHandsStateBlanksTheList()
    {
        var message = MukanaApi.ParseMessage("""{"type":"broadcast","event":"hands-state-all","data":{"questionId":null,"timestamp":"t","panelists":[]}}""");
        Assert.Equal(MukanaApiMessageKind.Hands, message.Kind);
        Assert.Null(message.Hands!.QuestionId);
        Assert.Empty(message.Hands.Panelists);
    }

    [Theory]
    [InlineData("""{"type":"welcome","message":"Connected to MukanaAPI WebSocket"}""")]
    [InlineData("""{"type":"subscribed","event":"question-cleared","enabled":true}""")]
    [InlineData("""{"type":"broadcast","event":"hands-changed","data":{"questionId":"x","timestamp":"t"}}""")]
    [InlineData("""{"type":"response","endpoint":"all-hands","data":{}}""")]
    [InlineData("""not json""")]
    [InlineData("""[1,2]""")]
    [InlineData("""{"type":"broadcast","event":"question-changed","data":{"question":5}}""")]
    public void OtherAndMalformedMessagesAreIgnored(string json)
    {
        var message = MukanaApi.ParseMessage(json);
        Assert.Equal(MukanaApiMessageKind.Ignored, message.Kind);
    }

    [Fact]
    public void PollChangeCarriesTheQuestionAndItsId()
    {
        var reply = MukanaApi.ParsePoll("""{"status":"success","changed":true,"data":{"id":"-Nq3","name":"Ann","question":"Why?","location":"","tag":"","timestamp":2}}""");
        Assert.True(reply.HasData);
        Assert.Equal("-Nq3", reply.QuestionId);
        Assert.Equal(new GraphicsFeedQuestion("Why?", "from Ann") { Asker = "Ann" }, reply.Question);
    }

    // Known server quirk: a waiter is not woken when the question clears, so the clear arrives in the timeout reply (sendUnchanged=true).
    [Fact]
    public void PollTimeoutWithNullDataIsAClear()
    {
        var reply = MukanaApi.ParsePoll("""{"status":"success","changed":false,"data":null}""");
        Assert.True(reply.HasData);
        Assert.Null(reply.QuestionId);
        Assert.Null(reply.Question);
    }

    [Fact]
    public void PollTimeoutWithoutDataChangesNothing()
    {
        var reply = MukanaApi.ParsePoll("""{"status":"success","changed":false}""");
        Assert.False(reply.HasData);
    }

    [Theory]
    [InlineData("not json")]
    [InlineData("[]")]
    [InlineData("""{"status":"error","error":"Not authenticated with Firebase"}""")]
    public void PollGarbageIsAFailure(string body)
    {
        Assert.ThrowsAny<JsonException>(() => MukanaApi.ParsePoll(body));
    }

    [Fact]
    public void ParsePanelistsReadsPinNameLocationOnline()
    {
        var list = MukanaApi.ParsePanelists("""{"status":"success","data":{"panelists":[{"id":"x","displayName":"Adrian Watkins","host":true,"loc":"Wellington, NZ","online":true,"pin":1237,"ts_off":1}]}}""");
        Assert.Equal([new MukanaPanelist(1237, "Adrian Watkins", "Wellington, NZ", true)], list);
    }

    [Fact]
    public void ParsePanelistsSkipsRowsWithoutPin()
    {
        var list = MukanaApi.ParsePanelists("""{"status":"success","data":{"panelists":[{"id":"x","displayName":"No Pin","online":true},{"id":"y","displayName":"Has Pin","pin":"42","loc":"Leeds","online":false}]}}""");
        Assert.Equal([new MukanaPanelist(42, "Has Pin", "Leeds", false)], list);
    }

    [Theory]
    [InlineData("not json")]
    [InlineData("""{"status":"error","error":"x"}""")]
    [InlineData("""{"status":"success","data":{}}""")]
    public void ParsePanelistsGarbageIsNull(string body) => Assert.Null(MukanaApi.ParsePanelists(body));

    [Fact]
    public void ParseRegistry_reads_name_pin_location()
    {
        var list = MukanaApi.ParseRegistry("""{"status":"success","data":{"panelists":[{"PanelName":"Bill Davis","PanelPIN":1685,"PanelLoc":"Austin"}]}}""");
        Assert.Equal([new MukanaPanelist(1685, "Bill Davis", "Austin", false)], list);
    }

    [Fact]
    public void ParseRegistry_accepts_string_pin_and_skips_rows_without_pin()
    {
        var list = MukanaApi.ParseRegistry("""{"status":"success","data":{"panelists":[{"PanelName":"No Pin","PanelLoc":"X"},{"PanelName":"Has Pin","PanelPIN":"42","PanelLoc":"Leeds"}]}}""");
        Assert.Equal([new MukanaPanelist(42, "Has Pin", "Leeds", false)], list);
    }

    [Fact]
    public void ParseRegistry_null_for_error_reply() => Assert.Null(MukanaApi.ParseRegistry("""{"status":"error"}"""));

    [Fact]
    public void ParseMessage_all_hands_response_is_registry()
    {
        var message = MukanaApi.ParseMessage("""{"type":"response","endpoint":"all-hands","data":{"status":"success","data":{"panelists":[{"PanelName":"Bill Davis","PanelPIN":1685,"PanelLoc":"Austin"}]}}}""");
        Assert.Equal(MukanaApiMessageKind.Registry, message.Kind);
        Assert.Single(message.Registry!);
    }

    [Fact]
    public void ParseRestHandsReadsActiveHandsBody()
    {
        var hands = MukanaApi.ParseRestHands("""{"status":"success","data":{"questionId":"q1","timestamp":"t","panelists":[{"PanelName":"Ann","PanelPIN":11,"PanelLoc":"","Status":"a"},{"PanelName":"Bob","PanelPIN":22,"PanelLoc":"","Status":"q"}]}}""");
        Assert.NotNull(hands);
        Assert.Equal("q1", hands!.QuestionId);
        Assert.Equal([MukanaHandStatus.Active, MukanaHandStatus.Queued], hands.Panelists.Select(h => h.Status));
        Assert.Equal([11, 22], hands.Panelists.Select(h => h.Pin!.Value));
    }

    [Fact]
    public void ParseRestHandsGarbageIsNull()
    {
        Assert.Null(MukanaApi.ParseRestHands("nope"));
        Assert.Null(MukanaApi.ParseRestHands("""{"status":"error"}"""));
    }

    [Fact]
    public void WsPanelistResponseIsPanelistsMessage()
    {
        var message = MukanaApi.ParseMessage("""{"type":"response","endpoint":"panelist","data":{"panelists":[{"displayName":"Ann","pin":7,"loc":"X","online":true}]}}""");
        Assert.Equal(MukanaApiMessageKind.Panelists, message.Kind);
        Assert.Equal([new MukanaPanelist(7, "Ann", "X", true)], message.Panelists);
    }

    [Fact]
    public void WsPanelistResponseAcceptsTheServersNestedEnvelope()
    {
        var message = MukanaApi.ParseMessage("""{"type":"response","endpoint":"panelist","data":{"status":"success","data":{"panelists":[{"displayName":"Ann","pin":7,"online":true}]}}}""");
        Assert.Equal(MukanaApiMessageKind.Panelists, message.Kind);
        Assert.Single(message.Panelists!);
    }

    // Plan 2 Task 5: MukanaAPI normalises qs_liveQ to {id,name,question,location,tag,timestamp}; live sample from the hosted server.
    [Fact]
    public void QuestionCarriesLocationTopicAndFlag()
    {
        var reply = MukanaApi.ParsePoll("""{"status":"success","changed":true,"data":{"id":"-Nq9","name":"Jeff Veley","question":"Why?","location":"Henderson, TX","tag":"General Questions","timestamp":3}}""");
        var question = reply.Question!;
        Assert.Equal(("Why?", "from Jeff Veley"), (question.Text, question.Title));
        Assert.Equal(("Jeff Veley", "Henderson, TX", "General Questions"), (question.Asker, question.Location, question.Topic));
        var fields = question.Fields();
        Assert.Equal(["asker", "flag", "location", "name", "title", "topic"], fields.Keys.Order(StringComparer.Ordinal));
        Assert.Equal(("Why?", "from Jeff Veley", "Jeff Veley", "Henderson, TX", "flag-us", "General Questions"),
            (fields["name"], fields["title"], fields["asker"], fields["location"], fields["flag"], fields["topic"]));
    }

    [Theory]
    [InlineData("""{"id":"-Nq9","name":"Jeff Veley","question":"Why?","timestamp":3}""")]
    [InlineData("""{"id":"-Nq9","name":"Jeff Veley","question":"Why?","location":5,"tag":null,"timestamp":3}""")]
    [InlineData("""{"id":"-Nq9","name":"Jeff Veley","question":"Why?","location":{"city":"Henderson"},"tag":["x"],"timestamp":3}""")]
    public void QuestionWithoutStringLocationOrTopicGivesEmpty(string data)
    {
        using var doc = JsonDocument.Parse(data);
        var question = MukanaApi.Question(doc.RootElement)!;
        Assert.Equal(("Why?", "from Jeff Veley"), (question.Text, question.Title));
        Assert.Equal(("", ""), (question.Location, question.Topic));
        var fields = question.Fields();
        Assert.Equal(("", "", ""), (fields["location"], fields["flag"], fields["topic"]));
    }
}
