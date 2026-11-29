using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Input;

namespace RemoteControl.WinUI;

public sealed partial class MainWindow
{
    private BorderlessWindowChrome? _mainChrome;
    private BorderlessWindowChrome? _desktopChrome;

    private void MainTitleDragRegion_PointerPressed(object sender, PointerRoutedEventArgs e)
    {
        if (!e.GetCurrentPoint(TitleDragRegion).Properties.IsLeftButtonPressed) return;
        e.Handled = true;
        _mainChrome?.BeginMove();
    }

    private void MinimizeMainButton_Click(object sender, RoutedEventArgs e)
    {
        if (_appWindow?.Presenter is OverlappedPresenter presenter) presenter.Minimize();
    }

    private void CloseMainButton_Click(object sender, RoutedEventArgs e) => Close();
}
