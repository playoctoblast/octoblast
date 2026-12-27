// app20/lansrv/tests/test_dsseq.cpp -- ctest lansrv_dsseq: the sequencer port (dsseq.h) against
//   * stage 2's golden vectors (net/blt2-net/tests/golden/lansrv/seq_vectors.json, the F4 drift contract also
//     checked by cargo test golden_lansrv): every composed set (n, bitmap, data, hash), error, flag2 and the final
//     state including the serde-shaped stats, the record recipes and set_hash;
//   * the interim vectors/dsseq.txt (app20/lansrv/vectors/gen: deterministic scenarios, the record helpers, seeded
//     fuzz runs with K1 statues, V22 driven members, raise/lower, and since the F2 port host statues);
//   * dsseq.rs's own host-statue unit tests, ported.
#include <algorithm>
#include <cstring>
#include <map>
#include <memory>

#include "app/json.h"
#include "dsseq.h"
#include "relay_link.h"  // FRAME_US
#include "relay_port.h"
#include "relay_spect.h"   // 3.5 BOT-2: rejoin_json
#include "rng.h"
#include "test_main.h"

using namespace lansrv;

namespace {

std::string sets_str(const std::vector<ComposedSet>& v) {
  std::string s = std::to_string(v.size());
  for (const auto& x : v)
    s += " " + std::to_string(x.n) + ":" + std::to_string(x.recv_bitmap) + ":" + std::to_string(x.hash);
  return s;
}

std::string res_str(SeqError e, const std::vector<ComposedSet>& v) {
  if (e == SeqError::Ok) return "Ok " + sets_str(v);
  return std::string(seq_error_name(e)) + " 0";
}

std::string state_str(const Sequencer& s) {
  const SeqStats& st = s.stats;
  std::string kj;
  for (uint8_t a = 0; a < 8; ++a) {
    if (a) kj += ",";
    auto m = s.member_kj(a);
    auto r = s.input_ack(a);
    kj += (m && r) ? std::to_string(m->first) + "/" + std::to_string(m->second) + "/" + std::to_string(*r) : "-";
  }
  std::ostringstream o;
  o << s.l << " " << s.next_n() << " " << s.members_bitmap() << " " << s.statues_bitmap() << " " << s.driven_bitmap()
    << " " << (s.is_halted() ? 1 : 0) << " " << s.asserts.i1 << " " << s.asserts.i2 << " " << s.asserts.i3 << " " << kj
    << " " << st.inputs_rx << " " << st.inputs_dup << " " << st.inputs_buffered_ooo << " " << st.inputs_refused << " "
    << st.sets_composed << " " << st.late_joins << " " << st.statues << " " << st.statue_records << " "
    << st.statue_released << " " << st.party_driven << " " << st.party_records << " " << st.party_keys_rx << " "
    << st.party_keys_missing << " " << st.party_keys_late << " " << st.party_keys_refused << " " << st.l_raises << " "
    << st.l_raise_sets << " " << st.l_lowers << " " << st.l_lower_inputs << " " << st.l_lower_cancelled;
  return o.str();
}

// the generator's record shapes (vectors/gen/src/dsseq_vec.rs host_rec / idle_rec / rec_for)
std::vector<uint8_t> host_rec(uint64_t i, uint8_t flag) {
  std::vector<uint8_t> v(32, 0);
  const uint8_t tp[8] = {0x10, 0, 0x20, 0, 1, 0, 0, 0};
  std::memcpy(v.data(), tp, 8);
  v[8] = 0x41;
  v[0x0A] = flag;
  v[0x0B] = 0x07;
  const uint32_t w = static_cast<uint32_t>(i) * 0x9E3779B9u;
  for (int k = 0; k < 4; ++k) v[0x0C + k] = static_cast<uint8_t>(w >> (8 * k));
  for (int k = 0; k < 16; ++k) v[0x10 + k] = static_cast<uint8_t>(0xA0 + k);
  return v;
}
std::vector<uint8_t> idle_rec(uint64_t i, uint8_t aid) {
  std::vector<uint8_t> v(32, 0);
  v[6] = 3;
  v[0x0A] = 0x09;
  v[0x0B] = aid == 0 ? 0x07 : 0;
  const uint32_t w = static_cast<uint32_t>(i) * 0x9E3779B9u;
  for (int k = 0; k < 4; ++k) v[0x0C + k] = static_cast<uint8_t>(w >> (8 * k));
  return v;
}
double from_bits(uint64_t u) {
  double d;
  std::memcpy(&d, &u, 8);
  return d;
}

}  // namespace

TEST(dsseq, vectors) {
  std::unique_ptr<Sequencer> s;
  uint64_t gen_seed = 0;
  double gen_bias = 0;
  int lines = 0, mism = 0;
  for (const auto& l : lt::vector_lines("dsseq.txt")) {
    if (mism > 5) break;
    ++lines;
    auto [lhs, rhs] = lt::arrow(l);
    auto a = lt::split(lhs);
    const std::string& op = a[0];
    std::string got;
    bool compare = true;
    std::vector<ComposedSet> out;
    if (op == "gen") {
      gen_seed = lt::u64(a[1]);
      gen_bias = from_bits(lt::u64(a[2]));
      continue;
    } else if (op == "open") {
      std::vector<uint8_t> init;
      if (a[4] != "-")
        for (const auto& x : lt::split(a[4], ',')) init.push_back(static_cast<uint8_t>(std::stoul(x)));
      s = std::make_unique<Sequencer>(static_cast<uint32_t>(std::stoul(a[1])), static_cast<uint16_t>(std::stoul(a[2])),
                                      std::stoul(a[3]), init, a[5] == "1", &out);
      got = sets_str(out);
    } else if (op == "end") {
      s.reset();
      continue;
    } else if (op == "inputs") {
      const uint8_t aid = static_cast<uint8_t>(std::stoul(a[1]));
      const uint64_t first = lt::u64(a[2]);
      const size_t count = std::stoul(a[3]), len = std::stoul(a[4]);
      std::vector<uint8_t> data;
      if (!a[5].empty() && a[5][0] == '@') {
        const uint32_t bad = static_cast<uint32_t>(std::stoul(a[5].substr(1)));
        for (size_t k = 0; k < count; ++k) {
          const uint64_t i = first + k;
          Rng r = Rng::derive(gen_seed ^ (static_cast<uint64_t>(aid) << 40), i);
          std::vector<uint8_t> rec = r.chance(gen_bias) ? idle_rec(i, aid) : host_rec(i, static_cast<uint8_t>(r.below(16)));
          if (bad & (1u << k)) rec[0x1F] ^= 0x5A;
          rec.resize(len);
          data.insert(data.end(), rec.begin(), rec.end());
        }
      } else {
        data = lt::unhex(a[5]);
      }
      SeqError e = s->add_inputs(aid, first, data.data(), count, len, &out);
      got = res_str(e, out);
    } else if (op == "statue") {
      SeqError e = s->set_statue(static_cast<uint8_t>(std::stoul(a[1])), &out);
      got = res_str(e, out);
    } else if (op == "owner") {
      s->set_party_owner(static_cast<uint8_t>(std::stoul(a[1])), static_cast<uint8_t>(std::stoul(a[2])));
      compare = false;
    } else if (op == "driven") {
      SeqError e = s->set_driven(static_cast<uint8_t>(std::stoul(a[1])), static_cast<uint8_t>(std::stoul(a[2])),
                                 static_cast<uint8_t>(std::stoul(a[3])), &out);
      got = res_str(e, out);
    } else if (op == "keys") {
      std::vector<uint16_t> keys;
      if (a[4] != "-")
        for (const auto& x : lt::split(a[4], ',')) keys.push_back(static_cast<uint16_t>(std::stoul(x)));
      size_t took = 0;
      SeqError e = s->add_party_keys(static_cast<uint8_t>(std::stoul(a[1])), lt::u64(a[2]),
                                     static_cast<uint8_t>(std::stoul(a[3])), keys, &took);
      got = e == SeqError::Ok ? "Ok " + std::to_string(took) : std::string(seq_error_name(e)) + " 0";
    } else if (op == "join") {
      uint64_t k = 0, j = 0;
      SeqError e = s->join(static_cast<uint8_t>(std::stoul(a[1])), &k, &j);
      got = e == SeqError::Ok ? "Ok " + std::to_string(k) + " " + std::to_string(j)
                              : std::string(seq_error_name(e)) + " 0 0";
    } else if (op == "leave") {
      s->leave(static_cast<uint8_t>(std::stoul(a[1])));
      compare = false;
    } else if (op == "raise") {
      SeqError e = s->raise_l(static_cast<uint32_t>(std::stoul(a[1])), &out);
      got = res_str(e, out);
    } else if (op == "arm") {
      uint64_t n = 0;
      SeqError e = s->arm_lower(&n);
      got = e == SeqError::Ok ? "Ok " + std::to_string(n) : std::string(seq_error_name(e)) + " 0";
    } else if (op == "outcome") {
      auto o = s->take_lower_outcome();
      if (!o) {
        got = "-";
      } else if (o->done) {
        got = "done " + std::to_string(o->n) + " " + std::to_string(o->from) + " " + std::to_string(o->to) + " " +
              std::to_string(o->dropped);
      } else {
        got = "cancelled " + std::to_string(o->n);
      }
    } else if (op == "state") {
      got = state_str(*s);
    } else if (op == "hstatue") {  // V3-HOSTMIG F2 fuzz runs
      uint8_t f2 = 0;
      SeqError e = s->set_host_statue(std::stoul(a[1]), &out, &f2);
      got = e == SeqError::Ok ? "Ok " + std::to_string(f2) + " " + sets_str(out) : std::string(seq_error_name(e)) + " 0";
    } else if (op == "hstate") {
      auto o = [](std::optional<uint8_t> v) { return v ? std::to_string(*v) : std::string("-"); };
      got = o(s->lead_aid()) + " " + o(s->host_statue_flag2()) + " " + std::to_string(s->stats.host_statues) + " " +
            std::to_string(s->stats.host_statue_records) + " " + std::to_string(s->stats.host_lead_changes) + " " +
            o(s->parent_last_flag2());
    } else if (op == "idle") {
      auto b = lt::unhex(a[1]);
      got = record_is_idle(b.data(), b.size()) ? "1" : "0";
    } else if (op == "statue_rec") {
      auto b = lt::unhex(a[2]);
      auto r = k1_statue_record(b, a[1] == "1");
      got = hex(r.data(), r.size());
    } else if (op == "party_rec") {
      auto b = lt::unhex(a[2]);
      auto r = party_record(b, static_cast<uint16_t>(std::stoul(a[1])));
      got = hex(r.data(), r.size());
    } else if (op == "lq") {
      const double q = from_bits(lt::u64(a[1]));
      got = std::to_string(l_from_rtt_quantile_uncapped(q)) + " " + std::to_string(l_from_rtt_quantile(q));
    } else {
      CHECK_MSG(false, "unknown op " + op);
      ++mism;
      continue;
    }
    if (compare && got != rhs) {
      ++mism;
      CHECK_MSG(false, "dsseq vector: " + l.substr(0, 200) + "\n    want: " + rhs.substr(0, 300) +
                           "\n    got:  " + got.substr(0, 300));
    }
  }
  CHECK(lines > 20000);  // 11,554 lines before the F2 port, plus five host-statue fuzz runs
  CHECK_EQ(mism, 0);
}

// 3.6 C-LAN-GEC: vectors/dsseq_late.txt (dsseq_vec.rs gen_late): B15 late fill (close_late and its refusals, late inputs
// and the ack, the full carry, V22 owners and driven members, C-DOKUNMA's touching record, the staleness cap) and the
// record helpers late_idle / late_substitute / carry_full, in the format of dsseq.txt with hex inputs only.
TEST(dsseq, late_vectors) {
  std::unique_ptr<Sequencer> s;
  int lines = 0, mism = 0, closed = 0;
  for (const auto& l : lt::vector_lines("dsseq_late.txt")) {
    if (mism > 5) break;
    ++lines;
    auto [lhs, rhs] = lt::arrow(l);
    auto a = lt::split(lhs);
    const std::string& op = a[0];
    std::string got;
    bool compare = true;
    std::vector<ComposedSet> out;
    if (op == "open") {
      std::vector<uint8_t> init;
      if (a[4] != "-")
        for (const auto& x : lt::split(a[4], ',')) init.push_back(static_cast<uint8_t>(std::stoul(x)));
      s = std::make_unique<Sequencer>(static_cast<uint32_t>(std::stoul(a[1])), static_cast<uint16_t>(std::stoul(a[2])),
                                      std::stoul(a[3]), init, a[5] == "1", &out);
      got = sets_str(out);
    } else if (op == "end") {
      s.reset();
      continue;
    } else if (op == "late") {
      s->enable_late(lt::u64(a[1]));
      compare = false;
    } else if (op == "close") {
      uint32_t count = 0;
      const LateRefusal r = s->close_late(&out, &count);
      static const char* const kNames[] = {"Ok", "Off", "Halted", "Shape", "Complete", "NoRealInput",
                                           "SetBusy", "NoRecord", "NotIdle", "Stale"};
      got = r == LateRefusal::Ok ? "Ok " + std::to_string(count) + " " + sets_str(out)
                                 : std::string(kNames[static_cast<int>(r)]) + " 0";
      if (r == LateRefusal::Ok) ++closed;
    } else if (op == "lstats") {
      const LateStats* st = s->late_stats();
      if (!st) {
        got = "-";
      } else {
        got = std::to_string(st->sets_filled) + " " + std::to_string(st->substituted) + " " +
              std::to_string(st->late_inputs) + " " + std::to_string(st->carried) + " " + std::to_string(st->carry_unknown);
        for (uint8_t aid = 0; aid < 8; ++aid) {
          const LateMemberStats* m = s->late_member(aid);
          std::string h;
          for (size_t b = 0; b < m->age_hist.size(); ++b)
            if (m->age_hist[b]) h += (h.empty() ? "" : ".") + std::to_string(b) + ":" + std::to_string(m->age_hist[b]);
          got += " " + std::to_string(m->substituted) + "/" + std::to_string(m->late_inputs) + "/" +
                 std::to_string(m->carried) + "/" + std::to_string(m->run_max) + "/" + (h.empty() ? "_" : h);
        }
      }
    } else if (op == "inputs") {
      const size_t count = std::stoul(a[3]), len = std::stoul(a[4]);
      const std::vector<uint8_t> data = lt::unhex(a[5]);
      got = res_str(s->add_inputs(static_cast<uint8_t>(std::stoul(a[1])), lt::u64(a[2]), data.data(), count, len, &out), out);
    } else if (op == "statue") {
      got = res_str(s->set_statue(static_cast<uint8_t>(std::stoul(a[1])), &out), out);
    } else if (op == "owner") {
      s->set_party_owner(static_cast<uint8_t>(std::stoul(a[1])), static_cast<uint8_t>(std::stoul(a[2])));
      compare = false;
    } else if (op == "driven") {
      SeqError e = s->set_driven(static_cast<uint8_t>(std::stoul(a[1])), static_cast<uint8_t>(std::stoul(a[2])),
                                 static_cast<uint8_t>(std::stoul(a[3])), &out);
      got = res_str(e, out);
    } else if (op == "keys") {
      std::vector<uint16_t> keys;
      if (a[4] != "-")
        for (const auto& x : lt::split(a[4], ',')) keys.push_back(static_cast<uint16_t>(std::stoul(x)));
      size_t took = 0;
      SeqError e = s->add_party_keys(static_cast<uint8_t>(std::stoul(a[1])), lt::u64(a[2]),
                                     static_cast<uint8_t>(std::stoul(a[3])), keys, &took);
      got = e == SeqError::Ok ? "Ok " + std::to_string(took) : std::string(seq_error_name(e)) + " 0";
    } else if (op == "join") {
      uint64_t k = 0, j = 0;
      SeqError e = s->join(static_cast<uint8_t>(std::stoul(a[1])), &k, &j);
      got = e == SeqError::Ok ? "Ok " + std::to_string(k) + " " + std::to_string(j)
                              : std::string(seq_error_name(e)) + " 0 0";
    } else if (op == "leave") {
      s->leave(static_cast<uint8_t>(std::stoul(a[1])));
      compare = false;
    } else if (op == "raise") {
      got = res_str(s->raise_l(static_cast<uint32_t>(std::stoul(a[1])), &out), out);
    } else if (op == "arm") {
      uint64_t n = 0;
      SeqError e = s->arm_lower(&n);
      got = e == SeqError::Ok ? "Ok " + std::to_string(n) : std::string(seq_error_name(e)) + " 0";
    } else if (op == "outcome") {
      auto o = s->take_lower_outcome();
      if (!o) {
        got = "-";
      } else if (o->done) {
        got = "done " + std::to_string(o->n) + " " + std::to_string(o->from) + " " + std::to_string(o->to) + " " +
              std::to_string(o->dropped);
      } else {
        got = "cancelled " + std::to_string(o->n);
      }
    } else if (op == "state") {
      got = state_str(*s);
    } else if (op == "lidle") {
      auto b = lt::unhex(a[1]);
      got = late_idle(b.data(), b.size()) ? "1" : "0";
    } else if (op == "lsub") {
      const auto last = lt::unhex(a[1]);
      const auto seed = a[2] == "-" ? std::vector<uint8_t>() : lt::unhex(a[2]);
      const auto r = late_substitute(last, seed.data(), seed.size());
      got = hex(r.data(), r.size());
    } else if (op == "carry") {
      uint16_t p = static_cast<uint16_t>(std::stoul(a[3]));
      const uint16_t k = carry_full(static_cast<uint16_t>(std::stoul(a[1])), static_cast<uint16_t>(std::stoul(a[2])), &p);
      got = std::to_string(k) + " " + std::to_string(p);
    } else {
      CHECK_MSG(false, "unknown op " + op);
      ++mism;
      continue;
    }
    if (compare && got != rhs) {
      ++mism;
      CHECK_MSG(false, "dsseq_late vector: " + l.substr(0, 200) + "\n    want: " + rhs.substr(0, 300) + "\n    got:  " + got.substr(0, 300));
    }
  }
  CHECK(lines > 10000);
  CHECK(closed > 300);
  CHECK_EQ(mism, 0);
}

// With aid 0 real the lead is aid 0 (every recipe byte for byte as before F2) and aid 0 can never be a K1 statue.
// 3.5 BOT-2: vectors/dsseq_take.txt (dsseq_vec.rs gen_take): BOT-1's take_seat, the mark, take_done, the REJOIN-1 drive's
// keys and stop, the drive as serde writes it (rejoin_json), in the format of dsseq.txt with hex inputs only.
// 3.7 M-DONUS (RJ-TOUCH): vectors/dsseq_touch.txt (dsseq_vec.rs gen_touch) runs the same ops plus `rtouch` (rejoin_touch).
static void take_like_vectors(const char* file) {
  std::unique_ptr<Sequencer> s;
  int lines = 0, mism = 0;
  for (const auto& l : lt::vector_lines(file)) {
    if (mism > 5) break;
    ++lines;
    auto [lhs, rhs] = lt::arrow(l);
    auto a = lt::split(lhs);
    const std::string& op = a[0];
    std::string got;
    bool compare = true;
    std::vector<ComposedSet> out;
    if (op == "open") {
      std::vector<uint8_t> init;
      if (a[4] != "-")
        for (const auto& x : lt::split(a[4], ',')) init.push_back(static_cast<uint8_t>(std::stoul(x)));
      s = std::make_unique<Sequencer>(static_cast<uint32_t>(std::stoul(a[1])), static_cast<uint16_t>(std::stoul(a[2])),
                                      std::stoul(a[3]), init, a[5] == "1", &out);
      got = sets_str(out);
    } else if (op == "end") {
      s.reset();
      continue;
    } else if (op == "inputs") {
      const size_t count = std::stoul(a[3]), len = std::stoul(a[4]);
      const std::vector<uint8_t> data = lt::unhex(a[5]);
      got = res_str(s->add_inputs(static_cast<uint8_t>(std::stoul(a[1])), lt::u64(a[2]), data.data(), count, len, &out), out);
    } else if (op == "statue") {
      got = res_str(s->set_statue(static_cast<uint8_t>(std::stoul(a[1])), &out), out);
    } else if (op == "leave") {
      s->leave(static_cast<uint8_t>(std::stoul(a[1])));
      compare = false;
    } else if (op == "state") {
      got = state_str(*s);
    } else if (op == "hstatue") {
      uint8_t f2 = 0;
      SeqError e = s->set_host_statue(std::stoul(a[1]), &out, &f2);
      got = e == SeqError::Ok ? "Ok " + std::to_string(f2) + " " + sets_str(out) : std::string(seq_error_name(e)) + " 0";
    } else if (op == "take") {
      uint8_t aid = 0;
      uint64_t first = 0;
      SeqError e = s->take_seat(static_cast<uint8_t>(std::stoul(a[1])), lt::u64(a[2]), lt::u64(a[3]), &aid, &first, &out);
      got = e == SeqError::Ok ? "Ok " + std::to_string(aid) + " " + std::to_string(first) + " " + sets_str(out)
                              : std::string(seq_error_name(e)) + " 0";
    } else if (op == "rkeys") {
      got = s->rejoin_keys(lt::u64(a[1]), lt::u64(a[2]), static_cast<uint16_t>(std::stoul(a[3]))) ? "1" : "0";
    } else if (op == "rtouch") {   // 3.7 M-DONUS (RJ-TOUCH)
      got = s->rejoin_touch(lt::u64(a[1]), lt::u64(a[2]), static_cast<uint16_t>(std::stoul(a[3]))) ? "1" : "0";
    } else if (op == "tdone") {
      for (const auto& [aid, owner] : s->take_done()) got += (got.empty() ? "" : ",") + std::to_string(aid) + ":" + std::to_string(owner);
      if (got.empty()) got = "-";
    } else if (op == "rstop") {
      auto r = s->rejoin_stop(lt::u64(a[1]));
      got = r ? spect::rejoin_json(*r) : "-";
    } else if (op == "rjson") {
      const Rejoin* r = s->rejoin_of(static_cast<uint8_t>(std::stoul(a[1])));
      got = r ? spect::rejoin_json(*r) : "-";
    } else if (op == "tstats") {
      got = std::to_string(s->stats.take_seats) + " " + std::to_string(s->stats.take_marked);
    } else {
      CHECK_MSG(false, "unknown op " + op);
      ++mism;
      continue;
    }
    if (compare && got != rhs) {
      ++mism;
      CHECK_MSG(false, std::string(file) + " vector: " + l.substr(0, 200) + "\n    want: " + rhs.substr(0, 300) + "\n    got:  " + got.substr(0, 300));
    }
  }
  CHECK(lines > 1000);
  CHECK_EQ(mism, 0);
}

TEST(dsseq, take_vectors) { take_like_vectors("dsseq_take.txt"); }
TEST(dsseq, touch_vectors) { take_like_vectors("dsseq_touch.txt"); }

TEST(dsseq, recipe_source_is_aid0_while_it_is_real) {
  std::vector<ComposedSet> out;
  Sequencer s(2, 0x07, 32, {0, 1, 2}, true, &out);
  CHECK(s.lead_aid() == std::optional<uint8_t>(0));
  CHECK(!s.host_statue_flag2());
  CHECK(s.set_statue(0, &out) == SeqError::StatueNotSupported);
}

// R-2 (stage 2 review): a strict sequencer reports an I1/I3 violation by halting, it never aborts (before the fix
// it called std::abort(), which in the Switch's in-process server would have killed the host's game).
TEST(dsseq, strict_violation_halts_without_abort) {
  std::vector<ComposedSet> out;
  std::vector<uint8_t> d(32, 0x11);
  // I1: aid 1 sends input 2 while only sets 0..1 exist (K + i >= next_n)
  Sequencer a(2, 0x03, 32, {0, 1}, true, &out);
  CHECK(!a.is_halted());
  a.add_inputs(1, 2, d.data(), 1, 32, &out);
  CHECK(a.is_halted());
  CHECK_EQ(a.asserts.i1, uint64_t(1));
  CHECK(a.halt_reason() && a.halt_reason()->kind == HaltReason::Kind::Assert);
  // I3: aid 1's pending input 0 re-sent with other bytes (set 2 waits for aid 0's input 0)
  Sequencer b(2, 0x03, 32, {0, 1}, true, &out);
  out.clear();
  CHECK(b.add_inputs(1, 0, d.data(), 1, 32, &out) == SeqError::Ok);
  CHECK(out.empty());
  std::vector<uint8_t> d2(32, 0x22);
  b.add_inputs(1, 0, d2.data(), 1, 32, &out);
  CHECK(b.is_halted());
  CHECK_EQ(b.asserts.i3, uint64_t(1));
  // a halted sequencer composes nothing more
  out.clear();
  b.add_inputs(0, 0, d.data(), 1, 32, &out);
  CHECK(out.empty());
}

TEST(dsseq, open_compose_and_lag) {
  std::vector<ComposedSet> start;
  Sequencer s(3, 0x07, 32, {0, 1, 2}, true, &start);
  CHECK_EQ(start.size(), size_t(3));
  for (uint64_t i = 0; i < 10; ++i) {
    std::vector<ComposedSet> got;
    for (uint8_t a = 0; a < 3; ++a) {
      std::vector<uint8_t> d(32, 0);
      d[0] = a;
      for (int k = 0; k < 8; ++k) d[1 + k] = static_cast<uint8_t>(i >> (8 * k));
      CHECK(s.add_inputs(a, i, d.data(), 1, 32, &got) == SeqError::Ok);
    }
    CHECK_EQ(got.size(), size_t(1));
    if (got.size() == 1) {
      CHECK_EQ(got[0].n, i + 3);
      CHECK_EQ(got[0].recv_bitmap, uint16_t(7));
    }
  }
}

// ------------------------------------------------------------------ stage 2 golden vectors

namespace {

using blt2::app::json::Value;

Value load_golden(const std::string& name) {
  Value v;
  std::string err;
  const std::string text = lt::read_file(lt::golden_dir() + "/" + name);
  if (!blt2::app::json::parse(text, v, &err)) lt::fail(__FILE__, __LINE__, name + ": " + err);
  return v;
}

std::string hex16(uint64_t h) {
  char b[24];
  std::snprintf(b, sizeof b, "%016llx", static_cast<unsigned long long>(h));
  return b;
}

std::string canon_sets(const std::vector<ComposedSet>& v) {
  std::string s;
  for (const auto& x : v)
    s += std::to_string(x.n) + ":" + std::to_string(x.recv_bitmap) + ":" + hex(x.data.data(), x.data.size()) + ":" +
         hex16(x.hash) + ";";
  return s;
}
std::string canon_sets(const Value& a) {
  std::string s;
  for (const auto& x : a.items())
    s += std::to_string(x["n"].as_int()) + ":" + std::to_string(x["bitmap"].as_int()) + ":" + x["data"].as_string() +
         ":" + x["hash"].as_string() + ";";
  return s;
}

// The Rust result of an op: "err <SeqError>" or "<field> ..." as the C++ side writes it.
std::string want_of(const Value& op, const std::string& ok_fields) {
  if (op.has("err")) return "err " + op["err"].as_string();
  std::string s;
  if (ok_fields.find('s') != std::string::npos) s += "sets " + canon_sets(op["sets"]);
  if (ok_fields.find('f') != std::string::npos) s += " flag2 " + std::to_string(op["flag2"].as_int());
  if (ok_fields.find('t') != std::string::npos) s += "taken " + std::to_string(op["taken"].as_int());
  if (ok_fields.find('k') != std::string::npos)
    s += "k " + std::to_string(op["k"].as_int()) + " j " + std::to_string(op["j"].as_int());
  return s;
}

// SeqStats as serde writes it (zero-valued optional counters absent), keys sorted.
std::string canon_stats(const SeqStats& st) {
  std::map<std::string, uint64_t> m = {
      {"inputs_rx", st.inputs_rx},        {"inputs_dup", st.inputs_dup},
      {"inputs_buffered_ooo", st.inputs_buffered_ooo}, {"inputs_refused", st.inputs_refused},
      {"sets_composed", st.sets_composed}, {"late_joins", st.late_joins},
      {"statues", st.statues},            {"statue_records", st.statue_records},
      {"statue_released", st.statue_released}};
  const std::pair<const char*, uint64_t> opt[] = {
      {"party_driven", st.party_driven},     {"party_records", st.party_records},
      {"party_keys_rx", st.party_keys_rx},   {"party_keys_missing", st.party_keys_missing},
      {"party_keys_late", st.party_keys_late}, {"party_keys_refused", st.party_keys_refused},
      {"l_raises", st.l_raises},             {"l_raise_sets", st.l_raise_sets},
      {"l_lowers", st.l_lowers},             {"l_lower_inputs", st.l_lower_inputs},
      {"l_lower_cancelled", st.l_lower_cancelled}, {"host_statues", st.host_statues},
      {"host_statue_records", st.host_statue_records}, {"host_lead_changes", st.host_lead_changes}};
  for (const auto& o : opt)
    if (o.second) m[o.first] = o.second;
  std::string s;
  for (const auto& kv : m) s += kv.first + "=" + std::to_string(kv.second) + ",";
  return s;
}
std::string canon_stats(const Value& o) {
  std::map<std::string, int64_t> m;
  for (const auto& kv : o.members()) m[kv.first] = kv.second.as_int(-1);
  std::string s;
  for (const auto& kv : m) s += kv.first + "=" + std::to_string(kv.second) + ",";
  return s;
}

std::string opt_str(const std::optional<uint8_t>& v) { return v ? std::to_string(*v) : "null"; }
std::string opt_str(const Value& v) { return v.is_null() ? "null" : std::to_string(v.as_int()); }

}  // namespace

TEST(dsseq, golden_seq_vectors) {
  const Value g = load_golden("seq_vectors.json");
  CHECK_EQ(g["format"].as_int(), int64_t(1));  // a reader must reject an unknown format
  if (g["format"].as_int() != 1) return;
  const Value& c = g["constants"];
  CHECK_EQ(c["K1_RECORD_LEN"].as_int(), int64_t(K1_RECORD_LEN));
  CHECK_EQ(c["K1_RELEASE_RECORDS"].as_int(), int64_t(K1_RELEASE_RECORDS));
  CHECK_EQ(c["RESEND_WINDOW"].as_int(), int64_t(RESEND_WINDOW));
  CHECK_EQ(c["INPUT_WINDOW"].as_int(), int64_t(INPUT_WINDOW));
  CHECK_EQ(c["L_MIN"].as_int(), int64_t(L_MIN));
  CHECK_EQ(c["L_MAX"].as_int(), int64_t(L_MAX));
  CHECK_EQ(c["HOSTMIG_MIN_LIVE"].as_int(), int64_t(HOSTMIG_MIN_LIVE));
  CHECK_EQ(c["K1_DROP_US"].as_int(), int64_t(K1_DROP_US));
  CHECK_EQ(c["FRAME_US"].as_int(), int64_t(FRAME_US));

  int compared = 0;
  for (const Value& r : g["recipes"].items()) {
    const std::string fn = r["fn"].as_string();
    const std::vector<uint8_t> src = lt::unhex(r["src"].as_string());
    std::string got, want;
    if (fn == "k1_statue_record") {
      const auto o = k1_statue_record(src, r["released"].as_bool());
      got = hex(o.data(), o.size());
      want = r["out"].as_string();
    } else if (fn == "party_record") {
      const auto o = party_record(src, static_cast<uint16_t>(r["keys"].as_int()));
      got = hex(o.data(), o.size());
      want = r["out"].as_string();
    } else if (fn == "host_statue_record") {
      const auto o = host_statue_record(src, r["released"].as_bool(), static_cast<uint8_t>(r["flag2"].as_int()));
      got = hex(o.data(), o.size());
      want = r["out"].as_string();
    } else if (fn == "record_is_idle") {
      got = record_is_idle(src.data(), src.size()) ? "true" : "false";
      want = r["out"].as_bool() ? "true" : "false";
    } else {
      CHECK_MSG(false, "unknown recipe " + fn);
      continue;
    }
    ++compared;
    CHECK_MSG(got == want, "recipe " + fn + "\n    want: " + want + "\n    got:  " + got);
  }
  for (const Value& h : g["set_hash"].items()) {
    const std::vector<uint8_t> d = lt::unhex(h["data"].as_string());
    const uint64_t got = set_hash(static_cast<uint64_t>(h["n"].as_int()), static_cast<uint16_t>(h["bitmap"].as_int()),
                                  d.data(), d.size());
    ++compared;
    CHECK_EQ(hex16(got), h["hash"].as_string());
  }

  int cases = 0, ops_n = 0, mism = 0;
  for (const Value& cs : g["cases"].items()) {
    const std::string name = cs["name"].as_string();
    std::unique_ptr<Sequencer> s;
    ++cases;
    for (const Value& op : cs["ops"].items()) {
      if (mism > 8) break;
      const std::string o = op["op"].as_string();
      std::vector<ComposedSet> out;
      std::string got, want;
      bool compare = true;
      auto res = [&](SeqError e, const std::string& ok) { return e == SeqError::Ok ? ok : "err " + std::string(seq_error_name(e)); };
      if (o == "open") {
        std::vector<uint8_t> init;
        for (const Value& a : op["initial"].items()) init.push_back(static_cast<uint8_t>(a.as_int()));
        s = std::make_unique<Sequencer>(static_cast<uint32_t>(op["l"].as_int()), static_cast<uint16_t>(op["aid_bitmap"].as_int()),
                                        static_cast<size_t>(op["data_len"].as_int()), init, false, &out);
        got = "sets " + canon_sets(out);
        want = "sets " + canon_sets(op["sets"]);
      } else if (!s) {
        CHECK_MSG(false, name + ": op before open");
        ++mism;
        continue;
      } else if (o == "input") {
        std::vector<uint8_t> data;
        size_t len = 0, count = 0;
        for (const Value& rh : op["records"].items()) {
          const std::vector<uint8_t> b = lt::unhex(rh.as_string());
          if (count == 0) len = b.size();
          CHECK_MSG(b.size() == len, name + ": records of different lengths in one input op");
          data.insert(data.end(), b.begin(), b.end());
          ++count;
        }
        const SeqError e = s->add_inputs(static_cast<uint8_t>(op["aid"].as_int()), static_cast<uint64_t>(op["first_i"].as_int()),
                                         data.data(), count, len, &out);
        got = res(e, "sets " + canon_sets(out));
        want = want_of(op, "s");
      } else if (o == "set_statue") {
        const SeqError e = s->set_statue(static_cast<uint8_t>(op["aid"].as_int()), &out);
        got = res(e, "sets " + canon_sets(out));
        want = want_of(op, "s");
      } else if (o == "set_host_statue") {
        uint8_t f2 = 0;
        const SeqError e = s->set_host_statue(static_cast<size_t>(op["min_live"].as_int()), &out, &f2);
        got = res(e, "sets " + canon_sets(out) + " flag2 " + std::to_string(f2));
        want = want_of(op, "sf");
      } else if (o == "set_party_owner") {
        s->set_party_owner(static_cast<uint8_t>(op["owner"].as_int()), static_cast<uint8_t>(op["nv"].as_int()));
        compare = false;
      } else if (o == "set_driven") {
        const SeqError e = s->set_driven(static_cast<uint8_t>(op["aid"].as_int()), static_cast<uint8_t>(op["owner"].as_int()),
                                         static_cast<uint8_t>(op["idx"].as_int()), &out);
        got = res(e, "sets " + canon_sets(out));
        want = want_of(op, "s");
      } else if (o == "party_keys") {
        std::vector<uint16_t> keys;
        for (const Value& k : op["keys"].items()) keys.push_back(static_cast<uint16_t>(k.as_int()));
        size_t took = 0;
        const SeqError e = s->add_party_keys(static_cast<uint8_t>(op["owner"].as_int()), static_cast<uint64_t>(op["first_i"].as_int()),
                                             static_cast<uint8_t>(op["nv"].as_int()), keys, &took);
        got = res(e, "taken " + std::to_string(took));
        want = want_of(op, "t");
      } else if (o == "join") {
        uint64_t k = 0, j = 0;
        const SeqError e = s->join(static_cast<uint8_t>(op["aid"].as_int()), &k, &j);
        got = res(e, "k " + std::to_string(k) + " j " + std::to_string(j));
        want = want_of(op, "k");
      } else if (o == "leave") {
        s->leave(static_cast<uint8_t>(op["aid"].as_int()));
        compare = false;
      } else {
        CHECK_MSG(false, name + ": unknown op " + o);
        ++mism;
        continue;
      }
      ++ops_n;
      if (compare && got != want) {
        ++mism;
        CHECK_MSG(false, "golden seq case " + name + " op #" + std::to_string(ops_n) + " " + o + "\n    want: " +
                             want.substr(0, 400) + "\n    got:  " + got.substr(0, 400));
      }
    }
    if (!s) continue;
    const Value& f = cs["final"];
    std::string got = std::to_string(s->next_n()) + " l" + std::to_string(s->l) + " h" + (s->is_halted() ? "1" : "0") + " m" +
                      std::to_string(s->members_bitmap()) + " s" + std::to_string(s->statues_bitmap()) + " d" +
                      std::to_string(s->driven_bitmap()) + " lead " + opt_str(s->lead_aid()) + " f2 " +
                      opt_str(s->host_statue_flag2()) + " a" + std::to_string(s->asserts.i1) + "," +
                      std::to_string(s->asserts.i2) + "," + std::to_string(s->asserts.i3) + " " + canon_stats(s->stats);
    std::string want = std::to_string(f["next_n"].as_int()) + " l" + std::to_string(f["l"].as_int()) + " h" +
                       (f["halted"].as_bool() ? "1" : "0") + " m" + std::to_string(f["members_bitmap"].as_int()) + " s" +
                       std::to_string(f["statues_bitmap"].as_int()) + " d" + std::to_string(f["driven_bitmap"].as_int()) +
                       " lead " + opt_str(f["lead_aid"]) + " f2 " + opt_str(f["host_statue_flag2"]) + " a" +
                       std::to_string(f["asserts"]["i1"].as_int()) + "," + std::to_string(f["asserts"]["i2"].as_int()) + "," +
                       std::to_string(f["asserts"]["i3"].as_int()) + " " + canon_stats(f["stats"]);
    if (got != want) {
      ++mism;
      CHECK_MSG(false, "golden seq case " + name + " final\n    want: " + want + "\n    got:  " + got);
    }
  }
  std::printf("  golden seq_vectors.json: %d recipes/hashes, %d cases, %d ops\n", compared, cases, ops_n);
  CHECK(cases >= 9);
  CHECK(ops_n > 300);
  CHECK_EQ(mism, 0);
}

// ------------------------------------------------------------------ dsseq.rs host-statue unit tests, ported

namespace {

// dsseq.rs tests::kid_rec: the parent's RNG word and message of input i, its own keys and (aid, i) in the TP block
std::vector<uint8_t> kid_rec(uint8_t aid, uint64_t i, uint8_t flag) {
  std::vector<uint8_t> v = host_rec(i, flag);
  v[0] = aid;
  v[1] = static_cast<uint8_t>(i);
  v[8] = static_cast<uint8_t>(0x50 + aid);
  v[0x0B] = 0;
  return v;
}

std::vector<ComposedSet> in1(Sequencer& s, uint8_t aid, uint64_t i, const std::vector<uint8_t>& r, SeqError* e = nullptr) {
  std::vector<ComposedSet> out;
  const SeqError x = s.add_inputs(aid, i, r.data(), 1, r.size(), &out);
  if (e) *e = x;
  CHECK_MSG(e || x == SeqError::Ok, std::string("add_inputs: ") + seq_error_name(x));
  return out;
}

std::vector<uint8_t> slice(const ComposedSet& set, size_t a) {
  return std::vector<uint8_t>(set.data.begin() + a * 32, set.data.begin() + a * 32 + 32);
}

// three stations play inputs 0..4; the parent's input 5 arrives, then it is gone
std::unique_ptr<Sequencer> hs_seq3() {
  std::vector<ComposedSet> out;
  auto s = std::make_unique<Sequencer>(2, 0x07, 32, std::vector<uint8_t>{0, 1, 2}, true, &out);
  for (uint64_t i = 0; i < 5; ++i) {
    in1(*s, 0, i, host_rec(i, 0x09));
    in1(*s, 1, i, kid_rec(1, i, 0x09));
    in1(*s, 2, i, kid_rec(2, i, 0x09));
  }
  in1(*s, 0, 5, host_rec(5, 0x09));
  return s;
}

}  // namespace

TEST(dsseq, host_statue_record_is_the_k1_recipe_with_flag2) {
  for (uint8_t flag : {0x09, 0x0B, 0x0D, 0x0F}) {
    const auto src = kid_rec(1, 7, flag);
    for (bool released : {true, false}) {
      auto want = k1_statue_record(src, released);
      want[0x0B] = 0x0F;
      CHECK(host_statue_record(src, released, 0x0F) == want);
    }
  }
  CHECK(host_statue_record({1, 2, 3}, true, 7) == std::vector<uint8_t>(32, 0));
}

TEST(dsseq, host_statue_mirrors_the_lead_and_freezes_flag2) {
  auto sp = hs_seq3();
  Sequencer& s = *sp;
  CHECK(s.lead_aid() == std::optional<uint8_t>(0));
  std::vector<ComposedSet> got;
  for (uint64_t i = 5; i < 8; ++i) {
    const uint8_t fl = i == 6 ? 0x0F : 0x09;
    for (auto& x : in1(s, 1, i, kid_rec(1, i, fl))) got.push_back(x);
    for (auto& x : in1(s, 2, i, kid_rec(2, i, fl))) got.push_back(x);
    if (i == 5) in1(s, 0, 7, host_rec(7, 0x09));  // the parent's input 7 arrives past a gap (6 never does)
  }
  CHECK(got.size() == 1 && got[0].n == 7);
  std::vector<ComposedSet> out;
  uint8_t f2 = 0;
  CHECK(s.set_host_statue(2, &out, &f2) == SeqError::Ok);
  CHECK_EQ(int(f2), 0x07);
  CHECK(s.host_statue_flag2() == std::optional<uint8_t>(0x07));
  CHECK(s.parent_last_flag2() == std::optional<uint8_t>(0x07));
  CHECK(s.is_statue(0));
  CHECK(s.lead_aid() == std::optional<uint8_t>(1));
  CHECK(out.size() == 2 && out[0].n == 8 && out[1].n == 9);
  for (const auto& set : out) {
    CHECK_EQ(set.recv_bitmap, uint16_t(0x07));
    const auto lead = slice(set, 1);
    CHECK(slice(set, 0) == host_statue_record(lead, true, 0x07));
  }
  if (out.size() == 2) {
    CHECK(std::equal(out[0].data.begin() + 0x10, out[0].data.begin() + 0x20, out[0].data.begin() + 32 + 0x10));
    CHECK_EQ(int(out[0].data[0x0A]), 0x08 | 0x06 | 0x01);
    CHECK(std::all_of(out[1].data.begin() + 0x10, out[1].data.begin() + 0x20, [](uint8_t b) { return b == 0; }));
  }
  SeqError e = SeqError::Ok;
  in1(s, 0, 8, host_rec(8, 0x09), &e);
  CHECK(e == SeqError::NotMember);
  std::vector<ComposedSet> all = out;
  for (uint64_t i = 8; i < 40; ++i) {
    in1(s, 1, i, kid_rec(1, i, 0x09));
    for (auto& x : in1(s, 2, i, kid_rec(2, i, 0x09))) all.push_back(x);
  }
  size_t rel = 0;
  for (const auto& set : all) {
    const bool released = set.data[0x0A] & 1;
    rel += released ? 1 : 0;
    CHECK(slice(set, 0) == host_statue_record(slice(set, 1), released, 0x07));
  }
  CHECK_EQ(rel, size_t(K1_RELEASE_RECORDS));
  CHECK_EQ(s.stats.host_statues, uint64_t(1));
  CHECK_EQ(s.stats.host_statue_records, uint64_t(all.size()));
  CHECK_EQ(s.stats.host_lead_changes, uint64_t(0));
  CHECK_EQ(s.asserts.total(), uint64_t(0));
  out.clear();
  f2 = 0;
  CHECK(s.set_host_statue(2, &out, &f2) == SeqError::Ok);
  CHECK(out.empty() && f2 == 0x07);
  CHECK_EQ(s.stats.host_statues, uint64_t(1));
}

TEST(dsseq, host_statue_lead_moves_down_the_live_aids) {
  std::vector<ComposedSet> out;
  Sequencer s(2, 0x0F, 32, {0, 1, 2, 3}, true, &out);
  for (uint64_t i = 0; i < 3; ++i) {
    in1(s, 0, i, host_rec(i, 0x09));
    for (uint8_t a = 1; a < 4; ++a) in1(s, a, i, kid_rec(a, i, 0x09));
  }
  uint8_t f2 = 0;
  CHECK(s.set_host_statue(2, &out, &f2) == SeqError::Ok);
  CHECK_EQ(int(f2), 0x0F);
  std::vector<ComposedSet> sets;
  auto play = [&](std::vector<uint8_t> live, uint64_t from, uint64_t to) {
    for (uint64_t i = from; i < to; ++i)
      for (uint8_t a : live)
        for (auto& x : in1(s, a, i, kid_rec(a, i, 0x09))) sets.push_back(x);
  };
  play({1, 2, 3}, 3, 10);
  CHECK(s.set_statue(1, &out) == SeqError::Ok);
  CHECK(s.lead_aid() == std::optional<uint8_t>(2));
  play({2, 3}, 10, 20);
  CHECK(s.set_statue(2, &out) == SeqError::Ok);
  CHECK(s.lead_aid() == std::optional<uint8_t>(3));
  play({3}, 20, 30);
  CHECK(s.set_statue(3, &out) == SeqError::StatueNotSupported);  // the last live member
  CHECK(!s.is_statue(3));
  CHECK_EQ(s.stats.host_lead_changes, uint64_t(2));
  CHECK(sets.size() > 20);
  for (const auto& set : sets) {
    CHECK_EQ(set.recv_bitmap, uint16_t(0x0F));
    size_t lead = 0;
    for (size_t a = 1; a < 4 && !lead; ++a)
      if (set.data[a * 32 + 8] == 0x50 + a) lead = a;
    CHECK(lead != 0);
    if (!lead) continue;
    const auto src = slice(set, lead);
    for (size_t a = 0; a < lead; ++a) {
      const auto r = slice(set, a);
      const bool released = r[0x0A] & 1;
      const auto want = a == 0 ? host_statue_record(src, released, 0x0F) : k1_statue_record(src, released);
      CHECK_MSG(r == want, "set " + std::to_string(set.n) + " aid " + std::to_string(a));
    }
  }
  CHECK_EQ(s.asserts.total(), uint64_t(0));
  CHECK(!s.is_halted());
}

TEST(dsseq, host_statue_refusals_change_nothing) {
  std::vector<ComposedSet> out;
  uint8_t f2 = 0;
  auto sp = hs_seq3();
  CHECK(sp->set_host_statue(3, &out, &f2) == SeqError::StatueNotSupported);
  CHECK(!sp->is_statue(0));
  CHECK(!sp->host_statue_flag2());
  CHECK(sp->lead_aid() == std::optional<uint8_t>(0));
  Sequencer t(2, 0x03, 32, {0, 1}, true, &out);
  in1(t, 0, 0, host_rec(0, 0x09));
  in1(t, 1, 0, kid_rec(1, 0, 0x09));
  CHECK(t.set_host_statue(2, &out, &f2) == SeqError::StatueNotSupported);
  CHECK(t.set_host_statue(0, &out, &f2) == SeqError::Ok && f2 == 0x03);  // min_live 0 counts as 1
  Sequencer h(2, 0x07, 32, {0, 1, 2}, true, &out);
  h.leave(2);
  CHECK(h.set_host_statue(1, &out, &f2) == SeqError::Halted);
  Sequencer sh(2, 0x07, 16, {0, 1, 2}, true, &out);
  CHECK(sh.set_host_statue(1, &out, &f2) == SeqError::StatueNotSupported);
  Sequencer k(2, 0x07, 32, {0, 1, 2}, true, &out);
  CHECK(k.set_statue(2, &out) == SeqError::Ok);
  CHECK(k.set_host_statue(2, &out, &f2) == SeqError::StatueNotSupported);  // a K1 statue is not live
  CHECK(k.set_host_statue(1, &out, &f2) == SeqError::Ok);
}

TEST(dsseq, host_statue_takes_the_parents_driven_stations_and_others_follow_the_lead) {
  std::vector<ComposedSet> out;
  Sequencer s(2, 0x1F, 32, {0, 1, 2, 3, 4}, true, &out);
  s.set_party_owner(0, 1);
  s.set_party_owner(2, 1);
  CHECK(s.set_driven(1, 0, 0, &out) == SeqError::Ok);
  CHECK(s.set_driven(3, 2, 0, &out) == SeqError::Ok);
  size_t took = 0;
  for (uint64_t i = 0; i < 3; ++i) {
    CHECK(s.add_party_keys(0, i, 1, {static_cast<uint16_t>(0x0100 + i)}, &took) == SeqError::Ok);
    in1(s, 0, i, host_rec(i, 0x09));
    CHECK(s.add_party_keys(2, i, 1, {static_cast<uint16_t>(0x0200 + i)}, &took) == SeqError::Ok);
    in1(s, 2, i, kid_rec(2, i, 0x09));
    in1(s, 4, i, kid_rec(4, i, 0x09));
  }
  CHECK(s.set_statue(4, &out) == SeqError::Ok);
  const uint64_t before = s.stats.statues;
  uint8_t f2 = 0;
  CHECK(s.set_host_statue(1, &out, &f2) == SeqError::Ok);
  CHECK_EQ(int(f2), 0x1F);
  CHECK_EQ(s.stats.statues, before + 2);  // aid 0 and its driven aid 1
  CHECK_EQ(s.statues_bitmap(), uint16_t(0x13));
  CHECK_EQ(s.driven_bitmap(), uint16_t(0x08));
  CHECK(s.lead_aid() == std::optional<uint8_t>(2));
  std::vector<ComposedSet> sets;
  for (uint64_t i = 3; i < 20; ++i) {
    CHECK(s.add_party_keys(2, i, 1, {static_cast<uint16_t>(0x0200 + i)}, &took) == SeqError::Ok);
    for (auto& x : in1(s, 2, i, kid_rec(2, i, 0x09))) sets.push_back(x);
  }
  size_t after = 0;
  for (const auto& set : sets) {
    if (set.n < 5) continue;
    ++after;
    const auto lead = slice(set, 2);
    auto rel = [&](size_t a) { return (set.data[a * 32 + 0x0A] & 1) != 0; };
    CHECK(slice(set, 0) == host_statue_record(lead, rel(0), 0x1F));
    CHECK(slice(set, 1) == k1_statue_record(lead, rel(1)));
    CHECK(slice(set, 3) == party_record(lead, static_cast<uint16_t>(0x0200 + (set.n - 2))));
    CHECK(slice(set, 4) == k1_statue_record(lead, rel(4)));
  }
  CHECK(after >= 10);
  CHECK_EQ(s.asserts.total(), uint64_t(0));
}

TEST(dsseq, host_statue_lead_of_a_set_must_be_due_in_it) {
  std::vector<ComposedSet> out;
  Sequencer s(2, 0x07, 32, {0, 2}, true, &out);
  for (uint64_t i = 0; i < 4; ++i) {
    in1(s, 0, i, host_rec(i, 0x09));
    in1(s, 2, i, kid_rec(2, i, 0x09));
  }
  uint64_t k = 0, j = 0;
  CHECK(s.join(1, &k, &j) == SeqError::Ok);
  CHECK(k == 6 && j == 8);
  in1(s, 0, 4, host_rec(4, 0x09));
  in1(s, 2, 4, kid_rec(2, 4, 0x09));
  uint8_t f2 = 0;
  CHECK(s.set_host_statue(1, &out, &f2) == SeqError::Ok);
  CHECK(s.lead_of(7) == std::optional<uint8_t>(2));
  CHECK(s.lead_of(8) == std::optional<uint8_t>(1));
  std::vector<ComposedSet> sets;
  for (uint64_t i = 5; i < 14; ++i) {
    for (auto& x : in1(s, 2, i, kid_rec(2, i, 0x09))) sets.push_back(x);
    for (auto& x : in1(s, 1, i - 5, kid_rec(1, i - 5, 0x09))) sets.push_back(x);
  }
  bool has7 = false, has10 = false;
  for (const auto& set : sets) {
    has7 = has7 || set.n == 7;
    has10 = has10 || set.n == 10;
    const bool rel = set.data[0x0A] & 1;
    const unsigned src_aid = set.n < 8 ? 2 : 1;
    size_t idx = 0;
    for (unsigned a = 0; a < src_aid; ++a) idx += (set.recv_bitmap >> a) & 1;
    CHECK_MSG(slice(set, 0) == host_statue_record(slice(set, idx), rel, 0x07), "set " + std::to_string(set.n));
  }
  CHECK(has7 && has10);
  CHECK_EQ(s.stats.host_lead_changes, uint64_t(1));
  CHECK_EQ(s.asserts.total(), uint64_t(0));
}
