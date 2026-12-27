// app20/lansrv/tests/test_link.cpp -- ctest lansrv_link: the relay-side link fork (relay_link.h) replays
// vectors/link.txt (generated from net/blt2-net transport/link.rs) and must give the same datagrams byte for
// byte, plus the unit tests of link.rs ported.
#include <map>
#include <memory>
#include <utility>

#include "relay_link.h"
#include "rng.h"
#include "test_main.h"

using namespace lansrv;
using namespace wmnet;

namespace {

std::vector<uint8_t> rec_bytes(const Record& r) {
  std::vector<uint8_t> b;
  Writer w(b);
  w.u8(record_type(r));
  encode_body(r, w);
  return b;
}

LaneKey key_from_hex(const std::string& h, uint8_t dir) {
  auto b = lt::unhex(h);
  return LaneKey(b.data(), dir);
}

Record record_from_framed(const std::vector<uint8_t>& framed) {
  std::vector<Framed> f;
  WireError e = parse_records(framed.data(), framed.size(), &f);
  if (e != WireError::None || f.size() != 1) {
    lt::fail(__FILE__, __LINE__, "vector record does not parse");
    return Record(Nop{});
  }
  return f[0].rec;
}

}  // namespace

TEST(link, vectors) {
  std::map<std::string, std::unique_ptr<Link>> links;
  std::vector<std::vector<uint8_t>> dgrams;
  int lines = 0, mism = 0;
  auto mismatch = [&](const std::string& l, const std::string& got) {
    ++mism;
    CHECK_MSG(false, "link vector: " + l + "\n    got: " + got);
  };
  for (const auto& l : lt::vector_lines("link.txt")) {
    if (mism > 5) break;
    ++lines;
    auto [lhs, rhs] = lt::arrow(l);
    auto a = lt::split(lhs);
    const std::string& op = a[0];
    if (op == "link") {
      links[a[1]] = std::make_unique<Link>(LinkConfig{}, lt::u64(a[2]), key_from_hex(a[3], a[1] == "A" ? wmnet::DIR_C2S : wmnet::DIR_S2C),
                                               key_from_hex(a[4], a[1] == "A" ? wmnet::DIR_S2C : wmnet::DIR_C2S));  // SEC-3
      continue;
    }
    if (op == "end") {
      links.clear();
      dgrams.clear();
      continue;
    }
    Link& k = *links.at(a[1]);
    std::string got;
    if (op == "queue") {
      Record rec = record_from_framed(lt::unhex(a[6]));
      auto r = k.queue_r(rec, lt::u64(a[3]), a[4] == "1", lt::u64(a[5]));
      got = r ? std::to_string(*r) : "full";
    } else if (op == "void") {
      const uint64_t tag = lt::u64(a[2]);
      got = std::to_string(k.void_r([tag](uint8_t, uint64_t t) { return t == tag; }));
    } else if (op == "build") {
      const uint64_t now = lt::u64(a[2]);
      const bool force = a[3] == "1";
      std::optional<size_t> cap;
      if (a[4] != "-") cap = std::stoul(a[4]);
      const size_t n = std::stoul(a[5]);
      std::vector<OutItem> items;
      for (size_t i = 0; i < n; ++i) {
        auto f = lt::split(a[6 + i], ':');
        OutItem it;
        it.prio = static_cast<uint8_t>(std::stoul(f[0]));
        it.key = lt::u64(f[1]);
        it.origin_us = lt::u64(f[2]);
        it.bytes = lt::unhex(f[3]);
        items.push_back(std::move(it));
      }
      BuildResult r = k.build(now, items, force, cap);
      got = std::to_string(r.datagrams.size());
      for (const auto& d : r.datagrams) {
        got += " " + std::to_string(dgrams.size()) + ":" + std::to_string(d.bytes.size()) + ":" +
               std::to_string(d.origin_us) + ":" + std::to_string(hash64(d.bytes.data(), d.bytes.size()));
        dgrams.push_back(d.bytes);
      }
      got += " | ";
      if (r.unsent_keys.empty()) {
        got += "-";
      } else {
        for (size_t i = 0; i < r.unsent_keys.size(); ++i) got += (i ? "," : "") + std::to_string(r.unsent_keys[i]);
      }
    } else if (op == "timers") {
      k.on_timers(lt::u64(a[2]));
      continue;
    } else if (op == "deadline") {
      const uint64_t now = lt::u64(a[2]);
      auto d = k.next_deadline(now);
      got = (d ? std::to_string(*d) : std::string("-")) + " " + (k.wants_flush(now) ? "1" : "0");
    } else if (op == "recv") {
      const uint64_t at = lt::u64(a[2]);
      const size_t id = std::stoul(a[3]);
      if (id >= dgrams.size()) {
        mismatch(l, "no datagram " + a[3]);
        continue;
      }
      std::vector<uint8_t> d = dgrams[id];  // SEC-3: a copy, opened in place by receive
      Header h;
      if (Header::decode(d.data(), d.size(), &h) != WireError::None) {
        mismatch(l, "header does not decode");
        continue;
      }
      RecvInfo info;
      RecvError e = k.receive(at, h, d.data(), d.size(), &info);
      if (e == RecvError::Replay) {
        got = "replay";
      } else if (e == RecvError::BadTag) {
        got = "badtag";
      } else if (rhs == "ok-dup") {
        got = "ok-dup";
      } else {
        std::vector<uint8_t> all;
        size_t count = 0;
        if (h.kind == KIND_DATA) {
          std::vector<Framed> fr;
          if (parse_records(d.data() + HEADER_LEN, d.size() - HEADER_LEN - TAG_LEN, &fr) != WireError::None) {
            mismatch(l, "records do not parse");
            continue;
          }
          for (auto& f : fr) {
            if (f.rseq) {
              std::vector<Record> out;
              k.recv_r(at, *f.rseq, std::move(f.rec), &out);
              for (const auto& r : out) {
                auto b = rec_bytes(r);
                all.insert(all.end(), b.begin(), b.end());
                ++count;
              }
            } else {
              auto b = rec_bytes(f.rec);
              all.insert(all.end(), b.begin(), b.end());
              ++count;
            }
          }
        }
        got = "ok " + std::string(info.newest ? "1" : "0") + " " +
              (info.echo_sent_us ? std::to_string(*info.echo_sent_us) : std::string("-")) + " " + std::to_string(count) +
              " " + std::to_string(hash64(all.data(), all.size()));
      }
    } else if (op == "raw") {
      auto raw = k.build_raw(lt::u64(a[2]), std::vector<uint8_t>(std::stoul(a[3]), 0xAA));
      got = std::to_string(dgrams.size()) + ":" + std::to_string(raw.size()) + ":" +
            std::to_string(hash64(raw.data(), raw.size()));
      dgrams.push_back(raw);
    } else if (op == "stats") {
      const LinkStats& s = k.stats;
      std::ostringstream o;
      o << "dgrams_tx=" << s.dgrams_tx << " bytes_tx=" << s.bytes_tx << " dgrams_rx=" << s.dgrams_rx
        << " bytes_rx=" << s.bytes_rx << " bad_tag=" << s.bad_tag << " replayed=" << s.replayed
        << " ack_only_tx=" << s.ack_only_tx << " budget_deferred=" << s.budget_deferred << " r_queued=" << s.r_queued
        << " r_tx_first=" << s.r_tx_first << " r_retx=" << s.r_retx << " r_rto_events=" << s.r_rto_events
        << " r_tlp=" << s.r_tlp << " r_rack_lost=" << s.r_rack_lost << " r_echo_lost=" << s.r_echo_lost
        << " r_rx=" << s.r_rx << " r_rx_dup=" << s.r_rx_dup << " r_rx_buffered=" << s.r_rx_buffered
        << " r_rx_out_of_window=" << s.r_rx_out_of_window << " r_delivered=" << s.r_delivered
        << " rx_seq_first=" << s.rx_seq_first << " rx_seq_highest=" << s.rx_seq_highest
        << " rx_accepted=" << s.rx_accepted << " loss_ppm=" << s.rx_loss_ppm() << " srtt=" << k.rtt.srtt_us()
        << " rttvar=" << k.rtt.rttvar_us() << " rto=" << k.rto_us() << " pto=" << k.pto_us()
        << " r_unacked=" << k.r_unacked() << " r_outstanding=" << k.r_outstanding()
        << " r_unacked_bytes=" << k.r_unacked_bytes() << " r_in_next=" << k.r_in_next();
      got = o.str();
    } else {
      mismatch(l, "unknown op");
      continue;
    }
    if (got != rhs) mismatch(l.substr(0, 160), got);
  }
  CHECK(lines > 900);
  CHECK_EQ(mism, 0);
}

// link.rs tests: r_lane_in_order_with_loss, rto_fires, budget_limits_datagrams (ported)
namespace {
std::pair<std::unique_ptr<Link>, std::unique_ptr<Link>> pair() {
  uint8_t ka[32], kb[32];
  std::fill(ka, ka + 32, 1);
  std::fill(kb, kb + 32, 2);
  return {std::make_unique<Link>(LinkConfig{}, 99, LaneKey(ka, wmnet::DIR_C2S), LaneKey(kb, wmnet::DIR_S2C)),
          std::make_unique<Link>(LinkConfig{}, 99, LaneKey(kb, wmnet::DIR_S2C), LaneKey(ka, wmnet::DIR_C2S))};
}
std::vector<Record> deliver(uint64_t now, Link& to, std::vector<uint8_t> d) {  // SEC-3: by value, opened in place
  Header h;
  Header::decode(d.data(), d.size(), &h);
  RecvInfo info;
  to.receive(now, h, d.data(), d.size(), &info);
  std::vector<Framed> fr;
  parse_records(d.data() + HEADER_LEN, d.size() - HEADER_LEN - TAG_LEN, &fr);
  std::vector<Record> out;
  for (auto& f : fr) {
    if (f.rseq) {
      to.recv_r(now, *f.rseq, std::move(f.rec), &out);
    } else {
      out.push_back(std::move(f.rec));
    }
  }
  return out;
}
}  // namespace

TEST(link, r_lane_in_order_with_loss) {
  auto [a, b] = pair();
  uint64_t now = 1000;
  for (uint32_t i = 0; i < 5; ++i) {
    MemberEvent m;
    m.slot = 1;
    m.aid = 1;
    m.event = 1;
    m.silent_ms = static_cast<uint16_t>(i);
    m.assoc_epoch = i;
    CHECK(a->queue_r(Record(m), 0, false, 0).has_value());
    auto r = a->build(now, {}, false);
    CHECK_EQ(r.datagrams.size(), size_t(1));
    if (i != 2) deliver(now + 10000, *b, r.datagrams[0].bytes);
    now += 20000;
  }
  auto r = b->build(now, {}, true);
  deliver(now + 10000, *a, r.datagrams[0].bytes);
  now += 20000;
  CHECK(a->wants_flush(now));
  r = a->build(now, {}, false);
  auto got = deliver(now + 10000, *b, r.datagrams[0].bytes);
  std::vector<uint16_t> seq;
  for (auto& x : got) seq.push_back(std::holds_alternative<MemberEvent>(x) ? std::get<MemberEvent>(x).silent_ms : 99);
  CHECK((seq == std::vector<uint16_t>{2, 3, 4}));
}

TEST(link, void_r_keeps_rseq_contiguous) {
  auto [a, b] = pair();
  for (int i = 0; i < 4; ++i) {
    MemberEvent m;
    m.slot = 2;
    m.aid = 2;
    m.event = member_event::JOINED;
    m.assoc_epoch = static_cast<uint32_t>(i);
    a->queue_r(Record(m), i % 2, false, 0);
  }
  CHECK_EQ(a->void_r([](uint8_t, uint64_t t) { return t == 1; }), size_t(2));
  CHECK_EQ(a->void_r([](uint8_t, uint64_t t) { return t == 1; }), size_t(0));  // NOPs are never voided again
  auto r = a->build(1000, {}, false);
  auto got = deliver(2000, *b, r.datagrams[0].bytes);
  CHECK_EQ(got.size(), size_t(4));
  if (got.size() == 4) CHECK(std::holds_alternative<Nop>(got[1]) && std::holds_alternative<Nop>(got[3]));
  CHECK_EQ(b->r_in_next(), uint32_t(5));
}

TEST(link, byte_cap_limits_the_datagram) {
  auto [a, b] = pair();
  (void)b;
  DsSet s;
  s.ds_epoch = 1;
  s.recv_bitmap = 0xFF;
  s.data_len = 32;
  s.data.assign(256, 7);
  std::vector<OutItem> items;
  for (int i = 0; i < 3; ++i) items.push_back(OutItem{encode_framed(std::nullopt, Record(s)), prio::F, uint64_t(i), 0});
  auto r = a->build(1000, items, false, size_t(330));
  CHECK_EQ(r.datagrams.size(), size_t(1));
  if (!r.datagrams.empty()) CHECK(r.datagrams[0].bytes.size() <= 330);
  CHECK_EQ(r.unsent_keys.size(), size_t(2));
}

TEST(link, rto_fires) {
  auto [a, b] = pair();
  (void)b;
  a->queue_r(Record(Nop{}), 0, false, 0);
  auto r = a->build(1000, {}, false);
  CHECK_EQ(r.datagrams.size(), size_t(1));
  auto dl = a->next_deadline(1000);
  CHECK(dl.has_value() && *dl > 1000);
  a->on_timers(*dl);
  CHECK(a->wants_flush(*dl));
  CHECK_EQ(a->stats.r_rto_events + a->stats.r_tlp, uint64_t(1));
}
