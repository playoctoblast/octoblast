// app20/lansrv/src/lobby_wire.cpp -- see lobby_wire.h.
#include "lobby_wire.h"

#include "app/internal.h"   // v3.1 LCAP: room_lcap_value (lobby_proto.cpp)
#include "app/json.h"
#include "app/utf8.h"

namespace lansrv {

using blt2::app::json::Value;

namespace {

// serde_json::from_str(s.trim()): str::trim (Unicode White_Space)
std::string rust_trim(const std::string& s) { return trim_unicode(s); }

// serde_json::from_value::<SeatCaps>: every field optional (#[serde(default)]), unknown fields ignored, but a field
// of the wrong type (null included for the bools) or a lan_port outside u16 fails the whole caps (absent).
std::optional<Caps> read_caps(const Value* v) {
  if (!v || !v->is_object()) return std::nullopt;
  Caps c;
  for (const char* k : {"parent", "lan_server", "hostmig"}) {
    const Value* x = v->find(k);
    if (!x) continue;
    if (!x->is_bool()) return std::nullopt;
    const bool b = x->as_bool(false);
    if (k[0] == 'p') {
      c.parent = b;
    } else if (k[0] == 'l') {
      c.lan_server = b;
    } else {
      c.hostmig = b;
    }
  }
  if (const Value* x = v->find("lan_port")) {
    if (x->is_int() && x->as_int() >= 0 && x->as_int() <= 65535) {
      c.lan_port = static_cast<int>(x->as_int());
    } else if (!x->is_null()) {
      return std::nullopt;
    }
  }
  return c;
}

Value caps_json(const Caps& c) {
  Value o = Value::object();
  o.set("parent", c.parent);
  o.set("lan_server", c.lan_server);
  if (c.lan_port) o.set("lan_port", *c.lan_port);
  o.set("hostmig", c.hostmig);
  return o;
}

Value match_json(const MatchInfo& m) {
  Value o = Value::object();
  o.set("parent_slot", static_cast<int>(m.parent_slot));
  if (m.host_statue) o.set("host_statue", true);
  if (m.parent_lost) o.set("parent_lost", true);
  return o;
}

// 3.5 LANSRV-PAR: the spectator lane's requests as serde reads them (proto/lobby.rs ClientRequest SpectateRoom,
// PollSpectate, LeaveSpectate, RejoinRoom): every required field present with its type (u8 / u32 in range, strings),
// Option fields absent or null, unknown fields ignored. Returns 0 = not one of these variants, 1 = parsed, -1 = malformed.
int parse_spect_request(const std::string& t, LobbyRequest* out) {
  Value v;
  if (!blt2::app::json::parse(t, v, nullptr)) return 0;
  if (v.is_string() && v.as_string() == "ListCasts") {   // 3.7 P-LANCAST: a dedicated server's unit request (CAST_OFF here)
    LobbyRequest r;
    r.spect_req = true;
    r.req.kind = ClientRequest::Kind::PollSpectate;
    r.cast_req = LobbyRequest::CastReq::Other;
    *out = std::move(r);
    return 1;
  }
  if (!v.is_object() || v.members().size() != 1) return 0;
  const std::string& variant = v.members()[0].first;
  using K = ClientRequest::Kind;
  using SR = LobbyRequest::SeedReq;
  K kind;
  SR seed_req = SR::None;
  using CR = LobbyRequest::CastReq;
  CR cast_req = CR::None;
  if (variant == "CastHost") {   // 3.7 P-LANCAST (lobby_cast.rs)
    kind = K::PollSpectate;   // a placeholder, as for the seed requests
    cast_req = CR::Host;
  } else if (variant == "CastOpen" || variant == "CastPoll" || variant == "CastClose" || variant == "ListCasts") {
    // a dedicated server's requests: a LAN server answers CAST_OFF (lobby_cast.rs cast_enabled), whatever the body
    LobbyRequest r;
    r.spect_req = true;
    r.req.kind = K::PollSpectate;
    r.cast_req = CR::Other;
    *out = std::move(r);
    return 1;
  } else if (variant == "SeedHost" || variant == "SeedPoll" || variant == "JoinAnswer") {   // 3.6 DURUM-LANSRV (lobby_seed.rs)
    kind = K::PollSpectate;   // a placeholder: seed_req says which one (the app's ClientRequest has no such kind)
    seed_req = variant == "SeedHost" ? SR::Host : variant == "SeedPoll" ? SR::Poll : SR::Answer;
  } else if (variant == "SpectateRoom") {
    kind = K::SpectateRoom;
  } else if (variant == "PollSpectate") {
    kind = K::PollSpectate;
  } else if (variant == "LeaveSpectate") {
    kind = K::LeaveSpectate;
  } else if (variant == "RejoinRoom") {
    kind = K::RejoinRoom;
  } else {
    return 0;
  }
  const Value& b = v.members()[0].second;
  if (!b.is_object()) return -1;
  bool ok = true;
  auto str = [&](const char* k) -> std::string {
    const Value* x = b.find(k);
    if (!x || !x->is_string()) {
      ok = false;
      return std::string();
    }
    return x->as_string();
  };
  auto uint = [&](const char* k, int64_t max) -> int64_t {
    const Value* x = b.find(k);
    if (!x || !x->is_int() || x->as_int() < 0 || x->as_int() > max) {
      ok = false;
      return 0;
    }
    return x->as_int();
  };
  auto opt_str = [&](const char* k) -> std::optional<std::string> {
    const Value* x = b.find(k);
    if (!x || x->is_null()) return std::nullopt;
    if (!x->is_string()) {
      ok = false;
      return std::nullopt;
    }
    return x->as_string();
  };
  auto opt_u32 = [&](const char* k) {
    const Value* x = b.find(k);
    if (!x || x->is_null()) return;
    if (!x->is_int() || x->as_int() < 0 || x->as_int() > 0xFFFFFFFFll) ok = false;
  };
  LobbyRequest r;
  r.spect_req = true;
  r.req.kind = kind;
  r.req.room_id = str("room_id");
  // 3.6 DURUM-LANSRV (request_ext): SpectateRoom / RejoinRoom "seed" (true only; anything else reads as absent)
  if (const Value* sv = b.find("seed"); sv && sv->is_bool() && sv->as_bool(false)) r.seed = true;
  if (cast_req == CR::Host) {
    r.seed = false;
    r.cast_req = cast_req;
    r.req.slot = static_cast<int>(uint("slot", 255));
    r.req.player_token = opt_str("player_token");
    r.req.watch = str("watch");
    const Value* o = b.find("on");
    if (!o || !o->is_bool()) {
      ok = false;
    } else {
      r.cast_on = o->as_bool(false);
    }
    if (!ok) return -1;
    *out = std::move(r);
    return 1;
  }
  if (seed_req != SR::None) {
    r.seed = false;
    r.seed_req = seed_req;
    r.req.slot = static_cast<int>(uint("slot", 255));
    r.req.player_token = opt_str("player_token");
    if (seed_req == SR::Host) r.req.watch = str("watch");
    if (seed_req == SR::Answer) {
      r.seed_spect = static_cast<uint8_t>(uint("spect", 255));
      const Value* a = b.find("accept");
      if (!a || !a->is_bool()) {
        ok = false;
      } else {
        r.seed_accept = a->as_bool(false);
      }
    }
    if (!ok) return -1;
    *out = std::move(r);
    return 1;
  }
  switch (kind) {
    case K::SpectateRoom:
      r.req.player_name = str("player_name");
      r.req.client_build = opt_str("client_build");
      opt_u32("net_proto");
      r.req.watch = str("watch");
      r.req.spect_mode = str("mode");
      if (const Value* cv = b.find("code"); cv && cv->is_string() && blt2::app::utf8::decode(cv->as_string()).size() <= 32)
        r.req.join_code = cv->as_string();   // 3.5 SEC-8 (request_ext): a string of at most 32 characters, else absent
      break;
    case K::PollSpectate:
    case K::LeaveSpectate:
      r.req.spect = static_cast<int>(uint("spect", 255));
      r.req.spect_token = str("spect_token");
      if (kind == K::LeaveSpectate) {   // 3.7 N-DONUS (request_ext `end`): a malformed value reads as absent
        if (const Value* ev = b.find("end"); ev && ev->is_string()) {
          const std::string& e = ev->as_string();
          bool good = !e.empty() && e.size() <= 40;
          for (char c : e) good = good && ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '@');
          if (good) r.end = e;
        }
      }
      break;
    default:   // RejoinRoom
      r.req.slot = static_cast<int>(uint("slot", 255));
      r.req.rejoin_key = str("rejoin_key");
      r.req.watch = str("watch");
      r.req.client_build = opt_str("client_build");
      opt_u32("net_proto");
      break;
  }
  if (!ok) return -1;
  *out = std::move(r);
  return 1;
}

}  // namespace

bool parse_lobby_request(const std::string& line, LobbyRequest* out) {
  if (!utf8_valid(line)) return false;
  const std::string t = rust_trim(line);
  std::string err;
  LobbyRequest r;
  // 3.5 LANSRV-PAR: the spectator lane's variants first (the app's parser knows them as a client only)
  if (const int sp = parse_spect_request(t, out); sp != 0) return sp > 0;
  if (!blt2::app::parse_request(t, r.req, &err)) return false;
  using K = ClientRequest::Kind;
  if (r.req.kind == K::CreateRoom || r.req.kind == K::JoinRoom) {
    Value v;
    if (blt2::app::json::parse(t, v, nullptr) && v.is_object() && v.members().size() == 1) {
      const Value& body = v.members()[0].second;
      r.caps = read_caps(body.find("caps"));
      if (r.req.kind == K::CreateRoom) {
        const Value* ro = body.find("rehome_of");
        if (ro && ro->is_string()) r.rehome_of = ro->as_string();
      }
      // 3.7 P-YEREL-LANSRV (proto/lobby.rs request_ext: `sim`, REPLAY-SIMID): the app's simulation id, as watch_valid says
      const Value* sm = body.find("sim");
      if (sm && sm->is_string() && sm->as_string().size() == 64 &&
          sm->as_string().find_first_not_of("0123456789abcdef") == std::string::npos)
        r.sim = sm->as_string();
    }
  }
  // v3.1 LCAP + B10 (request_ext): CreateRoom "l_max", PollRoom "ping_ms" (lobby_proto.cpp read them leniently)
  if (r.req.kind == K::CreateRoom && r.req.l_max) r.l_max = static_cast<uint32_t>(*r.req.l_max);
  if (r.req.kind == K::PollRoom && r.req.ping_ms) r.ping_ms = static_cast<uint32_t>(*r.req.ping_ms);
  // 3.5 BOT-2 (request_ext, BOT-1): CreateRoom / JoinRoom "take" (true only), PollRoom "com" (an aid bitmap of aids 1..7:
  // at most 0xFE and never aid 0; anything else reads as absent)
  if (r.req.kind == K::CreateRoom || r.req.kind == K::JoinRoom) r.take = r.req.take;
  if (r.req.kind == K::PollRoom && r.req.com && *r.req.com >= 0 && *r.req.com <= 0xFE && (*r.req.com & 1) == 0)
    r.com = static_cast<uint8_t>(*r.req.com);
  // 3.5 GEC-1 (request_ext): PollRoom "free", the same rule as "com"
  if (r.req.kind == K::PollRoom && r.req.free && *r.req.free >= 0 && *r.req.free <= 0xFE && (*r.req.free & 1) == 0)
    r.free = static_cast<uint8_t>(*r.req.free);
  *out = std::move(r);
  return true;
}

std::string lobby_response_line(const LobbyResponse& r) {
  std::string base = blt2::app::to_json_line(r.resp);
  if (!r.error_code && r.summary_rehome_of.empty() && r.player_caps.empty() && !r.room_match && r.player_aid.empty() &&
      r.player_slow.empty() && r.summary_l_max.empty() && !r.room_lcap && !r.room_bets && r.player_gone_why.empty() && !r.room_departed &&
      r.summary_com_seats.empty() && r.summary_free_seats.empty() && !r.room_takers && !r.room_voice_key && r.summary_private.empty() &&
      !r.room_join_code && !r.room_cast_ok && !r.room_cast && !r.room_left_out)
    return base;
  Value v;
  if (!blt2::app::json::parse(base, v, nullptr) || !v.is_object() || v.members().size() != 1) return base;
  const std::string variant = v.members()[0].first;
  Value* body = v.find(variant);
  if (!body || !body->is_object()) return base;
  if (r.error_code && variant == "Error") body->set("code", *r.error_code);
  if ((!r.summary_rehome_of.empty() || !r.summary_l_max.empty() || !r.summary_com_seats.empty() || !r.summary_free_seats.empty() ||
       !r.summary_private.empty()) &&
      variant == "RoomList") {
    if (Value* rooms = body->find("rooms")) {
      for (Value& s : rooms->items()) {
        auto it = r.summary_rehome_of.find(s["room_id"].as_string());
        if (it != r.summary_rehome_of.end()) s.set("rehome_of", it->second);
        auto lm = r.summary_l_max.find(s["room_id"].as_string());   // v3.1 LCAP: RoomSummaryExt.l_max, after rehome_of
        if (lm != r.summary_l_max.end()) s.set("l_max", lm->second);
        auto cs = r.summary_com_seats.find(s["room_id"].as_string());   // 3.5 BOT-2: RoomSummaryExt.com_seats (LAN: after l_max)
        if (cs != r.summary_com_seats.end()) s.set("com_seats", cs->second);
        auto fs = r.summary_free_seats.find(s["room_id"].as_string());   // 3.5 GEC-1: RoomSummaryExt.free_seats (after com_seats)
        if (fs != r.summary_free_seats.end()) s.set("free_seats", fs->second);
        if (r.summary_private.count(s["room_id"].as_string())) s.set("private", true);   // 3.5 SEC-8: RoomSummaryExt.private, after free_seats
      }
    }
  }
  if ((!r.player_caps.empty() || r.room_match || !r.player_aid.empty() || !r.player_slow.empty() || r.room_lcap || r.room_bets ||
       !r.player_gone_why.empty() || r.room_departed || r.room_takers || r.room_voice_key || r.room_join_code || r.room_cast_ok ||
       r.room_cast || r.room_left_out) &&
      (variant == "JoinedRoom" || variant == "RoomState")) {
    if (Value* room = body->find("room")) {
      if (Value* players = room->find("players")) {
        for (Value& p : players->items()) {
          auto it = r.player_caps.find(static_cast<int>(p["slot"].as_int(-1)));
          if (it != r.player_caps.end()) p.set("caps", caps_json(it->second));
          // v3.1 NAME-SEAT: LobbyPlayerExt.aid, after caps
          auto ai = r.player_aid.find(static_cast<int>(p["slot"].as_int(-1)));
          if (ai != r.player_aid.end()) p.set("aid", ai->second);
          // v3.1 B9 (3.5 LANSRV-OZET): LobbyPlayerExt.slow, after aid
          auto sl = r.player_slow.find(static_cast<int>(p["slot"].as_int(-1)));
          if (sl != r.player_slow.end()) p.set("slow", sl->second);
          // 3.5 VI-1: LobbyPlayerExt.gone_why, after slow
          auto gw = r.player_gone_why.find(static_cast<int>(p["slot"].as_int(-1)));
          if (gw != r.player_gone_why.end()) p.set("gone_why", gw->second);
        }
      }
      if (r.room_match) room->set("match", match_json(*r.room_match));  // RoomDetailExt.match, after chat
      if (r.room_lcap) room->set("lcap", blt2::app::room_lcap_value(*r.room_lcap));   // v3.1 LCAP + B10, after match
      if (r.room_bets) room->set("bets", blt2::app::bets_value(*r.room_bets));          // v3.1 B13, after lcap
      if (r.room_departed) room->set("departed", blt2::app::departed_value(*r.room_departed));   // 3.5 VI-1, after bets
      if (r.room_takers) {   // 3.5 BOT-2 (proto/lobby.rs Taker: name, aid when known, done when true), after departed
        Value tl = Value::array();
        for (const auto& t : *r.room_takers) {
          Value e = Value::object();
          e.set("name", t.name);
          if (t.aid) e.set("aid", *t.aid);
          if (t.done) e.set("done", true);
          if (t.rtt_ms) e.set("rtt_ms", *t.rtt_ms);   // 3.6 A-YERINE-GEC (H-120): after done, as serde writes it
          if (t.voice) e.set("voice", *t.voice);      // 3.7 X-GIRIS (H-106): after rtt_ms
          tl.push(std::move(e));
        }
        room->set("takers", std::move(tl));
      }
      if (r.room_voice_key) room->set("voice_key", *r.room_voice_key);   // SEC-3 (RoomDetailExt.voice_key), after takers
      if (r.room_join_code) room->set("join_code", *r.room_join_code);   // 3.5 SEC-8 (RoomDetailExt.join_code), after voice_key
      if (r.room_cast_ok) room->set("cast_ok", true);   // 3.7 P-LANCAST (RoomDetailExt.cast_ok / cast), after join_code
      if (r.room_cast) room->set("cast", true);
      if (r.room_left_out) room->set("left_out", blt2::app::left_out_value(*r.room_left_out));   // 3.7 X-GIRIS, after cast
    }
  }
  return blt2::app::json::dump(v);
}

}  // namespace lansrv
