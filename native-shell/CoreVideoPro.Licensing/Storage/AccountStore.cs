using System.Buffers;
using System.Security.Cryptography;
using System.Text;
using System.Text.Encodings.Web;
using System.Text.Json;

namespace CoreVideoPro.Licensing;

/// <summary>
/// The account folder (contract P1): <c>account.json</c>, <c>jwks-cache.json</c> and <c>.lock</c>.
///
/// Only the process holding the lock (<see cref="AcquireLock"/>) may write; every write is atomic (temp file in the same folder, then
/// <see cref="File.Replace(string, string, string?)"/>, or <see cref="File.Move(string, string)"/> when the file is new). The refresh
/// credential and the JWKS cache go through the injected <c>protect</c>/<c>unprotect</c> (DPAPI <c>DpapiSecretProtector</c> in
/// WinUI, docs/reference/secrets-and-oauth.md) and must come back <c>"dpapi:"</c>-prefixed: a plaintext value is refused on write and
/// unreadable on read, so DPAPI's legacy plaintext pass-through can never admit a planted credential or signing key. The JWKS cache
/// is a trust anchor (it adds lease signing keys), so it is protected exactly like the credential. Nothing here logs, and no
/// exception or reason carries a secret.
/// </summary>
public sealed class AccountStore(string directory, Func<string, string> protect, Func<string, string> unprotect)
{
    public const string ProtectedPrefix = "dpapi:";
    public const string AccountFileName = "account.json";
    public const string JwksCacheFileName = "jwks-cache.json";
    public const string LockFileName = ".lock";

    /// <summary>A real account.json is about 2 KiB; anything over this is unreadable, never read into memory.</summary>
    public const long MaxAccountFileBytes = 64 * 1024;

    private static readonly JsonSerializerOptions JsonOptions = new()
    {
        PropertyNamingPolicy = JsonNamingPolicy.SnakeCaseLower,
        RespectNullableAnnotations = true,
        RespectRequiredConstructorParameters = true,
        WriteIndented = true,
        Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping, // a file, never HTML: keep base64 '+' and '/' readable
    };

    private readonly object _gate = new();
    private FileStream? _lock;

    public string Directory { get; } = directory;

    private string AccountPath => Path.Combine(Directory, AccountFileName);
    private string JwksCachePath => Path.Combine(Directory, JwksCacheFileName);

    /// <summary>Test seam: the replace step of an atomic write (temp, destination).</summary>
    internal Action<string, string> ReplaceFile { get; set; } = (temp, destination) => File.Replace(temp, destination, destinationBackupFileName: null);

    /// <summary>Test seam: reading <c>account.json</c>'s text (a fake throws the sharing violation of a concurrent replace).</summary>
    internal Func<string, string> ReadAccountText { get; set; } = path => File.ReadAllText(path, Encoding.UTF8);

    /// <summary>
    /// Takes the folder's exclusive lock for this process's lifetime (dispose to release). Throws <see cref="AccountLockedException"/>
    /// when another process, or another store on the same folder, holds it.
    /// </summary>
    public IDisposable AcquireLock()
    {
        lock (_gate)
        {
            if (_lock is not null) throw new AccountLockedException();
            System.IO.Directory.CreateDirectory(Directory);
            try
            {
                _lock = new FileStream(Path.Combine(Directory, LockFileName), FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None);
            }
            catch (IOException e) when (IsLockedByAnother(e))
            {
                throw new AccountLockedException();
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException)
            {
                // Permissions, a folder planted as .lock, an unwritable share: not another process (honest reporting). No inner
                // exception, so the path never rides along.
                throw new InvalidOperationException("The account folder cannot be used (check that it is a writable folder).");
            }
            return new LockHandle(this, _lock);
        }
    }

    /// <summary>
    /// Reads <c>account.json</c>. No file: no account. A file that cannot be read, parsed or used (wrong version, a refresh blob that is
    /// not protected or will not decrypt for this user) is <see cref="AccountLoad.Unreadable"/> with the reason. Never throws.
    /// </summary>
    public AccountLoad Load()
    {
        string text;
        try
        {
            var info = new FileInfo(AccountPath);
            if (!info.Exists) return new AccountLoad(null, null);
            if (info.Length > MaxAccountFileBytes) return Unreadable("account.json is too large to be an account file");
            text = ReadAccountText(AccountPath);
        }
        catch (IOException)
        {
            // A sharing violation (another writer's File.Replace) or the file going away mid-read: possibly only for a moment.
            return new AccountLoad(null, "account.json could not be read", ReadFailed: true);
        }
        catch (Exception)
        {
            return Unreadable("account.json could not be read");
        }

        AccountState? state;
        try
        {
            state = JsonSerializer.Deserialize<AccountState>(text, JsonOptions);
        }
        catch (JsonException)
        {
            return Unreadable("account.json is damaged or incomplete");
        }
        catch (Exception)
        {
            return Unreadable("account.json is damaged or incomplete");
        }

        if (state is null) return Unreadable("account.json is damaged or incomplete");
        if (state.V != AccountState.CurrentVersion) return Unreadable($"account.json version {state.V} is not supported");
        if (state.SignedInBy is not ("device" or "enrolment")) return Unreadable("account.json has an unknown sign-in method");
        if (state.Refresh is not null)
        {
            if (!IsProtected(state.Refresh)) return Unreadable("the stored refresh credential is not protected");
            if (TryUnprotect(state.Refresh) is null)
                return Unreadable("the stored refresh credential will not decrypt for this Windows user (was the account folder copied from another PC or user?)");
        }
        return new AccountLoad(state, null);
    }

    /// <summary>Writes <c>account.json</c> atomically. Requires the lock.</summary>
    public void Save(AccountState state)
    {
        ArgumentNullException.ThrowIfNull(state);
        RequireLock();
        if (state.Refresh is not null && !IsProtected(state.Refresh)) throw new InvalidOperationException("refusing to store an unprotected refresh credential");
        WriteAtomic(AccountPath, JsonSerializer.Serialize(state, JsonOptions));
    }

    /// <summary>
    /// The refresh credential, or null when none is stored or the blob is not protected or will not decrypt. Requires the lock
    /// (throws <see cref="AccountLockedException"/>): the credential is only ever in the hands of the one process that may spend it,
    /// since presenting it from two processes revokes the machine (Review Focus 1).
    /// </summary>
    public string? ReadRefresh(AccountState state)
    {
        ArgumentNullException.ThrowIfNull(state);
        RequireLock();
        return state.Refresh is { } blob && IsProtected(blob) ? TryUnprotect(blob) : null;
    }

    /// <summary>The state with <paramref name="refresh"/> protected into it, or with the credential dropped when null. Does not save.</summary>
    public AccountState WithRefresh(AccountState state, string? refresh)
    {
        if (refresh is null) return state with { Refresh = null };
        // DpapiSecretProtector.Protect returns a dpapi:-prefixed input unchanged, which would store it in plain text.
        if (IsProtected(refresh)) throw new ArgumentException("a refresh credential cannot start with the protected prefix", nameof(refresh));
        var blob = protect(refresh);
        if (!IsProtected(blob) || blob == refresh) throw new InvalidOperationException("the protector did not return a protected value");
        return state with { Refresh = blob };
    }

    /// <summary>Deletes <c>account.json</c> and the JWKS cache (sign-out). Requires the lock.</summary>
    public void Clear()
    {
        RequireLock();
        File.Delete(AccountPath);
        File.Delete(JwksCachePath);
    }

    /// <summary>
    /// The cached JWKS for <paramref name="origin"/>, or null (bundled keys only) when there is none, or it is unprotected, will not
    /// decrypt or will not parse, or it was served by another origin, or it names no origin (L1 landing fix C1: the cache belongs to
    /// the one origin that served it, so setting or clearing the platform override never leaves a foreign signing key trusted). A
    /// cache that fails any check is never trusted. Never throws.
    /// </summary>
    public Jwks? LoadJwksCache(string origin)
    {
        try
        {
            if (string.IsNullOrEmpty(origin) || !File.Exists(JwksCachePath)) return null;
            var blob = File.ReadAllText(JwksCachePath, Encoding.UTF8);
            if (!IsProtected(blob)) return null;
            var text = unprotect(blob);
            using (var doc = JsonDocument.Parse(text))
            {
                if (doc.RootElement.ValueKind != JsonValueKind.Object || !doc.RootElement.TryGetProperty("origin", out var o) ||
                    o.ValueKind != JsonValueKind.String || !string.Equals(o.GetString(), origin, StringComparison.Ordinal))
                {
                    return null;
                }
            }
            return Jwks.Parse(text);
        }
        catch
        {
            return null;
        }
    }

    /// <summary>Stores <paramref name="jwks"/>, as served by <paramref name="origin"/>, protected and atomically. Requires the lock.</summary>
    public void SaveJwksCache(Jwks jwks, string origin)
    {
        ArgumentNullException.ThrowIfNull(jwks);
        ArgumentException.ThrowIfNullOrEmpty(origin);
        RequireLock();
        var blob = protect(SerializeJwks(jwks, origin));
        if (!IsProtected(blob)) throw new InvalidOperationException("the protector did not return a protected value");
        WriteAtomic(JwksCachePath, blob);
    }

    private static bool IsProtected(string value) => value.StartsWith(ProtectedPrefix, StringComparison.Ordinal);

    /// <summary>
    /// The plain value, or null for any failure of the injected unprotect (Task 5 carry 1): DPAPI on a damaged profile, another user's
    /// blob or a broken protector can throw types beyond <see cref="CryptographicException"/>, and every one of them means "unreadable"
    /// (signed out with a reason), never a crash of <see cref="Load"/>. The exception is dropped unread: its message could quote the blob.
    /// </summary>
    private string? TryUnprotect(string blob)
    {
        try
        {
            return unprotect(blob);
        }
        catch (Exception)
        {
            return null;
        }
    }

    private static AccountLoad Unreadable(string reason) => new(null, reason);

    /// <summary>ERROR_SHARING_VIOLATION / ERROR_LOCK_VIOLATION on Windows; any IOException elsewhere (FileShare.None is a flock).</summary>
    private static bool IsLockedByAnother(IOException e) =>
        !OperatingSystem.IsWindows() || (e.HResult & 0xFFFF) is 32 or 33;

    private void RequireLock()
    {
        lock (_gate)
        {
            if (_lock is null) throw AccountLockedException.NotHeld();
        }
    }

    private void WriteAtomic(string destination, string text)
    {
        System.IO.Directory.CreateDirectory(Directory);
        var temp = Path.Combine(Directory, $"{Path.GetFileName(destination)}.{Guid.NewGuid():N}.tmp");
        try
        {
            using (var stream = new FileStream(temp, FileMode.CreateNew, FileAccess.Write, FileShare.None))
            {
                stream.Write(new UTF8Encoding(encoderShouldEmitUTF8Identifier: false).GetBytes(text));
                stream.Flush(flushToDisk: true);
            }
            if (File.Exists(destination)) ReplaceFile(temp, destination);
            else File.Move(temp, destination);
        }
        finally
        {
            try { File.Delete(temp); } catch (IOException) { } catch (UnauthorizedAccessException) { }
        }
    }

    private static string SerializeJwks(Jwks jwks, string origin)
    {
        var buffer = new ArrayBufferWriter<byte>();
        using (var w = new Utf8JsonWriter(buffer))
        {
            w.WriteStartObject();
            w.WriteString("origin", origin);
            w.WriteStartArray("keys");
            foreach (var k in jwks.Keys)
            {
                w.WriteStartObject();
                w.WriteString("kty", "EC");
                w.WriteString("crv", "P-256");
                w.WriteString("kid", k.Kid);
                // An unusable entry keeps empty coordinates, so it parses back unusable with its kid (Jwks.Parse).
                w.WriteString("x", k.X);
                w.WriteString("y", k.Y);
                if (k.Alg is not null) w.WriteString("alg", k.Alg);
                if (k.Use is not null) w.WriteString("use", k.Use);
                w.WriteEndObject();
            }
            w.WriteEndArray();
            w.WriteEndObject();
        }
        return Encoding.UTF8.GetString(buffer.WrittenSpan);
    }

    private sealed class LockHandle(AccountStore store, FileStream stream) : IDisposable
    {
        private int _disposed;

        public void Dispose()
        {
            if (Interlocked.Exchange(ref _disposed, 1) != 0) return;
            lock (store._gate)
            {
                if (ReferenceEquals(store._lock, stream)) store._lock = null;
            }
            stream.Dispose();
        }
    }
}
