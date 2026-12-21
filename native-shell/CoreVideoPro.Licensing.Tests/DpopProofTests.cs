using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using CoreVideoPro.Licensing;
using Xunit;

namespace CoreVideoPro.Licensing.Tests;

public sealed class DpopProofTests
{
    private static readonly DateTimeOffset Local = DateTimeOffset.FromUnixTimeSeconds(1_797_724_800);

    private static (JsonElement Header, JsonElement Claims, byte[] Input, byte[] Sig) Split(string jwt)
    {
        var parts = jwt.Split('.');
        Assert.Equal(3, parts.Length);
        var header = JsonDocument.Parse(Base64Url.Decode(parts[0])!).RootElement.Clone();
        var claims = JsonDocument.Parse(Base64Url.Decode(parts[1])!).RootElement.Clone();
        return (header, claims, Encoding.ASCII.GetBytes(parts[0] + "." + parts[1]), Base64Url.Decode(parts[2])!);
    }

    private static string[] Names(JsonElement e) => e.EnumerateObject().Select(p => p.Name).ToArray();

    [Fact]
    public void Dpop_header_and_claims_exactly()
    {
        var key = new InMemoryMachineKeyStore().Create();
        var proofs = new DpopProofs(new PlatformClock(() => Local));

        var jwt = proofs.Create(key, "POST", "https://manage.corevideo.io/api/machine/token?x=1#frag", accessToken: null);
        var (header, claims, input, sig) = Split(jwt);

        Assert.Equal(["typ", "alg", "jwk"], Names(header));
        Assert.Equal("dpop+jwt", header.GetProperty("typ").GetString());
        Assert.Equal("ES256", header.GetProperty("alg").GetString());
        var jwk = header.GetProperty("jwk");
        Assert.Equal(["kty", "crv", "x", "y"], Names(jwk));
        Assert.Equal("EC", jwk.GetProperty("kty").GetString());
        Assert.Equal("P-256", jwk.GetProperty("crv").GetString());
        Assert.Equal(key.PublicJwk, new PublicJwk(jwk.GetProperty("x").GetString()!, jwk.GetProperty("y").GetString()!));

        Assert.Equal(["jti", "htm", "htu", "iat"], Names(claims));
        var jti = claims.GetProperty("jti").GetString()!;
        Assert.Equal(22, jti.Length);
        Assert.Equal(16, Base64Url.Decode(jti)!.Length);
        Assert.Equal("POST", claims.GetProperty("htm").GetString());
        Assert.Equal("https://manage.corevideo.io/api/machine/token", claims.GetProperty("htu").GetString());
        Assert.Equal(JsonValueKind.Number, claims.GetProperty("iat").ValueKind);
        Assert.Equal(Local.ToUnixTimeSeconds(), claims.GetProperty("iat").GetInt64());

        Assert.Equal(64, sig.Length);
        using var verify = P256.ImportVerify(key.PublicJwk.X, key.PublicJwk.Y);
        Assert.True(verify.VerifyData(input, sig, HashAlgorithmName.SHA256, DSASignatureFormat.IeeeP1363FixedFieldConcatenation));

        // A fresh jti every proof.
        var again = Split(proofs.Create(key, "POST", "https://manage.corevideo.io/api/machine/token", null)).Claims;
        Assert.NotEqual(jti, again.GetProperty("jti").GetString());

        // With an access token, ath follows iat and nothing else changes.
        var withToken = Split(proofs.Create(key, "GET", "https://manage.corevideo.io/api/machine/me", "at-123")).Claims;
        Assert.Equal(["jti", "htm", "htu", "iat", "ath"], Names(withToken));
    }

    [Fact]
    public void Dpop_ath_is_sha256_of_token()
    {
        var key = new InMemoryMachineKeyStore().Create();
        var proofs = new DpopProofs(new PlatformClock(() => Local));
        const string token = "eyJhbGciOiJFUzI1NiJ9.e30.c2lnbmF0dXJl";
        var claims = Split(proofs.Create(key, "GET", "https://manage.corevideo.io/api/machine/me", token)).Claims;
        Assert.Equal(Base64Url.Encode(SHA256.HashData(Encoding.ASCII.GetBytes(token))), claims.GetProperty("ath").GetString());
    }

    [Fact]
    public void Dpop_iat_uses_server_offset_after_ObserveServerDate()
    {
        var now = Local;
        var clock = new PlatformClock(() => now);
        var proofs = new DpopProofs(clock);
        var key = new InMemoryMachineKeyStore().Create();

        // Within 30 s: no correction.
        Assert.False(clock.ObserveServerDate(now.AddSeconds(30)));
        Assert.Equal(0, clock.OffsetS);

        Assert.True(clock.ObserveServerDate(now.AddSeconds(600)));
        Assert.Equal(600, clock.OffsetS);
        var iat = Split(proofs.Create(key, "POST", "https://manage.corevideo.io/api/machine/token", null)).Claims.GetProperty("iat").GetInt64();
        Assert.Equal(now.ToUnixTimeSeconds() + 600, iat);

        // A Date that agrees with the corrected clock (whole-second jitter) changes nothing.
        Assert.False(clock.ObserveServerDate(now.AddSeconds(601)));
        Assert.Equal(600, clock.OffsetS);

        // Local time moves on; the offset rides along.
        now = now.AddSeconds(10);
        Assert.Equal(now.AddSeconds(600), clock.Now);

        // The machine clock is fixed: the offset returns to zero.
        Assert.True(clock.ObserveServerDate(now));
        Assert.Equal(0, clock.OffsetS);
        Assert.Equal(now, clock.Now);
    }

    // Fix round 1 (M-1): an absurd Date can never make the clock throw; proofs are still produced.
    [Fact]
    public void Absurd_server_date_never_wedges_proofs()
    {
        var now = Local;
        var clock = new PlatformClock(() => now);
        var proofs = new DpopProofs(clock);
        var key = new InMemoryMachineKeyStore().Create();

        Assert.True(clock.ObserveServerDate(DateTimeOffset.MaxValue));
        Assert.Equal(PlatformClock.MaxOffsetS, clock.OffsetS);
        now = now.AddSeconds(1);
        var iat = Split(proofs.Create(key, "POST", "https://manage.corevideo.io/api/machine/token", null)).Claims.GetProperty("iat").GetInt64();
        Assert.Equal(now.ToUnixTimeSeconds() + PlatformClock.MaxOffsetS, iat);

        Assert.True(clock.ObserveServerDate(DateTimeOffset.MinValue));
        Assert.Equal(-PlatformClock.MaxOffsetS, clock.OffsetS);
        _ = proofs.Create(key, "POST", "https://manage.corevideo.io/api/machine/token", null);

        // The next real Date heals it.
        Assert.True(clock.ObserveServerDate(now));
        Assert.Equal(0, clock.OffsetS);
    }

    [Theory]
    [InlineData("")]
    [InlineData("not a url")]
    [InlineData("/api/machine/token")]
    [InlineData("https://user:pw@manage.corevideo.io/api/machine/token")]
    public void Dpop_refuses_an_htu_that_is_not_an_absolute_url(string htu)
    {
        var proofs = new DpopProofs(new PlatformClock(() => Local));
        var key = new InMemoryMachineKeyStore().Create();
        Assert.Throws<ArgumentException>(() => proofs.Create(key, "POST", htu, null));
    }
}
