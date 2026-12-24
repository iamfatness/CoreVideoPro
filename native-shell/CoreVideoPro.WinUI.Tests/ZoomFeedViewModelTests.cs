using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>The Zoom feed row (#1538 phase 2, docs/reference/zoom-feed.md "Shell (lane L4)"): the join payload's
/// identity rule, the status texts from the core's <c>zoomFeed</c> node, Join/Leave gating and the saved settings.</summary>
public sealed class ZoomFeedViewModelTests
{
    private static readonly ZoomJoinCredentials Operator = new() { SdkJwt = "operator-jwt", UserZak = "operator-zak" };
    private static readonly ZoomJoinCredentials FeedAccount = new() { SdkJwt = "feed-jwt", UserZak = "feed-zak" };

    [Fact]
    public void JoinPayloadNeverCarriesOperatorZak()
    {
        var payload = ZoomFeedJoinPayload.Build(" https://zoom.us/j/123456789?pwd=abc ", " Feed ", "ret-2",
            useFeedAccount: false, Operator, FeedAccount, synthetic: false);
        Assert.Equal("https://zoom.us/j/123456789?pwd=abc", payload["meetingUrl"]);
        Assert.Equal("Feed", payload["displayName"]);
        Assert.Equal("ret-2", payload["returnBusId"]);
        Assert.Equal("operator-jwt", payload["sdkJwt"]);
        Assert.False(payload.ContainsKey("userZak"));
        Assert.DoesNotContain("operator-zak", JsonSerializer.Serialize(payload));
        Assert.DoesNotContain("feed-zak", JsonSerializer.Serialize(payload));

        // Even signed in with the operator's account only (no feed account), and with no operator JWT at all.
        var noJwt = ZoomFeedJoinPayload.Build("123456789", "Feed", "ret-1", false,
            new ZoomJoinCredentials { UserZak = "operator-zak", UsePublicAppKey = true }, null, false);
        Assert.False(noJwt.ContainsKey("sdkJwt"));
        Assert.False(noJwt.ContainsKey("userZak"));
        Assert.Equal("123456789", noJwt["meetingUrl"]);

        // The synthetic QA join: sdkJwt "synthetic", no ZAK, whatever the account.
        var synthetic = ZoomFeedJoinPayload.Build("123456789", "Feed", "ret-1", true, Operator, FeedAccount, synthetic: true);
        Assert.Equal(SyntheticZoomJoin.SyntheticSdkJwt, synthetic["sdkJwt"]);
        Assert.False(synthetic.ContainsKey("userZak"));
    }

    [Fact]
    public void FeedAccountPayloadCarriesItsOwnZak()
    {
        var payload = ZoomFeedJoinPayload.Build("https://zoom.us/j/123456789", "Feed", "ret-3",
            useFeedAccount: true, Operator, FeedAccount, synthetic: false);
        Assert.Equal("feed-jwt", payload["sdkJwt"]);
        Assert.Equal("feed-zak", payload["userZak"]);
        Assert.DoesNotContain("operator", JsonSerializer.Serialize(payload));
    }

    [Fact]
    public void TheFeedAccountHasItsOwnTokenFileAndItsCallbacksRouteToIt()
    {
        Assert.Equal("zoom-feed-account.json", StudioViewModel.ZoomFeedAccountTokenFileName);
        var operatorOAuth = Service(out _);
        var feedOAuth = Service(out var feedOpened);
        feedOAuth.BeginAuthorizationAsync().GetAwaiter().GetResult();
        var state = System.Web.HttpUtility.ParseQueryString(new Uri(feedOpened()!).Query)["state"];
        var callback = $"corevideo://oauth/callback?broker_token=t&state={Uri.EscapeDataString(state!)}";
        Assert.True(feedOAuth.IsAwaitingCallback(callback));
        Assert.False(operatorOAuth.IsAwaitingCallback(callback));
        Assert.Same(feedOAuth, ZoomOAuthAppCoordinator.SelectService(callback, operatorOAuth, feedOAuth));
        // Any other callback stays the operator's.
        Assert.Same(operatorOAuth, ZoomOAuthAppCoordinator.SelectService("corevideo://oauth/callback?broker_token=t&state=other", operatorOAuth, feedOAuth));
        Assert.Same(operatorOAuth, ZoomOAuthAppCoordinator.SelectService(callback, operatorOAuth, null));
    }

    [Theory]
    [InlineData(null, null, "Off")]
    [InlineData("off", null, "Off")]
    [InlineData("joining", null, "Joining")]
    [InlineData("waiting_room", null, "Waiting room")]
    [InlineData("live", null, "Live")]
    [InlineData("error", "Left the meeting.", "Error · Left the meeting.")]
    [InlineData("error", null, "Error")]
    public void StatusTextFromCoreState(string? status, string? error, string expected)
    {
        var feed = new ZoomFeedViewModel();
        feed.ApplyCoreState(status is null ? null : new MediaCoreZoomFeedState { Status = status, Error = error });
        Assert.Equal(expected, feed.StatusText);
        Assert.Equal(status == "error", feed.IsError);
    }

    [Fact]
    public void ACoreRefusalIsTheStatusUntilTheFeedIsActive()
    {
        var feed = new ZoomFeedViewModel { CommandError = "Enter a display name." };
        Assert.Equal("Error · Enter a display name.", feed.StatusText);
        Assert.True(feed.IsError);
        feed.ApplyCoreState(new MediaCoreZoomFeedState { Status = "joining" });
        Assert.Null(feed.CommandError);
        Assert.Equal("Joining", feed.StatusText);
        Assert.False(feed.IsError);
    }

    [Fact]
    public void SendingResolutionText()
    {
        var feed = new ZoomFeedViewModel();
        Assert.Equal("—", feed.SendingResolution);
        Assert.Equal("—", feed.AudioBack);
        feed.ApplyCoreState(new MediaCoreZoomFeedState
        {
            Status = "live", Video = "sending", SendWidth = 1920, SendHeight = 1080, SendFps = 30, AudioBack = "waiting"
        });
        Assert.Equal("1920×1080 · 30", feed.SendingResolution);
        Assert.Equal("Waiting for recording permission", feed.AudioBack);
        feed.ApplyCoreState(feed.State! with { SendWidth = 1280, SendHeight = 720, SendFps = 29.97, AudioBack = "receiving" });
        Assert.Equal("1280×720 · 29.97", feed.SendingResolution);
        Assert.Equal("Receiving", feed.AudioBack);
        // Not sending (yet), or fields absent from an older core: "—".
        feed.ApplyCoreState(new MediaCoreZoomFeedState { Status = "live", Video = "ready", SendWidth = 1920, SendHeight = 1080 });
        Assert.Equal("—", feed.SendingResolution);
        Assert.Equal("—", feed.AudioBack);
        feed.ApplyCoreState(new MediaCoreZoomFeedState { Status = "live" });
        Assert.Equal("—", feed.SendingResolution);
    }

    [Fact]
    public void JoinDisabledWithoutLinkOrName()
    {
        var feed = new ZoomFeedViewModel();
        Assert.Equal("CoreVideo Pro", feed.DisplayName);
        Assert.Equal("ret-1", feed.ReturnBusId);
        Assert.False(feed.CanJoin);
        Assert.False(feed.JoinCommand.CanExecute(null));

        feed.MeetingLink = "https://zoom.us/j/123456789";
        Assert.True(feed.CanJoin);
        Assert.True(feed.JoinCommand.CanExecute(null));

        feed.DisplayName = "  ";
        Assert.False(feed.CanJoin);
        feed.DisplayName = "Feed";
        feed.MeetingLink = "";
        Assert.False(feed.CanJoin);
        feed.MeetingLink = "123456789";

        // The feed account must be signed in before a join with it.
        feed.UseFeedAccount = true;
        Assert.False(feed.CanJoin);
        Assert.Equal("Sign in", feed.AccountActionLabel);
        feed.FeedAccountSignedIn = true;
        Assert.True(feed.CanJoin);
        Assert.Equal("Sign out", feed.AccountActionLabel);

        // Only while off or in error; Leave only while not off.
        Assert.False(feed.CanLeave);
        feed.ApplyCoreState(new MediaCoreZoomFeedState { Status = "live" });
        Assert.False(feed.CanJoin);
        Assert.True(feed.CanLeave);
        Assert.True(feed.LeaveCommand.CanExecute(null));
        feed.ApplyCoreState(new MediaCoreZoomFeedState { Status = "error", Error = "Feed engine stopped." });
        Assert.True(feed.CanJoin);
        Assert.True(feed.CanLeave);
    }

    [Fact]
    public void ThePickedReturnIsTheBusTheCoreExcludesTheStripFrom()
    {
        var feed = new ZoomFeedViewModel();
        Assert.Equal(["RET 1", "RET 2", "RET 3", "RET 4"], feed.ReturnBusLabels);
        feed.ReturnBusIndex = 2;
        Assert.Equal("ret-3", feed.ReturnBusId);
        Assert.Null(feed.ActiveReturnBusId);
        feed.ApplyCoreState(new MediaCoreZoomFeedState { Status = "live", ReturnBusId = "ret-3" });
        Assert.Equal("ret-3", feed.ActiveReturnBusId);
        feed.ApplyCoreState(new MediaCoreZoomFeedState { Status = "off", ReturnBusId = "ret-3" });
        Assert.Null(feed.ActiveReturnBusId);
    }

    [Fact]
    public void PreferencesRoundTripWithoutLink()
    {
        var feed = new ZoomFeedViewModel
        {
            MeetingLink = "https://zoom.us/j/987654321?pwd=secret",
            DisplayName = "Studio B feed",
            ReturnBusId = "ret-4",
            UseFeedAccount = true
        };
        var json = ProductionOutputPreferencesSerializer.Serialize(new ProductionOutputPreferences { ZoomFeed = ZoomFeedPreferences.From(feed) });
        Assert.DoesNotContain("987654321", json);
        Assert.DoesNotContain("secret", json);

        var restored = new ZoomFeedViewModel();
        ZoomFeedPreferences.Apply(restored, ProductionOutputPreferencesSerializer.Deserialize(json)!.ZoomFeed);
        Assert.Equal("Studio B feed", restored.DisplayName);
        Assert.Equal("ret-4", restored.ReturnBusId);
        Assert.True(restored.UseFeedAccount);
        Assert.Equal(string.Empty, restored.MeetingLink);

        // Absent (an older file) = the defaults; an unknown bus falls back to ret-1.
        var fresh = new ZoomFeedViewModel { DisplayName = "x", ReturnBusId = "ret-2" };
        ZoomFeedPreferences.Apply(fresh, ProductionOutputPreferencesSerializer.Deserialize(
            ProductionOutputPreferencesSerializer.Serialize(new ProductionOutputPreferences()))!.ZoomFeed);
        Assert.Equal("CoreVideo Pro", fresh.DisplayName);
        Assert.Equal("ret-1", fresh.ReturnBusId);
        Assert.False(fresh.UseFeedAccount);
        ZoomFeedPreferences.Apply(fresh, new ZoomFeedPreference { DisplayName = "y", ReturnBusId = "master" });
        Assert.Equal("ret-1", fresh.ReturnBusId);
    }

    [Fact]
    public void ControlStateCarriesTheCoreCounters()
    {
        var feed = new ZoomFeedViewModel();
        Assert.Equal("off", feed.ToControlState().Status);
        feed.ApplyCoreState(new MediaCoreZoomFeedState
        {
            Status = "live", ReturnBusId = "ret-2", Video = "sending", SendWidth = 1920, SendHeight = 1080, SendFps = 30,
            AudioBack = "receiving",
            Audio = new MediaCoreZoomFeedAudio { Underruns = 2 },
            VideoFrames = new MediaCoreZoomFeedVideoFrames { Sent = 1800 }
        });
        var control = feed.ToControlState();
        Assert.Equal(new CoreVideoPro.Control.ControlZoomFeedState("live", null, "ret-2", 1920, 1080, 30, "receiving", 2, 1800), control);
    }

    [Fact]
    public void TheCoreReplyAndSnapshotNodeParse()
    {
        using var refused = JsonDocument.Parse("""{"id":"1","ok":false,"error":{"code":"zoom-feed-refused","message":"Pick a return bus."}}""");
        var refusal = ZoomFeedProtocol.ParseReply(refused);
        Assert.False(refusal.Ok);
        Assert.Equal("Pick a return bus.", refusal.Error);

        using var ok = JsonDocument.Parse("""{"id":"2","ok":true,"type":"zoom-feed-join","zoomFeed":{"status":"joining","returnBusId":"ret-1","account":"guest","engineRunning":true}}""");
        var joined = ZoomFeedProtocol.ParseReply(ok);
        Assert.True(joined.Ok);
        Assert.Equal("joining", joined.State!.Status);
        Assert.Equal("ret-1", joined.State.ReturnBusId);
        Assert.Equal(0, joined.State.SendWidth); // absent until the media lanes land
        Assert.Null(joined.State.Audio);
    }

    private static ZoomOAuthService Service(out Func<string?> opened)
    {
        string? url = null;
        var service = new ZoomOAuthService(new MemoryTokenStore(), new ZoomOAuthManifest
        {
            BrokerStartUrl = "https://corevideo.iamfatness.us/oauth/start",
            BrokerCallbackUrl = "https://corevideo.iamfatness.us/oauth/callback",
            RedirectUri = "corevideo://oauth/callback"
        }, openUrl: value => { url = value; return Task.CompletedTask; });
        opened = () => url;
        return service;
    }

    private sealed class MemoryTokenStore : IZoomTokenStore
    {
        private ZoomOAuthTokens? _tokens;
        public Task<ZoomOAuthTokens?> LoadAsync(CancellationToken cancellationToken = default) => Task.FromResult(_tokens);
        public Task SaveAsync(ZoomOAuthTokens tokens, CancellationToken cancellationToken = default) { _tokens = tokens; return Task.CompletedTask; }
        public Task ClearAsync(CancellationToken cancellationToken = default) { _tokens = null; return Task.CompletedTask; }
    }
}
