#!/usr/bin/env bash
# check_t_cilason.sh UI_HOST [PICTURES_DIR] -- [3.7 T-CILASON] what the last polish before 3.7 changed on the screens, TR and EN (docs/v37/T-CILASON.md):
#   2  the notice of a player whose connection or device falls behind blames nobody          3  "Devam etmek için …" names the key or button in hand
#   4  a phone's in-game menu: no "kapalı" over a label, the sound rows before the filter; Tab closes the menu from its pages
#   7  the leaderboard: Down from Geri, the whole device name in the open row                8  messages, the seat chip and a guest's device line whole
# With PICTURES_DIR every case leaves its picture there. Run by check_states.sh.
set -euo pipefail
host=${1:?usage: check_t_cilason.sh path/to/ui_host [pictures]}
pics=${2:-}
export SDL_VIDEODRIVER=dummy
tmp="$(mktemp -d)"
trap 'rm -rf "${tmp:?}"' EXIT
fail=0
n=0
dir="$(cd "$(dirname "$0")" && pwd)/states"
make() {   # state JSON whose "base" may be a file of states/ -> $tmp/s.json (ui_host itself takes only its built-in fixtures as a base)
  python3 -I - "$dir" "$tmp/s.json" "$1" <<'PY'
import json, os, re, sys
d, out, text = sys.argv[1:]
def load(name):
    t = re.sub(r"^\s*//.*$", "", open(os.path.join(d, name + ".json"), encoding="utf-8").read(), flags=re.M)
    return json.loads(re.sub(r"\s//[^\"\n]*$", "", t, flags=re.M))
def merge(a, b):
    if isinstance(a, dict) and isinstance(b, dict):
        return {k: merge(a[k], b[k]) if k in a and k in b else b.get(k, a.get(k)) for k in {**a, **b}}
    if isinstance(a, list) and isinstance(b, list) and a and isinstance(a[0], (dict, type(None))):
        return [merge(a[i], b[i]) if i < len(a) and i < len(b) and b[i] is not None else b[i] if i < len(b) and b[i] is not None else a[i] if i < len(a) else None
                for i in range(max(len(a), len(b)))]
    return b
def full(s, own=None):
    n = s.get("base")
    if n and n != own and os.path.exists(os.path.join(d, n + ".json")):
        s = {k: v for k, v in s.items() if k != "base"}
        s = merge(full(load(n), n), s)
    return s
json.dump(full(json.loads(text)), open(out, "w", encoding="utf-8"), ensure_ascii=False)
PY
}
run() {   # name | size | lang | state JSON | script
  local out shot=""
  n=$((n + 1))
  make "$4"
  [ -z "$pics" ] || shot=",shot $pics/$1_$2_$3.png"
  # the picture first: it is there also when the case fails
  [ -z "$pics" ] || "$host" --headless --quiet --lang "$3" --state "$tmp/s.json" --size "$2" --time 2 --pad "wait 4,shot $pics/$1_$2_$3.png" > /dev/null 2>&1 || true
  if ! out=$("$host" --headless --quiet --lang "$3" --state "$tmp/s.json" --size "$2" --time 2 --pad "wait 4,$5$shot" 2>&1); then
    echo "check_t_cilason: FAIL $1 ($2 $3): $(echo "$out" | grep -v '^\[' | tail -2 | tr '\n' ' ')" >&2
    fail=1
  fi
}
say() { if [ "$lang" = tr ]; then echo "$1"; else echo "$2"; fi; }
for lang in tr en; do
  # 2: both levels, the wide and the narrow layout
  for lv in 1 2; do
    st="{\"base\": \"match\", \"match\": {\"roster\": [{\"slow\": $lv}]}, \"toasts\": []}"
    run "2_slow$lv" 1280x720 "$lang" "$st" "expect_drawn_text $(say Bağlantın Your),expect_no_drawn_text $(say "Oda senin" "because of you"),expect_fit"
    run "2_slow$lv" 960x540 "$lang" "$st" "expect_drawn_text $(say Bağlantın Your),expect_fit"
  done
  # 3: the keyboard's key, a key the player chose, a pad with A moved to its top button, a finger, a pad of an unknown make
  ok='"base": "match_ok_reminder"'
  run 3_key 1280x720 "$lang" "{$ok, \"input\": {\"last_device\": \"keyboard\", \"game_a_key\": \"Z\"}}" "device keyboard,wait 4,expect_bahis_text $(say "Devam etmek için Z tuşuna bas" "Press Z to continue")"
  run 3_key_long 1280x720 "$lang" "{$ok, \"input\": {\"last_device\": \"mouse\", \"game_a_key\": \"$(say "Yukarı ok" "Up arrow")\"}}" "device mouse,wait 4,expect_bahis_text $(say "Yukarı ok tuşuna bas" "Press Up arrow"),expect_fit"
  run 3_pad_moved 1280x720 "$lang" "{$ok, \"input\": {\"last_device\": \"pad\", \"pad_family\": 1, \"game_a_pad\": \"y\"}}" "device pad,wait 4,expect_bahis_text $(say "Y tuşuna bas" "Press Y to")"
  run 3_finger 852x393 "$lang" "{$ok, \"platform\": {\"preset\": \"ios\"}, \"input\": {\"last_device\": \"touch\", \"game_a_key\": \"Z\"}}" "device touch,wait 4,expect_bahis_text $(say "A'ya bas" "Press A to")"
  run 3_menu_word 1280x720 "$lang" '{"base": "match", "input": {"last_device": "pad"}}' "device pad,wait 4,expect_drawn_text $(say "Menü tuşunu basılı tut: menü" "Hold the menu button: menu"),expect_fit"
  run 3_menu_word 960x540 "$lang" '{"base": "match", "input": {"last_device": "pad"}}' "device pad,wait 4,expect_drawn_text $(say "Menü tuşunu basılı tut" "Hold the menu button"),expect_no_drawn_text $(say "tut: m…" "button: "),expect_fit"   # whole in the narrow panel too
  # 4
  menu='"base": "match_menu_replay_keep"'
  for sz in 360x800 393x852 412x915 800x360 852x393; do
    run 4_menu "$sz" "$lang" "{$menu, \"platform\": {\"preset\": \"ios\"}, \"settings\": {\"name_tags_on\": false, \"fps_counter_on\": false}}" "device touch,wait 3,expect_apart,expect_fit"
  done
  for sz in 800x360 852x393; do   # sideways: the sound row stands on the first screen, no scrolling
    run 4_sound "$sz" "$lang" '{"base": "match_menu", "platform": {"preset": "android"}}' "device touch,wait 3,expect_clear m_sound"
  done
  run 4_desktop 1280x720 "$lang" "{$menu}" "expect_drawn_text $(say kapalı off),expect_apart,expect_fit"   # a computer's menu keeps the words
  # 7: the open row says what its closed line cut
  run 7_device 390x844 "$lang" '{"base": "leaders_long", "platform": {"preset": "ios"}}' "tap_item row,wait 8,expect_drawn_text Android Samsung Galaxy S24,expect_fit"
  run 7_guest 360x800 "$lang" '{"base": "leaders_long", "platform": {"preset": "android"}, "stats": {"rows": [{"rank": 1, "name": "Deniz", "device": "Android SM-A546B Ultra Pro", "guest": true, "v": [54321, 12345, 30000, 45678, 34567, 120, 2000, 1000, 300, 17, 20, 15000, 120000, 200, 100, 800]}]}}' \
    "tap_item row,wait 8,expect_drawn_text Android SM-A546B Ultra Pro,expect_drawn_text $(say Misafir Guest),expect_fit"
  # 8: a message of two lines on an upright phone; none over BAŞLAT on the Parti board; the chip inside its card; the guest's device line
  late="$(say "Oyuna yetişemedin, oyun sensiz başladı." "You did not make it in time, the game started without you.")"
  gone="$(say "Odadan çıktın." "You left the room.")"
  for sz in 360x800 393x852; do
    run 8_late "$sz" "$lang" "{\"base\": \"room_left_out_take\", \"platform\": {\"preset\": \"ios\"}, \"toasts\": [{\"id\": 1, \"text\": \"$late\", \"kind\": \"warn\", \"age_s\": 1, \"ttl_s\": 60}]}" "device touch,wait 3,expect_drawn_text $(say başladı. "without you."),expect_fit"
  done
  for sz in 820x1180 800x1280 393x852 852x393; do
    run 8_left "$sz" "$lang" "{\"base\": \"party\", \"platform\": {\"preset\": \"ios\", \"can_local_play\": true, \"online_party\": true}, \"toasts\": [{\"id\": 1, \"text\": \"$gone\", \"kind\": \"info\", \"age_s\": 1, \"ttl_s\": 60}]}" "device touch,wait 3,expect_text_off party_go $gone,expect_text_off party_room $gone,expect_fit"
  done
  # eight seats sideways are 4 in a row: a chip of 20 points more than its text must stay inside the card
  run 8_chip 852x393 "$lang" "{\"base\": \"room_left_out_take\", \"platform\": {\"preset\": \"ios\"}}" "device touch,wait 3,expect_text_max 88 $(say "Oyun dışı" "Out of the game"),expect_fit"
  for sz in 820x1180 834x1194 800x1280; do
    run 8_guest "$sz" "$lang" '{"base": "party", "platform": {"preset": "ios", "can_local_play": true, "online_party": true}, "input": {"pads_connected": 1, "touch_p1": true}, "party": {"count": 2, "join": 0, "slots": [{"joined": true, "name": "Deniz", "device": "none"}, {"joined": true, "name": "Oyuncu 2", "device": "pad", "pad_number": 1, "device_name": "DualSense"}]}}' \
      "device touch,wait 3,expect_drawn_text $(say "1. kontrolcü" "Pad 1"),expect_fit"
  done
done
# 4: Tab closes the menu from a page as it does from its first page (a computer)
for page in m_filter m_voice; do
  run "4_tab_$page" 1280x720 tr '{"base": "match_menu_voice"}' "seek $page,wait 3,a,wait 6,tab,wait 3,expect_action menu_close"
done
run 4_tab_m_players 1280x720 tr '{"base": "match_menu_host"}' "seek m_players,wait 3,a,wait 6,tab,wait 3,expect_action menu_close"
# 7: Down from Geri enters the board in the widest window
run 7_down 1920x1080 tr '{"base": "leaders"}' "expect_focus back,down,wait 3,expect_focus lb_on,up,wait 3,expect_focus back"
[ "$fail" = 0 ] && echo "check_t_cilason: OK ($n cases)" || exit 1
