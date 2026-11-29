# 独立远程桌面与全屏 100% 像素

## 行为
- 主界面默认只有本机凭据、连接卡片、设置、诊断与日志，不创建桌面窗口。
- 目标密码认证通过且角色为 controller 时，自动弹出独立远程桌面；被控角色不弹出。
- 普通窗口等比例自适应；全屏按收到的视频分辨率 1:1 物理像素显示，不自动铺满、不拉伸。
- 小于屏幕的画面居中留边，大于屏幕的画面可用滚动条查看完整内容。
- 分辨率切换以实际收到的新帧为准，未收到新尺寸前不把旧画面强行拉成新尺寸。
- F11 切换桌面窗口全屏，Esc 释放输入并退出全屏。关闭桌面窗口断开该会话并恢复主客户端上线；主窗口保留。

## 实现
MainWindow.Desktop.cs 管理独立 Window、全屏与生命周期。使用桌面窗口 XamlRoot.RasterizationScale 将视频像素换算为 DIPs；跨屏 DPI 变化重新布局。图像尺寸与居中原点对齐物理像素。输入使用相对 RemoteImage 的坐标，包含滚动与居中偏移，图像外不发送坐标。

## 2026-11-26 验证
- Release x64 编译、带内置配置发布成功。
- DesktopGeometry 442 项断言通过（100/125/150/200% DPI、非16:9、越界与滚动坐标）。InputQueue 与 DeviceIdentity 原回归通过。
- scripts/test-desktop-window.ps1 启动本地真实 Rust 信令与 C++ 桌面采集/编码 host，驱动实际 WinUI 客户端连接，通过：
  - 未连接无远程桌面；认证后第二窗口弹出。
  - 2560×1440 显示器上 1280×720 保持 1280×720，左右留边640、上下留边360。
  - 2560×1440 全屏 1:1，无留边。
  - 2560×1600 全屏可视区域1440高，滚动视图占90%，完整内容1600高；滚动到底并返回成功。
  - 全屏不改变主窗口；关闭桌面主进程仍存活，再次连接重新弹窗并保持1:1。
  - 两次真实 host 均干净退出0，未注入桌面点击。
- 结果：client/build/test-results/desktop-window-20261126-095721-2bd1a4-summary.json。
- 真实截图：screenshots/popup-main.png、popup-720-fullscreen.png、popup-1600-scrolled.png。
- 多 DPI 是几何单元测试覆盖；本机实际 GUI 集成在100% DPI完成，未实测跨显示器拖动。

继续使用完整 dist/RemoteControl-WinUI 目录，或解压 RemoteControl-WinUI-x64.zip；不要单独搬移 EXE。
