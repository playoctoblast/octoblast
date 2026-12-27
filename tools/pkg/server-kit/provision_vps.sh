#!/usr/bin/env bash
# Octoblast server kit: one-time (idempotent) hardening of the server. Runs ON the server as root (Ubuntu LTS x86_64);
# kur.sh streams it over SSH: ssh root@<ip> 'OCTOBLAST_PORT=<port> bash -s' < provision_vps.sh
# Adapted from the 2.x kit's provision_vps.sh with its own names (octoblast), so it never edits a 2.x server's files:
#   - 2 GB swapfile, vm.swappiness 10
#   - sysctl: UDP socket buffers sized for the relay, netdev backlog, syncookies
#   - system user "octoblast" (runs the server, no shell, no home); /opt/octoblast, /etc/octoblast
#   - apt (official Ubuntu archive only): fail2ban, ufw, unattended-upgrades (no build tools: the kit ships the program)
#   - sshd drop-in: PermitRootLogin prohibit-password, PasswordAuthentication no, KbdInteractiveAuthentication no,
#     MaxAuthTries 3 (validated with sshd -t before the reload; the reload keeps existing sessions)
#   - fail2ban: sshd jail (systemd backend)
#   - ufw: deny inbound except 22/tcp and the game port (tcp + udp); 22 is allowed BEFORE ufw is enabled; a port change
#     removes only this kit's old port rules (/etc/octoblast/port), never another service's
#   - pending updates installed once (apt upgrade; a reboot is left to the operator)
#   - unattended-upgrades on (security pocket), reboot only when required at 03:00 UTC
#   - journald size cap; time sync (chrony or systemd-timesyncd)
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive
log() { printf '[provision] %s\n' "$*"; }
PORT=${OCTOBLAST_PORT:-26700}
case "$PORT" in ''|*[!0-9]*) echo "bad OCTOBLAST_PORT '$PORT'"; exit 1;; esac
[ "$PORT" -ge 1024 ] && [ "$PORT" -le 65535 ] || { echo "bad OCTOBLAST_PORT $PORT"; exit 1; }

# ---------------------------------------------------------------- swap
if ! swapon --show=NAME --noheadings | grep -qx /swapfile; then
  if [ ! -f /swapfile ]; then
    log "creating 2 GB /swapfile"
    fallocate -l 2G /swapfile
    chmod 600 /swapfile
    mkswap /swapfile >/dev/null
  fi
  swapon /swapfile
fi
grep -q '^/swapfile ' /etc/fstab || echo '/swapfile none swap sw 0 0' >> /etc/fstab

# ---------------------------------------------------------------- sysctl
# The relay is one UDP socket that does not set SO_RCVBUF/SO_SNDBUF, so the *_default values are what it gets.
# 8 players x 60 datagrams/s per room is ~500 datagrams/s per room (voice adds ~50/s per talker); 1 MiB holds >1000
# small datagrams, i.e. >2 s of a full room if the relay thread is descheduled.
cat > /etc/sysctl.d/90-octoblast.conf <<'CONF'
# Octoblast server (provision_vps.sh)
net.core.rmem_default = 1048576
net.core.wmem_default = 1048576
net.core.rmem_max = 4194304
net.core.wmem_max = 4194304
net.core.netdev_max_backlog = 4096
net.ipv4.udp_rmem_min = 16384
net.ipv4.udp_wmem_min = 16384
net.ipv4.tcp_syncookies = 1
vm.swappiness = 10
CONF
sysctl --quiet --load=/etc/sysctl.d/90-octoblast.conf

# ---------------------------------------------------------------- user and folders
if ! id octoblast >/dev/null 2>&1; then
  log "adding system user octoblast (no shell, no home)"
  useradd --system --no-create-home --home-dir /nonexistent --shell /usr/sbin/nologin --user-group octoblast
fi
passwd -l octoblast >/dev/null 2>&1 || true
install -d -o root -g root -m 0755 /opt/octoblast /opt/octoblast/releases
install -d -o root -g root -m 0700 /etc/octoblast

# ---------------------------------------------------------------- packages
need=()
for p in fail2ban ufw curl ca-certificates unattended-upgrades python3; do
  dpkg-query -W -f='${Status}' "$p" 2>/dev/null | grep -q 'install ok installed' || need+=("$p")
done
if [ ${#need[@]} -gt 0 ]; then
  log "apt install ${need[*]}"
  apt-get update -q
  apt-get install -y -q --no-install-recommends "${need[@]}"
fi

# ---------------------------------------------------------------- pending updates
# A fresh image lags the archive, and unattended-upgrades only runs from apt-daily-upgrade.timer, so install them now.
# Changed conffiles keep the local version. A new kernel needs a reboot: done by the operator outside a match
# (octoblast-server.service comes back by itself).
log "installing pending updates"
apt-get update -q
apt-get -y -q -o Dpkg::Options::=--force-confdef -o Dpkg::Options::=--force-confold --with-new-pkgs upgrade
if [ -f /var/run/reboot-required ]; then
  log "REBOOT REQUIRED for: $(tr '\n' ' ' < /var/run/reboot-required.pkgs 2>/dev/null) -- reboot outside a match (systemctl reboot)"
fi

# ---------------------------------------------------------------- sshd
cat > /etc/ssh/sshd_config.d/10-octoblast-hardening.conf <<'CONF'
# Octoblast server hardening (provision_vps.sh). Included before 50-cloud-init.conf and before the main file's
# "PermitRootLogin yes", and sshd keeps the first value it reads, so these win.
PermitRootLogin prohibit-password
PasswordAuthentication no
KbdInteractiveAuthentication no
PermitEmptyPasswords no
MaxAuthTries 3
LoginGraceTime 30
X11Forwarding no
CONF
sshd -t
eff=$(sshd -T | grep -Ei '^(permitrootlogin|passwordauthentication|maxauthtries|kbdinteractiveauthentication) ')
echo "$eff" | grep -qx 'permitrootlogin without-password' || echo "$eff" | grep -qx 'permitrootlogin prohibit-password'
echo "$eff" | grep -qx 'passwordauthentication no'
echo "$eff" | grep -qx 'maxauthtries 3'
systemctl reload ssh
log "sshd: $(echo "$eff" | tr '\n' ' ')"

# ---------------------------------------------------------------- fail2ban
cat > /etc/fail2ban/jail.d/octoblast-sshd.local <<'CONF'
[DEFAULT]
backend = systemd
banaction = ufw
bantime = 1h
findtime = 10m
maxretry = 5

[sshd]
enabled = true
CONF
systemctl enable --now fail2ban >/dev/null 2>&1
systemctl restart fail2ban

# ---------------------------------------------------------------- firewall
ufw default deny incoming >/dev/null
ufw default allow outgoing >/dev/null
ufw allow 22/tcp comment 'ssh' >/dev/null
OLD_PORT=$(cat /etc/octoblast/port 2>/dev/null || echo "$PORT")
if [ "$OLD_PORT" != "$PORT" ]; then
  log "game port $OLD_PORT -> $PORT: removing this kit's old port rules"
  ufw delete allow "$OLD_PORT/tcp" >/dev/null 2>&1 || true
  ufw delete allow "$OLD_PORT/udp" >/dev/null 2>&1 || true
fi
ufw allow "$PORT/tcp" comment 'octoblast lobby' >/dev/null
ufw allow "$PORT/udp" comment 'octoblast relay and voice' >/dev/null
echo "$PORT" > /etc/octoblast/port
chmod 0600 /etc/octoblast/port
ufw --force enable >/dev/null
ufw status verbose | sed 's/^/[provision] ufw: /'

# ---------------------------------------------------------------- upgrades
cat > /etc/apt/apt.conf.d/20auto-upgrades <<'CONF'
APT::Periodic::Update-Package-Lists "1";
APT::Periodic::Unattended-Upgrade "1";
APT::Periodic::AutocleanInterval "7";
CONF
cat > /etc/apt/apt.conf.d/52octoblast-unattended <<'CONF'
// Octoblast: reboot only when an update requires it, at 03:00 UTC; octoblast-server.service is enabled and comes back.
Unattended-Upgrade::Automatic-Reboot "true";
Unattended-Upgrade::Automatic-Reboot-Time "03:00";
Unattended-Upgrade::Remove-Unused-Kernel-Packages "true";
CONF
systemctl enable --now unattended-upgrades >/dev/null 2>&1 || true

# ---------------------------------------------------------------- journald
install -d /etc/systemd/journald.conf.d
cat > /etc/systemd/journald.conf.d/90-octoblast.conf <<'CONF'
[Journal]
SystemMaxUse=300M
SystemKeepFree=2G
RateLimitIntervalSec=30s
RateLimitBurst=10000
CONF
systemctl restart systemd-journald

# ---------------------------------------------------------------- time
if systemctl is-active --quiet chrony; then
  log "time sync: chrony active"
else
  systemctl enable --now systemd-timesyncd || true
  log "time sync: timesyncd $(systemctl is-active systemd-timesyncd)"
fi

log "done: $(swapon --show=NAME,SIZE --noheadings | tr '\n' ' ') mem=$(free -m | awk '/Mem:/{print $2}')MB"
