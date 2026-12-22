using System.Text.Json;

namespace CoreVideoPro.Licensing;

/// <summary>
/// Lease verification (docs/reference/platform-api.md C2), ported line for line from
/// services/platform/src/verify/lease.ts. The app runs it offline, on its own clock, against the
/// bundled keys plus the cached JWKS. It checks no <c>issued</c> against the clock and allows no skew
/// on <c>expires</c>. Product, machine and org against the stored account are the caller's checks.
/// </summary>
public static class LeaseVerifier
{
    public const string Typ = "cvp-lease+jwt";

    private static readonly string[] Products = ["pro", "edge", "volt-server"];
    private static readonly string[] Kinds = ["venue", "cloud"];
    private static readonly string[] Tiers = ["licensed", "trial"];

    /// <summary>Largest JavaScript safe integer (Number.MAX_SAFE_INTEGER).</summary>
    private const long MaxSafeInteger = 9_007_199_254_740_991;

    /// <summary>
    /// Verifies a lease: ES256 under a JWKS key, <c>typ: "cvp-lease+jwt"</c>, issuer, well-formed claims,
    /// <c>tier</c> exactly <c>licensed</c> or <c>trial</c>, a lifetime no longer than its kind allows,
    /// <c>renew_after</c> in <c>(issued, expires]</c>, <c>expires &gt; now</c>, and <c>jkt</c> equal to the
    /// caller's own key thumbprint. Throws <see cref="TokenException"/>.
    /// </summary>
    public static LeaseClaims Verify(string jws, Jwks jwks, string issuer, long nowS, string jkt)
    {
        var c = PlatformJws.Verify(jws, jwks, Typ);
        var iss = Str(c, "iss");
        if (iss is null || iss != issuer) throw new TokenException(TokenErrorReason.BadIss);
        var lid = Str(c, "lid");
        var org = Str(c, "org");
        var machine = Str(c, "machine");
        var product = Str(c, "product");
        var kind = Str(c, "kind");
        var tier = Str(c, "tier");
        var leaseJkt = Str(c, "jkt");
        var issued = Seconds(c, "issued");
        var renewAfter = Seconds(c, "renew_after");
        var expires = Seconds(c, "expires");
        if (
            !IsText(lid, 64) ||
            !lid!.StartsWith("l_", StringComparison.Ordinal) ||
            !IsText(org, 64) ||
            !org!.StartsWith("o_", StringComparison.Ordinal) ||
            !IsText(machine, 64) ||
            !machine!.StartsWith("m_", StringComparison.Ordinal) ||
            product is null ||
            !Products.Contains(product) ||
            kind is null ||
            !Kinds.Contains(kind) ||
            tier is null ||
            !Tiers.Contains(tier) ||
            !P256.IsThumbprint(leaseJkt) ||
            issued is null ||
            renewAfter is null ||
            expires is null ||
            !(issued < renewAfter && renewAfter <= expires) ||
            expires - issued > TtlS(kind))
        {
            throw new TokenException(TokenErrorReason.BadClaims);
        }
        if (expires <= nowS) throw new TokenException(TokenErrorReason.Expired);
        if (leaseJkt != jkt) throw new TokenException(TokenErrorReason.WrongMachine);
        return new LeaseClaims(iss, lid, org, machine, product, leaseJkt!, issued.Value, renewAfter.Value, expires.Value, kind, tier);
    }

    private static long TtlS(string kind) => kind == "cloud" ? LeaseLifetimes.CloudTtlS : LeaseLifetimes.VenueTtlS;

    private static string? Str(IReadOnlyDictionary<string, JsonElement> c, string name) =>
        c.TryGetValue(name, out var e) ? Json.String(e) : null;

    /// <summary>Non-empty string of at most <paramref name="max"/> UTF-16 units (jws.ts isText).</summary>
    private static bool IsText(string? v, int max) => v is { Length: > 0 } && v.Length <= max;

    /// <summary>
    /// NumericDate as the platform writes it: a non-negative safe integer (jws.ts isSeconds). Stricter
    /// than JavaScript: the JSON literal must be an integer (<c>1e3</c> and <c>1000.0</c> are refused).
    /// </summary>
    private static long? Seconds(IReadOnlyDictionary<string, JsonElement> c, string name)
    {
        if (!c.TryGetValue(name, out var e) || e.ValueKind != JsonValueKind.Number) return null;
        var raw = e.GetRawText();
        if (raw.Contains('.') || raw.Contains('e') || raw.Contains('E')) return null;
        return e.TryGetInt64(out var v) && v >= 0 && v <= MaxSafeInteger ? v : null;
    }
}
