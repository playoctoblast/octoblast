// ps4/src/ps4_desk_port.h -- 3.5 PS4-10: the automation port of the PS4 program's Mac desk twin (host desk check build only).
//
// The room gates (tools/hostmig_gate.py, app20/tools/u3_gates.py, ps4/tools/ps4_room_gate.py) drive every station through the
// app's automation port (BLT2_APP_DEBUG_PORT: 127.0.0.1 TCP, one request line, one JSON reply line; app20/host/desktop/
// debug_port.h) and the game through the session's runner debug port (BLT2_RUNNER_DEBUG_PORT, already in the shared session).
// The desktop host answers the first in host_loop.cpp; this file answers the subset those gates use, from the PS4 main program's
// own objects, so the desk twin of main_ps4.cpp can be a station in a room of real desktop apps:
//   ping | state | session | events [since] | action <ui action> [value] [text] | quit | anything else = an AppMachine verb
//   (host, join, ui lan, inet_host, ip_connect ..., the verbs of app_api.h section 7).
// `state` carries the fields the gates read: state, app (AppMachine::state_json), session, ram_valid, tags, own_slot, roster,
// toasts, problem, frame, window.fb, leave_guard, voice (PS4-11: the desktop's UiVoice block), menu_sfx (3.7 Y-PS4IZLE); the verb `voice [ptt on|off|auto]`
// (PS4-11) answers the engine's counters. The host's events: session_event, session_created, session_destroyed,
// session_failed (desktop names and detail fields), plus every AppMachine event.
// NOT in the console eboot: ps4_app.cmake compiles it only into the host desk check (PS4_HOST_CHECK), and main_ps4.cpp calls it
// only under !__ORBIS__. Nothing here changes what the program does for a player.
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "app/app_api.h"
#include "session/session_api.h"
#include "ui/ui_input.h"

namespace blt2::host {
class DebugPort;
}

namespace blt2::ps4desk {

struct Ctx {
    app::AppMachine* app = nullptr;
    const UiFrameInput* last_in = nullptr;
    session::EngineSession* session = nullptr;
    uint64_t frame = 0;
    int fb_w = 0, fb_h = 0;
    // [3.5 PS4-11] the `voice` verb: the voice host's command (SwitchVoiceHost::command: the engine's counters as JSON)
    std::function<std::string(const std::vector<std::string>&)> voice_cmd;
    // [3.5 PS4-ARAYUZ] the desk twin's fake pads: `vpad <pad 1..> <button> [frames]` presses a button of a virtual DualShock 4 (BLT2_PS4_HOST_VPADS=N);
    // [3.5 PS4-KOL] `vpad attach|detach|away|back <pad>`: switch a virtual pad on or off (SDL's added / removed events), or make it stop answering / answer
    // again (the console driver's "away"); the verb `party`: the session's own pad table (party_stats_json)
    // `focus` = the UI's focused item (ui::focus_name()), in `state` as "ui_focus"
    std::function<std::string(const std::vector<std::string>&)> vpad_cmd;
    std::string focus;
    // [3.7 Y-PS4IZLE] the menu sounds' counters (main_ps4.cpp sfx_json: enabled, set, gain, device, opens, policy, triggered, refused,
    // started), in `state` as "menu_sfx" (the desktop host's block of the same name); "" = null
    std::string menu_sfx_json;
};

class DeskPort {
public:
    // BLT2_APP_DEBUG_PORT set: a started port; else nullptr. `log` gets one line either way.
    static std::unique_ptr<DeskPort> from_env(std::string* log);
    ~DeskPort();
    void event(const std::string& name, const std::string& detail_json);
    // main thread, once per frame: the AppMachine's new events, then every waiting request. true = a `quit` came.
    bool serve(const Ctx& c);
    // the session_event line of the desktop host (kind, phase, reason, text)
    static std::string session_event_detail(const session::SessionEvent& ev);
    static std::string state_json(const Ctx& c);
    static std::string session_json(const session::EngineSession* s);

private:
    DeskPort() = default;
    std::string answer(const std::string& line, const Ctx& c, bool* quit);
    struct Ev {
        uint64_t seq;
        double t;
        std::string event, detail;
    };
    std::unique_ptr<host::DebugPort> port_;
    std::deque<Ev> events_;
    uint64_t seq_ = 0;
};

}  // namespace blt2::ps4desk
