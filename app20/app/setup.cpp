// app20/app/setup.cpp -- [v3-pub] the first-run Kurulum: what a file is, by content, and the board's row (app_api.h 7c;
// PLAN 8.1 rulings 48 and 57; ACIK_ISLER V3-PUB).
//
// A v3 build ships no ROM. The player points to their own ROM (only the European image passes, whole or trimmed: the
// SHA-1 of its used part plus a 0xFF tail, round 2). [E-FREEBIOS] ruling 283: no BIOS row any more (the built-in FreeBIOS
// and the generated firmware for everyone); a BIOS or firmware file offered anyway is turned away with a sentence that
// says it is not needed. Files are recognised by what they are, never by their names. Pure logic plus small file reads;
// AppMachine (app_state.cpp) owns one SetupModel. Tests use synthetic files and allow-lists.
//
// TURKISH TEXT: every Turkish sentence in this file is NEW (a proposal for the owner to approve, docs/V3_PUB_SETUP.md);
// the ones marked [E-FREEBIOS] are PROPOSALS of docs/v36/E-FREEBIOS.md.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

#include "app/app_api.h"
#include "app/json.h"

namespace blt2::app {

namespace fs = std::filesystem;

namespace {

fs::path P(const std::string& s) { return fs::u8path(s); }

std::string lower(std::string s) {
  for (char& c : s) {
    if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
  }
  return s;
}

bool listed(const std::vector<std::string>& list, const std::string& sha1) {
  for (const std::string& h : list) {
    if (lower(h) == sha1) return true;
  }
  return false;
}

std::string kib(uint64_t n) {
  if (n >= (1u << 20) && n % (1u << 20) == 0) return std::to_string(n >> 20) + " MB";
  if (n % 1024 == 0) return std::to_string(n / 1024) + " KB";
  return std::to_string(n) + " B";
}

const char* const kRowNameTr = "Oyun dosyası";
const char* const kRowNameEn = "The game file";

// A plausible DS game code: four upper-case letters or digits.
bool code_ok(const uint8_t* p) {
  for (int i = 0; i < 4; ++i) {
    const char c = char(p[i]);
    if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) return false;
  }
  return true;
}

}  // namespace

// CRC-16/MODBUS (reflected 0xA001, init 0xFFFF) over the first 0x15E header bytes = the u16 at 0x15E (GBATEK "DS
// Cartridge Header", header checksum). Every dumped DS ROM has it; random data passes once in 65536.
bool nds_header_ok(const uint8_t* h, size_t n) {
  if (h == nullptr || n < 0x160) return false;
  uint16_t crc = 0xFFFF;
  for (size_t i = 0; i < 0x15E; ++i) {
    crc ^= h[i];
    for (int b = 0; b < 8; ++b) crc = (crc & 1) ? uint16_t((crc >> 1) ^ 0xA001) : uint16_t(crc >> 1);
  }
  const uint16_t want = uint16_t(h[0x15E] | (h[0x15F] << 8));
  return crc == want && code_ok(h + 0x0C);
}

uint64_t nds_header_used_size(const uint8_t* h) {
  return uint64_t(h[0x80]) | (uint64_t(h[0x81]) << 8) | (uint64_t(h[0x82]) << 16) | (uint64_t(h[0x83]) << 24);
}

uint64_t nds_header_card_size(const uint8_t* h) { return h[0x14] <= 12 ? (uint64_t(0x20000) << h[0x14]) : 0; }

std::string setup_file_stamp(const std::string& path) {
  std::error_code ec;
  const fs::path p = P(path);
  if (!fs::is_regular_file(p, ec)) return {};
  const uint64_t size = fs::file_size(p, ec);
  if (ec) return {};
  const auto t = fs::last_write_time(p, ec);
  if (ec) return std::to_string(size) + ":?";
  return std::to_string(size) + ":" + std::to_string(static_cast<long long>(t.time_since_epoch().count()));
}

const char* setup_verdict_code(SetupVerdict v) {
  switch (v) {
    case SetupVerdict::Ok: return "ok";
    case SetupVerdict::Missing: return "missing";
    case SetupVerdict::Unreadable: return "unreadable";
    case SetupVerdict::Empty: return "empty";
    case SetupVerdict::Archive: return "archive";
    case SetupVerdict::NotNds: return "not_nds";
    case SetupVerdict::OtherGame: return "other_game";
    case SetupVerdict::OtherRegion: return "other_region";
    case SetupVerdict::RomChanged: return "rom_changed";
    case SetupVerdict::TooBig: return "too_big";
    case SetupVerdict::BiosFile: return "bios_file";
  }
  return "?";
}

SetupFileCheck setup_check_file(const std::string& path, const SetupAllowList& allow, const std::string& rom_stamp_ok) {
  SetupFileCheck c;
  std::error_code ec;
  const fs::path p = P(path);
  if (path.empty() || !fs::is_regular_file(p, ec)) return c;   // Missing (a folder too)
  c.size = fs::file_size(p, ec);
  if (ec) {
    c.verdict = SetupVerdict::Unreadable;
    return c;
  }
  c.stamp = setup_file_stamp(path);
  if (c.size == 0) {
    c.verdict = SetupVerdict::Empty;
    return c;
  }
  if (c.size > kRomMaxSize) {   // never read: a DSi NAND, a disc image, a video
    c.verdict = SetupVerdict::TooBig;
    return c;
  }
  // the first bytes: archives by magic, a DS header
  uint8_t head[0x200] = {};
  size_t got = 0;
  {
    std::ifstream in(p, std::ios::binary);
    if (!in) {
      c.verdict = SetupVerdict::Unreadable;
      return c;
    }
    in.read(reinterpret_cast<char*>(head), sizeof head);
    got = static_cast<size_t>(std::max<std::streamsize>(0, in.gcount()));
  }
  const bool zip = got >= 4 && std::memcmp(head, "PK\x03\x04", 4) == 0;
  const bool sz = got >= 6 && std::memcmp(head, "7z\xBC\xAF\x27\x1C", 6) == 0;
  const bool rar = got >= 4 && std::memcmp(head, "Rar!", 4) == 0;
  const bool gz = got >= 2 && head[0] == 0x1F && head[1] == 0x8B;
  if (zip || sz || rar || gz) {
    c.verdict = SetupVerdict::Archive;
    return c;
  }
  const bool header = got >= 0x160 && nds_header_ok(head, got);
  if (header) c.game_code.assign(reinterpret_cast<const char*>(head + 0x0C), 4);
  if (!header) {
    // [E-FREEBIOS] bios9.bin (4 KiB), bios7.bin (16 KiB), a DSi BIOS (64 KiB) or a firmware.bin: not needed any more
    const bool bios_size = c.size == 4 * 1024 || c.size == 16 * 1024 || c.size == 64 * 1024 || bios_firmware_size_ok(c.size);
    c.verdict = bios_size ? SetupVerdict::BiosFile : SetupVerdict::NotNds;
    return c;
  }
  c.slot = 0;
  // the same game: "YB2" + a region letter
  if (c.game_code != kRomGameCode) {
    c.verdict = c.game_code.compare(0, 3, std::string(kRomGameCode).substr(0, 3)) == 0 ? SetupVerdict::OtherRegion
                                                                                        : SetupVerdict::OtherGame;
    if (c.verdict == SetupVerdict::OtherGame) c.slot = -1;
    return c;
  }
  // YB2P [round 2, ruling 61 (5)]: the whole image or a trimmed copy of it. The file must hold the used part (header 0x80)
  // and must not be longer than the card (header 0x14); the used part is hashed, the rest must be the card's 0xFF.
  const uint64_t used = nds_header_used_size(head);
  const uint64_t card = nds_header_card_size(head);
  c.trimmed = card != 0 && c.size < card;
  if (used < 0x200 || card == 0 || used > card || c.size < used || c.size > card) {
    c.verdict = SetupVerdict::RomChanged;   // cut inside the game data, or padded beyond the card
    return c;
  }
  // the start-up shortcut for a file accepted before (same size and time), else the content
  if (!rom_stamp_ok.empty() && rom_stamp_ok == c.stamp) {
    c.verdict = SetupVerdict::Ok;
    return c;
  }
  bool tail_ff = false;
  c.hashed = true;
  if (!sha1_file_prefix_hex(path, used, &c.sha1, &tail_ff)) {
    c.verdict = SetupVerdict::Unreadable;
    return c;
  }
  c.verdict = listed(allow.rom_used, c.sha1) && tail_ff ? SetupVerdict::Ok : SetupVerdict::RomChanged;
  return c;
}

UiText setup_verdict_text(const SetupFileCheck& c, int row) {
  const std::string size_tr = kib(c.size);
  switch (c.verdict) {
    case SetupVerdict::Ok:
      if (c.slot == 0 && c.trimmed) {
        return UiText("Oyun dosyası doğru (Avrupa sürümü, YB2P, kırpılmış kopya).",
                      "The game file is right (European version, YB2P, a trimmed copy).");
      }
      return UiText("Oyun dosyası doğru (Avrupa sürümü, YB2P).", "The game file is right (European version, YB2P).");
    case SetupVerdict::Missing:
      return UiText("Dosya bulunamadı.", "File not found.");
    case SetupVerdict::Unreadable:
      return UiText("Dosya okunamadı. İzinleri ya da diski kontrol et.", "The file cannot be read. Check its permissions or the disk.");
    case SetupVerdict::Empty:
      return UiText("Dosya boş (0 bayt).", "The file is empty (0 bytes).");
    case SetupVerdict::Archive:
      return UiText("Bu bir arşiv (zip, 7z, rar). Önce içindeki dosyayı çıkar, sonra onu göster.",
                    "This is an archive (zip, 7z, rar). Extract the file inside first, then pick that.");
    case SetupVerdict::NotNds:
      return UiText("Bu dosya tanınmadı. Beklenen: oyun dosyası (.nds).",   // [E-FREEBIOS] PROPOSAL
                    "This file is not recognised. Expected: the game file (.nds).");
    case SetupVerdict::OtherGame:
      return UiText("Bu başka bir DS oyunu (oyun kodu " + c.game_code + "). Gereken oyun kodu YB2P.",
                    "This is another DS game (game code " + c.game_code + "). The game code needed is YB2P.");
    case SetupVerdict::OtherRegion:
      return UiText("Bu oyunun başka bir bölge sürümü (" + c.game_code + "). Yalnızca Avrupa sürümü (YB2P) çalışır.",
                    "This is another region of the game (" + c.game_code + "). Only the European version (YB2P) works.");
    case SetupVerdict::RomChanged:
      return UiText("Avrupa sürümü, ama dosya değiştirilmiş ya da bozuk (içeriği farklı). Değiştirilmemiş bir kopya gerekiyor; kırpılmış kopya da olur.",
                    "The European version, but the file was changed or is damaged (different content). An unchanged copy is needed; a trimmed copy is fine.");
    case SetupVerdict::TooBig:
      return UiText("Dosya çok büyük (" + size_tr + "); bir DS oyun dosyası olamaz.",   // [E-FREEBIOS] PROPOSAL
                    "The file is too big (" + size_tr + "); it cannot be a DS game file.");
    case SetupVerdict::BiosFile:   // [E-FREEBIOS] PROPOSAL
      return UiText("Bu bir BIOS ya da firmware dosyası (" + size_tr + "). Artık gerekmez: uygulama kendi BIOS'uyla gelir. Oyun dosyasını (.nds) göster.",
                    "This is a BIOS or firmware file (" + size_tr + "). It is not needed any more: the app comes with its own BIOS. Pick the game file (.nds).");
  }
  (void)row;
  return UiText();
}

// ───────────────────────────────────────────── SetupModel ─────────────────────────────────────────────

namespace {
// The Switch's one place for the row (app_api.h kSwitchRomPath; [v3 r-host] ruling 85: only sdmc:/switch/octoblast/).
const std::array<const char*, kSetupRows> kFixedPaths = {{kSwitchRomPath}};
}  // namespace

void SetupModel::configure(bool fixed_paths, SetupAllowList allow) {
  fixed_ = fixed_paths;
  allow_ = std::move(allow);
  if (fixed_) path_ = {kFixedPaths[0]};
}

void SetupModel::load(const Settings& s) {
  if (fixed_) {
    path_ = {kFixedPaths[0]};
    remembered_ = {false};
    return;
  }
  path_ = {s.rom_path};   // [E-FREEBIOS] a 3.5 file's bios7_path / bios9_path are not read any more (settings_store)
  for (size_t i = 0; i < size_t(kSetupRows); ++i) remembered_[i] = !path_[i].empty();
  rom_stamp_ = s.rom_stamp;
  rom_stamp_path_ = rom_stamp_.empty() ? std::string() : s.rom_path;
}

void SetupModel::store(Settings& s) {
  const bool withdrawn = stamp_withdrawn_;
  stamp_withdrawn_ = false;
  if (fixed_) return;   // the Switch never stores its fixed paths (its stamp lives in memory only)
  std::string* dst[kSetupRows] = {&s.rom_path};
  for (size_t i = 0; i < size_t(kSetupRows); ++i) {
    if (check_[i].verdict == SetupVerdict::Ok) *dst[i] = path_[i];   // a wrong file is shown, never remembered
  }
  if (check_[0].verdict == SetupVerdict::Ok && !rom_stamp_.empty() && rom_stamp_path_ == path_[0]) {
    s.rom_stamp = rom_stamp_;
  } else if (withdrawn) {
    s.rom_stamp.clear();   // [F2] the remembered ROM was refused: the next start reads it again, whatever its stamp
  }
}

void SetupModel::refresh(bool full) {
  for (size_t i = 0; i < size_t(kSetupRows); ++i) {
    auto check_one = [&](const std::string& path) {
      // the stamp shortcut only for the very file it was taken from (and never on "Tekrar kontrol et")
      const std::string stamp = (i == 0 && !full && !rom_stamp_.empty() && path == rom_stamp_path_) ? rom_stamp_ : std::string();
      SetupFileCheck c = path.empty() ? SetupFileCheck{} : setup_check_file(path, allow_, stamp);
      // a file that is another row's (a remembered path swapped by hand): not this row's
      if (c.verdict == SetupVerdict::Ok && c.slot != int(i)) c.verdict = SetupVerdict::NotNds;
      return c;
    };
    if (fixed_) path_[i] = kFixedPaths[i];   // the Switch: its one fixed place
    check_[i] = check_one(path_[i]);
  }
  if (check_[0].verdict == SetupVerdict::Ok) {
    if (!check_[0].stamp.empty()) {
      rom_stamp_ = check_[0].stamp;
      rom_stamp_path_ = path_[0];
    }
  } else if (!rom_stamp_.empty()) {
    // [F2] the ROM is not right now (refused after a read, changed, gone): its stamp no longer vouches for anything, so a
    // same-size changed file with the old time (cp -p, rsync -t) is read in full next time instead of being trusted
    rom_stamp_.clear();
    rom_stamp_path_.clear();
    stamp_withdrawn_ = true;
  }
}

int SetupModel::offer(const std::string& path, int row) {
  if (row < -1 || row >= kSetupRows) row = -1;   // [F3] a row outside the board is a drop (the automation verb passes any number)
  const SetupFileCheck c = setup_check_file(path, allow_);
  const int target = c.slot;
  const bool ok = c.verdict == SetupVerdict::Ok && target >= 0;
  const std::string file = fs::u8path(path).filename().u8string();
  if (ok) {
    path_[size_t(target)] = path;
    check_[size_t(target)] = c;
    remembered_[size_t(target)] = false;
    if (target == 0) {
      rom_stamp_ = c.stamp;
      rom_stamp_path_ = path;
    }
    note_bad_ = false;
    if (c.trimmed) {   // [round 2] a trimmed copy: said once, so nobody wonders about its size
      note_ = UiText(std::string(kRowNameTr) + " hazır: " + file + " (kırpılmış kopya)",
                     std::string(kRowNameEn) + " ready: " + file + " (a trimmed copy)");
    } else {
      note_ = UiText(std::string(kRowNameTr) + " hazır: " + file, std::string(kRowNameEn) + " ready: " + file);
    }
    return target;
  }
  // refused: shown on the row it belongs to (or the row it was picked for) unless that row already holds a good file --
  // or the row's own file is the one that was just refused (it changed since the row's check: the row must say so)
  const int show = target >= 0 ? target : row;
  const UiText why = setup_verdict_text(c, show);
  const bool same_file = show >= 0 && path_[size_t(show)] == path;
  if (same_file && show == 0 && !rom_stamp_.empty() && rom_stamp_path_ == path) {   // [F2] its stamp vouches no more
    rom_stamp_.clear();
    rom_stamp_path_.clear();
    stamp_withdrawn_ = true;
  }
  if (show >= 0 && (check_[size_t(show)].verdict != SetupVerdict::Ok || same_file)) {
    path_[size_t(show)] = path;   // the row itself says what is wrong; no second copy in the note
    check_[size_t(show)] = c;
    remembered_[size_t(show)] = false;
    note_ = UiText();
    note_bad_ = false;
    return -1;
  }
  note_bad_ = true;   // no row can show it (a drop that fits nothing, or the row already holds a good file)
  note_ = UiText(file + ": " + why.tr, file + ": " + why.en);
  return -1;
}

bool SetupModel::ready() const {
  for (size_t i = 0; i < size_t(kSetupRows); ++i) {
    if (check_[i].verdict != SetupVerdict::Ok || check_[i].slot != int(i)) return false;
  }
  return true;
}

UiSetup SetupModel::ui(const std::function<std::string(const std::string&)>& display) const {
  UiSetup u;
  u.enabled = true;
  u.fixed_paths = fixed_;
  u.can_pick = !fixed_;
  u.can_drop = !fixed_;
  for (size_t i = 0; i < size_t(kSetupRows); ++i) {
    UiSetupFile& f = u.files[i];
    const SetupFileCheck& c = check_[i];
    if (!path_[i].empty()) f.path_display = display ? display(path_[i]) : path_[i];
    if (fixed_ && f.path_display.rfind("sdmc:", 0) == 0) f.path_display = f.path_display.substr(5);   // "/switch/octoblast/..."
    if (c.verdict == SetupVerdict::Ok) {
      f.state = SetupFileState::Ok;
    } else if (c.verdict == SetupVerdict::Missing) {
      f.state = SetupFileState::Missing;
      if (fixed_) {
        f.problem = UiText("Dosya yok: SD kartta bu adla bu yolda olmalı.",
                           "Not there: it must be on the SD card under this name and path.");
      } else if (remembered_[i]) {
        f.problem = UiText("Daha önce seçilen dosya bulunamadı (taşındı ya da silindi). Yeniden göster.",
                           "The file chosen before is gone (moved or deleted). Point to it again.");
      }
    } else {
      f.state = SetupFileState::Wrong;
      f.problem = setup_verdict_text(c, int(i));
    }
  }
  u.ready = ready();
  u.note = note_;
  u.note_bad = note_bad_;
  return u;
}

std::string SetupModel::json() const {
  std::string out = std::string("{\"ready\":") + (ready() ? "true" : "false") + ",\"fixed\":" + (fixed_ ? "true" : "false") + ",\"rows\":[";
  for (size_t i = 0; i < size_t(kSetupRows); ++i) {
    const SetupFileCheck& c = check_[i];
    out += std::string(i ? "," : "") + "{\"path\":" + json::quote(path_[i]) + ",\"verdict\":" + json::quote(setup_verdict_code(c.verdict)) +
           ",\"slot\":" + std::to_string(c.slot) + ",\"size\":" + std::to_string(c.size) + ",\"code\":" + json::quote(c.game_code) + "}";
  }
  return out + "]}";
}

}  // namespace blt2::app
