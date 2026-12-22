namespace CoreVideoPro.Licensing;

/// <summary>Another process (a second app instance, a probe or a drill) holds the account folder's <c>.lock</c>. This process must
/// never refresh or write the account (Review Focus 1: a refresh credential presented twice revokes the machine).
/// No inner exception is kept: the OS message names the folder path (and so the Windows user name).</summary>
public sealed class AccountLockedException : Exception
{
    public AccountLockedException() : base("Another CoreVideo Pro process is using this account folder.") { }

    private AccountLockedException(string message) : base(message) { }

    /// <summary>This store does not hold the lock (it never took it, or released it): it may not read the credential or write.</summary>
    internal static AccountLockedException NotHeld() =>
        new("This CoreVideo Pro process does not hold the account folder's lock, so it may not use the refresh credential or write the account.");
}
