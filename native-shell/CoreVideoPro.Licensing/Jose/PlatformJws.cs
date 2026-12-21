using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace CoreVideoPro.Licensing;

/// <summary>
/// Compact JWS (RFC 7515) verification for platform tokens, ported line for line from
/// services/platform/src/verify/jws.ts: ES256 only, key chosen by <c>kid</c> from the JWKS, <c>typ</c>
/// pinned by the caller. Where C# and JavaScript differ, the port takes the stricter reading
/// (duplicate JSON members, a UTF-8 byte order mark and a member name that is a lone surrogate
/// are malformed).
/// </summary>
public static class PlatformJws
{
    /// <summary>Longest compact JWS accepted (tokens and proofs are well under 2 KiB).</summary>
    public const int MaxJwsLength = 8192;

    private static readonly UTF8Encoding StrictUtf8 = new(encoderShouldEmitUTF8Identifier: false, throwOnInvalidBytes: true);

    /// <summary>
    /// Verifies a platform-signed compact JWS and returns its payload members. The header must be
    /// exactly <c>{alg:"ES256", typ, kid}</c>; the key comes only from <paramref name="jwks"/> by kid.
    /// Claims are not checked here. Throws <see cref="TokenException"/>.
    /// </summary>
    public static IReadOnlyDictionary<string, JsonElement> Verify(string jws, Jwks jwks, string typ)
    {
        var parts = SplitCompact(jws) ?? throw new TokenException(TokenErrorReason.Malformed);
        var header = DecodeJsonObject(parts[0]) ?? throw new TokenException(TokenErrorReason.Malformed);
        if (!header.TryGetValue("alg", out var alg) || Json.String(alg) != "ES256") throw new TokenException(TokenErrorReason.BadAlg);
        if (!header.TryGetValue("typ", out var t) || Json.String(t) != typ) throw new TokenException(TokenErrorReason.WrongType);
        // No other header members (no crit, jwk, jku, x5u, ...): the platform never sets them.
        if (header.Keys.Any(k => k is not ("alg" or "typ" or "kid"))) throw new TokenException(TokenErrorReason.Malformed);
        using var key = KeyFor(jwks, header.TryGetValue("kid", out var kid) ? Json.String(kid) : null);
        if (!VerifyEs256(key, $"{parts[0]}.{parts[1]}", parts[2])) throw new TokenException(TokenErrorReason.BadSignature);
        return DecodeJsonObject(parts[1]) ?? throw new TokenException(TokenErrorReason.Malformed);
    }

    /// <summary>Splits a compact JWS into its three non-empty base64url segments, or null.</summary>
    internal static string[]? SplitCompact(string? jws)
    {
        if (jws is null || jws.Length > MaxJwsLength) return null;
        var parts = jws.Split('.');
        if (parts.Length != 3 || !parts.All(IsSegment)) return null;
        return parts;
    }

    private static bool IsSegment(string p) =>
        p.Length > 0 && p.All(ch => ch is >= 'A' and <= 'Z' or >= 'a' and <= 'z' or >= '0' and <= '9' or '-' or '_');

    /// <summary>
    /// base64url -> strict UTF-8 -> JSON, which must be an object with no duplicate members and no
    /// byte order mark. Null otherwise. Values are cloned, so they outlive the parse.
    /// </summary>
    internal static Dictionary<string, JsonElement>? DecodeJsonObject(string segment)
    {
        var bytes = Base64Url.Decode(segment);
        if (bytes is null) return null;
        string text;
        try
        {
            text = StrictUtf8.GetString(bytes);
        }
        catch (DecoderFallbackException)
        {
            return null;
        }
        if (text.Length > 0 && text[0] == '﻿') return null;
        try
        {
            using var doc = JsonDocument.Parse(text);
            if (doc.RootElement.ValueKind != JsonValueKind.Object) return null;
            var members = new Dictionary<string, JsonElement>(StringComparer.Ordinal);
            foreach (var p in doc.RootElement.EnumerateObject())
            {
                if (!members.TryAdd(p.Name, p.Value.Clone())) return null;
            }
            return members;
        }
        catch (Exception e) when (e is JsonException or InvalidOperationException)
        {
            // InvalidOperationException: System.Text.Json checks an escaped lone surrogate only when
            // a member name is read (EnumerateObject). Such a name is malformed here, a ruling
            // stricter than JSON.parse, which keeps it.
            return null;
        }
    }

    /// <summary>Verifies an ES256 signature over <paramref name="signingInput"/>; raw r||s, 64 bytes.</summary>
    internal static bool VerifyEs256(ECDsa key, string signingInput, string signatureB64)
    {
        var sig = Base64Url.Decode(signatureB64);
        if (sig is null || sig.Length != 64) return false;
        return key.VerifyData(Encoding.ASCII.GetBytes(signingInput), sig, HashAlgorithmName.SHA256, DSASignatureFormat.IeeeP1363FixedFieldConcatenation);
    }

    private static ECDsa KeyFor(Jwks jwks, string? kid)
    {
        if (kid is null || jwks?.Keys is null) throw new TokenException(TokenErrorReason.UnknownKid);
        var matches = jwks.Keys.Where(k => k is not null && k.Kid == kid).ToList();
        // Exactly one key per kid; an ambiguous JWKS is treated as not knowing the key.
        if (matches.Count != 1) throw new TokenException(TokenErrorReason.UnknownKid);
        var k = matches[0];
        if (!P256.IsCoordinate(k.X) || !P256.IsCoordinate(k.Y) || (k.Alg is not null && k.Alg != "ES256") || (k.Use is not null && k.Use != "sig"))
        {
            throw new TokenException(TokenErrorReason.UnknownKid);
        }
        try
        {
            return P256.ImportVerify(k.X, k.Y);
        }
        // CNG reports a point off the curve as PlatformNotSupportedException ("curve parameters not valid").
        catch (Exception e) when (e is CryptographicException or ArgumentException or PlatformNotSupportedException)
        {
            throw new TokenException(TokenErrorReason.UnknownKid);
        }
    }
}
