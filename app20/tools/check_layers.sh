#!/usr/bin/env bash
# check_layers.sh -- the include rules of app20 (docs/U3_PLAN.md 2, app20/README.md "Layer rules").
# Fails (exit 1) when a layer includes something it must not. Run by CTest ("layers") and by the
# blt2_check_layers target; cloud tracks run it before pushing.
#
#   ui/       std, imgui core, ui/**                       NOT app/ session/ host/ SDL libnx emulator backends
#   app/      std, ui/ui_input.h, session/session_api.h, app/**    NOT other ui/ session/ host/ SDL imgui libnx emulator
#   session/session_api.h   std, ui/ui_input.h             NOT SDL (SDL_Event is forward-declared) imgui libnx emulator
#   present/  [v3-upscale] std, SDL, ui/ui_input.h, session/gl_api.h + gl_consts.h, present/**   NOT app/ host/ imgui
#             libnx emulator (the display filters: GL passes over finished frames, no path to emulated state)
#   voice/    std, opus.h, speex/*.h, voice/**, app/net_sock.h   NOT ui/ session/ host/ SDL imgui libnx emulator  [v3-voice]
#   host/ session/*  may include anything (track A), tests/ may include anything.
set -u
cd "$(dirname "$0")/.."
fail=0

report() { echo "LAYER VIOLATION  $1"; fail=1; }

# $1 label, $2 files (newline separated), $3 forbidden extended regex on the include target
scan() {
  local label=$1 files=$2 forbid=$3
  [ -z "$files" ] && return 0
  while IFS= read -r f; do
    [ -f "$f" ] || continue
    while IFS= read -r line; do
      [ -z "$line" ] && continue
      report "$label: $f: $line"
    done < <(grep -nE "^[[:space:]]*#[[:space:]]*include[[:space:]]*[<\"]($forbid)" "$f" 2>/dev/null || true)
  done <<< "$files"
}

NATIVE='SDL|SDL2/|switch\.h|switch/|libnx|nds_|NDS\.h|melonDS|Platform\.h|wm_hle|wm_net|wm_ds_hle|backends/|imgui_impl_'

ui_files=$(find ui -type f \( -name '*.h' -o -name '*.cpp' \) | sort)
scan "ui" "$ui_files" "app/|session/|host/|$NATIVE"

# ui_input.h is the shared seam: standard library only
for f in ui/ui_input.h; do
  if grep -nE '^[[:space:]]*#[[:space:]]*include[[:space:]]*"' "$f" >/dev/null 2>&1; then report "ui_input.h: $f includes a project header"; fi
done

app_files=$(find app -type f \( -name '*.h' -o -name '*.cpp' \) | sort)
scan "app" "$app_files" "host/|imgui|$NATIVE"
# app may include ui/ui_input.h only from ui/, and session/session_api.h only from session/
while IFS= read -r f; do
  [ -z "$f" ] && continue
  while IFS= read -r line; do
    case "$line" in
      *'"ui/ui_input.h"'*|*'"session/session_api.h"'*) ;;
      *) report "app: $f: $line (only ui/ui_input.h and session/session_api.h may be included from app/)" ;;
    esac
  done < <(grep -nE '^[[:space:]]*#[[:space:]]*include[[:space:]]*"(ui|session)/' "$f" 2>/dev/null || true)
done <<< "$app_files"

scan "session_api.h" "session/session_api.h" "app/|host/|imgui|$NATIVE"
while IFS= read -r line; do
  [ -z "$line" ] && continue
  case "$line" in *'"ui/ui_input.h"'*) ;; *) report "session_api.h: $line (only ui/ui_input.h)" ;; esac
done < <(grep -nE '^[[:space:]]*#[[:space:]]*include[[:space:]]*"' session/session_api.h 2>/dev/null || true)

# [v3-upscale] present/: the display filters
present_files=$(find present -type f \( -name '*.h' -o -name '*.cpp' \) 2>/dev/null | sort)
scan "present" "$present_files" "app/|host/|imgui|switch\.h|switch/|libnx|nds_|NDS\.h|melonDS|Platform\.h|wm_hle|wm_net|wm_ds_hle|backends/"
while IFS= read -r f; do
  [ -z "$f" ] && continue
  while IFS= read -r line; do
    case "$line" in
      *'"ui/ui_input.h"'*|*'"session/gl_api.h"'*|*'"session/gl_consts.h"'*) ;;
      *) report "present: $f: $line (only ui/ui_input.h, session/gl_api.h and session/gl_consts.h)" ;;
    esac
  done < <(grep -nE '^[[:space:]]*#[[:space:]]*include[[:space:]]*"(ui|session)/' "$f" 2>/dev/null || true)
done <<< "$present_files"

# [v3-voice] voice/: the engine knows nothing of SDL, the UI, the session or the host; of app/ only the socket layer
voice_files=$(find voice -type f \( -name '*.h' -o -name '*.cpp' \) 2>/dev/null | sort)
scan "voice" "$voice_files" "ui/|session/|host/|imgui|$NATIVE"
while IFS= read -r f; do
  [ -z "$f" ] && continue
  while IFS= read -r line; do
    case "$line" in *'"app/net_sock.h"'*) ;; *) report "voice: $f: $line (only app/net_sock.h from app/)" ;; esac
  done < <(grep -nE '^[[:space:]]*#[[:space:]]*include[[:space:]]*"app/' "$f" 2>/dev/null || true)
done <<< "$voice_files"
# app/ never includes voice/ (the host drives the engine)
scan "app (voice)" "$app_files" "voice/"

if [ "$fail" -ne 0 ]; then echo "check_layers: FAILED"; exit 1; fi
echo "check_layers: OK ($(echo "$ui_files" | wc -l | tr -d ' ') ui files, $(echo "$app_files" | wc -l | tr -d ' ') app files, $(echo "$present_files" | wc -l | tr -d ' ') present files, $(echo "$voice_files" | wc -l | tr -d ' ') voice files)"
