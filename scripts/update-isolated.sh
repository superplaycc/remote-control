#!/bin/sh
# Upgrade only this project's release. Existing business services are not reloaded.
set -eu
umask 077
export LC_ALL=C
PATH=/usr/sbin:/usr/bin:/sbin:/bin
export PATH
ROOT=/opt/relay-control
[ "$(id -u)" -eq 0 ] && [ "$#" -eq 2 ] || exit 2
ARTIFACT=$(readlink -f -- "$1")
RELEASE=$2
case "$RELEASE" in ''|*[!A-Za-z0-9._-]*|.|..) exit 2;; esac
[ -f "$ARTIFACT" ] && [ -L "$ROOT/current" ] && [ ! -e "$ROOT/releases/$RELEASE" ] || exit 2
PREVIOUS=$(readlink "$ROOT/current")
case "$PREVIOUS" in releases/*) :;; *) exit 2;; esac
TMP=$(mktemp -d /var/tmp/relay-control-update.XXXXXX)
SWITCHED=0
DONE=0
cleanup() {
    status=$?
    trap - EXIT HUP INT TERM
    if [ "$SWITCHED" -eq 1 ] && [ "$DONE" -eq 0 ]; then
        ln -s "$PREVIOUS" "$ROOT/.rollback-current"
        mv -Tf "$ROOT/.rollback-current" "$ROOT/current"
        systemctl restart relay-control.service relay-control-tls.service || :
        printf '%s\n' 'Update failed: restored previous project release.' >&2
    fi
    rm -f -- "$TMP/names" "$TMP/types" "$TMP/before" "$TMP/after" "$TMP/health"
    rmdir -- "$TMP" 2>/dev/null || :
    exit "$status"
}
trap cleanup EXIT
trap 'exit 130' HUP INT TERM
snapshot() {
    for service in nginx mariadb php8.4-fpm; do
        systemctl show "$service" -p MainPID -p ActiveState -p ActiveEnterTimestampMonotonic
    done
    find /etc/nginx -type f -exec sha256sum {} + | sort | sha256sum
    ufw status numbered | sha256sum
}
snapshot >"$TMP/before"
tar -tzf "$ARTIFACT" >"$TMP/names"
tar -tvzf "$ARTIFACT" >"$TMP/types"
awk '{p=$0; sub(/^\.\//,"",p); if(p==""||p==".")next; if(p~/^\//||p~/(^|\/)\.\.(\/|$)/||p~/[[:cntrl:]]/)exit 1; if(p!="relay-control"&&p!="web"&&p!~/^web\//)exit 1;}' "$TMP/names"
awk 'substr($0,1,1)!="-" && substr($0,1,1)!="d" {exit 1}' "$TMP/types"
install -d -m 0755 "$ROOT/releases/$RELEASE"
tar -xzf "$ARTIFACT" --no-same-owner --no-same-permissions -C "$ROOT/releases/$RELEASE"
[ -f "$ROOT/releases/$RELEASE/relay-control" ] && [ -d "$ROOT/releases/$RELEASE/web" ]
chmod 0755 "$ROOT/releases/$RELEASE/relay-control"
find "$ROOT/releases/$RELEASE/web" -type d -exec chmod 0755 {} +
find "$ROOT/releases/$RELEASE/web" -type f -exec chmod 0644 {} +
ln -s "releases/$RELEASE" "$ROOT/.next-current"
mv -Tf "$ROOT/.next-current" "$ROOT/current"
SWITCHED=1
systemctl restart relay-control.service relay-control-tls.service
attempt=0
until curl --noproxy '*' -fsS --max-time 3 --resolve myaion.cn:18443:127.0.0.1 https://myaion.cn:18443/api/health >"$TMP/health" 2>/dev/null; do
    attempt=$((attempt+1)); [ "$attempt" -lt 15 ] || exit 1; sleep 1
done
grep -q '"ok":true' "$TMP/health"
grep -q '"access_protocol":1' "$TMP/health"
snapshot >"$TMP/after"
cmp "$TMP/before" "$TMP/after"
printf '%s\n' "$PREVIOUS" >"$ROOT/previous-release"
printf '%s\n' "$RELEASE" >"$ROOT/deployment-release"
DONE=1
printf '%s\n' 'Updated only project services; original business PIDs/config and firewall unchanged.'
