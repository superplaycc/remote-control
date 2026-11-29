# 低延迟远控优化（2026-11-26）

## 本次变更

- 输入读取从 20 ms 轮询改为阻塞读取，退出时取消阻塞 IO；连续鼠标移动合并，按钮和键盘仍可靠保序。
- 显式配置 H.264 编码、解码低延迟模式。
- 采集优先使用 D3D11 VideoProcessor 缩放并转换 NV12，不支持时回退 CPU。这不是 GPU 零拷贝，也不是新增硬件解码器。
- 接收端 NV12 到 BGRA 使用 SSE2，逐通道与原转换公式核对。
- 解码待处理队列最多 3 帧、50 ms 年龄预算；过载丢弃依赖链并等待 IDR，避免展示持续积压的旧画面。单次解码耗时不受该队列预算保证。
- 根据接收端解码耗时 EWMA 的 90% 预算动态限制采集 FPS，不降低分辨率，不反复重开编码器。请求 120 FPS 不代表强行以 120 FPS 压垮较慢接收端。
- UI 保持单最新视频帧，复用像素写入流；日志限制 200 行。
- 修正异步硬件编码器退出顺序：EOS、DrainComplete、显式 IMFShutdown 完成之后才释放对象；根据真实转储修复此前压力测试发现的 NVIDIA 异步工作队列收尾崩溃。采集启停统一加锁。

## 诊断字段

- `control_rtt_ms`：应用控制通道 Ping/Pong 往返，不是画面端到端延迟。
- `decode_queue_ms` / `decode_ms`：最近一次队列等待与本地解码处理耗时。
- `capture_convert_ms` / `encode_submit_ms`：主机最近一次采集转换、提交编码耗时；异步提交耗时不等于完整编码延迟。
- `gpu_conversion`：主机是否实际使用 GPU 色彩转换。
- `effective_fps_limit`：当前采集限帧值，不是实测 FPS；实际帧率看 `encode_fps` / `decode_fps`。

## 对照验证

同一台 RTX 3060 电脑上的本机双进程 P2P 直连测试，不是两台局域网设备的实测结果，也没有测量操作到屏幕的完整延迟。

- 优化前，2K60 的编码约 54–58 FPS，解码约 6–8 FPS，持续产生队列丢帧。证据：`client/build/test-results/media-20261126-074748-552ce1-*.stdout.log`。
- 优化后，2K60 的稳态解码约 55–60 FPS；一次通过测试收到 335 帧，队列采样平均 0.008 ms、解码处理采样平均 13.73 ms。证据：`client/build/test-results/media-20261126-075427-a787ee-summary.json`。
- 2K、请求 120 FPS、20 Mbps 的测试已通过，收到 360 帧；接收算力反馈会降低实际采集 FPS，并不宣称持续 120 FPS。证据：`client/build/test-results/media-20261126-075739-026044-summary.json`。
- 最终异步关停修复后，连续 6 次 2K60 会话通过，包含 3 次强制关闭信令服务器（stdin 保持打开）。双端均正常退出，硬编码器日志报告 drain complete / shutdown completed=1。证据：`media-20261126-080450-63bd33` 至 `media-20261126-080510-e4afaa` 的测试记录。有限次回归不代表所有驱动版本均已验证。
- 最终版本再次通过 2K、请求 120 FPS、20 Mbps 测试（462 帧，约 8.92 秒含建立/退出），以及 720p30 软件路径断线测试（68 帧）。证据：`media-20261126-080548-1882c5-summary.json`、`media-20261126-080557-8707f9-summary.json`。帧数不是持续 120 FPS 的证据。

```powershell
# 在项目根目录运行
& './client/build/Release/media-smoke.exe' --framing-only
& './scripts/test-media-session.ps1' -EncoderMode hardware -Width 2560 -Height 1440 -Fps 60 -MinimumFrames 60 -MinimumSessionSeconds 6
& './scripts/test-media-session.ps1' -EncoderMode hardware -Width 2560 -Height 1440 -Fps 120 -BitrateBps 20000000 -MinimumFrames 60 -MinimumSessionSeconds 8
& './scripts/test-media-session.ps1' -EncoderMode hardware -UnexpectedServerClose
& 'C:/Program Files/dotnet/dotnet.exe' run --project client/tests/input-queue/InputQueue.Tests.csproj -c Release
```

实际使用请更新控制端和被控端的完整客户端目录，并确认诊断显示 `direct`。保留公网 TURN 备用，无需修改服务器部署。
