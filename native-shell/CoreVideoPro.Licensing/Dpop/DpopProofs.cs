using System.Buffers;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace CoreVideoPro.Licensing;

/// <summary>
/// RFC 9449 DPoP proofs as the platform verifies them (platform-api.md C3): header exactly <c>{typ,alg,jwk}</c> with the jwk exactly
/// <c>{kty,crv,x,y}</c>; claims <c>{jti,htm,htu,iat}</c> plus <c>ath</c> whenever an access token is sent. A proof is a secret
/// for its lifetime: callers never log it.
/// </summary>
public sealed class DpopProofs(PlatformClock clock)
{
    /// <summary>
    /// A signed proof for <paramref name="method"/> (sent exactly as given, the platform compares it case-sensitively) on
    /// <paramref name="htu"/>. The query and fragment of <paramref name="htu"/> are dropped (origin + path). <paramref name="accessToken"/>,
    /// when given, is bound with <c>ath</c> = base64url(SHA-256(token)). Throws <see cref="ArgumentException"/> when
    /// <paramref name="htu"/> is not an absolute http(s) URL without userinfo or <paramref name="method"/> is empty; the message never
    /// carries the URL or token. Build <paramref name="htu"/> from the origin constant plus a literal path, never from text a server
    /// or user supplied: .NET <see cref="Uri"/> may normalise percent-escapes differently from the platform's WHATWG <c>URL</c>.
    /// </summary>
    public string Create(IMachineKey key, string method, string htu, string? accessToken)
    {
        ArgumentNullException.ThrowIfNull(key);
        if (string.IsNullOrEmpty(method) || method.Any(char.IsWhiteSpace)) throw new ArgumentException("DPoP method is empty or has whitespace", nameof(method));
        var target = Htu(htu);

        var header = Json(w =>
        {
            w.WriteString("typ", "dpop+jwt");
            w.WriteString("alg", "ES256");
            w.WriteStartObject("jwk");
            w.WriteString("kty", "EC");
            w.WriteString("crv", "P-256");
            w.WriteString("x", key.PublicJwk.X);
            w.WriteString("y", key.PublicJwk.Y);
            w.WriteEndObject();
        });
        var claims = Json(w =>
        {
            w.WriteString("jti", Base64Url.Encode(RandomNumberGenerator.GetBytes(16)));
            w.WriteString("htm", method);
            w.WriteString("htu", target);
            w.WriteNumber("iat", clock.NowUnixS);
            if (accessToken is not null) w.WriteString("ath", Base64Url.Encode(SHA256.HashData(Encoding.UTF8.GetBytes(accessToken))));
        });

        var input = $"{Base64Url.Encode(header)}.{Base64Url.Encode(claims)}";
        var signature = key.SignEs256(Encoding.ASCII.GetBytes(input));
        if (signature.Length != 64) throw new CryptographicException("machine key returned a signature that is not 64-byte P1363");
        return $"{input}.{Base64Url.Encode(signature)}";
    }

    private static string Htu(string htu)
    {
        if (string.IsNullOrEmpty(htu) || htu.Any(char.IsWhiteSpace) ||
            !Uri.TryCreate(htu, UriKind.Absolute, out var uri) ||
            (uri.Scheme != Uri.UriSchemeHttps && uri.Scheme != Uri.UriSchemeHttp) ||
            uri.UserInfo.Length > 0)
        {
            throw new ArgumentException("DPoP htu must be an absolute http(s) URL without userinfo", nameof(htu));
        }
        return uri.GetComponents(UriComponents.SchemeAndServer | UriComponents.Path, UriFormat.UriEscaped);
    }

    private static byte[] Json(Action<Utf8JsonWriter> body)
    {
        var buffer = new ArrayBufferWriter<byte>();
        using (var w = new Utf8JsonWriter(buffer))
        {
            w.WriteStartObject();
            body(w);
            w.WriteEndObject();
        }
        return buffer.WrittenSpan.ToArray();
    }
}
