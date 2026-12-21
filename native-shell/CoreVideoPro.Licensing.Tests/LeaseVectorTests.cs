using System.Text.Json;
using CoreVideoPro.Licensing;
using Xunit;
using Xunit.Abstractions;

namespace CoreVideoPro.Licensing.Tests;

/// <summary>
/// One signed vector from Fixtures/lease-vectors.json (services/platform/scripts/lease-vectors.mjs).
/// Only the name crosses xunit's serialiser; the rest is looked up from the fixture. Never prints
/// the token or its claims.
/// </summary>
public sealed class LeaseVector : IXunitSerializable
{
    public string Name { get; private set; } = "";

    public LeaseVector() { }

    public LeaseVector(string name) => Name = name;

    public JsonElement Case => LeaseFixture.Case(Name);

    public void Deserialize(IXunitSerializationInfo info) => Name = info.GetValue<string>("name");

    public void Serialize(IXunitSerializationInfo info) => info.AddValue("name", Name);

    public override string ToString() => Name;
}

/// <summary>The generated fixture, parsed once.</summary>
internal static class LeaseFixture
{
    private static readonly Lazy<JsonDocument> Doc = new(() =>
        JsonDocument.Parse(File.ReadAllText(Path.Combine(AppContext.BaseDirectory, "Fixtures", "lease-vectors.json"))));

    public static JsonElement Root => Doc.Value.RootElement;

    public static Jwks Jwks => Jwks.Parse(Root.GetProperty("jwks").GetRawText());

    public static string Issuer => Root.GetProperty("issuer").GetString()!;

    public static string Jkt => Root.GetProperty("jkt").GetString()!;

    public static long NowS => Root.GetProperty("nowS").GetInt64();

    public static IEnumerable<JsonElement> Cases => Root.GetProperty("cases").EnumerateArray();

    public static JsonElement Case(string name) => Cases.Single(c => c.GetProperty("name").GetString() == name);
}

public sealed class LeaseVectorTests
{
    public static IEnumerable<object[]> Vectors() =>
        LeaseFixture.Cases.Select(c => new object[] { new LeaseVector(c.GetProperty("name").GetString()!) });

    [Theory, MemberData(nameof(Vectors))]
    public void Vector_matches_platform_verifier(LeaseVector v)
    {
        var c = v.Case;
        var jws = c.GetProperty("jws").GetString()!;
        // `portExpect` marks a recorded divergence (a C# ruling, always in the refusing direction);
        // `expect` stays the platform verifier's own answer.
        var hasPort = c.TryGetProperty("portExpect", out var port);
        var expect = hasPort ? port.GetString()! : c.GetProperty("expect").GetString()!;
        if (hasPort) Assert.NotEqual("ok", expect);

        if (expect == "ok")
        {
            var got = LeaseVerifier.Verify(jws, LeaseFixture.Jwks, LeaseFixture.Issuer, LeaseFixture.NowS, LeaseFixture.Jkt);
            var e = c.GetProperty("claims");
            var want = new LeaseClaims(
                e.GetProperty("iss").GetString()!,
                e.GetProperty("lid").GetString()!,
                e.GetProperty("org").GetString()!,
                e.GetProperty("machine").GetString()!,
                e.GetProperty("product").GetString()!,
                e.GetProperty("jkt").GetString()!,
                e.GetProperty("issued").GetInt64(),
                e.GetProperty("renew_after").GetInt64(),
                e.GetProperty("expires").GetInt64(),
                e.GetProperty("kind").GetString()!,
                e.GetProperty("tier").GetString()!);
            Assert.True(want == got, $"{v.Name}: claims differ from the platform verifier's");
            Assert.Equal(want.Tier == "licensed", got.Licensed);
        }
        else
        {
            var ex = Assert.Throws<TokenException>(
                () => LeaseVerifier.Verify(jws, LeaseFixture.Jwks, LeaseFixture.Issuer, LeaseFixture.NowS, LeaseFixture.Jkt));
            Assert.Equal(expect, ex.Reason.Wire());
        }
    }

    [Fact]
    public void Fixture_covers_every_brief_case()
    {
        var names = LeaseFixture.Cases.Select(c => c.GetProperty("name").GetString()).ToHashSet();
        string[] required =
        [
            "venue licensed", "venue trial", "cloud licensed", "cloud trial",
            "venue lifetime exactly 2592000", "venue lifetime 2592001", "cloud lifetime 21601",
            "expires equals now", "issued an hour in the future", "another machine's jkt",
            "typ at+jwt", "unknown kid", "kid listed twice in the jwks", "alg ES384",
            "extra header jku", "padded base64", "63-byte signature", "flipped payload bit",
            "tier missing", "tier gold", "product edge", "renew_after equals issued",
            "header member named by a lone surrogate", "payload member named by a lone surrogate",
        ];
        Assert.All(required, n => Assert.Contains(n, names));
    }
}
