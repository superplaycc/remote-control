using System.Diagnostics;
using System.Buffers;
using System.Buffers.Binary;
using System.Globalization;
using System.IO.Pipes;
using System.Text;
using System.Text.Json;
using System.Runtime.InteropServices.WindowsRuntime;
using Microsoft.UI;
using Microsoft.UI.Dispatching;
using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Imaging;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Input;
using Windows.Graphics;
using Windows.Storage;
using Windows.Storage.Pickers;

namespace RemoteControl.WinUI;

public sealed partial class MainWindow : Window
{
    private Process? _engine;
    private EngineProcessLifetime? _engineLifetime;
    private string _registrationError = string.Empty;
    private readonly DispatcherQueue _dispatcher;
    private CancellationTokenSource? _sessionCancellation;
    private NamedPipeServerStream? _videoPipe;
    private NamedPipeServerStream? _filePipe;
    private InputCommandQueue? _inputQueue;
    private Task? _inputTask;
    private InputCommandQueue? _fileInputQueue;
    private Task? _fileInputTask;
    private readonly object _frameLock = new();
    private VideoFrame? _latestFrame;
    private WriteableBitmap? _videoBitmap;
    private Stream? _videoPixelStream;
    private readonly Queue<string> _logLines = new();
    private bool _connected;
    private bool _stopping;
    private long _lastMoveTicks;
    private int _sessionVersion;
    private string _builtInAgentToken = string.Empty;
    private string _builtInServerUrl = string.Empty;
    private string _localAccessPassword = string.Empty;
    private string _accessState = "offline";
    private string _accessRole = string.Empty;
    private bool _initialized;
    private bool _autoOnlineStarted;
    private bool _transitioning;
    private bool _authorized;
    private bool _requestedOffline;
    private bool _outgoingRequested;
    private int _reconnectAttempts;
    private CancellationTokenSource? _fileTransferCancellation;
    private string? _pendingFileId;
    private string? _pendingFilePath;
    private long _pendingFileSize;
    private long _fileProgressLastBytes;
    private long _fileProgressLastTicks;
    private double _fileProgressRateBytesPerSecond;
    private string? _lastCompletedFileId;
    private AppWindow? _appWindow;
    private OverlappedPresenterState _preFullscreenState = OverlappedPresenterState.Restored;
    private bool _isFullscreen;
    private readonly record struct VideoFrame(byte[] Buffer, int Width, int Height, int Stride);

    public MainWindow()
    {
        InitializeComponent();
        _dispatcher = DispatcherQueue.GetForCurrentThread();
        TrySetWindowSize(800, 500);
        SetAppIcon(_appWindow);
        ContentGrid.Children.Remove(DesktopPanel);
        if (_appWindow is not null)
        {
            _mainChrome = new BorderlessWindowChrome(this, _appWindow, 720, 450);
            // Clip the colored content layer while keeping the opaque AppFrame
            // underneath the antialiased corners instead of exposing backdrop.
            _mainChrome.ConfigureContentClipTarget(MainRoot);
            _mainChrome.ConfigureCaption(AppHeader, MinimizeMainButton);
        }
        Closed += (_, _) => { _mainChrome?.Dispose(); _mainClosing = true; _requestedOffline = true; CloseDesktopForSession(); _ = StopEngineAsync(); };
        CompositionTarget.Rendering += RenderLatestFrame;
        Closed += (_, _) => CompositionTarget.Rendering -= RenderLatestFrame;
        try
        {
            var identity = DeviceIdentity.GetOrCreateCredentials();
            DeviceIdBox.Text = identity.DeviceId;
            _localAccessPassword = identity.AccessPassword;
            LocalAccessPasswordBox.Password = _localAccessPassword;
            var defaults = ClientDefaults.Load();
            _builtInServerUrl = defaults.ServerUrl;
            _builtInAgentToken = defaults.AgentToken;
            BuiltInStatusText.Text = string.IsNullOrEmpty(_builtInAgentToken)
                ? "未内置设备注册凭证；请使用已配置的客户端发布包。"
                : "已预设服务器 · 启动自动上线";
            SettingsCategoryList.SelectedIndex = 0;
            _initialized = true;
            MainRoot.Loaded += (_, _) =>
            {
                if (_autoOnlineStarted || !_initialized) return;
                _autoOnlineStarted = true;
                StartEngine(string.Empty, string.Empty);
            };
            AddLog("本机 ID 与远控密码已保存。启动自动上线，只有密码认证成功后才开放桌面与键鼠。");
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or JsonException or InvalidDataException)
        {
            ConnectButton.IsEnabled = false;
            ShowError("初始化失败：" + ex.Message);
        }
    }

    private void CopyDeviceIdButton_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            var data = new Windows.ApplicationModel.DataTransfer.DataPackage();
            data.SetText(DeviceIdBox.Text);
            Windows.ApplicationModel.DataTransfer.Clipboard.SetContent(data);
            AddLog("本机设备 ID 已复制。");
        }
        catch (Exception) { ShowError("无法写入剪贴板，请手动复制本机设备 ID。"); }
    }

    private void CopyLocalPasswordButton_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            var data = new Windows.ApplicationModel.DataTransfer.DataPackage();
            data.SetText(_localAccessPassword);
            Windows.ApplicationModel.DataTransfer.Clipboard.SetContent(data);
            AddLog("本机远控密码已复制，请仅交给需要连接本机的人员。");
        }
        catch (Exception) { ShowError("无法复制本机远控密码。"); }
    }

    private async void ChangeLocalPasswordButton_Click(object sender, RoutedEventArgs e)
    {
        if (_transitioning || !_initialized) return;
        ErrorText.Visibility = Visibility.Collapsed;
        _transitioning = true;
        ChangeLocalPasswordButton.IsEnabled = false;
        try
        {
            // Stop advertising the device and revoke active sessions before the
            // credential changes, so no handshake can finish with the old value.
            await StopEngineAsync();
            var newPassword = DeviceIdentity.ChangeAccessPassword();
            _localAccessPassword = newPassword;
            LocalAccessPasswordBox.Password = newPassword;
            if (RevealLocalPasswordButton.IsChecked == true) LocalAccessPasswordText.Text = newPassword;

            _outgoingRequested = false;
            _reconnectAttempts = 0;
            if (!_requestedOffline) StartEngine(string.Empty, string.Empty);
            AddLog("本机远控密码已更换；旧远控会话已断开。");
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or InvalidDataException)
        {
            ShowError("修改本机远控密码失败：" + ex.Message);
            _outgoingRequested = false;
            if (!_requestedOffline && _engine is not { HasExited: false }) StartEngine(string.Empty, string.Empty);
        }
        finally
        {
            _transitioning = false;
            ChangeLocalPasswordButton.IsEnabled = _initialized;
            SetConnected(_connected, StatusText.Text);
        }
    }

    private void RevealLocalPasswordButton_Changed(object sender, RoutedEventArgs e)
    {
        if (LocalAccessPasswordText is null || LocalAccessPasswordBox is null) return;
        var reveal = RevealLocalPasswordButton.IsChecked == true;
        LocalAccessPasswordText.Text = reveal ? _localAccessPassword : string.Empty;
        LocalAccessPasswordText.Visibility = reveal ? Visibility.Visible : Visibility.Collapsed;
        LocalAccessPasswordBox.Visibility = reveal ? Visibility.Collapsed : Visibility.Visible;
        RevealLocalPasswordButton.Content = reveal ? "隐藏密码" : "显示密码";
    }

    private void ConfigureTitleBar()
    {
        if (_appWindow is null) return;
        var bar = _appWindow.TitleBar;
        bar.ButtonBackgroundColor = Windows.UI.Color.FromArgb(0, 0, 0, 0);
        bar.ButtonInactiveBackgroundColor = Windows.UI.Color.FromArgb(0, 0, 0, 0);
        bar.ButtonForegroundColor = Windows.UI.Color.FromArgb(255, 232, 220, 193);
        bar.ButtonHoverBackgroundColor = Windows.UI.Color.FromArgb(255, 49, 42, 29);
        bar.ButtonPressedBackgroundColor = Windows.UI.Color.FromArgb(255, 75, 61, 36);
    }

    private void DotBackground_SizeChanged(object sender, SizeChangedEventArgs e)
    {
        // Static lightweight decoration; hidden completely during live video.
        DotBackground.Children.Clear();
        var brush = (SolidColorBrush)Application.Current.Resources["DotBrush"];
        for (double y = 20; y < e.NewSize.Height; y += 28)
            for (double x = 20; x < e.NewSize.Width; x += 28)
            {
                var dot = new Microsoft.UI.Xaml.Shapes.Ellipse { Width = 1.5, Height = 1.5, Fill = brush };
                Canvas.SetLeft(dot, x);
                Canvas.SetTop(dot, y);
                DotBackground.Children.Add(dot);
            }
    }
    [System.Runtime.InteropServices.DllImport("user32.dll")]
    private static extern uint GetDpiForWindow(IntPtr hwnd);

    private void TrySetWindowSize(int width, int height)
    {
        try
        {
            var hwnd = WinRT.Interop.WindowNative.GetWindowHandle(this);
            var windowId = Win32Interop.GetWindowIdFromWindow(hwnd);
            _appWindow = AppWindow.GetFromWindowId(windowId);
            var scale = Math.Max(1.0, GetDpiForWindow(hwnd) / 96.0);
            _appWindow.Resize(new SizeInt32((int)(width * scale), (int)(height * scale)));
        }
        catch { /* Window sizing is best effort across Windows versions. */ }
    }

    private static void SetAppIcon(AppWindow? appWindow)
    {
        var iconPath = Path.Combine(AppContext.BaseDirectory, "Assets", "RemoteControl.ico");
        if (appWindow is not null && File.Exists(iconPath)) appWindow.SetIcon(iconPath);
    }

    private void RemoteResolutionBox_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_initialized && _authorized && _accessRole == "controller") SendRemoteResolution();
    }

    private async void FileTransferButton_Click(object sender, RoutedEventArgs e)
    {
        if (!_authorized || _accessRole != "controller" || !_connected || _inputQueue is null)
        {
            ShowError("请先连接远程设备后再传输文件。");
            return;
        }

        try
        {
            var picker = new FileOpenPicker();
            picker.FileTypeFilter.Add("*");
            var hwnd = WinRT.Interop.WindowNative.GetWindowHandle(_desktopWindow ?? this);
            WinRT.Interop.InitializeWithWindow.Initialize(picker, hwnd);
            var file = await picker.PickSingleFileAsync();
            if (file is null) return;
            var properties = await file.GetBasicPropertiesAsync();
            var size = (long)properties.Size;
            if (size < 0 || size > 4L * 1024 * 1024 * 1024)
            {
                ShowError("单个文件不能超过 4 GB。");
                return;
            }
            _fileTransferCancellation?.Cancel();
            _fileTransferCancellation?.Dispose();
            _fileTransferCancellation = new CancellationTokenSource();
            _pendingFileId = Guid.NewGuid().ToString("N");
            _pendingFilePath = file.Path;
            _pendingFileSize = size;
            _fileProgressLastBytes = 0;
            _fileProgressLastTicks = 0;
            _fileProgressRateBytesPerSecond = 0;
            FileTransferProgressBar.IsIndeterminate = true;
            FileTransferProgressBar.Value = 0;
            FileTransferProgressText.Text = "0% · 等待对端";
            FileTransferProgressPanel.Visibility = Visibility.Visible;
            QueueInput(new { type = "file_offer", id = _pendingFileId, name = file.Name, size });
            FileTransferButton.IsEnabled = false;
            AddLog($"正在等待对端接收文件：{file.Name}（{FormatFileSize(size)}）");
        }
        catch (Exception ex) when (ex is not OperationCanceledException)
        {
            ShowError("选择文件失败：" + ex.Message);
        }
    }

    private async Task SendFileChunksAsync(string id, string path, CancellationToken cancellation)
    {
        const int chunkSize = 24 * 1024; // Keep the JSON line below the engine's 64 KiB input guard.
        try
        {
            await using var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read, chunkSize, useAsync: true);
            var buffer = new byte[chunkSize];
            while (true)
            {
                var read = await stream.ReadAsync(buffer.AsMemory(0, buffer.Length), cancellation).ConfigureAwait(false);
                if (read == 0) break;
                var payload = Convert.ToBase64String(buffer, 0, read);
                if (!await QueueFileInputAsync(new { type = "file_chunk", id, data = payload }, cancellation).ConfigureAwait(false))
                    break;
            }
        }
        catch (OperationCanceledException)
        {
            QueueInput(new { type = "file_cancel", id });
        }
        catch (Exception ex)
        {
            _dispatcher.TryEnqueue(() =>
            {
                if (_pendingFileId == id)
                {
                    FileTransferProgressBar.IsIndeterminate = false;
                    FileTransferProgressText.Text = "传输失败";
                    _lastCompletedFileId = id;
                    _pendingFileId = null;
                    _pendingFilePath = null;
                    _pendingFileSize = 0;
                    FileTransferButton.IsEnabled = _authorized && _accessRole == "controller" && _connected;
                    _ = HideFileTransferStatusLaterAsync(id, _sessionVersion);
                }
                ShowError("文件读取失败：" + ex.Message);
            });
            QueueInput(new { type = "file_cancel", id });
        }
    }

    private void UpdateFileTransferProgress(string id, long received, long total)
    {
        if (_pendingFileId != id) return;
        total = Math.Max(1, total);
        received = Math.Clamp(received, 0, total);
        var now = Stopwatch.GetTimestamp();
        if (_fileProgressLastTicks > 0 && now > _fileProgressLastTicks && received > _fileProgressLastBytes)
        {
            var elapsed = (now - _fileProgressLastTicks) / (double)Stopwatch.Frequency;
            var sampleRate = (received - _fileProgressLastBytes) / elapsed;
            _fileProgressRateBytesPerSecond = _fileProgressRateBytesPerSecond <= 0
                ? sampleRate
                : _fileProgressRateBytesPerSecond * 0.65 + sampleRate * 0.35;
        }
        if (received > _fileProgressLastBytes)
        {
            _fileProgressLastBytes = received;
            _fileProgressLastTicks = now;
        }
        var percent = received * 100d / total;
        FileTransferProgressBar.IsIndeterminate = false;
        FileTransferProgressBar.Value = percent;
        FileTransferProgressText.Text = $"{percent:F0}% · {FormatFileRate(_fileProgressRateBytesPerSecond)}";
    }

    private static string FormatFileRate(double bytesPerSecond) => bytesPerSecond >= 1024 * 1024
        ? $"{bytesPerSecond / 1024 / 1024:F1} MB/s"
        : $"{bytesPerSecond / 1024:F0} KB/s";

    private async Task HideFileTransferStatusLaterAsync(string id, int session)
    {
        await Task.Delay(TimeSpan.FromSeconds(4)).ConfigureAwait(false);
        _dispatcher.TryEnqueue(() =>
        {
            if (session == _sessionVersion && _lastCompletedFileId == id)
                FileTransferProgressPanel.Visibility = Visibility.Collapsed;
        });
    }

    private bool TryParseFileEvent(string line, int session)
    {
        try
        {
            using var doc = JsonDocument.Parse(line);
            var root = doc.RootElement;
            var type = Text(root, "type", "");
            if (!type.StartsWith("file_", StringComparison.Ordinal)) return false;
            var id = Text(root, "id", "");
            // Extract JsonElement-backed values before enqueueing: the using
            // below disposes the JsonDocument before the UI callback runs.
            var details = FileTransferEventDetails.Snapshot(root);
            var error = details.Error;
            var savePath = details.SavePath;
            var receivedBytes = root.TryGetProperty("received", out var receivedElement) && receivedElement.TryGetInt64(out var receivedValue)
                ? receivedValue : 0;
            var totalBytes = root.TryGetProperty("size", out var sizeElement) && sizeElement.TryGetInt64(out var sizeValue)
                ? sizeValue : _pendingFileSize;
            _dispatcher.TryEnqueue(() =>
            {
                if (session != _sessionVersion) return;
                if (type == "file_accept" && _pendingFileId == id && !string.IsNullOrWhiteSpace(_pendingFilePath))
                {
                    var path = _pendingFilePath;
                    var token = _fileTransferCancellation?.Token ?? CancellationToken.None;
                    _ = SendFileChunksAsync(id, path!, token);
                    FileTransferProgressBar.IsIndeterminate = false;
                    FileTransferProgressText.Text = "0% · 已接受";
                    _fileProgressLastTicks = Stopwatch.GetTimestamp();
                    AddLog("对端已接受文件，开始传输。");
                }
                else if (type == "file_progress" && _pendingFileId == id)
                {
                    UpdateFileTransferProgress(id, receivedBytes, totalBytes);
                }
                else if (type == "file_complete" && _pendingFileId == id)
                {
                    FileTransferProgressBar.IsIndeterminate = false;
                    FileTransferProgressBar.Value = 100;
                    FileTransferProgressText.Text = "100% · 完成";
                    AddLog("文件传输完成。");
                    _lastCompletedFileId = id;
                    _pendingFileId = null;
                    _pendingFilePath = null;
                    _pendingFileSize = 0;
                    FileTransferButton.IsEnabled = _authorized && _accessRole == "controller" && _connected;
                    _ = HideFileTransferStatusLaterAsync(id, session);
                }
                else if (type == "file_error")
                {
                    if (_pendingFileId == id)
                    {
                        FileTransferProgressBar.IsIndeterminate = false;
                        FileTransferProgressText.Text = "传输失败";
                    }
                var message = error switch
                {
                    "file_already_exists" => "桌面上已存在同名文件，未覆盖原文件。",
                    "desktop_unavailable" => "无法访问被控电脑的桌面目录。",
                    "invalid_filename" => "文件名包含当前系统不支持的字符，未重命名保存。",
                    "open_failed" => "无法在被控电脑桌面创建文件。",
                    _ => "对端无法接收文件：" + error
                };
                ShowError(message);
                    if (_pendingFileId == id)
                    {
                        _fileTransferCancellation?.Cancel();
                        _pendingFileId = null; _pendingFilePath = null;
                        _pendingFileSize = 0;
                        FileTransferButton.IsEnabled = true;
                        _lastCompletedFileId = id;
                        _ = HideFileTransferStatusLaterAsync(id, session);
                    }
                }
                else if (type == "file_offer")
                {
                    AddLog($"收到文件并保存到：{savePath}");
                }
            });
            return true;
        }
        catch (JsonException) { return false; }
        catch (InvalidOperationException) { return false; }
    }

    private static string FormatFileSize(long value)
    {
        if (value < 1024) return value + " B";
        if (value < 1024 * 1024) return $"{value / 1024d:F1} KB";
        if (value < 1024L * 1024 * 1024) return $"{value / 1024d / 1024d:F1} MB";
        return $"{value / 1024d / 1024d / 1024d:F2} GB";
    }

    private void SendRemoteResolution()
    {
        if (!_authorized || _accessRole != "controller" || _inputQueue is null) return;
        var (width, height, fps, bitrate) = RemoteResolutionBox.SelectedIndex switch
        {
            0 => (1280, 720, 30, 5_000_000),
            2 => (2560, 1440, 60, 20_000_000),
            3 => (2560, 1600, 60, 24_000_000),
            _ => (1920, 1080, 30, 8_000_000)
        };
        QueueInput(new { type = "display_resolution", width, height, fps, bitrate_bps = bitrate });
        AddLog($"已请求被控端切换远端画面到 {width}×{height} @ {fps} FPS。");
    }

    private async void ConnectButton_Click(object sender, RoutedEventArgs e)
    {
        ErrorText.Visibility = Visibility.Collapsed;
        if (_transitioning || !_initialized) return;
        var peer = PeerIdBox.Text.Trim();
        var password = PeerAccessPasswordBox.Password;
        if (peer.Length != 6 || !peer.All(c => c is >= '0' and <= '9') || peer[0] == '0')
        {
            ShowError("请填写目标电脑的 6 位数字设备 ID。");
            return;
        }
        if (peer == DeviceIdBox.Text.Trim())
        {
            ShowError("目标设备 ID 不能是本机 ID。");
            return;
        }
        if (password.Length != 8 || !password.All(c => c is >= '0' and <= '9'))
        {
            ShowError("请填写目标电脑显示的 8 位数字远控密码。");
            return;
        }
        _transitioning = true;
        _requestedOffline = false;
        _reconnectAttempts = 0;
        ConnectButton.IsEnabled = OnlineButton.IsEnabled = false;
        try { await StopEngineAsync(); if (!_requestedOffline) StartEngine(peer, password); }
        finally { _transitioning = false; SetConnected(_connected, StatusText.Text); }
    }

    private async void OnlineButton_Click(object sender, RoutedEventArgs e)
    {
        if (_transitioning || !_initialized) return;
        _transitioning = true;
        _requestedOffline = false;
        _reconnectAttempts = 0;
        ConnectButton.IsEnabled = OnlineButton.IsEnabled = false;
        try { await StopEngineAsync(); if (!_requestedOffline) StartEngine(string.Empty, string.Empty); }
        finally { _transitioning = false; SetConnected(_connected, StatusText.Text); }
    }

    private void StartEngine(string peer, string targetPassword)
    {
        ErrorText.Visibility = Visibility.Collapsed;
        var server = _builtInServerUrl;
        var device = DeviceIdBox.Text.Trim();
        var token = _builtInAgentToken;
        if (device == peer && !string.IsNullOrEmpty(device))
        {
            ShowError("目标设备 ID 不能是本机 ID，请填写另一台电脑的设备 ID。");
            return;
        }
        if (string.IsNullOrWhiteSpace(server) || string.IsNullOrWhiteSpace(device) || string.IsNullOrWhiteSpace(token))
        {
            ShowError("客户端缺少内置信令地址或设备注册凭证，请使用已配置的客户端发布包。");
            return;
        }
        var enginePath = FindEngine();
        if (enginePath is null)
        {
            ShowError("找不到 engine\\remote-client.exe。请先构建 C++ 引擎并放到 WinUI 发布目录的 engine 文件夹。");
            return;
        }

        var start = new ProcessStartInfo(enginePath)
        {
            UseShellExecute = false,
            CreateNoWindow = true,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            RedirectStandardInput = true,
            StandardInputEncoding = new UTF8Encoding(false),
            WorkingDirectory = Path.GetDirectoryName(enginePath)!
        };
        start.ArgumentList.Add(server);
        start.ArgumentList.Add(device);
        start.ArgumentList.Add(peer);
        start.Environment["REMOTE_AGENT_TOKEN"] = token;
        start.Environment["REMOTE_MANAGED_CLIENT"] = "1";
        start.Environment["REMOTE_LOCAL_ACCESS_PASSWORD"] = _localAccessPassword;
        start.Environment["REMOTE_PEER_ACCESS_PASSWORD"] = targetPassword;
        start.Environment["REMOTE_TLS_CA_FILE"] = Path.GetFullPath(Path.Combine(Path.GetDirectoryName(enginePath)!, "cacert.pem"));
        start.Environment["REMOTE_STUN_SERVERS"] = JoinEndpoints(StunServersBox.Text);
        start.Environment["REMOTE_TURN_SERVERS"] = JoinEndpoints(TurnServersBox.Text);
        start.Environment["REMOTE_TURN_USER"] = TurnUserBox.Text.Trim();
        start.Environment["REMOTE_TURN_PASS"] = TurnPasswordBox.Password;
        start.Environment["REMOTE_TELEMETRY_JSON"] = "1";
        start.Environment["REMOTE_SHARE_DESKTOP"] = "1";
        start.Environment["REMOTE_ALLOW_INPUT"] = "1";
        start.Environment["REMOTE_VIDEO_ENCODER"] = "auto";
        var videoMode = (Width: 1920, Height: 1080, Fps: 30, Bitrate: 8_000_000);
        start.Environment["REMOTE_VIDEO_WIDTH"] = videoMode.Width.ToString(CultureInfo.InvariantCulture);
        start.Environment["REMOTE_VIDEO_HEIGHT"] = videoMode.Height.ToString(CultureInfo.InvariantCulture);
        start.Environment["REMOTE_VIDEO_FPS"] = videoMode.Fps.ToString(CultureInfo.InvariantCulture);
        start.Environment["REMOTE_VIDEO_BITRATE"] = videoMode.Bitrate.ToString(CultureInfo.InvariantCulture);
        var pipeName = "relay-video-" + Guid.NewGuid().ToString("N");
        start.Environment["REMOTE_VIDEO_PIPE"] = pipeName;
        var filePipeName = "relay-file-" + Guid.NewGuid().ToString("N");
        start.Environment["REMOTE_FILE_PIPE"] = filePipeName;

        try
        {
            _registrationError = string.Empty;
            _sessionCancellation = new CancellationTokenSource();
            _videoPipe = new NamedPipeServerStream(pipeName, PipeDirection.In, 1, PipeTransmissionMode.Byte,
                PipeOptions.Asynchronous | PipeOptions.CurrentUserOnly, 64 * 1024, 0);
            _filePipe = new NamedPipeServerStream(filePipeName, PipeDirection.Out, 1, PipeTransmissionMode.Byte,
                PipeOptions.Asynchronous | PipeOptions.CurrentUserOnly, 128 * 1024, 0);
            var session = ++_sessionVersion;
            _ = ReceiveVideoAsync(_videoPipe, session, _sessionCancellation.Token);
            _engine = new Process { StartInfo = start, EnableRaisingEvents = true };
            if (!_engine.Start()) throw new InvalidOperationException("未能启动 C++ 引擎。");
            _engineLifetime = new EngineProcessLifetime(_engine);
            _inputQueue = new InputCommandQueue();
            _inputTask = PumpInputAsync(_engine, _inputQueue, _sessionCancellation.Token);
            _fileInputQueue = new InputCommandQueue(capacity: 4);
            _fileInputTask = PumpFileInputAsync(_filePipe, _fileInputQueue, _sessionCancellation.Token);
            _accessState = "connecting";
            _outgoingRequested = !string.IsNullOrEmpty(peer);
            _authorized = false;
            SetConnected(false, "正在上线");
            AddLog("桌面与键鼠仅在本机远控密码认证通过后开放。");
            ConnectButton.IsEnabled = !_transitioning;
            DisconnectButton.IsEnabled = true;
            AddLog(string.IsNullOrEmpty(peer) ? $"设备 {device} 正在上线等待连接。" : $"正在连接设备 {peer} 并验证远控密码。");
            var output = PumpOutputAsync(_engine, _engine.StandardOutput, false, session);
            var errors = PumpOutputAsync(_engine, _engine.StandardError, true, session);
            _ = ObserveEngineExitAsync(_engine, session, output, errors);
        }
        catch (Exception ex)
        {
            ShowError("启动失败：" + ex.Message);
            _dispatcher.TryEnqueue(() => { if (!_requestedOffline) _ = RecoverIdleAsync(denied: false, transient: true); });
        }
    }

    private async void DisconnectButton_Click(object sender, RoutedEventArgs e)
    {
        _requestedOffline = true;
        ErrorText.Visibility = Visibility.Collapsed;
        await StopEngineAsync();
    }
    private void ClearLogButton_Click(object sender, RoutedEventArgs e)
    {
        _logLines.Clear();
        LogBox.Text = string.Empty;
    }

    private static string JoinEndpoints(string value) => string.Join(";", value
        .Split(new[] { '\r', '\n', ',', ';' }, StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries));

    private async Task ObserveEngineExitAsync(Process process, int session, Task output, Task errors)
    {
        try
        {
            await process.WaitForExitAsync().ConfigureAwait(false);
            // Drain state messages first so a final registration_error cannot
            // be lost to an earlier Exited callback and trigger a retry storm.
            await Task.WhenAll(output, errors).ConfigureAwait(false);
            _dispatcher.TryEnqueue(() =>
            {
                if (session != _sessionVersion || !string.IsNullOrEmpty(_registrationError)) return;
                if (_requestedOffline) _ = StopEngineAsync();
                else _ = RecoverIdleAsync(denied: false, transient: true);
            });
        }
        catch (ObjectDisposedException) { }
        catch (InvalidOperationException) { }
    }

    private static string? FindEngine()
    {
        var candidates = new[]
        {
            Path.Combine(AppContext.BaseDirectory, "engine", "remote-client.exe"),
            Path.Combine(AppContext.BaseDirectory, "remote-client.exe"),
            Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, "..", "..", "..", "..", "..", "client", "build", "Release", "remote-client.exe"))
        };
        return candidates.FirstOrDefault(File.Exists);
    }

    private async Task PumpOutputAsync(Process process, StreamReader reader, bool isError, int session)
    {
        try
        {
            while (await reader.ReadLineAsync() is { } line)
            {
                if (session != _sessionVersion) return;
                if (!isError && line.Contains("secure WebRTC control channel open", StringComparison.Ordinal))
                    _dispatcher.TryEnqueue(() => { if (session == _sessionVersion) SendRemoteResolution(); });
                if (!isError && (TryParseAccessState(line, session) || TryParseTelemetry(line, session) || TryParseFileEvent(line, session))) continue;
                _dispatcher.TryEnqueue(() => { if (session == _sessionVersion) AddLog((isError ? "ERR  " : "INFO ") + line); });
            }
        }
        catch (ObjectDisposedException) { }
        catch (InvalidOperationException) { }
    }

    private bool TryParseAccessState(string line, int session)
    {
        try
        {
            using var doc = JsonDocument.Parse(line);
            var root = doc.RootElement;
            if (Text(root, "type", "") != "access_state") return false;
            var state = Text(root, "status", "offline");
            var role = Text(root, "role", "");
            var error = Text(root, "error", "");
            _dispatcher.TryEnqueue(() =>
            {
                if (session != _sessionVersion) return;
                if (state == "registration_error")
                {
                    _registrationError = error;
                    _ = HandleRegistrationErrorAsync(error);
                    return;
                }
                if (!string.IsNullOrEmpty(_registrationError)) return;
                _accessState = state;
                    _accessRole = state == "authorized" ? role : string.Empty;
                if (state is "online" or "authorized")
                {
                    _reconnectAttempts = 0;
                    ErrorText.Visibility = Visibility.Collapsed;
                }
                _authorized = state == "authorized";
                var status = state switch
                {
                    "online" => "已上线，等待连接",
                    "authenticating" => "正在验证远控密码",
                    "authorized" => role == "host" ? "对端密码验证通过" : "目标密码验证通过",
                    "denied" => "访问被拒绝：密码错误或目标不可用",
                    _ => "已下线"
                };
                AccessStatusText.Text = status + (_authorized ? "；已按本机权限设置开放远控。" : "；桌面与键鼠尚未开放。");
                SetConnected(_authorized && _connected, status);
                if (_authorized && role == "controller")
                {
                    AddLog("控制端认证成功，准备打开远程桌面窗口。");
                    try { EnsureDesktopWindow(); }
                    catch (Exception ex)
                    {
                        AddLog($"远程桌面窗口创建失败：{ex.GetType().Name}: {ex.Message}");
                        ShowError("远程桌面窗口无法打开：" + ex.Message);
                    }
                }
                var denialMessage = error switch
                {
                    "peer_offline" or "peer_not_found" => "目标设备未上线，请确认对方客户端正在运行。",
                    "peer_busy" => "目标设备正在远控会话中，请稍后重试。",
                    "rate_limited" => "连接请求过于频繁，请稍后重试。",
                    _ => "目标设备拒绝连接，请检查目标 ID 与远控密码。"
                };
                if (state == "denied") ShowError(denialMessage);
                if ((state == "denied" || state == "offline") && !_requestedOffline && !_transitioning)
                    _ = RecoverIdleAsync(state == "denied", transient: state == "offline", denialMessage);
            });
            return true;
        }
        catch (JsonException) { return false; }
        catch (InvalidOperationException) { return false; }
    }

    private async Task HandleRegistrationErrorAsync(string error)
    {
        if (_mainClosing) return;
        if (EngineRecoveryPolicy.IsTransientHostRegistrationError(_outgoingRequested, error))
        {
            AddLog("服务器仍在释放上一次会话的设备注册租约，稍后自动重试。");
            await RecoverIdleAsync(denied: false, transient: true);
            return;
        }
        if (error == "registration_timeout")
        {
            AddLog("服务器注册超时，按退避策略重试上线。");
            await RecoverIdleAsync(denied: false, transient: true);
            return;
        }
        var message = error switch
        {
            "device_id_in_use_or_capacity" => "本机设备 ID 已在线或服务器设备数已满。请关闭本机其他版本客户端；若仍失败，请检查是否有其他设备复用了此 ID。",
            "registration_failed" => "服务器拒绝设备注册：设备令牌无效或注册信息不匹配。请检查设置中的服务器地址与设备令牌。",
            "protocol_unsupported" => "服务器协议与客户端不兼容，请更新服务器或使用匹配的客户端。",
            _ => "服务器拒绝设备注册，请检查设置中的服务器地址与设备令牌。"
        };
        _requestedOffline = true;
        await StopEngineAsync();
        SetConnected(false, "服务器注册被拒绝");
        AccessStatusText.Text = "未注册到服务器；请排查后点击上线等待。";
        ShowError(message);
    }

    private async Task RecoverIdleAsync(bool denied, bool transient = false, string? denialMessage = null)
    {
        if (_transitioning || _requestedOffline) return;
        _transitioning = true;
        try
        {
            await StopEngineAsync();
            if (transient && !_requestedOffline)
            {
                var attempt = ++_reconnectAttempts;
                if (EngineRecoveryPolicy.ShouldStopRetrying(_outgoingRequested, attempt))
                {
                    _requestedOffline = true;
                    ShowError("自动上线重试已达 6 次，请检查网络后点击上线等待。");
                    return;
                }
                _reconnectAttempts = EngineRecoveryPolicy.NormalizeAttempt(_outgoingRequested, attempt);
                var delay = EngineRecoveryPolicy.DelaySeconds(_reconnectAttempts);
                var retryStatus = _outgoingRequested
                    ? $"网络断开，{delay} 秒后重试连接（{_reconnectAttempts}/6）"
                    : $"网络断开，{delay} 秒后恢复待机上线（第 {_reconnectAttempts} 次）";
                SetConnected(false, retryStatus);
                AccessStatusText.Text = "网络连接失败，正在自动恢复上线；可点击停止远控 / 下线取消。";
                DisconnectButton.IsEnabled = true;
                for (var waited = 0; waited < delay * 10 && !_requestedOffline; waited++) await Task.Delay(100);
            }
            if (!_requestedOffline)
            {
                StartEngine(string.Empty, string.Empty);
                if (denied) ShowError((denialMessage ?? "目标设备拒绝连接，请检查目标 ID 与远控密码。") + " 本机正在恢复上线等待。");
            }
        }
        finally { _transitioning = false; SetConnected(_connected, StatusText.Text); }
    }

    private bool TryParseTelemetry(string line, int session)
    {
        try
        {
            using var doc = JsonDocument.Parse(line);
            var root = doc.RootElement;
            if (!root.TryGetProperty("type", out var kind) || kind.GetString() != "telemetry") return false;
            var rtt = Number(root, "rtt_ms");
            var controlRtt = Number(root, "control_rtt_ms");
            var decodeQueueMs = Number(root, "decode_queue_ms");
            var decodeMs = Number(root, "decode_ms");
            var decodeQueueDepth = Number(root, "decode_queue_depth");
            var path = Text(root, "path", "等待 ICE");
            var local = Text(root, "local_candidate", "—");
            var remote = Text(root, "remote_candidate", "—");
            var txBps = Number(root, "tx_bps");
            var rxBps = Number(root, "rx_bps");
            var loss = Number(root, "loss_percent");
            var jitter = Number(root, "jitter_ms");
            var targetBps = Number(root, "target_bitrate_bps");
            var fec = Number(root, "fec_percent");
            var drops = Number(root, "frame_queue_drops");
            var encodeFps = Number(root, "encode_fps");
            var requestedFps = Number(root, "requested_fps");
            var effectiveFpsLimit = Number(root, "effective_fps_limit");
            var decodeFps = Number(root, "decode_fps");
            var encoded = Number(root, "encoded_frames");
            var decoded = Number(root, "decoded_frames");
            var encoder = Text(root, "encoder", "—");
            var encoderFallback = Text(root, "encoder_fallback", "");
            var captureError = Text(root, "capture_error", "");
            _dispatcher.TryEnqueue(() =>
            {
                if (session != _sessionVersion) return;
                PathValue.Text = path.Equals("relay", StringComparison.OrdinalIgnoreCase) ? "中继" : path.Equals("direct", StringComparison.OrdinalIgnoreCase) ? "P2P 直连" : path;
                var measuredRtt = controlRtt ?? rtt;
                RttValue.Text = measuredRtt is null ? "— ms" : $"{measuredRtt.Value.ToString("F1", CultureInfo.InvariantCulture)} ms";
                CandidateValue.Text = $"本地 {local} / 对端 {remote}";
                BytesValue.Text = $"↑ {FormatRate(txBps)} / ↓ {FormatRate(rxBps)}";
                var video = targetBps is null ? "本机未发送视频" : $"目标码率 {targetBps.Value / 1_000_000d:F1} Mbps";
                video += fec is null ? " · FEC 未启用" : $" · FEC {fec:F0}%";
                video += $" · 队列丢帧 {drops ?? 0:F0}";
                var quality = $"丢包 {(loss is null ? "—" : $"{loss:F2}%")} · 抖动 {(jitter is null ? "—" : $"{jitter:F1} ms")}";
                PolicyValue.Text = quality + " · " + video
                    + $"\n控制往返 {controlRtt?.ToString("F1", CultureInfo.InvariantCulture) ?? "—"} ms（非画面延迟）"
                    + $" · 解码排队 {decodeQueueMs?.ToString("F1", CultureInfo.InvariantCulture) ?? "—"} ms / {decodeQueueDepth ?? 0:F0} 帧"
                    + $" · 解码 {decodeMs?.ToString("F1", CultureInfo.InvariantCulture) ?? "—"} ms";
                MediaValue.Text = $"编码 {encodeFps ?? 0:F1} FPS（{encoded ?? 0:F0} 帧） / 解码 {decodeFps ?? 0:F1} FPS（{decoded ?? 0:F0} 帧）\n{encoder}"
                    + $"\n请求 {requestedFps?.ToString("F0", CultureInfo.InvariantCulture) ?? "—"} FPS · 当前采集上限 {effectiveFpsLimit?.ToString("F0", CultureInfo.InvariantCulture) ?? "—"} FPS（随接收算力调整；非实测帧率）"
                    + (string.IsNullOrWhiteSpace(encoderFallback) ? "" : "\n硬件回退：" + encoderFallback)
                    + (string.IsNullOrWhiteSpace(captureError) ? "" : "\n采集/编码错误：" + captureError);
                var connected = _authorized && (path.Equals("relay", StringComparison.OrdinalIgnoreCase) || path.Equals("direct", StringComparison.OrdinalIgnoreCase));
                var status = path.Equals("relay", StringComparison.OrdinalIgnoreCase) ? "中继已连接"
                    : path.Equals("direct", StringComparison.OrdinalIgnoreCase) ? "P2P 已连接" : "ICE 协商中";
                if (!_authorized) status = _accessState switch
                {
                    "online" => "已上线，等待连接",
                    "authenticating" => "正在验证远控密码",
                    "denied" => "访问被拒绝",
                    "offline" => "已下线",
                    _ => "正在上线"
                };
                SetConnected(connected, status);
            });
            return true;
        }
        catch (JsonException) { return false; }
        catch (InvalidOperationException) { return false; }
    }

    private static double? Number(JsonElement root, string property) =>
        root.TryGetProperty(property, out var value) && value.ValueKind == JsonValueKind.Number && value.TryGetDouble(out var number) ? number : null;

    private static string Text(JsonElement root, string property, string fallback) =>
        root.TryGetProperty(property, out var value) && value.ValueKind == JsonValueKind.String ? value.GetString() ?? fallback : fallback;

    private static string FormatBytes(double? value)
    {
        if (value is null) return "—";
        var bytes = value.Value;
        var units = new[] { "B", "KB", "MB", "GB" };
        var index = 0;
        while (bytes >= 1024 && index < units.Length - 1) { bytes /= 1024; index++; }
        return $"{bytes:F1} {units[index]}";
    }

    private static string FormatRate(double? value) => value is null
        ? "—"
        : value.Value >= 1_000_000
            ? $"{value.Value / 1_000_000d:F1} Mbps"
            : $"{value.Value / 1_000d:F0} kbps";

    private async Task StopEngineAsync()
    {
        if (_stopping)
        {
            while (_stopping) await Task.Delay(20);
            return;
        }
        _stopping = true;
        _fileTransferCancellation?.Cancel();
        _fileTransferCancellation?.Dispose();
        _fileTransferCancellation = null;
        _pendingFileId = null;
        _pendingFilePath = null;
        _pendingFileSize = 0;
        _fileProgressLastBytes = 0;
        _fileProgressLastTicks = 0;
        _fileProgressRateBytesPerSecond = 0;
        _lastCompletedFileId = null;
        FileTransferProgressPanel.Visibility = Visibility.Collapsed;
        CloseDesktopForSession();
        _sessionVersion++;
        SendInputSwitch.IsOn = false;
        var process = _engine;
        var inputQueue = _inputQueue;
        var fileInputQueue = _fileInputQueue;
        _inputQueue = null;
        _fileInputQueue = null;
        inputQueue?.TryWrite(JsonSerializer.Serialize(new { type = "input", kind = "release_all" }));
        inputQueue?.TryWrite(JsonSerializer.Serialize(new { type = "disconnect" }));
        inputQueue?.Complete();
        fileInputQueue?.Complete();
        try
        {
            if (process is { HasExited: false })
            {
                await Task.WhenAny(process.WaitForExitAsync(), Task.Delay(1500));
                if (!process.HasExited) process.Kill(entireProcessTree: true);
            }
        }
        catch (InvalidOperationException) { }
        catch (System.ComponentModel.Win32Exception) { }
        _sessionCancellation?.Cancel();
        _engineLifetime?.Dispose();
        _engineLifetime = null;
        _videoPipe?.Dispose();
        _videoPipe = null;
        _filePipe?.Dispose();
        _filePipe = null;
        _sessionCancellation?.Dispose();
        _sessionCancellation = null;
        process?.Dispose();
        _engine = null;
        lock (_frameLock)
        {
            if (_latestFrame is { } old) ArrayPool<byte>.Shared.Return(old.Buffer);
            _latestFrame = null;
        }
        {
            _connected = false;
            _authorized = false;
            _accessState = "offline";
            _videoPixelStream?.Dispose();
            _videoPixelStream = null;
            _videoBitmap = null;
            RemoteImage.Source = null;
            VideoPlaceholder.Visibility = Visibility.Visible;
            DotBackground.Visibility = Visibility.Visible;
            VideoStatus.Text = "等待远端视频轨道";
            MediaValue.Text = "编码 0 FPS / 解码 0 FPS";
            PolicyValue.Text = "等待媒体统计";
            SendInputSwitch.IsEnabled = false;
            ConnectButton.IsEnabled = true;
            OnlineButton.IsEnabled = true;
            DisconnectButton.IsEnabled = false;
            SetConnected(false, "已断开");
            AccessStatusText.Text = "已下线，远程桌面与键鼠访问已停止。";
            PathValue.Text = "等待连接";
            _stopping = false;
        }
    }

    private void SetConnected(bool connected, string status)
    {
        _connected = connected;
        SendInputSwitch.IsEnabled = connected && _videoBitmap is not null;
        if (!connected) SendInputSwitch.IsOn = false;
        StatusText.Text = status;
        StatusDot.Fill = new SolidColorBrush(connected ? ColorHelper.FromArgb(255, 232, 198, 117) : ColorHelper.FromArgb(255, 139, 131, 114));
        var engineRunning = _engine is { HasExited: false };
        ConnectButton.IsEnabled = _initialized && !_transitioning;
        OnlineButton.IsEnabled = _initialized && !_transitioning && !engineRunning;
        DisconnectButton.IsEnabled = engineRunning || _transitioning && !_requestedOffline;
        ChangeLocalPasswordButton.IsEnabled = _initialized && !_transitioning;
        OpenDesktopButton.IsEnabled = _authorized && _accessRole == "controller" && !_transitioning;
        FileTransferButton.IsEnabled = connected && _authorized && _accessRole == "controller" &&
            !_transitioning && string.IsNullOrEmpty(_pendingFileId);
    }

    // Local IPC: repeated 16-byte LE { magic=0x31475242, width, height, stride },
    // followed by stride*height BGRA bytes. The latest complete frame replaces
    // an older pending frame so a slow UI never builds a presentation queue.
    private async Task ReceiveVideoAsync(NamedPipeServerStream pipe, int session, CancellationToken cancellation)
    {
        try
        {
            await pipe.WaitForConnectionAsync(cancellation).ConfigureAwait(false);
            var header = new byte[16];
            while (!cancellation.IsCancellationRequested)
            {
                await pipe.ReadExactlyAsync(header, cancellation).ConfigureAwait(false);
                var magic = BinaryPrimitives.ReadUInt32LittleEndian(header.AsSpan(0, 4));
                var width = BinaryPrimitives.ReadInt32LittleEndian(header.AsSpan(4, 4));
                var height = BinaryPrimitives.ReadInt32LittleEndian(header.AsSpan(8, 4));
                var stride = BinaryPrimitives.ReadInt32LittleEndian(header.AsSpan(12, 4));
                if (magic != 0x31475242 || width < 1 || height < 1 || width > 8192 || height > 8192 ||
                    stride < width * 4 || stride > width * 4 + 4096 || (long)stride * height > 128 * 1024 * 1024)
                    throw new InvalidDataException("Invalid BGRA frame header");
                var pixels = ArrayPool<byte>.Shared.Rent(checked(stride * height));
                try
                {
                    await pipe.ReadExactlyAsync(pixels.AsMemory(0, stride * height), cancellation).ConfigureAwait(false);
                    lock (_frameLock)
                    {
                        if (session != _sessionVersion) continue;
                        if (_latestFrame is { } previous) ArrayPool<byte>.Shared.Return(previous.Buffer);
                        _latestFrame = new VideoFrame(pixels, width, height, stride);
                        pixels = null!;
                    }
                }
                finally { if (pixels is not null) ArrayPool<byte>.Shared.Return(pixels); }
            }
        }
        catch (OperationCanceledException) { }
        catch (ObjectDisposedException) { }
        catch (IOException ex)
        {
            if (!cancellation.IsCancellationRequested)
                _dispatcher.TryEnqueue(() => { if (session == _sessionVersion) AddLog("VIDEO " + ex.Message); });
        }
    }

    private void RenderLatestFrame(object? sender, object e)
    {
        VideoFrame? pending;
        lock (_frameLock) { pending = _latestFrame; _latestFrame = null; }
        if (pending is not { } frame) return;
        try
        {
            if (_videoBitmap is null || _videoBitmap.PixelWidth != frame.Width || _videoBitmap.PixelHeight != frame.Height)
            {
                _videoPixelStream?.Dispose();
                _videoBitmap = new WriteableBitmap(frame.Width, frame.Height);
                _videoPixelStream = _videoBitmap.PixelBuffer.AsStream();
                RemoteImage.Source = _videoBitmap;
                VideoPlaceholder.Visibility = Visibility.Collapsed;
                DotBackground.Visibility = Visibility.Collapsed;
                VideoStatus.Text = $"H.264 · {frame.Width} × {frame.Height} · 实时画面";
                SendInputSwitch.IsEnabled = _connected;
                UpdateDesktopImageLayout();
            }
            var buffer = _videoPixelStream!;
            buffer.Position = 0;
            if (frame.Stride == frame.Width * 4) buffer.Write(frame.Buffer, 0, frame.Stride * frame.Height);
            else for (var row = 0; row < frame.Height; row++) buffer.Write(frame.Buffer, row * frame.Stride, frame.Width * 4);
            _videoBitmap.Invalidate();
        }
        finally { ArrayPool<byte>.Shared.Return(frame.Buffer); }
    }

    private static async Task PumpInputAsync(Process process, InputCommandQueue reader, CancellationToken cancellation)
    {
        try
        {
            await foreach (var line in reader.ReadAllAsync(cancellation).ConfigureAwait(false))
            {
                await process.StandardInput.WriteLineAsync(line.AsMemory(), cancellation).ConfigureAwait(false);
                await process.StandardInput.FlushAsync(cancellation).ConfigureAwait(false);
            }
        }
        catch (IOException) { }
        catch (ObjectDisposedException) { }
        catch (InvalidOperationException) { }
        catch (OperationCanceledException) { }
    }

    private static async Task PumpFileInputAsync(NamedPipeServerStream pipe, InputCommandQueue reader, CancellationToken cancellation)
    {
        try
        {
            await pipe.WaitForConnectionAsync(cancellation).ConfigureAwait(false);
            await using var writer = new StreamWriter(pipe, new UTF8Encoding(false), 16 * 1024, leaveOpen: true)
            {
                NewLine = "\n",
                AutoFlush = false
            };
            await foreach (var line in reader.ReadAllAsync(cancellation).ConfigureAwait(false))
            {
                await writer.WriteLineAsync(line.AsMemory(), cancellation).ConfigureAwait(false);
                await writer.FlushAsync(cancellation).ConfigureAwait(false);
            }
        }
        catch (IOException) { }
        catch (ObjectDisposedException) { }
        catch (InvalidOperationException) { }
        catch (OperationCanceledException) { }
    }

    private bool CanSendInput => _connected && SendInputSwitch.IsOn &&
        RemoteViewport.FocusState != FocusState.Unfocused && _videoBitmap is not null;

    private void QueueInput(object message, bool coalesceMove = false) =>
        _inputQueue?.TryWrite(JsonSerializer.Serialize(message), coalesceMove);
    private async ValueTask<bool> QueueFileInputAsync(object message, CancellationToken cancellation)
    {
        var queue = _fileInputQueue;
        return queue is not null && await queue.WriteAsync(JsonSerializer.Serialize(message), cancellation).ConfigureAwait(false);
    }
    private void ReleaseInput() => QueueInput(new { type = "input", kind = "release_all" });
    private void SendInputSwitch_Toggled(object sender, RoutedEventArgs e)
    {
        if (!SendInputSwitch.IsOn) ReleaseInput();
    }
    private void RemoteViewport_LostFocus(object sender, RoutedEventArgs e) => ReleaseInput();
    private void RemoteViewport_PointerCaptureLost(object sender, PointerRoutedEventArgs e) => ReleaseInput();

    private (double X, double Y)? RemotePoint(PointerRoutedEventArgs e)
    {
        if (_videoBitmap is null) return null;
        // Relative-to-image coordinates include centering and ScrollViewer offset.
        var p = e.GetCurrentPoint(RemoteImage).Position;
        return DesktopPixelGeometry.Normalize(p.X, p.Y, RemoteImage.ActualWidth, RemoteImage.ActualHeight);
    }

    private void RemoteViewport_PointerMoved(object sender, PointerRoutedEventArgs e)
    {
        if (!CanSendInput || RemotePoint(e) is not { } p) return;
        var now = Stopwatch.GetTimestamp();
        if (now - _lastMoveTicks < Stopwatch.Frequency / 120) return;
        _lastMoveTicks = now;
        QueueInput(new { type = "input", kind = "move", x = p.X, y = p.Y }, coalesceMove: true);
        e.Handled = true;
    }

    private void RemoteViewport_PointerPressed(object sender, PointerRoutedEventArgs e)
    {
        RemoteViewport.Focus(FocusState.Pointer);
        if (!CanSendInput || RemotePoint(e) is not { } p) return;
        var properties = e.GetCurrentPoint(RemoteViewport).Properties;
        var button = properties.PointerUpdateKind switch
        {
            PointerUpdateKind.LeftButtonPressed => "left",
            PointerUpdateKind.RightButtonPressed => "right",
            PointerUpdateKind.MiddleButtonPressed => "middle",
            _ => null
        };
        if (button is null) return;
        if (!RemoteViewport.CapturePointer(e.Pointer)) return;
        QueueInput(new { type = "input", kind = "move", x = p.X, y = p.Y }, coalesceMove: true);
        QueueInput(new { type = "input", kind = "button", button, down = true });
        e.Handled = true;
    }

    private void RemoteViewport_PointerReleased(object sender, PointerRoutedEventArgs e)
    {
        if (!CanSendInput) return;
        var button = e.GetCurrentPoint(RemoteViewport).Properties.PointerUpdateKind switch
        {
            PointerUpdateKind.LeftButtonReleased => "left",
            PointerUpdateKind.RightButtonReleased => "right",
            PointerUpdateKind.MiddleButtonReleased => "middle",
            _ => null
        };
        if (button is null) return;
        QueueInput(new { type = "input", kind = "button", button, down = false });
        RemoteViewport.ReleasePointerCapture(e.Pointer);
        e.Handled = true;
    }

    private void RemoteViewport_PointerWheelChanged(object sender, PointerRoutedEventArgs e)
    {
        if (!CanSendInput || RemotePoint(e) is null) return;
        QueueInput(new { type = "input", kind = "wheel", delta = e.GetCurrentPoint(RemoteViewport).Properties.MouseWheelDelta });
        e.Handled = true;
    }

    private void RemoteViewport_KeyDown(object sender, KeyRoutedEventArgs e)
    {
        if (e.Key == Windows.System.VirtualKey.F11) { SetFullscreen(!_isFullscreen); e.Handled = true; return; }
        if (e.Key == Windows.System.VirtualKey.Escape) { SendInputSwitch.IsOn = false; ReleaseInput(); if (_isFullscreen) SetFullscreen(false); e.Handled = true; return; }
        if (!CanSendInput) return;
        QueueInput(new { type = "input", kind = "key", vk = (int)e.Key, down = true });
        e.Handled = true;
    }

    private void RemoteViewport_KeyUp(object sender, KeyRoutedEventArgs e)
    {
        if (!CanSendInput) return;
        QueueInput(new { type = "input", kind = "key", vk = (int)e.Key, down = false });
        e.Handled = true;
    }

    private void ShowError(string message)
    {
        ErrorText.Text = message;
        ErrorText.Visibility = Visibility.Visible;
        AddLog("ERROR " + message);
    }

    private void AddLog(string text)
    {
        var line = $"[{DateTime.Now:HH:mm:ss}] {text}";
        _logLines.Enqueue(line.Length <= 4096 ? line : line[..4096] + "…");
        while (_logLines.Count > 200) _logLines.Dequeue();
        LogBox.Text = string.Join(Environment.NewLine, _logLines);
        LogBox.SelectionStart = LogBox.Text.Length;
    }
}






