using System.Security.Cryptography;
using System.Text;
using CoreVideoPro.Licensing;
using Xunit;

namespace CoreVideoPro.Licensing.Tests;

public sealed class JoseTests
{
    private const string Issuer = "https://manage.corevideo.io";
    private const long Now = 1_797_724_800;

    /// <summary>A throwaway signer: an ES256 key and its JWKS entry.</summary>
    private sealed class TestKey : IDisposable
    {
        public ECDsa Key { get; } = ECDsa.Create(ECCurve.NamedCurves.nistP256);
        public string Kid { get; }

        public TestKey(string kid) => Kid = kid;

        public JwksKey Entry
        {
            get
            {
                var p = Key.ExportParameters(false);
                return new JwksKey(Kid, Base64Url.Encode(p.Q.X), Base64Url.Encode(p.Q.Y), "ES256", "sig");
            }
        }

        public PublicJwk Public => new(Entry.X, Entry.Y);

        /// <summary>Signs raw header and payload JSON text (so a test can write any bytes).</summary>
        public string SignRaw(string headerJson, string payloadJson) => SignBytes(Encoding.UTF8.GetBytes(headerJson), Encoding.UTF8.GetBytes(payloadJson));

        public string SignBytes(byte[] header, byte[] payload)
        {
            var input = $"{Base64Url.Encode(header)}.{Base64Url.Encode(payload)}";
            var sig = Key.SignData(Encoding.ASCII.GetBytes(input), HashAlgorithmName.SHA256, DSASignatureFormat.IeeeP1363FixedFieldConcatenation);
            return $"{input}.{Base64Url.Encode(sig)}";
        }

        public string Header => $$"""{"alg":"ES256","typ":"cvp-lease+jwt","kid":"{{Kid}}"}""";

        public void Dispose() => Key.Dispose();
    }

    private static string Payload(string jkt, string issued = "1797721200", string renewAfter = "1797807600", string expires = "1800313200") =>
        $$"""{"iss":"{{Issuer}}","lid":"l_1","org":"o_1","machine":"m_1","product":"pro","jkt":"{{jkt}}","issued":{{issued}},"renew_after":{{renewAfter}},"expires":{{expires}},"kind":"venue","tier":"trial"}""";

    private static TokenErrorReason Reason(Action a) => Assert.Throws<TokenException>(a).Reason;

    [Fact]
    public void Thumbprint_matches_rfc7638_vector()
    {
        var t = LeaseFixture.Root.GetProperty("thumbprint");
        var jwk = new PublicJwk(t.GetProperty("x").GetString()!, t.GetProperty("y").GetString()!);
        Assert.Equal(t.GetProperty("jkt").GetString(), JwkThumbprint.Of(jwk));
    }

    [Fact]
    public void Merge_keeps_conflicting_kid_twice_so_it_is_unknown()
    {
        using var a = new TestKey("k1");
        using var b = new TestKey("k1");
        using var me = new TestKey("me");
        var jkt = JwkThumbprint.Of(me.Public);
        var jws = a.SignRaw(a.Header, Payload(jkt));

        var bundled = new Jwks([a.Entry]);
        Assert.Equal("trial", LeaseVerifier.Verify(jws, bundled, Issuer, Now, jkt).Tier);

        // The same key cached again collapses to one entry and still verifies.
        var same = Jwks.Merge(bundled, new Jwks([a.Entry]));
        Assert.Single(same.Keys);
        Assert.Equal("trial", LeaseVerifier.Verify(jws, same, Issuer, Now, jkt).Tier);

        // A cached key under the same kid with another point: ambiguous, never resolved by order.
        var conflicting = Jwks.Merge(bundled, new Jwks([b.Entry]));
        Assert.Equal(2, conflicting.Keys.Count);
        Assert.Equal(TokenErrorReason.UnknownKid, Reason(() => LeaseVerifier.Verify(jws, conflicting, Issuer, Now, jkt)));

        Assert.Equal(bundled.Keys, Jwks.Merge(bundled, null).Keys);

        // Same kid and point, differing only in alg/use: one key, not an ambiguous kid (review M1).
        var relabelled = Jwks.Merge(bundled, new Jwks([a.Entry with { Alg = null, Use = null }]));
        Assert.Single(relabelled.Keys);
        Assert.Equal("trial", LeaseVerifier.Verify(jws, relabelled, Issuer, Now, jkt).Tier);
    }

    [Fact]
    public void Bundled_jwks_parses_and_has_a_key()
    {
        var jwks = Jwks.Bundled();
        Assert.NotEmpty(jwks.Keys);
        Assert.Contains(jwks.Keys, k => k.Kid == "2026-12-e8d7" && k.Alg == "ES256" && k.Use == "sig");
        Assert.All(jwks.Keys, k =>
        {
            Assert.Equal(32, Base64Url.Decode(k.X)!.Length);
            Assert.Equal(32, Base64Url.Decode(k.Y)!.Length);
        });
    }

    [Fact]
    public void Wire_names_match_the_platform()
    {
        Assert.Equal(
            ["malformed", "bad-alg", "wrong-type", "unknown-kid", "bad-signature", "expired", "iat-in-future", "bad-iss", "bad-claims", "wrong-machine"],
            Enum.GetValues<TokenErrorReason>().Select(r => r.Wire()));
    }

    [Theory]
    [InlineData("", new byte[0])]
    [InlineData("AA", new byte[] { 0 })]
    [InlineData("AAE", new byte[] { 0, 1 })]
    [InlineData("_-8", new byte[] { 0xff, 0xef })]
    public void Base64url_round_trips(string text, byte[] bytes)
    {
        Assert.Equal(bytes, Base64Url.Decode(text));
        Assert.Equal(text, Base64Url.Encode(bytes));
    }

    [Theory]
    [InlineData("AB")]      // unused trailing bits set: non-canonical (ruling: strict, as jwk.ts)
    [InlineData("AAF")]     // ditto, two-byte tail
    [InlineData("AA==")]    // padding
    [InlineData("A")]       // impossible length
    [InlineData("A+/A")]    // standard alphabet
    [InlineData("AA AA")]   // whitespace
    public void Base64url_refuses_non_canonical(string text) => Assert.Null(Base64Url.Decode(text));

    [Fact]
    public void Duplicate_json_members_are_malformed()
    {
        // Ruling: JSON.parse keeps the last duplicate; the port refuses the token instead.
        using var k = new TestKey("k1");
        using var me = new TestKey("me");
        var jkt = JwkThumbprint.Of(me.Public);
        var jwks = new Jwks([k.Entry]);
        var dupHeader = $$"""{"alg":"ES256","typ":"cvp-lease+jwt","kid":"k1","kid":"k1"}""";
        Assert.Equal(TokenErrorReason.Malformed, Reason(() => LeaseVerifier.Verify(k.SignRaw(dupHeader, Payload(jkt)), jwks, Issuer, Now, jkt)));
        var dupPayload = Payload(jkt).Replace("\"tier\":\"trial\"", "\"tier\":\"gold\",\"tier\":\"trial\"");
        Assert.Equal(TokenErrorReason.Malformed, Reason(() => LeaseVerifier.Verify(k.SignRaw(k.Header, dupPayload), jwks, Issuer, Now, jkt)));
    }

    [Fact]
    public void Byte_order_mark_and_bad_utf8_are_malformed()
    {
        // Ruling: TextDecoder drops a leading BOM; the port refuses it. Invalid UTF-8 fails in both.
        using var k = new TestKey("k1");
        using var me = new TestKey("me");
        var jkt = JwkThumbprint.Of(me.Public);
        var jwks = new Jwks([k.Entry]);
        var payload = Encoding.UTF8.GetBytes(Payload(jkt));
        byte[] bom = [0xEF, 0xBB, 0xBF, .. payload];
        Assert.Equal(TokenErrorReason.Malformed, Reason(() => LeaseVerifier.Verify(k.SignBytes(Encoding.UTF8.GetBytes(k.Header), bom), jwks, Issuer, Now, jkt)));
        byte[] bad = [.. payload[..^1], 0xC3, (byte)'}'];
        Assert.Equal(TokenErrorReason.Malformed, Reason(() => LeaseVerifier.Verify(k.SignBytes(Encoding.UTF8.GetBytes(k.Header), bad), jwks, Issuer, Now, jkt)));
    }

    [Theory]
    [InlineData("1797721200.0")]   // ruling: JSON.parse reads an integer; the port wants an integer literal
    [InlineData("1.7977212e9")]
    [InlineData("9007199254740992")]
    [InlineData("-1")]
    [InlineData("\"1797721200\"")]
    public void Seconds_must_be_safe_integer_literals(string issued)
    {
        using var k = new TestKey("k1");
        using var me = new TestKey("me");
        var jkt = JwkThumbprint.Of(me.Public);
        var jws = k.SignRaw(k.Header, Payload(jkt, issued: issued));
        Assert.Equal(TokenErrorReason.BadClaims, Reason(() => LeaseVerifier.Verify(jws, new Jwks([k.Entry]), Issuer, Now, jkt)));
    }

    [Fact]
    public void Unusable_jwks_entries_are_unknown_kid()
    {
        using var k = new TestKey("k1");
        using var me = new TestKey("me");
        var jkt = JwkThumbprint.Of(me.Public);
        var jws = k.SignRaw(k.Header, Payload(jkt));
        var e = k.Entry;
        Assert.Equal(TokenErrorReason.UnknownKid, Reason(() => LeaseVerifier.Verify(jws, new Jwks([e with { Alg = "ES384" }]), Issuer, Now, jkt)));
        Assert.Equal(TokenErrorReason.UnknownKid, Reason(() => LeaseVerifier.Verify(jws, new Jwks([e with { Use = "enc" }]), Issuer, Now, jkt)));
        Assert.Equal("trial", LeaseVerifier.Verify(jws, new Jwks([e with { Alg = null, Use = null }]), Issuer, Now, jkt).Tier);
        // A point that is not on the curve: import fails, so the kid is not usable.
        var offCurve = Base64Url.Encode(new byte[32].Select((_, i) => (byte)(i + 1)).ToArray());
        Assert.Equal(TokenErrorReason.UnknownKid, Reason(() => LeaseVerifier.Verify(jws, new Jwks([e with { Y = offCurve }]), Issuer, Now, jkt)));

        // Parsed from JSON: a private half, another curve or kty, or a bad coordinate keeps the kid
        // listed but unusable (so a duplicate stays ambiguous), as p256PublicJwk does.
        foreach (var bad in new[]
        {
            $$"""{"keys":[{"kty":"EC","crv":"P-256","x":"{{e.X}}","y":"{{e.Y}}","d":"{{e.X}}","kid":"k1"}]}""",
            $$"""{"keys":[{"kty":"EC","crv":"P-384","x":"{{e.X}}","y":"{{e.Y}}","kid":"k1"}]}""",
            $$"""{"keys":[{"kty":"RSA","crv":"P-256","x":"{{e.X}}","y":"{{e.Y}}","kid":"k1"}]}""",
            $$"""{"keys":[{"kty":"EC","crv":"P-256","x":"{{e.X}}=","y":"{{e.Y}}","kid":"k1"}]}""",
            $$"""{"keys":[{"kty":"EC","crv":"P-256","x":"{{e.X}}","y":"{{e.Y}}","kid":"k1","alg":7}]}""",
            $$"""{"keys":[{"kty":"EC","crv":"P-256","x":"{{e.X}}","y":"{{e.Y}}","kid":"k1"},{"kty":"RSA","kid":"k1"}]}""",
        })
        {
            Assert.Equal(TokenErrorReason.UnknownKid, Reason(() => LeaseVerifier.Verify(jws, Jwks.Parse(bad), Issuer, Now, jkt)));
        }
        var good = Jwks.Parse($$"""{"keys":[{"kty":"EC","crv":"P-256","x":"{{e.X}}","y":"{{e.Y}}","kid":"k1"},{"kty":"RSA","kid":"other"},null,{"kid":5}]}""");
        Assert.Equal("trial", LeaseVerifier.Verify(jws, good, Issuer, Now, jkt).Tier);
    }

    [Fact]
    public void Jwks_parse_refuses_a_document_without_keys()
    {
        Assert.Throws<FormatException>(() => Jwks.Parse("{}"));
        Assert.Throws<FormatException>(() => Jwks.Parse("""{"keys":{}}"""));
        Assert.Throws<FormatException>(() => Jwks.Parse("not json"));
    }

    [Fact]
    public void Lone_surrogate_member_names_stay_inside_the_contract()
    {
        // Review F1: System.Text.Json validates an escaped lone surrogate only when the name is
        // read, as InvalidOperationException. Ruling: malformed (JWS) and FormatException (JWKS).
        using var k = new TestKey("k1");
        using var me = new TestKey("me");
        var jkt = JwkThumbprint.Of(me.Public);
        var jwks = new Jwks([k.Entry]);
        const string loneHigh = @"\ud800";   // the six characters of the JSON escape
        var badHeader = $$"""{"alg":"ES256","typ":"cvp-lease+jwt","kid":"k1","{{loneHigh}}":1}""";
        Assert.Equal(TokenErrorReason.Malformed, Reason(() => LeaseVerifier.Verify(k.SignRaw(badHeader, Payload(jkt)), jwks, Issuer, Now, jkt)));
        var badPayload = Payload(jkt).Replace("\"tier\":", $"\"{loneHigh}\":1,\"tier\":");
        Assert.Contains(loneHigh, badPayload);
        Assert.Equal(TokenErrorReason.Malformed, Reason(() => LeaseVerifier.Verify(k.SignRaw(k.Header, badPayload), jwks, Issuer, Now, jkt)));
        Assert.Equal(TokenErrorReason.Malformed, Reason(() => PlatformJws.Verify(k.SignRaw(k.Header, "{\"" + @"\udc00" + "x\":1}"), jwks, "cvp-lease+jwt")));
        var e = k.Entry;
        Assert.Throws<FormatException>(() => Jwks.Parse($$"""{"keys":[{"kty":"EC","crv":"P-256","x":"{{e.X}}","y":"{{e.Y}}","kid":"k1","{{loneHigh}}":1}]}"""));
        Assert.Throws<FormatException>(() => Jwks.Parse($$"""{"{{loneHigh}}":1,"keys":[]}"""));
    }

    [Fact]
    public void Over_long_token_is_malformed()
    {
        var jws = $"{new string('a', 4000)}.{new string('b', 4000)}.{new string('c', 190)}";
        Assert.Equal(8192, jws.Length);
        Assert.Equal(TokenErrorReason.Malformed, Reason(() => PlatformJws.Verify(jws + "c", new Jwks([]), "cvp-lease+jwt")));
        // At exactly the limit the shape passes and the header decode is what fails.
        Assert.Equal(TokenErrorReason.Malformed, Reason(() => PlatformJws.Verify(jws, new Jwks([]), "cvp-lease+jwt")));
    }

    [Fact]
    public void Platform_jws_returns_the_payload_members()
    {
        using var k = new TestKey("k1");
        var payload = PlatformJws.Verify(k.SignRaw(k.Header, """{"a":1,"b":"x"}"""), new Jwks([k.Entry]), "cvp-lease+jwt");
        Assert.Equal(1, payload["a"].GetInt32());
        Assert.Equal("x", payload["b"].GetString());
        Assert.Equal(TokenErrorReason.Malformed, Reason(() => PlatformJws.Verify(k.SignRaw(k.Header, "[1]"), new Jwks([k.Entry]), "cvp-lease+jwt")));
    }
}
