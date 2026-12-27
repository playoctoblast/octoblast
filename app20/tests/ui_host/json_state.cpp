// app20/tests/ui_host/json_state.cpp -- a small JSON reader and the UiFrameInput field table (owner: track B).
#include "ui/net_activity.h"
#include "json_state.h"

#include <algorithm>   // std::clamp (libstdc++ does not pull it in through the others)
#include <cstdlib>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <sstream>
#include <vector>

#include "fixtures.h"
#include "ui/voice_perm.h"   // [AND-10] voice_perm_card
#include "app/strings.h"   // [GEC-1] the room row's approved "Katıl" texts (header-only)
#include "host/switch/ldn/ldn_cards.h"   // [v3.1 LDN-7] the Switch's Kablosuz cards, the same texts (ldn_cards_ui_host.cpp)

namespace blt2::tools {

namespace {

// ───────────────────────────── JSON ─────────────────────────────

struct J {
  enum T { Null, Bool, Num, Str, Arr, Obj } t = Null;
  bool b = false;
  double n = 0;
  std::string s;
  std::vector<J> a;
  std::vector<std::pair<std::string, J>> o;  // keeps file order
};

struct Parser {
  const std::string& src;
  size_t i = 0;
  std::string err;
  explicit Parser(const std::string& s) : src(s) {}

  void ws() {
    while (i < src.size()) {
      const char c = src[i];
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
        ++i;
      } else if (c == '/' && i + 1 < src.size() && src[i + 1] == '/') {  // // comments are allowed in state files
        while (i < src.size() && src[i] != '\n') ++i;
      } else {
        break;
      }
    }
  }
  bool fail(const std::string& m) {
    if (err.empty()) {
      size_t line = 1;
      for (size_t k = 0; k < i && k < src.size(); ++k) line += src[k] == '\n';
      err = m + " at line " + std::to_string(line);
    }
    return false;
  }
  bool str(std::string& out) {
    if (src[i] != '"') return fail("string expected");
    ++i;
    while (i < src.size() && src[i] != '"') {
      char c = src[i++];
      if (c == '\\' && i < src.size()) {
        const char e = src[i++];
        switch (e) {
          case 'n': out += '\n'; break;
          case 't': out += '\t'; break;
          case 'u': {
            if (i + 4 > src.size()) return fail("bad \\u");
            const unsigned cp = unsigned(std::strtoul(src.substr(i, 4).c_str(), nullptr, 16));
            i += 4;
            if (cp < 0x80) out += char(cp);
            else if (cp < 0x800) out += char(0xC0 | (cp >> 6)), out += char(0x80 | (cp & 0x3F));
            else out += char(0xE0 | (cp >> 12)), out += char(0x80 | ((cp >> 6) & 0x3F)), out += char(0x80 | (cp & 0x3F));
            break;
          }
          default: out += e;
        }
      } else {
        out += c;
      }
    }
    if (i >= src.size()) return fail("unterminated string");
    ++i;
    return true;
  }
  bool value(J& v) {
    ws();
    if (i >= src.size()) return fail("value expected");
    const char c = src[i];
    if (c == '{') {
      v.t = J::Obj;
      ++i;
      ws();
      if (src[i] == '}') return ++i, true;
      for (;;) {
        ws();
        std::string k;
        if (!str(k)) return false;
        ws();
        if (src[i] != ':') return fail("':' expected");
        ++i;
        J e;
        if (!value(e)) return false;
        v.o.emplace_back(std::move(k), std::move(e));
        ws();
        if (src[i] == ',') {
          ++i;
          continue;
        }
        if (src[i] == '}') return ++i, true;
        return fail("',' or '}' expected");
      }
    }
    if (c == '[') {
      v.t = J::Arr;
      ++i;
      ws();
      if (src[i] == ']') return ++i, true;
      for (;;) {
        J e;
        if (!value(e)) return false;
        v.a.push_back(std::move(e));
        ws();
        if (src[i] == ',') {
          ++i;
          continue;
        }
        if (src[i] == ']') return ++i, true;
        return fail("',' or ']' expected");
      }
    }
    if (c == '"') {
      v.t = J::Str;
      return str(v.s);
    }
    if (src.compare(i, 4, "true") == 0) return v.t = J::Bool, v.b = true, i += 4, true;
    if (src.compare(i, 5, "false") == 0) return v.t = J::Bool, v.b = false, i += 5, true;
    if (src.compare(i, 4, "null") == 0) return v.t = J::Null, i += 4, true;
    char* end = nullptr;
    v.n = std::strtod(src.c_str() + i, &end);
    if (end == src.c_str() + i) return fail("value expected");
    v.t = J::Num;
    i = size_t(end - src.c_str());
    return true;
  }
};

// ───────────────────────────── field table ─────────────────────────────

using Idx = std::vector<int>;
using Setter = std::function<void(UiFrameInput&, const Idx&, const J&)>;
using Clearer = std::function<void(UiFrameInput&, const Idx&)>;

struct BadValue {
  std::string what;
};

bool jb(const J& v) {
  if (v.t != J::Bool) throw BadValue{"bool expected"};
  return v.b;
}
double jn(const J& v) {
  if (v.t != J::Num) throw BadValue{"number expected"};
  return v.n;
}
int ji(const J& v) { return int(jn(v)); }
std::string js(const J& v) {
  if (v.t != J::Str) throw BadValue{"string expected"};
  return v.s;
}
UiText jt(const J& v) {
  if (v.t == J::Str) return UiText::same(v.s);
  if (v.t == J::Arr && v.a.size() == 2) return UiText(js(v.a[0]), js(v.a[1]));
  throw BadValue{"text expected: \"same\" or [tr, en]"};
}
template <class E>
E je(const J& v, const std::map<std::string, E>& names) {
  const auto it = names.find(js(v));
  if (it == names.end()) throw BadValue{"unknown name '" + v.s + "'"};
  return it->second;
}
template <class V>
auto& at(V& v, int i) {
  if constexpr (std::is_same_v<V, std::vector<typename V::value_type>>) {
    if (int(v.size()) <= i) v.resize(size_t(i) + 1);
  } else {
    if (i < 0 || i >= int(v.size())) throw BadValue{"index out of range"};
  }
  return v[size_t(i)];
}

const std::map<std::string, AppState> kStates = {
    {"home", AppState::Home},       {"party", AppState::Party},     {"lan", AppState::Lan},           {"internet", AppState::Internet},
    {"settings", AppState::Settings}, {"advanced", AppState::Advanced}, {"controls", AppState::Controls}, {"room", AppState::Room},
    {"booting", AppState::Booting}, {"match", AppState::Match},     {"match_menu", AppState::MatchMenu},
    {"replays", AppState::Replays},   // [v22-replay]
    {"setup", AppState::Setup},       // [v3-pub]
    {"voice", AppState::Voice},       // [v3-voice]
    {"events", AppState::Events},     // [3.5 EVT-UI]
    {"leaders", AppState::Leaders},   // [3.7 W-LIDER]
    {"servers", AppState::Servers},   // [3.7 X-MASTER]
    {"own_key", AppState::OwnKey}};   // [3.7 Z-ANAHTAR]
const std::map<std::string, SetupFileState> kSetupFile = {{"missing", SetupFileState::Missing}, {"ok", SetupFileState::Ok},
                                                          {"wrong", SetupFileState::Wrong}};   // [v3-pub]
const std::map<std::string, Lang> kLang = {{"tr", Lang::Tr}, {"en", Lang::En}};
const std::map<std::string, DisplayFilter> kFilter = {{"standard", DisplayFilter::Standard}, {"xbrz", DisplayFilter::Xbrz},
                                                      {"crt", DisplayFilter::Crt}, {"hqx", DisplayFilter::Hqx}};   // [v3-upscale]
const std::map<std::string, InputDevice> kDev = {{"keyboard", InputDevice::Keyboard}, {"mouse", InputDevice::Mouse}, {"pad", InputDevice::Pad}, {"touch", InputDevice::Touch}};
const std::map<std::string, FullscreenMode> kFull = {{"off", FullscreenMode::Off}, {"borderless", FullscreenMode::Borderless}, {"exclusive", FullscreenMode::Exclusive}};
const std::map<std::string, RoomMode> kMode = {{"lan", RoomMode::Lan}, {"internet", RoomMode::Internet}};
const std::map<std::string, MemberConn> kConn = {{"lobby", MemberConn::Lobby}, {"connected", MemberConn::Connected}, {"slow", MemberConn::Slow}, {"gone", MemberConn::Gone}};
const std::map<std::string, MemberKind> kKind = {{"human", MemberKind::Human}, {"bot", MemberKind::Bot}};
const std::map<std::string, InputKind> kInput = {{"unknown", InputKind::Unknown}, {"keyboard", InputKind::Keyboard}, {"pad", InputKind::Pad}};
const std::map<std::string, RoomPhase> kPhase = {{"lobby", RoomPhase::Lobby}, {"starting", RoomPhase::Starting}, {"in_match", RoomPhase::InMatch}};
const std::map<std::string, UiRoom::NoticeKind> kNotice = {{"none", UiRoom::NoticeKind::None},
                                                           {"owner_changed", UiRoom::NoticeKind::OwnerChanged},
                                                           {"match_over_host_left", UiRoom::NoticeKind::MatchOverHostLeft},
                                                           {"match_dropped", UiRoom::NoticeKind::MatchDropped}};   // [v3 T2]
const std::map<std::string, Reach> kReach = {{"unknown", Reach::Unknown}, {"reachable", Reach::Reachable}, {"unreachable", Reach::Unreachable}};
const std::map<std::string, UiConnTest::State> kTest = {{"idle", UiConnTest::State::Idle}, {"running", UiConnTest::State::Running}, {"ok", UiConnTest::State::Ok}, {"failed", UiConnTest::State::Failed}};
const std::map<std::string, DeviceKind> kDevice = {{"none", DeviceKind::None}, {"keyboard", DeviceKind::Keyboard}, {"keyboard_and_pad", DeviceKind::KeyboardAndPad}, {"pad", DeviceKind::Pad}};
const std::map<std::string, Movement> kMove = {{"both", Movement::Both}, {"dpad", Movement::DPad}, {"lstick", Movement::LStick}};
const std::map<std::string, MatchKind> kMatch = {{"single", MatchKind::Single}, {"party", MatchKind::Party}, {"room", MatchKind::Room},
                                                 {"replay", MatchKind::Replay}};   // [v22-replay]
// [3.7 P-YEREL] "Sunucuya gönder"
const std::map<std::string, UiShareState> kShare = {{"none", UiShareState::None}, {"off", UiShareState::Off}, {"ready", UiShareState::Ready},
                                                    {"sending", UiShareState::Sending}, {"done", UiShareState::Done}, {"failed", UiShareState::Failed}};
const std::map<std::string, UiReplayCompat> kCompat = {{"ok", UiReplayCompat::Ok}, {"other_version", UiReplayCompat::OtherVersion},
                                                       {"other_bios", UiReplayCompat::OtherBios}, {"damaged", UiReplayCompat::Damaged}};
const std::map<std::string, UiEvtState> kEvtState = {{"idle", UiEvtState::Idle}, {"loading", UiEvtState::Loading}, {"ready", UiEvtState::Ready},
                                                     {"failed", UiEvtState::Failed}};   // [3.5 EVT-UI]
const std::map<std::string, UiServersState> kServersState = {{"idle", UiServersState::Idle}, {"loading", UiServersState::Loading},
                                                             {"ready", UiServersState::Ready}, {"failed", UiServersState::Failed}};   // [3.7 X-MASTER]
const std::map<std::string, UiStatsState> kStatsState = {{"idle", UiStatsState::Idle}, {"loading", UiStatsState::Loading}, {"ready", UiStatsState::Ready},
                                                        {"failed", UiStatsState::Failed}, {"off", UiStatsState::Off}};   // [3.7 W-LIDER]
const std::map<std::string, UiAnalysisState> kAnalysis = {{"none", UiAnalysisState::None}, {"running", UiAnalysisState::Running},
                                                       {"done", UiAnalysisState::Done}, {"failed", UiAnalysisState::Failed}};   // [3.7 P-ANALIZ]
const std::map<std::string, UiSrvState> kSrvState = {{"idle", UiSrvState::Idle}, {"loading", UiSrvState::Loading}, {"ready", UiSrvState::Ready},
                                                     {"unavailable", UiSrvState::Unavailable}, {"failed", UiSrvState::Failed}};   // [B5-2]
const std::map<std::string, UiExportState> kExport = {{"none", UiExportState::None}, {"running", UiExportState::Running},
                                                      {"done", UiExportState::Done}, {"failed", UiExportState::Failed}};   // [h265]
const std::map<std::string, RamKind> kRam = {{"unknown", RamKind::Unknown}, {"human", RamKind::Human}, {"cpu", RamKind::Cpu}};
const std::map<std::string, ProblemCode> kProblem = {
    {"local_network", ProblemCode::LocalNetwork}, {"firewall", ProblemCode::Firewall}, {"room_full", ProblemCode::RoomFull},
    {"room_in_game", ProblemCode::RoomInGame}, {"room_closed", ProblemCode::RoomClosed}, {"connection_lost", ProblemCode::ConnectionLost},
    {"host_unreachable", ProblemCode::HostUnreachable}, {"no_open_room", ProblemCode::NoOpenRoom}, {"old_version", ProblemCode::OldVersion},
    {"port_in_use", ProblemCode::PortInUse}, {"files_missing", ProblemCode::FilesMissing}, {"launch_failed", ProblemCode::LaunchFailed},
    {"server_full", ProblemCode::ServerFull}, {"internet_down", ProblemCode::InternetDown}, {"internet_not_ready", ProblemCode::InternetNotReady},
    {"build_mismatch", ProblemCode::BuildMismatch}, {"crashed", ProblemCode::Crashed}, {"other", ProblemCode::Other},
    {"bios_missing", ProblemCode::BiosMissing}, {"bios_invalid", ProblemCode::BiosInvalid},   // track D
    {"party_refused", ProblemCode::PartyRefused},   // [v22-party]
    {"room_code_wrong", ProblemCode::RoomCodeWrong}, {"room_code_throttled", ProblemCode::RoomCodeThrottled}, {"kicked", ProblemCode::Kicked},   // [3.5 SEC-8]
    {"kick_banned", ProblemCode::KickBanned},   // [3.5 ODA-AT]
    {"speed_gate", ProblemCode::SpeedGate}};   // [3.5 HIZ-KAPI]
const std::map<std::string, FixKind> kFix = {{"none", FixKind::None}, {"open_local_network_settings", FixKind::OpenLocalNetworkSettings}, {"open_firewall_settings", FixKind::OpenFirewallSettings},
                                             {"open_bios_folder", FixKind::OpenBiosFolder}};
const std::map<std::string, BiosStatus> kBios = {{"ready", BiosStatus::Ready}, {"missing", BiosStatus::Missing}, {"invalid", BiosStatus::Invalid}};   // track D
const std::map<std::string, OkMark> kOk = {{"none", OkMark::None}, {"waiting", OkMark::Waiting}, {"pressed", OkMark::Pressed}};   // task E
const std::map<std::string, VoiceLinkState> kVoiceLink = {{"off", VoiceLinkState::Off}, {"connecting", VoiceLinkState::Connecting},
                                                          {"live", VoiceLinkState::Live}, {"no_voice_server", VoiceLinkState::NoVoiceServer},
                                                          {"rejected", VoiceLinkState::Rejected}, {"failed", VoiceLinkState::Failed}};   // [v3-voice]
const std::map<std::string, ToastKind> kToast = {{"info", ToastKind::Info}, {"good", ToastKind::Good}, {"warn", ToastKind::Warn}, {"drop", ToastKind::Drop}};

struct Table {
  std::map<std::string, Setter> leaf;
  std::map<std::string, Clearer> arrays;  // "path[]" -> clear

  Table();
  void member(const std::string& p, std::function<UiMember&(UiFrameInput&, const Idx&)> m);
  void row(const std::string& p, std::function<UiRoomRow&(UiFrameInput&, const Idx&)> r);
};

SonanSimSpec g_sonan_sim;   // [3.6 D-SONAN] the "sonan_sim" key of the state being loaded

#define LEAF(path, ...) leaf[path] = [](UiFrameInput & in, const Idx & ix, const J & v) { (void)ix; __VA_ARGS__; }
#define ARR(path, vec) arrays[path "[]"] = [](UiFrameInput & in, const Idx & ix) { (void)ix; vec.clear(); }

void Table::member(const std::string& p, std::function<UiMember&(UiFrameInput&, const Idx&)> m) {
  leaf[p + "[].present"] = [m](UiFrameInput& in, const Idx& ix, const J& v) { m(in, ix).present = jb(v); };
  leaf[p + "[].slot"] = [m](UiFrameInput& in, const Idx& ix, const J& v) { m(in, ix).slot = ji(v); };
  leaf[p + "[].name"] = [m](UiFrameInput& in, const Idx& ix, const J& v) { m(in, ix).name = js(v); };
  leaf[p + "[].is_host"] = [m](UiFrameInput& in, const Idx& ix, const J& v) { m(in, ix).is_host = jb(v); };
  leaf[p + "[].is_me"] = [m](UiFrameInput& in, const Idx& ix, const J& v) { m(in, ix).is_me = jb(v); };
  leaf[p + "[].ready"] = [m](UiFrameInput& in, const Idx& ix, const J& v) { m(in, ix).ready = jb(v); };
  leaf[p + "[].kind"] = [m](UiFrameInput& in, const Idx& ix, const J& v) { m(in, ix).kind = je(v, kKind); };
  leaf[p + "[].conn"] = [m](UiFrameInput& in, const Idx& ix, const J& v) { m(in, ix).conn = je(v, kConn); };
  leaf[p + "[].outside"] = [m](UiFrameInput& in, const Idx& ix, const J& v) { m(in, ix).outside = jb(v); };   // [3.7 X-GIRIS]
  leaf[p + "[].left"] = [m](UiFrameInput& in, const Idx& ix, const J& v) { m(in, ix).left = jb(v); };   // [3.5 VI-1]
  leaf[p + "[].rtt_ms"] = [m](UiFrameInput& in, const Idx& ix, const J& v) { m(in, ix).rtt_ms = ji(v); };
  leaf[p + "[].input"] = [m](UiFrameInput& in, const Idx& ix, const J& v) { m(in, ix).input = je(v, kInput); };
  leaf[p + "[].owner_slot"] = [m](UiFrameInput& in, const Idx& ix, const J& v) { m(in, ix).owner_slot = ji(v); };   // [v22-party]
  leaf[p + "[].can_own"] = [m](UiFrameInput& in, const Idx& ix, const J& v) { m(in, ix).can_own = jb(v); };   // [3.5 ODA-YETKI]
  leaf[p + "[].slow"] = [m](UiFrameInput& in, const Idx& ix, const J& v) { m(in, ix).slow = ji(v); };   // [v3.1 B9]
}

void Table::row(const std::string& p, std::function<UiRoomRow&(UiFrameInput&, const Idx&)> r) {
  leaf[p + "[].room_id"] = [r](UiFrameInput& in, const Idx& ix, const J& v) { r(in, ix).room_id = js(v); };
  leaf[p + "[].server_addr"] = [r](UiFrameInput& in, const Idx& ix, const J& v) { r(in, ix).server_addr = js(v); };
  leaf[p + "[].name"] = [r](UiFrameInput& in, const Idx& ix, const J& v) { r(in, ix).name = js(v); };
  leaf[p + "[].host_name"] = [r](UiFrameInput& in, const Idx& ix, const J& v) { r(in, ix).host_name = js(v); };
  leaf[p + "[].players"] = [r](UiFrameInput& in, const Idx& ix, const J& v) { r(in, ix).players = ji(v); };
  leaf[p + "[].max_players"] = [r](UiFrameInput& in, const Idx& ix, const J& v) { r(in, ix).max_players = ji(v); };
  leaf[p + "[].in_game"] = [r](UiFrameInput& in, const Idx& ix, const J& v) { r(in, ix).in_game = jb(v); };
  leaf[p + "[].compatible"] = [r](UiFrameInput& in, const Idx& ix, const J& v) { r(in, ix).compatible = jb(v); };
  leaf[p + "[].rtt_ms"] = [r](UiFrameInput& in, const Idx& ix, const J& v) { r(in, ix).rtt_ms = float(jn(v)); };
  leaf[p + "[].mode"] = [r](UiFrameInput& in, const Idx& ix, const J& v) { r(in, ix).mode = je(v, kMode); };
  leaf[p + "[].supports_party"] = [r](UiFrameInput& in, const Idx& ix, const J& v) { r(in, ix).supports_party = jb(v); };   // [v22-party]
  leaf[p + "[].is_private"] = [r](UiFrameInput& in, const Idx& ix, const J& v) { r(in, ix).is_private = jb(v); };   // [3.5 SEC-8]
  leaf[p + "[].l_max"] = [r](UiFrameInput& in, const Idx& ix, const J& v) { r(in, ix).l_max = ji(v); };   // [v3.1 LCAP]
  leaf[p + "[].wireless"] = [r](UiFrameInput& in, const Idx& ix, const J& v) { r(in, ix).wireless = jb(v); };   // [v3.1 LDN-7]
  leaf[p + "[].link_level"] = [r](UiFrameInput& in, const Idx& ix, const J& v) { r(in, ix).link_level = ji(v); };
  // [SEY-9] spectators
  leaf[p + "[].watchable"] = [r](UiFrameInput& in, const Idx& ix, const J& v) { r(in, ix).watchable = jb(v); };
  leaf[p + "[].spectators"] = [r](UiFrameInput& in, const Idx& ix, const J& v) { r(in, ix).spectators = ji(v); };
  leaf[p + "[].spectators_max"] = [r](UiFrameInput& in, const Idx& ix, const J& v) { r(in, ix).spectators_max = ji(v); };
  leaf[p + "[].match_age_s"] = [r](UiFrameInput& in, const Idx& ix, const J& v) { r(in, ix).match_age_s = ji(v); };
  leaf[p + "[].cast"] = [r](UiFrameInput& in, const Idx& ix, const J& v) { r(in, ix).cast = jb(v); };   // [3.7 P-LANCAST]
  // [BOT-1] [GEC-1] a running match with free seats ("Katıl"): the app's labels for them (app_state.cpp room_row)
  auto labels = [](UiRoomRow& x) {
    x.take_label = blt2::app::str::take_button();
    x.take_seats = x.free_seats > 0 ? blt2::app::str::join_row_seats(x.free_seats) : blt2::app::str::take_row_seats(x.com_seats);
  };
  leaf[p + "[].takeable"] = [r, labels](UiFrameInput& in, const Idx& ix, const J& v) { r(in, ix).takeable = jb(v); labels(r(in, ix)); };
  leaf[p + "[].com_seats"] = [r, labels](UiFrameInput& in, const Idx& ix, const J& v) { r(in, ix).com_seats = ji(v); labels(r(in, ix)); };
  leaf[p + "[].free_seats"] = [r, labels](UiFrameInput& in, const Idx& ix, const J& v) { r(in, ix).free_seats = ji(v); labels(r(in, ix)); };
}

Table::Table() {
  LEAF("state", in.state = je(v, kStates));
  LEAF("timing.time_s", in.timing.time_s = jn(v));
  LEAF("window.fb_w", in.window.fb_w = ji(v));
  LEAF("window.fb_h", in.window.fb_h = ji(v));
  LEAF("window.dpi_scale", in.window.dpi_scale = float(jn(v)));
  LEAF("window.fullscreen", in.window.fullscreen = jb(v));
  LEAF("input.last_device", in.input.last_device = je(v, kDev));
  LEAF("input.touch_p1", in.input.touch_p1 = jb(v));   // [3.7 Q-TABLETKOL]
  LEAF("input.pads_connected", in.input.pads_connected = ji(v));
  LEAF("input.menu_chord_progress", in.input.menu_chord_progress = float(jn(v)));
  LEAF("input.handheld_merge", in.input.handheld_merge = jb(v));   // [v3.1 SWPARTY] C3b
  LEAF("input.matris_pad", in.input.matris_pad = jb(v));   // [3.5 KUCUK-2]
  LEAF("input.matris_key", in.input.matris_key = js(v));
  LEAF("input.sonan_hide_pad", in.input.sonan_hide_pad = js(v));   // [3.6 D-SAHIP-CEVAP DAR-2] "" = the player bound the button elsewhere
  LEAF("input.sonan_hide_key", in.input.sonan_hide_key = js(v));
  LEAF("input.pad_ps", in.input.pad_ps = uint8_t(ji(v)));   // [3.7 Y-MOBIL] PS-SIMGE-MASAUSTU
  LEAF("input.pad_family", in.input.pad_family = uint8_t(ji(v)));   // [3.7 Q-KOL] H-474
  LEAF("input.game_a_pad", in.input.game_a_pad = js(v));   // [3.7 T-CILASON 3]
  LEAF("input.game_a_label", in.input.game_a_pad_label = UiText::same(js(v)));
  LEAF("input.game_a_key", in.input.game_a_key = js(v));
  // platform: "preset" sets the whole row (switch, windows, mac, linux), the bools fine-tune it
  LEAF("platform.preset", {
    const std::string p = js(v);
    in.platform = UiPlatform();
    if (p == "switch") {
      in.platform.kind = PlatformKind::Switch, in.platform.is_switch = true;
      in.platform.can_host_lan = true;        // [v3 stage 5] the shipped NRO hosts LAN rooms (LAN_HOST ON since C3);
                                              // "can_host_lan": false after the preset = a "nolanhost" NRO
      in.platform.can_host_internet = true;   // [v3 stage 4] the shipped NRO hosts İnternet rooms (BLT2_SWITCH_INET_HOST ON);
                                              // "can_host_internet": false after the preset = a "noinethost" NRO
      in.platform.can_open_folder = false, in.platform.has_keyboard = false, in.platform.has_mouse = false, in.platform.has_touch = true;
      in.platform.online_party = false;   // [v3-r-app] V3-SWPARTY C1: the app's default (the knob off); C2 states set it
    } else if (p == "ps4") {   // [3.5 PS4-11] = AppMachine::snapshot() for Os::Ps4 (the console's pad-only voice board: L2 / R2)
      in.platform.kind = PlatformKind::Ps4;
      in.platform.can_host_lan = true;
      in.platform.can_host_internet = true;
      in.platform.can_open_folder = false, in.platform.has_keyboard = false, in.platform.has_mouse = false, in.platform.has_touch = false;
      in.platform.online_party = true;   // [3.5 PS4-12] Parti Modu's players go into a room (AppConfig::console_online_party is on)
      in.platform.clipboard = false;
      in.platform.text_entry = true;
    } else if (p == "android") {   // [AND-OS] = AppMachine::snapshot() for Os::Android (a phone or a tablet)
      in.platform.kind = PlatformKind::Android;
      in.platform.can_host_lan = true;         // AND-9 (ruling 161): the in-process LAN server
      in.platform.can_host_internet = true;    // [3.7 Y-ANDKUR] the shipped phone hosts internet rooms (BLT2_ANDROID_INET_HOST ON);
                                               // "can_host_internet": false after the preset = the join-only control
      in.platform.can_open_folder = false, in.platform.has_keyboard = false, in.platform.has_mouse = false, in.platform.has_touch = true;
      in.platform.online_party = true;   // [PARTY-MOB] s63: the Party players can go to a room
      in.platform.can_local_play = true, in.platform.can_export_video = true;   // [PARTY-MOB] ruling 175; [3.7 P-TELEFON] 419
    } else if (p == "ios") {   // [IOS-OS] = AppMachine::snapshot() for Os::IOS (an iPhone or an iPad)
      in.platform.kind = PlatformKind::IOS;
      in.platform.can_host_lan = true;
      in.platform.can_host_internet = false;
      in.platform.can_open_folder = false, in.platform.has_keyboard = false, in.platform.has_mouse = false, in.platform.has_touch = true;
      in.platform.online_party = true;
      in.platform.can_local_play = true, in.platform.can_export_video = true;   // ruling 173; [3.7 P-TELEFON] 419
    } else if (p == "windows") {
      in.platform.kind = PlatformKind::Windows, in.platform.is_windows = true;
    } else if (p == "mac") {
      in.platform.kind = PlatformKind::Mac, in.platform.is_macos = true;
    } else if (p == "linux") {
      in.platform.kind = PlatformKind::Linux;
    } else {
      throw BadValue{"unknown platform preset '" + p + "'"};
    }
  });
  LEAF("platform.is_switch", in.platform.is_switch = jb(v));
  LEAF("platform.is_windows", in.platform.is_windows = jb(v));
  LEAF("platform.is_macos", in.platform.is_macos = jb(v));
  LEAF("platform.can_host_lan", in.platform.can_host_lan = jb(v));
  LEAF("platform.can_host_internet", in.platform.can_host_internet = jb(v));
  LEAF("platform.can_open_folder", in.platform.can_open_folder = jb(v));
  LEAF("platform.online_party", in.platform.online_party = jb(v));   // [v3-r-app] V3-SWPARTY C1
  LEAF("platform.can_local_play", in.platform.can_local_play = jb(v));   // [AND-OS]
  LEAF("platform.can_export_video", in.platform.can_export_video = jb(v));   // [AND-OS]
  LEAF("platform.has_touch", in.platform.has_touch = jb(v));   // [AND-OS]
  LEAF("platform.has_keyboard", in.platform.has_keyboard = jb(v));   // [3.7 Y-MOBIL] a phone with a hardware keyboard (the Android host's latch)
  LEAF("platform.can_vibrate", in.platform.can_vibrate = jb(v));   // [3.7 Q-IOS3]
  LEAF("platform.can_spectate", in.platform.can_spectate = jb(v));
  LEAF("platform.can_take", in.platform.can_take = jb(v));   // [BOT-1] [GEC-1] "Katıl" on a running match with free seats   // [SEY-9] "İzle" on the room rows
  LEAF("platform.can_wireless", in.platform.can_wireless = jb(v));   // [v3.1 LDN-7] the Wi-Fi | Kablosuz selector
  LEAF("identity.app_title", in.identity.app_title = js(v));
  LEAF("identity.version", in.identity.version = js(v));
  LEAF("identity.build", in.identity.build = js(v));   // [3.5 SURUM-YAZI]
  LEAF("identity.is_test_build", in.identity.is_test_build = jb(v));
  LEAF("identity.net_layer", in.identity.net_layer = js(v));   // [CLEAN-TAK-2] R-3
  LEAF("identity.public_brand", in.identity.public_brand = jb(v));   // [v3 polish 1]
  LEAF("identity.short_id", in.identity.short_id = js(v));
  LEAF("identity.long_id", in.identity.long_id = js(v));
  LEAF("identity.mac", in.identity.mac = js(v));
  LEAF("identity.data_dir_display", in.identity.data_dir_display = js(v));
  LEAF("identity.data_reason", in.identity.data_reason = js(v));
  LEAF("identity.logs_dir_display", in.identity.logs_dir_display = js(v));
  LEAF("settings.player_name", in.settings.player_name = js(v));
  LEAF("settings.player_name_in_game", in.settings.player_name_in_game = js(v));
  LEAF("settings.language", in.settings.language = je(v, kLang));
  LEAF("settings.fullscreen", in.settings.fullscreen = je(v, kFull));
  LEAF("settings.name_tags_on", in.settings.name_tags_on = jb(v));
  LEAF("settings.fps_counter_on", in.settings.fps_counter_on = jb(v));
  LEAF("settings.menu_sounds", in.settings.menu_sounds = jb(v));   // [B1]
  LEAF("settings.son_an", in.settings.son_an = jb(v));   // [3.5 SONAN-35]
  LEAF("settings.bomb_turbo", in.settings.bomb_turbo = jb(v));   // [3.6 TURBO-AYAR]
  LEAF("sonan_sim.frames", g_sonan_sim.set = true, g_sonan_sim.frames = ji(v));   // [3.6 D-SONAN] the stand-in battle (SonanSimSpec)
  LEAF("sonan_sim.survivors", g_sonan_sim.set = true, g_sonan_sim.survivors = ji(v));
  LEAF("sonan_sim.players", g_sonan_sim.set = true, g_sonan_sim.players = ji(v));
  LEAF("sonan_sim.winners", g_sonan_sim.set = true, g_sonan_sim.winners = ji(v));
  LEAF("sonan_sim.decided", g_sonan_sim.set = true, g_sonan_sim.decided = jb(v));
  LEAF("sonan_sim.killers", g_sonan_sim.set = true, g_sonan_sim.killers = ji(v));   // [3.6 D-SAHIP-CEVAP K9]
  LEAF("settings.menu_sound_set", in.settings.menu_sound_set = ji(v));
  LEAF("settings.touch_mode", in.settings.touch_mode = TouchMode(std::clamp(ji(v), 0, 2)));   // [MUI-2]
  LEAF("settings.touch_haptic", in.settings.touch_haptic = jb(v));
  LEAF("settings.touch_dpad", in.settings.touch_dpad = ji(v));   // [3.7 T-DPAD]
  LEAF("settings.sound_on", in.settings.sound_on = jb(v));
  LEAF("settings.texture_smoothing", in.settings.texture_smoothing = jb(v));
  LEAF("settings.auto_battle_menu", in.settings.auto_battle_menu = jb(v));
  LEAF("settings.lobby_port", in.settings.lobby_port = ji(v));
  LEAF("settings.server_address", in.settings.server_address = js(v));
  LEAF("settings.server_saved", in.settings.server_saved = jb(v));
  LEAF("settings.last_ip", in.settings.last_ip = js(v));
  LEAF("settings.room_name", in.settings.room_name = js(v));
  LEAF("settings.room_name_is_auto", in.settings.room_name_is_auto = jb(v));
  // [v3.1 LCAP + B10]
  LEAF("settings.room_lcap_l", in.settings.room_lcap_l = ji(v));
  LEAF("settings.room_cush", in.settings.room_cush = ji(v));   // [3.6 C-PAY-ODA]
  LEAF("settings.room_turbo", in.settings.room_turbo = ji(v));   // [3.6 TURBO-BOMBA]
  LEAF("settings.lcap_last.present", in.settings.lcap_last.present = jb(v));
  LEAF("settings.lcap_last.rec_l", in.settings.lcap_last.rec_l = ji(v));
  LEAF("settings.lcap_last.slow_pct", in.settings.lcap_last.slow_pct = ji(v));
  LEAF("settings.lcap_last.cause", in.settings.lcap_last.cause = js(v));
  LEAF("settings.lcap_last.late_fill", in.settings.lcap_last.late_fill = jb(v));
  LEAF("settings.lcap_last.text", in.settings.lcap_last.text = jt(v));
  LEAF("settings.volume", in.settings.volume = ji(v));   // task E
  LEAF("settings.music_volume", in.settings.music_volume = ji(v));       // [3.5 SES-AYRI-1]
  LEAF("settings.effects_volume", in.settings.effects_volume = ji(v));
  LEAF("settings.late_cushion_max", in.settings.late_cushion_max = ji(v));   // [3.5 KUCUK-2]
  LEAF("settings.late_cushion_room", in.settings.late_cushion_room = ji(v));   // [3.6 C-PAY-ODA]
  LEAF("settings.replay_record", in.settings.replay_record = jb(v));   // [v22-replay]
  LEAF("settings.replay_keep", in.settings.replay_keep = ji(v));
  LEAF("display.chosen", in.display.chosen = je(v, kFilter));   // [v3-upscale]
  LEAF("display.note", in.display.note = jt(v));
  LEAF("display.note_warn", in.display.note_warn = jb(v));
  LEAF("display.switch_docked", in.display.switch_docked = jb(v));
  LEAF("display.offered", in.display.offered = uint8_t(ji(v)));
  LEAF("display.available", in.display.available = jb(v));
  LEAF("display.unfit", in.display.unfit = uint8_t(ji(v)));   // [AND-15] bits (1 << DisplayFilter) greyed on this device
  LEAF("display.checking", in.display.checking = jb(v));
  LEAF("display.checking_filter", in.display.checking_filter = je(v, kFilter));
  LEAF("display.check_left_s", in.display.check_left_s = float(jn(v)));
  LEAF("display.active", in.display.active = je(v, kFilter));
  LEAF("back_to", in.back_to = je(v, kStates));          // task E
  LEAF("lan.searching", in.lan.searching = jb(v));
  LEAF("lan.seconds_in_screen", in.lan.seconds_in_screen = jn(v));
  ARR("lan.rooms", in.lan.rooms);
  row("lan.rooms", [](UiFrameInput& in, const Idx& ix) -> UiRoomRow& { return at(in.lan.rooms, ix[0]); });
  LEAF("lan.create_busy", in.lan.create_busy = jb(v));
  LEAF("lan.join_busy", in.lan.join_busy = jb(v));
  LEAF("lan.create_blocked_reason", in.lan.create_blocked_reason = jt(v));
  LEAF("lan.wireless", in.lan.wireless = jb(v));   // [v3.1 LDN-7]
  LEAF("lan.create_private", in.lan.create_private = jb(v));   // [3.5 SEC-8]
  LEAF("internet.create_private", in.internet.create_private = jb(v));
  LEAF("internet.has_address", in.internet.has_address = jb(v));
  LEAF("internet.address", in.internet.address = js(v));
  LEAF("internet.reach", in.internet.reach = je(v, kReach));
  LEAF("internet.first_poll_pending", in.internet.first_poll_pending = jb(v));
  ARR("internet.rooms", in.internet.rooms);
  row("internet.rooms", [](UiFrameInput& in, const Idx& ix) -> UiRoomRow& { return at(in.internet.rooms, ix[0]); });
  LEAF("internet.rtt_ms", in.internet.rtt_ms = float(jn(v)));
  LEAF("internet.detail", in.internet.detail = js(v));
  LEAF("internet.address_rejected", in.internet.address_rejected = jb(v));
  LEAF("internet.create_busy", in.internet.create_busy = jb(v));
  LEAF("internet.join_busy", in.internet.join_busy = jb(v));
  LEAF("internet.create_blocked_reason", in.internet.create_blocked_reason = jt(v));
  LEAF("internet.password", in.internet.password = int(ji(v)));   // [3.7 X-MASTER]
  LEAF("advanced.my_address", in.advanced.my_address = js(v));
  LEAF("advanced.ip_busy", in.advanced.ip_busy = jb(v));
  LEAF("advanced.manual_server", in.advanced.manual_server = js(v));
  ARR("advanced.manual_rooms", in.advanced.manual_rooms);
  row("advanced.manual_rooms", [](UiFrameInput& in, const Idx& ix) -> UiRoomRow& { return at(in.advanced.manual_rooms, ix[0]); });
  LEAF("advanced.internet_test.state", in.advanced.internet_test.state = je(v, kTest));
  LEAF("advanced.internet_test.ms", in.advanced.internet_test.ms = float(jn(v)));
  LEAF("advanced.internet_test.detail", in.advanced.internet_test.detail = js(v));
  LEAF("advanced.lan_server_running", in.advanced.lan_server_running = jb(v));
  LEAF("advanced.log_lines", {
    in.advanced.log_lines.clear();
    if (v.t != J::Arr) throw BadValue{"array of strings expected"};
    for (const J& e : v.a) in.advanced.log_lines.push_back(js(e));
  });
  LEAF("party.slots[].joined", at(in.party.slots, ix[0]).joined = jb(v));
  LEAF("party.slots[].name", at(in.party.slots, ix[0]).name = js(v));
  LEAF("party.slots[].device", at(in.party.slots, ix[0]).device = je(v, kDevice));
  LEAF("party.slots[].pad_number", at(in.party.slots, ix[0]).pad_number = ji(v));
  LEAF("party.slots[].device_name", at(in.party.slots, ix[0]).device_name = js(v));
  LEAF("party.count", in.party.count = ji(v));
  LEAF("party.join", in.party.join = PartyJoin(std::clamp(ji(v), 0, 2)));   // [3.7 Q-TABLETKOL] 0 press, 1 touch, 2 none
  LEAF("party.pads_ok", in.party.pads_ok = jb(v));
  LEAF("party.start_busy", in.party.start_busy = jb(v));
  LEAF("guest_entry.open", in.guest_entry.open = jb(v));   // [3.5 YEREL-AD]
  LEAF("guest_entry.seat", in.guest_entry.seat = ji(v));
  LEAF("guest_entry.room", in.guest_entry.room = jb(v));
  LEAF("guest_entry.type_serial", in.guest_entry.type_serial = uint32_t(ji(v)));
  LEAF("guest_entry.by_pad", in.guest_entry.by_pad = jb(v));
  LEAF("guest_entry.current", in.guest_entry.current = js(v));
  LEAF("platform.text_entry", in.platform.text_entry = jb(v));
  LEAF("platform.clipboard", in.platform.clipboard = jb(v));   // [3.5 SEC-8]
  LEAF("join_code.open", in.join_code.open = jb(v));
  LEAF("join_code.error", in.join_code.error = ji(v));
  LEAF("join_code.busy", in.join_code.busy = jb(v));
  LEAF("join_code.open_serial", in.join_code.open_serial = uint32_t(ji(v)));
  LEAF("join_code.room_id", in.join_code.room_id = js(v));
  LEAF("join_code.server_addr", in.join_code.server_addr = js(v));
  LEAF("update.known", in.update.known = jb(v));   // [3.5 SURUM-BILDIRIM]
  LEAF("update.version", in.update.version = js(v));
  LEAF("update.build", in.update.build = uint32_t(ji(v)));
  LEAF("update.download", in.update.download = js(v));
  LEAF("voice_perm_card", blt2::ui::ui_voice_perm_card().store(ji(v)));   // [AND-10] the phone's microphone permission card (1 denied, 2 for good)
  LEAF("durum.on", in.durum.on = jb(v));   // [3.6 DURUM-UYGULAMA]
  LEAF("durum.host", in.durum.host = jb(v));
  LEAF("durum.hold", in.durum.hold = jb(v));
  LEAF("durum.hold_left_s", in.durum.hold_left_s = float(jn(v)));
  LEAF("durum.hold_name", in.durum.hold_name = js(v));
  LEAF("durum.xfer", in.durum.xfer = ji(v));
  LEAF("durum.pct", in.durum.pct = ji(v));
  LEAF("durum.stage", in.durum.stage = ji(v));
  LEAF("durum.asks", {   // the newcomers' names, oldest first (spect = 1, 2, ...)
    in.durum.asks.clear();
    if (v.t != J::Arr) throw BadValue{"array expected"};
    for (size_t i = 0; i < v.a.size(); ++i) in.durum.asks.push_back(UiDurumAsk{int(i) + 1, js(v.a[i]), 0.0f});
  });
  LEAF("durum.returning", {
    in.durum.returning.clear();
    if (v.t != J::Arr) throw BadValue{"array expected"};
    for (const J& e : v.a) in.durum.returning.push_back(js(e));
  });
  LEAF("speed.available", in.speed.available = jb(v));   // [3.5 HIZ-KAPI]
  LEAF("speed.stage", in.speed.stage = ji(v));
  LEAF("speed.why", in.speed.why = ji(v));
  LEAF("speed.open_serial", in.speed.open_serial = uint32_t(ji(v)));
  LEAF("speed.progress", in.speed.progress = float(jn(v)));
  LEAF("speed.measuring", in.speed.measuring = jb(v));
  LEAF("speed.attempt", in.speed.attempt = ji(v));
  LEAF("speed.attempts", in.speed.attempts = ji(v));
  LEAF("speed.fps", in.speed.fps = float(jn(v)));
  LEAF("speed.p99_ms", in.speed.p99_ms = float(jn(v)));
  LEAF("speed.has_last", in.speed.has_last = jb(v));
  LEAF("speed.last_fps", in.speed.last_fps = float(jn(v)));
  LEAF("speed.last_pass", in.speed.last_pass = jb(v));
  LEAF("controls.player", in.controls.player = ji(v));
  LEAF("controls.show_p1_pad", in.controls.show_p1_pad = jb(v));
  LEAF("controls.movement", in.controls.movement = je(v, kMove));
  LEAF("controls.listening.active", in.controls.listening.active = jb(v));
  LEAF("controls.listening.is_pad", in.controls.listening.is_pad = jb(v));
  LEAF("controls.listening.target", in.controls.listening.target = js(v));
  LEAF("controls.player_pad_name", in.controls.player_pad_name = js(v));
  LEAF("controls.back_to", in.controls.back_to = je(v, kStates));
  ARR("controls.pads", in.controls.pads);
  LEAF("controls.pads[].id", at(in.controls.pads, ix[0]).id = ji(v));
  LEAF("controls.pads[].name", at(in.controls.pads, ix[0]).name = js(v));
  LEAF("controls.pads[].player", at(in.controls.pads, ix[0]).player = ji(v));
  LEAF("room.present", in.room.present = jb(v));
  LEAF("room.room_id", in.room.room_id = js(v));
  LEAF("room.name", in.room.name = js(v));
  LEAF("room.mode", in.room.mode = je(v, kMode));
  LEAF("room.i_am_host", in.room.i_am_host = jb(v));
  LEAF("room.is_private", in.room.is_private = jb(v));   // [3.5 SEC-8]
  LEAF("room.join_code", in.room.join_code = js(v));
  LEAF("room.can_kick", in.room.can_kick = jb(v));
  LEAF("room.can_close", in.room.can_close = jb(v));   // [3.5 ODA-YETKI]
  LEAF("room.can_transfer", in.room.can_transfer = jb(v));
  LEAF("room.leave_closes", in.room.leave_closes = jb(v));   // [3.5 UI-KUCUK]
  LEAF("room.out_of_game", in.room.out_of_game = jb(v));     // [3.5 DONUS-DUGME]
  LEAF("room.can_return", in.room.can_return = jb(v));       // [3.5 DONUS-DUGME]
  LEAF("room.left_out", in.room.left_out = jb(v));           // [3.7 X-GIRIS]
  LEAF("room.can_take", in.room.can_take = jb(v));           // [3.7 X-GIRIS]
  LEAF("room.can_watch", in.room.can_watch = jb(v));         // [3.7 X-GIRIS]
  LEAF("rejoin.offer", in.rejoin.offer = jb(v));             // [3.5 DONUS-DUGME]
  LEAF("room.my_slot", in.room.my_slot = ji(v));
  LEAF("room.max_players", in.room.max_players = ji(v));
  member("room.members", [](UiFrameInput& in, const Idx& ix) -> UiMember& { return at(in.room.members, ix[0]); });
  LEAF("room.host_name", in.room.host_name = js(v));
  LEAF("room.spectator_count", in.room.spectator_count = ji(v));   // [SEY-9]
  LEAF("room.cast_badge", in.room.cast_badge = jb(v));   // [3.7 P-LANCAST]
  LEAF("room.cast_can", in.room.cast_can = jb(v));
  LEAF("room.cast_on", in.room.cast_on = jb(v));
  LEAF("room.cast_live", in.room.cast_live = jb(v));
  LEAF("room.cast_watchers", in.room.cast_watchers = ji(v));
  LEAF("room.take_lines", {   // [BOT-1] [GEC-1] who joins / joined the running match
    in.room.take_lines.clear();
    if (v.t != J::Arr) throw BadValue{"array expected"};
    for (const J& e : v.a) in.room.take_lines.push_back(jt(e));
  });
  LEAF("room.spectator_names", {
    in.room.spectator_names.clear();
    if (v.t != J::Arr) throw BadValue{"array expected"};
    for (const J& e : v.a) in.room.spectator_names.push_back(js(e));
  });
  ARR("room.chat", in.room.chat);
  LEAF("room.chat[].system", at(in.room.chat, ix[0]).system = jb(v));
  LEAF("room.chat[].slot", at(in.room.chat, ix[0]).slot = ji(v));
  LEAF("room.chat[].author", at(in.room.chat, ix[0]).author = js(v));
  LEAF("room.chat[].text", at(in.room.chat, ix[0]).text = jt(v));
  LEAF("room.chat_serial", in.room.chat_serial = uint32_t(ji(v)));
  LEAF("room.weak_connection", in.room.weak_connection = jb(v));
  LEAF("room.phase", in.room.phase = je(v, kPhase));
  LEAF("room.start_enabled", in.room.start_enabled = jb(v));
  LEAF("room.input_delay_L", in.room.input_delay_L = ji(v));
  // [v3 T2] ruling 69 F2
  LEAF("room.hostmig", in.room.hostmig = jb(v));
  LEAF("room.local_add_hint", in.room.local_add_hint = jb(v));   // [v3.1 B11]
  LEAF("room.local_edit_busy", in.room.local_edit_busy = jb(v));
  LEAF("room.host_leave_keeps_match", in.room.host_leave_keeps_match = jb(v));
  LEAF("room.rehome.active", in.room.rehome.active = jb(v));
  LEAF("room.rehome.room_moved", in.room.rehome.room_moved = jb(v));
  LEAF("room.rehome.me", in.room.rehome.me = jb(v));
  LEAF("room.rehome.successor", in.room.rehome.successor = js(v));
  LEAF("room.rehome.attempt", in.room.rehome.attempt = ji(v));
  LEAF("room.rehome.seconds", in.room.rehome.seconds = float(jn(v)));
  LEAF("room.notice.kind", in.room.notice.kind = je(v, kNotice));
  LEAF("room.notice.name", in.room.notice.name = js(v));
  LEAF("room.notice.me", in.room.notice.me = jb(v));
  // [v3.1 LCAP + B10]
  LEAF("room.lcap.present", in.room.lcap.present = jb(v));
  LEAF("room.lcap.l_max", in.room.lcap.l_max = ji(v));
  LEAF("room.lcap.bound", in.room.lcap.bound = ji(v));
  LEAF("room.lcap.can_edit", in.room.lcap.can_edit = jb(v));
  LEAF("room.lcap.live_l", in.room.lcap.live_l = ji(v));
  LEAF("room.lcap.cush", in.room.lcap.cush = ji(v));   // [3.6 C-PAY-ODA]
  LEAF("room.lcap.turbo", in.room.lcap.turbo = ji(v));   // [3.6 TURBO-BOMBA]
  LEAF("room.lcap.live_name", in.room.lcap.live_name = js(v));
  LEAF("room.lcap.live_text", in.room.lcap.live_text = jt(v));
  LEAF("room.lcap.last.present", in.room.lcap.last.present = jb(v));
  LEAF("room.lcap.last.rec_l", in.room.lcap.last.rec_l = ji(v));
  LEAF("room.lcap.last.slow_pct", in.room.lcap.last.slow_pct = ji(v));
  LEAF("room.lcap.last.cause", in.room.lcap.last.cause = js(v));
  LEAF("room.lcap.last.late_fill", in.room.lcap.last.late_fill = jb(v));
  LEAF("room.lcap.last.text", in.room.lcap.last.text = jt(v));
  LEAF("boot.phase", in.boot.phase = jt(v));
  LEAF("boot.seconds", in.boot.seconds = jn(v));
  LEAF("match.kind", in.match.kind = je(v, kMatch));
  LEAF("match.roster_from_room", if (jb(v)) in.match.roster = in.room.members);
  member("match.roster", [](UiFrameInput& in, const Idx& ix) -> UiMember& { return at(in.match.roster, ix[0]); });
  LEAF("match.fps", in.match.fps = float(jn(v)));
  LEAF("match.emu_ms", in.match.emu_ms = float(jn(v)));
  LEAF("match.input_delay_L", in.match.input_delay_L = ji(v));
  LEAF("match.local_keys.n", in.match.local_keys.n = ji(v));   // [BAHIS2] the local players of the device (the pad script feeds their keys)
  LEAF("match.own_rtt_ms", in.match.own_rtt_ms = ji(v));
  LEAF("match.net_late", in.match.net_late = jb(v));   // [B15] the own network icon
  LEAF("match.paused", in.match.paused = jb(v));
  LEAF("match.ram.valid", in.match.ram.valid = jb(v));
  LEAF("match.ram.n_players", in.match.ram.n_players = ji(v));
  LEAF("match.ram.own_slot", in.match.ram.own_slot = ji(v));
  LEAF("match.ram.decided", in.match.ram.decided = jb(v));   // [v3.1 B13] the round is decided: no more picks
  LEAF("match.ram.slot[].valid", at(in.match.ram.slot, ix[0]).valid = jb(v));
  LEAF("match.ram.slot[].x", at(in.match.ram.slot, ix[0]).x = int16_t(ji(v)));
  LEAF("match.ram.slot[].y", at(in.match.ram.slot, ix[0]).y = int16_t(ji(v)));
  LEAF("match.ram.slot[].alive", at(in.match.ram.slot, ix[0]).alive = jb(v));
  LEAF("match.ram.slot[].dying", at(in.match.ram.slot, ix[0]).dying = jb(v));
  LEAF("match.ram.slot[].visible", at(in.match.ram.slot, ix[0]).visible = jb(v));
  LEAF("match.ram.slot[].kind", at(in.match.ram.slot, ix[0]).kind = je(v, kRam));
  LEAF("match.ram.slot[].hud_row", at(in.match.ram.slot, ix[0]).hud_row = int8_t(ji(v)));
  LEAF("match.ram.slot[].hud_col", at(in.match.ram.slot, ix[0]).hud_col = int8_t(ji(v)));
  // task E (V21-OK)
  LEAF("match.menu_runs", in.match.menu_runs = jb(v));       // [3.7 X-GIRIS] H-353
  LEAF("match.start_wait.waiting", in.match.start_wait.waiting = jb(v));   // [3.7 X-GIRIS] H-125
  LEAF("match.start_wait.pressed", in.match.start_wait.pressed = jb(v));
  LEAF("match.start_wait.left_s", in.match.start_wait.left_s = float(jn(v)));
  ARR("match.start_wait.names", in.match.start_wait.names);
  LEAF("match.start_wait.names[]", in.match.start_wait.names.push_back(js(v)));
  LEAF("match.ok_wait.active", in.match.ok_wait.active = jb(v));
  LEAF("match.ok_wait.seconds", in.match.ok_wait.seconds = float(jn(v)));
  LEAF("match.ok_wait.countdown_s", in.match.ok_wait.countdown_s = float(jn(v)));   // [v3 T1] F1 (ruling 69)
  LEAF("match.ok_wait.mark[]", at(in.match.ok_wait.mark, ix[0]) = je(v, kOk));
  // [v3.1 KARNE] the Oyun Karnesi
  LEAF("match.karne.show", in.match.karne.show = jb(v));
  LEAF("match.karne.live", in.match.karne.live = jb(v));
  LEAF("match.karne.game", in.match.karne.game = uint32_t(ji(v)));
  LEAF("match.karne.rounds", in.match.karne.rounds = ji(v));
  LEAF("match.karne.n_players", in.match.karne.n_players = ji(v));
  LEAF("match.karne.key_mode", in.match.karne.key_mode = jb(v));
  LEAF("match.karne.key_holders", in.match.karne.key_holders = uint8_t(ji(v)));   // [ANAHTAR-HUD] bit s = seat s carries the key now
  LEAF("match.karne.seat[].present", at(in.match.karne.seat, ix[0]).present = jb(v));
  LEAF("match.karne.seat[].items", at(in.match.karne.seat, ix[0]).items = uint16_t(ji(v)));
  LEAF("match.karne.seat[].kills", at(in.match.karne.seat, ix[0]).kills = uint16_t(ji(v)));
  LEAF("match.karne.seat[].streak", at(in.match.karne.seat, ix[0]).streak = uint16_t(ji(v)));
  LEAF("match.karne.seat[].kick_kills", at(in.match.karne.seat, ix[0]).kick_kills = uint16_t(ji(v)));
  LEAF("match.karne.seat[].throw_kills", at(in.match.karne.seat, ix[0]).throw_kills = uint16_t(ji(v)));
  LEAF("match.karne.seat[].combo_kills", at(in.match.karne.seat, ix[0]).combo_kills = uint16_t(ji(v)));
  LEAF("match.karne.seat[].steps", at(in.match.karne.seat, ix[0]).steps = uint32_t(ji(v)));
  LEAF("match.karne.seat[].key_frames", at(in.match.karne.seat, ix[0]).key_frames = uint32_t(ji(v)));
  LEAF("match.karne.seat[].goals", at(in.match.karne.seat, ix[0]).goals = uint16_t(ji(v)));
  LEAF("match.karne.seat[].key_steals", at(in.match.karne.seat, ix[0]).key_steals = uint16_t(ji(v)));
  LEAF("match.karne.seat[].key_expert", at(in.match.karne.seat, ix[0]).key_expert = uint16_t(ji(v)));   // [ANAHTAR-KARNE]
  // [CILA-UI, ruling 161] Ölüler kulübü / Baş belası: dead_frames, and kills_on as "v0,v1,...,v7" (kills this seat made on each rival seat)
  LEAF("match.karne.seat[].dead_frames", at(in.match.karne.seat, ix[0]).dead_frames = uint32_t(ji(v)));
  // [KARNE-2] the seven titles' counts
  LEAF("match.karne.seat[].alive_frames", at(in.match.karne.seat, ix[0]).alive_frames = uint32_t(ji(v)));
  LEAF("match.karne.seat[].bombs_set", at(in.match.karne.seat, ix[0]).bombs_set = uint32_t(ji(v)));
  LEAF("match.karne.seat[].throws", at(in.match.karne.seat, ix[0]).throws = uint16_t(ji(v)));
  LEAF("match.karne.seat[].deaths", at(in.match.karne.seat, ix[0]).deaths = uint16_t(ji(v)));
  LEAF("match.karne.seat[].self_kills", at(in.match.karne.seat, ix[0]).self_kills = uint16_t(ji(v)));
  LEAF("match.karne.seat[].grave_kills", at(in.match.karne.seat, ix[0]).grave_kills = uint16_t(ji(v)));
  LEAF("match.karne.seat[].kills_on", {
    const std::string t = js(v);
    size_t pos = 0;
    for (size_t k = 0; k < size_t(kMaxPlayers) && pos <= t.size(); ++k) {
      const size_t comma = t.find(',', pos);
      at(in.match.karne.seat, ix[0]).kills_on[k] = uint16_t(std::atoi(t.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos).c_str()));
      if (comma == std::string::npos) break;
      pos = comma + 1;
    }
  });
  // [v3.1 B13] Ölüler Bahsi: the tracker's round and results, the room's picks
  LEAF("match.karne.tracker", in.match.karne.tracker = uint32_t(ji(v)));
  LEAF("match.karne.round_open", in.match.karne.round_open = jb(v));
  LEAF("match.karne.round_key", in.match.karne.round_key = uint16_t(ji(v)));
  LEAF("match.karne.results_total", in.match.karne.results_total = uint32_t(ji(v)));
  LEAF("match.karne.results[].key", at(in.match.karne.results, ix[0]).key = uint16_t(ji(v)));
  LEAF("match.karne.results[].winner_mask", at(in.match.karne.results, ix[0]).winner_mask = uint8_t(ji(v)));
  LEAF("match.karne.results[].valid", at(in.match.karne.results, ix[0]).valid = jb(v));
  LEAF("match.karne.round_tick", in.match.karne.round_tick = uint32_t(ji(v)));                                       // [3.6 D-KAHIN]
  LEAF("match.karne.results[].end_tick", at(in.match.karne.results, ix[0]).end_tick = uint32_t(ji(v)));
  LEAF("match.karne.results[].alive_end", at(in.match.karne.results, ix[0]).alive_end = uint8_t(ji(v)));
  LEAF("room.bets.supported", in.room.bets.supported = jb(v));
  ARR("room.bets.list", in.room.bets.list);
  LEAF("room.bets.list[].slot", at(in.room.bets.list, ix[0]).slot = ji(v));
  LEAF("room.bets.list[].pick", at(in.room.bets.list, ix[0]).pick = ji(v));
  LEAF("room.bets.list[].pts", at(in.room.bets.list, ix[0]).pts = ji(v));
  LEAF("room.bets.list[].rnd", at(in.room.bets.list, ix[0]).rnd = uint32_t(ji(v)));
  LEAF("room.bets.list[].at", at(in.room.bets.list, ix[0]).at = uint32_t(ji(v)));   // [3.6 D-KAHIN]
  // [v22-s1] V22-BGUARD and V22-TEAMS
  LEAF("match.leave_guard.screen", in.match.leave_guard.screen = jb(v));
  LEAF("match.leave_guard.asking", in.match.leave_guard.asking = jb(v));
  LEAF("match.leave_guard.host", in.match.leave_guard.host = jb(v));
  LEAF("match.ram.teams.on", in.match.ram.teams.on = jb(v));
  LEAF("match.ram.teams.team[]", at(in.match.ram.teams.team, ix[0]) = int8_t(ji(v)));
  // [v22-replay] the Tab menu's "Tekrarı kaydet", Tekrarlar and the playback bar
  LEAF("match.replay_recording", in.match.replay_recording = jb(v));
  LEAF("match.replay_kept", in.match.replay_kept = jb(v));
  LEAF("match.spect.replay", in.match.spect.replay = jb(v));   // [3.7 P-CILA4] a stored server replay
  LEAF("match.spect.active", in.match.spect.active = jb(v));   // [SEY-9]
  LEAF("match.spect.catching_up", in.match.spect.catching_up = jb(v));
  LEAF("match.spect.spectators", in.match.spect.spectators = ji(v));
  LEAF("match.spect.room_name", in.match.spect.room_name = js(v));
  LEAF("replay.list.recording_on", in.replay.list.recording_on = jb(v));
  LEAF("replay.list.keep_auto", in.replay.list.keep_auto = ji(v));
  LEAF("replay.list.focus_path", in.replay.list.focus_path = js(v));
  LEAF("replay.list.can_play", in.replay.list.can_play = jb(v));
  LEAF("replay.list.can_export", in.replay.list.can_export = jb(v));   // [h265] "Videoya çevir"
  LEAF("replay.list.video_filter", in.replay.list.video_filter = je(v, kFilter));   // [3.5 VIDEO-CERCEVE] the dialog's start values
  LEAF("replay.list.video_framed", in.replay.list.video_framed = jb(v));
  LEAF("replay.list.video_high", in.replay.list.video_high = jb(v));   // [3.7 P-VIDEO2]
  LEAF("replay.list.video_high_ok", in.replay.list.video_high_ok = ji(v));
  LEAF("replay.list.video_cost_ms", in.replay.list.video_cost.fill(ji(v)));   // [3.7 P-TELEFON] every picture the same
  LEAF("replay.list.video_max_mb", in.replay.list.video_max_bytes = uint64_t(ji(v)) * 1000000u);
  // [3.7 P-ANALIZ] «Analiz»: the rows' button, their mark, the card
  LEAF("replay.list.can_analyse", in.replay.list.can_analyse = in.replay.list.server.can_analyse = jb(v));
  LEAF("replay.list.entries[].analysed", at(in.replay.list.entries, ix[0]).analysed = jb(v));
  LEAF("replay.list.server.entries[].kept", at(in.replay.list.server.entries, ix[0]).kept = jb(v));   // [3.7 P-ANLAR]
  LEAF("replay.list.entries[].server", at(in.replay.list.entries, ix[0]).server = jb(v));
  LEAF("replay.list.server.dl_keep", in.replay.list.server.dl_keep = jb(v));
  LEAF("replay.list.server.entries[].analysed", at(in.replay.list.server.entries, ix[0]).analysed = jb(v));
  // [3.7 P-OZET] «Maç özeti»: the rows' facts, the window's start values
  LEAF("replay.list.entries[].ozet", at(in.replay.list.entries, ix[0]).ozet = ji(v));
  LEAF("replay.list.entries[].ozet_stars", at(in.replay.list.entries, ix[0]).ozet_stars = ji(v));
  LEAF("replay.list.entries[].ozet_ms", at(in.replay.list.entries, ix[0]).ozet_ms = uint32_t(ji(v)));
  LEAF("replay.list.entries[].ozet_auto", at(in.replay.list.entries, ix[0]).ozet_auto = jb(v));
  LEAF("replay.list.server.entries[].ozet_auto", at(in.replay.list.server.entries, ix[0]).ozet_auto = jb(v));   // [3.7 Q-TELEFON3]
  LEAF("replay.list.server.entries[].ozet", at(in.replay.list.server.entries, ix[0]).ozet = ji(v));
  LEAF("replay.list.server.entries[].ozet_stars", at(in.replay.list.server.entries, ix[0]).ozet_stars = ji(v));
  LEAF("replay.list.server.entries[].ozet_ms", at(in.replay.list.server.entries, ix[0]).ozet_ms = uint32_t(ji(v)));
  LEAF("replay.list.video_spiker", in.replay.list.video_spiker = jb(v));   // [3.7 Z-FILM]
  LEAF("replay.list.export.spiker", in.replay.list.export_job.spiker = jb(v));
  LEAF("replay.player.video_spiker", in.replay.player.video_spiker = jb(v));
  LEAF("replay.list.video_captions", in.replay.list.video_captions = jb(v));
  LEAF("replay.list.ozet_high_ok", in.replay.list.ozet_high_ok = ji(v));
  LEAF("replay.player.ozet", in.replay.player.ozet = ji(v));
  LEAF("replay.player.ozet_stars", in.replay.player.ozet_stars = ji(v));
  LEAF("replay.player.ozet_ms", in.replay.player.ozet_ms = uint32_t(ji(v)));
  LEAF("replay.list.analysis.state", in.replay.list.analysis.state = je(v, kAnalysis));
  LEAF("replay.list.analysis.title", in.replay.list.analysis.title = js(v));
  LEAF("replay.list.analysis.server", in.replay.list.analysis.server = jb(v));
  LEAF("replay.list.analysis.path", in.replay.list.analysis.path = js(v));
  LEAF("replay.list.analysis.fraction", in.replay.list.analysis.fraction = float(jn(v)));
  LEAF("replay.list.analysis.round", in.replay.list.analysis.round = ji(v));
  LEAF("replay.list.analysis.rounds", in.replay.list.analysis.rounds = ji(v));
  LEAF("replay.list.analysis.moments", in.replay.list.analysis.moments = ji(v));
  LEAF("replay.list.analysis.stars", in.replay.list.analysis.stars = ji(v));
  LEAF("replay.list.export.state", in.replay.list.export_job.state = je(v, kExport));
  LEAF("replay.list.export.title", in.replay.list.export_job.title = js(v));
  LEAF("replay.list.export.file_name", in.replay.list.export_job.file_name = js(v));
  LEAF("replay.list.export.folder", in.replay.list.export_job.folder = js(v));
  LEAF("replay.list.export.fraction", in.replay.list.export_job.fraction = float(jn(v)));
  LEAF("replay.list.export.speed_x", in.replay.list.export_job.speed_x = float(jn(v)));
  LEAF("replay.list.export.eta_s", in.replay.list.export_job.eta_s = uint32_t(ji(v)));
  LEAF("replay.list.export.error", in.replay.list.export_job.error = js(v));
  LEAF("replay.list.export.clip", in.replay.list.export_job.clip = jb(v));   // [3.7 P-KLIP] the clip card
  LEAF("replay.list.export.moments", in.replay.list.export_job.moments = jb(v));   // [3.7 P-VIDEO1]
  LEAF("replay.list.export.place", in.replay.list.export_job.place = js(v));   // [3.7 P-GALERI]
  LEAF("replay.list.export.refused", in.replay.list.export_job.refused = js(v));
  LEAF("replay.list.export.clip_share", in.replay.list.export_job.clip_share = uint8_t(ji(v)));
  LEAF("replay.list.export.phone", in.replay.list.export_job.phone = jb(v));   // [3.7 P-TELEFON]
  LEAF("replay.list.export.clip_resume", in.replay.list.export_job.clip_resume = jb(v));
  ARR("replay.list.entries", in.replay.list.entries);
  LEAF("replay.list.entries[].path", at(in.replay.list.entries, ix[0]).path = js(v));
  LEAF("replay.list.entries[].when", at(in.replay.list.entries, ix[0]).when = js(v));
  LEAF("replay.list.entries[].room_name", at(in.replay.list.entries, ix[0]).room_name = js(v));
  LEAF("replay.list.entries[].room_kind", at(in.replay.list.entries, ix[0]).room_kind = js(v));
  LEAF("replay.list.entries[].players", {
    auto& e = at(in.replay.list.entries, ix[0]);
    e.players.clear();
    if (v.t != J::Arr) throw BadValue{"array of names expected"};
    for (size_t i = 0; i < v.a.size(); ++i) e.players.push_back(UiReplaySeat{int(i), js(v.a[i])});
  });
  LEAF("replay.list.entries[].duration_ms", at(in.replay.list.entries, ix[0]).duration_ms = uint32_t(ji(v)));
  LEAF("replay.list.entries[].rounds", at(in.replay.list.entries, ix[0]).rounds = uint16_t(ji(v)));
  LEAF("replay.list.entries[].pinned", at(in.replay.list.entries, ix[0]).pinned = jb(v));
  LEAF("replay.list.entries[].partial", at(in.replay.list.entries, ix[0]).partial = jb(v));
  LEAF("replay.list.entries[].compat", at(in.replay.list.entries, ix[0]).compat = je(v, kCompat));
  LEAF("replay.list.entries[].share", at(in.replay.list.entries, ix[0]).share = je(v, kShare));   // [3.7 P-YEREL]
  LEAF("replay.list.entries[].share_note", at(in.replay.list.entries, ix[0]).share_note = js(v));
  LEAF("replay.list.entries[].share_progress", at(in.replay.list.entries, ix[0]).share_progress = float(jn(v)));
  // [3.5 EVT-UI] the event calendar
  // [3.7 W-LIDER] the leaderboard; a row's "v" = its 16 numbers (ui/stats_result.h kStatsColNames order; a shorter list leaves the rest 0)
  // [3.7 X-MASTER] the Sunucular board
  LEAF("own_key.available", in.own_key.available = jb(v));   // [3.7 Z-ANAHTAR]
  LEAF("own_key.kept", in.own_key.kept = jb(v) ? OwnKeyKept::Here : OwnKeyKept::None);
  LEAF("own_key.tail", in.own_key.tail = js(v));
  LEAF("own_key.busy", in.own_key.busy = jb(v));
  LEAF("own_key.checking", in.own_key.checking = jb(v));
  LEAF("own_key.note", in.own_key.note = jt(v));
  LEAF("own_key.note_good", in.own_key.note_good = jb(v));
  LEAF("servers.available", in.servers.available = jb(v));
  LEAF("servers.state", in.servers.state = je(v, kServersState));
  LEAF("servers.cached", in.servers.cached = jb(v));
  LEAF("servers.master", in.servers.master = js(v));
  LEAF("servers.master_typed", in.servers.master_typed = js(v));
  LEAF("servers.note", in.servers.note = js(v));
  LEAF("servers.busy", in.servers.busy = jb(v));
  LEAF("servers.pw_addr", in.servers.pw_addr = js(v));
  LEAF("servers.pw_name", in.servers.pw_name = js(v));
  LEAF("servers.pw_note", in.servers.pw_note = js(v));
  ARR("servers.rows", in.servers.rows);
  LEAF("servers.rows[].addr", at(in.servers.rows, ix[0]).addr = js(v));
  LEAF("servers.rows[].name", at(in.servers.rows, ix[0]).name = js(v));
  LEAF("servers.rows[].version", at(in.servers.rows, ix[0]).version = js(v));
  LEAF("servers.rows[].players", at(in.servers.rows, ix[0]).players = uint32_t(ji(v)));
  LEAF("servers.rows[].rooms", at(in.servers.rows, ix[0]).rooms = uint32_t(ji(v)));
  LEAF("servers.rows[].ping_ms", at(in.servers.rows, ix[0]).ping_ms = float(jn(v)));
  LEAF("servers.rows[].password", at(in.servers.rows, ix[0]).password = jb(v));
  LEAF("servers.rows[].compatible", at(in.servers.rows, ix[0]).compatible = jb(v));
  LEAF("servers.rows[].remembered", at(in.servers.rows, ix[0]).remembered = jb(v));
  LEAF("servers.rows[].current", at(in.servers.rows, ix[0]).current = jb(v));
  LEAF("stats.available", in.stats.available = jb(v));
  LEAF("stats.state", in.stats.state = je(v, kStatsState));
  LEAF("stats.on", in.stats.on = jb(v));
  LEAF("stats.sort", in.stats.sort = js(v));
  LEAF("stats.total", in.stats.total = uint32_t(ji(v)));
  LEAF("stats.busy", in.stats.busy = jb(v));
  LEAF("stats.note", in.stats.note = js(v));
  ARR("stats.rows", in.stats.rows);
  ARR("stats.mine", in.stats.mine);
  LEAF("stats.rows[].rank", at(in.stats.rows, ix[0]).rank = uint32_t(ji(v)));
  LEAF("stats.rows[].name", at(in.stats.rows, ix[0]).name = js(v));
  LEAF("stats.rows[].device", at(in.stats.rows, ix[0]).device = js(v));
  LEAF("stats.rows[].guest", at(in.stats.rows, ix[0]).guest = jb(v));
  LEAF("stats.rows[].mine", at(in.stats.rows, ix[0]).mine = jb(v));
  LEAF("stats.rows[].v", {
    if (v.t != J::Arr || v.a.size() > 16) throw BadValue{"array of at most 16 numbers expected"};
    for (size_t i = 0; i < v.a.size(); ++i) at(in.stats.rows, ix[0]).v[i] = uint64_t(ji(v.a[i]));
  });
  LEAF("stats.mine[].rank", at(in.stats.mine, ix[0]).rank = uint32_t(ji(v)));
  LEAF("stats.mine[].name", at(in.stats.mine, ix[0]).name = js(v));
  LEAF("stats.mine[].device", at(in.stats.mine, ix[0]).device = js(v));
  LEAF("stats.mine[].guest", at(in.stats.mine, ix[0]).guest = jb(v));
  LEAF("stats.mine[].mine", at(in.stats.mine, ix[0]).mine = jb(v));
  LEAF("stats.mine[].v", {
    if (v.t != J::Arr || v.a.size() > 16) throw BadValue{"array of at most 16 numbers expected"};
    for (size_t i = 0; i < v.a.size(); ++i) at(in.stats.mine, ix[0]).v[i] = uint64_t(ji(v.a[i]));
  });
  LEAF("events.available", in.events.available = jb(v));
  LEAF("events.pending", in.events.pending = jb(v));   // [3.7 X-ODA H-129]
  LEAF("events.state", in.events.state = je(v, kEvtState));
  LEAF("events.problem", in.events.problem = js(v));
  LEAF("events.more", in.events.more = jb(v));
  LEAF("events.busy", in.events.busy = jb(v));
  LEAF("events.note", in.events.note = js(v));
  LEAF("events.can_calendar", in.events.can_calendar = jb(v));
  LEAF("events.can_maybe", in.events.can_maybe = jb(v));   // [3.5 EVT-BELKI]
  LEAF("events.calendar_link", in.events.calendar_link = jb(v));
  LEAF("events.utc_only", in.events.utc_only = jb(v));
  LEAF("events.home_have", in.events.home_have = jb(v));
  LEAF("events.home_title", in.events.home_title = js(v));
  LEAF("events.home_when", in.events.home_when = js(v));
  LEAF("events.home_until", in.events.home_until = js(v));
  LEAF("events.home_soon", in.events.home_soon = jb(v));
  LEAF("events.reminder", in.events.reminder = jb(v));
  LEAF("events.rem_title", in.events.rem_title = js(v));
  LEAF("events.rem_when", in.events.rem_when = js(v));
  LEAF("events.default_day", in.events.default_day = ji(v));
  LEAF("events.default_minutes", in.events.default_minutes = ji(v));
  LEAF("events.days", {
    in.events.days.clear();
    if (v.t != J::Arr) throw BadValue{"array of day names expected"};
    for (const J& d : v.a) in.events.days.push_back(js(d));
  });
  ARR("events.rows", in.events.rows);
  LEAF("events.rows[].id", at(in.events.rows, ix[0]).id = js(v));
  LEAF("events.rows[].title", at(in.events.rows, ix[0]).title = js(v));
  LEAF("events.rows[].text", at(in.events.rows, ix[0]).text = js(v));
  LEAF("events.rows[].creator", at(in.events.rows, ix[0]).creator = js(v));
  LEAF("events.rows[].when", at(in.events.rows, ix[0]).when = js(v));
  LEAF("events.rows[].until", at(in.events.rows, ix[0]).until = js(v));
  LEAF("events.rows[].started", at(in.events.rows, ix[0]).started = jb(v));
  LEAF("events.rows[].soon", at(in.events.rows, ix[0]).soon = jb(v));
  LEAF("events.rows[].mine", at(in.events.rows, ix[0]).mine = jb(v));
  LEAF("events.rows[].busy", at(in.events.rows, ix[0]).busy = jb(v));
  LEAF("events.rows[].my_answer", at(in.events.rows, ix[0]).my_answer = ji(v));
  LEAF("events.rows[].coming", {   // names that come (the first one marked with a leading '*' is this device)
    UiEventRow& e = at(in.events.rows, ix[0]);
    if (v.t != J::Arr) throw BadValue{"array of names expected"};
    for (const J& n : v.a) {
      std::string nm = js(n);
      const bool me = !nm.empty() && nm[0] == '*';
      if (me) nm.erase(0, 1);
      e.answers.push_back(UiEventAnswer{nm, true, false, me});
      ++e.yes_n;
    }
  });
  LEAF("events.rows[].not_coming", {
    UiEventRow& e = at(in.events.rows, ix[0]);
    if (v.t != J::Arr) throw BadValue{"array of names expected"};
    for (const J& n : v.a) {
      std::string nm = js(n);
      const bool me = !nm.empty() && nm[0] == '*';
      if (me) nm.erase(0, 1);
      e.answers.push_back(UiEventAnswer{nm, false, false, me});
      ++e.no_n;
    }
  });
  LEAF("events.rows[].maybe", {   // [3.5 EVT-BELKI] names that said "Belki" (a leading '*' marks this device)
    UiEventRow& e = at(in.events.rows, ix[0]);
    if (v.t != J::Arr) throw BadValue{"array of names expected"};
    for (const J& n : v.a) {
      std::string nm = js(n);
      const bool me = !nm.empty() && nm[0] == '*';
      if (me) nm.erase(0, 1);
      e.answers.push_back(UiEventAnswer{nm, false, true, me});
      ++e.maybe_n;
    }
  });
  // [B5-2] the "Sunucu" tab of Tekrarlar
  LEAF("replay.list.server.available", in.replay.list.server.available = jb(v));
  LEAF("replay.list.server.tab", in.replay.list.server.tab = jb(v));
  LEAF("replay.list.server.state", in.replay.list.server.state = je(v, kSrvState));
  LEAF("replay.list.server.problem", in.replay.list.server.problem = js(v));
  LEAF("replay.list.server.more", in.replay.list.server.more = jb(v));
  LEAF("replay.list.server.hidden", in.replay.list.server.hidden = int(ji(v)));   // [3.7 P-CILA2 H-428]
  LEAF("replay.list.server.dl_active", in.replay.list.server.dl_active = jb(v));
  LEAF("replay.list.server.dl_waiting", in.replay.list.server.dl_waiting = jb(v));
  LEAF("replay.list.server.dl_title", in.replay.list.server.dl_title = js(v));
  LEAF("replay.list.server.dl_got", in.replay.list.server.dl_got = uint64_t(ji(v)));
  LEAF("replay.list.server.dl_total", in.replay.list.server.dl_total = uint64_t(ji(v)));
  LEAF("replay.list.server.dl_error", in.replay.list.server.dl_error = js(v));
  ARR("replay.list.server.entries", in.replay.list.server.entries);
  LEAF("replay.list.server.entries[].id", at(in.replay.list.server.entries, ix[0]).id = js(v));
  LEAF("replay.list.server.entries[].when", at(in.replay.list.server.entries, ix[0]).when = js(v));
  LEAF("replay.list.server.entries[].players", {
    auto& e = at(in.replay.list.server.entries, ix[0]);
    e.players.clear();
    if (v.t != J::Arr) throw BadValue{"array of names expected"};
    for (size_t i = 0; i < v.a.size(); ++i) e.players.push_back(UiReplaySeat{int(i), js(v.a[i])});
  });
  LEAF("replay.list.server.entries[].duration_ms", at(in.replay.list.server.entries, ix[0]).duration_ms = uint32_t(ji(v)));
  LEAF("replay.list.server.entries[].size_bytes", at(in.replay.list.server.entries, ix[0]).size_bytes = uint64_t(ji(v)));
  LEAF("replay.list.server.entries[].cached", at(in.replay.list.server.entries, ix[0]).cached = jb(v));
  LEAF("replay.list.server.entries[].src", at(in.replay.list.server.entries, ix[0]).src = js(v));   // [3.7 P-YEREL]
  LEAF("replay.list.server.entries[].by", at(in.replay.list.server.entries, ix[0]).by = js(v));
  LEAF("replay.player.room_name", in.replay.player.room_name = js(v));
  LEAF("replay.player.when", in.replay.player.when = js(v));
  LEAF("replay.player.paused", in.replay.player.paused = jb(v));
  LEAF("replay.player.speed", in.replay.player.speed = ji(v));
  LEAF("replay.player.round", in.replay.player.round = ji(v));
  LEAF("replay.player.rounds", in.replay.player.rounds = ji(v));
  LEAF("replay.player.t_ms", in.replay.player.t_ms = uint32_t(ji(v)));
  LEAF("replay.player.total_ms", in.replay.player.total_ms = uint32_t(ji(v)));
  LEAF("replay.player.can_next_round", in.replay.player.can_next_round = jb(v));
  LEAF("replay.player.can_prev_round", in.replay.player.can_prev_round = jb(v));   // [DURUM-TEKRAR]
  LEAF("replay.player.seeking", in.replay.player.seeking = jb(v));
  LEAF("replay.player.seek_pct", in.replay.player.seek_pct = ji(v));   // [3.7 P-CILA4]
  LEAF("replay.player.ended", in.replay.player.ended = jb(v));
  // [3.6 G-ONE-CIKAN-2] «Öne çıkan anlar»: the rows (kinds = app/replay/highlights.h Kind values), the list's state, the current row
  LEAF("replay.player.hl_state", in.replay.player.hl_state = ji(v));
  LEAF("replay.player.hl_current", in.replay.player.hl_current = ji(v));
  LEAF("replay.player.can_analyse", in.replay.player.can_analyse = jb(v));   // [3.7 P-CILA4]
  LEAF("replay.player.can_clip", in.replay.player.can_clip = jb(v));   // [3.7 P-KLIP] «Paylaş» (the clip)
  LEAF("replay.player.video_filter", in.replay.player.video_filter = je(v, kFilter));   // [3.7 P-ANLAR]
  LEAF("replay.player.video_framed", in.replay.player.video_framed = jb(v));
  LEAF("replay.player.video_high", in.replay.player.video_high = jb(v));   // [3.7 P-VIDEO2]
  LEAF("replay.player.video_high_ok", in.replay.player.video_high_ok = ji(v));
  LEAF("replay.player.video_captions", in.replay.player.video_captions = jb(v));   // [3.7 P-VIDEO1]
  LEAF("replay.player.can_mark", in.replay.player.can_mark = jb(v));
  LEAF("replay.player.marked", in.replay.player.marked = ji(v));
  LEAF("replay.player.marked_ms", in.replay.player.marked_ms = uint32_t(ji(v)));
  LEAF("replay.player.highlights[].marked", at(in.replay.player.highlights, ix[0]).marked = jb(v));
  ARR("replay.player.highlights", in.replay.player.highlights);
  LEAF("replay.player.highlights[].round", at(in.replay.player.highlights, ix[0]).round = ji(v));
  LEAF("replay.player.highlights[].at_s", at(in.replay.player.highlights, ix[0]).at_s = uint32_t(ji(v)));
  LEAF("replay.player.highlights[].seats", at(in.replay.player.highlights, ix[0]).seats = uint8_t(ji(v)));
  LEAF("replay.player.highlights[].star", at(in.replay.player.highlights, ix[0]).star = jb(v));   // [3.7 P-ANALIZ]
  LEAF("replay.player.highlights[].talkers", at(in.replay.player.highlights, ix[0]).talkers = uint8_t(ji(v)));
  LEAF("replay.player.highlights[].talk", at(in.replay.player.highlights, ix[0]).talk = jb(v));
  LEAF("replay.player.highlights[].kinds", {
    auto& h = at(in.replay.player.highlights, ix[0]);
    h.kinds.clear();
    if (v.t != J::Arr) throw BadValue{"array of kind numbers expected"};
    for (size_t i = 0; i < v.a.size(); ++i) h.kinds.push_back(uint8_t(ji(v.a[i])));
  });
  LEAF("replay.player.highlights[].counts", {   // [3.7 P-ANLAR] per kind
    auto& h = at(in.replay.player.highlights, ix[0]);
    h.counts.clear();
    if (v.t != J::Arr) throw BadValue{"array of numbers expected"};
    for (size_t i = 0; i < v.a.size(); ++i) h.counts.push_back(uint16_t(ji(v.a[i])));
  });
  // problem: null removes the card, an object sets it (missing fields keep their defaults)
  LEAF("problem", { if (v.t == J::Null) in.problem.reset(); else throw BadValue{"object or null expected"}; });
  LEAF("problem.code", in.problem.emplace(in.problem.value_or(UiProblem())).code = je(v, kProblem));
  LEAF("problem.title", in.problem.emplace(in.problem.value_or(UiProblem())).title = jt(v));
  LEAF("problem.action", in.problem.emplace(in.problem.value_or(UiProblem())).action = jt(v));
  LEAF("problem.steps", {
    UiProblem& pr = in.problem.emplace(in.problem.value_or(UiProblem()));
    pr.steps.clear();
    if (v.t != J::Arr) throw BadValue{"array expected"};
    for (const J& e : v.a) pr.steps.push_back(jt(e));
  });
  LEAF("problem.fix", in.problem.emplace(in.problem.value_or(UiProblem())).fix = je(v, kFix));
  LEAF("problem.fix_label", in.problem.emplace(in.problem.value_or(UiProblem())).fix_label = jt(v));
  LEAF("problem.detail", in.problem.emplace(in.problem.value_or(UiProblem())).detail = js(v));
  LEAF("problem.detail_always_visible", in.problem.emplace(in.problem.value_or(UiProblem())).detail_always_visible = jb(v));
  LEAF("problem.own_identity", in.problem.emplace(in.problem.value_or(UiProblem())).own_identity = js(v));
  LEAF("problem.room_identity", in.problem.emplace(in.problem.value_or(UiProblem())).room_identity = js(v));
  LEAF("problem.recheck_label", in.problem.emplace(in.problem.value_or(UiProblem())).recheck_label = jt(v));   // track D
  LEAF("problem.recheck_emit", in.problem.emplace(in.problem.value_or(UiProblem())).recheck_emit = uint8_t(ji(v)));   // [REJOIN-1] [SEY-9]
  LEAF("problem.notice", in.problem.emplace(in.problem.value_or(UiProblem())).notice = jb(v));   // [SEY-9]
  LEAF("problem.main_label", in.problem.emplace(in.problem.value_or(UiProblem())).main_label = jt(v));
  LEAF("problem.main_emit", in.problem.emplace(in.problem.value_or(UiProblem())).main_emit = uint8_t(ji(v)));
  LEAF("problem.progress", in.problem.emplace(in.problem.value_or(UiProblem())).progress = float(jn(v)));
  LEAF("problem.version_refusal", in.problem.emplace(in.problem.value_or(UiProblem())).version_refusal = jb(v));   // [3.5 SURUM-BILDIRIM]
  // [v3.1 LDN-7] "ldn_card": "identity" | "lost:host_closed" | "full" | ... : the Switch host's Kablosuz card (ldn_cards.h)
  // as the problem; a later "problem" object can still edit it (its detail)
  LEAF("ldn_card", {
    const std::string t = js(v);
    const auto colon = t.find(':');
    switch_host::ldn::Card card{};
    switch_host::ldn::LostWhy why = switch_host::ldn::LostWhy::Other;
    if (!switch_host::ldn::card_from_name(t.substr(0, colon), &card)) throw BadValue{"unknown ldn_card '" + t + "'"};
    if (colon != std::string::npos && !switch_host::ldn::lost_from_name(t.substr(colon + 1), &why)) {
      throw BadValue{"unknown ldn_card reason '" + t + "'"};
    }
    in.problem = switch_host::ldn::make_card(card, why);
  });
  LEAF("lan_link", ui::ui_lan_link().store(ji(v)));   // [3.7 X-ODA H-173] the phone host's "no Wi-Fi" (-1 unknown, 0 none)
  // track D: the real DS BIOS
  LEAF("bios.status", in.bios.status = je(v, kBios));
  LEAF("bios.dir_display", in.bios.dir_display = js(v));
  LEAF("bios.bad_files", {
    in.bios.bad_files.clear();
    if (v.t != J::Arr) throw BadValue{"array expected"};
    for (const J& e : v.a) in.bios.bad_files.push_back(js(e));
  });
  ARR("toasts", in.toasts);
  LEAF("toasts[].id", at(in.toasts, ix[0]).id = uint32_t(ji(v)));
  LEAF("toasts[].text", at(in.toasts, ix[0]).text = jt(v));
  LEAF("toasts[].kind", at(in.toasts, ix[0]).kind = je(v, kToast));
  LEAF("toasts[].age_s", at(in.toasts, ix[0]).age_s = float(jn(v)));
  LEAF("toasts[].ttl_s", at(in.toasts, ix[0]).ttl_s = float(jn(v)));
  LEAF("toasts[].wrap", at(in.toasts, ix[0]).wrap = jb(v));   // [3.7 Q-IOS4]
  ARR("text_overrides", in.text_overrides);
  LEAF("text_overrides[].field", at(in.text_overrides, ix[0]).field = js(v));
  LEAF("text_overrides[].text", at(in.text_overrides, ix[0]).text = js(v));
  LEAF("text_overrides[].serial", at(in.text_overrides, ix[0]).serial = uint32_t(ji(v)));
  // [v3-pub] the Kurulum board
  LEAF("setup.enabled", in.setup.enabled = jb(v));
  LEAF("setup.fixed_paths", in.setup.fixed_paths = jb(v));
  LEAF("setup.can_pick", in.setup.can_pick = jb(v));
  LEAF("setup.can_drop", in.setup.can_drop = jb(v));
  LEAF("setup.ready", in.setup.ready = jb(v));
  LEAF("setup.first_run", in.setup.first_run = jb(v));
  LEAF("setup.note", in.setup.note = jt(v));
  LEAF("setup.note_bad", in.setup.note_bad = jb(v));
  LEAF("setup.files[].state", at(in.setup.files, ix[0]).state = je(v, kSetupFile));
  LEAF("setup.files[].path_display", at(in.setup.files, ix[0]).path_display = js(v));
  LEAF("setup.files[].problem", at(in.setup.files, ix[0]).problem = jt(v));
  // [v22-party] V22 online party
  LEAF("party_room.active", in.party_room.active = jb(v));
  LEAF("party_room.local_players", in.party_room.local_players = ji(v));
  LEAF("party_room.seating", in.party_room.seating = jb(v));
  LEAF("party_room.names", {
    in.party_room.names.clear();
    if (v.t != J::Arr) throw BadValue{"array expected"};
    for (const J& e : v.a) in.party_room.names.push_back(js(e));
  });
  // [v3-voice] voice chat
  LEAF("voice.available", in.voice.available = jb(v));
  LEAF("voice.enabled", in.voice.enabled = jb(v));
  LEAF("voice.volume", in.voice.volume = ji(v));
  LEAF("voice.always_on", in.voice.always_on = jb(v));
  LEAF("voice.mic", in.voice.mic = js(v));
  LEAF("voice.mics", {
    in.voice.mics.clear();
    if (v.t != J::Arr) throw BadValue{"array expected"};
    for (const J& e : v.a) in.voice.mics.push_back(js(e));
  });
  LEAF("voice.ptt_key", in.voice.ptt_key = js(v));
  LEAF("voice.ptt_pad", in.voice.ptt_pad = js(v));
  LEAF("voice.ptt_key_label", in.voice.ptt_key_label = js(v));
  LEAF("voice.ptt_pad_label", in.voice.ptt_pad_label = js(v));
  LEAF("voice.ptt_key_used_by_game", in.voice.ptt_key_used_by_game = jb(v));
  LEAF("voice.ptt_pad_used_by_game", in.voice.ptt_pad_used_by_game = jb(v));
  LEAF("voice.binding_key", in.voice.binding_key = jb(v));
  LEAF("voice.binding_pad", in.voice.binding_pad = jb(v));
  LEAF("voice.link", in.voice.link = je(v, kVoiceLink));
  LEAF("voice.in_room", in.voice.in_room = jb(v));
  LEAF("voice.talking", in.voice.talking = jb(v));
  LEAF("voice.ptt_down", in.voice.ptt_down = jb(v));
  LEAF("voice.mic_level", in.voice.mic_level = float(jn(v)));
  LEAF("voice.mic_open", in.voice.mic_open = jb(v));
  LEAF("voice.mic_silent", in.voice.mic_silent = jb(v));
  LEAF("voice.test_source", in.voice.test_source = jb(v));
  LEAF("voice.seats[].speaking", at(in.voice.seats, ix[0]).speaking = jb(v));
  LEAF("voice.seats[].muted", at(in.voice.seats, ix[0]).muted = jb(v));
  LEAF("voice.seats[].has_voice", at(in.voice.seats, ix[0]).has_voice = jb(v));
  // [v3-voice2]
  LEAF("voice.mic_gain", in.voice.mic_gain = ji(v));
  LEAF("voice.echo_cancel", in.voice.echo_cancel = jb(v));
  LEAF("voice.noise_suppress", in.voice.noise_suppress = jb(v));
  LEAF("voice.agc", in.voice.agc = jb(v));
  LEAF("voice.toggle_key", in.voice.toggle_key = js(v));
  LEAF("voice.toggle_key_label", in.voice.toggle_key_label = js(v));
  LEAF("voice.toggle_key_conflict", in.voice.toggle_key_conflict = jb(v));
  LEAF("voice.binding_toggle", in.voice.binding_toggle = jb(v));
  LEAF("voice.gesture", in.voice.gesture = float(jn(v)));
  LEAF("voice.always_on_override", in.voice.always_on_override = jb(v));   // RV-E3
  // [v3-switch-voice]
  LEAF("voice.mic_kind", in.voice.mic_kind = uint8_t(ji(v)));
  LEAF("voice.can_talk", in.voice.can_talk = jb(v));
  LEAF("voice.mic_failed", in.voice.mic_failed = jb(v));
  LEAF("voice.mic_live", in.voice.mic_live = jb(v));   // [v3-voice2] V3R-2
  // [3.6 MIK-TEST]
  LEAF("voice.mic_test", in.voice.mic_test = jb(v));
  LEAF("voice.mic_test_listen", in.voice.mic_test_listen = jb(v));
  LEAF("voice.mic_test_state", in.voice.mic_test_state = uint8_t(ji(v)));
  LEAF("voice.mic_test_level", in.voice.mic_test_level = float(jn(v)));
  LEAF("voice.mic_test_peak", in.voice.mic_test_peak = float(jn(v)));
  LEAF("voice.mic_test_gate", in.voice.mic_test_gate = float(jn(v)));
  LEAF("voice.mic_test_speech", in.voice.mic_test_speech = jb(v));
  ARR("debug_cmds", in.debug_cmds);
  LEAF("debug_cmds[].verb", at(in.debug_cmds, ix[0]).verb = js(v));
  LEAF("debug_cmds[].arg", at(in.debug_cmds, ix[0]).arg = js(v));
  LEAF("debug_cmds[].serial", at(in.debug_cmds, ix[0]).serial = uint32_t(ji(v)));
}

#undef LEAF
#undef ARR

const Table& table() {
  static const Table t;
  return t;
}

// pattern: "room.members[].name" for the concrete path room.members[3].name (indices collected in `ix`)
bool apply(UiFrameInput& in, const std::string& pat, Idx& ix, const J& v, std::string* err) {
  const Table& t = table();
  const auto leaf = t.leaf.find(pat);
  if (leaf != t.leaf.end() && !(v.t == J::Obj && pat == "problem")) {
    try {
      leaf->second(in, ix, v);
    } catch (const BadValue& b) {
      *err = pat + ": " + b.what;
      return false;
    }
    return true;
  }
  if (v.t == J::Obj) {
    if (pat == "problem" && !in.problem) in.problem.emplace();
    for (const auto& kv : v.o) {
      if (pat.empty() && kv.first == "base") continue;
      if (!apply(in, pat.empty() ? kv.first : pat + "." + kv.first, ix, kv.second, err)) return false;
    }
    return true;
  }
  if (v.t == J::Arr) {
    const auto arr = t.arrays.find(pat + "[]");
    if (v.a.empty() && arr != t.arrays.end()) {
      arr->second(in, ix);
      return true;
    }
    for (size_t i = 0; i < v.a.size(); ++i) {
      ix.push_back(int(i));
      const bool ok = v.a[i].t == J::Null || apply(in, pat + "[]", ix, v.a[i], err);  // null = keep that element
      ix.pop_back();
      if (!ok) return false;
    }
    return true;
  }
  *err = "unknown field '" + pat + "'";
  return false;
}

}  // namespace

const SonanSimSpec& state_sonan_sim() { return g_sonan_sim; }

bool load_state_file(const std::string& path, UiFrameInput& out, std::string* error) {
  g_sonan_sim = SonanSimSpec{};
  std::ifstream f(path);
  if (!f) {
    if (error != nullptr) *error = "cannot open " + path;
    return false;
  }
  std::stringstream ss;
  ss << f.rdbuf();
  const std::string src = ss.str();
  Parser p(src);
  J root;
  if (!p.value(root) || root.t != J::Obj) {
    if (error != nullptr) *error = path + ": " + (p.err.empty() ? std::string("top level must be an object") : p.err);
    return false;
  }
  std::string base = "home";
  for (const auto& kv : root.o) {
    if (kv.first == "base") base = kv.second.s;
  }
  UiFrameInput in;
  if (!fixture_for(base, in)) {
    if (error != nullptr) *error = path + ": unknown base fixture '" + base + "'";
    return false;
  }
  Idx ix;
  std::string err;
  if (!apply(in, "", ix, root, &err)) {
    if (error != nullptr) *error = path + ": " + err;
    return false;
  }
  out = in;
  return true;
}

}  // namespace blt2::tools
