using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Animation;
using System.Runtime.InteropServices;

namespace RemoteControl.WinUI;

public sealed partial class MainWindow
{
    private DispatcherTimer? _fullscreenHideTimer;
    private DispatcherTimer? _fullscreenPointerTimer;
    private Storyboard? _fullscreenToolbarAnimation;
    private bool _fullscreenToolbarPointerWithin;
    private bool _fullscreenResolutionOpen;
    private bool _fullscreenToolbarShown;

    private void AttachFullscreenToolbar()
    {
        StopFullscreenToolbarMotion();
        DesktopPanel.Children.Remove(DesktopToolbar);
        Grid.SetRow(DesktopToolbar, 0);
        FullscreenToolbarHost.Children.Add(DesktopToolbar);
        DesktopToolbar.HorizontalAlignment = HorizontalAlignment.Center;
        // Keep the one-line fullscreen toolbar wide enough for file transfer,
        // resolution, input and window controls without wrapping.
        DesktopToolbar.Width = 900;
        DesktopToolbar.Visibility = Visibility.Visible;
        DesktopToolbar.CornerRadius = new CornerRadius(16);
        DesktopToolbar.Padding = new Thickness(12, 6, 12, 6);
        DesktopToolbarSpacerColumn.Width = new GridLength(0);
        DesktopToolbarLayout.HorizontalAlignment = HorizontalAlignment.Center;
        FullscreenWindowButtons.Visibility = Visibility.Visible;
        FullscreenButton.Content = "退出全屏";
        AutomationProperties.SetName(FullscreenButton, "退出远端桌面全屏");
        FullscreenControls.Visibility = Visibility.Visible;
        FullscreenControls.UpdateLayout();
        _fullscreenToolbarPointerWithin = false;
        _fullscreenResolutionOpen = false;
        SetFullscreenToolbarVisible(false, animate: false);
        StartFullscreenPointerTracking();
    }

    private void DetachFullscreenToolbar()
    {
        StopFullscreenToolbarMotion();
        RemoteResolutionBox.IsDropDownOpen = false;
        _fullscreenResolutionOpen = false;
        _fullscreenToolbarPointerWithin = false;
        _fullscreenToolbarShown = false;
        FullscreenToolbarHost.Children.Remove(DesktopToolbar);
        if (!DesktopPanel.Children.Contains(DesktopToolbar)) DesktopPanel.Children.Add(DesktopToolbar);
        // The windowed toolbar occupies the header row; row 1 is reserved for
        // the remote viewport. Leaving it in row 1 overlays the desktop after
        // exiting fullscreen and can make the remote picture appear missing.
        Grid.SetRow(DesktopToolbar, 0);
        DesktopToolbar.CornerRadius = new CornerRadius(16);
        DesktopToolbar.Padding = new Thickness(12, 6, 12, 6);
        DesktopToolbar.Width = double.NaN;
        DesktopToolbar.HorizontalAlignment = HorizontalAlignment.Stretch;
        DesktopToolbarSpacerColumn.Width = new GridLength(1, GridUnitType.Star);
        DesktopToolbarLayout.HorizontalAlignment = HorizontalAlignment.Stretch;
        DesktopToolbar.IsHitTestVisible = true;
        FullscreenToolbarHost.IsHitTestVisible = true;
        FullscreenToolbarTransform.Y = 0;
        FullscreenWindowButtons.Visibility = Visibility.Collapsed;
        FullscreenControls.Visibility = Visibility.Collapsed;
        AutomationProperties.SetItemStatus(FullscreenControls, "hidden");
        AutomationProperties.SetName(FullscreenButton, "切换远端桌面全屏");
    }

    private void StopFullscreenToolbarMotion()
    {
        _fullscreenHideTimer?.Stop();
        _fullscreenPointerTimer?.Stop();
        _fullscreenPointerTimer = null;
        _fullscreenToolbarAnimation?.Stop();
        _fullscreenToolbarAnimation = null;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct NativePoint
    {
        public int X;
        public int Y;
    }

    [DllImport("user32.dll")]
    private static extern bool GetCursorPos(out NativePoint point);

    private void StartFullscreenPointerTracking()
    {
        _fullscreenPointerTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(60) };
        _fullscreenPointerTimer.Tick += FullscreenPointerTimer_Tick;
        _fullscreenPointerTimer.Start();
    }

    private void FullscreenPointerTimer_Tick(object? sender, object e)
    {
        if (!_isFullscreen || _desktopAppWindow is null || !GetCursorPos(out var point)) return;
        var origin = _desktopAppWindow.Position;
        var size = _desktopAppWindow.Size;
        var x = point.X - origin.X;
        var y = point.Y - origin.Y;
        var centerX = size.Width / 2;
        var scale = DesktopPanel.XamlRoot?.RasterizationScale ?? 1.0;
        var toolbarWidth = Math.Max(900, DesktopToolbar.ActualWidth) * scale;
        var toolbarHeight = Math.Max(44, DesktopToolbar.ActualHeight) * scale;
        var withinToolbarX = Math.Abs(x - centerX) <= toolbarWidth / 2;

        if (!_fullscreenToolbarShown)
        {
            if (y >= 0 && y <= Math.Max(14, 14 * scale) && withinToolbarX)
            {
                _fullscreenToolbarPointerWithin = true;
                SetFullscreenToolbarVisible(true);
            }
            return;
        }

        if (y >= 0 && y <= toolbarHeight && withinToolbarX)
        {
            _fullscreenToolbarPointerWithin = true;
            _fullscreenHideTimer?.Stop();
            return;
        }

        _fullscreenToolbarPointerWithin = false;
        if (_fullscreenHideTimer is null || !_fullscreenHideTimer.IsEnabled) ScheduleFullscreenToolbarHide();
    }

    private void SetFullscreenToolbarVisible(bool visible, bool animate = true)
    {
        if (!_isFullscreen) return;
        _fullscreenHideTimer?.Stop();
        if (visible) ReleaseInput();
        var current = FullscreenToolbarTransform.Y;
        _fullscreenToolbarAnimation?.Stop();
        _fullscreenToolbarAnimation = null;
        var target = visible ? 0 : -Math.Max(80, Math.Max(DesktopToolbar.ActualHeight, DesktopToolbar.DesiredSize.Height) + 2);
        FullscreenToolbarTransform.Y = target;
        FullscreenToolbarHost.IsHitTestVisible = visible;
        _fullscreenToolbarShown = visible;
        AutomationProperties.SetItemStatus(FullscreenControls, visible ? "shown" : "hidden");
        FullscreenRevealButton.Visibility = visible ? Visibility.Collapsed : Visibility.Visible;
        // Honour the OS reduced-motion preference. Hit testing changes immediately,
        // so the hidden toolbar cannot consume remote desktop clicks.
        if (animate && new Windows.UI.ViewManagement.UISettings().AnimationsEnabled)
        {
            var motion = new DoubleAnimation
            {
                From = current, To = target, Duration = TimeSpan.FromMilliseconds(160),
                EnableDependentAnimation = true,
                EasingFunction = new CubicEase { EasingMode = EasingMode.EaseOut }
            };
            Storyboard.SetTarget(motion, FullscreenToolbarTransform);
            Storyboard.SetTargetProperty(motion, "Y");
            var storyboard = new Storyboard();
            storyboard.Children.Add(motion);
            _fullscreenToolbarAnimation = storyboard;
            storyboard.Begin();
        }
    }

    private bool FullscreenToolbarHasKeyboardFocus()
    {
        if (DesktopPanel.XamlRoot is null) return false;
        var focused = FocusManager.GetFocusedElement(DesktopPanel.XamlRoot) as DependencyObject;
        if (focused is not Control { FocusState: FocusState.Keyboard }) return false;
        for (var item = focused; item is not null; item = VisualTreeHelper.GetParent(item))
            if (item == FullscreenControls) return true;
        return false;
    }

    private void ScheduleFullscreenToolbarHide()
    {
        if (!_isFullscreen || !_fullscreenToolbarShown) return;
        _fullscreenHideTimer ??= CreateFullscreenHideTimer();
        _fullscreenHideTimer.Stop();
        _fullscreenHideTimer.Start();
    }

    private DispatcherTimer CreateFullscreenHideTimer()
    {
        var timer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(350) };
        timer.Tick += (_, _) =>
        {
            timer.Stop();
            if (_fullscreenToolbarPointerWithin || _fullscreenResolutionOpen ||
                RemoteResolutionBox.IsDropDownOpen || FullscreenToolbarHasKeyboardFocus()) return;
            SetFullscreenToolbarVisible(false);
        };
        return timer;
    }

    private void FullscreenToolbar_PointerEntered(object sender, PointerRoutedEventArgs e)
    {
        _fullscreenToolbarPointerWithin = true;
        SetFullscreenToolbarVisible(true);
    }

    private void FullscreenToolbar_PointerMoved(object sender, PointerRoutedEventArgs e)
    {
        if (!_isFullscreen) return;
        _fullscreenToolbarPointerWithin = true;
        _fullscreenHideTimer?.Stop();
        if (!_fullscreenToolbarShown) SetFullscreenToolbarVisible(true);
    }

    private void FullscreenControls_PointerMoved(object sender, PointerRoutedEventArgs e)
    {
        if (!_isFullscreen || _fullscreenToolbarShown) return;
        var point = e.GetCurrentPoint(FullscreenControls).Position;
        if (point.Y > 16) return;
        _fullscreenToolbarPointerWithin = true;
        SetFullscreenToolbarVisible(true);
    }

    private void FullscreenToolbar_PointerExited(object sender, PointerRoutedEventArgs e)
    {
        _fullscreenToolbarPointerWithin = false;
        ScheduleFullscreenToolbarHide();
    }

    private void FullscreenRevealButton_Click(object sender, RoutedEventArgs e) => SetFullscreenToolbarVisible(true);
    private void FullscreenToolbar_GotFocus(object sender, RoutedEventArgs e)
    {
        if (FullscreenToolbarHasKeyboardFocus()) SetFullscreenToolbarVisible(true);
    }
    private void FullscreenToolbar_LostFocus(object sender, RoutedEventArgs e) => ScheduleFullscreenToolbarHide();
    private void FullscreenResolution_DropDownOpened(object sender, object e)
    {
        _fullscreenResolutionOpen = true;
        if (_isFullscreen) SetFullscreenToolbarVisible(true);
    }
    private void FullscreenResolution_DropDownClosed(object sender, object e)
    {
        _fullscreenResolutionOpen = false;
        ScheduleFullscreenToolbarHide();
    }
}
