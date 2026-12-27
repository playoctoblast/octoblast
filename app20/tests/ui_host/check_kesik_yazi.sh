#!/usr/bin/env bash
# check_kesik_yazi.sh UI_HOST -- [3.6 J-CILA-UI] texts that were cut with "…" (or ran off their frame) on some window / phone shape and are
# laid out to fit now. Run by check_states.sh (CTest "ui_host_states").
#   ui_host --cut-report prints "[cut] fit<TAB>original<TAB>shown" for every Painter::fit() that shortened a text which was then drawn,
#   and "[cut] clip<TAB>text" for a text that leaves its clip rectangle. Each case below names the texts that must NOT be reported.
#   The cases are the before/after shapes of docs/v36/J-CILA-UI.md.
set -euo pipefail
host=${1:?usage: check_kesik_yazi.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
n=0
bad() { echo "check_kesik_yazi: FAIL $*" >&2; fail=1; }

# case NAME SIZE "ui_host args" TEXT... : none of the TEXTs (a prefix of the original) may be reported cut or clipped
case_() {
  local name=$1 size=$2 args=$3 o t
  shift 3
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! o=$("$host" --headless --quiet --frames 3 $args --size "$size" --cut-report 2>&1); then
    bad "$name ($size $args): ui_host failed"
    return
  fi
  for t in "$@"; do
    if echo "$o" | grep -a '^\[cut\]' | cut -f2 | grep -aF -- "$t" >/dev/null; then
      bad "$name ($size $args): cut: $t"
    fi
  done
}

# DURUM: the card title takes two lines instead of "…" (every shape)
for sz in 1280x720 1920x1080 1024x576 960x600; do
  case_ durum_missed "$sz" "--state match_durum_missed" "Yetişemedin: sonraki turda yeniden deneniyor."
  case_ durum_missed_en "$sz" "--state match_durum_missed --lang en" "Too late: trying again next round."
  case_ durum_waiting "$sz" "--state match_durum_waiting" "Odanın kurucusunun cevabı bekleniyor…"
  case_ durum_ask_en "$sz" "--state match_durum_ask --lang en" "Bomber5 wants to join the game"
done
case_ durum_missed_switch 1280x720 "--platform switch --state match_durum_missed" "Yetişemedin: sonraki turda yeniden deneniyor."
case_ durum_missed_land 800x360 "--platform android --state match_durum_missed" "Yetişemedin: sonraki turda yeniden deneniyor."
# TX-1: the speed card's two buttons on a 360-dp phone
case_ speed_offer_360 360x800 "--platform android --state speed_offer" "Şimdi dene" "Tekrar dene"
case_ speed_fail_360 360x800 "--platform android --state speed_fail" "Şimdi dene" "Tekrar dene"
# UIK-3 / OLM-3: the "Kim kimi?" chip of a 4:3 replay (its hint gives way, the name stays whole)
case_ matris_replay_1024x768 1024x768 "--state match_matris_replay" "Patlatma skoru"
# CILA-UI-8: Gelişmiş with a problem card: the bottom strip stays on screen, "LAN sunucusunu kapat" shrinks instead of "…"
for a in "" "--platform switch" "--lang en"; do
  case_ advanced_problem 1280x720 "$a --state advanced_problem" "BIOS:" "Klasörü aç" "Open folder" "LAN sunucusunu kapat" "Close LAN server"
done
# the Switch / desktop menu hint pill ("− basılı tut: menü")
for a in "" "--platform switch" "--lang en"; do
  case_ menu_hint_1280 1280x720 "$a --state match" "− basılı tut: menü" "Hold −: menu"
  case_ menu_hint_1920 1920x1080 "$a --state match" "− basılı tut: menü" "Hold −: menu"
done
# Kontroller: the binding rows and [3.6 TURBO-AYAR] its "Turbo bomba" setting row (the turbo key row is gone) (desktop steps the size down; a phone wraps), the header's "Başka kontrolcü seç"
# [3.7 T-CILA4] ruling 310: the Son An hint is «Panoyu gizle / göster» now and fits at 1024x576 too (J-CILA-UI K-1; 960x600 still
# cuts it to "Panoyu gizle /…": known issue K1-960 in docs/v37/T-CILA4.md)
for sz in 1280x720 1600x1000 1024x576; do
  case_ controls_rows "$sz" "--state controls" "Turbo bomba" "Panoyu gizle / göster"
done
# [3.7 T-CILA5] ruling 333: its English twin is «Hide / show the board» (whole at 1024x576 too)
for sz in 1280x720 1600x1000 1024x576; do
  case_ controls_rows_en "$sz" "--state controls --lang en" "Turbo bomb" "Hide / show the board"
done
for sz in 1280x720 1600x1000 1024x576; do
  case_ controls_other "$sz" "--state controls" "Başka kontrolcü seç"
done
# Parti Modu: the short cards of 1024x576 / 960x600 (the name beside the badge, not under "Tuşlar")
for sz in 1024x576 960x600; do
  case_ party_cards "$sz" "--state party" "Ayşe" "Oyuncu 2" "Oyuncu 3"
done
for sz in 360x800 412x915 800x360; do
  case_ controls_phone "$sz" "--platform android --state controls" "Turbo bomba" "Panoyu gizle / göster"
  case_ controls_phone_en "$sz" "--platform android --state controls --lang en" "Turbo bomb" "Hide / show the board"
done
# İnternetten Oyna: the room row's host line and "Watch"
for sz in 1280x720 1600x1000; do
  case_ room_row "$sz" "--state internet_join" "Kuran: Şule · 2 boş yer"
  case_ room_row_en "$sz" "--state internet_join_en --lang en" "Host: Şule · 2 free seats" "Host: İlker · 3 computer seats free" "Watch"
done
# phone room lists: the host line without the icon column (360 dp), the count on the quality line
for sz in 360x800 412x915; do
  case_ lan_phone "$sz" "--platform android --state lan_lcap" "Kuran: Ayşe · tavan 83 ms" "Ayşe'nin odası"
  case_ lan_phone_en "$sz" "--platform android --state lan_lcap --lang en" "Host: Ayşe · ceiling 83 ms" "Ayşe'nin odası"
done
# Etkinlikler: the answer buttons drop to fewer columns
case_ events_en_1280 1280x720 "--state events_en --lang en" "Add to calendar"
case_ events_phone 360x800 "--platform android --state events" "Takvime ekle" "Gelemiyorum"
case_ events_phone_en 360x800 "--platform android --state events_en --lang en" "Add to calendar"
# Parti Modu bar (960x600), its LAN / internet pick
case_ party_bar 960x600 "--state party" "3 kişi hazır. Oyun çok oyunculu açılır." "Harita ve kuralları oyunun içinde birlikte seçersiniz."
case_ party_bar_en 960x600 "--state party --lang en" "3 players ready. The game opens in multiplayer." "You choose the stage and rules together in the game."
case_ party_pick 960x600 "--state party_online_pick" "LAN'da Oyna" "İnternetten Oyna"
# the room on a phone: the notice wraps, the seat chip drops its icon, the moving-room card steps down
case_ room_notice_phone 360x800 "--platform android --state room_owner_changed" "Oda sahibi artık sensin." "Bekliyor"
case_ room_over_phone 360x800 "--platform android --state room_match_over_host" "Oyun bitti: host ayrıldı."
case_ rehome_phone 360x800 "--platform android --state room_rehome" "Oda sunucusu kayboldu"
case_ rehome_me_phone_en 360x800 "--platform android --state room_rehome_me --lang en" "The server stopped for a while" "The room is moving to this device"
# İnternetten Oyna, a running room with İzle / Watch: the room's name keeps its room (the seat dots give way)
for sz in 1280x720 1600x1000; do
  case_ watch_row_en "$sz" "--state internet_watch_en --lang en" "İlker ve arkadaşları" "Watch"
done
# [3.7 P-CILA R-2] the replay clip card (P-KLIP): its buttons, head, title and file name whole on the phones in portrait (the buttons stack
# or take two rows), landscape, the iPhone and the desktop window shapes, TR and EN
for sz in 412x915 360x800 915x412 800x360; do
  case_ clip_done_phone "$sz" "--platform android --state replays_clip_done_phone" "Paylaş" "Tekrara dön" "Tamam" "Klip hazır" \
    "20261025-214000_oda-klip-4m14s.mp4" "25 Eki 21:40"
  case_ clip_done_phone_en "$sz" "--platform android --state replays_clip_done_phone --lang en" "Share" "Back to the replay" "OK" "Clip ready" \
    "20261025-214000_oda-klip-4m14s.mp4"
  case_ clip_failed_phone "$sz" "--platform android --state replays_clip_failed" "Tekrara dön" "Tamam" "Klip yapılamadı" "Klip yazılamadı"
  case_ clip_failed_phone_en "$sz" "--platform android --state replays_clip_failed --lang en" "Back to the replay" "The clip could not be made"
  case_ clip_running_phone "$sz" "--platform android --state replays_clip_running" "İptal" "Klip hazırlanıyor" "25 Eki 21:40"
done
case_ clip_done_ios 393x852 "--platform ios --state replays_clip_done_phone" "Paylaş" "Tekrara dön" "20261025-214000_oda-klip-4m14s.mp4"
for sz in 1920x1080 1280x720 1024x576 960x540; do
  case_ clip_done_desk "$sz" "--state replays_clip_done" "Klasörü aç" "Tekrara dön" "Tamam" "20261025-214000_oda-klip-4m14s.mp4" "Klasör: "
  case_ clip_done_desk_en "$sz" "--state replays_clip_done --lang en" "Open folder" "Back to the replay" "OK" "Folder: "
  case_ clip_failed_desk_en "$sz" "--state replays_clip_failed --lang en" "Back to the replay" "The clip could not be made"
done
case_ clip_done_switch 1280x720 "--platform switch --state replays_clip_done --lang en" "Back to the replay"
# Hakkında on a phone: the two tabs, the licence list and a text's title ([3.7 V-LISANS]; the list's rows wrap, nothing is cut)
case_ about_phone 360x800 "--platform android --state about_melonds" "Uygulama" "Lisanslar" "Geri"
case_ about_phone_list 360x800 "--platform android --state about_licences" "Luckiest Guy" "Dear ImGui" "Zstandard" "Uygulama" "Baloo 2" "melonDS" "LLVM"
case_ about_phone_list_en 360x800 "--platform android --state about_licences --lang en" "App" "Licences" "ndsrecomp" "Apache-2.0"
case_ about_switch_list 1280x720 "--platform switch --state about_licences_switch" "Mesa" "libdrm_nouveau" "newlib" "GCC runtime"
# Tekrarlar on a phone: Kalıcıdan çıkar / Delete
case_ replays_phone 412x915 "--platform android --state replays" "Kalıcıdan çıkar"
case_ replays_phone_en 412x915 "--platform android --state replays --lang en" "Delete" "Unkeep"

# [3.7 T-CILA1 K-4] the home cards at the window minimum (960x540 since T-CILA6, ruling 361; was 640x400): every card text, arrow and button lies inside the window (expect_fit)
for a in "" "--lang en"; do
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! o=$("$host" --headless --quiet --state home $a --size 960x540 --time 2 --pad "wait 6,expect_fit" 2>&1); then
    bad "home_960x540 ($a): $(echo "$o" | grep -v '^\[' | tail -3 | tr '\n' ' ')"
  fi
done

if [ "$fail" != 0 ]; then
  exit 1
fi
echo "check_kesik_yazi: $n cases OK"
