using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>
/// Settings → Account (platform phase 2, Task 5): status, organisation, show, licence, renewal, Sign in / Check now / Sign out,
/// and the link to <c>/org</c>. A control of its own so the account-page probe renders it with fake snapshots
/// (<c>--verify-account-page</c>) without a Studio view model. All state is <see cref="AccountViewModel"/>'s.
/// </summary>
public sealed partial class AccountSettingsPanel : UserControl
{
    public AccountSettingsPanel()
    {
        InitializeComponent();
    }

    public AccountViewModel? Account { get; private set; }

    /// <summary>Binds the page to <paramref name="account"/> (once, on the UI thread).</summary>
    public void Attach(AccountViewModel account)
    {
        Account = account ?? throw new ArgumentNullException(nameof(account));
        Bindings.Update();
    }

    public static Visibility VisibleWhen(bool value) => value ? Visibility.Visible : Visibility.Collapsed;

    public static Visibility CollapsedWhen(bool value) => value ? Visibility.Collapsed : Visibility.Visible;

    /// <summary>The muted last-check line: shown when there is one and it is not a problem.</summary>
    public static Visibility VisibleWhenOk(string? text, bool problem) => !problem && !string.IsNullOrEmpty(text) ? Visibility.Visible : Visibility.Collapsed;

    public static Visibility VisibleWhenText(string? text) => string.IsNullOrEmpty(text) ? Visibility.Collapsed : Visibility.Visible;
}
