using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using CoreVideoPro.Licensing;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

public enum DeviceSignInStage
{
    /// <summary>Asking the platform for a code (R37).</summary>
    Requesting,

    /// <summary>The code is on screen; waiting for approval at /activate (R38 polling).</summary>
    Waiting,

    Expired,
    Denied,

    /// <summary>The platform did not answer (timeout, transport, 5xx).</summary>
    Unreachable,

    /// <summary>Another CoreVideo Pro on this PC holds the account folder.</summary>
    Locked,

    Failed,
    SignedIn,
    Cancelled,
}

/// <summary>
/// The model behind <c>DeviceSignInPanel</c> (Settings → Account and the launch sign-in window, Task 10). One attempt at a time:
/// <see cref="Start"/> (and <c>Get a new code</c>) cancels the previous one. Every property is written through the injected
/// <c>post</c> (the UI dispatcher in the app), never from a worker thread. The user code lives in <see cref="UserCode"/> for the
/// screen only: it is never logged, and <see cref="ToString"/> does not print it.
/// </summary>
public sealed partial class DeviceSignInFlow : ObservableObject
{
    public const string WaitingText = "Waiting for approval…";

    private readonly IAccountLicence _licence;
    private readonly Action<Action> _post;
    private readonly Func<string, Task> _open;
    private readonly object _gate = new();
    private int _generation;
    private CancellationTokenSource? _cancel;
    private DeviceSignInSession? _session;
    private Uri? _activateComplete;
    private readonly TimeZoneInfo _zone;
    private readonly System.Globalization.CultureInfo _culture;
    private DateTimeOffset? _expiresAt;

    /// <summary>Within this long of the code's end, the expiry line turns to the warning tone (design review S7).</summary>
    public static readonly TimeSpan ExpiryWarning = TimeSpan.FromSeconds(60);

    public DeviceSignInFlow(IAccountLicence licence, Uri origin, Action<Action> post, Func<string, Task>? open = null,
        TimeZoneInfo? zone = null, System.Globalization.CultureInfo? culture = null)
    {
        _zone = zone ?? TimeZoneInfo.Local;
        _culture = culture ?? System.Globalization.CultureInfo.CurrentCulture;
        _licence = licence ?? throw new ArgumentNullException(nameof(licence));
        _post = post ?? throw new ArgumentNullException(nameof(post));
        _open = open ?? ExternalUriLauncher.OpenAsync;
        ActivateAddress = $"{AccountText.Host(origin)}/activate";
    }

    /// <summary>Raised (through <c>post</c>) once, when the new account is saved.</summary>
    public event Action? SignedIn;

    [ObservableProperty] private DeviceSignInStage stage = DeviceSignInStage.Requesting;
    [ObservableProperty] private string userCode = "";
    [ObservableProperty] private string statusLine = "Getting a code…";
    [ObservableProperty] private bool codeVisible;
    [ObservableProperty] private bool canGetNewCode;
    [ObservableProperty] private bool canOpenActivate;
    [ObservableProperty] private bool isWorking = true;

    /// <summary>An ending that is not success: the status shows in the warning tone and Get a new code leads (S10).</summary>
    [ObservableProperty] private bool isProblem;

    /// <summary>Getting or showing a code: the Open button and the any-device line apply (S10).</summary>
    [ObservableProperty] private bool showActivate = true;

    /// <summary><c>Code expires at 10:15 PM</c> while a code is shown; <see cref="ExpirySoon"/> in its last minute (S7).</summary>
    [ObservableProperty] private string expiryLine = "";
    [ObservableProperty] private bool expirySoon;

    /// <summary>The code spelled for a screen reader (<c>Sign-in code B C D F, G H J K</c>), so letters are not read as a word (S11).</summary>
    [ObservableProperty] private string userCodeSpoken = "";

    /// <summary>
    /// <c>verification_uri_complete</c> while a code is shown, for the QR beside the code (Task 10, design review S8); empty
    /// otherwise. It embeds the code: drawn on screen only, never logged.
    /// </summary>
    [ObservableProperty] private string qrPayload = "";
    [ObservableProperty, NotifyPropertyChangedFor(nameof(OpenActivateLabel))] private string activateAddress = "";

    /// <summary><c>Open manage.corevideo.io/activate</c> (the address the platform named, so a dev origin reads as itself).</summary>
    public string OpenActivateLabel => $"Open {ActivateAddress}";


    /// <summary>The attempt in progress, for tests.</summary>
    internal Task Attempt { get; private set; } = Task.CompletedTask;

    /// <summary>Starts a new attempt, cancelling any earlier one. Call on the UI thread.</summary>
    public void Start()
    {
        CancellationTokenSource cancel;
        DeviceSignInSession? previous;
        int generation;
        lock (_gate)
        {
            _cancel?.Cancel();
            _cancel?.Dispose();
            _cancel = cancel = new CancellationTokenSource();
            previous = _session;
            _session = null;
            _activateComplete = null;
            generation = ++_generation;
        }
        previous?.Cancel();
        _post(() => Show(DeviceSignInStage.Requesting, "Getting a code…", code: "", canGetNewCode: false, canOpen: false, working: true));
        Attempt = RunAsync(generation, cancel.Token);
    }

    /// <summary>Stops the attempt (the dialog closed). The service deletes the unused key; the old account is untouched.</summary>
    public void Cancel()
    {
        DeviceSignInSession? session;
        lock (_gate)
        {
            _generation++;
            _cancel?.Cancel();
            session = _session;
            _session = null;
            _activateComplete = null;
        }
        session?.Cancel();
        // The code is useless now: take it off the screen (and out of this model).
        _post(() =>
        {
            UserCode = "";
            UserCodeSpoken = "";
            ExpiryLine = "";
            CodeVisible = false;
            CanOpenActivate = false;
        });
    }

    [RelayCommand]
    private void GetNewCode() => Start();

    [RelayCommand]
    private async Task OpenActivateAsync()
    {
        Uri? target;
        lock (_gate) target = _activateComplete;
        if (target is null) return;
        try
        {
            await _open(target.AbsoluteUri);
        }
        catch (Exception ex)
        {
            // The address embeds the code: log the type only.
            LaunchLog.Write($"licence: could not open the activation page ({ex.GetType().Name})");
            _post(() => StatusLine = "Couldn't open a browser."); // the address is on the button and in the QR (design review Must 3)
        }
    }

    private async Task RunAsync(int generation, CancellationToken ct)
    {
        DeviceSignInSession session;
        try
        {
            session = await _licence.BeginDeviceSignInAsync(ct).ConfigureAwait(false);
        }
        catch (OperationCanceledException)
        {
            Finish(generation, DeviceSignInStage.Cancelled, "Sign-in cancelled.");
            return;
        }
        catch (AccountLockedException)
        {
            Finish(generation, DeviceSignInStage.Locked, "Another CoreVideo Pro on this PC is using the account.");
            return;
        }
        catch (PlatformException e) when (e.Transport || e.Status >= 500)
        {
            Finish(generation, DeviceSignInStage.Unreachable, Unreachable());
            return;
        }
        catch (PlatformException e)
        {
            Finish(generation, DeviceSignInStage.Failed, "Sign-in didn't start.");
            return;
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"licence: sign-in did not start ({ex.GetType().Name})");
            Finish(generation, DeviceSignInStage.Failed, "Sign-in didn't start.");
            return;
        }

        lock (_gate)
        {
            if (generation != _generation)
            {
                session.Cancel();
                return;
            }
            _session = session;
            _activateComplete = session.VerificationUriComplete;
        }
        var address = $"{AccountText.Host(session.VerificationUri)}{session.VerificationUri.AbsolutePath}";
        _post(() =>
        {
            if (!IsCurrent(generation)) return;
            ActivateAddress = address;
            _expiresAt = session.ExpiresAt;
            Show(DeviceSignInStage.Waiting, WaitingText, session.UserCode, canGetNewCode: false, canOpen: true, working: true);
            QrPayload = session.VerificationUriComplete.AbsoluteUri;
            UpdateExpiry(DateTimeOffset.UtcNow);
        });

        SignInResult result;
        try
        {
            result = await session.Completion.ConfigureAwait(false);
        }
        catch (Exception)
        {
            result = new SignInResult(SignInStatus.Failed, "internal-error");
        }

        switch (result.Status)
        {
            case SignInStatus.SignedIn:
                Finish(generation, DeviceSignInStage.SignedIn, "Signed in.");
                break;
            case SignInStatus.Expired:
                Finish(generation, DeviceSignInStage.Expired, "This code expired.");
                break;
            case SignInStatus.Denied:
                Finish(generation, DeviceSignInStage.Denied, "Sign-in was declined.");
                break;
            case SignInStatus.Cancelled:
                Finish(generation, DeviceSignInStage.Cancelled, "Sign-in cancelled.");
                break;
            default:
                if (IsNetwork(result.Reason)) Finish(generation, DeviceSignInStage.Unreachable, Unreachable());
                else if (result.Reason == "account-locked") Finish(generation, DeviceSignInStage.Locked, "Another CoreVideo Pro on this PC is using the account.");
                else Finish(generation, DeviceSignInStage.Failed, "Sign-in didn't finish.");
                break;
        }
    }

    private string Unreachable() => $"Couldn't reach {ActivateAddress.Split('/')[0]}.";

    private static bool IsNetwork(string? reason) =>
        reason is "timeout" or "transport" || (reason is not null && reason.StartsWith("http-5", StringComparison.Ordinal));

    private bool IsCurrent(int generation)
    {
        lock (_gate) return generation == _generation;
    }

    private void Finish(int generation, DeviceSignInStage stage, string line)
    {
        _post(() =>
        {
            if (!IsCurrent(generation)) return;
            var done = stage == DeviceSignInStage.SignedIn;
            // The code is useless once the attempt ended: take it off the screen.
            Show(stage, line, code: "", canGetNewCode: !done && stage != DeviceSignInStage.Cancelled, canOpen: false, working: false);
            lock (_gate)
            {
                _session = null;
                _activateComplete = null;
            }
            if (done) SignedIn?.Invoke();
        });
    }

    private void Show(DeviceSignInStage stage, string line, string code, bool canGetNewCode, bool canOpen, bool working)
    {
        Stage = stage;
        StatusLine = line;
        UserCode = code;
        CodeVisible = code.Length > 0;
        CanGetNewCode = canGetNewCode;
        CanOpenActivate = canOpen;
        IsWorking = working;
        IsProblem = stage is not (DeviceSignInStage.Requesting or DeviceSignInStage.Waiting or DeviceSignInStage.SignedIn or DeviceSignInStage.Cancelled);
        ShowActivate = stage is DeviceSignInStage.Requesting or DeviceSignInStage.Waiting;
        UserCodeSpoken = Spoken(code);
        if (code.Length == 0)
        {
            QrPayload = "";
            _expiresAt = null;
            ExpiryLine = "";
            ExpirySoon = false;
        }
    }

    /// <summary>Refreshes the expiry line (the panel calls it every few seconds on the UI thread).</summary>
    public void UpdateExpiry(DateTimeOffset now)
    {
        if (_expiresAt is not { } end || !CodeVisible)
        {
            ExpiryLine = "";
            ExpirySoon = false;
            return;
        }
        ExpiryLine = $"Code expires at {TimeZoneInfo.ConvertTime(end, _zone).ToString("t", _culture)}";
        ExpirySoon = end - now <= ExpiryWarning;
    }

    /// <summary><c>Sign-in code B C D F, G H J K</c>.</summary>
    public static string Spoken(string code) =>
        code.Length == 0 ? "" : "Sign-in code " + string.Join(", ", code.Split('-').Select(part => string.Join(" ", part.ToCharArray())));

    public override string ToString() => $"DeviceSignInFlow {{ Stage = {Stage}, UserCode = <redacted>, QrPayload = <redacted> }}";
}
