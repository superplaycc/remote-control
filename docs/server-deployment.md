# 服务端部署

当前 Rust 服务只负责信令、设备列表和 Web 管理；视频通过 WebRTC 直连或外置 TURN 转发。运行目录必须包含 web/。程序不自动读取 .env。

## Windows：使用现有编译产物

在工程根目录执行，替换两个不同的长随机令牌：

```powershell
Set-Location "E:\WorkDate\远程控制"
$env:ADMIN_TOKEN = "ADMIN_RANDOM_TOKEN"
$env:AGENT_TOKEN = "DEVICE_RANDOM_TOKEN"
$env:BIND_ADDR = "0.0.0.0:8080"
$env:RUST_LOG = "relay_control=info,tower_http=info"
.\target\release\relay-control.exe
```

另开终端检查：

```powershell
Invoke-RestMethod http://127.0.0.1:8080/api/health
```

管理页面：http://SERVER_IP:8080，填写 ADMIN_TOKEN。客户端信令：ws://SERVER_IP:8080/ws，设备令牌填写 AGENT_TOKEN。云安全组与本机防火墙按所选入口开放 TCP 8080。公网正式运行应使用下面的 TLS 反向代理。前台终端关闭会停止服务。

搬到其他 Windows 服务器时复制 relay-control.exe、web/，并附带同目录的 VCRUNTIME140.dll（工程 client/build/Release 中可取）；目标系统需要支持的 Windows/UCRT。

## Linux：长期运行

以下以 Ubuntu/Debian、已有 Rust 工具链为例。把源码放到 /opt/relay-control。Windows EXE 不能作为 Linux 服务运行，必须构建 Linux 二进制。

```bash
sudo apt-get update
sudo apt-get install -y build-essential pkg-config libssl-dev ca-certificates
cd /opt/relay-control
cargo build --release --locked -p relay-control
sudo useradd --system --no-create-home --shell /usr/sbin/nologin relay-control
sudo install -m 600 /dev/null /etc/relay-control.env
sudoedit /etc/relay-control.env
```

环境文件内容，替换令牌：

```ini
ADMIN_TOKEN=ADMIN_RANDOM_TOKEN
AGENT_TOKEN=DEVICE_RANDOM_TOKEN
BIND_ADDR=127.0.0.1:8080
RUST_LOG=relay_control=info,tower_http=info
```

创建 /etc/systemd/system/relay-control.service：

```ini
[Unit]
Description=Relay Control signaling and management
After=network-online.target
Wants=network-online.target

[Service]
User=relay-control
Group=relay-control
WorkingDirectory=/opt/relay-control
EnvironmentFile=/etc/relay-control.env
ExecStart=/opt/relay-control/target/release/relay-control
Restart=on-failure
RestartSec=3
NoNewPrivileges=true
PrivateTmp=true
ProtectSystem=strict
ProtectHome=true

[Install]
WantedBy=multi-user.target
```

保证服务用户可读取 web/ 并执行二进制：

```bash
sudo systemctl daemon-reload
sudo systemctl enable --now relay-control
curl --fail http://127.0.0.1:8080/api/health
sudo journalctl -u relay-control -n 50 --no-pager
```

## 公网 HTTPS/WSS

安装 Caddy，把 relay.example.com 的 DNS 指向服务器；开放 TCP 80/443。Caddyfile 配置：

```caddyfile
relay.example.com {
    reverse_proxy 127.0.0.1:8080
}
```

```bash
sudo caddy validate --config /etc/caddy/Caddyfile
sudo systemctl reload caddy
curl --fail https://relay.example.com/api/health
```

管理页面：https://relay.example.com；客户端信令：wss://relay.example.com/ws。后台 8080 保持只监听回环地址。Caddy 原生代理 WebSocket，无需手写 Upgrade 请求头。

## 中转备用：外置 coturn

以下为 UDP TURN 基础配置；云服务器后面有 NAT 时需要公网/内网映射。安装后编辑 /etc/turnserver.conf，替换所有大写占位符：

```bash
sudo apt-get install -y coturn
sudoedit /etc/turnserver.conf
```

```ini
listening-port=3478
fingerprint
lt-cred-mech
realm=turn.example.com
user=TURN_USER:TURN_RANDOM_PASSWORD
min-port=49160
max-port=49260
no-cli
no-tls
no-dtls
no-multicast-peers
```

如果实例网卡只有内网地址，追加：

```ini
external-ip=PUBLIC_IP/PRIVATE_IP
```

```bash
sudo systemctl enable --now coturn
sudo systemctl restart coturn
sudo journalctl -u coturn -n 30 --no-pager
```

防火墙和云安全组开放 UDP 3478、UDP 49160-49260；该端口池示例只适合初期规模，按并发容量扩展。该配置没有部署 TURN/TLS。客户端填写：

```text
STUN: stun:TURN_HOST:3478
TURN: turn:TURN_HOST:3478?transport=udp
TURN 用户名: TURN_USER
TURN 密码: TURN_RANDOM_PASSWORD
```

当前客户端关闭 ICE-TCP；不要把填写 TURN/TCP 或 TURN/TLS 地址等同于已经验证 TCP 回退。UDP TURN 仍需真实网络验收。

双方设备 ID 使用不同的 ASCII 字母/数字/连字符，并互填目标 ID；不要在信令 URL 手工添加 device_id 参数。部署后同时验证管理认证、设备注册、direct/relay 遥测和实际画面，健康接口成功不代表 TURN 可用。

这是部署模板；本次未连接外部服务器或实际安装服务。参考：Caddy 官方 reverse_proxy 文档，coturn 官方 examples/etc/turnserver.conf。
