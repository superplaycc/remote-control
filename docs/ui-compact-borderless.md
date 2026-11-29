# 紧凑无边框 UI

2026-11-26。主窗口初始尺寸 800×600，最小尺寸 660×460；黑金配色，双卡片紧凑布局，日志默认折叠。主窗口与独立远程桌面移除原生边框和标题栏，保留自绘最小化、关闭、拖动区域及边缘缩放。

实现位于 `winui/MainWindow.xaml`、`winui/App.xaml`、`winui/BorderlessWindowChrome.cs`、`winui/MainWindow.Chrome.cs`、`winui/MainWindow.Desktop.cs`。WM_NCCALCSIZE 消除非客户区留白；最大化采用显示器工作区。

已验证：发布构建成功；原生 smoke 的 Window 与 Client 均为 800×600，自绘最小化与关闭正常，左右/角落缩放命中测试通过。真实桌面回归通过，证据 `client/build/test-results/desktop-window-20261126-101409-7ed89b-summary.json`，耗时 17.89 秒；覆盖连接后弹窗、720p/1440p 全屏 100% 像素、1600p 滚动、关闭与重连，两轮 host 均正常退出。

未逐项实测多显示器混合 DPI、触摸操作和全部辅助技术；不把命中测试等同于所有拖动手势验证。媒体引擎、设备身份与服务器部署未修改。
