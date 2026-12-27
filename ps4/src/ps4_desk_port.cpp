// ps4/src/ps4_desk_port.cpp -- see ps4_desk_port.h (3.5 PS4-10; host desk check build only).
#include "ps4_desk_port.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <vector>

#include "app/internal.h"   // auto_event_line / append_line (the BLT2_AUTO_STATUS format)
#include "app/json.h"
#include "host/desktop/debug_port.h"
#include "session/party.h"   // [3.5 PS4-KOL] party_stats_json (the local players' pads)

namespace blt2::ps4desk {

namespace {

using app::json::quote;

const char* phase_name(session::SessionPhase p) {
    switch (p) {
    case session::SessionPhase::Booting: return "booting";
    case session::SessionPhase::InGame: return "in_game";
    case session::SessionPhase::Ended: return "ended";
    case session::SessionPhase::Crashed: return "crashed";
    }
    return "?";
}

double wall_s() {
    return double(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count()) /
           1000.0;
}

std::vector<std::string> split_ws(const std::string& s) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
        const size_t b = i;
        while (i < s.size() && s[i] != ' ' && s[i] != '\t') ++i;
        if (i > b) out.push_back(s.substr(b, i - b));
    }
    return out;
}

// the text after the first n words (as host_loop.cpp rest_after)
std::string rest_after(const std::string& line, size_t n) {
    size_t i = 0;
    for (size_t w = 0; w < n; ++w) {
        while (i < line.size() && line[i] == ' ') ++i;
        while (i < line.size() && line[i] != ' ') ++i;
    }
    while (i < line.size() && line[i] == ' ') ++i;
    return line.substr(i);
}

std::optional<UiActionKind> action_by_name(const std::string& n) {
    for (int k = 0; k <= 0xFFFF; ++k) {
        const char* name = to_string(UiActionKind(k));
        if (name[0] == '?') break;
        if (n == name) return UiActionKind(k);
    }
    return std::nullopt;
}

}  // namespace

DeskPort::~DeskPort() {
    if (port_) port_->stop();
}

std::unique_ptr<DeskPort> DeskPort::from_env(std::string* log) {
    const char* v = std::getenv("BLT2_APP_DEBUG_PORT");
    const int port = v ? std::atoi(v) : 0;
    if (port <= 0 || port > 65535) {
        if (log) *log = "desk automation port: off (BLT2_APP_DEBUG_PORT not set)";
        return nullptr;
    }
    std::unique_ptr<DeskPort> d(new DeskPort());
    d->port_ = std::make_unique<host::DebugPort>();
    std::string err;
    if (!d->port_->start(port, &err)) {
        if (log) *log = "desk automation port " + std::to_string(port) + " did not start: " + err;
        return nullptr;
    }
    if (log) *log = "desk automation port 127.0.0.1:" + std::to_string(port) + " (PS4-10 room gates; host desk check only)";
    return d;
}

void DeskPort::event(const std::string& name, const std::string& detail_json) {
    events_.push_back(Ev{++seq_, wall_s(), name, detail_json.empty() ? "{}" : detail_json});
    if (events_.size() > 4000) events_.pop_front();
    const char* st = std::getenv("BLT2_AUTO_STATUS");   // the host's events go to the status file too, as on the desktop
    if (st && *st) app::append_line(st, app::auto_event_line(app::AutoEvent{wall_s(), name, detail_json.empty() ? "{}" : detail_json}));
}

std::string DeskPort::session_event_detail(const session::SessionEvent& ev) {
    return "{\"kind\":" + std::to_string(int(ev.kind)) + ",\"phase\":" + quote(phase_name(ev.phase)) +
           ",\"reason\":" + std::to_string(ev.reason) + ",\"text\":" + quote(ev.text) + "}";
}

std::string DeskPort::session_json(const session::EngineSession* s) {
    if (!s) return "null";
    const session::SessionStats& st = s->stats();
    char b[512];
    std::snprintf(b, sizeof b,
                  "{\"phase\":\"%s\",\"frames\":%llu,\"fps\":%.2f,\"emu_ms\":%.3f,\"underruns\":%u,\"L\":%d,\"rtt_ms\":%d,"
                  "\"reject\":%d,\"relay\":%s,\"timer_ratio\":%.3f,\"emu_thread\":false}",
                  phase_name(s->phase()), (unsigned long long)st.frames, st.present_fps, st.emu_ms_avg, st.audio_underruns,
                  st.input_delay_L, st.own_rtt_ms, st.relay_reject_reason, quote(st.relay_state).c_str(), st.match_timer_ratio);
    return b;
}

std::string DeskPort::state_json(const Ctx& c) {
    static const UiFrameInput kEmpty{};
    const UiFrameInput& in = c.last_in ? *c.last_in : kEmpty;
    std::string tags = "[";
    if (in.match.ram.valid) {
        for (int s = 0; s < in.match.ram.n_players; ++s) {
            const UiRamSlot& r = in.match.ram.slot[size_t(s)];
            if (s) tags += ",";
            tags += "{\"slot\":" + std::to_string(s) + ",\"x\":" + std::to_string(r.x) + ",\"y\":" + std::to_string(r.y) +
                    ",\"cpu\":" + (r.kind == RamKind::Cpu ? "true" : "false") + ",\"dying\":" + (r.dying ? "true" : "false") +
                    ",\"visible\":" + (r.visible ? "true" : "false") + "}";
        }
    }
    tags += "]";
    std::string roster = "[";
    bool first = true;
    for (size_t seat = 0; seat < in.match.roster.size(); ++seat) {
        const UiMember& m = in.match.roster[seat];
        if (!m.present) continue;
        roster += std::string(first ? "" : ",") + "{\"slot\":" + std::to_string(m.slot) + ",\"name\":" + quote(m.name) +
                  ",\"conn\":" + std::to_string(int(m.conn)) + ",\"rtt\":" + std::to_string(m.rtt_ms) + ",\"owner\":" +
                  std::to_string(m.owner_slot) + ",\"seat\":" + std::to_string(seat) + ",\"aid\":" + std::to_string(m.aid) +
                  ",\"me\":" + (m.is_me ? "true" : "false") + ",\"slow\":" + std::to_string(m.slow) + ",\"left\":" +
                  (m.left ? "true" : "false") + "}";
        first = false;
    }
    roster += "]";
    std::string toasts = "[";
    for (size_t i = 0; i < in.toasts.size(); ++i) toasts += (i ? "," : "") + quote(in.toasts[i].text.tr);
    toasts += "]";
    const UiLeaveGuard& lg = in.match.leave_guard;
    const std::string guard = std::string("{\"screen\":") + (lg.screen ? "true" : "false") + ",\"asking\":" + (lg.asking ? "true" : "false") +
                              ",\"host\":" + (lg.host ? "true" : "false") + "}";
    // [3.5 PS4-11] what the UI gets of voice chat (UiVoice), the desktop's block (host_loop.cpp state): bitmaps by slot
    const UiVoice& vo = in.voice;
    int v_speak = 0, v_muted = 0, v_has = 0;
    for (int i = 0; i < kMaxPlayers; ++i) {
        v_speak |= vo.seats[size_t(i)].speaking ? (1 << i) : 0;
        v_muted |= vo.seats[size_t(i)].muted ? (1 << i) : 0;
        v_has |= vo.seats[size_t(i)].has_voice ? (1 << i) : 0;
    }
    const std::string voice =
        std::string("{\"available\":") + (vo.available ? "true" : "false") + ",\"enabled\":" + (vo.enabled ? "true" : "false") +
        ",\"link\":" + std::to_string(int(vo.link)) + ",\"in_room\":" + (vo.in_room ? "true" : "false") + ",\"talking\":" +
        (vo.talking ? "true" : "false") + ",\"mic_open\":" + (vo.mic_open ? "true" : "false") + ",\"speaking\":" + std::to_string(v_speak) +
        ",\"muted\":" + std::to_string(v_muted) + ",\"has_voice\":" + std::to_string(v_has) + ",\"always_on\":" +
        (vo.always_on ? "true" : "false") + ",\"volume\":" + std::to_string(vo.volume) + ",\"mic_kind\":" + std::to_string(int(vo.mic_kind)) +
        ",\"can_talk\":" + (vo.can_talk ? "true" : "false") + ",\"mic_failed\":" + (vo.mic_failed ? "true" : "false") +
        ",\"mic_silent\":" + (vo.mic_silent ? "true" : "false") + ",\"ptt_pad_label\":" + quote(vo.ptt_pad_label) + "}";
    // [3.5 PS4-KURULUMYOL] what Kurulum's rows show (UiSetup: the path texts the PS4 platform's display_path made)
    std::string setup_ui = std::string("{\"fixed\":") + (in.setup.fixed_paths ? "true" : "false") + ",\"rows\":[";
    for (size_t i = 0; i < in.setup.files.size(); ++i)
        setup_ui += std::string(i ? "," : "") + "{\"path\":" + quote(in.setup.files[i].path_display) + ",\"state\":" +
                    std::to_string(int(in.setup.files[i].state)) + "}";
    setup_ui += "]}";
    return std::string("{\"ok\":true,\"state\":") + quote(to_string(c.app->state())) + ",\"app\":" + c.app->state_json() +
           ",\"voice\":" + voice + ",\"setup_ui\":" + setup_ui + ",\"frame\":" + std::to_string(c.frame) + ",\"ui_focus\":" + quote(c.focus) + ",\"window\":{\"fb\":[" + std::to_string(c.fb_w) + "," + std::to_string(c.fb_h) +
           "]},\"session\":" + session_json(c.session) + ",\"ram_valid\":" + (in.match.ram.valid ? "true" : "false") + ",\"tags\":" + tags +
           ",\"own_slot\":" + std::to_string(in.match.ram.own_slot) + ",\"roster\":" + roster + ",\"toasts\":" + toasts +
           ",\"problem\":" + (in.problem ? quote(app::problem_code(in.problem->code)) : std::string("null")) +
           ",\"leave_guard\":" + guard + ",\"menu_sfx\":" + (c.menu_sfx_json.empty() ? std::string("null") : c.menu_sfx_json) +   // [3.7 Y-PS4IZLE]
           ",\"desk_twin\":\"ps4\"}";
}

std::string DeskPort::answer(const std::string& raw, const Ctx& c, bool* quit) {
    std::string line = raw;
    if (!line.empty() && line[0] == '{') {   // {"cmd":"state", "arg": ...} as the desktop port takes it
        app::json::Value v;
        if (!app::json::parse(line, v) || !v.is_object()) return "{\"ok\":false,\"error\":\"bad json\"}";
        const app::json::Value* cm = v.find("cmd");
        const app::json::Value* a = v.find("arg");
        line = cm ? cm->as_string() : std::string();
        if (a && a->is_string() && !a->as_string().empty()) line += " " + a->as_string();
        if (a && a->is_number()) line += " " + std::to_string(a->as_int());
    }
    const std::vector<std::string> w = split_ws(line);
    if (w.empty()) return "{\"ok\":false,\"error\":\"empty\"}";
    const std::string& verb = w[0];
    if (verb == "ping") return "{\"ok\":true}";
    if (verb == "state") return state_json(c);
    if (verb == "session") return std::string("{\"ok\":true,\"session\":") + session_json(c.session) + "}";
    if (verb == "events") {
        const uint64_t since = w.size() > 1 ? std::strtoull(w[1].c_str(), nullptr, 10) : 0;
        std::string out = "{\"ok\":true,\"events\":[";
        bool f = true;
        for (const auto& e : events_) {
            if (e.seq <= since) continue;
            out += std::string(f ? "" : ",") + "{\"seq\":" + std::to_string(e.seq) + ",\"t\":" + std::to_string(e.t) + ",\"event\":" +
                   quote(e.event) + ",\"detail\":" + e.detail + "}";
            f = false;
        }
        return out + "],\"next\":" + std::to_string(seq_) + "}";
    }
    if (verb == "quit") {
        *quit = true;
        return "{\"ok\":true}";
    }
    if (verb == "action" && w.size() > 1) {
        const auto k = action_by_name(w[1]);
        if (!k) return "{\"ok\":false,\"error\":\"unknown action\"}";
        UiAction a = make_action(*k);
        if (w.size() > 2) {
            char* end = nullptr;
            const long v = std::strtol(w[2].c_str(), &end, 10);
            if (end != nullptr && *end == '\0') {
                a.value = int(v);
                if (w.size() > 3) a.text = rest_after(line, 3);
            } else {
                a.text = rest_after(line, 2);
            }
        }
        if (*k == UiActionKind::JoinRoom && w.size() > 3) {   // action join_room <room_id> <server>
            a.text = w[2];
            a.text2 = w[3];
            a.value = 0;
        }
        c.app->apply(a);
        return "{\"ok\":true}";
    }
    // the desktop host's own verbs that have no meaning here
    // [3.5 PS4-11] the engine's counters (frames_sent / frames_played ...), `voice ptt on|off|auto`; the other `voice ...` verbs
    // (mute, on, off, volume) are AppMachine verbs, as on the desktop (host_loop.cpp)
    if (verb == "voice" && (w.size() == 1 || w[1] == "ptt" || w[1] == "status")) {
        return c.voice_cmd ? c.voice_cmd(w) : std::string("{\"ok\":false,\"error\":\"voice unavailable\"}");
    }
    if (verb == "vpad" && c.vpad_cmd) return c.vpad_cmd(w);   // [3.5 PS4-ARAYUZ]
    if (verb == "party") return std::string("{\"ok\":true,\"party\":") + party_stats_json() + "}";   // [3.5 PS4-KOL] pads, pad_of_player (the session's own table)
    if (verb == "shot" || verb == "vpad" || verb == "input" || verb == "window" || verb == "ui_size" ||
        verb == "filter" || verb == "touch" || verb == "items" || verb == "stub") {
        return "{\"ok\":false,\"error\":\"not on the PS4 desk twin\"}";
    }
    c.app->post_command(line);   // an AppMachine verb (host, join, ui lan, inet_host, ip_connect, ...)
    return "{\"ok\":true,\"queued\":true}";
}

bool DeskPort::serve(const Ctx& c) {
    if (!c.app) return false;
    for (auto& e : c.app->take_events()) {   // already written to BLT2_AUTO_STATUS by the app
        events_.push_back(Ev{++seq_, e.t, e.event, e.detail_json.empty() ? "{}" : e.detail_json});
        if (events_.size() > 4000) events_.pop_front();
    }
    bool quit = false;
    for (auto& r : port_->take()) r->answer(answer(r->line, c, &quit));
    return quit;
}

}  // namespace blt2::ps4desk
