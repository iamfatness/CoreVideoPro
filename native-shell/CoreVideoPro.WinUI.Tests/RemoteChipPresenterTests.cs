using System.Windows.Input;
using CoreVideoPro.Control;
using CoreVideoPro.Control.Gateway;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>The Studio REMOTE chip and flyout (owner-approved mockup 2026-12-24): visibility, the chip text and its switching
/// state, the lease and presence mapping into rows, Revoke's confirm step and LAST REMOTE ACTIONS.</summary>
public sealed class RemoteChipPresenterTests
{
    private sealed class NoCommand : ICommand
    {
        public event EventHandler? CanExecuteChanged { add { } remove { } }
        public bool CanExecute(object? parameter) => true;
        public void Execute(object? parameter) { }
    }

    private static readonly DateTimeOffset Now = new(2026, 12, 24, 22, 5, 23, TimeSpan.Zero);
    private static DateTimeOffset Utc(DateTimeOffset at) => at; // the operator's clock, pinned to UTC

    private static RemoteChipPresenter Presenter() => new(new NoCommand(), new NoCommand());

    private static readonly GatewayPresenceClient Sam = new("inv-1", "Sam", "td", 1, "invite");
    private static readonly GatewayPresenceClient Pat = new("inv-2", "Pat", "a1", 2, "invite");
    private static readonly GatewayPresenceClient Ana = new("acc-1", "Ana", "gfx", 1, "account");

    private static ControlLeaseState Holds(GatewayPresenceClient person) => new(person.Id!, person.Name, person.Role, Now, false);
    private static readonly ControlLeaseState LocalHolds = new("local", "CVP operator", "local", Now, true);

    [Fact]
    public void HiddenWhileRemoteIsOffOrNobodyIsConnected()
    {
        var chip = Presenter();
        Assert.True(chip.Apply(false, "test-show", [], null, [], Now, Utc));
        Assert.False(chip.ChipVisible);
        Assert.False(chip.Apply(false, "test-show", [], null, [], Now, Utc)); // unchanged: no property churn

        Assert.True(chip.Apply(false, "test-show", [Sam], null, [], Now, Utc)); // link down: people from a stale frame never show
        Assert.False(chip.ChipVisible);

        Assert.True(chip.Apply(true, "test-show", [], null, [], Now, Utc));
        Assert.False(chip.ChipVisible);
        Assert.False(chip.Apply(true, "test-show", [], null, [], Now, Utc)); // unchanged: no property churn
    }

    [Fact]
    public void ShowsTheCountWhileConnectedAndTurnsSolidWhileARemoteClientHoldsTheSwitcher()
    {
        var chip = Presenter();
        Assert.True(chip.Apply(true, "test-show", [Sam, Pat, Ana], null, [], Now, Utc));
        Assert.True(chip.ChipVisible);
        Assert.False(chip.ChipSwitching);
        Assert.Equal("REMOTE · 3", chip.ChipText);
        Assert.Equal("Remote: 3 connected", chip.ChipAccessibleName);
        Assert.Equal("REMOTE · TEST-SHOW", chip.Header);
        Assert.Equal("3 connected", chip.ConnectedText);

        Assert.True(chip.Apply(true, "test-show", [Sam, Pat, Ana], Holds(Sam), [], Now, Utc));
        Assert.True(chip.ChipSwitching);
        Assert.Equal("REMOTE TD · Sam", chip.ChipText);
        Assert.Equal("Remote: Sam is switching, 3 connected", chip.ChipAccessibleName);

        // The local operator holding the lease is not a remote switcher: the chip goes back to the count.
        Assert.True(chip.Apply(true, "test-show", [Sam, Pat, Ana], LocalHolds, [], Now, Utc));
        Assert.False(chip.ChipSwitching);
        Assert.Equal("REMOTE · 3", chip.ChipText);
        Assert.Equal("Release control", chip.TakeBackLabel);

        Assert.True(chip.Apply(true, "test-show", [Sam, Pat, Ana], null, [], Now, Utc));
        Assert.Equal("Take back control", chip.TakeBackLabel);
    }

    [Fact]
    public void RowsPutTheSwitcherFirstAndOfferReleaseOnlyThereAndRevokeOnlyOnInvites()
    {
        var chip = Presenter();
        chip.Apply(true, "test-show", [Pat, Ana, Sam], Holds(Sam), [], Now, Utc);
        Assert.Equal(new[] { "Sam", "Pat", "Ana" }, chip.People.Select(p => p.Name));

        var sam = chip.People[0];
        Assert.Equal("TD", sam.RoleTag);
        Assert.True(sam.IsSwitcher);
        Assert.Equal("", sam.Detail);
        Assert.True(sam.CanRelease);
        Assert.True(sam.CanRevoke);
        Assert.Equal("Release Sam's switcher", sam.ReleaseAccessibleName);
        Assert.Equal("TD Sam, switcher", sam.AccessibleName);

        var pat = chip.People[1];
        Assert.Equal("A1", pat.RoleTag);
        Assert.False(pat.IsSwitcher);
        Assert.Equal("2 pages", pat.Detail);
        Assert.False(pat.CanRelease);
        Assert.True(pat.CanRevoke);

        var ana = chip.People[2];
        Assert.Equal("GFX", ana.RoleTag);
        Assert.Equal("account", ana.Detail);
        Assert.False(ana.CanRevoke); // an account is not an invite: the show secret cannot revoke it

        Assert.Equal("1 page", RemoteChipPresenter.Detail(Sam));
        Assert.False(new GatewayPresenceClient("x", "Old", "a1").IsInvite); // a gateway that does not say how they joined
    }

    [Fact]
    public void AHolderWhoLeftKeepsTheChipAndARowSoTheLeaseCanBeReleased()
    {
        var chip = Presenter();
        chip.Apply(true, "test-show", [], Holds(Sam), [], Now, Utc);
        Assert.True(chip.ChipVisible);
        Assert.Equal("REMOTE TD · Sam", chip.ChipText);
        var row = Assert.Single(chip.People);
        Assert.True(row.IsSwitcher);
        Assert.True(row.CanRelease);
        Assert.False(row.CanRevoke);
        Assert.Equal("not connected", row.Detail);
        Assert.Equal("0 connected", chip.ConnectedText);
    }

    [Fact]
    public void RevokeNeedsASecondPressWithinFiveSeconds()
    {
        var chip = Presenter();
        chip.Apply(true, "test-show", [Sam, Pat], null, [], Now, Utc);
        Assert.False(chip.PressRevoke("inv-2", Now));
        Assert.True(chip.Apply(true, "test-show", [Sam, Pat], null, [], Now, Utc));
        Assert.Equal(RemoteChipPresenter.ConfirmRevokeLabel, chip.People.Single(p => p.Id == "inv-2").RevokeLabel);
        Assert.Equal("Confirm revoke Pat's invite", chip.People.Single(p => p.Id == "inv-2").RevokeAccessibleName);
        Assert.Equal("Revoke", chip.People.Single(p => p.Id == "inv-1").RevokeLabel);

        Assert.False(chip.PressRevoke("inv-1", Now.AddSeconds(1))); // another row moves the confirm there
        Assert.True(chip.PressRevoke("inv-1", Now.AddSeconds(2)));

        Assert.False(chip.PressRevoke("inv-2", Now));
        Assert.True(chip.Apply(true, "test-show", [Sam, Pat], null, [], Now.AddSeconds(6), Utc)); // the confirm lapses
        Assert.Equal("Revoke", chip.People.Single(p => p.Id == "inv-2").RevokeLabel);
        Assert.False(chip.PressRevoke("inv-2", Now.AddSeconds(12))); // so the next press arms again
    }

    [Fact]
    public void LastRemoteActionsShowsTheNewestFiveWithTimeRoleAndLabel()
    {
        var chip = Presenter();
        var td = new ControlClient("inv-1", "Sam", "td");
        var log = new ControlRemoteActionLog();
        log.Record(td, "ohg.gfx.question.in", "Show Q&A question", Now.AddMinutes(-10).AddSeconds(-21));
        log.Record(td, "ohg.gfx.question.out", "Hide Q&A question", Now.AddMinutes(-10).AddSeconds(-13));
        log.Record(td, "transport.take", "Take · Solo A", Now);
        chip.Apply(true, "test-show", [Sam], Holds(Sam), log.Recent(), Now, Utc);
        Assert.True(chip.HasActions);
        Assert.Equal(new[]
        {
            new RemoteActionRow("22:05:23", "TD", "Take · Solo A"),
            new RemoteActionRow("21:55:10", "TD", "Hide Q&A question"),
            new RemoteActionRow("21:55:02", "TD", "Show Q&A question"),
        }, chip.Actions);

        for (var i = 0; i < 6; i++) log.Record(td, "scene.select", $"Select scene · {i}", Now.AddSeconds(10 * (i + 1)));
        chip.Apply(true, "test-show", [Sam], Holds(Sam), log.Recent(), Now, Utc);
        Assert.Equal(RemoteChipPresenter.ActionRows, chip.Actions.Count);
        Assert.Equal("Select scene · 5", chip.Actions[0].Label);
    }

    [Theory]
    [InlineData("td", "TD")]
    [InlineData("A1", "A1")]
    [InlineData("gfx", "GFX")]
    [InlineData("producer", "PRODUCER")]
    [InlineData("", "CREW")]
    public void RoleTagsAreTheSettingsLabelsUpperCased(string role, string tag) => Assert.Equal(tag, RemoteChipPresenter.RoleTag(role));

    [Fact]
    public void ActionLabelsNameTheSceneForTakesAndCues()
    {
        static string? Names(string id) => id == "scene-solo-a" ? "Solo A" : id == "boom" ? throw new InvalidOperationException() : null;
        Assert.Equal("Take · Solo A", RemoteActionLabels.For("transport.take", [], "Take", Names, "Solo A"));
        Assert.Equal("Cut", RemoteActionLabels.For("transport.cut", [], "Cut", Names, null));
        Assert.Equal("Select scene · Solo A", RemoteActionLabels.For("scene.select", ["scene-solo-a"], "Select scene", Names, "Wide"));
        Assert.Equal("Select scene · scene-x", RemoteActionLabels.For("scene.select", ["scene-x"], "Select scene", Names, null));
        Assert.Equal("Select scene · boom", RemoteActionLabels.For("scene.select", ["boom"], "Select scene", Names, null)); // a resolver that throws
        Assert.Equal("Cue scene with routes", RemoteActionLabels.For("scene.cueWithRoutes", ["{\"sceneId\":\"a\"}"], "Cue scene with routes", Names, null));
        Assert.Equal("Show Q&A question", RemoteActionLabels.For("ohg.gfx.question.in", [], "Show Q&A question", Names, "Solo A"));
        Assert.Equal("audio.x", RemoteActionLabels.For("audio.x", [], null, Names, null));
        var longName = new string('n', 60);
        Assert.Equal(40, RemoteActionLabels.For("transport.take", [], "Take", Names, longName).Length);
    }
}
