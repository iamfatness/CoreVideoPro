using System.Runtime.Versioning;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using CoreVideoPro.Licensing;
using Xunit;

namespace CoreVideoPro.Licensing.Tests;

/// <summary>A fact that runs on Windows only and is reported as skipped elsewhere (CNG is a Windows key store).</summary>
public sealed class WindowsFactAttribute : FactAttribute
{
    public WindowsFactAttribute()
    {
        if (!OperatingSystem.IsWindows()) Skip = "CNG key storage is Windows only";
    }
}

[SupportedOSPlatform("windows")]
public sealed class MachineKeyTests
{
    [WindowsFact]
    public void Cng_key_is_not_exportable_and_signs_verifiable_es256()
    {
        var store = new CngMachineKeyStore();
        var key = store.Create();
        try
        {
            Assert.Matches(new Regex("^CoreVideoPro-machine-[0-9a-f]{32}$"), key.Name);
            Assert.Equal(JwkThumbprint.Of(key.PublicJwk), key.Thumbprint);

            using (var cng = CngKey.Open(key.Name, CngProvider.MicrosoftSoftwareKeyStorageProvider, CngKeyOpenOptions.None))
            {
                Assert.Equal(CngExportPolicies.None, cng.ExportPolicy);
                Assert.False(cng.IsMachineKey);
                Assert.Equal(CngAlgorithmGroup.ECDsa, cng.AlgorithmGroup);
                Assert.Equal(256, cng.KeySize);
                Assert.ThrowsAny<CryptographicException>(() => cng.Export(CngKeyBlobFormat.EccPrivateBlob));
                Assert.ThrowsAny<CryptographicException>(() => cng.Export(CngKeyBlobFormat.Pkcs8PrivateBlob));
                using var ecdsa = new ECDsaCng(cng);
                Assert.ThrowsAny<CryptographicException>(() => ecdsa.ExportParameters(includePrivateParameters: true));
            }

            var data = Encoding.ASCII.GetBytes("header.payload");
            var sig = key.SignEs256(data);
            Assert.Equal(64, sig.Length);
            using var verify = P256.ImportVerify(key.PublicJwk.X, key.PublicJwk.Y);
            Assert.True(verify.VerifyData(data, sig, HashAlgorithmName.SHA256, DSASignatureFormat.IeeeP1363FixedFieldConcatenation));
            Assert.False(verify.VerifyData(Encoding.ASCII.GetBytes("header.payloaX"), sig, HashAlgorithmName.SHA256, DSASignatureFormat.IeeeP1363FixedFieldConcatenation));

            // The persisted key reopens with the same public half.
            var reopened = store.Open(key.Name);
            Assert.NotNull(reopened);
            Assert.Equal(key.PublicJwk, reopened!.PublicJwk);
            Assert.True(verify.VerifyData(data, reopened.SignEs256(data), HashAlgorithmName.SHA256, DSASignatureFormat.IeeeP1363FixedFieldConcatenation));
        }
        finally
        {
            store.Delete(key.Name);
        }
    }

    [WindowsFact]
    public void Deleted_cng_key_opens_as_null()
    {
        var store = new CngMachineKeyStore();
        var key = store.Create();
        store.Delete(key.Name);
        Assert.Null(store.Open(key.Name));
        // Deleting a missing key is a no-op, and a name that is not a machine key name never opens.
        store.Delete(key.Name);
        Assert.Null(store.Open("not-a-corevideo-key"));
        Assert.Null(store.Open(""));
    }

    // Fix round 1 (M-3): a same-name key that can be exported (swapped in by other code) is not the machine key.
    [WindowsFact]
    public void Exportable_key_under_a_machine_key_name_opens_as_null()
    {
        var name = "CoreVideoPro-machine-" + Convert.ToHexStringLower(RandomNumberGenerator.GetBytes(16));
        var p = new CngKeyCreationParameters
        {
            Provider = CngProvider.MicrosoftSoftwareKeyStorageProvider,
            ExportPolicy = CngExportPolicies.AllowPlaintextExport,
            KeyUsage = CngKeyUsages.Signing,
        };
        CngKey.Create(CngAlgorithm.ECDsaP256, name, p).Dispose();
        var store = new CngMachineKeyStore();
        try
        {
            Assert.Null(store.Open(name));
        }
        finally
        {
            store.Delete(name);
        }
        Assert.False(CngKey.Exists(name, CngProvider.MicrosoftSoftwareKeyStorageProvider, CngKeyOpenOptions.None));
    }

    [Fact]
    public void In_memory_key_signs_verifiable_es256()
    {
        var store = new InMemoryMachineKeyStore();
        var key = store.Create();
        var data = Encoding.ASCII.GetBytes("x");
        using var verify = P256.ImportVerify(key.PublicJwk.X, key.PublicJwk.Y);
        Assert.True(verify.VerifyData(data, key.SignEs256(data), HashAlgorithmName.SHA256, DSASignatureFormat.IeeeP1363FixedFieldConcatenation));
        Assert.Same(key, store.Open(key.Name));
        store.Delete(key.Name);
        Assert.Null(store.Open(key.Name));
    }
}
