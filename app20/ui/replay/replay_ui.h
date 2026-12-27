// app20/ui/replay/replay_ui.h -- the replay screens (task H, v2.2 V22-REPLAY; docs/V22_REPLAY.md). Owner: task H.
//
//   draw_replays     "Tekrarlar": a full-screen board in the canvas look (header, back pill, one panel of rows: tarih,
//                    oda, oyuncular, süre, Otomatik/Kalıcı chip, Uyumsuz sürüm / Farklı BIOS / Yarım / Bozuk badges;
//                    Oynat, Kaydet / Kalıcıdan çıkar, Sil with an inline confirm; the empty state). D-pad / A / B.
//   draw_replay_bar  the playback overlay around the DS picture: the players panel stays on the left (overlay::
//                    draw_players), the bar takes the right side: TEKRAR, round k/n, time, Durdur/Devam, 1x/2x/4x,
//                    Sonraki tur, Çık, "İleri sarılıyor…". B / Esc = Çık.
//
// Both take the usual Ctx (ui::draw's board window) and append ReplayActions; nothing is emitted while
// UiState::prewarm is set. Until the main session wires them into ui.cpp (AppState::Replays, MatchKind::Replay), the
// *_frame functions below are standalone entry points with ui::draw's frame contract (call between ImGui::NewFrame
// and ImGui::Render): the background, the "##board" window, B / Esc. tests/replay_ui uses them.
#pragma once

#include <string>
#include <vector>

#include "ui/ctx.h"
#include "ui/replay/replay_view.h"

namespace blt2::ui::replay {

void draw_replays(Ctx& c, const UiReplayList& list, std::vector<ReplayAction>& out);
void draw_replay_bar(Ctx& c, const UiReplayPlayer& pl, std::vector<ReplayAction>& out);
// [3.6 G-ONE-CIKAN-2] «Öne çıkan anlar» (replay_highlights.cpp): the card is up over a replay (ui.cpp draws it in the modal window),
// open / close it (the bar's button, Tab), the card itself, a row's texts ("Tur k · m:ss"; the kinds or "Konuşma")
bool highlights_open(const Ctx& c);
void highlights_toggle(bool open);
void draw_highlights_card(Ctx& c);
// [3.7 P-ANLAR] the settings of a video (filter, frame, this video's own sound) and the window that asks for them (replay_board.cpp), shared by
// «Videoya çevir» and the player's «Paylaş»: 0 = open, 1 = İptal, 2 = Başla. clip_open: the bar's «Paylaş» opens it over the replay,
// which is paused meanwhile (the same modal layer as «Öne çıkan anlar»: highlights_open / draw_highlights_card cover both)
struct VideoChoice {
  DisplayFilter filter = DisplayFilter::Xbrz;
  bool framed = true;
  int music = 100, effects = 100;
  bool ask_captions = false;   // [3.7 P-VIDEO1] the window also asks for «Yazılar» (the video of marked moments)
  bool captions = true;
  bool ask_spiker = false;     // [3.7 Z-FILM] the window also asks for «Spiker» (the films with moments), with the sentence of ruling 457 under it
  bool spiker = true;
  bool written() const { return (ask_captions && captions) || (ask_spiker && spiker); }   // something is drawn over the game picture
  // [3.7 P-VIDEO2] «Kalite»: the choice, what the encoder takes (bit 0 framed, bit 1 bare), and what the file size in the window is made
  // from: the video's length and whether it is the whole replay («Videoya çevir») or a clip
  bool high = false;
  int high_ok = 3;
  bool whole = false;
  double seconds = 0;
  bool about_said = false;     // [3.7 P-TELEFON] the line beside the size says «yaklaşık» already (ruling 429: once)
  uint64_t max_bytes = 0;      // [3.7 P-TELEFON] UiReplayList::video_max_bytes
  std::string before;          // [3.7 P-TELEFON] a phone's whole replay: what to know before the start, over the note ("" = a desktop)
  bool high_now() const { return high && (high_ok & (framed ? 1 : 2)) != 0; }   // as it would be made
  VideoPicture picture() const { return video_fit(video_picture(whole, filter, framed, written(), high_now()), whole ? seconds : 0, max_bytes); }
  // the action's. [3.7 P-CILA2 H-443 7] «Kalite» is the player's choice (the app remembers it and asks the encoder only for what it takes):
  // a remembered «Yüksek» stays on a device or a frame choice that makes Normal
  int value() const {
    return video_export_value(filter, framed, music, effects) | (ask_captions && captions ? kVideoExportCaptions : 0) | (high ? kVideoExportHigh : 0) |
           (ask_spiker && spiker ? kVideoExportSpiker : 0);
  }
};
std::string video_size_text(const Ctx& c, const VideoChoice& b);   // "yaklaşık 19 MB" ("19 MB" with about_said), "" without a length
int settings_form(Ctx& c, const Rect& area, const char* title, const std::string& what, const char* note, const char* id_cancel, const char* id_go,
                  VideoChoice& b);
void clip_open(Ctx& c, const UiReplayPlayer& pl, std::vector<ReplayAction>& out);   // (the same window for «Video oluştur»: replay_highlights.cpp)
std::string highlight_when(const Ctx& c, const UiHighlight& h);
std::string highlight_label(const Ctx& c, const UiHighlight& h);
// [3.7 P-ANALIZ] a five-pointed star (the «Öne çıkan anlar» ★ rows, the «Analiz» marks): centre, outer radius, colour
void star_icon(const Painter& p, ImVec2 c, float r, ImU32 col);
// [3.7 P-ANALIZ] the «Analiz» card (replay_board.cpp): it takes the rows' place on both tabs while the job runs / ended
void analysis_card(Ctx& c, const Rect& area, const UiReplayAnalysis& x, std::vector<ReplayAction>& out);
// [3.7 P-OZET] «Maç özeti»: its settings window over the rows of either tab (replay_board.cpp). `target` = a device path (a kept server replay's
// too) or, `server_id`, a Sunucu row's id; `what` = the row's line; the summary's moments, stars and length (UiReplayEntry::ozet*)
void summary_dialog_open(const std::string& target, bool server_id, const std::string& what, int moments, int stars, uint32_t ms);

// [B5-2] the "Sunucu" tab (replay_server.cpp): the pills, the cards (loading / empty / unavailable / failed / downloading / download
// error: true = a card was drawn, no rows), the rows, and B / Esc (true = it closed a card or cancelled a download)
void draw_server_tabs(Ctx& c, const UiSrvReplays& s, const Rect& r, std::vector<ReplayAction>& out);
bool draw_server_cards(Ctx& c, const UiSrvReplays& s, const Rect& area, std::vector<ReplayAction>& out);
void draw_server_rows_desktop(Ctx& c, const UiSrvReplays& s, const Rect& area, std::vector<ReplayAction>& out);
void draw_server_rows_mobile(Ctx& c, const UiSrvReplays& s, const Rect& area, std::vector<ReplayAction>& out);
bool server_back(const UiSrvReplays& s, std::vector<ReplayAction>& out);
// [3.7 P-CILA2 H-428] the line over a list that leaves matches of another version out ("" when none is left out)
std::string server_hidden_note(const Ctx& c, const UiSrvReplays& s);

void draw_replays_frame(const UiFrameInput& in, const UiReplayList& list, std::vector<ReplayAction>& out);
// `in.match` gives the players panel (kind Room, roster, ram) and the DS rect, as in a room match
void draw_replay_bar_frame(const UiFrameInput& in, const UiReplayPlayer& pl, std::vector<ReplayAction>& out);

// Forget the board's own state (the open delete confirm, the focus request): on entering "Tekrarlar".
void reset_state();

}  // namespace blt2::ui::replay
