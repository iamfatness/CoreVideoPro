using System.Text.Json;

namespace CoreVideoPro.Licensing;

/// <summary>
/// One JWKS entry. An entry that is not a usable P-256 public key (a private half, another kty or
/// curve, a bad coordinate, duplicate members) is kept with empty coordinates, so its kid still
/// counts when a kid is ambiguous and it can never verify, as in services/platform/src/verify/jws.ts.
/// </summary>
public sealed record JwksKey(string Kid, string X, string Y, string? Alg, string? Use);

/// <summary>The platform's published signing keys (GET /.well-known/jwks.json, platform-api.md C4).</summary>
public sealed record Jwks(IReadOnlyList<JwksKey> Keys)
{
    private const string BundledResource = "CoreVideoPro.Licensing.platform-jwks.json";

    /// <summary>
    /// Parses a JWKS document. Throws <see cref="FormatException"/> unless it is a JSON object with
    /// a <c>keys</c> array. Entries without a string <c>kid</c> are dropped (the verifier never
    /// selects them); every other entry is kept, usable or not.
    /// </summary>
    public static Jwks Parse(string json)
    {
        JsonDocument doc;
        try
        {
            doc = JsonDocument.Parse(json);
        }
        catch (JsonException e)
        {
            throw new FormatException("JWKS is not JSON", e);
        }
        using (doc)
        {
            if (doc.RootElement.ValueKind != JsonValueKind.Object ||
                !doc.RootElement.TryGetProperty("keys", out var keys) ||
                keys.ValueKind != JsonValueKind.Array)
            {
                throw new FormatException("JWKS has no keys array");
            }
            var list = new List<JwksKey>();
            foreach (var k in keys.EnumerateArray())
            {
                var entry = ParseEntry(k);
                if (entry is not null) list.Add(entry);
            }
            return new Jwks(list);
        }
    }

    private static JwksKey? ParseEntry(JsonElement k)
    {
        if (k.ValueKind != JsonValueKind.Object) return null;
        var members = new Dictionary<string, JsonElement>(StringComparer.Ordinal);
        var duplicate = false;
        foreach (var p in k.EnumerateObject())
        {
            if (!members.TryAdd(p.Name, p.Value)) duplicate = true;
        }
        if (!members.TryGetValue("kid", out var kidEl) || Json.String(kidEl) is not { } kid) return null;

        var x = members.TryGetValue("x", out var xEl) ? Json.String(xEl) : null;
        var y = members.TryGetValue("y", out var yEl) ? Json.String(yEl) : null;
        var usable =
            !duplicate &&
            !members.ContainsKey("d") &&
            members.TryGetValue("kty", out var kty) && Json.String(kty) == "EC" &&
            members.TryGetValue("crv", out var crv) && Json.String(crv) == "P-256" &&
            P256.IsCoordinate(x) && P256.IsCoordinate(y);
        return new JwksKey(
            kid,
            usable ? x! : "",
            usable ? y! : "",
            members.TryGetValue("alg", out var alg) ? Json.StringOrRaw(alg) : null,
            members.TryGetValue("use", out var use) ? Json.StringOrRaw(use) : null);
    }

    /// <summary>The keys bundled in this build (embedded <c>platform-jwks.json</c>).</summary>
    public static Jwks Bundled()
    {
        using var stream = typeof(Jwks).Assembly.GetManifestResourceStream(BundledResource)
            ?? throw new InvalidOperationException($"embedded resource {BundledResource} is missing");
        using var reader = new StreamReader(stream);
        return Parse(reader.ReadToEnd());
    }

    /// <summary>
    /// The bundled keys followed by the cached ones, without cached entries identical to a bundled
    /// one. A kid present with two different points stays twice, so it verifies as unknown-kid.
    /// </summary>
    public static Jwks Merge(Jwks bundled, Jwks? cached)
    {
        if (cached is null) return bundled;
        var keys = bundled.Keys.ToList();
        keys.AddRange(cached.Keys.Where(k => !bundled.Keys.Contains(k)));
        return new Jwks(keys);
    }
}

internal static class Json
{
    /// <summary>The string value, or null when not a string or not representable (lone surrogate).</summary>
    public static string? String(JsonElement e)
    {
        if (e.ValueKind != JsonValueKind.String) return null;
        try
        {
            return e.GetString();
        }
        catch (InvalidOperationException)
        {
            return null;
        }
    }

    /// <summary>A string's value, or any other value's raw JSON text (which never equals a value we accept).</summary>
    public static string StringOrRaw(JsonElement e) => String(e) ?? e.GetRawText();
}
