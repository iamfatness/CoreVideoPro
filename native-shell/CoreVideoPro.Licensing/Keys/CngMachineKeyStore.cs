using System.Runtime.Versioning;
using System.Security.Cryptography;

namespace CoreVideoPro.Licensing;

/// <summary>
/// Machine keys in Windows CNG (contract P1): persisted ECDSA P-256 keys in the Microsoft Software Key Storage Provider, scoped to
/// the current Windows user (not machine-wide), created with <see cref="CngExportPolicies.None"/> so the private key can never be
/// exported, only used to sign.
/// </summary>
[SupportedOSPlatform("windows")]
public sealed class CngMachineKeyStore : IMachineKeyStore
{
    private static readonly CngProvider Provider = CngProvider.MicrosoftSoftwareKeyStorageProvider;

    public IMachineKey Create()
    {
        var name = MachineKeyName.New();
        var parameters = new CngKeyCreationParameters
        {
            Provider = Provider,
            ExportPolicy = CngExportPolicies.None,
            KeyUsage = CngKeyUsages.Signing,
            KeyCreationOptions = CngKeyCreationOptions.None, // per-user key (no MachineKey flag)
        };
        var key = CngKey.Create(CngAlgorithm.ECDsaP256, name, parameters);
        try
        {
            return new CngMachineKey(name, key);
        }
        catch
        {
            key.Delete();
            throw;
        }
    }

    public IMachineKey? Open(string name)
    {
        if (!MachineKeyName.IsValid(name)) return null;
        CngKey? key = null;
        try
        {
            if (!CngKey.Exists(name, Provider, CngKeyOpenOptions.None)) return null;
            key = CngKey.Open(name, Provider, CngKeyOpenOptions.None);
            // Re-check what Create set: a same-name key swapped in by other code (exportable, wrong curve, machine scope) is not ours.
            if (key.AlgorithmGroup != CngAlgorithmGroup.ECDsa || key.KeySize != 256 || key.IsMachineKey || key.ExportPolicy != CngExportPolicies.None)
            {
                key.Dispose();
                return null;
            }
            return new CngMachineKey(name, key);
        }
        catch (CryptographicException)
        {
            key?.Dispose();
            return null;
        }
    }

    public void Delete(string name)
    {
        if (!MachineKeyName.IsValid(name)) return;
        try
        {
            if (!CngKey.Exists(name, Provider, CngKeyOpenOptions.None)) return;
            CngKey.Open(name, Provider, CngKeyOpenOptions.None).Delete(); // Delete also disposes
        }
        catch (CryptographicException)
        {
            // Already gone (a racing delete); nothing to do.
        }
    }

    private sealed class CngMachineKey : IMachineKey
    {
        private readonly ECDsaCng _ecdsa;

        public CngMachineKey(string name, CngKey key)
        {
            Name = name;
            _ecdsa = new ECDsaCng(key); // duplicates the handle
            key.Dispose();
            var q = _ecdsa.ExportParameters(includePrivateParameters: false).Q;
            PublicJwk = new PublicJwk(Base64Url.Encode(q.X), Base64Url.Encode(q.Y));
            Thumbprint = JwkThumbprint.Of(PublicJwk);
        }

        public string Name { get; }
        public PublicJwk PublicJwk { get; }
        public string Thumbprint { get; }

        public byte[] SignEs256(ReadOnlySpan<byte> data)
        {
            lock (_ecdsa)
            {
                return _ecdsa.SignData(data, HashAlgorithmName.SHA256, DSASignatureFormat.IeeeP1363FixedFieldConcatenation);
            }
        }

        public override string ToString() => $"CngMachineKey {{ Name = {Name} }}";
    }
}
