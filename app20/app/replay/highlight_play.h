// app20/app/replay/highlight_play.h -- [3.6 G-ONE-CIKAN-2] the «Öne çıkan anlar» list of the replay being watched, as the app
// keeps it (docs/v36/G-ONE-CIKAN-2.md). One per playback, every platform: app_state.cpp opens it with the file (a device
// recording or a cached server replay), feeds it the Maç Karnesi and the playback's position after every UI frame
// (AppMachine::match_karne), and copies its rows into UiReplayPlayer. A row's jump target is its start key.
//
// Where the list comes from:
//   * a device recording of format_rev 6: the live match's primitive log (HLEV) at open: complete at once, nothing is fed;
//   * a rev 2-5 device recording or a server replay: what the playback has played so far (the list grows while it plays;
//     a server replay's talk markers (`.b5t`) and round points (`.b5p`) give its talk rows and rounds at open).
// Read-only towards the session: nothing here changes the simulation, the tally or a file.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "app/replay/analysis.h"   // [3.7 P-ANALIZ]
#include "app/replay/highlight_list.h"
#include "app/replay/server_replays.h"
#include "session/session_api.h"
#include "ui/ui_input.h"

namespace blt2::replay {
class ReaderSource;
}

namespace blt2::replay::hl {

class Playback {
 public:
  // a device recording (single-player files have no list: off). [3.7 P-ANALIZ] `analysed`: the file's «Analiz» result: the list is
  // complete at once with its primitives (the rounds from the file, else the ones the analysis saw)
  void open_device(const ReaderSource& src, const AnalysisResult* analysed = nullptr);
  // a cached server replay: its points and talk markers when they are there (null = none), the file's DataSharing session
  // [3.7 P-CILA4] `more` = the points are the first rounds' only (what an earlier playback saw): later rounds are learned while it plays
  void open_server(const app::srep::Points* pts, const app::srep::Talk* talk, const AnalysisResult* analysed = nullptr, bool more = false);
  // [3.7 P-CILA4] the round set `n` is in by the round starts known so far (0: before the first, or none known). A round point's state is taken
  // within a second of its round's first reported set: `slack` sets early still count as that round
  int round_at(uint32_t n, uint32_t slack = 0) const;
  bool round_start(int round, Key* k) const;   // false: not known
  void know_rounds(const app::srep::Points& pts);   // the first rounds' exact starts; the later ones stay as they were learned
  bool analysed() const { return analysed_; }
  void close();
  bool on() const { return on_; }
  bool complete() const { return list_.complete(); }
  // after a UI frame: the card the host read and the session's progress; `loads_extra` = the app's own restarts of the view
  // (a server replay's jump to a round point starts a new session: its sets count from there)
  void feed(const UiKarne& k, const session::ReplayProgress& p, uint32_t loads_extra, double now_s);
  void fill(UiReplayPlayer& pl) const;
  // row i's start key (false: no such row)
  bool row_start(int i, Key* start, int* round = nullptr) const;
  // facts for the app's events and the gates: {"source":..,"complete":..,"rows":..,"prims":..,"talk":..,"rounds":..,"build_ms":..}
  std::string facts_json() const;
  // the rows as JSON: {"list":facts,"current":[e,n]|null,"rows":[{"start":[e,n],"end":[e,n],"round":r,"at_s":s,"kinds":[names],
  // "seats":mask,"talk":b,"score":x}, ...]} (seats as a mask: never names)
  std::string rows_json() const;
  double build_ms() const { return build_ms_; }
  const std::vector<Row>& rows() const { return rows_; }
  const std::vector<PrimEv>& prim_log() const { return list_.prim_log(); }   // [3.7 Z-FILM] the commentator's list is made from the log
  const std::vector<Key>& round_keys() const { return list_.round_keys(); }
  const Key& end() const { return end_; }   // [3.7 P-VIDEO1] the match's last set when an «Analiz» result says it (n = 0: not known)

 private:
  void refresh(double now_s);
  void set_analysed(const AnalysisResult& a);
  bool on_ = false;
  bool server_ = false;
  bool analysed_ = false;   // [3.7 P-ANALIZ]
  List list_;
  std::vector<Row> rows_;
  uint64_t version_ = 0;
  std::vector<UiHighlight> ui_;
  bool cur_valid_ = false;
  Key cur_;
  Key end_;
  double build_ms_ = 0;
  uint64_t refreshes_ = 0;
};

}  // namespace blt2::replay::hl
