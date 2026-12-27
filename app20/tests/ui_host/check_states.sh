#!/usr/bin/env bash
# check_states.sh UI_HOST -- every tests/ui_host/states/*.json loads (unknown keys fail) and draws one headless frame
# (CTest "ui_host_states"; owner: track B). The PNGs go to a temp folder and are deleted.
set -euo pipefail
host=${1:?usage: check_states.sh path/to/ui_host}
dir="$(cd "$(dirname "$0")" && pwd)/states"
out="$(mktemp -d)"
trap 'rm -rf "${out:?}"' EXIT
n=0
for f in "$dir"/*.json; do
  name=$(basename "$f" .json)
  SDL_VIDEODRIVER=dummy "$host" --quiet --frames 2 --shot "$name" 1280x720 "$out/$name.png" >/dev/null
  n=$((n + 1))
done
echo "check_states: OK ($n states)"
# [v3-voice2] RV2-P1 / RV2-P6 / RV2-P9: the open-microphone mark on every screen and window shape
bash "$(dirname "$0")/check_open_mic.sh" "$host"
# [W1-QUIT] SW-QUIT-CANCEL: the quit card by pad on the Switch (held A, a touch that hides the nav cursor, the log record)
bash "$(dirname "$0")/check_quit_card.sh" "$host"
# [W5-CILAUI] polish round 1: Ayarlar by pad (SET-NAME-NAV), the left stick as D-pad (Q-2), A after a touch (Q-1)
bash "$(dirname "$0")/check_cila_ui.sh" "$host"
# [v3.1 B13] Ölüler Bahsi ("Kim kazanır?"): the pick by pad (Tab menu page) and by touch (the left panel), the guards
bash "$(dirname "$0")/check_bahis.sh" "$host"
# [3.7 T-BAHIS-DIK] H-507: the bet on an upright phone / tablet, a sideways phone and a tall window: nothing stays on the picture
bash "$(dirname "$0")/check_bahis_dik.sh" "$host"
# [v3.1 LDN-7] the Switch's "Wi-Fi | Kablosuz (yalnız Switch)" selector by pad, joining from the Kablosuz list, the cards
bash "$(dirname "$0")/check_ldn_ui.sh" "$host"
# [MUI-1] the mobile layouts: 48 dp targets, nothing outside the frame, labels inside their buttons (three portrait sizes, two phone landscape sizes)
bash "$(dirname "$0")/check_mobile_layout.sh" "$host"
# [AND-FIX1] AND-QUIT: every card above a match or the Tab menu answers a finger (4 layouts, 3 session kinds) and Android's Back closes it
bash "$(dirname "$0")/check_cards_touch.sh" "$host"
# [DPAD-1] natural controller navigation, the 16 findings, PAD-NIN (virtual SDL pads)
bash "$(dirname "$0")/check_dpad1.sh" "$host"
# [3.5 SEY-10] the Switch's "İzle" by pad alone (lobby row, running game, docked picture, A asks to watch)
bash "$(dirname "$0")/check_sey10.sh" "$host"
# [AND-KB] [DPAD-STICK] the phone keyboard in the text fields (start/stop per field, above the keyboard, Back order, UTF-8) and the left stick as a menu D-pad
bash "$(dirname "$0")/check_andkb.sh" "$host"
# [3.5 SONAN-35] Son An: the board with 1, 2 and 7 survivors (one span, round-ending frame + 1 s), default on, off, narrow layouts
bash "$(dirname "$0")/check_sonan.sh" "$host"
# [3.5 YEREL-AD] the local guests' name action (the pencil by pad, the sheet, the PS4 without it)
bash "$(dirname "$0")/check_yerel_ad.sh" "$host"
# [3.5 SEC-8] private rooms and the host kick by controller: the toggle, the code card (typed / picker), "At" and its question
bash "$(dirname "$0")/check_sec8.sh" "$host"
# [3.5 ODA-YETKI] the owner's "Yönet" card (hand the room over, close it) and the Tab menu's "Odayı kapat" by controller, every layout
bash "$(dirname "$0")/check_oda_yetki.sh" "$host"
# [3.5 ODA-AT] the host's kick without the seats' "At": "Yönet"'s "Oyuncu at" list, the Tab menu's "Oyuncu at" (alive, dead), every layout
bash "$(dirname "$0")/check_oda_at.sh" "$host"
# [3.5 UI-KUCUK] "Odadan çık" of the device that serves a LAN room asks "Oda kapansın mı?" first (room screen, Tab menu), nothing else asks
bash "$(dirname "$0")/check_leave_question.sh" "$host"
# [3.5 DONUS-DUGME] ruling 269: the return card is gone; ONE red "Oyuna dön" (room bar, Ana ekran / LAN / İnternet header), pad default item, never over the seats
bash "$(dirname "$0")/check_rejoin_button.sh" "$host"
bash "$(dirname "$0")/check_x_giris.sh" "$host"   # [3.7 X-GIRIS]
# [3.6 A-ODA-EKRAN] H-001 the "Oyuna dönülüyor" progress card takes the chat's place (never the seats), H-208 the short seat cards, H-099 "Doku yumuşatma" on the Switch only
bash "$(dirname "$0")/check_room_returning.sh" "$host"
# [3.6 B-DOKU-STANDART] ruling 280: "Doku yumuşatma" only while the Switch's display filter is Standart (all four filters, live change, d-pad with / without the row)
bash "$(dirname "$0")/check_doku_standart.sh" "$host"
# [3.5 ANAHTAR-KARNE] the key carrier in the players list (every layout), the card's "Uzman hırsız" row, the KARNE-CPU name fix
bash "$(dirname "$0")/check_anahtar_karne.sh" "$host"
# [3.5 HIZ-KAPI] the device speed-test card (offer, running, pass, fail, error) and Gelişmiş's entry by controller, every window shape and phone layout
bash "$(dirname "$0")/check_speed.sh" "$host"
# [3.5 OLUM-MATRIS] "Kim kimi patlattı?": the button (dead / breaks / watchers), touch, the shortcut (L3 / K: [KUCUK-2] Select no longer opens it), the Tab menu's row, replay, the card's numbers
bash "$(dirname "$0")/check_olum_matris.sh" "$host"
# [3.5 GEC-1] "Katıl" on a running match with free seats, the newcomer's cards, the players' lines: wide, narrow, portrait
for f in internet_join internet_join_en lan_join internet_join_wait internet_join_wait_seat internet_join_none room_join_lines_en; do
  for sz in 1920x1080 960x600 720x1280; do
    SDL_VIDEODRIVER=dummy "$host" --quiet --frames 2 --shot "$f" "$sz" "$out/gec1_${f}_$sz.png" >/dev/null
  done
done
echo "check_states: GEC-1 join states OK (wide, narrow, portrait)"
# [3.5 SES-AYRI-1] Ayarlar > Ses "Müzik" / "Efektler": every window shape and platform, inside the panel, no overlap, pad / keys / touch
bash "$(dirname "$0")/check_ses_ayri.sh" "$host"
# [3.5 SES-TAB] the Tab menu's "Müzik" / "Efektler" rows (ruling 256): every shape, pad walk, touch
bash "$(dirname "$0")/check_ses_tab.sh" "$host"
# [3.5 PS4-ARAYUZ] PS4-TABEKSIK / ST-2: the Tab menu and its pages stay inside the window (desktop 960x540 up ([3.7 T-CILA6] ruling 361), Switch, PS4; single, room, party): rows, footers, pad walk
bash "$(dirname "$0")/check_fit.sh" "$host"
# [3.6 B-ONAY-278] the advice line when no ceiling is enough names the room's own limit and fits where the normal line fits
bash "$(dirname "$0")/check_lcap_beyond.sh" "$host"
# [3.7 X-ODA] the room advice in narrow windows and on phones, the problem card in a short window, the tablet's "Wi-Fi bağlı değil"
bash "$(dirname "$0")/check_x_oda.sh" "$host"
# [3.7 X-KONSOL] the room in short windows, the opening screen without a room, a console guest typing with its own pad
bash "$(dirname "$0")/check_x_konsol.sh" "$host"
# [3.5 VIDEO-SES] "Videoya çevir" > "Müzik" / "Efektler" (this video only): shapes, pad walk, 100 / 100 at every opening, absent platforms
bash "$(dirname "$0")/check_video_ses.sh" "$host"
# [3.5 KUCUK-2] Gelişmiş > "Yetişme payı" (2 kare | 4 kare): the pad walk, the geometry, the phones
bash "$(dirname "$0")/check_cushion_opt.sh" "$host"
# [AND-15] Ayarlar's display filters on the phone sizes: all selectable, one greyed, all greyed, no GL context (pad walk, touch, layout)
bash "$(dirname "$0")/check_and15_filters.sh" "$host"
# [3.5 SURUM-YAZI] the version label ("3.5 (1234)") in the bottom right corner of the Ana ekran: every window shape and platform, no overlap, no input
bash "$(dirname "$0")/check_build_label.sh" "$host"
# [3.5 SURUM-BILDIRIM] the "Yeni sürüm var" card: every platform shape, pad A / B, Esc, Enter, a finger, once per start, the refusal card's line
bash "$(dirname "$0")/check_update_card.sh" "$host"
# [3.5 SURUM-YAZI] where the number comes from (git, another build dir, a new commit, -DBLT2_BUILD_STAMP, app20/BUILD_STAMP, an outer repo, nothing)
bash "$(dirname "$0")/check_build_stamp.sh"
# [3.5 PS4-12] the PS4: PlayStation symbols and chips for the buttons, no keyboard / mouse / Xbox / Switch words on any ps4_* state
bash "$(dirname "$0")/check_ps4_hints.sh" "$host"
# [3.6 G-ONE-CIKAN-2] «Öne çıkan anlar» over a replay: the bar's button, touch / pad / keyboard, the rows' texts TR and EN, the phones
bash "$(dirname "$0")/check_highlights.sh" "$host"
# [3.6 TURBO-BOMBA] the turbo bomb key: the room's switch ("Oda kur", the room strip, phones), the Kontroller rows, the touch Turbo button
bash "$(dirname "$0")/check_turbo_bomba.sh" "$host"
# [3.6 MIK-TEST] Ayarlar > Sesli sohbet's microphone test: the button and "Kendimi duyayım" (finger, pad, consoles, phones), greyed in a room / voice off
bash "$(dirname "$0")/check_mik_test.sh" "$host"
# [3.6 J-CILA-UI] texts that were cut with "…" on some shape and fit now (ui_host --cut-report)
bash "$(dirname "$0")/check_kesik_yazi.sh" "$host"
# [3.7 T-CILA3] Tekrarlar with the share column (two-line rows), 960x540 home with the event line (T-CILA6: was 640x400), short replay pill, short Party card, mic test note
bash "$(dirname "$0")/check_t_cila3.sh" "$host"
# [3.7 T-CILA4] the owner-approved texts: «Panoyu gizle / göster» (310), the old-server row without a number (312), "Player N" in English (317)
bash "$(dirname "$0")/check_t_cila4.sh" "$host"
# [3.7 T-CILA5] the network layer names "ağ v2" / "ağ v1" (346/347), «Hide / show the board» (333), the English singular on the karne, P1 "Player 1"
bash "$(dirname "$0")/check_t_cila5.sh" "$host"
# [3.7 T-CILA6] the 960x540 desktop minimum (361), the upload toast (355), the replay lists' English singular, İzle and the next-round wait (356)
bash "$(dirname "$0")/check_t_cila6.sh" "$host"
# [3.7 T-CILA7] the Son An hint whole in the 960-point Kontroller (K1-960), the replay side panel inside the short windows (T3-CIK)
bash "$(dirname "$0")/check_t_cila7.sh" "$host"
# [3.7 W-LIDER] the Liderlik Tablosu board and its entry on İnternetten Oyna: pad, keyboard and finger, every window shape, nothing cut
bash "$(dirname "$0")/check_leaders.sh" "$host"
# [3.7 X-MASTER] the Sunucular board, its entries on İnternetten Oyna and the password card: pad, keyboard and finger, every window shape, nothing cut
bash "$(dirname "$0")/check_servers.sh" "$host"
# [3.7 P-LANCAST] watching a LAN room over the internet: the owner's switch, the badge, the "Yerel oda" row with "İzle" only (every shape)
bash "$(dirname "$0")/check_lancast.sh" "$host"
# [3.7 Y-PS4IZLE] the PS4 watches, takes a seat, returns and plays the server's recordings by pad alone (its spectator link since Y-PS4IZLE)
bash "$(dirname "$0")/check_ps4_izle.sh" "$host"
# [3.7 Y-PS4FILTRE2] the PS4's "Görüntü filtresi" row: Standart, xBRZ, CRT (no HQx cell), the check and the notes, by pad (TR/EN)
bash "$(dirname "$0")/check_ps4_filtre.sh" "$host"
# [3.7 T-DPAD] Kontroller > Dokunmatik tuşlar "Yön tuşu: Sabit / Serbest" (finger, pad, phones, iPhone) and the floating stick in a match
bash "$(dirname "$0")/check_t_dpad.sh" "$host"
# [3.7 Y-MOBIL] the phone / tablet / narrow-window karne, the landscape room settings, the round Tekrarlar button, İzle in a phone's lobby rows,
# the PlayStation names for a DualShock / DualSense, Android's keyboard page, «LAN sunucusunu kapat» on the consoles
bash "$(dirname "$0")/check_y_mobil.sh" "$host"
# [3.7 Y-CILA] sprint Y polish: the upright tablet's one-column karne (Y-MOB-4), the compact landscape room box (Y-MOB-5)
bash "$(dirname "$0")/check_y_cila.sh" "$host"
# [3.7 P-ANALIZ] Tekrarlar «Analiz»: the button, its card, the star rows (TR / EN, phone)
bash "$(dirname "$0")/check_analiz.sh" "$host"

# [3.7 Y-OYUNFILTRE] the Tab menu's "Görüntü filtresi" row and page (ruling 379): every state, platform and shape, by pad, keyboard, mouse and finger
bash "$(dirname "$0")/check_oyun_filtre.sh" "$host"
# [3.7 P-CILA2] Tekrarlar' Sunucu tab: its cards by pad and stick (H-429), the matches of another version (H-428), "CPU" in «Öne çıkan anlar»
bash "$(dirname "$0")/check_p_cila2.sh" "$host"
bash "$(dirname "$0")/check_p_telefon.sh" "$host"
# [3.7 Q-KOL] the hints name the button that does it, for the pad in hand (H-474)
bash "$(dirname "$0")/check_q_kol.sh" "$host"
bash "$(dirname "$0")/check_q_tabletkol.sh" "$host"
# [3.7 T-CILASON] the last polish before 3.7: the slow notice, the named keys, the phone's in-game menu, Tab, the leaderboard, messages and chips
bash "$(dirname "$0")/check_t_cilason.sh" "$host"
bash "$(dirname "$0")/check_q_cubuk.sh" "$host"
