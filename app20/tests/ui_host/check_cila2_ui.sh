#!/usr/bin/env bash
# check_cila2_ui.sh UI_HOST -- [CILA2-UI] the UI polish round 2 (docs/v31/w1_CILA2UI.md). Run by check_states.sh (CTest
# "ui_host_states"; a script, not CTest entries, so app20/CMakeLists.txt, which is part of the network identity, needs no new lines).
#   V3V-1          the Tab menu of a ROOM match has no "Kontroller" row (that board is no session state: the station would stop
#                  stepping and the room would wait); single player and party keep it (desktop and Switch)
#   NS-6           a seat the roster lost (the K1 statue, ~25 s after the leave) keeps the name the Oyun Karnesi latched
#   CHAT127        the room chat takes 120 letters (the servers' cap), also Turkish ones (2 bytes each in the 512-byte field)
#   K3             the Switch has no keyboard: P1's state word in the players list, Kontroller's P1 page (pad rows, no
#                  "Klavyeyi ayarla" toggle)
#   K1             Ayarlar' "Oyunları kaydet": the switch no longer covers the title (1280x720 beside it, 960 px under it)
#   SURUM          Gelişmiş' "Sürüm" line shows with a problem card above the panels (the shot changes with the version)
#   B1-F6          the harness: a second expect_no_action after an expectation still checks the same actions
#   BAHIS RV-2     the narrow layout's bet badges (violet discs on the strip's dots) are drawn, and only where bets are taken
#   H4 ([CILA3])   ruling 148: the failed video card says the approved fixed text, never the encoder's English message
#   AVATAR         [3.7 V-IKON] the player avatar stays inside its space, in one draw command, under its vertex limit (avatar_check.cpp)
# Negative control: against the v31/int ui_host (6601581) every group fails (docs/v31/w1_CILA2UI.md lists how).
set -euo pipefail
host=${1:?usage: check_cila2_ui.sh path/to/ui_host}
here="$(cd "$(dirname "$0")" && pwd)"
export SDL_VIDEODRIVER=dummy
tmp="$(mktemp -d)"
trap 'rm -rf "${tmp:?}"' EXIT

fail=0
n=0
bad() {
  echo "check_cila2_ui: FAIL $1: $2" >&2
  fail=1
}
# name | size | ui_host args | pad script | optional regexp the output must match
run() {
  local name=$1 size=$2 args=$3 script=$4 want=${5:--} out
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    bad "$name" "$(echo "$out" | tail -2 | tr '\n' ' ')"
    return
  fi
  if [ "$want" != "-" ] && ! grep -Eq "$want" <<< "$out"; then bad "$name" "output lacks /$want/"; fi
}
# the same, but the script must FAIL (a check that has to catch something)
run_fails() {
  local name=$1 size=$2 args=$3 script=$4
  n=$((n + 1))
  # shellcheck disable=SC2086
  if "$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" >/dev/null 2>&1; then bad "$name" "the script passed; it must fail"; fi
}

# ── V3V-1: no Kontroller in a room match's Tab menu (the match_menu fixture is a room match) ── [3.7 Y-OYUNFILTRE] one row more: "Görüntü filtresi" after "FPS sayacı"
run v3v1_room 1280x720 "--state match_menu" "expect match_menu,down x7,expect_focus m_full,down,expect_focus m_leave,down,expect_focus m_quit"
run v3v1_room_switch 1280x720 "--platform switch --state match_menu" "expect match_menu,down x4,expect_focus m_sound,down,expect_focus m_music,down,expect_focus m_effects,down,expect_focus m_leave"
# single player and party keep it (A opens Kontroller)
run v3v1_single 1280x720 "--state match_single" "expect match,select_hold,wait 2,expect match_menu,down x7,expect_focus m_full,down,expect_focus m_controls,a,expect_action navigate,expect controls"
run v3v1_single_switch 1280x720 "--platform switch --state match_single" "expect match,select_hold,wait 2,expect match_menu,down x4,expect_focus m_sound,down,expect_focus m_music,down,expect_focus m_effects,down,expect_focus m_controls,a,expect_action navigate,expect controls"
run v3v1_party 1280x720 "--state match_party_menu" "expect match_menu,down x8,expect_focus m_controls,a,expect_action navigate,expect controls"
run v3v1_party_switch 1280x720 "--platform switch --state match_party_menu" "expect match_menu,down x7,expect_focus m_controls"

# ── NS-6: the Result's card latched the names; the lobby drops Çağrı (seat 5, koptu); the players list (the card's pill) keeps her name ──
run ns6_statue_name 1280x720 "--state match_karne" "expect match,wait 3,roster_drop 5,wait 3,tap 113 667,wait 3,expect_bahis_text dot:5:5:Çağrı,expect_no_bahis_text dot:5:5:P6"

# ── CHAT127: 130 Turkish letters typed into the chat; Enter sends exactly 120 of them ──
g130=$(printf 'ğ%.0s' $(seq 1 130))
n=$((n + 1))
if ! chat=$("$host" --headless --state room --size 1280x720 --time 2 --pad "expect room,tap 1050 648,wait 3,type $g130,wait 2,key_enter,wait 3,expect_action send_chat" 2>&1); then
  bad chat120 "$(echo "$chat" | tail -2 | tr '\n' ' ')"
else
  sent=$(grep -m1 '^\[action\] send_chat' <<< "$chat" | sed -e "s/^\[action\] send_chat text='//" -e "s/' text2=.*//")
  letters=$(printf '%s' "$sent" | LC_ALL=en_US.UTF-8 wc -m | tr -d ' ')
  if [ "$sent" != "$(printf 'ğ%.0s' $(seq 1 120))" ]; then bad chat120 "sent $letters letters, want 120 x ğ"; fi
fi

# ── K3: the Switch's state word of P1 (the app still reports keyboard + pad there) and Kontroller's P1 page ──
run k3_party_word_switch 1280x720 "--platform switch --state match_party" "expect match,wait 3,expect_bahis_text status:0:Kontrolcü 1,expect_no_bahis_text status:0:Klavye"
run k3_party_word_desktop 1280x720 "--state match_party" "expect match,wait 3,expect_bahis_text status:0:Klavye + kontrolcü"
# P1's page: right from P1 is "Varsayılana dön" (no "Klavyeyi ayarla"); the rows are the pad's (bind_0_*_1), as on P2..P8
# ([DPAD-1] natural navigation: P8's row, right is the Y / SELECT row, up from Y is X, the row above it; D-02: Y and SELECT are reachable)
run k3_controls_switch 1280x720 "--platform switch --state controls_p1_keyboard" "wait 3,expect controls,expect_focus ctrl_p0,right,wait 3,expect_focus ctrl_default,left,wait 3,down x7,wait 3,right,wait 3,expect_focus bind_0_Y_1,up,wait 3,expect_focus bind_0_X_1"
run k3_controls_desktop 1280x720 "--state controls_p1_keyboard" "expect controls,expect_focus ctrl_p0,right,expect_focus ctrl_other"

# ── K1: Oyunları kaydet (title 20 pt at 1280x720 since TEXT-OYUN: it ends at x 205, the switch starts at 224). 1280x720: a tap on the title's end ("t") toggles nothing; the switch beside it still works. 960 px: under the title ──
run k1_title_free 1280x720 "--state settings" "expect settings,tap 204 520,wait 3,expect_no_action set_replay_record"
run k1_switch_beside 1280x720 "--state settings" "expect settings,tap 300 520,wait 3,expect_action set_replay_record=0"
run k1_switch_under_960 960x720 "--state settings" "expect settings,tap 90 560,wait 3,expect_action set_replay_record=0"
# the pad reaches it (natural navigation, [DPAD-1]: down from "Türkçe" is the cell under it, "Kapalı"; right is "Açık", left comes back);
# up from "Kapalı" under "Türkçe" is "Türkçe"
run k1_pad_960 960x720 "--state settings" "wait 3,down x3,wait 3,expect_focus replay_record/seg0,right,wait 3,expect_focus replay_record/seg1,left,wait 3,expect_focus replay_record/seg0,up,wait 3,expect_focus lang/seg0"

# ── SURUM: Gelişmiş with a problem card (the panels at their 330-point minimum): the version line is on screen, so two versions give two
# different shots (desktop and Switch); without the card too ──
cp "$here"/states/*.json "$tmp/"
problem='"problem": { "code": "launch_failed", "title": [ "Oyun açılamadı", "The game could not start" ], "action": [ "Tekrar deneyin.", "Try again." ] }'
printf '{ "base": "advanced", %s, "identity": { "version": "3.1.0" } }\n' "$problem" > "$tmp/cila2_adv_problem_a.json"
printf '{ "base": "advanced", %s, "identity": { "version": "9.9.9" } }\n' "$problem" > "$tmp/cila2_adv_problem_b.json"
printf '{ "base": "advanced", "identity": { "version": "3.1.0" } }\n' > "$tmp/cila2_adv_a.json"
printf '{ "base": "advanced", "identity": { "version": "9.9.9" } }\n' > "$tmp/cila2_adv_b.json"
differ() {   # name | ui_host args | state a | state b | size: the two shots must differ
  local name=$1 args=$2 a=$3 b=$4 size=$5
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! "$host" --quiet --states "$tmp" $args --shot "$a" "$size" "$tmp/$name.a.png" >/dev/null 2>&1 ||
     ! "$host" --quiet --states "$tmp" $args --shot "$b" "$size" "$tmp/$name.b.png" >/dev/null 2>&1; then
    bad "$name" "no shot"
    return
  fi
  if cmp -s "$tmp/$name.a.png" "$tmp/$name.b.png"; then bad "$name" "the version line is not on screen ($a vs $b, $size)"; fi
}
differ surum_problem_desktop "" cila2_adv_problem_a cila2_adv_problem_b 1280x720
differ surum_problem_switch "--platform switch" cila2_adv_problem_a cila2_adv_problem_b 1280x720
differ surum_problem_wide "" cila2_adv_problem_a cila2_adv_problem_b 1920x1080
differ surum_plain_desktop "" cila2_adv_a cila2_adv_b 1280x720

# ── B1-F6: the harness itself: A on Ana ekran's first card navigates; the SECOND expect_no_action must see that ──
run_fails harness_second_no_action 1280x720 "--state home" "expect home,a,expect_no_action quit,expect_no_action navigate"
run_fails harness_after_expect_action 1280x720 "--state home" "expect home,a,expect_action navigate,expect_no_action navigate"
# ... and the next input step drops what was checked (B on Parti Modu goes back without a navigate of its own)
run harness_input_clears 1280x720 "--state home" "expect home,a,expect_action navigate,expect party,b,expect_no_action navigate,expect home"

# ── BAHIS RV-2: the narrow strips (960x720) carry violet count badges on the picked players' dots (Şule 2, Gökçe 1), none without bets ──
badge() {   # name | state | min | max: violet (160, 107, 255) pixels in the left strip
  local name=$1 st=$2 lo=$3 hi=$4 cnt
  n=$((n + 1))
  if ! "$host" --quiet --shot "$st" 960x720 "$tmp/$name.png" >/dev/null 2>&1; then
    bad "$name" "no shot"
    return
  fi
  cnt=$(python3 -I - "$here" "$tmp/$name.png" <<'PY'
import sys
sys.path.insert(0, sys.argv[1])
from compare_shots import read_png
w, h, px = read_png(sys.argv[2])
n = 0
for y in range(h):
    for x in range(0, 240):   # the left strip (the DS picture starts at x 240 at 960x720)
        i = (y * w + x) * 4
        if abs(px[i] - 160) <= 12 and abs(px[i + 1] - 107) <= 12 and abs(px[i + 2] - 255) <= 12:
            n += 1
print(n)
PY
)
  if [ "$cnt" -lt "$lo" ] || [ "$cnt" -gt "$hi" ]; then bad "$name" "$cnt violet pixels in the strip, want $lo..$hi"; fi
}
if command -v python3 >/dev/null 2>&1; then
  badge narrow_badges match_bahis_open_narrow 150 2000
  badge narrow_no_bets match_bahis_old_server 0 10
else
  echo "check_cila2_ui: no python3: the two narrow badge cases are skipped" >&2
fi

# ── [CILA3] H4 (ruling 148): the failed video card. The fixture's error is "the encoder failed"; the text is what the card draws ──
h4_tr="Video yazılamadı. Ayrıntı günlükte."
h4_en="The video could not be written. Details are in the log."
run h4_tr 1280x720 "--state replays_video_failed --lang tr" "expect replays,wait 3,expect_bahis_text $h4_tr,expect_no_bahis_text the encoder failed"
run h4_en 1280x720 "--state replays_video_failed --lang en" "expect replays,wait 3,expect_bahis_text $h4_en,expect_no_bahis_text the encoder failed"
run h4_narrow 960x540 "--state replays_video_failed --lang tr" "expect replays,wait 3,expect_bahis_text $h4_tr"
# no error text at all: the same card ("Bilinmeyen hata." is gone)
run h4_empty 1280x720 "--state replays_video_failed_noerror --lang tr" "expect replays,wait 3,expect_bahis_text $h4_tr"
# the checks can fail: the text is drawn on the failed card and on no other card
run_fails h4_control_drawn 1280x720 "--state replays_video_failed --lang tr" "expect replays,wait 3,expect_no_bahis_text $h4_tr"
run_fails h4_control_running 1280x720 "--state replays_video_running --lang tr" "expect replays,wait 3,expect_bahis_text $h4_tr"

# ── [3.7 V-IKON] the player avatar at every size, seat colour and scale: inside the space the layouts keep for it ──
n=$((n + 1))
if ! out=$("$host" --headless --quiet --avatar-check 2>&1); then bad avatar "$(echo "$out" | tail -2 | tr '\n' ' ')"; fi

if [ "$fail" -ne 0 ]; then exit 1; fi
echo "check_cila2_ui: OK ($n cases)"
