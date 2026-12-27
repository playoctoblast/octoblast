// [EVT-SRV] the client's wire code for the server's event calendar (docs/v35/EVT-SRV.md §3): the request lines byte for byte
// as net/blt2-net/tests/golden/lobby_events.txt has them (the Rust server wrote them), the server's text cleaning code point for
// code point (events_clean.txt), the answer parsers with every golden answer and with hostile input, and the lobby codec's
// pass-through of the lines.
#include <string>
#include <vector>

#include "app/app_api.h"
#include "app/events/event_wire.h"
#include "app/json.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2::app;

namespace {

std::string golden_file(const char* name) {
  std::string here = __FILE__;
  const auto cut = here.rfind("app20/tests/app_tests/");
  if (cut == std::string::npos) return std::string();
  return blt2::test::read_file(here.substr(0, cut) + "net/blt2-net/tests/golden/" + name);
}

std::vector<std::string> lines_of(const std::string& file) {
  std::vector<std::string> out;
  size_t i = 0;
  while (i < file.size()) {
    size_t j = file.find('\n', i);
    if (j == std::string::npos) j = file.size();
    const std::string line = file.substr(i, j - i);
    if (!line.empty() && line[0] != '#') out.push_back(line);
    i = j + 1;
  }
  return out;
}

std::vector<std::string> golden(const char* prefix) {
  std::vector<std::string> out;
  for (const std::string& l : lines_of(golden_file("lobby_events.txt"))) {
    if (l.rfind(prefix, 0) != 0) continue;
    std::string rest = l.substr(std::string(prefix).size());
    while (!rest.empty() && rest[0] == ' ') rest.erase(0, 1);
    out.push_back(rest);
  }
  return out;
}

const std::string kId = "0011223344556677";
const std::string kTok = "a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0";
const std::string kKey = "5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f";

evt::Draft cuma() {
  evt::Draft d;
  d.title = "Cuma gecesi";
  d.start_unix = 1795000000;
  d.room = "Oda 1";
  d.text = "8 kişi, \"savaş\" modu";
  d.name = "Ali";
  return d;
}

std::string event_json(const std::string& fields_after_id) {
  return "{\"id\":\"" + kId + "\"" + fields_after_id + "}";
}
const char* kGoodFields =
    ",\"title\":\"Gece\",\"start_unix\":1795000000,\"room\":\"\",\"text\":\"\",\"creator\":\"Ali\",\"created_unix\":1794900000,\"rev\":1,"
    "\"answers\":[]";

}  // namespace

TEST(evt_request_lines_are_the_golden_lines) {
  const std::vector<std::string> req = golden("REQ");
  CHECK(req.size() == 12);   // 8 EVT-SRV lines, then the 4 lines of an app that knows "Belki" (EVT-BELKI)
  if (req.size() < 12) return;
  CHECK_EQ(evt::list_request(0, ""), req[0]);
  CHECK_EQ(evt::list_request(2, kKey), req[1]);
  CHECK_EQ(evt::create_request(cuma()), req[2]);
  evt::Draft e;
  e.title = "Cumartesi gecesi";
  e.start_unix = 1795086400;
  e.name = "Ali";
  CHECK_EQ(evt::edit_request(kId, kTok, e), req[3]);
  CHECK_EQ(evt::delete_request(kId, kTok), req[4]);
  CHECK_EQ(evt::answer_request(kId, kKey, "Bea", evt::Answer::Yes), req[5]);
  CHECK_EQ(evt::answer_request(kId, kKey, "Bea", evt::Answer::No), req[6]);
  CHECK_EQ(evt::answer_request(kId, kKey, "Bea", evt::Answer::None), req[7]);
  // [3.5 EVT-BELKI] the app that knows the third answer says so on the lines that matter; the default (false) is the EVT-SRV line above
  CHECK_EQ(evt::list_request(0, "", true), req[8]);
  CHECK_EQ(evt::list_request(2, kKey, true), req[9]);
  CHECK_EQ(evt::answer_request(kId, kKey, "Bea", evt::Answer::Yes, true), req[10]);
  CHECK_EQ(evt::answer_request(kId, kKey, "Bea", evt::Answer::Maybe, true), req[11]);
  CHECK(evt::answer_request(kId, kKey, "Bea", evt::Answer::Maybe, false).empty());   // never "maybe" without saying the word is known
  // LAN mode: the C++ LAN server (app20/lansrv, also inside the app and on the Switch) reads requests with parse_request,
  // which knows no event request: every event line is refused there ("Gecersiz istek.", server.cpp), never half handled
  for (const std::string& l : req) {
    ClientRequest parsed;
    std::string err;
    CHECK(!parse_request(l, parsed, &err));
  }
  // the lobby codec sends the line as it is
  ClientRequest r;
  r.kind = ClientRequest::Kind::Event;
  r.evt_line = req[2];
  CHECK_EQ(to_json_line(r), req[2]);
}

TEST(evt_requests_refuse_bad_fields) {
  evt::Draft d = cuma();
  CHECK(evt::list_request(0, "XYZ").empty());
  CHECK(evt::list_request(0, kKey.substr(1)).empty());
  CHECK(evt::edit_request("../../etc/passwd", kTok, d).empty());
  CHECK(evt::edit_request(kId, kTok + "0", d).empty());
  CHECK(evt::delete_request(kId, "A0A0A0A0A0A0A0A0A0A0A0A0A0A0A0A0").empty());
  CHECK(evt::answer_request(kId, kKey, "\x1b[[[", evt::Answer::Yes).empty());   // nothing left of the name
  d.title = "\x1b\n\t";
  CHECK(evt::create_request(d).empty());
  d = cuma();
  d.name = "  [ ";
  CHECK(evt::create_request(d).empty());
  d = cuma();
  d.start_unix = -5;
  CHECK(evt::create_request(d).empty());
  // the texts are cleaned before they leave
  d = cuma();
  d.title = "\x1b[31mGece\xe2\x80\xae";   // ESC and U+202E
  const std::string line = evt::create_request(d);
  CHECK(line.find("\"title\":\"[31mGece\"") != std::string::npos);
  uint8_t b[16];
  for (int i = 0; i < 16; ++i) b[i] = uint8_t(i * 17);
  CHECK_EQ(evt::secret_from_bytes(b), std::string("00112233445566778899aabbccddeeff"));
  CHECK(evt::secret_valid(evt::secret_from_bytes(b)));
  CHECK(evt::start_ok(1000, 1300) && !evt::start_ok(999, 1300) && evt::start_ok(1300 + evt::kAheadSecs, 1300) &&
        !evt::start_ok(1301 + evt::kAheadSecs, 1300));
}

TEST(evt_cleaning_is_the_servers) {
  const std::vector<std::string> v = lines_of(golden_file("events_clean.txt"));
  CHECK(v.size() >= 20);
  for (const std::string& l : v) {
    // KIND <tab> MAX <tab> "IN" <tab> "OUT": parse the two JSON strings with the app's own parser (a JSON string has no raw tab)
    const size_t s1 = l.find('\t'), s2 = l.find('\t', s1 + 1), s3 = l.find('\t', s2 + 1);
    CHECK(s1 != std::string::npos && s2 != std::string::npos && s3 != std::string::npos);
    if (s3 == std::string::npos) continue;
    const std::string kind = l.substr(0, s1);
    const size_t max = size_t(std::stoul(l.substr(s1 + 1, s2 - s1 - 1)));
    json::Value arr;
    CHECK(json::parse("[" + l.substr(s2 + 1, s3 - s2 - 1) + "," + l.substr(s3 + 1) + "]", arr));
    if (!arr.is_array() || arr.items().size() != 2) continue;
    const std::string in = arr.items()[0].as_string(), want = arr.items()[1].as_string();
    const std::string got = kind == "name" ? evt::clean_name(in) : evt::clean_text(in, max);
    CHECK_EQ(got, want);
    CHECK_EQ(kind == "name" ? evt::clean_name(got) : evt::clean_text(got, max), want);   // idempotent
  }
}

TEST(evt_golden_answers_parse) {
  const std::vector<std::string> resp = golden("RESP");
  CHECK(resp.size() == 16);   // 14 EVT-SRV lines, then a list and a saved event that carry a "maybe" answer (EVT-BELKI)
  if (resp.size() < 16) return;
  std::string why;
  evt::List l;
  CHECK(evt::parse_list(resp[0], 0, &l, &why) == evt::Err::None);
  CHECK(l.items.size() == 1 && l.page == 0 && !l.more && l.total == 1 && l.now_unix == 1794990000);
  if (l.items.size() == 1) {
    const evt::Event& e = l.items[0];
    CHECK_EQ(e.id, kId);
    CHECK_EQ(e.title, std::string("Cuma gecesi"));
    CHECK_EQ(e.text, std::string("8 kişi, \"savaş\" modu"));
    CHECK(e.start_unix == 1795000000 && e.created_unix == 1794900000 && e.rev == 3);
    CHECK(e.answers.size() == 2 && e.yes_count() == 1 && e.no_count() == 1);
    if (e.answers.size() == 2) CHECK(!e.answers[0].me && e.answers[1].me && e.answers[1].name == "Bea");
  }
  CHECK(!l.maybe);   // the EVT-SRV list does not say it
  CHECK(evt::parse_list(resp[0], 1, &l, &why) == evt::Err::Bad);   // not the page asked for
  CHECK(evt::parse_list(resp[1], 3, &l, &why) == evt::Err::None && l.items.empty());
  evt::Event e;
  std::string tok = "x";
  CHECK(evt::parse_saved(resp[2], &e, &tok, &why) == evt::Err::None && tok == kTok && e.rev == 1);
  CHECK(evt::parse_saved(resp[3], &e, &tok, &why) == evt::Err::None && tok.empty() && e.answers.size() == 2);
  CHECK(evt::parse_deleted(resp[4], kId, &why) == evt::Err::None);
  CHECK(evt::parse_deleted(resp[4], "ffffffffffffffff", &why) == evt::Err::Bad);
  const evt::Err order[] = {evt::Err::Bad, evt::Err::Time, evt::Err::NotFound, evt::Err::Denied, evt::Err::Full,
                            evt::Err::AnswersFull, evt::Err::Limit, evt::Err::Busy, evt::Err::Off};
  for (int i = 0; i < 9; ++i) {
    CHECK(evt::error_class(resp[5 + i]) == order[i]);
    CHECK(evt::parse_list(resp[5 + i], 0, &l, &why) == order[i]);
    CHECK(evt::class_of(evt::code_of(order[i])) == order[i]);
  }
  CHECK(evt::error_class(resp[0]) == evt::Err::None);
  // [3.5 EVT-BELKI] a list that says it knows the word, with a maybe answer that is this device's own
  CHECK(evt::parse_list(resp[14], 0, &l, &why) == evt::Err::None && l.maybe && l.items.size() == 1);
  if (l.items.size() == 1) {
    const evt::Event& e = l.items[0];
    CHECK(e.answers.size() == 3 && e.yes_count() == 1 && e.no_count() == 1 && e.maybe_count() == 1);
    CHECK(e.answers[2].maybe && !e.answers[2].yes && e.answers[2].me && e.answers[2].name == "Cem");
  }
  evt::Event em;
  std::string tm = "x";
  CHECK(evt::parse_saved(resp[15], &em, &tm, &why) == evt::Err::None && tm.empty() && em.maybe_count() == 1);
  // an older or LAN server: the lobby's code-less refusal
  CHECK(evt::error_class("{\"Error\":{\"message\":\"Gecersiz istek.\"}}") == evt::Err::Other);
  // the lobby codec keeps the whole line for the parser
  for (int i : {0, 1, 2, 3, 4, 14, 15}) {
    ServerResponse r;
    std::string err;
    CHECK(parse_response(resp[i], r, &err));
    CHECK(r.kind == ((i < 2 || i == 14) ? ServerResponse::Kind::EventList : (i < 4 || i == 15) ? ServerResponse::Kind::EventSaved : ServerResponse::Kind::EventDeleted));
    CHECK_EQ(r.raw, resp[i]);
    CHECK_EQ(to_json_line(r), resp[i]);
  }
}

TEST(evt_hostile_answers) {
  std::string why;
  evt::List l;
  auto list = [](const std::string& items, const std::string& rest = ",\"page\":0,\"more\":false,\"total\":1,\"now_unix\":1") {
    return "{\"EventList\":{\"items\":[" + items + "]" + rest + "}}";
  };
  CHECK(evt::parse_list(list(event_json(kGoodFields)), 0, &l, &why) == evt::Err::None);
  // ids, texts, numbers, answers
  CHECK(evt::parse_list(list("{\"id\":\"../x\"" + std::string(kGoodFields) + "}"), 0, &l, &why) == evt::Err::Bad);
  CHECK(evt::parse_list(list("{\"id\":\"0011223344556677A\"" + std::string(kGoodFields) + "}"), 0, &l, &why) == evt::Err::Bad);
  const std::string base = kGoodFields;
  auto with = [&](const std::string& from, const std::string& to) {
    std::string s = base;
    s.replace(s.find(from), from.size(), to);
    return list(event_json(s));
  };
  CHECK(evt::parse_list(with("\"title\":\"Gece\"", "\"title\":\"\\u001b\\u0007\""), 0, &l, &why) == evt::Err::Bad);   // nothing left
  CHECK(evt::parse_list(with("\"title\":\"Gece\"", "\"title\":\"\\u001b[2JGece\\u202e\""), 0, &l, &why) == evt::Err::None);
  CHECK(l.items.size() == 1 && l.items[0].title == "[2JGece");
  CHECK(evt::parse_list(with("\"title\":\"Gece\"", "\"title\":5"), 0, &l, &why) == evt::Err::Bad);
  CHECK(evt::parse_list(with("\"creator\":\"Ali\"", "\"creator\":\"[[\""), 0, &l, &why) == evt::Err::Bad);
  CHECK(evt::parse_list(with("\"start_unix\":1795000000", "\"start_unix\":-1"), 0, &l, &why) == evt::Err::Bad);
  CHECK(evt::parse_list(with("\"start_unix\":1795000000", "\"start_unix\":1.5"), 0, &l, &why) == evt::Err::Bad);
  CHECK(evt::parse_list(with("\"start_unix\":1795000000", "\"start_unix\":99999999999999999999"), 0, &l, &why) == evt::Err::Bad);
  CHECK(evt::parse_list(with("\"rev\":1", "\"rev\":0"), 0, &l, &why) == evt::Err::Bad);
  CHECK(evt::parse_list(with("\"answers\":[]", "\"answers\":[{\"name\":\"A\",\"answer\":\"perhaps\"}]"), 0, &l, &why) == evt::Err::Bad);
  CHECK(evt::parse_list(with("\"answers\":[]", "\"answers\":[{\"name\":\"A\",\"answer\":\"Maybe\"}]"), 0, &l, &why) == evt::Err::Bad);   // exact words only
  CHECK(evt::parse_list(with("\"answers\":[]", "\"answers\":[{\"name\":\"A\",\"answer\":\"maybe\"}]"), 0, &l, &why) == evt::Err::None);   // [3.5 EVT-BELKI]
  CHECK(l.items.size() == 1 && l.items[0].answers.size() == 1 && l.items[0].answers[0].maybe && !l.items[0].answers[0].yes);
  CHECK(l.items[0].maybe_count() == 1 && l.items[0].yes_count() == 0 && l.items[0].no_count() == 0);
  // the list's own `maybe` is a bool or a broken line
  CHECK(evt::parse_list(list(event_json(kGoodFields), ",\"page\":0,\"more\":false,\"total\":1,\"now_unix\":1,\"maybe\":true"), 0, &l, &why) == evt::Err::None && l.maybe);
  CHECK(evt::parse_list(list(event_json(kGoodFields), ",\"page\":0,\"more\":false,\"total\":1,\"now_unix\":1,\"maybe\":\"yes\""), 0, &l, &why) == evt::Err::Bad);
  CHECK(evt::parse_list(list(event_json(kGoodFields), ",\"page\":0,\"more\":false,\"total\":1,\"now_unix\":1,\"maybe\":1"), 0, &l, &why) == evt::Err::Bad);
  CHECK(evt::parse_list(with("\"answers\":[]", "\"answers\":[{\"name\":\"A\",\"answer\":\"yes\",\"me\":1}]"), 0, &l, &why) == evt::Err::Bad);
  CHECK(evt::parse_list(with("\"answers\":[]", "\"answers\":{}"), 0, &l, &why) == evt::Err::Bad);
  std::string many;
  for (int i = 0; i < 33; ++i) many += std::string(i ? "," : "") + "{\"name\":\"A\",\"answer\":\"yes\"}";
  CHECK(evt::parse_list(with("\"answers\":[]", "\"answers\":[" + many + "]"), 0, &l, &why) == evt::Err::Bad);
  // the list itself: too many items, a total beyond the bound, a missing field
  std::string seven;
  for (int i = 0; i < 7; ++i) seven += std::string(i ? "," : "") + event_json(kGoodFields);
  CHECK(evt::parse_list(list(seven), 0, &l, &why) == evt::Err::Bad);
  CHECK(evt::parse_list(list(event_json(kGoodFields), ",\"page\":0,\"more\":false,\"total\":257,\"now_unix\":1"), 0, &l, &why) == evt::Err::Bad);
  CHECK(evt::parse_list(list(event_json(kGoodFields), ",\"page\":0,\"more\":false,\"total\":1"), 0, &l, &why) == evt::Err::Bad);
  CHECK(evt::parse_list(list(event_json(kGoodFields), ",\"page\":0,\"more\":\"no\",\"total\":1,\"now_unix\":1"), 0, &l, &why) == evt::Err::Bad);
  // not JSON, another answer, a second key
  CHECK(evt::parse_list("{\"EventList\":", 0, &l, &why) == evt::Err::Other);
  CHECK(evt::parse_list("{\"RoomList\":{\"rooms\":[]}}", 0, &l, &why) == evt::Err::Bad);
  CHECK(evt::parse_list("{\"EventList\":{},\"x\":1}", 0, &l, &why) == evt::Err::Bad);
  // a saved event with a bad token
  evt::Event e;
  std::string tok;
  CHECK(evt::parse_saved("{\"EventSaved\":{\"event\":" + event_json(kGoodFields) + ",\"token\":\"XYZ\"}}", &e, &tok, &why) == evt::Err::Bad);
  CHECK(evt::parse_saved("{\"EventSaved\":{\"event\":" + event_json(kGoodFields) + "}}", &e, nullptr, &why) == evt::Err::None);
  CHECK(evt::parse_saved("{\"EventSaved\":{}}", &e, &tok, &why) == evt::Err::Bad);
}
