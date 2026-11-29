#!/bin/sh
# First deployment only. No package installation or production service changes.
set -eu
umask 077
export LC_ALL=C
PATH=/usr/sbin:/usr/bin:/sbin:/bin
export PATH
ROOT=/opt/relay-control
ENV_FILE=/etc/relay-control.env
UNITS='relay-control.service relay-control-tls.service relay-control-cert-reload.service relay-control-cert-reload.timer'
fail() { printf '%s\n' "ERROR: $*" >&2; exit 1; }
[ "$(id -u)" -eq 0 ] || fail 'Run as root.'
[ "$#" -eq 2 ] || fail 'Usage: sh deploy-isolated.sh ARTIFACT.tar.gz RELEASE_ID'
ARTIFACT=$(readlink -f -- "$1")
RELEASE=$2
case "$RELEASE" in ''|*[!A-Za-z0-9._-]*|.|..) fail 'Invalid release ID.';; esac
[ -f "$ARTIFACT" ] || fail 'Artifact not found.'
for command in systemctl systemd-analyze ss tar openssl curl ufw getent useradd install nginx grep awk mktemp readlink find; do
    command -v "$command" >/dev/null 2>&1 || fail "Missing dependency: $command; no packages were installed."
done
[ "$(uname -m)" = x86_64 ] || fail 'Expected x86_64 host.'
[ -e /sys/fs/cgroup/cgroup.controllers ] || fail 'cgroup v2 is required.'
[ -x /usr/sbin/nginx ] || fail '/usr/sbin/nginx is required.'
for path in "$ROOT" "$ENV_FILE" /run/relay-control-tls; do
    [ ! -e "$path" ] && [ ! -L "$path" ] || fail "First-deploy guard: $path already exists."
done
for unit in $UNITS; do
    [ "$(systemctl show -p LoadState --value "$unit")" = not-found ] || fail "Unit already exists: $unit"
    [ ! -e "/etc/systemd/system/$unit" ] && [ ! -L "/etc/systemd/system/$unit" ] || fail "Unit path exists: $unit"
done
! getent passwd relay-control >/dev/null || fail 'User relay-control already exists.'
! getent group relay-control >/dev/null || fail 'Group relay-control already exists.'
for port in 18080 18443; do
    [ -z "$(ss -H -ltn "sport = :$port")" ] || fail "TCP port $port is already in use."
done
ufw status | grep -q '^Status: active$' || fail 'UFW must already be active; script never enables it.'
! ufw status | grep -q '18443' || fail 'A pre-existing UFW rule references 18443.'
CERT=/etc/letsencrypt/live/myaion.cn/fullchain.pem
KEY=/etc/letsencrypt/live/myaion.cn/privkey.pem
[ -r "$CERT" ] && [ -r "$KEY" ] || fail 'Existing certificate/key unavailable.'
openssl x509 -in "$CERT" -noout -checkend 86400 >/dev/null || fail 'Certificate expires within 24 hours.'
openssl x509 -in "$CERT" -noout -checkhost myaion.cn >/dev/null || fail 'Certificate does not cover myaion.cn.'
TMP=$(mktemp -d /var/tmp/relay-control-deploy.XXXXXX)
DEPLOY_STARTED=0
UFW_ADDED=0
cleanup() {
    status=$?
    trap - EXIT HUP INT TERM
    if [ "$status" -ne 0 ] && [ "$DEPLOY_STARTED" -eq 1 ]; then
        systemctl stop relay-control-cert-reload.timer relay-control-tls.service relay-control.service 2>/dev/null || :
        systemctl disable relay-control-cert-reload.timer relay-control-tls.service relay-control.service 2>/dev/null || :
        if [ "$UFW_ADDED" -eq 1 ]; then ufw --force delete allow 18443/tcp comment 'relay-control-isolated-18443' >/dev/null 2>&1 || :; fi
        printf '%s\n' 'Deployment failed; only new project services stopped. Files/account retained for inspection.' >&2
    fi
    rm -f -- "$TMP/names" "$TMP/types" "$TMP/health-http" "$TMP/health-https"
    rmdir -- "$TMP" 2>/dev/null || :
    exit "$status"
}
trap cleanup EXIT
trap 'exit 130' HUP INT TERM
# Reject traversal, links and special files before extraction.
tar -tzf "$ARTIFACT" >"$TMP/names"
tar -tvzf "$ARTIFACT" >"$TMP/types"
awk '
{ p=$0; sub(/^\.\//, "", p);
  if (p == "" || p == "." || p == "./") next;
  if (p ~ /^\// || p ~ /(^|\/)\.\.(\/|$)/ || p ~ /[[:cntrl:]]/) exit 1;
  if (p != "relay-control" && p != "web" && p !~ /^web\//) exit 1;
}' "$TMP/names" || fail 'Unexpected or unsafe artifact path.'
awk 'substr($0,1,1) != "-" && substr($0,1,1) != "d" { exit 1 }' "$TMP/types" || fail 'Artifact links/special files are not accepted.'
useradd --system --user-group --home-dir /nonexistent --no-create-home --shell /usr/sbin/nologin relay-control
install -d -m 0755 "$ROOT/releases/$RELEASE"
DEPLOY_STARTED=1
tar -xzf "$ARTIFACT" --no-same-owner --no-same-permissions -C "$ROOT/releases/$RELEASE"
[ -f "$ROOT/releases/$RELEASE/relay-control" ] && [ -d "$ROOT/releases/$RELEASE/web" ] || fail 'Artifact must contain relay-control and web/.'
chmod 0755 "$ROOT" "$ROOT/releases" "$ROOT/releases/$RELEASE" "$ROOT/releases/$RELEASE/relay-control"
find "$ROOT/releases/$RELEASE/web" -type d -exec chmod 0755 {} +
find "$ROOT/releases/$RELEASE/web" -type f -exec chmod 0644 {} +
ln -s "releases/$RELEASE" "$ROOT/current"
# Tokens are generated on the host and never printed. Do not run with sh -x.
{
    printf 'ADMIN_TOKEN='; openssl rand -hex 32
    printf 'AGENT_TOKEN='; openssl rand -hex 32
    printf '%s\n' 'BIND_ADDR=127.0.0.1:18080' 'TOKIO_WORKER_THREADS=2' 'RUST_LOG=relay_control=info,tower_http=warn'
} >"$ENV_FILE"
chmod 0600 "$ENV_FILE"
cat > /etc/systemd/system/relay-control.service <<'UNIT'
[Unit]
Description=Isolated relay-control signaling
After=network.target
StartLimitIntervalSec=60
StartLimitBurst=3
[Service]
Type=simple
User=relay-control
Group=relay-control
WorkingDirectory=/opt/relay-control/current
EnvironmentFile=/etc/relay-control.env
ExecStart=/opt/relay-control/current/relay-control
Restart=on-failure
RestartSec=10
TimeoutStopSec=15
CPUQuota=20%
CPUWeight=10
MemoryHigh=128M
MemoryMax=256M
MemorySwapMax=0
TasksMax=64
LimitNOFILE=1024
Nice=10
IOSchedulingClass=idle
IOWeight=10
OOMScoreAdjust=500
CapabilityBoundingSet=
AmbientCapabilities=
NoNewPrivileges=yes
PrivateTmp=yes
PrivateDevices=yes
ProtectSystem=strict
ProtectHome=yes
ProtectKernelTunables=yes
ProtectKernelModules=yes
ProtectControlGroups=yes
RestrictSUIDSGID=yes
RestrictAddressFamilies=AF_UNIX AF_INET AF_INET6
UMask=0077
StandardOutput=journal
StandardError=journal
LogRateLimitIntervalSec=30s
LogRateLimitBurst=100
[Install]
WantedBy=multi-user.target
UNIT
cat > "$ROOT/nginx.conf" <<'NGINX'
user relay-control relay-control;
worker_processes 1;
pid /run/relay-control-tls/nginx.pid;
error_log stderr warn;
events { worker_connections 256; }
http {
    access_log off;
    server_tokens off;
    client_body_temp_path /run/relay-control-tls/client_temp;
    proxy_temp_path /run/relay-control-tls/proxy_temp;
    fastcgi_temp_path /run/relay-control-tls/fastcgi_temp;
    uwsgi_temp_path /run/relay-control-tls/uwsgi_temp;
    scgi_temp_path /run/relay-control-tls/scgi_temp;
    map $http_upgrade $connection_upgrade { default upgrade; '' close; }
    limit_conn_zone $binary_remote_addr zone=relay_per_ip:1m;
    limit_conn_zone $server_name zone=relay_total:1m;
    limit_req_zone $binary_remote_addr zone=relay_requests:1m rate=10r/s;
    server {
        listen 0.0.0.0:18443 ssl;
        server_name myaion.cn;
        ssl_certificate /etc/letsencrypt/live/myaion.cn/fullchain.pem;
        ssl_certificate_key /etc/letsencrypt/live/myaion.cn/privkey.pem;
        ssl_protocols TLSv1.2 TLSv1.3;
        ssl_session_cache shared:relay_tls:1m;
        ssl_session_timeout 10m;
        limit_conn relay_per_ip 32;
        limit_conn relay_total 64;
        limit_conn_status 429;
        limit_req zone=relay_requests burst=20 nodelay;
        limit_req_status 429;
        client_max_body_size 1m;
        client_header_timeout 10s;
        client_body_timeout 10s;
        keepalive_timeout 15s;
        send_timeout 15s;
        location / {
            proxy_pass http://127.0.0.1:18080;
            proxy_http_version 1.1;
            proxy_set_header Host $host;
            proxy_set_header Upgrade $http_upgrade;
            proxy_set_header Connection $connection_upgrade;
            proxy_set_header X-Forwarded-For $remote_addr;
            proxy_set_header X-Forwarded-Proto https;
            proxy_connect_timeout 3s;
            proxy_read_timeout 15s;
            proxy_send_timeout 15s;
            proxy_buffering off;
        }
    }
}
NGINX
cat > /etc/systemd/system/relay-control-tls.service <<'UNIT'
[Unit]
Description=Isolated relay-control TLS nginx (not nginx.service)
After=network.target relay-control.service
Requires=relay-control.service
StartLimitIntervalSec=60
StartLimitBurst=3
[Service]
Type=simple
RuntimeDirectory=relay-control-tls
RuntimeDirectoryMode=0755
ExecStartPre=/usr/sbin/nginx -e stderr -t -p /opt/relay-control/ -c /opt/relay-control/nginx.conf
ExecStart=/usr/sbin/nginx -e stderr -p /opt/relay-control/ -c /opt/relay-control/nginx.conf -g "daemon off;"
ExecReload=/usr/sbin/nginx -e stderr -t -p /opt/relay-control/ -c /opt/relay-control/nginx.conf
ExecReload=/bin/kill -HUP $MAINPID
KillSignal=SIGQUIT
TimeoutStopSec=15
Restart=on-failure
RestartSec=10
CPUQuota=10%
CPUWeight=10
MemoryHigh=64M
MemoryMax=96M
MemorySwapMax=0
TasksMax=16
LimitNOFILE=1024
Nice=10
IOSchedulingClass=idle
IOWeight=10
OOMScoreAdjust=500
CapabilityBoundingSet=CAP_SETUID CAP_SETGID CAP_CHOWN
AmbientCapabilities=
NoNewPrivileges=yes
PrivateTmp=yes
PrivateDevices=yes
ProtectSystem=strict
ReadWritePaths=/run/relay-control-tls
ProtectHome=yes
ProtectKernelTunables=yes
ProtectKernelModules=yes
ProtectControlGroups=yes
RestrictSUIDSGID=yes
RestrictAddressFamilies=AF_UNIX AF_INET AF_INET6
StandardOutput=journal
StandardError=journal
LogRateLimitIntervalSec=30s
LogRateLimitBurst=100
[Install]
WantedBy=multi-user.target
UNIT
cat > /etc/systemd/system/relay-control-cert-reload.service <<'UNIT'
[Unit]
Description=Reload only isolated relay-control TLS certificate
[Service]
Type=oneshot
ExecCondition=/usr/bin/systemctl is-active --quiet relay-control-tls.service
ExecStart=/usr/bin/systemctl reload relay-control-tls.service
Nice=10
CPUQuota=5%
MemoryMax=32M
NoNewPrivileges=yes
ProtectSystem=strict
ProtectHome=yes
PrivateTmp=yes
UNIT
cat > /etc/systemd/system/relay-control-cert-reload.timer <<'UNIT'
[Unit]
Description=Daily isolated relay-control TLS certificate reload
[Timer]
OnCalendar=*-*-* 04:17:00
RandomizedDelaySec=15m
Persistent=true
Unit=relay-control-cert-reload.service
[Install]
WantedBy=timers.target
UNIT
for unit in $UNITS; do chmod 0644 "/etc/systemd/system/$unit"; done
chmod 0644 "$ROOT/nginx.conf"
systemd-analyze verify /etc/systemd/system/relay-control.service /etc/systemd/system/relay-control-tls.service /etc/systemd/system/relay-control-cert-reload.service /etc/systemd/system/relay-control-cert-reload.timer
# daemon-reload reads unit definitions globally but does not restart/reload services.
systemctl daemon-reload
systemctl start relay-control.service
attempt=0
until curl --noproxy '*' --fail --silent --show-error --max-time 3 http://127.0.0.1:18080/api/health >"$TMP/health-http" 2>/dev/null; do
    attempt=$((attempt + 1)); [ "$attempt" -lt 15 ] || fail 'HTTP health check failed.'; sleep 1
done
grep -q '"ok":true' "$TMP/health-http" || fail 'HTTP health response is not healthy.'
systemctl start relay-control-tls.service
attempt=0
until curl --noproxy '*' --fail --silent --show-error --max-time 3 --resolve myaion.cn:18443:127.0.0.1 https://myaion.cn:18443/api/health >"$TMP/health-https" 2>/dev/null; do
    attempt=$((attempt + 1)); [ "$attempt" -lt 15 ] || fail 'Verified HTTPS health check failed.'; sleep 1
done
grep -q '"ok":true' "$TMP/health-https" || fail 'HTTPS health response is not healthy.'
systemctl enable relay-control.service relay-control-tls.service relay-control-cert-reload.timer
systemctl start relay-control-cert-reload.timer
ufw allow 18443/tcp comment 'relay-control-isolated-18443'
UFW_ADDED=1
printf '%s\n' "$RELEASE" >"$ROOT/deployment-release"
printf '%s\n' 'relay-control-isolated-18443' >"$ROOT/ufw-rule-added"
printf '%s\n' 'Healthy: https://myaion.cn:18443 ; tokens only in /etc/relay-control.env (root 0600).'
printf '%s\n' 'Production services untouched; public ingress still requires external verification/security-group allowance.'
