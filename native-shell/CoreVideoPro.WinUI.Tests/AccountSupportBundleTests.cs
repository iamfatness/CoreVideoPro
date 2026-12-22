using System.IO.Compression;
using System.Security.Cryptography;
using CoreVideoPro.Licensing;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>
/// The account folder with the app's real protector (Task 5 carry 1: Task 2 proved the store against an AES-GCM stand-in only), and
/// the secrets-at-rest rule in docs/reference/secrets-and-oauth.md: no support bundle carries the account folder, a refresh
/// credential, a DPAPI blob or a sign-in code.
/// </summary>
public sealed class AccountSupportBundleTests : IDisposable
{
    private const string Credential = "cvr_AbCdEfGhIjKlMnOpQrStUvWxYz0123456789-_AbCd";
    private const string DeviceCode = "cvd_ZyXwVuTsRqPoNmLkJiHgFeDcBa9876543210_-ZyXw";
    private const string UserCode = "WXYZ-2345";

    private readonly string _root = Path.Combine(Path.GetTempPath(), "cvp-account-bundle-" + Guid.NewGuid().ToString("N"));

    public AccountSupportBundleTests() => Directory.CreateDirectory(_root);

    public void Dispose()
    {
        try { Directory.Delete(_root, true); } catch { }
    }

    private string AccountDir => Path.Combine(_root, "account");

    private static AccountState Sample() => new(
        V: 1,
        Origin: "https://manage.corevideo.io",
        Issuer: "https://manage.corevideo.io",
        MachineId: "m_AAAAAAAAAAAAAAAA",
        Org: new AccountOrg("o_AAAAAAAAAAAAAAAA", "Studio One"),
        Show: new AccountShow("s_BBBBBBBBBBBBBBBB", "Office Hours", "office-hours"),
        Kind: "venue",
        Product: "pro",
        KeyName: "CoreVideoPro-machine-0123456789abcdef0123456789abcdef",
        SignedInBy: "device",
        Lease: "eyJhbGciOiJFUzI1NiJ9.eyJsaWQiOiJsX0EifQ.c2lnbmF0dXJlc2lnbmF0dXJl",
        Refresh: null,
        RefreshInFlight: null);

    private static AccountStore RealStore(string dir) => new(dir, DpapiSecretProtector.Protect, DpapiSecretProtector.Unprotect);

    [Fact]
    public void Real_dpapi_round_trips_the_account_and_the_jwks_cache()
    {
        var writer = RealStore(AccountDir);
        var bundled = Jwks.Bundled();
        AccountState saved;
        using (writer.AcquireLock())
        {
            saved = writer.WithRefresh(Sample(), Credential);
            writer.Save(saved);
            writer.SaveJwksCache(bundled, "https://manage.corevideo.io");
        }

        var reader = RealStore(AccountDir);
        var load = reader.Load();
        Assert.Null(load.Unreadable);
        Assert.Equal(saved, load.State);
        using (reader.AcquireLock()) Assert.Equal(Credential, reader.ReadRefresh(load.State!));
        Assert.Equal(bundled.Keys, reader.LoadJwksCache("https://manage.corevideo.io")!.Keys);

        var accountText = File.ReadAllText(Path.Combine(AccountDir, AccountStore.AccountFileName));
        Assert.DoesNotContain(Credential, accountText, StringComparison.Ordinal);
        Assert.Contains("\"refresh\": \"dpapi:", accountText, StringComparison.Ordinal);
        var cacheText = File.ReadAllText(Path.Combine(AccountDir, AccountStore.JwksCacheFileName));
        Assert.StartsWith("dpapi:", cacheText, StringComparison.Ordinal);
        Assert.DoesNotContain(bundled.Keys[0].X, cacheText, StringComparison.Ordinal);
    }

    [Fact]
    public void A_real_dpapi_blob_that_will_not_decrypt_reads_as_unreadable_and_the_cache_as_absent()
    {
        var writer = RealStore(AccountDir);
        using (writer.AcquireLock())
        {
            writer.Save(writer.WithRefresh(Sample(), Credential));
            writer.SaveJwksCache(Jwks.Bundled(), "https://manage.corevideo.io");
        }

        // Another Windows user's blob: same shape, different key. Simulated by flipping ciphertext bytes, which DPAPI refuses.
        var accountPath = Path.Combine(AccountDir, AccountStore.AccountFileName);
        var text = File.ReadAllText(accountPath);
        var start = text.IndexOf("dpapi:", StringComparison.Ordinal) + "dpapi:".Length;
        var end = text.IndexOf('"', start);
        var blob = Convert.FromBase64String(text[start..end]);
        for (var i = blob.Length - 40; i < blob.Length - 8; i++) blob[i] ^= 0x5A;
        File.WriteAllText(accountPath, text[..start] + Convert.ToBase64String(blob) + text[end..]);
        var cachePath = Path.Combine(AccountDir, AccountStore.JwksCacheFileName);
        var cache = Convert.FromBase64String(File.ReadAllText(cachePath)["dpapi:".Length..]);
        cache[^20] ^= 0x5A;
        File.WriteAllText(cachePath, "dpapi:" + Convert.ToBase64String(cache));

        Assert.Throws<CryptographicException>(() => DpapiSecretProtector.Unprotect("dpapi:" + Convert.ToBase64String(blob)));
        var load = RealStore(AccountDir).Load();
        Assert.Null(load.State);
        Assert.Contains("will not decrypt", load.Unreadable, StringComparison.Ordinal);
        Assert.Null(RealStore(AccountDir).LoadJwksCache("https://manage.corevideo.io"));
    }

    [Fact]
    public async Task Support_bundle_never_contains_account_folder_or_credentials()
    {
        var writer = RealStore(AccountDir);
        using (writer.AcquireLock())
        {
            writer.Save(writer.WithRefresh(Sample(), Credential));
            writer.SaveJwksCache(Jwks.Bundled(), "https://manage.corevideo.io");
        }
        var blob = writer.Load().State!.Refresh!;

        // Every line the licence code writes is fixed text; these strays are the shapes a future line could quote a secret in.
        var launchLog = Path.Combine(_root, "launch.log");
        await File.WriteAllLinesAsync(launchLog,
        [
            "licence: signing out the previous machine failed after the switch; its seat stays held until its lease ends or an admin releases it",
            "licence: could not open the activation page (Win32Exception)",
            $"stray: refresh {Credential}",
            $"stray: {{\"refresh_token\":\"{Credential}\",\"device_code\":\"{DeviceCode}\"}}",
            $"stray: account.json refresh {blob}",
            $"oauth: opening https://manage.corevideo.io/activate?code={UserCode}",
            $"stray: Authorization: DPoP {Sample().Lease}",
        ]);

        var bundle = SupportBundleBuilder.Build(snapshot: null, health: new MediaCoreHealth { Stopped = true },
            app: new SupportBundleAppInfo { Platform = "winui-desktop" });
        var jsonPath = Path.Combine(_root, "support-test.json");
        await File.WriteAllTextAsync(jsonPath, SupportBundleBuilder.Serialize(bundle));
        var dumps = Path.Combine(_root, "CrashDumps");
        Directory.CreateDirectory(dumps);

        var zipPath = SupportBundleArchiveBuilder.DefaultArchivePath(jsonPath);
        await SupportBundleArchiveBuilder.WriteArchiveAsync(zipPath, jsonPath, new SupportBundleArchiveOptions
        {
            LogSources = [new SupportBundleArchiveSource { EntryName = "launch.log", Path = launchLog }],
            CrashDumpsDirectory = dumps,
        });

        using var zip = ZipFile.OpenRead(zipPath);
        Assert.Contains(zip.Entries, e => e.FullName.EndsWith("launch.log", StringComparison.Ordinal));
        Assert.DoesNotContain(zip.Entries, e => e.FullName.Contains("account", StringComparison.OrdinalIgnoreCase)
            || e.FullName.Contains("jwks", StringComparison.OrdinalIgnoreCase));
        foreach (var entry in zip.Entries)
        {
            using var reader = new StreamReader(entry.Open());
            var text = await reader.ReadToEndAsync();
            Assert.DoesNotContain(Credential, text, StringComparison.Ordinal);
            Assert.DoesNotContain(DeviceCode, text, StringComparison.Ordinal);
            Assert.DoesNotContain(UserCode, text, StringComparison.Ordinal);
            Assert.DoesNotContain(blob["dpapi:".Length..][..24], text, StringComparison.Ordinal);
            Assert.DoesNotContain(Sample().Lease, text, StringComparison.Ordinal);
        }

        // The default sources never include the account folder (CoreVideoAppData.AccountDirectory is <app folder>\account).
        var accountDefault = Path.Combine(CoreVideoAppData.Root, "account");
        Assert.DoesNotContain(SupportBundleArchiveOptions.CreateDefault().LogSources,
            source => source.Path.StartsWith(accountDefault, StringComparison.OrdinalIgnoreCase)
                      || source.Path.EndsWith(AccountStore.AccountFileName, StringComparison.OrdinalIgnoreCase)
                      || source.Path.EndsWith(AccountStore.JwksCacheFileName, StringComparison.OrdinalIgnoreCase));
    }
}
