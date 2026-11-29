# 硬件 H.264 编码与验收

C++ 引擎提供三种编码模式。WinUI 高级设置提供“硬件优先”和“软件兼容”两种选择；严格硬件模式用于命令行和验收。在直接启动 C++ 引擎前设置 `REMOTE_VIDEO_ENCODER`：

- `auto`：优先硬件编码；不可用时回退软件并报告原因。
- `software`：强制软件编码，用于兼容性诊断和回归。
- `hardware`：严格硬件模式；硬件不可用时明确报错，不静默回退。

实际编码器名称使用 `Hardware:` / `Software:` 前缀。不能仅凭选择了 `auto` 就认定硬件已经启用。

```powershell
$env:REMOTE_VIDEO_ENCODER = 'auto'
# 对直接运行的引擎生效；WinUI 以界面选择为准。
```


在 `E:\WorkDate\远程控制` 下执行（需要可采集的 Windows 桌面）：

```powershell
# 默认回归：自动选择和强制软件路径各运行一次。
& '.\client\build\Release\media-smoke.exe'

# 硬件严格探测：没有可用硬件编码器时显式返回非零，不算通过。
& '.\client\build\Release\media-smoke.exe' --encoder=hardware

# 单独定位自动选择/软件回退问题。
& '.\client\build\Release\media-smoke.exe' --encoder=auto
& '.\client\build\Release\media-smoke.exe' --encoder=software
```

测试输出包含请求模式、实际编码器、回退原因、编码访问单元数和解码帧数。

每次往返还检查：

- 实际编码器与强制模式一致。
- 未报告采集/编码运行时错误。
- 输出为 Annex-B H.264，存在 IDR。
- 请求关键帧之后继续出现 IDR。
- 至少 10 个非空、尺寸匹配的 BGRA 解码帧。

这些检查证明该桌面环境下的媒体功能，不等同于公网端到端延迟测试，也不证明 2K120 帧率。
