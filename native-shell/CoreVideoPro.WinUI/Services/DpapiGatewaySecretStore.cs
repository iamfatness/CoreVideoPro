using System.Security.Cryptography;
using System.Text.Json;
using CoreVideoPro.Control.Gateway;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// The CVP Remote show secrets at rest, following the secrets-at-rest rule
/// (docs/reference/secrets-and-oauth.md): every persisted credential rides <see cref="DpapiSecretProtector"/>
/// (DPAPI, CurrentUser, <c>"dpapi:"+base64</c>). The secrets live in their OWN file,
/// <c>%LOCALAPPDATA%\CoreVideoPro\remote\gateway-secrets.json</c> (under the app data root, so an
/// overridden root used by probes and drills never touches the owner's), as a map of show id to
/// protected secret. They are never in <c>production-output-preferences.json</c>, a log line,
/// <c>/state</c>, <c>/snapshot</c> or a support bundle (the bundle collects log tails and its own
/// JSON only, never this file).
///
/// One entry per show: saving or deleting one show's secret never touches another's.
/// </summary>
public sealed class DpapiGatewaySecretStore : IGatewaySecretStore
{
    public const string FileName = "gateway-secrets.json";
    private const int MaxSecretChars = 1024;
    private const int MaxFileBytes = 256 * 1024;

    private readonly AtomicJsonFile _file;
    private readonly Func<string, string> _protect;
    private readonly Func<string, string> _unprotect;

    public DpapiGatewaySecretStore() : this(CoreVideoPro.MediaCore.Services.CoreVideoAppData.PathOf("remote")) { }

    internal DpapiGatewaySecretStore(string directory, Func<string, string>? protect = null, Func<string, string>? unprotect = null)
    {
        _file = new AtomicJsonFile(Path.Combine(directory, FileName));
        _protect = protect ?? DpapiSecretProtector.Protect;
        _unprotect = unprotect ?? DpapiSecretProtector.Unprotect;
    }

    internal string FilePath => _file.Path;

    public string? Read(string showId)
    {
        var show = (showId ?? "").Trim();
        if (show.Length == 0) return null;
        return _file.Locked(() =>
        {
            var map = Load();
            if (!map.TryGetValue(show, out var stored) || !DpapiSecretProtector.IsProtected(stored)) return null;
            try
            {
                var secret = _unprotect(stored);
                return string.IsNullOrWhiteSpace(secret) ? null : secret;
            }
            catch (Exception error) when (error is CryptographicException or FormatException)
            {
                return null;  // copied from another Windows user: unusable, ask for it again
            }
        });
    }

    public void Write(string showId, string secret)
    {
        var show = (showId ?? "").Trim();
        var value = (secret ?? "").Trim();
        if (show.Length == 0) throw new ArgumentException("A show id is required.", nameof(showId));
        if (value.Length == 0) throw new ArgumentException("A show secret is required.", nameof(secret));
        if (value.Length > MaxSecretChars) throw new ArgumentException("That does not look like a show secret (too long).", nameof(secret));

        var protectedValue = _protect(value);
        if (!DpapiSecretProtector.IsProtected(protectedValue)) throw new InvalidOperationException("The show secret could not be encrypted.");
        _file.Locked(() =>
        {
            var map = Load(strict: true);
            map[show] = protectedValue;
            _file.Write(JsonSerializer.Serialize(map), null);
            return true;
        });
    }

    public void Delete(string showId)
    {
        var show = (showId ?? "").Trim();
        if (show.Length == 0) return;
        _file.Locked(() =>
        {
            var map = Load(strict: true);
            if (map.Remove(show)) _file.Write(JsonSerializer.Serialize(map), null);
            return true;
        });
    }

    // Under Locked. A missing or unreadable file is an empty map (the panel then asks for the secret).
    // strict (before a write): an I/O failure throws instead, so a transient read error can never
    // make a save drop the other shows' secrets.
    private Dictionary<string, string> Load(bool strict = false)
    {
        try
        {
            if (!File.Exists(_file.Path)) return new(StringComparer.Ordinal);
            using var stream = File.OpenRead(_file.Path);
            if (stream.Length > MaxFileBytes) return new(StringComparer.Ordinal);
            var map = JsonSerializer.Deserialize<Dictionary<string, string>>(stream);
            return map is null ? new(StringComparer.Ordinal) : new Dictionary<string, string>(map, StringComparer.Ordinal);
        }
        catch (Exception error) when (!strict && error is IOException or UnauthorizedAccessException || error is JsonException)
        {
            return new(StringComparer.Ordinal);
        }
    }
}
