using System.Runtime.InteropServices;
using System.Numerics;
using Microsoft.UI.Composition;
using Microsoft.UI.Input;
using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Hosting;
using Windows.Graphics;

namespace RemoteControl.WinUI;

// Keep native move/resize behavior while omitting the OS caption and frame.
internal sealed class BorderlessWindowChrome : IDisposable
{
    private readonly IntPtr _hwnd;
    private readonly AppWindow _appWindow;
    private readonly SubclassProc _callback;
    private readonly int _minimumWidth;
    private readonly int _minimumHeight;
    private bool _disposed;
    private readonly Window _window;
    private InputNonClientPointerSource? _nonClientInput;
    private FrameworkElement? _caption;
    private FrameworkElement? _captionButtons;
    private XamlRoot? _captionRoot;
    private FrameworkElement[] _additionalCaptionRegions = [];
    private RectInt32[]? _lastCaptionRects;
    private FrameworkElement? _contentElement;
    private Visual? _contentVisual;
    private RectangleClip? _roundedClip;
    private static readonly UIntPtr SubclassId = new(0x52454C41);

    internal BorderlessWindowChrome(Window window, AppWindow appWindow, int minimumWidth, int minimumHeight)
    {
        _hwnd = WinRT.Interop.WindowNative.GetWindowHandle(window);
        _window = window;
        _appWindow = appWindow;
        _minimumWidth = minimumWidth;
        _minimumHeight = minimumHeight;
        _callback = HandleMessage;
        if (appWindow.Presenter is OverlappedPresenter presenter) presenter.SetBorderAndTitleBar(false, false);
        if (!SetWindowSubclass(_hwnd, _callback, SubclassId, UIntPtr.Zero))
            throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
        SetWindowPos(_hwnd, IntPtr.Zero, 0, 0, 0, 0, 0x0037); // FRAMECHANGED, no move/size/activate/z-order
        // Let DWM provide the antialiased native outer silhouette.
        var cornerPreference = 2; // DWMWCP_ROUND
        _ = DwmSetWindowAttribute(_hwnd, 33, ref cornerPreference, sizeof(int)); // DWMWA_WINDOW_CORNER_PREFERENCE
        if (window.Content is FrameworkElement content)
        {
            _contentElement = content;
            _contentVisual = ElementCompositionPreview.GetElementVisual(content);
            _contentElement.SizeChanged += ContentSizeChanged;
        }
        _appWindow.Changed += AppWindowChanged;
        UpdateContentClip();
    }

    internal void ConfigureCaption(FrameworkElement caption, FrameworkElement firstCaptionButton, params FrameworkElement[] additionalCaptionRegions)
    {
        if (_caption is not null) throw new InvalidOperationException("Caption already configured.");
        _caption = caption;
        _captionButtons = firstCaptionButton;
        _additionalCaptionRegions = additionalCaptionRegions ?? [];
        _nonClientInput = InputNonClientPointerSource.GetForWindowId(_appWindow.Id);
        // Native caption regions are routed before WinUI's child input window,
        // unlike sending WM_NCLBUTTONDOWN after XAML has captured a pointer.
        caption.Loaded += CaptionLoaded;
        caption.LayoutUpdated += CaptionLayoutUpdated;
        foreach (var region in _additionalCaptionRegions)
        {
            region.Loaded += CaptionLoaded;
            region.LayoutUpdated += CaptionLayoutUpdated;
        }
        UpdateCaptionRegion();
    }

    private void CaptionLoaded(object sender, RoutedEventArgs e) => UpdateCaptionRegion();
    private void CaptionLayoutUpdated(object? sender, object e) => UpdateCaptionRegion();
    private void AppWindowChanged(AppWindow sender, AppWindowChangedEventArgs args)
    {
        UpdateCaptionRegion();
        UpdateContentClip();
    }

    private void ContentSizeChanged(object sender, SizeChangedEventArgs args) => UpdateContentClip();
    private void CaptionRootChanged(XamlRoot sender, XamlRootChangedEventArgs args) => UpdateCaptionRegion();

    // Keep an opaque outer frame behind the clipped content. This prevents the
    // rounded antialiased edge from exposing the window host/backdrop color.
    internal void ConfigureContentClipTarget(FrameworkElement target)
    {
        if (_disposed || ReferenceEquals(_contentElement, target)) return;
        if (_contentVisual is not null && ReferenceEquals(_contentVisual.Clip, _roundedClip))
            _contentVisual.Clip = null;
        if (_contentElement is not null) _contentElement.SizeChanged -= ContentSizeChanged;
        _contentElement = target;
        _contentVisual = ElementCompositionPreview.GetElementVisual(target);
        _contentElement.SizeChanged += ContentSizeChanged;
        UpdateContentClip();
    }

    private void UpdateCaptionRegion()
    {
        if (_disposed || _nonClientInput is null || _caption is null || _captionButtons is null) return;
        var root = _caption.XamlRoot;
        if (root != _captionRoot)
        {
            if (_captionRoot is not null) _captionRoot.Changed -= CaptionRootChanged;
            _captionRoot = root;
            if (_captionRoot is not null) _captionRoot.Changed += CaptionRootChanged;
        }
        var regions = new List<RectInt32>();
        if (root is not null && _caption.Visibility == Visibility.Visible &&
            _appWindow.Presenter is OverlappedPresenter presenter && _caption.ActualHeight > 0 &&
            _window.Content is FrameworkElement content && _captionButtons.ActualWidth > 0)
        {
            var scale = root.RasterizationScale;
            var button = _captionButtons.TransformToVisual(content).TransformPoint(new Windows.Foundation.Point(0, 0));
            // Do not consume the resize edges or any custom caption buttons.
            var edge = presenter.State == OverlappedPresenterState.Restored ? 6 * scale : 0;
            AddCaptionRect(_caption, content, scale, edge, button.X * scale, regions);
            foreach (var region in _additionalCaptionRegions)
            {
                if (region.Visibility == Visibility.Visible)
                    AddCaptionRect(region, content, scale, edge, double.PositiveInfinity, regions);
            }
        }
        if (_lastCaptionRects is not null && regions.SequenceEqual(_lastCaptionRects)) return;
        if (regions.Count > 0) _nonClientInput.SetRegionRects(NonClientRegionKind.Caption, regions.ToArray());
        else _nonClientInput.ClearRegionRects(NonClientRegionKind.Caption);
        _lastCaptionRects = regions.ToArray();
    }

    // Clip the complete XAML root with a compositor clip. The Window no longer
    // uses MicaBackdrop, so the antialiased rounded edge cannot reveal a gray
    // backdrop behind the app's own background.
    private void UpdateContentClip()
    {
        if (_disposed || _contentVisual is null) return;
        var rounded = _appWindow.Presenter is OverlappedPresenter presenter &&
            presenter.State == OverlappedPresenterState.Restored;
        if (!rounded)
        {
            _contentVisual.Clip = null;
            _roundedClip?.Dispose();
            _roundedClip = null;
            return;
        }
        _roundedClip ??= _contentVisual.Compositor.CreateRectangleClip();
        var size = _contentVisual.Size;
        if (size.X <= 0 || size.Y <= 0) return;
        _roundedClip.Left = 0;
        _roundedClip.Top = 0;
        _roundedClip.Right = size.X;
        _roundedClip.Bottom = size.Y;
        var radius = new Vector2(24, 24);
        _roundedClip.TopLeftRadius = _roundedClip.TopRightRadius =
            _roundedClip.BottomLeftRadius = _roundedClip.BottomRightRadius = radius;
        _contentVisual.Clip = _roundedClip;
    }

    private static void AddCaptionRect(FrameworkElement element, FrameworkElement content, double scale, double resizeEdge, double rightLimit, List<RectInt32> regions)
    {
        if (element.ActualWidth <= 0 || element.ActualHeight <= 0) return;
        var start = element.TransformToVisual(content).TransformPoint(new Windows.Foundation.Point(0, 0));
        var left = (int)Math.Ceiling(Math.Max(start.X * scale, resizeEdge));
        var top = (int)Math.Ceiling(Math.Max(start.Y * scale, resizeEdge));
        var right = (int)Math.Floor(Math.Min((start.X + element.ActualWidth) * scale, rightLimit));
        var bottom = (int)Math.Floor((start.Y + element.ActualHeight) * scale);
        if (right > left && bottom > top) regions.Add(new RectInt32(left, top, right - left, bottom - top));
    }

    internal void BeginMove()
    {
        if (_disposed || _appWindow.Presenter is not OverlappedPresenter) return;
        ReleaseCapture();
        if (!GetCursorPos(out var cursor)) return;
        var position = new IntPtr(unchecked((cursor.Y << 16) | (cursor.X & 0xffff)));
        SendMessage(_hwnd, 0x00A1, new IntPtr(2), position); // fallback uses screen coordinates
    }

    internal void ToggleMaximize()
    {
        if (_appWindow.Presenter is not OverlappedPresenter presenter) return;
        if (presenter.State == OverlappedPresenterState.Maximized) presenter.Restore();
        else presenter.Maximize();
    }

    private IntPtr HandleMessage(IntPtr hwnd, uint message, IntPtr wParam, IntPtr lParam, UIntPtr id, UIntPtr data)
    {
        // SetBorderAndTitleBar omits the caption, but Windows still reserves an
        // invisible resize frame. Give all of it to XAML to avoid the pale top strip.
        if (message == 0x0083 && wParam != IntPtr.Zero) return IntPtr.Zero; // WM_NCCALCSIZE
        if (message == 0x0082) // WM_NCDESTROY
        {
            Dispose();
            return DefSubclassProc(hwnd, message, wParam, lParam);
        }
        if (message == 0x0024) // WM_GETMINMAXINFO: constraints are physical pixels
        {
            var result = DefSubclassProc(hwnd, message, wParam, lParam);
            var info = Marshal.PtrToStructure<MinMaxInfo>(lParam);
            var scale = GetDpiForWindow(hwnd) / 96.0;
            info.MinTrackSize = new Point { X = (int)(_minimumWidth * scale), Y = (int)(_minimumHeight * scale) };
            var monitor = new MonitorInfo { Size = Marshal.SizeOf<MonitorInfo>() };
            if (GetMonitorInfo(MonitorFromWindow(hwnd, 2), ref monitor))
            {
                info.MaxPosition = new Point { X = monitor.Work.Left - monitor.Monitor.Left, Y = monitor.Work.Top - monitor.Monitor.Top };
                info.MaxSize = new Point { X = monitor.Work.Right - monitor.Work.Left, Y = monitor.Work.Bottom - monitor.Work.Top };
            }
            Marshal.StructureToPtr(info, lParam, false);
            return result;
        }
        if (message == 0x0084 && _appWindow.Presenter is OverlappedPresenter presenter &&
            presenter.State == OverlappedPresenterState.Restored && GetWindowRect(hwnd, out var rect))
        {
            var packed = lParam.ToInt64();
            var x = (short)(packed & 0xffff);
            var y = (short)((packed >> 16) & 0xffff);
            var edge = Math.Max(4, (int)Math.Ceiling(6 * GetDpiForWindow(hwnd) / 96.0));
            var left = x >= rect.Left && x < rect.Left + edge;
            var right = x < rect.Right && x >= rect.Right - edge;
            var top = y >= rect.Top && y < rect.Top + edge;
            var bottom = y < rect.Bottom && y >= rect.Bottom - edge;
            var hit = top ? left ? 13 : right ? 14 : 12 : bottom ? left ? 16 : right ? 17 : 15 : left ? 10 : right ? 11 : 0;
            if (hit != 0) return new IntPtr(hit);
        }
        return DefSubclassProc(hwnd, message, wParam, lParam);
    }

    public void Dispose()
    {
        if (_disposed) return;
        _disposed = true;
        if (_caption is not null)
        {
            _caption.Loaded -= CaptionLoaded;
            _caption.LayoutUpdated -= CaptionLayoutUpdated;
        }
        foreach (var region in _additionalCaptionRegions)
        {
            region.Loaded -= CaptionLoaded;
            region.LayoutUpdated -= CaptionLayoutUpdated;
        }
        _appWindow.Changed -= AppWindowChanged;
        if (_contentElement is not null) _contentElement.SizeChanged -= ContentSizeChanged;
        if (_contentVisual is not null && ReferenceEquals(_contentVisual.Clip, _roundedClip)) _contentVisual.Clip = null;
        _roundedClip?.Dispose();
        _roundedClip = null;
        if (_captionRoot is not null) _captionRoot.Changed -= CaptionRootChanged;
        _captionRoot = null;
        RemoveWindowSubclass(_hwnd, _callback, SubclassId);
        GC.KeepAlive(_callback);
    }

    [StructLayout(LayoutKind.Sequential)] private struct Point { public int X, Y; }
    [StructLayout(LayoutKind.Sequential)] private struct Rect { public int Left, Top, Right, Bottom; }
    [StructLayout(LayoutKind.Sequential)] private struct MinMaxInfo
    { public Point Reserved, MaxSize, MaxPosition, MinTrackSize, MaxTrackSize; }
    [StructLayout(LayoutKind.Sequential)] private struct MonitorInfo
    { public int Size; public Rect Monitor, Work; public uint Flags; }
    [UnmanagedFunctionPointer(CallingConvention.Winapi)]
    private delegate IntPtr SubclassProc(IntPtr hwnd, uint message, IntPtr wParam, IntPtr lParam, UIntPtr id, UIntPtr data);
    [DllImport("comctl32.dll", SetLastError = true)] [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool SetWindowSubclass(IntPtr hwnd, SubclassProc callback, UIntPtr id, UIntPtr data);
    [DllImport("comctl32.dll")] [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool RemoveWindowSubclass(IntPtr hwnd, SubclassProc callback, UIntPtr id);
    [DllImport("comctl32.dll")] private static extern IntPtr DefSubclassProc(IntPtr hwnd, uint message, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll")] private static extern bool ReleaseCapture();
    [DllImport("user32.dll")] private static extern bool GetCursorPos(out Point point);
    [DllImport("user32.dll")] private static extern IntPtr SendMessage(IntPtr hwnd, uint message, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll")] private static extern uint GetDpiForWindow(IntPtr hwnd);
    [DllImport("user32.dll")] private static extern bool GetWindowRect(IntPtr hwnd, out Rect rect);
    [DllImport("user32.dll")] private static extern bool SetWindowPos(IntPtr hwnd, IntPtr after, int x, int y, int width, int height, uint flags);
    [DllImport("user32.dll")] private static extern IntPtr MonitorFromWindow(IntPtr hwnd, uint flags);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern bool GetMonitorInfo(IntPtr monitor, ref MonitorInfo info);
    [DllImport("dwmapi.dll", PreserveSig = true)] private static extern int DwmSetWindowAttribute(IntPtr hwnd, int attribute, ref int value, int valueSize);
}
