using System.Security.Cryptography;
using System.Text;
using CoreVideoPro.Licensing;
using Xunit;

namespace CoreVideoPro.Licensing.Tests;

/// <summary>
/// A stand-in for DpapiSecretProtector: <c>"dpapi:" + base64(nonce | tag | AES-GCM ciphertext)</c> under a fixed test key, so a
/// tampered blob fails to decrypt with a <see cref="CryptographicException"/> exactly as a DPAPI blob from another user does.
/// </summary>
internal static class FakeDpapi
{
    private static readonly byte[] Key = SHA256.HashData(Encoding.UTF8.GetBytes("account-store-tests"));

    public static string Protect(string plain)
    {
        var data = Encoding.UTF8.GetBytes(plain);
        var nonce = RandomNumberGenerator.GetBytes(12);
        var tag = new byte[16];
        var ct = new byte[data.Length];
        using (var gcm = new AesGcm(Key, 16)) gcm.Encrypt(nonce, data, ct, tag);
        return "dpapi:" + Convert.ToBase64String([.. nonce, .. tag, .. ct]);
    }

    public static string Unprotect(string stored)
    {
        if (!stored.StartsWith("dpapi:", StringComparison.Ordinal)) return stored; // DpapiSecretProtector's plaintext pass-through
        var blob = Convert.FromBase64String(stored["dpapi:".Length..]);
        if (blob.Length < 28) throw new CryptographicException("blob too short");
        var plain = new byte[blob.Length - 28];
        using (var gcm = new AesGcm(Key, 16)) gcm.Decrypt(blob[..12], blob[28..], blob[12..28], plain);
        return Encoding.UTF8.GetString(plain);
    }
}

public sealed class AccountStoreTests : IDisposable
{
    private const string Credential = "cvr_SECRETsecretSECRETsecretSECRETsecretSECRE";
    private readonly string _dir = Path.Combine(Path.GetTempPath(), "CoreVideoPro-tests", $"account-{Guid.NewGuid():N}");

    public void Dispose()
    {
        try { Directory.Delete(_dir, recursive: true); } catch (IOException) { } catch (UnauthorizedAccessException) { }
    }

    private AccountStore NewStore() => new(_dir, FakeDpapi.Protect, FakeDpapi.Unprotect);

    private static AccountState Sample(AccountStore store) => store.WithRefresh(
        new AccountState(
            V: 1,
            Origin: "https://manage.corevideo.io",
            Issuer: "https://manage.corevideo.io",
            MachineId: "mch_1",
            Org: new AccountOrg("org_1", "Studio One"),
            Show: new AccountShow("shw_1", "Office Hours", "office-hours"),
            Kind: "venue",
            Product: "pro",
            KeyName: "CoreVideoPro-machine-0123456789abcdef0123456789abcdef",
            SignedInBy: "device",
            Lease: "aaa.bbb.ccc",
            Refresh: null,
            RefreshInFlight: null),
        Credential);

    private string AccountFile => Path.Combine(_dir, "account.json");

    [Fact]
    public void Saved_account_round_trips()
    {
        var store = NewStore();
        using var _ = store.AcquireLock();
        var state = Sample(store) with { RefreshInFlight = new RefreshInFlight(DateTimeOffset.FromUnixTimeMilliseconds(1_797_724_800_123), RetryUsed: false) };
        store.Save(state);

        var load = NewStore().Load();
        Assert.Null(load.Unreadable);
        Assert.Equal(state, load.State);
        Assert.Equal(Credential, store.ReadRefresh(load.State!));

        var text = File.ReadAllText(AccountFile);
        foreach (var member in new[] { "\"v\"", "\"origin\"", "\"issuer\"", "\"machine_id\"", "\"org\"", "\"show\"", "\"kind\"", "\"product\"", "\"key_name\"", "\"signed_in_by\"", "\"lease\"", "\"refresh\"", "\"refresh_in_flight\"", "\"sent_at\"", "\"retry_used\"", "\"slug\"" })
            Assert.Contains(member, text);
    }

    [Fact]
    public void No_account_file_is_no_account_and_not_unreadable()
    {
        var load = NewStore().Load();
        Assert.Null(load.State);
        Assert.Null(load.Unreadable);
    }

    [Fact]
    public void Second_process_cannot_take_the_account_lock()
    {
        var first = NewStore();
        var second = NewStore();
        var held = first.AcquireLock();
        Assert.Throws<AccountLockedException>(() => second.AcquireLock());
        // Without the lock the second store can write nothing.
        Assert.Throws<AccountLockedException>(() => second.Save(Sample(second)));
        Assert.Throws<AccountLockedException>(() => second.Clear());
        Assert.Throws<AccountLockedException>(() => second.SaveJwksCache(new Jwks([]), FakePlatform.Origin));
        held.Dispose();
        using var now = second.AcquireLock();
        second.Save(Sample(second));
    }

    [Fact]
    public void Refresh_is_stored_dpapi_prefixed_never_plain()
    {
        var store = NewStore();
        using var _ = store.AcquireLock();
        store.Save(Sample(store));
        var text = File.ReadAllText(AccountFile);
        Assert.Contains("\"refresh\": \"dpapi:", text);
        Assert.DoesNotContain(Credential, text);
        Assert.DoesNotContain("SECRET", text);
    }

    [Fact]
    public void A_protector_that_returns_plaintext_is_refused()
    {
        var store = new AccountStore(_dir, s => s, s => s);
        var state = Sample(NewStore());
        Assert.Throws<InvalidOperationException>(() => store.WithRefresh(state, Credential));
    }

    [Fact]
    public void Unreadable_refresh_blob_reads_as_signed_out_with_reason()
    {
        var store = NewStore();
        using (store.AcquireLock()) store.Save(Sample(store));

        // Copied from another PC or Windows user: the blob will not decrypt.
        var other = new AccountStore(_dir, FakeDpapi.Protect, _ => throw new CryptographicException("Key not valid for use in specified state."));
        var load = other.Load();
        Assert.Null(load.State);
        Assert.NotNull(load.Unreadable);
        Assert.DoesNotContain("dpapi:", load.Unreadable);
        using (other.AcquireLock()) Assert.Null(other.ReadRefresh(Sample(store)));

        // A plaintext refresh (a hand-edited file) is not taken through DPAPI's legacy pass-through.
        var saved = NewStore().Load().State!;
        var plain = File.ReadAllText(AccountFile).Replace(saved.Refresh!, Credential);
        Assert.Contains(Credential, plain);
        File.WriteAllText(AccountFile, plain);
        var plainLoad = NewStore().Load();
        Assert.Null(plainLoad.State);
        Assert.NotNull(plainLoad.Unreadable);
        Assert.DoesNotContain(Credential, plainLoad.Unreadable);
        var reader = NewStore();
        using (reader.AcquireLock()) Assert.Null(reader.ReadRefresh(Sample(store) with { Refresh = Credential }));
    }

    [Fact]
    public void Dropped_refresh_is_a_readable_account_without_a_credential()
    {
        var store = NewStore();
        using var _ = store.AcquireLock();
        store.Save(store.WithRefresh(Sample(store), null));
        var load = NewStore().Load();
        Assert.Null(load.Unreadable);
        Assert.Null(load.State!.Refresh);
        Assert.Null(store.ReadRefresh(load.State));
    }

    [Theory]
    [InlineData(10)]
    [InlineData(100)]
    [InlineData(-1)]
    public void Truncated_account_json_is_unreadable_not_a_crash(int keep)
    {
        var store = NewStore();
        using (store.AcquireLock()) store.Save(Sample(store));
        var text = File.ReadAllText(AccountFile);
        File.WriteAllText(AccountFile, keep < 0 ? "" : text[..keep]);
        var load = NewStore().Load();
        Assert.Null(load.State);
        Assert.False(string.IsNullOrWhiteSpace(load.Unreadable));
    }

    [Theory]
    [InlineData("{}")]
    [InlineData("[]")]
    [InlineData("null")]
    [InlineData("{\"v\":2}")]
    public void Wrong_shape_account_json_is_unreadable(string json)
    {
        Directory.CreateDirectory(_dir);
        File.WriteAllText(AccountFile, json);
        var load = NewStore().Load();
        Assert.Null(load.State);
        Assert.NotNull(load.Unreadable);
    }

    [Fact]
    public void Save_is_atomic_under_a_failing_replace()
    {
        var store = NewStore();
        using var _ = store.AcquireLock();
        var original = Sample(store);
        store.Save(original);
        var before = File.ReadAllText(AccountFile);

        store.ReplaceFile = (_, _) => throw new IOException("disk went away mid-replace");
        Assert.Throws<IOException>(() => store.Save(original with { MachineId = "mch_2" }));

        Assert.Equal(before, File.ReadAllText(AccountFile));
        Assert.Equal(original, NewStore().Load().State);
        Assert.Equal(["account.json"], Directory.GetFiles(_dir).Select(f => Path.GetFileName(f)!).Where(n => n != ".lock").ToArray());
    }

    [Fact]
    public void A_file_that_cannot_be_read_is_marked_read_failed_and_a_damaged_one_is_not()
    {
        // Landing L3 M-1: a sharing violation (the initialiser's File.Replace) is a read that may succeed a moment later; a damaged
        // file never will.
        var store = NewStore();
        using (store.AcquireLock()) store.Save(Sample(store));

        store.ReadAccountText = _ => throw new IOException("sharing violation");
        var locked = store.Load();
        Assert.Null(locked.State);
        Assert.Equal("account.json could not be read", locked.Unreadable);
        Assert.True(locked.ReadFailed);

        store.ReadAccountText = _ => "{ not json";
        var damaged = store.Load();
        Assert.NotNull(damaged.Unreadable);
        Assert.False(damaged.ReadFailed);

        store.ReadAccountText = File.ReadAllText;
        Assert.False(store.Load().ReadFailed);
    }

    [Fact]
    public void Clear_removes_the_account_and_the_jwks_cache()
    {
        var store = NewStore();
        using var _ = store.AcquireLock();
        store.Save(Sample(store));
        store.SaveJwksCache(Jwks.Bundled(), FakePlatform.Origin);
        store.Clear();
        Assert.Null(store.Load().State);
        Assert.Null(store.LoadJwksCache(FakePlatform.Origin));
        store.Clear(); // nothing there: no throw
    }

    [Fact]
    public void Jwks_cache_round_trips_through_the_protector_and_never_holds_key_coordinates_in_plain()
    {
        var store = NewStore();
        using var _ = store.AcquireLock();
        using var ec = ECDsa.Create(ECCurve.NamedCurves.nistP256);
        var q = ec.ExportParameters(false).Q;
        var x = Base64Url.Encode(q.X);
        var y = Base64Url.Encode(q.Y);
        var jwks = new Jwks([new JwksKey("k-2026", x, y, "ES256", "sig"), new JwksKey("k-bad", "", "", null, null)]);

        store.SaveJwksCache(jwks, FakePlatform.Origin);

        var text = File.ReadAllText(Path.Combine(_dir, "jwks-cache.json"));
        Assert.StartsWith("dpapi:", text);
        Assert.DoesNotContain(x, text);
        Assert.DoesNotContain(y, text);
        Assert.DoesNotContain("k-2026", text);

        var loaded = NewStore().LoadJwksCache(FakePlatform.Origin);
        Assert.NotNull(loaded);
        Assert.Equal(jwks.Keys, loaded!.Keys);
    }

    [Fact]
    public void Jwks_cache_belongs_to_the_origin_that_served_it()
    {
        // L1 landing fix C1: setting or clearing the platform override never leaves a foreign signing key trusted.
        const string Production = "https://manage.corevideo.io";
        const string Override = "https://lic.example";
        var store = NewStore();
        using var _ = store.AcquireLock();
        var path = Path.Combine(_dir, "jwks-cache.json");

        store.SaveJwksCache(Jwks.Bundled(), Override); // served by the override
        Assert.Null(store.LoadJwksCache(Production)); // override cleared: not trusted
        Assert.NotNull(store.LoadJwksCache(Override));

        store.SaveJwksCache(Jwks.Bundled(), Production); // served by production
        Assert.Null(store.LoadJwksCache(Override)); // override set: production's cache is not this origin's either
        Assert.NotNull(store.LoadJwksCache(Production));
        Assert.Null(store.LoadJwksCache(Production + "/")); // exact origin only
        Assert.Null(store.LoadJwksCache(""));

        // A protected cache that names no origin (written before this rule, or planted) is ignored.
        File.WriteAllText(path, FakeDpapi.Protect("""{"keys":[]}"""));
        Assert.Null(store.LoadJwksCache(Production));
        File.WriteAllText(path, FakeDpapi.Protect("""{"origin":null,"keys":[]}"""));
        Assert.Null(store.LoadJwksCache(Production));
    }

    [Fact]
    public void Tampered_or_plain_jwks_cache_reads_as_no_cache()
    {
        var store = NewStore();
        using var _ = store.AcquireLock();
        var path = Path.Combine(_dir, "jwks-cache.json");
        Assert.Null(store.LoadJwksCache(FakePlatform.Origin)); // none yet

        store.SaveJwksCache(Jwks.Bundled(), FakePlatform.Origin);
        var blob = File.ReadAllText(path);

        // One flipped ciphertext character: will not decrypt.
        var i = blob.Length - 3;
        File.WriteAllText(path, blob[..i] + (blob[i] == 'A' ? 'B' : 'A') + blob[(i + 1)..]);
        Assert.Null(store.LoadJwksCache(FakePlatform.Origin));

        // A planted plain JWKS (someone writes their own key into the folder) is never trusted.
        File.WriteAllText(path, """{"keys":[{"kty":"EC","crv":"P-256","kid":"evil","x":"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA","y":"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"}]}""");
        Assert.Null(store.LoadJwksCache(FakePlatform.Origin));

        // Decrypts but is not a JWKS; a protector that throws something else; an empty file.
        File.WriteAllText(path, FakeDpapi.Protect("not json"));
        Assert.Null(store.LoadJwksCache(FakePlatform.Origin));
        Assert.Null(new AccountStore(_dir, FakeDpapi.Protect, _ => throw new FormatException("bad base64")).LoadJwksCache(FakePlatform.Origin));
        File.WriteAllText(path, "");
        Assert.Null(store.LoadJwksCache(FakePlatform.Origin));
    }

    // Fix round 1 (I-1): the credential is only ever in the hands of the process that may spend it.
    [Fact]
    public void Refresh_is_readable_only_under_the_lock()
    {
        var owner = NewStore();
        using var held = owner.AcquireLock();
        owner.Save(Sample(owner));
        var state = owner.Load().State!;
        Assert.Equal(Credential, owner.ReadRefresh(state));

        var second = NewStore();
        var e = Assert.Throws<AccountLockedException>(() => second.ReadRefresh(state));
        Assert.DoesNotContain(Credential, e.ToString());
        // Load stays a lock-free read and still says whether the credential decrypts, without handing it out.
        Assert.Null(second.Load().Unreadable);
    }

    // Fix round 1 (M-2): a folder that cannot be used is not reported as another process, and no path rides the exception.
    [Fact]
    public void Unusable_lock_file_is_not_reported_as_another_process()
    {
        Directory.CreateDirectory(Path.Combine(_dir, ".lock")); // .lock planted as a folder
        var e = Assert.Throws<InvalidOperationException>(() => NewStore().AcquireLock());
        Assert.DoesNotContain(_dir, e.ToString());

        Directory.Delete(Path.Combine(_dir, ".lock"));
        using var held = NewStore().AcquireLock();
        var locked = Assert.Throws<AccountLockedException>(() => NewStore().AcquireLock());
        Assert.Null(locked.InnerException);
        Assert.DoesNotContain(_dir, locked.ToString());
    }

    // Fix round 1 (M-4): DpapiSecretProtector.Protect returns a dpapi:-prefixed input unchanged, so such a value must never reach it.
    [Fact]
    public void A_refresh_that_already_looks_protected_is_refused()
    {
        var store = NewStore();
        var e = Assert.Throws<ArgumentException>(() => store.WithRefresh(Sample(store), "dpapi:cvr_plain"));
        Assert.DoesNotContain("cvr_plain", e.Message);
        var idempotent = new AccountStore(_dir, s => s.StartsWith("dpapi:") ? s : FakeDpapi.Protect(s), FakeDpapi.Unprotect);
        Assert.Throws<ArgumentException>(() => idempotent.WithRefresh(Sample(store), "dpapi:x"));
    }

    // Fix round 1 (M-5): an oversized account.json is unreadable, never read into memory.
    [Fact]
    public void Oversized_account_json_is_unreadable()
    {
        Directory.CreateDirectory(_dir);
        File.WriteAllText(AccountFile, "{\"v\":1,\"pad\":\"" + new string('x', 70 * 1024) + "\"}");
        var load = NewStore().Load();
        Assert.Null(load.State);
        Assert.NotNull(load.Unreadable);
    }

    [Fact]
    public void Secrets_never_reach_ToString_or_messages()
    {
        var store = NewStore();
        var state = Sample(store);
        var text = state.ToString();
        Assert.DoesNotContain(state.Refresh!, text);
        Assert.DoesNotContain("dpapi:", text);
        Assert.Contains("mch_1", text);

        // Even a plaintext value in the record (never stored that way) is redacted.
        Assert.DoesNotContain(Credential, (state with { Refresh = Credential }).ToString());

        using var held = store.AcquireLock();
        var e = Assert.Throws<AccountLockedException>(() => NewStore().AcquireLock());
        Assert.DoesNotContain(Credential, e.Message);
    }
}
