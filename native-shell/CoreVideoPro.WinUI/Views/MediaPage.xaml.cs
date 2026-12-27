using CoreVideoPro.WinUI.Controls;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Views;

public sealed partial class MediaPage : UserControl
{
    public MediaPage()
    {
        InitializeComponent();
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
            typeof(MediaPage),
            new PropertyMetadata(null, OnViewModelChanged));

    // #1670: the import's Convert / Keep original choice is shown over this page.
    private static void OnViewModelChanged(DependencyObject sender, DependencyPropertyChangedEventArgs args)
    {
        var page = (MediaPage)sender;
        if (args.NewValue is StudioViewModel viewModel)
        {
            viewModel.MediaConvertPrompt = new MediaConvertDialog(() => page.XamlRoot);
        }
    }

    // #1670: the clip's menu → Convert.
    private void OnConvertClipClick(object sender, RoutedEventArgs e)
    {
        if ((sender as FrameworkElement)?.Tag is string assetId && ViewModel is { } viewModel)
        {
            viewModel.ConvertMediaAssetForGpuCommand.Execute(assetId);
        }
    }
}
