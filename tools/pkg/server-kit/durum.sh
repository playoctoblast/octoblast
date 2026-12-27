#!/usr/bin/env bash
# durum.sh <sunucu-ip> [--port N]
#
# Octoblast server kit (docs/V3_PKG.md §5): is the server running, which version, how many rooms and players right
# now. Read-only: changes nothing. Player addresses never leave the server (counts only).
set -euo pipefail
. "$(cd "$(dirname "$0")" && pwd)/kit/lib.sh"
parse_target "$@"

remote "true" || die "sunucuya SSH ile bağlanılamadı"
remote "PORT=$PORT bash -s" <<'REMOTE'
set -u
S=octoblast-server
B=/opt/octoblast/current/BUILDINFO
act=$(systemctl is-active $S 2>/dev/null || true)
echo "servis:        $act (yeniden başlama sayısı: $(systemctl show -p NRestarts --value $S 2>/dev/null))"
echo "çalışma süresi: $(systemctl show -p ActiveEnterTimestamp --value $S 2>/dev/null)"
echo "sürüm:         $(sed -n 's/^release=//p' $B 2>/dev/null) (program $(sed -n 's/^octoblast_server_sha256=//p' $B 2>/dev/null | cut -c1-12), derleme $(sed -n 's/^built_at_utc=//p' $B 2>/dev/null))"
if [ -r /run/octoblast/stats.json ] && command -v python3 >/dev/null; then
  python3 - <<'PY'
import json
d = json.load(open("/run/octoblast/stats.json"))
c = d.get("counters", {})
print("şu an:         %s oda, %s oyuncu bağlantısı" % (d.get("rooms", "?"), d.get("sessions", "?")))
print("toplam:        %s oturum açıldı, %s zaman aşımı, %s kural ihlali" % (
    c.get("sessions_created", "?"), c.get("sessions_timeout", "?"), c.get("sessions_violation", "?")))
PY
fi
echo "port:          $PORT tcp $(ss -Hltn "sport = :$PORT" | grep -q . && echo dinleniyor || echo YOK), udp $(ss -Hlun "sport = :$PORT" | grep -q . && echo dinleniyor || echo YOK)"
echo "güvenlik duvarı: $(ufw status 2>/dev/null | head -1)"
echo "bellek:        $(free -m | awk '/Mem:/{print $3"/"$2" MB"}'), disk $(df -h / | awk 'NR==2{print $5}') dolu"
up=$(apt list --upgradable 2>/dev/null | grep -c -- '-security' || true)
echo "bekleyen güvenlik güncellemesi: $up$( [ -f /var/run/reboot-required ] && echo ', YENİDEN BAŞLATMA bekliyor' )"
REMOTE
r=$(printf '"ListRooms"\n' | nc -w 5 "$IP" "$PORT" 2>/dev/null | head -c 65536 || true)
if printf '%s' "$r" | grep -q '"RoomList"'; then
  echo "lobi (bu bilgisayardan): cevap veriyor"
else
  echo "lobi (bu bilgisayardan): CEVAP YOK ($IP:$PORT)"
fi
if [ -f "$KIT_INFO" ]; then
  srv=$(remote "sed -n 's/^octoblast_server_sha256=//p' /opt/octoblast/current/BUILDINFO 2>/dev/null" || true)
  if [ "$srv" = "$(info_get octoblast_server_sha256)" ]; then
    echo "kit ile uyum:  sunucu bu kitin programını çalıştırıyor"
  else
    echo "kit ile uyum:  FARKLI: sunucu ${srv:0:12}, kit $(info_get octoblast_server_sha256 | cut -c1-12) -> guncelle.sh $IP"
  fi
fi
