using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Text;
using CoreVideoPro.Control.Gateway;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// The CVP Remote show secret in Windows Credential Manager (a generic credential, current user,
/// local machine only). The credential's user name is the show id the secret belongs to, so a
/// secret saved for one show is never sent to another. The secret is never written to the settings
/// file, a log line, <c>/state</c> or <c>/snapshot</c>.
///
/// Tests pass their own <paramref name="targetName"/> so they never touch the owner's entry.
/// </summary>
public sealed class WindowsCredentialSecretStore : IGatewaySecretStore
{
    /// <summary>The owner's entry, as listed under Windows Credentials in Credential Manager.</summary>
    public const string DefaultTargetName = "CoreVideoPro/RemoteGateway";

    private const int CredTypeGeneric = 1;
    private const int CredPersistLocalMachine = 2;
    private const int ErrorNotFound = 1168;
    private const int MaxSecretChars = 1024;

    private readonly string _targetName;

    public WindowsCredentialSecretStore(string targetName = DefaultTargetName)
    {
        if (string.IsNullOrWhiteSpace(targetName)) throw new ArgumentException("A credential target name is required.", nameof(targetName));
        _targetName = targetName;
    }

    public string TargetName => _targetName;

    /// <summary>The app's store. When the app data root is overridden (probe and drill runs,
    /// <see cref="CoreVideoPro.MediaCore.Services.CoreVideoAppData.RootVariable"/>), the target name is
    /// suffixed with a hash of that root, so an isolated run never reads or writes the owner's entry.</summary>
    public static WindowsCredentialSecretStore ForApp()
    {
        if (!CoreVideoPro.MediaCore.Services.CoreVideoAppData.Overridden) return new WindowsCredentialSecretStore();
        return new WindowsCredentialSecretStore(IsolatedTargetName(CoreVideoPro.MediaCore.Services.CoreVideoAppData.Root));
    }

    internal static string IsolatedTargetName(string appDataRoot)
    {
        var hash = System.Security.Cryptography.SHA256.HashData(Encoding.UTF8.GetBytes(Path.GetFullPath(appDataRoot).ToUpperInvariant()));
        return DefaultTargetName + "/isolated-" + Convert.ToHexString(hash, 0, 8).ToLowerInvariant();
    }

    public string? Read(string showId)
    {
        if (string.IsNullOrWhiteSpace(showId)) return null;
        try
        {
            if (!CredRead(_targetName, CredTypeGeneric, 0, out var handle)) return null;
            try
            {
                var credential = Marshal.PtrToStructure<Credential>(handle);
                var owner = credential.UserName is { } user ? Marshal.PtrToStringUni(user) : null;
                if (!string.Equals(owner, showId.Trim(), StringComparison.Ordinal)) return null;
                if (credential.CredentialBlob == IntPtr.Zero || credential.CredentialBlobSize <= 0) return null;
                var secret = Marshal.PtrToStringUni(credential.CredentialBlob, (int)credential.CredentialBlobSize / 2);
                return string.IsNullOrWhiteSpace(secret) ? null : secret;
            }
            finally
            {
                CredFree(handle);
            }
        }
        catch (Exception ex) when (ex is DllNotFoundException or EntryPointNotFoundException or MarshalDirectiveException)
        {
            return null;
        }
    }

    public void Write(string showId, string secret)
    {
        var show = (showId ?? "").Trim();
        var value = (secret ?? "").Trim();
        if (show.Length == 0) throw new ArgumentException("A show id is required.", nameof(showId));
        if (value.Length == 0) throw new ArgumentException("A show secret is required.", nameof(secret));
        if (value.Length > MaxSecretChars) throw new ArgumentException("That does not look like a show secret (too long).", nameof(secret));

        var bytes = Encoding.Unicode.GetBytes(value);
        var blob = Marshal.AllocHGlobal(bytes.Length);
        var target = Marshal.StringToHGlobalUni(_targetName);
        var user = Marshal.StringToHGlobalUni(show);
        var comment = Marshal.StringToHGlobalUni("CoreVideo Pro: CVP Remote show secret");
        try
        {
            Marshal.Copy(bytes, 0, blob, bytes.Length);
            var credential = new Credential
            {
                Type = CredTypeGeneric,
                TargetName = target,
                Comment = comment,
                CredentialBlobSize = (uint)bytes.Length,
                CredentialBlob = blob,
                Persist = CredPersistLocalMachine,
                UserName = user
            };
            if (!CredWrite(ref credential, 0))
            {
                throw new Win32Exception(Marshal.GetLastWin32Error(), "Windows Credential Manager could not save the show secret");
            }
        }
        finally
        {
            // Wipe the unmanaged copy of the secret before freeing it.
            for (var i = 0; i < bytes.Length; i++) Marshal.WriteByte(blob, i, 0);
            Array.Clear(bytes);
            Marshal.FreeHGlobal(blob);
            Marshal.FreeHGlobal(target);
            Marshal.FreeHGlobal(user);
            Marshal.FreeHGlobal(comment);
        }
    }

    public void Delete()
    {
        if (CredDelete(_targetName, CredTypeGeneric, 0)) return;
        var error = Marshal.GetLastWin32Error();
        if (error != ErrorNotFound) throw new Win32Exception(error, "Windows Credential Manager could not remove the show secret");
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct Credential
    {
        public uint Flags;
        public int Type;
        public IntPtr TargetName;
        public IntPtr Comment;
        public System.Runtime.InteropServices.ComTypes.FILETIME LastWritten;
        public uint CredentialBlobSize;
        public IntPtr CredentialBlob;
        public int Persist;
        public uint AttributeCount;
        public IntPtr Attributes;
        public IntPtr TargetAlias;
        public IntPtr UserName;
    }

    [DllImport("advapi32.dll", EntryPoint = "CredReadW", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern bool CredRead(string target, int type, int flags, out IntPtr credential);

    [DllImport("advapi32.dll", EntryPoint = "CredWriteW", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern bool CredWrite(ref Credential credential, int flags);

    [DllImport("advapi32.dll", EntryPoint = "CredDeleteW", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern bool CredDelete(string target, int type, int flags);

    [DllImport("advapi32.dll", SetLastError = true)]
    private static extern void CredFree(IntPtr buffer);
}
