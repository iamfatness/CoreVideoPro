using CoreVideoPro.Licensing;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// A device sign-in in progress, as the sign-in panel sees it. <see cref="UserCode"/> is for the screen only: it is never logged,
/// never in a snapshot, the control API or a support bundle, and <see cref="ToString"/> redacts it and the address that embeds it.
/// </summary>
public sealed class DeviceSignInSession(string userCode, Uri verificationUri, Uri verificationUriComplete, DateTimeOffset expiresAt,
    Task<SignInResult> completion, Action cancel)
{
    public string UserCode { get; } = userCode;

    /// <summary>The page to open on any device (<c>https://manage.corevideo.io/activate</c>).</summary>
    public Uri VerificationUri { get; } = verificationUri;

    /// <summary>The same page with the code filled in; opened by the panel's button, never shown or logged.</summary>
    public Uri VerificationUriComplete { get; } = verificationUriComplete;

    public DateTimeOffset ExpiresAt { get; } = expiresAt;

    /// <summary>Completes when the sign-in ends; never faults.</summary>
    public Task<SignInResult> Completion { get; } = completion;

    public void Cancel() => cancel();

    public override string ToString() => $"DeviceSignInSession {{ UserCode = <redacted>, VerificationUri = {VerificationUri}, ExpiresAt = {ExpiresAt:O} }}";
}

/// <summary>
/// The licence as the shell's account UI and control node use it: <see cref="LicenceService"/> in the app
/// (<see cref="LicenceServiceAccount"/>), a fake in tests. Every method returns at once to a UI-thread caller (the service hops to
/// the thread pool), and <see cref="Changed"/> is raised off the UI thread: marshal it.
/// </summary>
public interface IAccountLicence
{
    LicenceSnapshot Current { get; }

    /// <summary>False while another CoreVideo Pro on this PC holds the account folder (this process never renews or signs in).</summary>
    bool HoldsAccountLock { get; }

    event Action<LicenceSnapshot>? Changed;

    Task<RenewalOutcome> RenewNowAsync(CancellationToken ct);

    Task<DeviceSignInSession> BeginDeviceSignInAsync(CancellationToken ct);

    Task<SignOutResult> SignOutAsync(bool force, CancellationToken ct);
}

/// <summary>The app's <see cref="IAccountLicence"/>: a thin pass-through to the one <see cref="LicenceService"/>.</summary>
public sealed class LicenceServiceAccount(LicenceService service) : IAccountLicence
{
    private readonly LicenceService _service = service ?? throw new ArgumentNullException(nameof(service));

    public LicenceSnapshot Current => _service.Current;

    public bool HoldsAccountLock => _service.HoldsAccountLock;

    public event Action<LicenceSnapshot>? Changed
    {
        add => _service.Changed += value;
        remove => _service.Changed -= value;
    }

    public Task<RenewalOutcome> RenewNowAsync(CancellationToken ct) => _service.RenewNowAsync(ct);

    public async Task<DeviceSignInSession> BeginDeviceSignInAsync(CancellationToken ct)
    {
        var flow = await _service.BeginDeviceSignInAsync(ct).ConfigureAwait(false);
        return new DeviceSignInSession(flow.UserCode, flow.VerificationUri, flow.VerificationUriComplete, flow.ExpiresAt, flow.Completion, flow.Cancel);
    }

    public Task<SignOutResult> SignOutAsync(bool force, CancellationToken ct) => _service.SignOutAsync(force, ct);
}
