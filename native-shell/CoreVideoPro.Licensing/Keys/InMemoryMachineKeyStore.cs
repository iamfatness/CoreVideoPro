using System.Collections.Concurrent;
using System.Security.Cryptography;

namespace CoreVideoPro.Licensing;

/// <summary>Tests only: machine keys held in process memory. Never used by the app (the app uses <see cref="CngMachineKeyStore"/>).</summary>
internal sealed class InMemoryMachineKeyStore : IMachineKeyStore
{
    private readonly ConcurrentDictionary<string, IMachineKey> _keys = new(StringComparer.Ordinal);

    public IMachineKey Create()
    {
        var key = new MemoryKey(MachineKeyName.New());
        _keys[key.Name] = key;
        return key;
    }

    public IMachineKey? Open(string name) => _keys.TryGetValue(name, out var key) ? key : null;

    public void Delete(string name) => _keys.TryRemove(name, out _);

    private sealed class MemoryKey : IMachineKey
    {
        private readonly ECDsa _ecdsa = ECDsa.Create(ECCurve.NamedCurves.nistP256);

        public MemoryKey(string name)
        {
            Name = name;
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

        public override string ToString() => $"MemoryKey {{ Name = {Name} }}";
    }
}
