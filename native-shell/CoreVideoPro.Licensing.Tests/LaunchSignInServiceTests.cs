using Xunit;

namespace CoreVideoPro.Licensing.Tests;

/// <summary>
/// Platform phase 2, Task 10: what the launch sign-in window needs from the service. A second, fresh decision after a sign-in in this
/// process (the launch decision itself stays decided once), a signal when the launch decision goes to the platform (the window shows
/// <c>Checking your licence…</c>), how the stored machine signed in (an enrolment machine signs out at a clean close), and when an
/// expired lease ended (the reason line names the date).
/// </summary>
public sealed class LaunchSignInServiceTests
{
    private const string LeasePath = "/api/machine/lease";

    [Fact]
    public async Task Decide_after_sign_in_is_a_new_bounded_decision_on_the_new_account()
    {
        await using var rig = new LicenceRig();
        await using var service = rig.NewService(initialize: false);

        var first = await service.DecideLaunchAsync(true, CancellationToken.None);
        Assert.Equal(new LaunchDecision.SignIn("no-account"), first);

        rig.Platform.EnrolmentTokens.Add("cve_after-sign-in");
        Assert.Equal(SignInStatus.SignedIn, (await service.EnrolAsync("cve_after-sign-in", CancellationToken.None)).Status);

        var again = Assert.IsType<LaunchDecision.Start>(await service.DecideAfterSignInAsync(CancellationToken.None));
        Assert.Equal(LaunchTier.Licensed, again.Licence.Tier); // the fake platform's enrolment grant is licensed
        Assert.Equal(rig.Saved.MachineId, again.Licence.Lease!.Machine);
        // The launch decision is still the process's first answer: only the sign-in window asks again.
        Assert.Same(first, await service.DecideLaunchAsync(true, CancellationToken.None));
    }

    [Fact]
    public async Task Decide_after_sign_in_renews_a_lease_that_does_not_verify_and_never_returns_renew_then_decide()
    {
        await using var rig = new LicenceRig();
        rig.Platform.LeaseTier = "licensed";
        rig.SaveAccount();
        rig.Time.Advance(TimeSpan.FromSeconds(LeaseLifetimes.VenueTtlS + 1));
        await using var service = rig.NewService(initialize: false);

        var start = Assert.IsType<LaunchDecision.Start>(await service.DecideAfterSignInAsync(CancellationToken.None));
        Assert.Equal(LaunchTier.Licensed, start.Licence.Tier);
        Assert.Equal(1, rig.Platform.Requests(LeasePath));

        rig.Time.Advance(TimeSpan.FromSeconds(LeaseLifetimes.VenueTtlS + 1));
        rig.Platform.Down = true;
        Assert.Equal(new LaunchDecision.SignIn("lease-expired"), await service.DecideAfterSignInAsync(CancellationToken.None));
    }

    [Fact]
    public async Task Launch_decision_signals_checking_only_when_it_goes_to_the_platform()
    {
        await using (var valid = new LicenceRig())
        {
            valid.SaveAccount();
            await using var service = valid.NewService(initialize: false);
            var checks = 0;
            Assert.IsType<LaunchDecision.Start>(await service.DecideLaunchAsync(true, CancellationToken.None, () => Interlocked.Increment(ref checks)));
            Assert.Equal(0, checks);
        }

        await using var expired = new LicenceRig();
        expired.SaveAccount();
        expired.Time.Advance(TimeSpan.FromSeconds(LeaseLifetimes.VenueTtlS + 1));
        await using var renewing = expired.NewService(initialize: false);
        var renewals = 0;
        Assert.IsType<LaunchDecision.Start>(await renewing.DecideLaunchAsync(true, CancellationToken.None, () =>
        {
            Interlocked.Increment(ref renewals);
            throw new InvalidOperationException("a failing listener never changes the decision");
        }));
        Assert.Equal(1, renewals);
    }

    [Fact]
    public async Task Snapshot_names_how_the_machine_signed_in_and_when_an_expired_lease_ended()
    {
        await using (var enrolled = new LicenceRig())
        {
            await using var service = enrolled.NewService();
            enrolled.Platform.EnrolmentTokens.Add("cve_snapshot");
            await service.EnrolAsync("cve_snapshot", CancellationToken.None);
            Assert.Equal("enrolment", service.Current.SignedInBy);
            Assert.Null(service.Current.LeaseEnded);
        }

        await using var rig = new LicenceRig();
        var saved = rig.SaveAccount();
        var issued = rig.Time.Now.ToUnixTimeSeconds();
        rig.Time.Advance(TimeSpan.FromSeconds(LeaseLifetimes.VenueTtlS + 1));
        await using var expired = rig.NewService();

        Assert.Equal("device", expired.Current.SignedInBy);
        Assert.Equal("lease-expired", expired.Current.LeaseProblem);
        Assert.Null(expired.Current.LeaseExpires); // the running tier facts stay those of a verified lease only
        var ended = Assert.IsType<DateTimeOffset>(expired.Current.LeaseEnded);
        Assert.InRange(ended.ToUnixTimeSeconds(), issued + LeaseLifetimes.VenueTtlS - 5, issued + LeaseLifetimes.VenueTtlS + 5);
        Assert.Equal(saved.MachineId, rig.Saved.MachineId);
    }
}
