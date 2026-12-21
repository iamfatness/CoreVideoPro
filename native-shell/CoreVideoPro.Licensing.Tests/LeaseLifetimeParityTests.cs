using System.Text.RegularExpressions;
using CoreVideoPro.Licensing;
using Xunit;

namespace CoreVideoPro.Licensing.Tests;

/// <summary>
/// The app's lease lifetimes must equal the platform's (services/platform/src/verify/lease.ts,
/// `LEASE`). A change on one side without the other fails here.
/// </summary>
public sealed class LeaseLifetimeParityTests
{
    private static string PlatformLeaseSource()
    {
        for (var dir = new DirectoryInfo(AppContext.BaseDirectory); dir is not null; dir = dir.Parent)
        {
            var path = Path.Combine(dir.FullName, "services", "platform", "src", "verify", "lease.ts");
            if (File.Exists(path)) return File.ReadAllText(path);
        }
        throw new FileNotFoundException("services/platform/src/verify/lease.ts not found above the test output directory");
    }

    private static (long RenewAfterS, long TtlS) Lifetime(string source, string kind)
    {
        var m = Regex.Match(source, $@"\b{kind}:\s*\{{\s*renewAfterS:\s*([0-9_]+),\s*ttlS:\s*([0-9_]+)\s*\}}");
        Assert.True(m.Success, $"LEASE.{kind} not found in lease.ts");
        return (long.Parse(m.Groups[1].Value.Replace("_", "")), long.Parse(m.Groups[2].Value.Replace("_", "")));
    }

    [Fact]
    public void Venue_ttl_matches_platform_source()
    {
        var venue = Lifetime(PlatformLeaseSource(), "venue");
        Assert.Equal(LeaseLifetimes.VenueTtlS, venue.TtlS);
        Assert.Equal(LeaseLifetimes.VenueRenewAfterS, venue.RenewAfterS);
    }

    [Fact]
    public void Cloud_lifetimes_match_platform_source()
    {
        var cloud = Lifetime(PlatformLeaseSource(), "cloud");
        Assert.Equal(LeaseLifetimes.CloudTtlS, cloud.TtlS);
        Assert.Equal(LeaseLifetimes.CloudRenewAfterS, cloud.RenewAfterS);
    }
}
