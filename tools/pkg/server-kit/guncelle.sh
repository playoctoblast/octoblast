#!/usr/bin/env bash
# guncelle.sh <sunucu-ip> [--port N]
#
# Octoblast server kit (docs/V3_PKG.md §5): installs this kit's server program on a server that kur.sh set up. The
# players' game and the server must come from the same release (BUILDINFO names it). Restarts the server only when the
# program or the service changed: do it when nobody is playing (running matches end). The previous program stays as
# /opt/octoblast/previous.
set -euo pipefail
. "$(cd "$(dirname "$0")" && pwd)/kit/lib.sh"
parse_target "$@"
check_kit

remote "true" || die "sunucuya SSH ile bağlanılamadı"
remote "test -d /opt/octoblast" || die "bu sunucuda Octoblast kurulu değil: önce kur.sh $IP"
check_port_free
rooms=$(remote "python3 -c 'import json;print(json.load(open(\"/run/octoblast/stats.json\")).get(\"rooms\",0))' 2>/dev/null" || echo "?")
[ "$rooms" = "0" ] || [ "$rooms" = "?" ] || say "uyarı: sunucuda şu an $rooms oda var; program değişirse yeniden başlatma maçları bitirir"
install_server
health
srv=$(remote "sed -n 's/^octoblast_server_sha256=//p' /opt/octoblast/current/BUILDINFO")
[ "$srv" = "$(info_get octoblast_server_sha256)" ] || die "sunucudaki program yine de farklı (${srv:0:12})"
say "sunucu bu kitin sürümünde: $(info_get release) (program ${srv:0:12})"
echo "Sunucu adresi değişmedi: $(hand_out_address)"
