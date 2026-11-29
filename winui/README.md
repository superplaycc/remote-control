# WinUI 3 客户端开发说明

客户端界面由 **C# / WinUI 3** 编写，通过子进程运行 **C++20 WebRTC 引擎**。引擎负责采集、H.264 编解码、RTP、输入及文件通道；UI 通过命名管道接收 BGRA 视频和文件消息，显示连接状态与遥测。

## 当前行为

- 主界面默认 720 × 450（16:10），无边框圆角；设置在同一窗口切换视图。
- 当前设置仅有传输 / STUN-TURN、网络诊断、日志。服务器与媒体默认配置不再提供手填页面。
- 生成并保存 6 位数字设备 ID 和 8 位数字密码；支持显示、复制和修改密码。
- 启动自动注册上线；输入对方 ID 和密码，目标认证成功后才建立媒体与控制会话。
- 默认视频 **1920 × 1080 / 30 FPS / 8 Mbps**，Media Foundation 硬件 H.264 优先，不可用时软件回退。
- 控制端认证成功后打开独立桌面窗口；全屏顶栏居中自动隐藏，支持分辨率、键鼠控制和文件发送。
- 桌面布局按视频像素与屏幕 DPI 换算，不以强制拉伸填满屏幕；H.264 仍为有损编码。
- 文件后台发送到被控用户桌面，保留原文件名；同名拒绝，不覆盖或重命名，单文件最大 4 GiB。

## 构建

先在仓库根目录按 [媒体构建说明](../docs/media-build.md) 构建 C++ 引擎并导出 CA。项目使用 .NET 9 和 Windows App SDK 2.7.0，输出 win-x64。

```powershell
dotnet restore winui/RemoteControl.WinUI.csproj
dotnet publish winui/RemoteControl.WinUI.csproj -c Release -r win-x64 -p:Platform=x64 -o dist/winui
```

普通构建不含真实注册令牌，不能直接上线。要制作连接自己服务的客户端，使用受保护的本地环境文件并显式传入参数：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/build-client-defaults.ps1 -CredentialsFile "C:\PrivateBuild\remote-control.env" -ServerUrl "wss://relay.example.com/ws" -PublishDirectory "dist/winui"
```

环境文件只需自己的 AGENT_TOKEN，不要嵌入 ADMIN_TOKEN。内置令牌可以从运行包提取，不是防提取加密；源码、截图与发布说明不得携带真实凭据。

保留完整 publish 目录，包括 XBF、PRI、engine/remote-client.exe、对应 DLL 及 engine/cacert.pem。WSS 保持 CA 和主机名验证，不要绕过证书校验。

## 诊断与测试

- 引擎以 stdout JSON 行报告 ICE 路径、RTT 和媒体遥测，UI 日志保留有限行数。
- auto 模式允许软件回退；实际是否使用硬件看 Hardware: / Software: 名称，不能只看设置值。
- 独立文件 DataChannel 不等于独立物理带宽；大文件仍可能竞争网络资源。
- 当前 UI 分辨率档位为 720p30、1080p30、1440p60、2560×1600/60；没有 120 FPS 按钮。
- scripts/test-media-session.ps1 可检查本地媒体往返；client/tests/ 包含桌面几何、输入队列、身份、恢复策略与文件事件解析测试。

完整使用流程、服务部署、安装打包及限制见 [项目 README](../README.md)。
