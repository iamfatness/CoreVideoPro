namespace CoreVideoPro.Licensing;

/// <summary>
/// Lease lifetimes by kind, seconds (docs/reference/platform-api.md C2; services/platform/src/verify/lease.ts
/// <c>LEASE</c>). The verifier refuses a lease that lives longer than its kind's TTL.
/// LeaseLifetimeParityTests holds these equal to the platform source.
/// </summary>
public static class LeaseLifetimes
{
    public const long VenueRenewAfterS = 86_400;
    public const long VenueTtlS = 2_592_000;
    public const long CloudRenewAfterS = 3_600;
    public const long CloudTtlS = 21_600;
}
