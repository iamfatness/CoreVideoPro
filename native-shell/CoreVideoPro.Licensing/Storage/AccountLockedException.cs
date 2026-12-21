namespace CoreVideoPro.Licensing;

/// <summary>Another process (a second app instance, a probe or a drill) holds the account folder's <c>.lock</c>. This process must
/// never refresh or write the account (Review Focus 1: a refresh credential presented twice revokes the machine).</summary>
public sealed class AccountLockedException(Exception? inner = null)
    : Exception("Another CoreVideo Pro process is using this account folder.", inner);
