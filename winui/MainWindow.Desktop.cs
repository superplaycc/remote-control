using Microsoft.UI;
using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Windows.Graphics;

namespace RemoteControl.WinUI;

public sealed partial class MainWindow
{
    private Window? _desktopWindow;
    private AppWindow? _desktopAppWindow;
    private XamlRoot? _desktopXamlRoot;
    private bool _closingDesktopForSession;
    private bool _mainClosing;

    private void OpenDesktopButton_Click(object sender, RoutedEventArgs e)
    {
        EnsureDesktopWindow();
        _desktopWindow?.Activate();
    }

    private void EnsureDesktopWindow()
    {
        if (_desktopWindow is not null || !_authorized || _accessRole != "controller" ||
            _mainClosing || _stopping || _requestedOffline)
        {
            if (_authorized && _accessRole == "controller")
                AddLog($"远程桌面窗口未启动（窗口已存在或状态不允许）：closing={_mainClosing}, stopping={_stopping}, offline={_requestedOffline}");
            return;
        }

        var window = new Window { Title = $"Relay · 远程桌面 · {PeerIdBox.Text.Trim()}" };
        _desktopWindow = window;
        window.Content = DesktopPanel;
        var hwnd = WinRT.Interop.WindowNative.GetWindowHandle(window);
        _desktopAppWindow = AppWindow.GetFromWindowId(Win32Interop.GetWindowIdFromWindow(hwnd));
        SetAppIcon(_desktopAppWindow);
        var scale = Math.Max(1.0, GetDpiForWindow(hwnd) / 96.0);
        var area = DisplayArea.GetFromWindowId(_desktopAppWindow.Id, DisplayAreaFallback.Primary).WorkArea;
        var width = Math.Min((int)(1200 * scale), Math.Max(320, area.Width - 80));
        var height = Math.Min((int)(820 * scale), Math.Max(240, area.Height - 80));
        _desktopAppWindow.Resize(new SizeInt32(width, height));
        _desktopAppWindow.Move(new PointInt32(area.X + (area.Width - width) / 2, area.Y + (area.Height - height) / 2));
        _desktopChrome = new BorderlessWindowChrome(window, _desktopAppWindow, 720, 400);
        _desktopChrome.ConfigureCaption(DesktopTitleDragRegion, MinimizeDesktopButton, DesktopToolbarDragSpacer);
        window.Activated += (_, args) =>
        {
            if (args.WindowActivationState == WindowActivationState.Deactivated) ReleaseInput();
        };
        window.Closed += (_, _) => DesktopWindowClosed(window);
        DesktopPanel.Loaded += DesktopPanel_Loaded;
        window.Activate();
        AddLog("远程桌面窗口已请求显示。");
        UpdateDesktopImageLayout();
    }

    private void DesktopPanel_Loaded(object sender, RoutedEventArgs e)
    {
        DesktopPanel.Loaded -= DesktopPanel_Loaded;
        if (_desktopXamlRoot is not null) _desktopXamlRoot.Changed -= DesktopXamlRoot_Changed;
        _desktopXamlRoot = DesktopPanel.XamlRoot;
        if (_desktopXamlRoot is not null) _desktopXamlRoot.Changed += DesktopXamlRoot_Changed;
        DesktopScrollViewer.ChangeView(0, 0, 1, disableAnimation: true);
        UpdateDesktopImageLayout();
    }

    private void DesktopXamlRoot_Changed(XamlRoot sender, XamlRootChangedEventArgs args) => UpdateDesktopImageLayout();
    private void DesktopScrollViewer_SizeChanged(object sender, SizeChangedEventArgs e) => UpdateDesktopImageLayout();
    private void DesktopScrollViewer_ViewChanged(object sender, ScrollViewerViewChangedEventArgs e) => UpdateDesktopImageLayout();

    private void UpdateDesktopImageLayout()
    {
        if (_desktopWindow is null) return;
        var viewWidth = DesktopScrollViewer.ViewportWidth > 0 ? DesktopScrollViewer.ViewportWidth : DesktopScrollViewer.ActualWidth;
        var viewHeight = DesktopScrollViewer.ViewportHeight > 0 ? DesktopScrollViewer.ViewportHeight : DesktopScrollViewer.ActualHeight;
        if (viewWidth <= 0 || viewHeight <= 0) return;

        RemoteSurface.MinWidth = viewWidth;
        RemoteSurface.MinHeight = viewHeight;
        if (_videoBitmap is null)
        {
            RemoteViewport.HorizontalAlignment = HorizontalAlignment.Left;
            RemoteViewport.VerticalAlignment = VerticalAlignment.Top;
            RemoteViewport.Margin = new Thickness(0);
            RemoteViewport.Width = viewWidth;
            RemoteViewport.Height = viewHeight;
            // Keep the placeholder responsive; the actual video image is assigned
            // an explicit pixel-exact size below once a decoded frame exists.
            RemoteImage.Width = double.NaN;
            RemoteImage.Height = double.NaN;
            RemoteImage.HorizontalAlignment = HorizontalAlignment.Stretch;
            RemoteImage.VerticalAlignment = VerticalAlignment.Stretch;
            return;
        }

        // WinUI sizes are DIPs: dividing by the desktop window's raster scale
        // makes one decoded video pixel occupy exactly one physical display pixel.
        var size = DesktopPixelGeometry.PixelSizeToDip(_videoBitmap.PixelWidth, _videoBitmap.PixelHeight,
            DesktopPanel.XamlRoot?.RasterizationScale ?? 1.0);
        RemoteViewport.Width = size.Width;
        RemoteViewport.Height = size.Height;
        // Never fit or stretch the decoded frame.  The Image receives the exact
        // physical-frame size expressed in DIPs (pixel / raster scale), so every
        // source pixel maps to one physical display pixel at 100% DPI.
        RemoteImage.Width = size.Width;
        RemoteImage.Height = size.Height;
        RemoteImage.HorizontalAlignment = HorizontalAlignment.Left;
        RemoteImage.VerticalAlignment = VerticalAlignment.Top;
        // Snap the image origin as well as its size to physical pixels.
        var raster = DesktopPanel.XamlRoot?.RasterizationScale ?? 1.0;
        RemoteViewport.HorizontalAlignment = HorizontalAlignment.Left;
        RemoteViewport.VerticalAlignment = VerticalAlignment.Top;
        RemoteViewport.Margin = new Thickness(
            Math.Floor(Math.Max(0, viewWidth - size.Width) * raster / 2) / raster,
            Math.Floor(Math.Max(0, viewHeight - size.Height) * raster / 2) / raster, 0, 0);
    }

    private void DesktopWindowClosed(Window window)
    {
        if (!ReferenceEquals(_desktopWindow, window)) return;
        ReleaseInput();
        SendInputSwitch.IsOn = false;
        DesktopPanel.Loaded -= DesktopPanel_Loaded;
        if (_desktopXamlRoot is not null) _desktopXamlRoot.Changed -= DesktopXamlRoot_Changed;
        _desktopXamlRoot = null;
        _desktopChrome?.Dispose();
        _desktopChrome = null;
        window.Content = null;
        _desktopWindow = null;
        _desktopAppWindow = null;
        _isFullscreen = false;
        RestoreDesktopChrome();
        if (!_closingDesktopForSession && !_mainClosing && !_requestedOffline && !_transitioning && !_stopping)
            _ = RecoverIdleAsync(denied: false);
    }

    private void CloseDesktopForSession()
    {
        if (_desktopWindow is null) return;
        _closingDesktopForSession = true;
        try { _desktopWindow.Close(); }
        finally { _closingDesktopForSession = false; }
    }

    private void FullscreenButton_Click(object sender, RoutedEventArgs e) => SetFullscreen(!_isFullscreen);
    private void ExitFullscreenButton_Click(object sender, RoutedEventArgs e) => SetFullscreen(false);
    private void MainRoot_KeyDown(object sender, KeyRoutedEventArgs e)
    {
        if (_desktopWindow is null || e.Key != Windows.System.VirtualKey.F11) return;
        _desktopWindow.Activate();
        SetFullscreen(!_isFullscreen);
        e.Handled = true;
    }

    private void DesktopPanel_KeyDown(object sender, KeyRoutedEventArgs e)
    {
        if (e.Key == Windows.System.VirtualKey.F11)
        {
            SetFullscreen(!_isFullscreen);
            e.Handled = true;
        }
        else if (e.Key == Windows.System.VirtualKey.Escape)
        {
            SendInputSwitch.IsOn = false;
            ReleaseInput();
            if (_isFullscreen) SetFullscreen(false);
            e.Handled = true;
        }
    }

    private void RestoreDesktopChrome()
    {
        DetachFullscreenToolbar();
        DesktopToolbar.Visibility = Visibility.Visible;
        DesktopPanel.RowDefinitions[0].Height = GridLength.Auto;
        DesktopPanel.RowDefinitions[1].Height = new GridLength(1, GridUnitType.Star);
        DesktopPanel.Padding = new Thickness(0);
        DesktopPanel.RowSpacing = 0;
        FullscreenControls.Visibility = Visibility.Collapsed;
        DesktopTitleDragRegion.Visibility = Visibility.Visible;
        DesktopWindowButtons.Visibility = Visibility.Visible;
        FullscreenWindowButtons.Visibility = Visibility.Collapsed;
        ViewportBorder.Padding = new Thickness(0);
        ViewportBorder.BorderThickness = new Thickness(0);
        ViewportBorder.CornerRadius = new CornerRadius(0);
        FullscreenButton.Content = "全屏 · 100%";
    }

    private void SetFullscreen(bool enabled)
    {
        if (_desktopAppWindow is null || enabled == _isFullscreen) return;
        ReleaseInput();
        _isFullscreen = enabled;
        if (enabled)
        {
            if (_desktopAppWindow.Presenter is OverlappedPresenter overlapped) _preFullscreenState = overlapped.State;
            DesktopTitleDragRegion.Visibility = Visibility.Collapsed;
            DesktopWindowButtons.Visibility = Visibility.Collapsed;
            FullscreenWindowButtons.Visibility = Visibility.Visible;
            DesktopPanel.RowDefinitions[0].Height = new GridLength(0);
            DesktopPanel.RowDefinitions[1].Height = new GridLength(1, GridUnitType.Star);
            DesktopPanel.Padding = new Thickness(0);
            DesktopPanel.RowSpacing = 0;
            ViewportBorder.Padding = new Thickness(0);
            ViewportBorder.BorderThickness = new Thickness(0);
            ViewportBorder.CornerRadius = new CornerRadius(0);
            _desktopAppWindow.SetPresenter(AppWindowPresenterKind.FullScreen);
            AttachFullscreenToolbar();
        }
        else
        {
            _desktopAppWindow.SetPresenter(AppWindowPresenterKind.Overlapped);
            if (_desktopAppWindow.Presenter is OverlappedPresenter borderless) borderless.SetBorderAndTitleBar(false, false);
            RestoreDesktopChrome();
            if (_preFullscreenState == OverlappedPresenterState.Maximized && _desktopAppWindow.Presenter is OverlappedPresenter restored)
                restored.Maximize();
        }
        DesktopScrollViewer.ChangeView(0, 0, 1, disableAnimation: true);
        UpdateDesktopImageLayout();
        _dispatcher.TryEnqueue(UpdateDesktopImageLayout);
        RemoteViewport.Focus(FocusState.Programmatic);
    }

    private void MinimizeFullscreenButton_Click(object sender, RoutedEventArgs e)
    {
        SetFullscreen(false);
        if (_desktopAppWindow?.Presenter is OverlappedPresenter overlapped) overlapped.Minimize();
    }

    private void CloseFullscreenButton_Click(object sender, RoutedEventArgs e) => _desktopWindow?.Close();
}


