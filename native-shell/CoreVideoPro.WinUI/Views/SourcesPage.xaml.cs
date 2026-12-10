using System.Collections.Specialized;
using System.ComponentModel;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Views;

public sealed partial class SourcesPage : UserControl, INotifyPropertyChanged, IEditRevealSurface
{
    public event PropertyChangedEventHandler? PropertyChanged;
    private readonly LoadedViewModelSubscription<StudioViewModel> _subscriptions;
    private bool _scenePickerRestoreScheduled;

    public SourcesPage()
    {
        _subscriptions = new(SubscribeViewModel, UnsubscribeViewModel);
        InitializeComponent();
        SceneCanvasEditor.InteractionCanceled += (_,_)=>Workspace?.CancelGestureCheckpoint();
        SceneCanvasEditor.LayerSelected += (_,layer)=> { if(Workspace is not null)Workspace.Selected=layer; };
        SceneCanvasEditor.PresetRequested += OnCanvasPresetRequested;
        SceneCanvasEditor.LayerChanged += OnCanvasLayerChanged;
        SceneCanvasEditor.InteractionChanged += OnCanvasInteractionChanged;
        Loaded += OnLoaded;
        Unloaded += OnUnloaded;
    }

    public StudioViewModel? ViewModel
    {
        get => (StudioViewModel?)GetValue(ViewModelProperty);
        set => SetValue(ViewModelProperty, value);
    }

    public static readonly DependencyProperty ViewModelProperty =
        DependencyProperty.Register(
            nameof(ViewModel),
            typeof(StudioViewModel),
            typeof(SourcesPage),
            new PropertyMetadata(null, OnViewModelChanged));

    private static void OnViewModelChanged(DependencyObject sender, DependencyPropertyChangedEventArgs args)
    {
        var page = (SourcesPage)sender;
        var viewModel = (StudioViewModel?)args.NewValue;
        page._subscriptions.SetViewModel(viewModel);
        page.SetWorkspace(viewModel);
        page.RefreshSceneCanvasEditor();
    }

    private void OnLoaded(object sender, RoutedEventArgs e)
    {
        // Pages may be removed and reinserted without their ViewModel DP changing.
        // Restore listeners before reading the current scene on every load.
        if(Workspace is null)SetWorkspace(ViewModel);
        _subscriptions.Load(ViewModel);
        RefreshSceneCanvasEditor();
        _editNavigation = ViewModel?.EditNavigation; _editNavigation?.Register(this);
    }

    private EditNavigationService? _editNavigation;
    public CoreVideoPro.Control.EditTargetKind Kind => CoreVideoPro.Control.EditTargetKind.Scene;

    /// <summary>P6: the host already cued the scene; wait for the picker to show it, then scroll and focus it.</summary>
    public async Task<string?> RevealAsync(string sceneId)
    {
        string Refusal() => $"Scene '{sceneId}' did not reach the Scenes list.";
        var clock = System.Diagnostics.Stopwatch.StartNew(); // bounded by elapsed time: low-priority ticks can be starved
        while (clock.ElapsedMilliseconds < 500 && !Equals(ScenePicker.SelectedValue, sceneId))
        {
            var tick = new TaskCompletionSource();
            if (!DispatcherQueue.TryEnqueue(Microsoft.UI.Dispatching.DispatcherQueuePriority.Low, () => tick.TrySetResult())) break;
            await tick.Task;
        }
        if (!Equals(ScenePicker.SelectedValue, sceneId) || ScenePicker.SelectedItem is null) return Refusal();
        UpdateLayout();
        ScenePicker.ScrollIntoView(ScenePicker.SelectedItem);
        UpdateLayout();
        (ScenePicker.ContainerFromItem(ScenePicker.SelectedItem) as ListViewItem)?.Focus(FocusState.Programmatic);
        return null;
    }

    private void OnUnloaded(object sender, RoutedEventArgs e)
    {
        _editNavigation?.Unregister(this); _editNavigation = null;
        if(ViewModel is {} owner&&ReferenceEquals(owner.SceneWorkspace,Workspace))owner.SceneWorkspace=null;
        Workspace?.Dispose();Workspace=null;
        _subscriptions.Unload();
        SceneCanvasEditor.SetCompositeSurface(null);
    }

    private void SubscribeViewModel(StudioViewModel viewModel)
    {
        viewModel.PropertyChanged += OnViewModelPropertyChanged;
        viewModel.PreviewCanvasLayers.CollectionChanged += OnPreviewCanvasLayersChanged;
    }

    private void UnsubscribeViewModel(StudioViewModel viewModel)
    {
        viewModel.PropertyChanged -= OnViewModelPropertyChanged;
        viewModel.PreviewCanvasLayers.CollectionChanged -= OnPreviewCanvasLayersChanged;
    }

    // Every hands-panel row button carries its row in Tag="{x:Bind}": DataContext is not set inside an x:Bind ItemsRepeater
    // template (app check D1, 2026-12-10: the buttons silently did nothing). Never read DataContext in these handlers.
    /// <summary>Link to… opens a flyout built here (no bound Selector); Unlink acts at once. Any failure stays inline in the panel.</summary>
    private void OnMukanaHandLinkClicked(object sender, RoutedEventArgs e)
    {
        try
        {
            if (sender is not FrameworkElement { Tag: ViewModels.MukanaHandRowViewModel row } button || ViewModel is not { } viewModel || row.Pin is not { } pin) return;
            if (row.CanUnlink) { viewModel.UnlinkMukanaPanelist(pin); return; }
            var flyout = new MenuFlyout();
            string? group = null;
            foreach (var choice in viewModel.MukanaLinkChoices())
            {
                if (group is not null && group != choice.Group) flyout.Items.Add(new MenuFlyoutSeparator());
                group = choice.Group;
                var id = choice.Id;
                var item = new MenuFlyoutItem { Text = choice.Label };
                item.Click += (_, _) => { try { viewModel.LinkMukanaPanelist(pin, id); } catch (Exception ex) { LaunchLog.WriteException("mukana-hands: link click failed", ex); } };
                flyout.Items.Add(item);
            }
            if (flyout.Items.Count == 0) flyout.Items.Add(new MenuFlyoutItem { Text = "No sources to link", IsEnabled = false });
            flyout.ShowAt(button);
        }
        catch (Exception ex) { LaunchLog.WriteException("mukana-hands: link picker failed", ex); }
    }

    /// <summary>Pin… opens a flyout built here (no bound Selector): each Zoom participant offers Host, Reader and, when the label
    /// box has text, that label. The edit is saved at once; the panel rebuilds on a later dispatcher turn.</summary>
    private void OnMukanaPinClicked(object sender, RoutedEventArgs e)
    {
        try
        {
            if (sender is not FrameworkElement button || ViewModel is not { } viewModel) return;
            var sceneId = viewModel.PreviewScene.Id;
            var custom = MukanaPinLabelBox.Text?.Trim() ?? "";
            var flyout = new MenuFlyout();
            foreach (var name in viewModel.MukanaPersonChoices())
            {
                var person = name;
                var sub = new MenuFlyoutSubItem { Text = person };
                AutomationProperties.SetAutomationId(sub, "MukanaPinPerson");
                foreach (var label in custom.Length > 0 ? new[] { "Host", "Reader", custom } : new[] { "Host", "Reader" })
                {
                    var chosen = label;
                    var item = new MenuFlyoutItem { Text = "As " + chosen };
                    AutomationProperties.SetAutomationId(item, "MukanaPinAs");
                    item.Click += (_, _) =>
                    {
                        try { if (viewModel.PinHandsPerson(sceneId, chosen, person) && chosen == custom) MukanaPinLabelBox.Text = ""; }
                        catch (Exception ex) { LaunchLog.WriteException("mukana-hands: pin click failed", ex); }
                    };
                    sub.Items.Add(item);
                }
                flyout.Items.Add(sub);
            }
            if (flyout.Items.Count == 0) flyout.Items.Add(new MenuFlyoutItem { Text = "Nobody in the Zoom meeting", IsEnabled = false });
            flyout.ShowAt(button);
        }
        catch (Exception ex) { LaunchLog.WriteException("mukana-hands: pin picker failed", ex); }
    }

    private void OnMukanaAddToWallClicked(object sender, RoutedEventArgs e)
    {
        try
        {
            if (sender is not FrameworkElement button || ViewModel is not { } viewModel) return;
            var flyout = new MenuFlyout();
            foreach (var name in viewModel.MukanaPersonChoices())
            {
                var person = name;
                var item = new MenuFlyoutItem { Text = person };
                AutomationProperties.SetAutomationId(item, "MukanaAddPerson");
                item.Click += (_, _) => { try { viewModel.AddHandsPerson(person); } catch (Exception ex) { LaunchLog.WriteException("mukana-hands: add click failed", ex); } };
                flyout.Items.Add(item);
            }
            if (flyout.Items.Count == 0) flyout.Items.Add(new MenuFlyoutItem { Text = "Nobody in the Zoom meeting", IsEnabled = false });
            flyout.ShowAt(button);
        }
        catch (Exception ex) { LaunchLog.WriteException("mukana-hands: add picker failed", ex); }
    }

    /// <summary>Move up / down reorder the saved pinned list one place; the list rebuilds on a later dispatcher turn (never in the click).</summary>
    private void OnMukanaPinnedMoveUpClicked(object sender, RoutedEventArgs e) => MovePinned(sender, -1);
    private void OnMukanaPinnedMoveDownClicked(object sender, RoutedEventArgs e) => MovePinned(sender, 1);

    private void MovePinned(object sender, int delta)
    {
        try
        {
            if (sender is not FrameworkElement { Tag: MukanaPinnedRowViewModel row } || ViewModel is not { } viewModel) return;
            var sceneId = viewModel.PreviewScene.Id;
            var pinned = viewModel.PreviewScene.DynamicGallery?.PinnedPeople;
            var at = pinned?.FindIndex(p => string.Equals(p.DisplayName, row.DisplayName, StringComparison.Ordinal)) ?? -1;
            if (at < 0) return;
            viewModel.MoveHandsPin(sceneId, row.DisplayName, at + delta);
        }
        catch (Exception ex) { LaunchLog.WriteException("mukana-hands: move click failed", ex); }
    }

    private void OnMukanaUnpinClicked(object sender, RoutedEventArgs e)
    {
        try
        {
            if (sender is not FrameworkElement { Tag: MukanaPinnedRowViewModel row } || ViewModel is not { } viewModel) return;
            viewModel.UnpinHandsPerson(viewModel.PreviewScene.Id, row.DisplayName);
        }
        catch (Exception ex) { LaunchLog.WriteException("mukana-hands: unpin click failed", ex); }
    }

    /// <summary>Unpin for a pinned person, Remove for an added or Mukana person (this question only for Mukana people).</summary>
    private void OnMukanaWallPersonActionClicked(object sender, RoutedEventArgs e)
    {
        try
        {
            if (sender is not FrameworkElement { Tag: MukanaWallPersonViewModel row } || ViewModel is not { } viewModel) return;
            if (row.CanUnpin) viewModel.UnpinHandsPerson(viewModel.PreviewScene.Id, row.Name);
            else if (row.CanRemove) viewModel.RemoveHandsPerson(row.Key);
        }
        catch (Exception ex) { LaunchLog.WriteException("mukana-hands: wall row click failed", ex); }
    }

    private void OnViewModelPropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
        if(e.PropertyName==nameof(StudioViewModel.CanTake))PropertyChanged?.Invoke(this,new(nameof(CanTakeWorkspace)));
        if(e.PropertyName is nameof(StudioViewModel.GalleryBorderShape) or nameof(StudioViewModel.GalleryTileAspect) or nameof(StudioViewModel.GalleryMembershipSummary) or nameof(StudioViewModel.PreviewSceneId))
            foreach(var name in new[]{nameof(RoundedTilesVisibility),nameof(OpaqueWallVisibility),nameof(WallOpacityPercent),nameof(CustomAspectVisibility)})PropertyChanged?.Invoke(this,new(name));
        if (e.PropertyName == nameof(StudioViewModel.SceneItems) && !_scenePickerRestoreScheduled)
        {
            _scenePickerRestoreScheduled = true;
            UiDispatch.Enqueue(DispatcherQueue, Microsoft.UI.Dispatching.DispatcherQueuePriority.Low, () =>
            {
                _scenePickerRestoreScheduled = false;
                if (IsLoaded) ScenePicker.SelectedValue = ViewModel?.PreviewSceneId;
            }, "scene-picker.restore-selection");
        }
        if (e.PropertyName is nameof(StudioViewModel.SceneCanvasCompositeSurface))
        {
            SceneCanvasEditor.SetCompositeSurface(ViewModel?.SceneCanvasCompositeSurface);
            return;
        }
        if (e.PropertyName is nameof(StudioViewModel.PreviewCanvasLayers)
            or nameof(StudioViewModel.HasPreviewSlotEditors)
            or nameof(StudioViewModel.PreviewSceneBackgroundAsset)
            or nameof(StudioViewModel.PreviewSceneId))
        {
            RefreshSceneCanvasEditor();
        }
    }

    private void OnPreviewCanvasLayersChanged(object? sender, NotifyCollectionChangedEventArgs e)
    {
        if (SceneCanvasEditor.IsInteracting)
        {
            return;
        }

        if (e.Action is NotifyCollectionChangedAction.Reset or NotifyCollectionChangedAction.Add
            or NotifyCollectionChangedAction.Remove or NotifyCollectionChangedAction.Replace)
        {
            RefreshSceneCanvasEditor();
        }
    }

    private void RefreshSceneCanvasEditor()
    {
        SceneCanvasEditor.SetCompositeSurface(ViewModel?.SceneCanvasCompositeSurface);
        var layers = ViewModel?.PreviewCanvasLayers.ToList();
        SceneCanvasEditor.SetBackground(ViewModel?.PreviewSceneBackgroundAsset);
        Workspace?.Refresh();
        SceneCanvasEditor.SetLayers(layers, Workspace?.Selected ?? layers?.FirstOrDefault());
    }

    private void OnCanvasPresetRequested(object? sender, string preset) =>
        ViewModel?.ApplyCanvasPreset(preset);

    private void OnLayerSourceComboLoaded(object sender, RoutedEventArgs e)
    {
        if (sender is ComboBox combo)
            RestoreLayerSourceCombo(combo);
    }

    private void OnLayerSourceDropDownOpened(object sender, object e)
    {
        if (sender is ComboBox { Tag: SceneCanvasLayerViewModel layer })
        {Workspace?.Checkpoint();layer.BeginOperatorSourcePick();}
    }

    private void OnLayerSourceDropDownClosed(object sender, object e)
    {
        if (sender is not ComboBox { Tag: SceneCanvasLayerViewModel layer } combo)
            return;
        // Selection has settled; SelectedItem is the pick. End the gesture
        // now so a later ItemsSource rebuild cannot ride the operator flag.
        CommitLayerSourceCombo(combo, operatorGesture: true, added: null);
        layer.EndOperatorSourcePick();
    }

    private void OnLayerSourceSelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        // Tag (x:Bind), not DataContext — null inside the ItemsRepeater.
        // A list rebuild adds the blank placeholder; that is not an operator pick.
        if (sender is not ComboBox { Tag: SceneCanvasLayerViewModel layer } combo)
            return;
        var added = e.AddedItems.Count == 1 ? e.AddedItems[0] as RouteSelectOption : null;
        if (layer.IsOperatorPickingSource)
        {
            CommitLayerSourceCombo(combo, operatorGesture: true, added);
            return;
        }

        LaunchLog.Write(LayerSourceSelectionPolicy.FormatLog(
            layer.LayerIndex, added?.Value ?? combo.SelectedValue as string,
            LayerSourceSelectionPolicy.RefreshIgnoredCause));
        RestoreLayerSourceCombo(combo);
    }

    private void CommitLayerSourceCombo(ComboBox combo, bool operatorGesture, RouteSelectOption? added)
    {
        if (combo.Tag is not SceneCanvasLayerViewModel layer)
            return;
        var option = added;
        if (option is null && combo.SelectedItem is RouteSelectOption selected)
            option = selected;
        if (option is null && combo.SelectedValue is string value)
            option = layer.ParticipantOptions.FirstOrDefault(item => item.Value == value);
        if(operatorGesture)Workspace?.Checkpoint();
        if (layer.TryCommitSourceOption(option, operatorGesture))
        {
            LaunchLog.Write(LayerSourceSelectionPolicy.FormatLog(
                layer.LayerIndex, option?.Value, LayerSourceSelectionPolicy.OperatorCause));
        }
    }

    private void RestoreLayerSourceCombo(ComboBox combo)
    {
        if (combo.Tag is not SceneCanvasLayerViewModel layer)
            return;
        try
        {
            combo.SelectionChanged -= OnLayerSourceSelectionChanged;
            var value = layer.ParticipantId ?? string.Empty;
            if (layer.ParticipantOptions.Any(option => option.Value == value))
                combo.SelectedValue = value;
            combo.SelectionChanged += OnLayerSourceSelectionChanged;
        }
        catch (Exception ex)
        {
            combo.SelectionChanged -= OnLayerSourceSelectionChanged;
            combo.SelectionChanged += OnLayerSourceSelectionChanged;
            LaunchLog.Write($"scene source selection skipped ({ex.GetType().Name}: {ex.Message})");
        }
    }

    private void OnPreviewSceneSelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        // ItemsSource refresh clears selection temporarily. Only a real scene
        // selection may cue preview; a binding reset must never become a Take target.
        if (sender is Microsoft.UI.Xaml.Controls.Primitives.Selector { SelectedValue: string sceneId } &&
            ViewModel is { } viewModel &&
            viewModel.Scenes.Any(scene => string.Equals(scene.Id, sceneId, StringComparison.Ordinal)) &&
            !string.Equals(viewModel.PreviewSceneId, sceneId, StringComparison.Ordinal))
        {
            FlushGraphicEdit();
            viewModel.SelectSceneCommand.Execute(sceneId);
        }
    }

    private void OnCanvasLayerChanged(object? sender, SceneCanvasLayerViewModel layer) =>
        ViewModel?.CommitPreviewCanvasLayer(layer);

    private void OnCanvasInteractionChanged(object? sender, bool isInteracting)
    {
        if(isInteracting)Workspace?.Checkpoint();
        ViewModel?.SetCanvasInteractionActive(isInteracting);
        if (!isInteracting)
        {
            RefreshSceneCanvasEditor();
        }
    }

    // S1 layer primitives: the card buttons live inside an ItemsRepeater
    // DataTemplate, so they reach the page ViewModel's commands through the
    // element's DataContext (the layer VM) here.
    private void OnRemoveLayerClicked(object sender, RoutedEventArgs e)
    {
        if ((sender as FrameworkElement)?.DataContext is SceneCanvasLayerViewModel layer)
        {
            ViewModel?.RemoveCanvasSourceCommand.Execute(layer);
        }
    }

    // S3b: tapping a layer card selects its box on the canvas (the reverse
    // direction — canvas press highlighting the card — flows through
    // SceneCanvasLayerViewModel.IsSelected, set by the editor control).
    private void OnLayerCardTapped(object sender, Microsoft.UI.Xaml.Input.TappedRoutedEventArgs e)
    {
        if ((sender as FrameworkElement)?.DataContext is SceneCanvasLayerViewModel layer)
        {
            SceneCanvasEditor.SelectLayer(layer);
        }
    }

    private void OnMoveLayerForwardClicked(object sender, RoutedEventArgs e)
    {
        if ((sender as FrameworkElement)?.DataContext is SceneCanvasLayerViewModel layer)
        {
            ViewModel?.MoveCanvasSourceForwardCommand.Execute(layer);
        }
    }

    private void OnMoveLayerBackClicked(object sender, RoutedEventArgs e)
    {
        if ((sender as FrameworkElement)?.DataContext is SceneCanvasLayerViewModel layer)
        {
            ViewModel?.MoveCanvasSourceBackCommand.Execute(layer);
        }
    }
}
