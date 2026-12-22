namespace CoreVideoPro.Licensing;

/// <summary>
/// base64url without padding (RFC 7515 §2), ported from services/platform/src/verify/jwk.ts.
/// <see cref="Decode"/> is strict: URL-safe alphabet only, no padding, and canonical (unused
/// trailing bits zero), so each byte string has exactly one accepted encoding.
/// </summary>
public static class Base64Url
{
    public static string Encode(ReadOnlySpan<byte> bytes) =>
        Convert.ToBase64String(bytes).TrimEnd('=').Replace('+', '-').Replace('/', '_');

    /// <summary>The bytes, or null on any deviation from canonical unpadded base64url.</summary>
    public static byte[]? Decode(string value)
    {
        if (value is null || value.Length % 4 == 1) return null;
        foreach (var ch in value)
        {
            var ok = ch is >= 'A' and <= 'Z' or >= 'a' and <= 'z' or >= '0' and <= '9' or '-' or '_';
            if (!ok) return null;
        }
        byte[] bytes;
        try
        {
            bytes = Convert.FromBase64String(value.Replace('-', '+').Replace('_', '/') + new string('=', (4 - value.Length % 4) % 4));
        }
        catch (FormatException)
        {
            return null;
        }
        return Encode(bytes) == value ? bytes : null;
    }
}
