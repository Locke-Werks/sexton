#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Installs or upgrades sexton-agent on the storage host. Idempotent.
# Run as root from a directory holding: sexton-agent, the unit files and
# client.pub (the Windows client's public key).
# Every change is appended to /root/sexton-deploy.log.
set -eu

LOG=/root/sexton-deploy.log
here=$(cd "$(dirname "$0")" && pwd)
log() { printf '%s %s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)" "$*" | tee -a "$LOG"; }

# Client subnets allowed to use the key; it is refused from anywhere else.
FROM="${SEXTON_FROM:?set SEXTON_FROM to the allowed client subnets}"

if ! getent passwd sexton >/dev/null; then
    useradd --system --user-group --home-dir /var/lib/sexton --no-create-home --shell /bin/sh sexton
    passwd -l sexton >/dev/null
    log "created system user sexton (shell /bin/sh, password locked, home /var/lib/sexton)"
fi

# Home and .ssh are root-owned so the sexton account cannot rewrite its own
# forced command. sshd reads authorized_keys as the user, hence group read.
install -d -o root -g root -m 0755 /var/lib/sexton
install -d -o root -g sexton -m 0750 /var/lib/sexton/.ssh
key=$(cat "$here/client.pub")
printf 'restrict,from="%s",command="/opt/sexton/bin/sexton-agent broker" %s\n' "$FROM" "$key" > /var/lib/sexton/.ssh/authorized_keys.new
chown root:sexton /var/lib/sexton/.ssh/authorized_keys.new
chmod 0640 /var/lib/sexton/.ssh/authorized_keys.new
mv /var/lib/sexton/.ssh/authorized_keys.new /var/lib/sexton/.ssh/authorized_keys
log "wrote /var/lib/sexton/.ssh/authorized_keys (restrict, from=$FROM, forced broker)"

# Binaries are root-owned: the watcher runs this file with CAP_SYS_ADMIN and
# the writer as archon, so the ssh-facing account must not be able to replace it.
install -d -o root -g sexton -m 0755 /opt/sexton /opt/sexton/bin
install -o root -g root -m 0755 "$here/sexton-agent" /opt/sexton/bin/sexton-agent.new
mv /opt/sexton/bin/sexton-agent.new /opt/sexton/bin/sexton-agent
log "installed /opt/sexton/bin/sexton-agent $(/opt/sexton/bin/sexton-agent version) sha256=$(sha256sum /opt/sexton/bin/sexton-agent | cut -c1-16)"

for u in sexton-watch.service sexton-writer.socket 'sexton-writer@.service' sexton-archive.socket 'sexton-archive@.service'; do
    install -o root -g root -m 0644 "$here/$u" "/etc/systemd/system/$u"
done
log "installed units sexton-watch.service sexton-writer.socket sexton-writer@.service sexton-archive.socket sexton-archive@.service"

systemctl daemon-reload
systemctl enable sexton-watch.service sexton-writer.socket sexton-archive.socket >/dev/null 2>&1
systemctl restart sexton-watch.service
systemctl restart sexton-writer.socket sexton-archive.socket
log "enabled and (re)started sexton-watch.service sexton-writer.socket sexton-archive.socket"
