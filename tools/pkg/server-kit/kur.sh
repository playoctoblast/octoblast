#!/usr/bin/env bash
# kur.sh <sunucu-ip> [--port N]
#
# Octoblast server kit (docs/V3_PKG.md §5; adapted from the 2.x self-service kit, PLAN §8.1): sets up a fresh Ubuntu
# LTS (x86_64) server as an Octoblast internet server, end to end, from this computer (macOS or Linux):
#   1. connection and a port check (the game port must be free or already this kit's; another program on it is never
#      touched);
#   2. hardening (provision_vps.sh: swap, sysctl, the service user, sshd key-only, fail2ban, ufw 22 + the game port,
#      pending updates, unattended-upgrades, journald, time sync);
#   3. the prebuilt static server program (kit/octoblast-server.x86_64-linux-musl, checked against kit/BUILDINFO; no
#      Rust toolchain on the server) and the systemd service (sandboxed, user octoblast) on the game port;
#   4. a health check, including a lobby request from this computer.
# It ends with one line: the address to hand out. Idempotent: running it again repairs/updates and restarts the
# server only when something changed. --port N moves the game to another port; players then need "ip:port".
#
# SSH: root with OCTOBLAST_SSH_KEY (default ~/.ssh/id_ed25519_octoblast, else ~/.ssh/id_ed25519). [SEC-7] A new server's
# host key is recorded on first contact by THIS script only, and its fingerprint is printed to compare with the provider's
# console (OCTOBLAST_HOST_FINGERPRINT=SHA256:... checks it for you); guncelle.sh and durum.sh accept only a key already known.
set -euo pipefail
. "$(cd "$(dirname "$0")" && pwd)/kit/lib.sh"
KIT_FRESH_INSTALL=1   # [SEC-7] the only place that trusts a new host key on first contact (see parse_target)
parse_target "$@"
check_kit

say "1/4 bağlantı: root@$IP"
remote "true" || die "sunucuya SSH ile bağlanılamadı (anahtar sunucuya eklendi mi? SUNUCU_KURULUM.md)"
show_host_fingerprint
os=$(remote ". /etc/os-release; echo \"\$ID \$VERSION_ID \$(uname -m)\"")
case "$os" in
  "ubuntu "*" x86_64") say "sistem: $os" ;;
  *) die "bu kit Ubuntu x86_64 bekliyor (bulunan: $os)" ;;
esac
check_port_free

say "2/4 güvenlik ve sistem ayarları (birkaç dakika sürebilir)"
remote "OCTOBLAST_PORT=$PORT bash -s" < "$KIT_ROOT/provision_vps.sh" | sed 's/^/    /'

say "3/4 sunucu programı ve servis"
install_server

say "4/4 kontrol"
health
if remote "test -f /var/run/reboot-required"; then
  say "not: sunucu bir yeniden başlatma bekliyor (çekirdek güncellemesi). Kimse oynamıyorken:"
  say "     ssh -i $KEY root@$IP systemctl reboot   (oyun sunucusu kendiliğinden geri gelir)"
fi
echo
echo "Oyunculara vereceğin sunucu adresi: $(hand_out_address)"
