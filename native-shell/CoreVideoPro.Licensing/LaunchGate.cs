namespace CoreVideoPro.Licensing;

/// <summary>What the launch gate decided (contract P4): exactly one of <see cref="Start"/>, <see cref="RenewThenDecide"/>, <see cref="SignIn"/>.</summary>
public abstract record LaunchDecision
{
    private LaunchDecision()
    {
    }

    /// <summary>Start the Studio with <paramref name="Licence"/>.</summary>
    public sealed record Start(LaunchLicence Licence) : LaunchDecision;

    /// <summary>The stored lease does not verify (<paramref name="Reason"/>) but a refresh credential exists: renew (up to 10 s), then decide again.</summary>
    public sealed record RenewThenDecide(string Reason) : LaunchDecision;

    /// <summary>No licence at launch: the sign-in screen, with <paramref name="Reason"/> (a short code, never a secret).</summary>
    public sealed record SignIn(string Reason) : LaunchDecision;
}

/// <summary>
/// The licence decision at launch (contract P4, docs/reference/cvp-licence.md). It reads only what it is handed, never the network, and
/// never throws. The app calls it through <see cref="LicenceService.DecideLaunchAsync"/>, which takes the account lock, settles an
/// interrupted R40 first and does the renewal of <see cref="LaunchDecision.RenewThenDecide"/> through its one rotation.
/// </summary>
public static class LaunchGate
{
    /// <summary>
    /// The decision, in this order:
    /// <list type="number">
    /// <item>not <paramref name="enforced"/> (a dev build): <c>Start(NotEnforced)</c>, without calling <paramref name="load"/> or
    /// <paramref name="keys"/>;</item>
    /// <item><paramref name="issuer"/> (the configured platform origin) is not exactly <see cref="LicenceService.ProductionOrigin"/>:
    /// <c>SignIn("non-production-origin")</c>, whatever the lease says (L1 landing ruling C1), without reading the account;</item>
    /// <item>the account: <c>account-unreadable</c>, <c>no-account</c>, <c>origin-changed</c> (saved under another origin),
    /// <c>wrong-product</c> (not a Pro account);</item>
    /// <item>a dropped credential: <c>SignIn</c> with the persisted <c>signed_out_reason</c> (<c>revoked</c>, <c>org-suspended</c>,
    /// <c>signed-out</c>) whatever the lease, or the lease's problem when no reason was persisted;</item>
    /// <item><c>key-missing</c> when the machine key will not open;</item>
    /// <item>the lease, offline on <paramref name="nowS"/> against <paramref name="bundled"/> plus <paramref name="cached"/> (the JWKS
    /// cache of this origin only, <see cref="AccountStore.LoadJwksCache"/>): <c>Start(Licensed|Trial)</c>, else
    /// <c>RenewThenDecide(problem)</c>.</item>
    /// </list>
    /// </summary>
    public static LaunchDecision Decide(bool enforced, Func<AccountLoad> load, IMachineKeyStore keys, Jwks bundled, Jwks? cached, string issuer, long nowS)
    {
        if (!enforced) return new LaunchDecision.Start(LaunchLicence.NotEnforced);
        if (!string.Equals(issuer, LicenceService.ProductionOrigin, StringComparison.Ordinal)) return new LaunchDecision.SignIn("non-production-origin");

        AccountLoad loaded;
        try
        {
            loaded = load();
        }
        catch (Exception)
        {
            return new LaunchDecision.SignIn("account-unreadable");
        }
        if (loaded.Unreadable is not null) return new LaunchDecision.SignIn("account-unreadable");
        if (loaded.State is not { } state) return new LaunchDecision.SignIn("no-account");
        if (!string.Equals(state.Origin, issuer, StringComparison.Ordinal)) return new LaunchDecision.SignIn("origin-changed");
        if (state.Product != LicenceService.Product) return new LaunchDecision.SignIn("wrong-product");

        IMachineKey? key;
        try
        {
            key = keys.Open(state.KeyName);
        }
        catch (Exception)
        {
            key = null;
        }

        if (state.Refresh is null)
        {
            // The platform signed this machine out (or the credential was dropped): the next launch asks for sign-in.
            if (SignedOutReason(state.SignedOutReason) is { } reason) return new LaunchDecision.SignIn(reason);
            if (key is null) return new LaunchDecision.SignIn("key-missing");
            return new LaunchDecision.SignIn(StoredLease.Check(state.Lease, state, key, Jwks.Merge(bundled, cached), issuer, nowS).Problem ?? "signed-out");
        }

        if (key is null) return new LaunchDecision.SignIn("key-missing");
        var check = StoredLease.Check(state.Lease, state, key, Jwks.Merge(bundled, cached), issuer, nowS);
        if (check.Claims is { } claims)
        {
            return new LaunchDecision.Start(new LaunchLicence(claims.Licensed ? LaunchTier.Licensed : LaunchTier.Trial, claims));
        }
        return new LaunchDecision.RenewThenDecide(check.Problem ?? "lease-invalid");
    }

    /// <summary>
    /// The launch reason for a persisted <c>signed_out_reason</c> (P4): a revoked machine (also revoked for refresh reuse) is
    /// <c>revoked</c>, a suspended org <c>org-suspended</c>, anything else <c>signed-out</c>. Null when none was persisted.
    /// </summary>
    internal static string? SignedOutReason(string? persisted) => persisted switch
    {
        null or "" => null,
        "machine-revoked" or "refresh-reuse" => "revoked",
        "org-suspended" => "org-suspended",
        _ => "signed-out",
    };
}

/// <summary>
/// A stored lease checked against the account: the verified claims, or the problem in the launch gate's words (P4).
/// <see cref="EndedAt"/>: for <c>lease-expired</c> only, the lease's <c>expires</c> when everything but the time verified.
/// </summary>
internal sealed record LeaseCheck(LeaseClaims? Claims, string? Problem, long? EndedAt = null);

internal static class StoredLease
{
    /// <summary>
    /// <paramref name="lease"/> verified offline on <paramref name="nowS"/> against <paramref name="jwks"/> (bundled plus this origin's
    /// cache, C1/C2) and this machine's key, with its product, machine and org checked against <paramref name="state"/>. When it does
    /// not verify, the reason: <c>lease-expired</c>, <c>lease-unknown-key</c>, <c>lease-wrong-machine</c> (another machine, org or
    /// key), <c>wrong-product</c>, else <c>lease-invalid</c>. Never throws.
    /// </summary>
    public static LeaseCheck Check(string lease, AccountState state, IMachineKey key, Jwks jwks, string issuer, long nowS)
    {
        try
        {
            var claims = LeaseVerifier.Verify(lease, jwks, issuer, nowS, key.Thumbprint);
            if (claims.Product != LicenceService.Product) return new LeaseCheck(null, "wrong-product");
            if (claims.Machine != state.MachineId || claims.Org != state.Org.Id) return new LeaseCheck(null, "lease-wrong-machine");
            return new LeaseCheck(claims, null);
        }
        catch (TokenException e) when (e.Reason == TokenErrorReason.Expired)
        {
            return new LeaseCheck(null, "lease-expired", EndedAt(lease, state, key, jwks, issuer));
        }
        catch (TokenException e)
        {
            return new LeaseCheck(null, e.Reason switch
            {
                TokenErrorReason.Expired => "lease-expired",
                TokenErrorReason.UnknownKid => "lease-unknown-key",
                TokenErrorReason.WrongMachine => "lease-wrong-machine",
                _ => "lease-invalid",
            });
        }
        catch (Exception)
        {
            return new LeaseCheck(null, "lease-invalid");
        }
    }

    /// <summary>The end of an expired lease that otherwise verifies for this account (checked as at time 0), else null. Never throws.</summary>
    private static long? EndedAt(string lease, AccountState state, IMachineKey key, Jwks jwks, string issuer)
    {
        try
        {
            var claims = LeaseVerifier.Verify(lease, jwks, issuer, 0, key.Thumbprint);
            return claims.Product == LicenceService.Product && claims.Machine == state.MachineId && claims.Org == state.Org.Id ? claims.Expires : null;
        }
        catch (Exception)
        {
            return null;
        }
    }
}
