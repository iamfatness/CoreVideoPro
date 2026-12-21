namespace CoreVideoPro.Licensing;

/// <summary>
/// A verified lease (services/platform/src/verify/lease.ts LeaseClaims). <see cref="Tier"/> is
/// <c>licensed</c> (holds a seat) or <c>trial</c> (holds none; outputs are watermarked, spec 8.6).
/// </summary>
public sealed record LeaseClaims(
    string Iss,
    string Lid,
    string Org,
    string Machine,
    string Product,
    string Jkt,
    long Issued,
    long RenewAfter,
    long Expires,
    string Kind,
    string Tier)
{
    public bool Licensed => Tier == "licensed";
}
