# Remote Control · 远程控制

面向 Windows 的自托管远程桌面工程，包含 **C++20 WebRTC 引擎、C# / WinUI 3 客户端、Rust 信令服务和 Web 管理页面**。

采用紧凑无边框圆角界面，启动自动上线，通过对方的 **6 位设备 ID + 8 位数字密码**连接；认证通过后打开独立远程桌面，支持键鼠控制、全屏、分辨率切换和文件发送。

> **项目状态**：已有可构建实现，不是纯 UI 演示。默认视频为 **1920 × 1080 / 30 FPS / 8 Mbps**，硬件编码优先。实际性能仍需按 GPU、驱动与网络验收，**2K120 是配置 / 验收目标，不是已保证的持续性能**。

## 目录

- [界面预览](#界面预览)
- [功能与默认参数](#功能与默认参数)
- [架构与连接流程](#架构与连接流程)
- [客户端使用](#客户端使用)
- [服务端部署](#服务端部署)
- [从源码构建](#从源码构建)
- [测试与验收](#测试与验收)
- [故障排查](#故障排查)
- [安全与发布边界](#安全与发布边界)
- [已知限制](#已知限制)
- [工程结构与文档](#工程结构与文档)

## 界面预览

以下为开发阶段的**真实历史界面截图**，不是当前版本逐像素快照。设备标识、密码及远程桌面内容已作不透明遮挡；未发布真实服务器配置。历史菜单和布局可能与当前代码不同。

### 主界面

![远程控制主界面，设备标识与密码已遮挡](docs/images/ui-home.png)

### 设置视图

![同窗口设置视图，历史版本示例](docs/images/ui-settings.png)

当前设置仅保留传输 / STUN-TURN、网络诊断和连接日志。截图中旧的画面、服务器设置项目已移除；这些默认参数改为构建时内置，不再作为设置页面显示。

### 独立远程桌面

![远程桌面历史全屏示例，远端内容已遮挡](docs/images/ui-desktop.png)

连接前不显示远程桌面；认证通过后，控制端弹出独立窗口。当前顶栏在屏幕上方居中单行显示，含文件发送、分辨率、鼠标控制和全屏操作，悬停展开、离开隐藏。

## 功能与默认参数

| 模块 | 当前实现 |
| --- | --- |
| 桌面采集 | Windows DXGI Desktop Duplication |
| 视频编码 | Media Foundation H.264；硬件 MFT 优先，不可用时软件回退 |
| 媒体网络 | WebRTC RTP/SRTP；ICE 优先直连，外置 TURN 提供中继备用 |
| 解码显示 | Media Foundation 解码；BGRA 帧经命名管道交给 WinUI |
| 设备身份 | 本地随机生成并持久化 6 位数字 ID、8 位数字远控密码 |
| 连接认证 | 目标端 HMAC-SHA256 挑战响应；注册令牌不等于远控密码 |
| 输入控制 | 鼠标、键盘、滚轮；视频坐标与滚动 / DPI 换算 |
| 桌面窗口 | 独立窗口、全屏、原始像素布局；不为铺满屏幕而强制拉伸 |
| 文件发送 | 控制端 → 被控端桌面；后台传输、进度、速率；单文件最大 4 GiB |
| 主界面 | WinUI 3，默认 720 × 450（16:10），无边框圆角、同窗口设置导航 |
| 管理服务 | Rust + Tokio + Axum；在线设备、配对、信令、健康检查、Web 控制台 |
| 安装交付 | 简体中文 Inno Setup 图形向导；可改安装路径、快捷方式及卸载入口 |

远程桌面顶栏提供以下请求档位。**请求参数不等于实测帧率**，实际还受源桌面、编码、解码与网络限制。

| 分辨率 | 请求帧率 | 目标码率 |
| --- | ---: | ---: |
| 1280 × 720 | 30 FPS | 5 Mbps |
| **1920 × 1080（默认）** | **30 FPS** | **8 Mbps** |
| 2560 × 1440 | 60 FPS | 20 Mbps |
| 2560 × 1600 | 60 FPS | 24 Mbps |

引擎可通过环境参数请求更高帧率；**当前 UI 没有 120 FPS 档位**。接收端算力不足时会主动限帧，避免旧画面积压。100% 像素显示只描述几何映射，H.264 本身仍为有损编码。

## 架构与连接流程

```text
WinUI 主界面 ← 本地命名管道 / 进程通信 → C++ 引擎
                                          │
                     WSS 注册 / 配对 / SDP / ICE
                                          │
                      Rust 信令服务 + Web 管理

C++ 被控端 ←──── WebRTC P2P / 外置 TURN ────→ C++ 控制端
             视频：RTP/SRTP；输入 / 文件：DataChannel
```

**Rust 服务不是 TURN，也不转发视频。** 仅部署 Rust 服务不能解决所有 NAT 下的媒体连通问题；中继备用需要另外部署 TURN 并配置两端。

1. 客户端通过 WSS 连接信令服务，以设备注册令牌注册上线。
2. 控制端输入目标 ID 和密码，发起配对。
3. 目标端产生随机挑战，控制端生成 HMAC 证明；目标端本地验证密码，服务端约束方向、握手状态和授权路由。
4. 认证成功后交换 SDP / ICE，尝试 WebRTC 直连；已配置的 TURN 可提供中继。
5. 视频走 RTP/SRTP，输入与文件走各自的 DataChannel；解码帧交给控制端独立窗口。
6. 会话结束后撤销授权，主客户端可恢复上线等待。

### 已实现的低延迟策略

- D3D11 VideoProcessor 优先缩放并转换 NV12，不支持时回退 CPU。
- 编解码低延迟配置、解码队列预算；过载时丢弃积压依赖链并等待关键帧。
- UI 只保留最新视频帧；鼠标连续移动合并，按钮和键盘事件保序。
- 接收算力反馈限制采集帧率；文件发送使用独立通道和后台分块。

以上不是全链路 GPU 零拷贝，也不是完整的动态码率拥塞控制。控制通道 RTT 不代表操作到画面显示的端到端延迟。

## 客户端使用

### 连接另一台电脑

1. 双方安装兼容协议版本的客户端。便携包必须完整解压，不能只复制 EXE。
2. 打开后等待上线；首次启动生成设备 ID 和密码，之后启动及覆盖升级复用。
3. 控制端输入**对方**的设备 ID 和密码，不要填写本机 ID。
4. 认证成功后打开独立远程桌面；启用键鼠发送并聚焦画面后操作。
5. 调整窗口大小或从顶栏切换分辨率；F11 切换全屏，Esc 释放输入并退出全屏。
6. 关闭远程桌面结束当前会话，主客户端保持运行；修改本机密码会撤销当前会话授权。

本机身份保存在当前用户的 %LOCALAPPDATA%\RelayControl\ 下。ID 是本地随机持久化标识，不是硬件指纹，也不是服务器签发的永久设备账号；当前不保证碰撞时自动重新分配。

### 全屏、DPI 与画质

按实际收到的帧尺寸和屏幕 DPI 计算物理像素布局，不把低分辨率画面强行铺满高分辨率屏幕。小画面可以居中留边，大于可视区域的画面通过滚动查看。

分辨率请求以收到新尺寸帧为准，不会提前拉伸旧画面假装生效。H.264 压缩、源桌面缩放与码率仍影响文字清晰度，**1:1 显示不等于无损画质**。

### 文件传输

在远程桌面顶部、分辨率选项之前点击文件传输按钮并选择文件。后台传输显示进度及速度，设计上不阻塞远程窗口的其他操作。

- 当前方向为**控制端发送到被控端**，不是双向文件管理器。
- 默认保存到被控用户的 Windows 桌面，包括系统重定向 / OneDrive 桌面。
- 保留原文件名；同名时拒绝接收，**不覆盖、不自动重命名**。
- 单文件上限 4 GiB；不支持文件夹递归与断点续传。
- 文件与视频仍共享带宽；独立通道不等于大文件发送绝不会影响画质。

## 服务端部署

### 本地启动

需要 Rust 工具链。在仓库根目录设置环境变量后运行。程序**不会自动读取 .env**；以下均为占位值，请生成两个不同的随机令牌。

```powershell
$env:ADMIN_TOKEN = "REPLACE_WITH_RANDOM_ADMIN_TOKEN"
$env:AGENT_TOKEN = "REPLACE_WITH_DIFFERENT_RANDOM_AGENT_TOKEN"
$env:BIND_ADDR = "127.0.0.1:8080"
$env:RUST_LOG = "relay_control=info,tower_http=info"
cargo run --locked -p relay-control
```

从仓库根目录启动，以便读取 web/ 静态资源。打开 http://127.0.0.1:8080，管理页面填写 ADMIN_TOKEN。

| 入口 | 用途 |
| --- | --- |
| GET /api/health | 健康检查，不代表媒体或 TURN 已连通 |
| GET /api/devices | 在线设备列表，需要管理员 Bearer 令牌 |
| /ws | 客户端注册、配对和 SDP / ICE 信令 |
| / | Web 管理页面 |

### 公网与中继备用

公网使用 HTTPS / WSS 反向代理，后端优先只监听回环地址；环境文件由 systemd 等进程管理器加载。参见 [服务端部署、TLS 和 coturn 示例](docs/server-deployment.md)。

引擎用 REMOTE_TURN_URL、REMOTE_TURN_USER、REMOTE_TURN_PASS 配置 TURN，也可在客户端传输设置中填写。当前实现关闭 ICE-TCP；填写 TURN/TCP 或 TURN/TLS 地址不代表已经验证 TCP 回退。

## 从源码构建

### 工具链

| 组件 | 依赖 |
| --- | --- |
| C++ 引擎 | Windows x64；VS 2022 C++ 桌面工具、Windows SDK、CMake ≥ 3.24 |
| WinUI | .NET 9 SDK；项目引用 Windows App SDK 2.7.0，目标 win-x64 |
| 信令服务 | Rust；依赖版本由 Cargo.lock 锁定 |
| 部分测试 | Node.js、Windows PowerShell 5.1 或 PowerShell 7 |
| 安装包 | Inno Setup 6 |

采集需要可交互的 Windows 桌面，不能把这条 Windows 媒体管线当作 Linux 无头客户端运行。以下命令均在仓库根目录执行。

### 1. 构建 C++ 引擎

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/bootstrap-media-deps.ps1
cmake -S client -B client/build -DCMAKE_CONFIGURATION_TYPES=Release -DBUILD_TESTING=ON
cmake --build client/build --config Release --parallel 8
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/export-windows-ca.ps1
```

依赖脚本固定 libdatachannel v0.23.2 等来源并校验下载 SHA-256。必须构建启用媒体的 DLL，不能用缺失 RTP 导出的 NuGet 预编译 DLL 替换。详见 [媒体依赖及 CA 证书](docs/media-build.md)。

### 2. 构建 WinUI

普通源码构建可检查界面，但**不含真实注册凭据，不能直接上线**；当前 UI 已没有手填服务器配置页。

```powershell
dotnet restore winui/RemoteControl.WinUI.csproj
dotnet publish winui/RemoteControl.WinUI.csproj -c Release -r win-x64 -p:Platform=x64 -o dist/winui
```

制作连接自有服务的客户端时，在受保护的本地环境文件中配置 AGENT_TOKEN，显式传入该文件和 WSS 地址：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/build-client-defaults.ps1 -CredentialsFile "C:\PrivateBuild\remote-control.env" -ServerUrl "wss://relay.example.com/ws" -PublishDirectory "dist/winui"
```

私有文件格式为 AGENT_TOKEN=YOUR_DEVICE_REGISTRATION_TOKEN，不需要 ADMIN_TOKEN；不要提交此文件。脚本将注册配置作为程序集资源嵌入，结束时删除临时 JSON。

输出须保留引擎、DLL、XBF / PRI、资源及 engine/cacert.pem。WSS 验证证书和主机名；不要通过关闭验证修复证书错误。

### 3. 构建 Rust 服务

```powershell
cargo build --release --locked -p relay-control
```

部署时保留 web/ 并设置正确工作目录。客户端与服务端应使用兼容的配对协议版本。

### 4. 打包简体中文安装程序

完成客户端 publish 后运行，显式指定输出目录，避免脚本的历史默认目录指向旧包：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/package-installer.ps1 -PayloadPath "dist/winui" -OutputPath "dist/install.exe"
```

生成 Inno Setup 图形向导，不是 CMD 自解压脚本；安装路径可修改，包含快捷方式选项和标准卸载入口。脚本会检查必要文件及私有构建输入泄漏。

## 测试与验收

以下是验证入口，**不是本次文档更新重新跑过的性能结果**：

```powershell
cargo test --locked -p relay-control
ctest --test-dir client/build -C Release --output-on-failure
node scripts/test-access-protocol.mjs
node scripts/smoke-test.mjs
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/test-media-session.ps1
```

- Node 脚本需先启动测试服务，设置 REMOTE_TEST_URL 和 REMOTE_TEST_AGENT_TOKEN；管理 API 冒烟另需 REMOTE_TEST_ADMIN_TOKEN。
- 媒体测试需构建 Rust 服务和 C++ 引擎，并提供可采集桌面。可用 -EncoderMode hardware 检查严格硬件路径、-UnexpectedServerClose 检查异常断线退出。
- client/tests/ 另含输入队列、设备身份、桌面几何、引擎恢复和文件事件解析测试项目。
- 测试应使用独立本地服务与测试凭据，不向源码写入真实部署凭据。

验收应记录**实际编码器、实际 encode/decode FPS、direct / relay、丢帧、码率、队列等待、端到端操作延迟**。本机双进程回归不等于两台真实设备或异地公网验收。详见 [硬件编码](docs/hardware-encoding.md)、[低延迟策略及测量口径](docs/lan-latency.md)。

## 故障排查

| 现象 | 优先检查 |
| --- | --- |
| EXE 无法启动 | 使用完整安装 / publish 目录，核对 DLL、XBF、PRI、engine/ 和 x64 输出 |
| 提示缺少注册凭据 | 使用 build-client-defaults.ps1，显式传私有配置和自己的 WSS 地址 |
| 无法上线 | WSS 可达性、证书主机名与 CA、注册令牌一致性、重复设备 ID |
| 管理页 401 | 使用 ADMIN_TOKEN，不是设备注册令牌或远控密码 |
| 已上线但远控失败 | 双端协议版本、目标密码、设备是否已占用、ICE / UDP / TURN |
| 延迟逐渐增大 | 看实际编码器、decode FPS、队列丢帧、direct / relay，降低请求档位对照 |
| 硬件编码未启用 | auto 可软件回退；检查实际 Hardware: / Software: 名称与原因 |
| 全屏没有铺满 | 原始像素设计会留边或滚动，不通过强制拉伸填满屏幕 |
| 文件被拒绝 | 检查 4 GiB 限制、被控桌面同名文件、磁盘空间、会话状态 |

## 安全与发布边界

- ID 只是查找标识；AGENT_TOKEN 注册信令；远控密码在目标端认证；ADMIN_TOKEN 用于管理 API。不要混用。
- 配对使用随机挑战和 HMAC-SHA256，密码不直接随信令发送；修改密码或断开会话会撤销授权。
- 8 位数字密码熵有限，不能当作高强度长期密钥；握手证明不能消除离线猜测风险。共享注册令牌也不提供永久设备所有权。
- 密码文件以当前用户 ACL 保护，不是硬件绑定保险箱；复制用户数据可能复制 ID 与密码。
- 内嵌设备令牌只是免手填，**不是防提取加密**。运行包中含可提取凭据，需要管理分发和轮换。
- 不提交真实 .env、密码文件、私有构建输入或带凭据的安装包；不要把 dist/、artifacts/、winui/bin/、winui/obj/ 当作源码上传。
- README 只使用经审阅的 docs/images/，不发布原始历史截图及内部运维记录。

## 已知限制

- 桌面端当前为 Windows x64；没有 macOS / Linux 桌面客户端实现。
- 默认主显示器；不承诺旋转屏、多显示器选择、UAC 安全桌面或高权限窗口控制。
- 当前视频为 H.264；没有 HEVC / AV1 或完整 GPU 零拷贝管线。
- 硬件编码通过 Media Foundation MFT 枚举，并非直接集成 NVENC / QSV / AMF SDK；可用性取决于驱动。
- 没有 FEC；接收算力限帧不等于完整的网络拥塞控制或动态自适应码率。
- TURN 必须另外部署，Rust 信令服务不能代替 TURN。
- 6 位 ID 没有全局唯一与离线永久归属保证，服务主要维护内存中的在线状态。
- 文件发送是单向单文件流程，不是双向文件浏览、目录同步或断点续传。
- 未保证固定毫秒级端到端延迟、所有 GPU / 驱动兼容性或持续 2K120。

## 工程结构与文档

```text
client/       C++20 采集、编解码、WebRTC、输入、文件与测试
winui/        C# / WinUI 3 主界面、桌面窗口、引擎进程管理
server/       Rust / Axum 信令、设备及配对管理
web/          Web 管理控制台静态资源
scripts/      依赖、构建、测试、部署、Inno Setup 打包
docs/         协议、部署和开发阶段验证记录
docs/images/  经脱敏审阅的 README 截图
```

- [WinUI 开发说明](winui/README.md)
- [服务端部署与 TURN](docs/server-deployment.md)
- [媒体依赖及证书](docs/media-build.md)
- [配对认证协议](docs/access-protocol.md)
- [硬件编码与验收](docs/hardware-encoding.md)
- [低延迟设计及历史验证](docs/lan-latency.md)
- [远程桌面、DPI 与窗口行为](docs/desktop-window.md)

部分 docs/ 是带日期的开发记录，不代表当前全部界面或性能，默认参数以源码及本 README 为准。第三方依赖的版本、来源和校验记录见依赖脚本；各依赖保留各自许可证，本仓库未另行授予统一开源许可证。
