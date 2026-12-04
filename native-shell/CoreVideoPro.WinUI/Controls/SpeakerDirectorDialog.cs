using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Controls;

internal static class SpeakerDirectorDialog
{
    internal static async Task ShowForAsync(StudioViewModel studio, XamlRoot root)
    {
        var shot = new TextBlock { TextWrapping = TextWrapping.Wrap };
        var signals = new TextBlock { TextWrapping = TextWrapping.Wrap };
        var guest = new ComboBox { Header = "Show guest", PlaceholderText = "Choose a guest", HorizontalAlignment = HorizontalAlignment.Stretch };
        var pin = new Button { Content = "Hold guest" };
        var follow = new Button { Content = "Resume follow" };
        var sensitivity = Milliseconds("Speech before switch (ms)", 10000, 500);
        var minimum = Milliseconds("Minimum shot (ms)", 30000, 2000);
        var reserveHost = new CheckBox { Content = "Always exclude the guest on Input 1 (host)", IsChecked = studio.ReserveHostInput };
        var exclusions = new ComboBox { Header = "Exclude from active speaker", PlaceholderText = "Choose a meeting guest",
            HorizontalAlignment = HorizontalAlignment.Stretch };
        var toggleExclusion = new Button { Content = "Exclude guest" };
        var excludedNames = new TextBlock { TextWrapping = TextWrapping.Wrap };
        var apply = new Button { Content = "Apply timing" };
        var info = new TextBlock { TextWrapping = TextWrapping.Wrap };
        var timing = new Grid { ColumnSpacing = 12 };
        timing.ColumnDefinitions.Add(new ColumnDefinition());
        timing.ColumnDefinitions.Add(new ColumnDefinition());
        Grid.SetColumn(minimum, 1);
        timing.Children.Add(sensitivity);
        timing.Children.Add(minimum);
        var actions = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
        actions.Children.Add(pin);
        actions.Children.Add(follow);
        var body = new StackPanel { Spacing = 10 };
        foreach (var item in new UIElement[] { new TextBlock { Text = "Controls all active-speaker layers, including Program.", TextWrapping = TextWrapping.Wrap },
                     shot, signals, guest, actions, reserveHost, exclusions, toggleExclusion, excludedNames, timing, apply, info })
            body.Children.Add(item);
        var dialog = new ContentDialog { XamlRoot = root, Title = "Speaker director", CloseButtonText = "Close",
            Content = new ScrollViewer { Content = body, MaxHeight = Math.Max(200, root.Size.Height - 175) } };
        long pending = 0;
        long sentAt = 0;
        string? lastEpoch = null;
        IReadOnlyList<StudioViewModel.SpeakerGuest> choices = [];
        IReadOnlyList<StudioViewModel.SpeakerGuest> exclusionChoices = [];
        bool refreshing = false;
        void Refresh()
        {
            if (refreshing) return;
            refreshing = true;
            try
            {
                var snapshot = studio.SpeakerSnapshot;
                var state = snapshot?.SpeakerControl;
                var ready = snapshot?.MeetingState == "in_meeting" && state is not null;
                var available = studio.SpeakerGuests(snapshot);
                if (!available.SequenceEqual(choices))
                {
                    var selected = guest.SelectedItem;
                    choices = available;
                    guest.ItemsSource = choices;
                    guest.SelectedItem = selected is StudioViewModel.SpeakerGuest old ? choices.FirstOrDefault(p => p == old) : null;
                }
                var people = StudioViewModel.ExclusionGuests(snapshot);
                if (!people.SequenceEqual(exclusionChoices))
                {
                    var selection = exclusions.SelectedItem;
                    exclusionChoices = people;
                    exclusions.ItemsSource = people;
                    exclusions.SelectedItem = selection is StudioViewModel.SpeakerGuest old ? people.FirstOrDefault(p => p == old) : null;
                }
                var selectedId = (exclusions.SelectedItem as StudioViewModel.SpeakerGuest)?.Id;
                var isExcluded = snapshot?.Participants.Any(p => p.UserId == selectedId && p.DirectorExcluded) == true;
                var reserved = studio.ReservedSpeakerParticipants().Contains(selectedId);
                toggleExclusion.Content = reserved ? "Reserved host input" : isExcluded ? "Allow guest" : "Exclude guest";
                toggleExclusion.IsEnabled = ready && !reserved && pending == 0 && selectedId is not null;
                var names = snapshot?.Participants.Where(p => p.DirectorExcluded && p.IsMe != true &&
                    !string.Equals(p.Role, "host", StringComparison.OrdinalIgnoreCase)).Select(p => p.DisplayName).ToList();
                excludedNames.Text = names is { Count: > 0 } ? "Excluded this meeting: " + string.Join(", ", names) :
                    "The Zoom host and this station are always excluded.";
                string Name(string? id) => string.IsNullOrEmpty(id) ? "—" :
                    snapshot?.Participants.FirstOrDefault(p => p.UserId == id)?.DisplayName ?? id;
                var direction = state switch
                {
                    { HeldGuest.Length: > 0 } => "Manual hold",
                    { Candidate.Length: > 0 } => "Evaluating speaker",
                    { DirectedSpeaker.Length: > 0 } => "Following",
                    _ => "Waiting for a speaker"
                };
                shot.Text = ready ? $"Directed: {Name(state!.DirectedSpeaker)} · {direction}" :
                    snapshot?.MeetingState == "in_meeting" ? "Speaker direction is unavailable on this media core." :
                    "Join Zoom to choose guests and set timing. You can reserve Input 1 now.";
                signals.Text = ready ? $"Zoom reports: {Name(state!.RawSpeaker)}   Candidate: {Name(state.Candidate)}   Previous: {Name(state.LastSpeaker)}" : "";
                signals.Visibility = ready ? Visibility.Visible : Visibility.Collapsed;
                guest.IsEnabled = ready && available.Count > 0;
                exclusions.IsEnabled = ready && people.Count > 0;
                sensitivity.IsEnabled = minimum.IsEnabled = ready;
                if (lastEpoch != snapshot?.RosterEpoch)
                {
                    pending = 0;
                    info.Text = "";
                    if (ready) { sensitivity.Value = state!.SensitivityMs; minimum.Value = state.HoldMs; }
                    lastEpoch = snapshot?.RosterEpoch;
                }
                if (ready && pending != 0 && state!.Serial >= pending)
                {
                    info.Text = state.Serial != pending ? "A newer director request took precedence." :
                        string.IsNullOrEmpty(state.Error) ? "Applied." : state.Error;
                    pending = 0;
                }
                if (pending != 0 && Environment.TickCount64 - sentAt > 10000)
                {
                    info.Text = "No acknowledgment. Check the directed shot before trying again.";
                    pending = 0;
                }
                info.Visibility = string.IsNullOrEmpty(info.Text) ? Visibility.Collapsed : Visibility.Visible;
                pin.IsEnabled = ready && studio.ZoomCaptureSubscribed && pending == 0 && guest.SelectedItem is not null;
                follow.IsEnabled = ready && pending == 0 && !string.IsNullOrEmpty(state?.HeldGuest);
                apply.IsEnabled = ready && pending == 0;
            }
            finally { refreshing = false; }
        }
        void Send(string action)
        {
            if (action == "timing" && (!double.IsFinite(sensitivity.Value) || !double.IsFinite(minimum.Value)))
            {
                info.Text = "Enter a number for both timing values.";
                return;
            }
            sentAt = Environment.TickCount64;
            var selected = action is "exclude" or "include" ? exclusions.SelectedItem : guest.SelectedItem;
            pending = studio.RequestSpeakerControl(action, selected as StudioViewModel.SpeakerGuest,
                action == "timing" ? (int)sensitivity.Value : 0, action == "timing" ? (int)minimum.Value : 0);
            info.Text = pending > 0 ? "Waiting for the director…" : "Meeting or guest changed. Select a current show guest.";
            Refresh();
        }
        void ReserveHostChanged(object sender, RoutedEventArgs args)
        {
            studio.SetReserveHostInput(reserveHost.IsChecked == true);
            Refresh();
        }
        reserveHost.Checked += ReserveHostChanged;
        reserveHost.Unchecked += ReserveHostChanged;
        exclusions.SelectionChanged += (_, _) => Refresh();
        toggleExclusion.Click += (_, _) =>
        {
            if (exclusions.SelectedItem is StudioViewModel.SpeakerGuest selected)
                Send(studio.SpeakerSnapshot?.Participants.Any(p => p.UserId == selected.Id && p.DirectorExcluded) == true
                    ? "include" : "exclude");
        };
        guest.SelectionChanged += (_, _) => Refresh();
        pin.Click += (_, _) => Send("hold");
        follow.Click += (_, _) => Send("follow");
        apply.Click += (_, _) => Send("timing");
        var timer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(350) };
        timer.Tick += (_, _) => Refresh();
        Refresh();
        timer.Start();
        try { await dialog.ShowAsync(); }
        finally { timer.Stop(); }
    }

    private static NumberBox Milliseconds(string label, double maximum, double initial) =>
        new() { Header = label, Minimum = 0, Maximum = maximum, Value = initial, SmallChange = 100,
            SpinButtonPlacementMode = NumberBoxSpinButtonPlacementMode.Compact };
}
