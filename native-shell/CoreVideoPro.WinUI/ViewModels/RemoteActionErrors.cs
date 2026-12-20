namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>Remote actions the panel reports on.</summary>
internal enum RemoteAction
{
    LoadSettings,
    ApplySettings,
    SaveSecret,
    Connect,
    Disconnect
}

/// <summary>
/// The one error line under Settings > Remote. An error stays until the operator retries that same
/// action and it succeeds; an unrelated success (a settings save in the background, say) never
/// clears it. The line is plain language; the raw exception goes to launch.log only. Thread-safe.
/// </summary>
internal sealed class RemoteActionErrors
{
    private readonly object _lock = new();
    private RemoteAction? _failed;
    private string _text = "";

    public string Text { get { lock (_lock) return _text; } }

    /// <summary>Records a failure; returns true when the shown line changed.</summary>
    public bool Fail(RemoteAction action)
    {
        lock (_lock)
        {
            var text = PlainText(action);
            var changed = _text != text;
            _failed = action;
            _text = text;
            return changed;
        }
    }

    /// <summary>Clears the line only when the same action that failed now succeeded.</summary>
    public bool Succeed(RemoteAction action)
    {
        lock (_lock)
        {
            if (_failed != action) return false;
            _failed = null;
            _text = "";
            return true;
        }
    }

    internal static string PlainText(RemoteAction action) => action switch
    {
        RemoteAction.SaveSecret => "The show secret was not saved. Check the Show ID and paste the secret again.",
        RemoteAction.Connect => "Connect did not go through. Press Connect to try again.",
        RemoteAction.Disconnect => "Disconnect did not go through. Press Disconnect to try again.",
        RemoteAction.LoadSettings => "The Remote settings could not be loaded. Re-enter them below.",
        _ => "The Remote settings could not be applied. Change a field or press Connect to try again."
    };

    /// <summary>"Open remote.corevideo.io" from the configured site address (host[:port]).</summary>
    internal static string SiteLinkLabel(string siteLink) =>
        Uri.TryCreate(siteLink, UriKind.Absolute, out var uri)
            ? "Open " + (uri.IsDefaultPort ? uri.Host : $"{uri.Host}:{uri.Port}")
            : "Open the gateway site";
}
