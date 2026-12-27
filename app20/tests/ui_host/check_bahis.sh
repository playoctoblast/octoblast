#!/usr/bin/env bash
# check_bahis.sh UI_HOST -- [v3.1 B13] Ölüler Bahsi ("Kim kazanır?") by pad and by touch, at 1280x720 (docs/v31/w1_BAHIS.md).
# Run by check_states.sh (CTest "ui_host_states"; a script, not CTest entries, so app20/CMakeLists.txt stays byte-identical).
#
# The own seat (Ayşe, seat 0) is dead in all "open" states; the round key is 256 (game 1, round 0); six players are alive. The
# PlaceBet value is seat | points << 4 | key << 8: Şule (seat 2) with 6 alive = 2 + 96 + 65536 = 65634; a withdrawal has seat 15 and 1 point (65567).
#   pad    hold Select/- (the Tab menu), D-pad down x4 to "Kim kazanır?", A opens the page, D-pad + A picks
#   touch  a tap on an alive player's row in the left panel picks it
# Guards: an alive seat, a decided round and a server without bets get no pick at all.
#
# [v3.1 BAHIS2] the DIRECT pad route and the party guests (docs/v31/w1_BAHIS2.md). The script's `ds P keys N` holds DS keys of local
# player P (0 = the owner, 1.. = the guests in ascending lobby slot) for N frames (UiMatch::local_keys), `clock S` moves the frozen UI
# clock on (the grace after the gate opened is 0.8 s), `dshold` keeps keys down, `expect_pickcursor SEAT|none [P]` reads the cursor.
#   direct   a direction shows the cursor on the first alive player, further ones move it, A picks; A alone and a death-mash press
#            inside the grace do nothing; a key held while the grace runs out is no press; the Tab chord still opens the menu
#   guests   every local player picks for ITS seat: the value carries the bettor's lobby slot (bits 24..27 = slot + 1); a click picks
#            for the first local player who may; the Tab page too
set -euo pipefail
host=${1:?usage: check_bahis.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy

fail=0
run() {
  local name=$1 args=$2 script=$3 out
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size 1280x720 --pad "$script" 2>&1); then
    echo "check_bahis: FAIL $name: $(echo "$out" | tail -2 | tr '\n' ' ')" >&2
    fail=1
  fi
}

menu="--state match_bahis_open_menu"
# 1: the Tab menu has the row (6th since SES-TAB added Müzik and Efektler under Ses; six downs), A opens the page, down + A on Şule picks her with 6 points
run pad_pick "$menu" "expect match_menu,wait 3,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold a 4,wait 3,expect_no_action place_bet,hold down 3,wait 2,hold a 4,wait 3,expect_action place_bet=65634"
# 2: the pick closes the menu (back to the game)
run pad_pick_closes "$menu" "expect match_menu,wait 3,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold a 4,wait 3,hold a 4,wait 3,expect_action menu_close"
# 3: B on the page goes back to the menu (no pick, the menu stays)
run pad_back "$menu" "expect match_menu,wait 3,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold a 4,wait 3,hold b 4,wait 3,expect_no_action place_bet,expect_no_action menu_close"
# 4: A on the own pick (Şule) withdraws it (seat 15)
run pad_withdraw "--state match_bahis_own_pick_menu" "expect match_menu,wait 3,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold a 4,wait 3,hold down 3,wait 2,hold a 4,wait 3,expect_action place_bet=65567"
# 5: a tap on Şule's row in the left panel
run tap_pick "--state match_bahis_open" "expect match,wait 3,tap 200 184,wait 3,expect_action place_bet=65634"
# 6: a tap on a dead player's row (Çağrı, koptu) or the own row picks nothing
run tap_dead "--state match_bahis_open" "expect match,wait 3,tap 200 322,wait 3,tap 200 92,wait 3,expect_no_action place_bet"
# 7-9: guards: an alive own seat, a decided round, a server without bets
run tap_alive_seat "--state match_bahis_alive" "expect match,wait 3,tap 200 184,wait 3,expect_no_action place_bet"
run tap_decided "--state match_bahis_decided" "expect match,wait 3,tap 200 230,wait 3,expect_no_action place_bet"
run tap_old_server "--state match_bahis_old_server" "expect match,wait 3,tap 200 184,wait 3,expect_no_action place_bet"
# 10: without the row the menu's 5th item is "Tam ekran" (a server without bets): four downs + A would toggle fullscreen, not pick
run menu_old_server "--state match_menu" "expect match_menu,wait 3,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold a 4,wait 3,expect_no_action place_bet"

# 11: the left stick walks the Tab menu and the page like the D-pad (StickNav; the rows are hit() items): menu row 5, page row 2, A picks Şule
run stick_pick "$menu" "expect match_menu,wait 3,stick down 8,wait 3,stick down 8,wait 3,stick down 8,wait 3,stick down 8,wait 3,stick down 8,wait 3,stick down 8,wait 3,stick down 8,wait 3,expect_focus m_bahis,hold a 4,wait 3,expect_focus b_seat1,stick down 8,wait 3,expect_focus b_seat2,hold a 4,wait 3,expect_action place_bet=65634"
# 12: the page is a modal over the game: B goes back to the menu, whose focus returns to its first row
run page_back_focus "$menu" "expect match_menu,wait 3,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold a 4,wait 3,expect_focus b_seat1,hold b 4,wait 3,expect_focus m_resume"

# ── [v3.1 BAHIS2] the direct pick with the pad ──
# 13: right shows the cursor on the first alive player (Mert, seat 1), right again moves it to Şule, A picks her (6 alive = 6 points)
run direct_pick "--state match_bahis_open" "expect match,wait 3,clock 1.0,wait 2,expect_pickcursor none,ds 0 a 3,expect_no_action place_bet,expect_pickcursor none,ds 0 right 3,expect_pickcursor 1,ds 0 right 3,expect_pickcursor 2,ds 0 a 3,expect_action place_bet=65634"
# 14: the death mash: a press inside the grace shows nothing and picks nothing
run direct_grace "--state match_bahis_open" "expect match,wait 3,ds 0 right 3,wait 2,expect_pickcursor none,ds 0 a 3,wait 2,expect_no_action place_bet"
# 15: a direction held when the grace runs out is no fresh press; released and pressed again it is
run direct_held "--state match_bahis_open" "expect match,wait 3,dshold 0 right,clock 1.0,wait 5,expect_pickcursor none,dshold 0 none,wait 3,dshold 0 right,wait 3,expect_pickcursor 1"
# 16: up/left go back (cyclic: from nothing, left shows the LAST alive player, the CPU in seat 7), down/right forward
run direct_back "--state match_bahis_open" "expect match,wait 3,clock 1.0,wait 2,ds 0 left 3,expect_pickcursor 7,ds 0 up 3,expect_pickcursor 6,ds 0 down 3,expect_pickcursor 7,ds 0 right 3,expect_pickcursor 1"
# 17: the cursor starts on the own pick (Şule), A on it withdraws it
run direct_withdraw "--state match_bahis_own_pick" "expect match,wait 3,clock 1.0,wait 2,ds 0 right 3,expect_pickcursor 2,ds 0 a 3,expect_action place_bet=65567"
# 18: the Tab chord still opens the menu while the cursor is shown, and the menu is the page of old (the cursor is gone after it)
run direct_chord "--state match_bahis_open" "expect match,wait 3,clock 1.0,wait 2,ds 0 right 3,expect_pickcursor 1,select_hold,wait 3,expect match_menu,expect_pickcursor none"
# 19: the cursor hides after 6 s without a press and A then picks nothing
run direct_idle "--state match_bahis_open" "expect match,wait 3,clock 1.0,wait 2,ds 0 right 3,expect_pickcursor 1,clock 7.0,wait 2,expect_pickcursor none,ds 0 a 3,expect_no_action place_bet"
# 20: no bets on the server, an alive own seat, a decided round: the keys do nothing
run direct_old_server "--state match_bahis_old_server" "expect match,wait 3,clock 1.0,wait 2,ds 0 right 3,expect_pickcursor none,ds 0 a 3,expect_no_action place_bet"
run direct_alive "--state match_bahis_alive" "expect match,wait 3,clock 1.0,wait 2,ds 0 right 3,expect_pickcursor none,ds 0 a 3,expect_no_action place_bet"
run direct_decided "--state match_bahis_decided" "expect match,wait 3,clock 1.0,wait 2,ds 0 right 3,expect_pickcursor none,ds 0 a 3,expect_no_action place_bet"

# ── [v3.1 BAHIS2] party guests: the owner (seat 0, slot 0), Mert (seat 1, slot 1), Gökçe (seat 3, slot 3) are all dead; Şule (2),
# İlker (4) and the two CPUs (6, 7) are alive: 4 points. Mert has picked Şule, Gökçe İlker. ──
guest="--state match_bahis_guest"
# 21: Mert's pad (local player 1): the cursor starts on his own pick (Şule), right moves it to İlker, A picks him FOR MERT: the value
#     carries Mert's lobby slot (1 + 1 = 2 in bits 24..27): 4 + 4 * 16 + 256 * 256 + 2 * 2^24 = 33620036; the owner's cursor stays hidden
run guest_pick "$guest" "expect match,wait 3,clock 1.0,wait 2,ds 1 right 3,expect_pickcursor 2 1,ds 1 right 3,expect_pickcursor 4 1,expect_pickcursor none 0,ds 1 a 3,expect_action place_bet=33620036"
# 22: Gökçe (local player 2) presses A on her own pick again: withdrawn, for slot 3 (4 << 24): 15 + 16 + 65536 + 67108864 = 67174431
run guest_withdraw "$guest" "expect match,wait 3,clock 1.0,wait 2,ds 2 left 3,expect_pickcursor 4 2,ds 2 a 3,expect_action place_bet=67174431"
# 23: the owner's pad picks for the owner (the value of every earlier build): Şule, 4 points = 2 + 64 + 65536
run guest_owner "$guest" "expect match,wait 3,clock 1.0,wait 2,ds 0 right 3,expect_pickcursor 2 0,ds 0 a 3,expect_action place_bet=65602"
# 24: two local players move their cursors independently (Gökçe's starts on her pick, İlker)
run guest_two "$guest" "expect match,wait 3,clock 1.0,wait 2,ds 0 right 3,ds 2 left 3,expect_pickcursor 2 0,expect_pickcursor 4 2"
# 25: a click on Şule's row picks for the first local player who may (the owner here), a tap too
run guest_click "$guest" "expect match,wait 3,tap 200 184,wait 3,expect_action place_bet=65602"
# 26: only the guest is dead: the click picks FOR THE GUEST (Mert, slot 1): 2 + 6 * 16 + 65536 + 2 * 2^24 = 33620066; his pad too
only="--state match_bahis_guest_only"
run guest_only_click "$only" "expect match,wait 3,tap 200 184,wait 3,expect_action place_bet=33620066"
run guest_only_pad "$only" "expect match,wait 3,clock 1.0,wait 2,ds 0 right 3,expect_pickcursor none 0,ds 1 right 3,expect_pickcursor 0 1,ds 1 right 3,expect_pickcursor 2 1,ds 1 a 3,expect_action place_bet=33620066"
# 27: the party's Tab menu has the row (the 5th item) and its page picks for the first local player who may (the owner): Şule first row
run guest_menu "--state match_bahis_guest_menu" "expect match_menu,wait 3,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold a 4,wait 3,hold a 4,wait 3,expect_action place_bet=65602"

# ── [v3.1 BAHIS2, ruling 115a] the picked player died: the bet is lost and every pick route is closed for the round ──
out="--state match_bahis_pick_out"
# 28: a tap on an alive row (Mert) picks nothing; 29: the direct pad route shows no cursor and picks nothing
run out_tap "$out" "expect match,wait 3,tap 200 138,wait 3,expect_no_action place_bet"
run out_pad "$out" "expect match,wait 3,clock 1.0,wait 2,ds 0 right 3,expect_pickcursor none,ds 0 a 3,expect_no_action place_bet"
# 30: the Tab menu has no "Kim kazanır?" row any more (the 5th item is Tam ekran / Sesli sohbet, not the page): down x4 + A picks nothing
run out_menu "--state match_bahis_pick_out_menu" "expect match_menu,wait 3,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold a 4,wait 3,expect_no_action place_bet"

# ── [v3.1 BAHIS3] the bet made readable: what the cursor is on and what it is worth, the standing pick, a lost bet, the round-end card, the
# colour names of the bots, the narrow layout's card. The texts are the ones drawn (expect_bahis_text reads the last frame's; no commas). ──
open_="--state match_bahis_open"
# 31: the cursor on Mert (right shows it on the first alive player): "Seçmek üzere: Mert · şimdi 6 puan"; moved on to Şule it names her
# ([3.7 Q-KOL] H-474: the pad of these cases has no kind = Xbox letters; the button that picks is the right one, B there)
run text_cursor "$open_" "expect match,wait 3,clock 1.0,wait 2,expect_no_bahis_text Seçmek üzere,ds 0 right 3,wait 2,expect_bahis_text Seçmek üzere: Mert · şimdi 6 puan,expect_bahis_text B ile onayla,ds 0 right 3,wait 2,expect_bahis_text Seçmek üzere: Şule · şimdi 6 puan,expect_no_bahis_text Seçmek üzere: Mert"
# 32: bots stay "CPU" (owner 9 Nov), their dots keep the bomber colour of the seat (left from nothing = the last alive player, Turkuaz CPU in seat 7; up = Pembe CPU in seat 6)
run text_bot_colour "$open_" "expect match,wait 3,clock 1.0,wait 2,ds 0 left 3,wait 2,expect_bahis_text Seçmek üzere: CPU · şimdi 6 puan,ds 0 up 3,wait 2,expect_bahis_text Seçmek üzere: CPU · şimdi 6 puan,expect_bahis_text dot:7:7:CPU,expect_bahis_text dot:6:6:CPU"
# 33: the title explains the bet; after A the pick is named with its points ("Seçimin: Şule · 6 puan"), and the cursor on the pick offers the withdrawal
run text_pick "$open_" "expect match,wait 3,clock 1.0,wait 2,expect_bahis_text Doğru tahmin = seçtiğin an hayatta olan kişi sayısı kadar puan,ds 0 right 3,ds 0 right 3,ds 0 a 3,wait 3,expect_action place_bet=65634,expect_bahis_text Seçimin: Şule · 6 puan,expect_bahis_text Geri almak için B'ye,expect_no_bahis_text Seçmek üzere"
# 34: with a pick standing the cursor elsewhere shows BOTH: what A would pick and the standing pick
run text_change "--state match_bahis_own_pick" "expect match,wait 3,clock 1.0,wait 2,ds 0 right 3,ds 0 right 3,wait 2,expect_bahis_text Seçmek üzere: Gökçe · şimdi 6 puan,expect_bahis_text Seçimin: Şule · 6 puan"
# 35: a pick that died: "Seçimin elendi · 0 puan", no cursor text
run text_out "--state match_bahis_pick_out" "expect match,wait 3,clock 1.0,wait 2,ds 0 right 3,wait 2,expect_bahis_text Seçimin elendi · 0 puan,expect_bahis_text Bu turda yeniden seçemezsin,expect_no_bahis_text Seçmek üzere"
# 36: the round-end card: a right pick "Kumarbaz: +6 puan", a wrong one "Tahminin tutmadı" naming the pick and the winner by colour; gone after 7 s
run text_result_hit "--state match_bahis_result_hit" "expect match,wait 3,expect_bahis_text Kumarbaz: +6 puan,expect_bahis_text Seçtiğin oyuncu kazandı: Şule,expect_bahis_text carddot:2:2:Şule,clock 8.0,wait 3,expect_no_bahis_text Kumarbaz"
run text_result_miss "--state match_bahis_result_miss" "expect match,wait 3,expect_bahis_text Tahminin tutmadı,expect_bahis_text Seçimin: CPU,expect_bahis_text Kazanan: CPU,expect_bahis_text carddot:7:7:CPU,expect_bahis_text carddot:6:6:CPU,clock 8.0,wait 3,expect_no_bahis_text Tahminin"
# 37: nobody alive picks, no round result: no bet text at all
run text_none "--state match_bahis_alive" "expect match,wait 3,clock 1.0,wait 2,ds 0 right 3,wait 2,expect_no_bahis_text Seçmek,expect_no_bahis_text Kim kazanır,expect_no_bahis_text Kumarbaz"
# 38: seat -> colour: the dot of every seat wears the game's bomber colour of that SEAT (DS aid), whatever lobby slot or name sits there: the
#     base fixture, a room whose stations associated out of slot order (roster slots permuted), and a team battle (the team's lowest seat)
run colour_seats "$open_" "expect match,wait 3,expect_bahis_text dot:0:0:,expect_bahis_text dot:1:1:,expect_bahis_text dot:2:2:,expect_bahis_text dot:3:3:,expect_bahis_text dot:4:4:,expect_bahis_text dot:5:5:,expect_bahis_text dot:6:6:,expect_bahis_text dot:7:7:"
run colour_seats_permuted "--state match_bahis_slots_permuted" "expect match,wait 3,expect_bahis_text dot:0:0:Ayşe,expect_bahis_text dot:2:2:Mert,expect_bahis_text dot:5:5:Şule,expect_no_bahis_text dot:2:1:"
# 39: totals: the running Kumarbaz total in the note (one local player: 12 points so far) and for everybody on the report card
run total_note "--state match_bahis_total" "expect match,wait 3,clock 1.0,wait 2,expect_bahis_text Kumarbaz puanın: 12"
# [CILA-UI, ruling 161] the Kâhin row became "Kumarbaz": only the champion of the Ölüler Bahsi and their points (Mert 7 + 4 = 11); the others are not listed
run total_card "--state match_karne_kahin" "expect match,wait 3,expect_bahis_text kumarbaz:1:11,expect_no_bahis_text kumarbaz:2:,expect_no_bahis_text kumarbaz:3:"
run total_result "--state match_bahis_result_hit" "expect match,wait 3,expect_bahis_text Kumarbaz puanın: 6"
# 39b: [owner ruling 121] every name in the round-end card wears its colour dot (two bots tell apart by the dot: the pick is Turkuaz = seat 7,
#      the winner Pembe = seat 6), long names are shortened, a many-way finish shows four names and "+2"; the party lines each carry the
#      dot of their local player; the report card's Kâhin row names every human seat (8 humans, three lines)
run names_miss_8 "--state match_bahis_result_miss_8" "expect match,wait 3,expect_bahis_text Seçimin: Deniz Ali Yılmazoğlu,expect_bahis_text Kazanan: Gökçe-Nur Yıldırım,expect_bahis_text carddot:6:6:Deniz Ali Yılmazoğlu,expect_bahis_text carddot:3:3:Gökçe-Nur Yıldırım"
run names_tie_8 "--state match_bahis_result_tie_8" "expect match,wait 3,expect_bahis_text Kazanan: Şule Gökçe-Nur Yıldırım İlker Çağrı +2,expect_bahis_text carddot:2:2:Şule,expect_bahis_text carddot:5:5:Çağrı"
run names_party "--state match_bahis_result_party" "expect match,wait 3,expect_bahis_text Ayşe: Kumarbaz +4 puan,expect_bahis_text Mert: tahmini tutmadı,expect_bahis_text Gökçe: Kumarbaz +4 puan,expect_bahis_text carddot:0:0:Ayşe,expect_bahis_text carddot:1:1:Mert,expect_bahis_text carddot:3:3:Gökçe"
run names_card_8 "--state match_karne_kahin_8" "expect match,wait 3,expect_bahis_text kumarbazname:1:1:Bartholomew,expect_bahis_text kumarbaz:1:7"
run names_card_6 "--state match_karne_kahin" "expect match,wait 3,expect_bahis_text kumarbazname:1:1:Mert"
# 39c: [CILA-UI, ruling 161] the new titles: Baş belası = the rival one seat killed most often ("beles:killer:victim:count"; a tie shows the first
#      killer), Ölüler kulübü = the most time dead ("kulup:seat:time", 4400 frames = 73.5 s = "1 dk 14 sn"); both in the 8-player card
run karne_titles_8 "--state match_karne" "expect match,wait 3,expect_bahis_text beles:1:2:4,expect_bahis_text kulup:2:1 dk 14 sn"
run karne_titles_names "--state match_karne_kahin_8" "expect match,wait 3,expect_bahis_text beles:1:3:4,expect_bahis_text kumarbaz:1:7"
# 39d: [KARNE-2, owner 22 Nov] the seven added titles ("k2:<row kind>:<seat>:<value>"; kinds 14 Kendi kendinin düşmanı, 15 Hayatta kalma
#      uzmanı, 16 Bomba fabrikası, 17 Hedef tahtası, 18 Dokunulmaz, 19 Atıcı, 20 Mezardan vuran) in the 8-player card; a game where nobody
#      died or counted anything shows only dashes (match_karne_kahin_none)
run karne2_titles_8 "--state match_karne" "expect match,wait 3,expect_bahis_text k2:14:0:2 kez,expect_bahis_text k2:15:3:2 dk 30 sn,expect_bahis_text k2:16:7:60 bomba,expect_bahis_text k2:17:2:7 kez,expect_bahis_text k2:18:3:hiç ölmedi,expect_bahis_text k2:19:1:4 kez,expect_bahis_text k2:20:1:1 kez"
run karne2_none "--state match_karne_kahin_none" "expect match,wait 3,expect_no_bahis_text k2:"

# 40: the narrow layout (960x720: strips): the same texts in the compact card
nrun() {
  local name=$1 args=$2 script=$3 out
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size 960x720 --pad "$script" 2>&1); then
    echo "check_bahis: FAIL $name: $(echo "$out" | tail -2 | tr '\n' ' ')" >&2
    fail=1
  fi
}
nrun narrow_cursor "$open_" "expect match,wait 3,clock 1.0,wait 2,expect_bahis_text Kim kazanır,ds 0 right 3,wait 2,expect_pickcursor 1,expect_bahis_text Seçmek üzere: Mert · şimdi 6 puan,expect_bahis_text B ile onayla,ds 0 right 3,ds 0 a 3,wait 3,expect_action place_bet=65634,expect_bahis_text Seçimin: Şule · 6 puan"
nrun narrow_out "--state match_bahis_pick_out" "expect match,wait 3,expect_bahis_text Seçimin elendi · 0 puan"
nrun narrow_result "--state match_bahis_result_hit" "expect match,wait 3,expect_bahis_text Kumarbaz: +6 puan"
nrun narrow_names_miss_8 "--state match_bahis_result_miss_8" "expect match,wait 3,expect_bahis_text carddot:6:6:Deniz Ali Yılmazoğlu,expect_bahis_text carddot:3:3:Gökçe-Nur Yıldırım"
nrun narrow_names_party "--state match_bahis_result_party" "expect match,wait 3,expect_bahis_text carddot:1:1:Mert"

# ── [3.6 D-SONAN, BAHIS-AYNI-EKRAN O-016] a Party's picks wear the picker's seat colour ("pickdot:<local player>:<picked seat>:<colour slot>[:where]",
# "notedot:<colour slot>:<line>"); one player per device (online play) keeps the green marks (colour slot -1) and no dots in the note ──
# the party (match_bahis_guest): Mert (local 1, seat 1 = the black bomber) picked Şule (seat 2), Gökçe (local 2, seat 3 = blue) picked İlker (seat 4)
run party_colour_rows "--state match_bahis_guest" "expect match,wait 3,expect_bahis_text pickdot:1:2:1,expect_bahis_text pickdot:2:4:3,expect_no_bahis_text pickdot:0:"
run party_colour_note "--state match_bahis_guest" "expect match,wait 3,expect_bahis_text notedot:1:Mert: Şule · 4 puan,expect_bahis_text notedot:3:Gökçe: İlker · 4 puan,expect_bahis_text notedot:3:Gökçe: Kumarbaz puanı: 0"
run party_colour_pad "--state match_bahis_guest_pad" "expect match,wait 3,expect_bahis_text pickdot:1:2:1,expect_bahis_text pickdot:2:4:3"
# the Tab menu's page: a disc with the player's number in the player's colour on the picked rows
run party_colour_page "--state match_bahis_guest_menu" "expect match_menu,wait 3,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold a 4,wait 3,expect_bahis_text pickdot:1:2:1:menu,expect_bahis_text pickdot:2:4:3:menu"
# one player per device: the own pick keeps its green ("seçimin"), no colour in it
run single_green_rows "--state match_bahis_own_pick" "expect match,wait 3,expect_bahis_text pickdot:0:2:-1,expect_no_bahis_text notedot:"
run single_green_page "--state match_bahis_own_pick_menu" "expect match_menu,wait 3,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold down 3,wait 2,hold a 4,wait 3,expect_no_bahis_text :menu"
# the narrow layouts: the strips' dots (desktop 960x720, phone landscape, tablet portrait: a phone-portrait strip has no room for the dots with the FPS badge) carry the same rings
pnarrow() {   # NAME SIZE PLATFORM EXPECT-TEXT...
  local name=$1 size=$2 plat=$3 script=$4 out
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet --state match_bahis_guest --size "$size" --platform "$plat" --pads 0 --pad "$script" 2>&1); then
    echo "check_bahis: FAIL $name: $(echo "$out" | tail -2 | tr '\n' ' ')" >&2
    fail=1
  fi
}
nrun party_colour_narrow "--state match_bahis_guest" "expect match,wait 3,expect_bahis_text pickdot:1:2:1,expect_bahis_text pickdot:2:4:3,expect_bahis_text notedot:1:Mert: Şule · 4 puan"
pnarrow party_colour_land 800x360 android "expect match,wait 3,expect_bahis_text pickdot:1:2:1,expect_bahis_text pickdot:2:4:3"
pnarrow party_colour_port 800x1280 android "expect match,wait 3,expect_bahis_text pickdot:1:2:1:strip,expect_bahis_text pickdot:2:4:3:strip"

# [3.6 D-KAHIN, O-035] the lock with three alive and the 5-second rule (docs/v36/D-KAHIN.md). The locked pick has no text of its own (owner,
# 9 Dec): the green pick box with the lock at its right end (the test text "notelock:<line>"), no hint to change it and no pick route. A
# pick made in the last 5 s: a right one shows "+0" in yellow with the clock (test text "bahislate:<seat>:<right>"), and every late pick
# gets the owner's line "Son 5 saniyede verildi · 0 puan" (9 Dec) under its title (a party: under that player's title).
run locked_note "--state match_bahis_locked" "expect match,wait 3,expect_bahis_text notelock:Seçimin: Şule · 6 puan,expect_bahis_text Kumarbaz puanın: 0,expect_no_bahis_text Kim kazanır?,expect_no_bahis_text Başka birini seçersen,expect_no_bahis_text Başkasına,expect_no_bahis_text Seçmek üzere"
run locked_no_direct_pick "--state match_bahis_locked" "expect match,wait 3,clock 1.0,wait 2,ds 0 right 3,wait 2,ds 0 a 3,wait 2,expect_no_action place_bet,expect_pickcursor none"
run locked_no_click "--state match_bahis_locked" "expect match,wait 3,tap 200 276,wait 3,tap 200 184,wait 3,expect_no_action place_bet"
run late_result "--state match_bahis_result_late" "expect match,wait 3,expect_bahis_text Kumarbaz: +0 puan,expect_bahis_text Son 5 saniyede verildi · 0 puan,expect_bahis_text bahislate:0:1,expect_bahis_text Seçtiğin oyuncu kazandı: Şule,expect_no_bahis_text Kumarbaz: +2 puan"
run late_result_total "--state match_bahis_result_late" "expect match,wait 3,expect_bahis_text Kumarbaz puanın: 0"
nrun narrow_locked "--state match_bahis_locked" "expect match,wait 3,expect_bahis_text notelock:Seçimin: Şule · 6 puan"
nrun narrow_late "--state match_bahis_result_late" "expect match,wait 3,expect_bahis_text Kumarbaz: +0 puan,expect_bahis_text Son 5 saniyede verildi · 0 puan,expect_bahis_text bahislate:0:1"
# an in-time pick that scored has no late line; the phone layouts (landscape, portrait) and a party with late picks carry the line too
run hit_no_late_line "--state match_bahis_result_hit" "expect match,wait 3,expect_bahis_text Kumarbaz: +6 puan,expect_no_bahis_text Son 5 saniyede,expect_no_bahis_text bahislate:"
prun() {   # NAME SIZE PLATFORM STATE SCRIPT
  local name=$1 size=$2 plat=$3 st=$4 script=$5 out
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet --state "$st" --size "$size" --platform "$plat" --pads 0 --pad "$script" 2>&1); then
    echo "check_bahis: FAIL $name: $(echo "$out" | tail -2 | tr '\n' ' ')" >&2
    fail=1
  fi
}
prun phone_late_land 800x360 android match_bahis_result_late "expect match,wait 3,expect_bahis_text Kumarbaz: +0 puan,expect_bahis_text Son 5 saniyede verildi · 0 puan,expect_bahis_text bahislate:0:1"
prun phone_late_port 800x1280 android match_bahis_result_late "expect match,wait 3,expect_bahis_text Kumarbaz: +0 puan,expect_bahis_text Son 5 saniyede verildi · 0 puan,expect_bahis_text bahislate:0:1"
party="--state match_bahis_result_late_party"
run party_late "$party" "expect match,wait 3,expect_bahis_text Ayşe: Kumarbaz +4 puan,expect_bahis_text Mert: Kumarbaz +0 puan,expect_bahis_text Gökçe: tahmini tutmadı,expect_bahis_text bahislate:1:1,expect_bahis_text bahislate:3:0,expect_no_bahis_text bahislate:0:,expect_bahis_text Son 5 saniyede verildi · 0 puan"
nrun narrow_party_late "$party" "expect match,wait 3,expect_bahis_text Mert: Kumarbaz +0 puan,expect_bahis_text bahislate:1:1,expect_bahis_text bahislate:3:0,expect_bahis_text Son 5 saniyede verildi · 0 puan"
prun phone_party_late 800x360 android match_bahis_result_late_party "expect match,wait 3,expect_bahis_text bahislate:1:1,expect_bahis_text bahislate:3:0,expect_bahis_text Son 5 saniyede verildi · 0 puan"

if [ "$fail" -ne 0 ]; then exit 1; fi
echo "check_bahis: OK (79 cases)"
