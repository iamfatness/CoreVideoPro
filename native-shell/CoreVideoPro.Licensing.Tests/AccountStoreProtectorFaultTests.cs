using CoreVideoPro.Licensing;
using Xunit;

namespace CoreVideoPro.Licensing.Tests;

/// <summary>
/// Task 5 carry 1: whatever the injected unprotect throws (DPAPI can surface a <see cref="InvalidOperationException"/>, a
/// <see cref="PlatformNotSupportedException"/>, an <see cref="OutOfMemoryException"/>-free oddity from a broken profile), the account
/// reads as unreadable with a reason and <see cref="AccountStore.Load"/> never throws. The credential path (<see cref="AccountStore.ReadRefresh"/>)
/// reads it as absent, and the JWKS cache as no cache.
/// </summary>
public sealed class AccountStoreProtectorFaultTests : IDisposable
{
    private const string Credential = "cvr_SECRETsecretSECRETsecretSECRETsecretSECRE";
    private readonly string _dir = Path.Combine(Path.GetTempPath(), "CoreVideoPro-tests", $"account-fault-{Guid.NewGuid():N}");

    public void Dispose()
    {
        try { Directory.Delete(_dir, recursive: true); } catch (IOException) { } catch (UnauthorizedAccessException) { }
    }

    private static AccountState Sample() => new(
        V: 1,
        Origin: "https://manage.corevideo.io",
        Issuer: "https://manage.corevideo.io",
        MachineId: "mch_1",
        Org: new AccountOrg("org_1", "Studio One"),
        Show: null,
        Kind: "venue",
        Product: "pro",
        KeyName: "CoreVideoPro-machine-0123456789abcdef0123456789abcdef",
        SignedInBy: "device",
        Lease: "aaa.bbb.ccc",
        Refresh: null,
        RefreshInFlight: null);

    public static TheoryData<string> UnexpectedThrows => new() { "invalid-operation", "not-supported", "null-reference", "io", "unauthorized" };

    private static Exception Make(string kind) => kind switch
    {
        "invalid-operation" => new InvalidOperationException("dpapi said no"),
        "not-supported" => new PlatformNotSupportedException(),
        "null-reference" => new NullReferenceException(),
        "io" => new IOException("profile"),
        _ => new UnauthorizedAccessException(),
    };

    [Theory]
    [MemberData(nameof(UnexpectedThrows))]
    public void Unprotect_throwing_an_unexpected_type_reads_as_unreadable_never_a_crash(string kind)
    {
        var writer = new AccountStore(_dir, FakeDpapi.Protect, FakeDpapi.Unprotect);
        using (writer.AcquireLock())
        {
            writer.Save(writer.WithRefresh(Sample(), Credential));
            writer.SaveJwksCache(Jwks.Bundled(), FakePlatform.Origin);
        }

        var reader = new AccountStore(_dir, FakeDpapi.Protect, _ => throw Make(kind));
        var load = reader.Load();

        Assert.Null(load.State);
        Assert.NotNull(load.Unreadable);
        Assert.DoesNotContain(Credential, load.Unreadable!, StringComparison.Ordinal);
        Assert.Null(reader.LoadJwksCache(FakePlatform.Origin));

        using (reader.AcquireLock())
        {
            var stored = new AccountStore(_dir, FakeDpapi.Protect, FakeDpapi.Unprotect).Load().State!;
            Assert.Null(reader.ReadRefresh(stored));
        }
    }
}
