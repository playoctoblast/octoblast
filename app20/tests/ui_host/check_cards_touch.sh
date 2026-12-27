#!/usr/bin/env bash
# check_cards_touch.sh UI_HOST -- [AND-FIX1] AND-QUIT: every card and overlay that can stand above a match or above the Tab menu answers a
# finger on the phone and the tablet, in all four match layouts (A phone portrait 360x800 and 412x915, B tablet portrait 800x1280, C phone
# landscape 800x360 and 915x412, D tablet landscape 1280x800), with and without a pad, and Android's Back key (Esc in the UI) closes it.
# Run by check_states.sh (CTest "ui_host_states"; a script, not CTest entries, so app20/CMakeLists.txt, an identity input, stays byte-identical).
#
# The 17 Nov report (Redmi A5, single player, portrait): Menu > "Uygulamayı kapat" opened the card "Uygulama kapatılsın mı?" whose buttons
# did not react to touch. Cause: the phone's Tab menu rows scroll in an ImGui child window, and the card was drawn into the PARENT window
# after it: ImGui gives the hover to the topmost window under the finger, a child lies over its parent's items, so the card's buttons over
# the rows' rectangle were never hovered (a pad's A worked, it does not need the hover). Fixed by drawing the card in a later child layer
# (ui/screens/common.cpp card_layer). These cases FAIL on the phone sizes without that fix (the tablets and the desktop never scrolled).
#
#   tap_item NAME   a finger on the centre of the item NAME of the last frame (ui_host pad script); "esc" = Android's Back key.
# Cards covered (state fixtures; kinds: single player, Party, room host / client):
#   quit card over the Tab menu      quit_confirm_single, quit_confirm_party_en, quit_confirm_room_client, quit_confirm_room_host
#   quit card over Ayarlar (from Tab) settings_quit_from_menu
#   leave-the-room card over a match  match_leave_guard, match_leave_guard_host
#   the Tab menu itself              match_menu (room), match_party_menu (Party): rows, then the quit path through the rows and back
#   an error (Sorun) card            home_problem; the rehome overlay of a room (room_rehome) keeps its Odadan cik button reachable
set -euo pipefail
host=${1:?usage: check_cards_touch.sh path/to/ui_host}
plat=${MUI_PLATFORM:-android}   # [IOS-OS] MUI_PLATFORM=ios / MUI_SIZES run the same cards for the iOS kind
sizes=${MUI_SIZES:-360x800 412x915 800x1280 800x360 915x412 1280x800}
export SDL_VIDEODRIVER=dummy
fail=0
runs=0
# name | state size pads | pad script | regexps (newline separated) the output must each match ("-" = none)
run() {
  local name=$1 st=$2 sz=$3 pads=$4 script=$5 want=$6 out
  runs=$((runs + 1))
  if ! out=$("$host" --headless --quiet --platform "$plat" --pads "$pads" --state "$st" --size "$sz" --pad "$script" 2>&1); then
    echo "check_cards_touch: FAIL $name ($st $sz pads $pads): $(echo "$out" | tail -2 | tr '\n' ' ')" >&2
    fail=1
    return
  fi
  if [ "$want" != "-" ]; then
    local pat
    while IFS= read -r pat; do
      if ! grep -Eq "$pat" <<< "$out"; then   # a here-string, not a pipe: under pipefail an early-exiting grep -q can fail the whole pipeline (seen under load)
        echo "check_cards_touch: FAIL $name ($st $sz pads $pads): output lacks /$pat/: $(echo "$out" | tail -3 | tr '\n' ' ')" >&2
        fail=1
      fi
    done <<< "$want"
  fi
}

for sz in $sizes; do
  for pads in 0 1; do
    if [ "$plat" = ios ]; then   # [3.7 Q-IOS3] the quit card never opens on iOS: asked for, the screen under it stays and answers
      for st in quit_confirm_single quit_confirm_party_en quit_confirm_room_client quit_confirm_room_host; do
        run no_quit_card "$st" "$sz" "$pads" "wait 4,tap_item m_resume,wait 4,expect_action menu_close,expect_no_action quit" -
      done
      run no_quit_card settings_quit_from_menu "$sz" "$pads" "wait 4,tap_item back,wait 4,expect_no_action quit" -
    else
    # the quit card over the Tab menu (the phone's rows scroll under it)
    for st in quit_confirm_single quit_confirm_party_en quit_confirm_room_client quit_confirm_room_host; do
      run vazgec "$st" "$sz" "$pads" "wait 4,tap_item cancel,wait 4,expect_no_action quit,expect_no_action menu_close" 'closed by vazgec'
      run kapat "$st" "$sz" "$pads" "wait 4,tap_item quit,wait 4,expect_action quit" 'closed by kapat'
      run back "$st" "$sz" "$pads" "wait 4,esc,wait 4,expect_no_action quit,expect_no_action menu_close" 'closed by back'
      # a finger on the dim space of the card changes nothing (neither the card nor the rows under it), and the card still answers
      run dim "$st" "$sz" "$pads" "wait 4,tap 4 4,wait 3,expect_no_action quit,expect_no_action menu_close,expect_no_action leave_room,tap_item cancel,wait 4" 'closed by vazgec'
    done
    # the quit card over Ayarlar opened from the Tab menu
    run settings_vazgec settings_quit_from_menu "$sz" "$pads" "wait 4,tap_item cancel,wait 4,expect_no_action quit" 'closed by vazgec'
    run settings_kapat settings_quit_from_menu "$sz" "$pads" "wait 4,tap_item quit,wait 4,expect_action quit" 'closed by kapat'
    run settings_back settings_quit_from_menu "$sz" "$pads" "wait 4,esc,wait 4,expect_no_action quit" 'closed by back'
    fi
    # the leave-the-room card over the game's waiting screen
    for st in match_leave_guard match_leave_guard_host; do
      run guard_no "$st" "$sz" "$pads" "wait 6,tap_item no,wait 4,expect_action leave_guard_answer=0" -
      run guard_yes "$st" "$sz" "$pads" "wait 6,tap_item yes,wait 4,expect_action leave_guard_answer=1" -
      run guard_back "$st" "$sz" "$pads" "wait 6,esc,wait 4,expect_action leave_guard_answer=0" -
    done
    # the Tab menu: rows that are on the screen (a short phone panel scrolls the rest), the quit path through the rows, Back closes the menu
    for st in match_menu match_party_menu; do
      run menu_resume "$st" "$sz" "$pads" "wait 4,tap_item m_resume,wait 4,expect_action menu_close" -
      run menu_tags "$st" "$sz" "$pads" "wait 4,tap_item m_tags,wait 4,expect_action set_name_tags" -
      run menu_fps "$st" "$sz" "$pads" "wait 4,tap_item m_fps,wait 4,expect_action set_fps_counter" -
      run menu_back "$st" "$sz" "$pads" "wait 4,esc,wait 4,expect_action menu_close" -
      if [ "$plat" = ios ]; then   # [3.7 Q-IOS3] an iOS app never quits itself: no such row in either menu; the last row is "Oyundan çık" / "Odadan çık"
        last=m_leave
        if "$host" --headless --quiet --platform ios --pads "$pads" --state "$st" --size "$sz" --pad "wait 4,wheel m_resume -8,wait 3,tap_item m_quit" >/dev/null 2>&1; then
          echo "check_cards_touch: FAIL menu_no_quit ($st $sz pads $pads): the menu has m_quit" >&2
          fail=1
        fi
        runs=$((runs + 1))
        run menu_leave_path "$st" "$sz" "$pads" "wait 4,wheel m_resume -8,wait 3,wheel m_leave 8,wait 3,tap_item m_resume,wait 4,expect_action menu_close,expect_no_action quit" -
      else
        last=m_quit
      # Uygulamayı kapat -> the card opens -> Vazgeç closes it -> the menu is still there and answers (Devam)
      run menu_quit_path "$st" "$sz" "$pads" "wait 4,wheel m_resume -8,wait 3,tap_item m_quit,wait 4,tap_item cancel,wait 4,expect_no_action quit,wheel m_quit 8,wait 3,tap_item m_resume,wait 4,expect_action menu_close" \
          'quitcard\] open #1 cursor=[01] focus=[012]
closed by vazgec'
      fi
      # [DPAD-1] AND-FIX1-LAND: a finger drags the rows (the phone has no wheel): the last rows come up and answer a tap; the drag starts on a
      # row and presses nothing; a movement of 4 px is still a tap
      if [ "$plat" != ios ]; then
      run menu_drag_quit "$st" "$sz" "$pads" "wait 4,drag_item m_resume 0 -400,wait 4,expect_no_action menu_close,tap_item m_quit,wait 4,tap_item cancel,wait 4,expect_no_action quit" \
          'closed by vazgec'
      else
        run menu_drag_leave "$st" "$sz" "$pads" "wait 4,drag_item m_resume 0 -400,wait 4,expect_no_action menu_close,tap_item m_leave,wait 4,expect_no_action quit" -
      fi
      run menu_drag_back "$st" "$sz" "$pads" "wait 4,drag_item m_resume 0 -400,wait 3,drag_item $last 0 400,wait 4,expect_no_action menu_close,tap_item m_resume,wait 4,expect_action menu_close" -
      run menu_small_move_taps "$st" "$sz" "$pads" "wait 4,drag_item m_fps 0 -4,wait 4,expect_action set_fps_counter" -
      # [3.7 Y-OYUNFILTRE] scrolled first: at 800x360 the "Ses" row starts below the fold since the filter row came
      # a finger that went down on the "Ses" row's volume bar scrolls the rows when it moves up / down (the volume stays), and moves the volume when it moves sideways
      run menu_vdrag_keeps_volume "$st" "$sz" "$pads" "wait 4,drag_item m_fps 0 -80,wait 6,drag_item m_sound 0 -120,wait 4,expect_no_action set_volume,expect_no_action set_sound" -
      run menu_hdrag_sets_volume "$st" "$sz" "$pads" "wait 4,drag_item m_fps 0 -80,wait 6,drag_item m_sound 60 0,wait 4,expect_action set_volume" -
    done
    # [AND-10] the phone's microphone permission card (denied: ask again / not now; denied for good: settings / ok), a finger and Back
    run mic_ask voice_mic_card_denied "$sz" "$pads" "wait 4,tap_item main,wait 4" 'mic card \(1\) closed by ask-again'
    run mic_notnow voice_mic_card_denied "$sz" "$pads" "wait 4,tap_item other,wait 4" 'mic card \(1\) closed by not-now'
    run mic_back voice_mic_card_denied "$sz" "$pads" "wait 4,esc,wait 4" 'mic card \(1\) closed by back'
    run mic_settings voice_mic_card_forever "$sz" "$pads" "wait 4,tap_item main,wait 4" 'mic card \(2\) closed by settings'
    run mic_ok voice_mic_card_forever "$sz" "$pads" "wait 4,tap_item other,wait 4" 'mic card \(2\) closed by ok'
    # [METIN-35] the owner-approved texts (1 Dec 2026): no "Diğerlerini yine duyarsın" / "still hear the others" sentence, the new asks
    run mic_text1 voice_mic_card_denied "$sz" "$pads" "wait 4,expect_drawn_text mikrofonu,expect_no_drawn_text Diğerlerini,expect_no_drawn_text duyarsın,tap_item other,wait 4" 'mic card \(1\) closed by not-now'
    run mic_text2 voice_mic_card_forever "$sz" "$pads" "wait 4,expect_drawn_text sormuyor,expect_no_drawn_text Diğerlerini,expect_no_drawn_text duyarsın,tap_item other,wait 4" 'mic card \(2\) closed by ok'
    run mic_text1_en voice_mic_card_denied_en "$sz" "$pads" "wait 4,expect_drawn_text microphone.,expect_no_drawn_text hear,tap_item other,wait 4" 'mic card \(1\) closed by not-now'
    run mic_text2_en voice_mic_card_forever_en "$sz" "$pads" "wait 4,expect_drawn_text asks,expect_no_drawn_text hear,tap_item other,wait 4" 'mic card \(2\) closed by ok'
    # an error card over Ana ekran: Kapat answers
    run problem_close home_problem "$sz" "$pads" "wait 4,tap_item close,wait 4,expect_action problem_dismiss" -
  done
  # the rehome overlay of a room leaves the room button usable
  run rehome_leave room_rehome "$sz" 0 "wait 4,tap_item leave_room,wait 4,expect_action leave_room" -
done

if [ "$fail" -ne 0 ]; then exit 1; fi
echo "check_cards_touch: OK ($runs cases)"
