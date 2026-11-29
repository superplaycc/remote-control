# 紧凑设置与内置媒体参数

更新日期：2026-11-26。

设置页采用单窗口视图切换，仅保留 **直连与中继、网络诊断、连接日志** 三个页面。“画面与控制”“服务器连接”不再作为可编辑设置页显示，相关参数由客户端默认值提供。

- 本机桌面共享默认请求 **1920×1080、30 FPS、8 Mbps**；硬件 H.264 编码优先，失败回退软件编码。实际帧率仍由设备、驱动与网络能力决定。
- 控制端初始画面请求默认 **1920×1080、30 FPS、8 Mbps**，可在远程桌面工具栏切换分辨率。
- 信令地址和设备注册凭证从构建时嵌入的客户端配置读取，不再允许通过设置页覆写。
- 直连与中继仍可配置 STUN/TURN；网络诊断和连接日志保留。
- 主窗口外框采用 24px 圆角，卡片 18px，输入与按钮 12–14px；系统 DWM 为无边框窗口应用原生圆角。远端画面视口保持方角，避免裁切实际像素。

相关实现：winui/MainWindow.xaml、winui/MainWindow.Settings.cs、winui/MainWindow.xaml.cs、winui/BorderlessWindowChrome.cs、client/src/main.cpp、client/src/media.hpp。

验证：dotnet build 与 C++ remote-client、media-smoke 构建通过；媒体 smoke 的硬件/软件 H.264 编码解码均通过。设置页 UI 自动化在 800×500 和 720×450 两个窗口尺寸下通过，三页导航、单窗口切换和状态保留均通过。
