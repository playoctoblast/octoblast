# shellcheck shell=bash
# Shared helpers of the Octoblast server kit (kur.sh, durum.sh, guncelle.sh). Sourced, not run.
# Adapted from the 2.x self-service kit (PLAN §8.1 "Self-service server kit"); docs/V3_PKG.md §5.
# The server address is always a parameter; nothing here names a server.
#
# The names differ from the 2.x kit on purpose: service octoblast-server, /opt/octoblast, user octoblast,
# /etc/octoblast, /run/octoblast. A v3 server can therefore run next to a 2.x one on the same machine without
# touching it, and a port that another program already listens on is refused (check_port_free).

KIT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
KIT_ROOT=$(cd "$KIT_DIR/.." && pwd)
KIT_BIN="$KIT_DIR/octoblast-server.x86_64-linux-musl"
KIT_INFO="$KIT_DIR/BUILDINFO"
SVC=octoblast-server
# [V-KOK, V-SURUM-2] the lobby channel's key (SEC-2): made ON the server once by ensure_lobby_key, kept across every kur.sh /
# guncelle.sh run, read by the unit (--lobby-key). Without it the program made a new key at every start and the apps,
# which remember a server's key, showed "server key changed" after each restart.
LOBBY_KEY=/opt/octoblast/lobby.key
# SSH key: OCTOBLAST_SSH_KEY, else ~/.ssh/id_ed25519_octoblast when it exists, else ~/.ssh/id_ed25519
if [ -n "${OCTOBLAST_SSH_KEY:-}" ]; then
  KEY=$OCTOBLAST_SSH_KEY
elif [ -f "$HOME/.ssh/id_ed25519_octoblast" ]; then
  KEY=$HOME/.ssh/id_ed25519_octoblast
else
  KEY=$HOME/.ssh/id_ed25519
fi

say() { printf '[octoblast] %s\n' "$*"; }
die() { printf '[octoblast] HATA: %s\n' "$*" >&2; exit 1; }

info_get() {  # key [file]
  sed -n "s/^$1=//p" "${2:-$KIT_INFO}" 2>/dev/null | head -1
}

# the game's default port for this kit (BUILDINFO default_port: the TEST apps 26790, the public apps 26700)
DEFAULT_PORT=$(info_get default_port)
DEFAULT_PORT=${DEFAULT_PORT:-26700}
PORT=$DEFAULT_PORT

# parse "<ip> [--port N]" into IP and PORT
parse_target() {
  [ $# -ge 1 ] || die "kullanım: $(basename "$0") <sunucu-ip> [--port N]"
  IP=$1; shift
  case "$IP" in ''|-*|*[!0-9A-Za-z.:-]*) die "geçersiz sunucu adresi: '$IP'";; esac
  while [ $# -gt 0 ]; do
    case "$1" in
      --port) [ $# -ge 2 ] || die "--port bir sayı ister"; PORT=$2; shift 2 ;;
      *) die "bilinmeyen seçenek: $1" ;;
    esac
  done
  case "$PORT" in ''|*[!0-9]*) die "geçersiz port: $PORT";; esac
  [ "$PORT" -ge 1024 ] && [ "$PORT" -le 65535 ] || die "port 1024-65535 arasında olmalı"
  [ -f "$KEY" ] || die "SSH anahtarı bulunamadı: $KEY (OCTOBLAST_SSH_KEY ile başka bir anahtar seçilebilir)"
  # [SEC-7, SEC1-04] StrictHostKeyChecking=yes: only a server whose host key is already in your known_hosts is trusted, a new
  # or changed key is refused. The ONE exception is kur.sh on a fresh server (KIT_FRESH_INSTALL=1): accept-new records the
  # key on first contact, and kur.sh prints its fingerprint (show_host_fingerprint) to compare with your provider's console.
  local hk=yes
  [ "${KIT_FRESH_INSTALL:-0}" = 1 ] && hk=accept-new
  SSH_OPTS=(-i "$KEY" -o IdentitiesOnly=yes -o BatchMode=yes -o ConnectTimeout=15
            -o ServerAliveInterval=15 -o "StrictHostKeyChecking=$hk" -o UpdateHostKeys=no)
  SSH=(ssh "${SSH_OPTS[@]}" "root@$IP")
}

# [SEC-7] after kur.sh's first contact: the recorded host key's fingerprint, to be compared with the provider's console
# (OCTOBLAST_HOST_FINGERPRINT=SHA256:... makes the comparison itself and stops on a difference, before anything is changed)
show_host_fingerprint() {
  local fp
  fp=$(ssh-keygen -F "$IP" -l 2>/dev/null | awk '$1 != "#" {print $2}' | sort -u | tr '\n' ' ')
  [ -n "$fp" ] || die "sunucunun host anahtarı known_hosts dosyasında bulunamadı; devam edilmiyor"
  say "sunucunun SSH parmak izi: $fp"
  say "  (sağlayıcının web konsolundaki parmak iziyle aynı olmalı; farklıysa dur: ssh-keygen -R <adres> ile kaydı sil)"
  if [ -n "${OCTOBLAST_HOST_FINGERPRINT:-}" ]; then
    case " $fp " in *" $OCTOBLAST_HOST_FINGERPRINT "*) say "  beklenen parmak izi ile aynı" ;; *) die "sunucunun parmak izi beklenenle (OCTOBLAST_HOST_FINGERPRINT) aynı değil; durduruldu" ;; esac
  fi
}

remote() { "${SSH[@]}" "$@"; }

check_kit() {
  [ -f "$KIT_BIN" ] && [ -f "$KIT_INFO" ] || die "kit eksik: $KIT_BIN ve $KIT_INFO gerekli"
  local want have
  want=$(info_get octoblast_server_sha256)
  have=$(shasum -a 256 "$KIT_BIN" | cut -d' ' -f1)
  [ "$want" = "$have" ] || die "kit'teki sunucu programı bozuk (sha256 $have, BUILDINFO $want)"
}

# The game port must be free on the server, or already ours (an earlier run of this kit). Another program on it (for
# example a 2.x server on 26700, or a test server) is never stopped or replaced: the run ends here instead.
check_port_free() {
  local users
  users=$(remote "ss -Hltnp 'sport = :$PORT' 2>/dev/null; ss -Hlunp 'sport = :$PORT' 2>/dev/null" || true)
  if [ -n "$users" ] && ! printf '%s\n' "$users" | grep -q '"octoblast-serv'; then
    die "sunucuda port $PORT başka bir program tarafından kullanılıyor ($(printf '%s\n' "$users" | grep -o '(("[^"]*"' | head -1 | tr -d '(\"')). Ona dokunulmadı; başka bir port seç: --port N"
  fi
}

# Install the kit binary + the systemd unit (port PORT) on the server.
# Idempotent: the same binary and unit -> no restart unless the service is down.
install_server() {
  local sha rel changed=0
  sha=$(info_get octoblast_server_sha256)
  say "sunucu programı yükleniyor (sha256 ${sha:0:12})"
  local cur
  cur=$(remote "sha256sum /opt/octoblast/current/octoblast-server 2>/dev/null | cut -d' ' -f1" || true)
  if [ "$cur" != "$sha" ]; then
    remote "install -d -m 0755 /opt/octoblast/releases && rm -f /root/octoblast-server.upload"
    scp -q "${SSH_OPTS[@]}" "$KIT_BIN" "root@$IP:/root/octoblast-server.upload"
    rel=$(remote "set -euo pipefail
      u=/root/octoblast-server.upload
      [ \"\$(sha256sum \$u | cut -d' ' -f1)\" = '$sha' ] || { echo 'upload sha mismatch' >&2; exit 1; }
      rel=/opt/octoblast/releases/\$(date -u +%Y%m%dT%H%M%SZ)-${sha:0:12}
      install -d -m 0755 \$rel
      install -m 0755 -o root -g root \$u \$rel/octoblast-server
      rm -f \$u
      echo \$rel")
    remote "cat > $rel/BUILDINFO && chmod 0644 $rel/BUILDINFO" < "$KIT_INFO"
    remote "set -e; cur=\$(readlink /opt/octoblast/current || true)
      if [ -n \"\$cur\" ] && [ \"\$cur\" != \"$rel\" ]; then ln -sfn \"\$cur\" /opt/octoblast/previous.new && mv -Tf /opt/octoblast/previous.new /opt/octoblast/previous; fi
      ln -sfn $rel /opt/octoblast/current.new && mv -Tf /opt/octoblast/current.new /opt/octoblast/current
      keep=\"\$(readlink /opt/octoblast/current) \$(readlink /opt/octoblast/previous 2>/dev/null || true)\"
      ls -1d /opt/octoblast/releases/* | sort | head -n -6 | while read -r d; do case \" \$keep \" in *\" \$d \"*) ;; *) rm -rf -- \"\$d\";; esac; done"
    say "yeni sürüm: $rel"
    changed=1
  else
    say "sunucu programı zaten bu sürüm"
  fi
  ensure_lobby_key && [ "$LOBBY_STATE" = kept ] || changed=1
  # the unit, with the chosen port
  local unit
  unit=$(sed "s/@PORT@/$PORT/g" "$KIT_ROOT/$SVC.service")
  if ! printf '%s\n' "$unit" | remote "cmp -s - /etc/systemd/system/$SVC.service"; then
    printf '%s\n' "$unit" | remote "cat > /etc/systemd/system/$SVC.service.new && mv /etc/systemd/system/$SVC.service.new /etc/systemd/system/$SVC.service && systemctl daemon-reload"
    say "systemd birimi güncellendi (port $PORT)"
    changed=1
  fi
  remote "systemctl enable $SVC >/dev/null 2>&1"
  if [ "$changed" = 1 ] || ! remote "systemctl is-active --quiet $SVC"; then
    remote "systemctl restart $SVC"
    say "sunucu yeniden başlatıldı"
  else
    say "sunucu zaten çalışıyor (yeniden başlatılmadı)"
  fi
}

# [V-KOK, V-SURUM-2] The lobby key file: made by the installed program (--gen-lobby-key) only when it is missing, then owned by
# the service user, mode 0600. An existing key is NEVER replaced or deleted: the apps keep trusting the server after updates,
# restarts and reboots. Needs /opt/octoblast/current/octoblast-server (install_server puts it there first).
# Sets LOBBY_STATE (made|kept) and LOBBY_FP (the key's fingerprint, the same one the apps show).
ensure_lobby_key() {
  local out
  out=$(remote "set -e; K=$LOBBY_KEY; P=/opt/octoblast/current/octoblast-server
    if [ -f \$K ]; then echo state=kept; else \$P --gen-lobby-key \$K >/dev/null; echo state=made; fi
    chown octoblast:octoblast \$K
    chmod 0600 \$K
    \$P --print-lobby-key \$K") || die "lobi anahtarı hazırlanamadı ($LOBBY_KEY). Yeniden çalıştırmak yeterli; mevcut anahtar hiç silinmez."
  LOBBY_STATE=$(sed -n 's/^state=//p' <<< "$out" | head -1)
  LOBBY_FP=$(sed -n 's/^lobby_fingerprint=//p' <<< "$out" | head -1)
  [ -n "$LOBBY_FP" ] && { [ "$LOBBY_STATE" = made ] || [ "$LOBBY_STATE" = kept ]; } \
    || die "lobi anahtarı okunamadı ($LOBBY_KEY)"
  if [ "$LOBBY_STATE" = made ]; then say "lobi anahtarı bu sunucuda yeni yapıldı ($LOBBY_KEY, parmak izi $LOBBY_FP)"
  else say "lobi anahtarı korundu ($LOBBY_KEY, parmak izi $LOBBY_FP)"; fi
}

health() {
  say "kontrol: servis ve port $PORT"
  remote "for i in \$(seq 1 20); do systemctl is-active --quiet $SVC && ss -Hltn 'sport = :$PORT' | grep -q . && ss -Hlun 'sport = :$PORT' | grep -q . && exit 0; sleep 0.5; done; exit 1" \
    || die "sunucu çalışmıyor ya da port $PORT dinlenmiyor (ayrıntı: durum.sh $IP)"
  local r
  r=$(printf '"ListRooms"\n' | nc -w 5 "$IP" "$PORT" 2>/dev/null | head -c 65536 || true)
  printf '%s' "$r" | grep -q '"RoomList"' || die "bu bilgisayardan lobiye ulaşılamadı ($IP:$PORT)"
  say "kontrol: lobi bu bilgisayardan cevap veriyor"
}

hand_out_address() {
  if [ "$PORT" = "$DEFAULT_PORT" ]; then echo "$IP"; else echo "$IP:$PORT"; fi
}
