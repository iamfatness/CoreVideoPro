using System.Text.RegularExpressions;

namespace CoreVideoPro.Licensing;

/// <summary>
/// The machine's ES256 key (platform-api.md C3). The private half never leaves its key store; only the public JWK, its
/// RFC 7638 thumbprint (<c>jkt</c>) and signatures come out.
/// </summary>
public interface IMachineKey
{
    /// <summary>The persisted key name, <c>CoreVideoPro-machine-&lt;32 hex&gt;</c> (account.json <c>key_name</c>).</summary>
    string Name { get; }

    PublicJwk PublicJwk { get; }

    /// <summary><see cref="JwkThumbprint.Of"/> of <see cref="PublicJwk"/>.</summary>
    string Thumbprint { get; }

    /// <summary>ECDSA P-256 over SHA-256 of <paramref name="data"/>, as a 64-byte IEEE P1363 (r | s) signature.</summary>
    byte[] SignEs256(ReadOnlySpan<byte> data);
}

/// <summary>Creates, opens and deletes persisted machine keys.</summary>
public interface IMachineKeyStore
{
    /// <summary>Creates and persists a new key under a fresh name.</summary>
    IMachineKey Create();

    /// <summary>The key, or null when it does not exist, cannot be opened, is not a P-256 signing key, or the name is not a machine key name.</summary>
    IMachineKey? Open(string name);

    /// <summary>Deletes the key; a missing key is a no-op.</summary>
    void Delete(string name);
}

internal static partial class MachineKeyName
{
    public const string Prefix = "CoreVideoPro-machine-";

    public static string New() => Prefix + Convert.ToHexStringLower(System.Security.Cryptography.RandomNumberGenerator.GetBytes(16));

    /// <summary>True for <c>CoreVideoPro-machine-</c> plus 32 lower-case hex digits. A store never opens or deletes any other name,
    /// so an edited account.json cannot point the app at another program's key.</summary>
    public static bool IsValid(string? name) => name is not null && Pattern().IsMatch(name);

    [GeneratedRegex("^CoreVideoPro-machine-[0-9a-f]{32}$", RegexOptions.CultureInvariant)]
    private static partial Regex Pattern();
}
