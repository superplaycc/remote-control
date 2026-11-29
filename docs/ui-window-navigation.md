# 窗口内多视图导航

2026-11-26。主窗口保留无边框标题区，内容区按“远程控制 / 设置”切换，不通过 ContentDialog、新 Window、浮层或遮罩呈现设置。

首页标题行右侧点击“设置”进入同窗口设置视图；设置页左上角返回按钮返回远程控制。三组原控件保留原实例，配置输入、展开状态与统计更新不会因导航被重建；导航不启动/停止引擎，也不改变设备凭证。窗口尺寸不随页面切换重置。

连接与画面设置、网络诊断、连接日志均在设置视图中；长内容使用窗口内滚动。焦点随视图切换移至返回/设置按钮，防止键盘落在隐藏首页。已连接的独立远程桌面和原有全屏行为保持不变。

主要实现：winui/MainWindow.xaml、winui/MainWindow.Settings.cs。测试入口：scripts/test-settings-ui.ps1、scripts/test-client-lifetime.ps1、scripts/test-desktop-window.ps1。实际结果见 client/build/test-results 中对应本次摘要。
## 本次验证
发布构建成功。设置导航真实 UIA 回归通过：settings-navigation-20261126-111612-2bc9a2-summary.json（3.93 秒），确认 HWND/窗口数量不增、无设置弹窗、页面互斥、返回及控件输入状态保持。
远程桌面回归通过：desktop-window-20261126-111646-0b2ccb-summary.json（17.92 秒），两个 host 均正常退出。公网上线/单实例/退出回收回归通过：client-lifetime.json（5.967 秒）。桌面几何 442 项断言与输入队列测试通过。
截图：docs/screenshots/navigation-home.png、navigation-settings.png。未逐项实测触摸、屏幕阅读器和混合 DPI 多显示器。
