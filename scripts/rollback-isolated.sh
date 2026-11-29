#!/bin/sh
# Non-destructive rollback: project units and its precisely marked UFW rule only.
set -eu
PATH=/usr/sbin:/usr/bin:/sbin:/bin
export PATH LC_ALL=C
[ "$(id -u)" -eq 0 ] || { printf '%s\n' 'Run as root.' >&2; exit 1; }
for unit in relay-control-cert-reload.timer relay-control-cert-reload.service relay-control-tls.service relay-control.service; do
    if [ "$(systemctl show -p LoadState --value "$unit")" != not-found ]; then
        systemctl stop "$unit"
        systemctl disable "$unit"
    fi
done
if [ -f /opt/relay-control/ufw-rule-added ] &&
   [ "$(cat /opt/relay-control/ufw-rule-added)" = relay-control-isolated-18443 ] &&
   ufw status | grep '18443/tcp' | grep -q '# relay-control-isolated-18443'; then
    ufw --force delete allow 18443/tcp comment 'relay-control-isolated-18443'
fi
printf '%s\n' 'Project stopped/disabled; only its marked UFW rule removed. Directories, account, secrets and unit/config files retained.'
