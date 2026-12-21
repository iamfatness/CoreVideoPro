using System.Security.Cryptography;
using System.Text;

namespace CoreVideoPro.Licensing;

/// <summary>A P-256 public key as JWK coordinates (base64url, 32 bytes each).</summary>
public sealed record PublicJwk(string X, string Y);

/// <summary>RFC 7638 JWK SHA-256 thumbprint of a P-256 key (services/platform/src/verify/jwk.ts).</summary>
public static class JwkThumbprint
{
    /// <summary>
    /// base64url(SHA-256(<c>{"crv":"P-256","kty":"EC","x":…,"y":…}</c>)). Throws
    /// <see cref="ArgumentException"/> when a coordinate is not canonical base64url of 32 bytes.
    /// </summary>
    public static string Of(PublicJwk jwk)
    {
        if (!P256.IsCoordinate(jwk.X) || !P256.IsCoordinate(jwk.Y)) throw new ArgumentException("not a P-256 public JWK", nameof(jwk));
        // x and y are base64url, so they need no JSON escaping; written out to fix the member order.
        var canonical = $$"""{"crv":"P-256","kty":"EC","x":"{{jwk.X}}","y":"{{jwk.Y}}"}""";
        return Base64Url.Encode(SHA256.HashData(Encoding.UTF8.GetBytes(canonical)));
    }
}

internal static class P256
{
    /// <summary>True when <paramref name="v"/> is canonical base64url of exactly 32 bytes (jwk.ts isCoordinate).</summary>
    public static bool IsCoordinate(string? v) => v is { Length: 43 } && Base64Url.Decode(v)?.Length == 32;

    /// <summary>True when <paramref name="v"/> looks like an RFC 7638 SHA-256 thumbprint (jwk.ts isThumbprint).</summary>
    public static bool IsThumbprint(string? v) => IsCoordinate(v);

    /// <summary>Imports a public point for ES256 verification; throws if it is not on the curve.</summary>
    public static ECDsa ImportVerify(string x, string y)
    {
        var p = new ECParameters
        {
            Curve = ECCurve.NamedCurves.nistP256,
            Q = new ECPoint { X = Base64Url.Decode(x), Y = Base64Url.Decode(y) },
        };
        return ECDsa.Create(p);
    }
}
