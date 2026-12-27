// ps4/src/ps4_auto.cpp -- see ps4_auto.h (PS4-8, TEST only).
#include "ps4_auto.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <thread>

#include <sys/stat.h>

#include "session/session_api.h"
#include "session/v22_ram.h"
#include "ui/ui_input.h"

// the platform's immediate exit (main_ps4.cpp): sceSystemServiceLoadExec("exit") on the console, _exit on the Mac
extern "C" void ps4_exit_now(int code);

namespace blt2::ps4 {

namespace {

constexpr uint32_t kRngWord = 0x0210DD18u;      // the game's RNG word (E4/E7 "rng", session/replay.cpp)
constexpr uint32_t kWlRecords = 0x1CCu;         // WLWork + 0x1CC: the shared records (replay.cpp "recs")
constexpr uint32_t kWlRecordBytes = 8u * 0x20u;
// round 8: the game's own frame counter (BBP_SysGetFrame reads it; docs/E2: two readers, both presentation): it advances once
// per game frame, so per real second it says how fast the GAME runs, independent of the host's frame counting
constexpr uint32_t kGameFrameWord = 0x0210DFA0u;
constexpr uint32_t kSceneBattle = 0x18;          // the battle round's scene (digest "scene=18" in every run so far)
// round 8: the game's own battle clock, u16 in 1/60 s (found on the desk check: 73 RAM dumps 10 DS frames apart, the only
// steadily rising battle counter beside the frame counters; it gains 2 per game logic frame, i.e. it assumes the game's
// 30 Hz battle logic; next to the round-end countdown 0x02139DD0, session/v22_ram.h)
constexpr uint32_t kGameClockHalf = 0x02139DC8u;

uint64_t fnv64(const uint8_t* p, size_t n, uint64_t h = 1469598103934665603ull) {
    for (size_t i = 0; i < n; ++i) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}
uint32_t rd32(const uint8_t* ram, uint32_t size, uint32_t a) {
    uint32_t v = 0;
    std::memcpy(&v, ram + (a & (size - 1u) & ~3u), 4);
    return v;
}
std::string trim(std::string s) {
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    return s.substr(i);
}
std::string abs_in(const std::string& data, const std::string& v) {
    if (v.empty() || v[0] == '/') return v;
    return data + "/" + v;
}
bool copy_file(const std::string& from, const std::string& to, std::string* err) {
    std::ifstream in(from, std::ios::binary);
    if (!in) { *err = "cannot read " + from; return false; }
    std::ostringstream ss;
    ss << in.rdbuf();
    const std::string tmp = to + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) { *err = "cannot write " + tmp; return false; }
        const std::string b = ss.str();
        out.write(b.data(), std::streamsize(b.size()));
        if (!out) { *err = "short write " + tmp; return false; }
    }
    std::remove(to.c_str());
    if (std::rename(tmp.c_str(), to.c_str()) != 0) { *err = "cannot rename onto " + to; return false; }
    return true;
}
std::string read_text(const std::string& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    if (in) ss << in.rdbuf();
    return ss.str();
}
template <class T>
T pct(std::vector<T> v, double q) {
    if (v.empty()) return T{};
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, size_t(q * double(v.size())))];
}

struct Watchdog {
    std::atomic<double> last{0};
    std::atomic<bool> stop{false};
    double limit = 60;
    std::string out;
    std::thread th;
};

// BLT2_PS4_DIGEST_R7=1 (desk check only, never on the console): the digest taken as round 7 took it (test of the test)
bool digest_r7_labels() {
#ifdef __ORBIS__
    return false;
#else
    static const bool on = [] {
        const char* e = std::getenv("BLT2_PS4_DIGEST_R7");
        return e && *e == '1';
    }();
    return on;
#endif
}

}  // namespace

AutoConfig load_auto_config(const std::string& data_dir) {
    AutoConfig c;
#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
    (void)data_dir;
    c.note = "live build: no automation";
    return c;
#else
    const std::string path = data_dir + "/ps4_auto.cfg";
    std::ifstream in(path);
    if (!in) {
        c.note = "no " + path;
        return c;
    }
    c.script = data_dir + "/ps4_auto/script.txt";
    c.save = data_dir + "/ps4_auto/save.sav";
    c.out = data_dir + "/ps4_auto_out";
    std::string line;
    std::string read;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
        if (k == "MODE") c.mode = v;
        else if (k == "MINUTES") c.minutes = std::max(0.1, std::atof(v.c_str()));
        else if (k == "SCRIPT") c.script = abs_in(data_dir, v);
        else if (k == "SAVE") c.save = v.empty() ? std::string() : abs_in(data_dir, v);
        else if (k == "OUT") c.out = abs_in(data_dir, v);
        else if (k == "T2D") c.t2d = std::clamp(std::atoi(v.c_str()), -1, 2);
        else if (k == "SETTLE_S") c.settle_s = std::max(0.0, std::atof(v.c_str()));
        else if (k == "HOME_TIMEOUT_S") c.home_timeout_s = std::max(10.0, std::atof(v.c_str()));
        else if (k == "WARMUP_S") c.warmup_s = std::max(0.0, std::atof(v.c_str()));
        else if (k == "WATCHDOG_S") c.watchdog_s = std::max(10.0, std::atof(v.c_str()));
        else if (k == "DIGEST") c.digest = v != "0";
        else continue;
        read += (read.empty() ? "" : " ") + k + "=" + v;
    }
    if (c.mode != "single") {
        c.note = "MODE=" + c.mode + " is not known (only single)";
        return c;
    }
    c.on = true;
    c.note = read.empty() ? "defaults" : read;
    return c;
#endif
}

AutoRun::AutoRun(AutoConfig cfg, std::string data_dir, std::function<void(const std::string&)> log)
    : cfg_(std::move(cfg)), data_(std::move(data_dir)), log_(std::move(log)) {
    if (!cfg_.on) return;
    ::mkdir(cfg_.out.c_str(), 0777);
    const std::string st = trim(read_text(cfg_.out + "/auto.state"));
    if (!st.empty() && st.rfind("running ", 0) != 0) {
        log_("[ps4auto] auto.state says '" + st + "': the measurement ran already (delete " + cfg_.out +
             "/auto.state to run it again); the app starts normally");
        return;
    }
    int attempt = 1;
    if (st.rfind("running ", 0) == 0) attempt = std::atoi(st.c_str() + 8) + 1;
    if (attempt > 2) {
        log_("[ps4auto] two launches ended inside the measurement (auto.state '" + st + "'): giving up, the app starts normally");
        std::FILE* f = std::fopen((cfg_.out + "/summary.txt").c_str(), "a");
        if (f) {
            std::fprintf(f, "RESULT INCOMPLETE: two launches ended inside the measurement (crash or forced exit); last state '%s'\n",
                         st.c_str());
            std::fclose(f);
        }
        write_state("gave-up");
        return;
    }
    write_state("running " + std::to_string(attempt));
    active_ = true;
    rows_.reserve(size_t(cfg_.minutes * 60.0 * 62.0) + 1024);
    t_launch_ = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    log_("[ps4auto] measurement on (attempt " + std::to_string(attempt) + "): " + cfg_.note + "; results in " + cfg_.out);
    // the watchdog: the main loop must mark progress at least every watchdog_s seconds
    auto* w = new Watchdog();
    w->limit = cfg_.watchdog_s;
    w->out = cfg_.out;
    w->last = t_launch_;
    w->th = std::thread([w] {
        while (!w->stop.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
            if (!w->stop.load() && now - w->last.load() > w->limit) {
                if (std::FILE* f = std::fopen((w->out + "/summary.txt").c_str(), "a")) {
                    std::fprintf(f, "RESULT FAIL: watchdog: the main loop made no progress for %.0f s\n", now - w->last.load());
                    std::fclose(f);
                }
                ps4_exit_now(3);
            }
        }
    });
    wd_ = w;
}

AutoRun::~AutoRun() {
    if (dig_) std::fclose(dig_);
    if (auto* w = static_cast<Watchdog*>(wd_)) {
        w->stop = true;
        if (w->th.joinable()) w->th.join();
        delete w;
    }
}

void AutoRun::add_check_line(const std::string& line) {
    if (!active_) return;
    check_lines_.push_back(line);
    if (std::FILE* f = std::fopen((cfg_.out + "/uicheck.txt").c_str(), "a")) {
        std::fprintf(f, "%s\n", line.c_str());
        std::fclose(f);
    }
}

void AutoRun::heartbeat(double now) {
    if (auto* w = static_cast<Watchdog*>(wd_)) w->last = now;
}

void AutoRun::write_state(const std::string& s) {
    const std::string p = cfg_.out + "/auto.state", tmp = p + ".tmp";
    if (std::FILE* f = std::fopen(tmp.c_str(), "w")) {
        std::fprintf(f, "%s\n", s.c_str());
        std::fclose(f);
        std::remove(p.c_str());
        std::rename(tmp.c_str(), p.c_str());
    }
}

std::string AutoRun::on_frame(double now, int app_state, bool session_running, const std::string& state_json) {
    if (!active_ || finished_) return {};
    heartbeat(now);
    const auto st = static_cast<AppState>(app_state);
    switch (stage_) {
        case 0:   // wait for Ana ekran
            if (st == AppState::Home) {
                t_home_ = now;
                t_settle_ = now;
                stage_ = 1;
                char b[160];
                std::snprintf(b, sizeof b, "[ps4auto] Ana ekran reached %.2f s after the start", now - t_launch_);
                log_(b);
            } else if (now - t_launch_ > cfg_.home_timeout_s) {
                fail_ = "Ana ekran not reached within " + std::to_string(int(cfg_.home_timeout_s)) + " s (screen " +
                        to_string(st) + "); app state " + state_json;
                log_("[ps4auto] FAIL: " + fail_);
                finish("home not reached");
            }
            return {};
        case 1: {  // settle, then start Tek Oyunculu
            if (now - t_settle_ < cfg_.settle_s) return {};
            std::string err;
            if (!cfg_.save.empty()) {
                const std::string dst = data_ + "/saves/blt2_slot0.sav";
                ::mkdir((data_ + "/saves").c_str(), 0777);
                if (!copy_file(cfg_.save, dst, &err)) {
                    fail_ = "test save: " + err;
                    log_("[ps4auto] FAIL: " + fail_);
                    finish("save");
                    return {};
                }
                log_("[ps4auto] test save restored: " + cfg_.save + " -> " + dst);
            }
            std::FILE* sf = std::fopen(cfg_.script.c_str(), "r");
            if (!sf) {
                fail_ = "script missing: " + cfg_.script;
                log_("[ps4auto] FAIL: " + fail_);
                finish("script");
                return {};
            }
            std::fclose(sf);
            setenv("BLT2_KEY_SCRIPT", cfg_.script.c_str(), 1);
            setenv("BLT2_SCREEN_HASH_LOG", (cfg_.out + "/screen_hash.log").c_str(), 1);
            setenv("BLT2_KEY_LOG", (cfg_.out + "/key_log.txt").c_str(), 1);
            std::remove((cfg_.out + "/screen_hash.log").c_str());
            std::remove((cfg_.out + "/key_log.txt").c_str());
            if (cfg_.digest) {
                dig_ = std::fopen((cfg_.out + "/digest.log").c_str(), "w");
                if (dig_) {
                    static char buf[1 << 20];
                    std::setvbuf(dig_, buf, _IOFBF, sizeof buf);
                    std::fprintf(dig_, "# PS4-8 digest v1: D <ds_frames> rng=<hex> scene=<hex> recs=<hex> objs=<hex>; R <ds_frames> ram=<fnv64 of main RAM>\n");
                }
            }
            t_start_ = now;
            stage_ = 2;
            log_("[ps4auto] starting Tek Oyunculu (verb single_ui) with BLT2_KEY_SCRIPT=" + cfg_.script);
            return "single_ui";
        }
        case 2:   // started: wait for the match screen
            if (session_running && st == AppState::Match && phase_ == uint16_t(session::SessionPhase::InGame)) {
                t_ingame_ = now;
                stage_ = 3;
                char b[160];
                std::snprintf(b, sizeof b, "[ps4auto] in game %.2f s after the start (DS frame %" PRIu64 ")", now - t_start_, frames_last_);
                log_(b);
            } else if (now - t_start_ > 120.0) {
                fail_ = std::string("the session did not reach the game within 120 s (screen ") + to_string(st) + "); " + state_json;
                log_("[ps4auto] FAIL: " + fail_);
                finish("no game");
            }
            return {};
        case 3:   // warm-up
            if (!session_running) {
                fail_ = "the session ended during the warm-up";
                finish("session ended");
                return {};
            }
            if (now - t_ingame_ >= cfg_.warmup_s) {
                t_meas_ = now;
                last_sec_ = now;
                frames0_ = frames_last_;
                underruns0_ = underruns_last_;
                stage_ = 4;
                log_("[ps4auto] measured window starts");
            }
            return {};
        case 4:   // measuring
            if (!session_running) {
                fail_ = "the session ended inside the measured window";
                log_("[ps4auto] FAIL: " + fail_);
                finish("session ended");
                return {};
            }
            if (now - t_meas_ >= cfg_.minutes * 60.0) {
                ds_frames_meas_ = frames_last_ - frames0_;
                stage_ = 5;
                t_stop_ = now;
                log_("[ps4auto] measured window done: leaving the game (verb leave)");
                return "leave";
            }
            return {};
        case 5:   // stopping
            if (!session_running) {
                finish("done");
            } else if (now - t_stop_ > 30.0) {
                fail_ = "the session did not end within 30 s";
                finish("stop timeout");
            }
            return {};
        default:
            return {};
    }
}

void AutoRun::digest_frame(session::EngineSession* s, uint64_t frames) {
    const uint8_t* ram = s->main_ram();
    const uint32_t n = s->main_ram_size();
    if (!dig_ || !ram || n != session::v22::kRamSize) return;
    const uint32_t rng = rd32(ram, n, kRngWord), scene = rd32(ram, n, session::v22::kSceneCur);
    uint64_t recs = 0;
    const uint32_t wl = rd32(ram, n, session::v22::kWlWorkPtr);
    if (session::v22::ram_pointer(wl) && wl + kWlRecords + kWlRecordBytes <= 0x02400000u)
        recs = fnv64(ram + ((wl + kWlRecords) & (n - 1u)), kWlRecordBytes);
    UiRamSnapshot snap;
    session::ram_view::read(ram, n, s->rom_known(), snap);
    uint64_t h = fnv64(reinterpret_cast<const uint8_t*>(&snap.valid), 1);
    const uint8_t np = uint8_t(snap.n_players);
    h = fnv64(&np, 1, h);
    for (int i = 0; i < kMaxPlayers && snap.valid; ++i) {
        const UiRamSlot& r = snap.slot[size_t(i)];
        const uint8_t f[4] = {uint8_t(r.valid), uint8_t(r.alive), uint8_t(r.dying), uint8_t(r.visible)};
        h = fnv64(f, 4, h);
        h = fnv64(reinterpret_cast<const uint8_t*>(&r.x), 2, h);
        h = fnv64(reinterpret_cast<const uint8_t*>(&r.y), 2, h);
    }
    std::fprintf(dig_, "D %" PRIu64 " rng=%08x scene=%x recs=%016" PRIx64 " objs=%016" PRIx64 "\n", frames, rng, scene, recs, h);
    ++dig_lines_;
    if (ramdump_frames_.empty()) {   // BLT2_PS4_RAMDUMP=n[,n...] (desk check only): parsed once; {0} = none
        ramdump_frames_.push_back(0);
        if (const char* rd = std::getenv("BLT2_PS4_RAMDUMP")) {
            for (const char* q = rd; *q;) {
                char* e = nullptr;
                const unsigned long long v = std::strtoull(q, &e, 10);
                if (e == q) break;
                if (v) ramdump_frames_.push_back(v);
                q = *e == ',' ? e + 1 : e;
                if (!*e) break;
            }
        }
    }
    if (std::find(ramdump_frames_.begin() + 1, ramdump_frames_.end(), frames) != ramdump_frames_.end()) {
        // test only (desk check of a RAM difference): the 4 MiB main RAM of this frame; ROM-derived, never leaves the run folder
        if (std::FILE* f = std::fopen((cfg_.out + "/ram_" + std::to_string(frames) + ".bin").c_str(), "wb")) {
            std::fwrite(ram, 1, n, f);
            std::fclose(f);
        }
    }
    if (frames % 600u == 0u) {
        std::fprintf(dig_, "R %" PRIu64 " ram=%016" PRIx64 "\n", frames, fnv64(ram, n));
        ++ram_lines_;
    }
}

void AutoRun::on_step(double t0, double t1, session::EngineSession* s) {
    if (!active_ || finished_ || !s) return;
    // round 8: only the timing here. The session's frame counter (stats().frames) is updated in after_present(), so read
    // here it is the count BEFORE this step; round 7 took the digest here with that count as the label, and a step that ran
    // no frame (the 0107 pause) wrote the previous frame's RAM under the next label (the frame-11640 difference). The frame
    // count, the digest and the per-second rows moved to on_after_present().
    phase_ = uint16_t(s->phase());
    step_us_ = (t1 - t0) * 1e6;
#ifndef __ORBIS__
    if (digest_r7_labels()) {   // desk check only: round 7's digest timing, so the pause test can show it catches the bug
        const session::SessionStats& st = s->stats();
        const uint64_t sf = st.frames - r7_frames_last_;
        r7_frames_last_ = st.frames;
        if (stage_ >= 3 && stage_ <= 4 && s->phase() == session::SessionPhase::InGame && sf == 1) digest_frame(s, st.frames);
    }
#endif
}

void AutoRun::on_present(double t_draw0, double t_present_end, double hold_s) {
    if (!active_ || finished_) return;
    if (stage_ == 4 && last_present_ > 0) {
        FrameRow r;
        r.t_ms = uint32_t((t_present_end - t_meas_) * 1e3);
        r.interval_us = uint32_t(std::min(4e9, (t_present_end - last_present_) * 1e6));
        r.step_us = uint32_t(std::min(4e9, step_us_));
        r.draw_us = uint32_t(std::min(4e9, std::max(0.0, (t_present_end - t_draw0 - hold_s) * 1e6)));   // own work only
        r.ds_frames = step_frames_;
        r.phase = phase_;
        r.hold_us = uint32_t(std::min(4e9, hold_s * 1e6));
        r.ds_frames = 0;   // filled by on_after_present() of this tick
        rows_.push_back(r);
        row_open_ = true;
    }
    last_present_ = t_present_end;
}

void AutoRun::on_after_present(double now, session::EngineSession* s) {
    if (!active_ || finished_ || !s) return;
    const session::SessionStats& st = s->stats();   // fresh: after_present() just ran update_stats()
    step_frames_ = uint16_t(std::min<uint64_t>(st.frames - frames_last_, 65535u));
    frames_last_ = st.frames;
    underruns_last_ = st.audio_underruns;
    phase_ = uint16_t(s->phase());
    if (row_open_) {
        rows_.back().ds_frames = step_frames_;
        if (step_frames_ == 0) ++paused_presents_;
        row_open_ = false;
    }
    if (stage_ == 3 && underruns_ingame0_ == 0) underruns_ingame0_ = st.audio_underruns + 1;   // +1: "set"
    // the digest of the frame this step ran, labelled as before (round 7 wrote "D n" for the RAM after frame n + 1: n = the
    // count before the step), so the 0104 / 0106 logs stay comparable line by line
    if (stage_ >= 3 && stage_ <= 4 && s->phase() == session::SessionPhase::InGame && step_frames_ == 1 && !digest_r7_labels())
        digest_frame(s, st.frames - 1);
    if (stage_ == 4 && now - last_sec_ >= 10.0) {   // every 10 s: the session's own stats line (no klog, memory only)
        last_sec_ = now;
        char b[200];
        std::snprintf(b, sizeof b, "t=%.0f frames=%" PRIu64 " present_fps=%.2f emu_ms_avg=%.3f emu_ms_p99=%.3f underruns=%u ",
                      now - t_meas_, st.frames, double(st.present_fps), double(st.emu_ms_avg), double(st.emu_ms_p99), st.audio_underruns);
        sec_lines_.push_back(std::string(b) + s->debug_command("{\"cmd\":\"frontend_stats\"}"));
    }
    speed_sample(now, s);
}

void AutoRun::speed_sample(double now, session::EngineSession* s) {
    if (!clock_probe_ || stage_ < 3 || stage_ > 4) return;
    ClockSample c;
    clock_probe_(c);
    rtc_now_ = c.rtc_s;
    const uint8_t* ram = s->main_ram();
    const uint32_t n = s->main_ram_size();
    const bool ram_ok = ram && n == session::v22::kRamSize;
    const uint32_t scene = ram_ok ? rd32(ram, n, session::v22::kSceneCur) : 0;
    const uint32_t gframe = ram_ok ? rd32(ram, n, kGameFrameWord) : 0;
    const uint32_t gclock = ram_ok ? (rd32(ram, n, kGameClockHalf) & 0xFFFFu) : 0;   // u16 at a 4-aligned address
    game_clock_now_ = gclock;
    // the overlay: a battle round starts when the scene becomes the battle scene
    if (scene == kSceneBattle && (scene_last_ != kSceneBattle || round_rtc0_ < 0)) {
        round_rtc0_ = c.rtc_s;
        round_frames0_ = frames_last_;
        round_clock0_ = gclock;
    }
    scene_last_ = scene;
    if (fps_rtc_t_ < 0 || c.rtc_s - fps_rtc_t_ >= 1.0) {
        if (fps_rtc_t_ >= 0) fps_rtc_ = double(frames_last_ - fps_frames_) / (c.rtc_s - fps_rtc_t_);
        fps_rtc_t_ = c.rtc_s;
        fps_frames_ = frames_last_;
    }
    if (stage_ != 4) return;
    if (!speed_) {   // the window's first sample: the zero of every clock
        speed_ = std::fopen((cfg_.out + "/speed.csv").c_str(), "w");
        if (speed_)
            std::fprintf(speed_, "# PS4-8 round 8: one row per monotonic second of the measured window; every clock relative to "
                                 "the window start; game_clock = the game's battle clock 0x02139DC8 (1/60 s), absolute\n"
                                 "mono_s,rtc_s,uptime_s,port_s,ds_frames,game_frames,game_clock,scene,paused_presents\n");
        clk0_ = c;
        speed_mono0_ = now;
        speed_frames0_ = frames_last_;
        game_frame0_ = gframe;
        speed_next_ = now;
    }
    if (now < speed_next_) return;
    // the battle clock's rate: RTC seconds and clock ticks between two rows that are both in a battle round
    if (speed_rows_ > 0 && scene == kSceneBattle && last_row_scene_ == kSceneBattle && gclock >= last_row_clock_ &&
        gclock - last_row_clock_ < 1200) {
        battle_rtc_s_ += c.rtc_s - clk_last_.rtc_s;
        battle_clock_ticks_ += gclock - last_row_clock_;
        battle_frames_ += frames_last_ - last_speed_frames_;
    }
    last_row_scene_ = scene;
    last_row_clock_ = gclock;
    speed_next_ += 1.0;
    if (speed_next_ < now) speed_next_ = now + 1.0;
    clk_last_ = c;
    game_frame_last_ = gframe;
    last_speed_frames_ = frames_last_;
    last_speed_mono_ = now;
    ++speed_rows_;
    if (speed_)
        std::fprintf(speed_, "%.3f,%.3f,%.3f,%.3f,%" PRIu64 ",%u,%u,%x,%" PRIu64 "\n", now - speed_mono0_, c.rtc_s - clk0_.rtc_s,
                     c.uptime_s - clk0_.uptime_s, c.port_s - clk0_.port_s, frames_last_ - speed_frames0_, gframe - game_frame0_,
                     gclock, scene, paused_presents_);
    if (speed_ && (speed_rows_ % 30) == 0) std::fflush(speed_);
}

std::string AutoRun::speed_line(bool* pass) const {
    const double rtc = clk_last_.rtc_s - clk0_.rtc_s, up = clk_last_.uptime_s - clk0_.uptime_s, port = clk_last_.port_s - clk0_.port_s;
    // the frames between the first and the last row (whole seconds of the window)
    uint64_t frames = 0;
    double mono = 0;
    if (speed_rows_ >= 2) {
        frames = last_speed_frames_ - speed_frames0_;
        mono = last_speed_mono_ - speed_mono0_;
    }
    const double rate = rtc > 0 ? double(frames) / rtc : 0.0;
    *pass = speed_rows_ >= 2 && std::fabs(rate - kDsRateHz) <= 0.3;
    char b[640];
    std::snprintf(b, sizeof b,
                  "SPEED %s: %" PRIu64 " DS frames in %.3f s by the RTC = %.3f per second (DS %.3f; PASS within 59.83 +- 0.3); the same "
                  "span by the monotonic clock %.3f s, by the uptime clock %.3f s, by the audio port %.3f s of sound; the game's "
                  "own frame counter advanced %u (%.3f per RTC second); in battle rounds the game's own clock ran %.1f s in %.1f RTC s "
                  "(%.3f game seconds per real second; %.1f DS frames per game second); paused presents %" PRIu64
                  ", pad events ignored %" PRIu64,
                  *pass ? "PASS" : "FAIL", frames, rtc, rate, kDsRateHz, mono, up, port, game_frame_last_ - game_frame0_,
                  rtc > 0 ? double(game_frame_last_ - game_frame0_) / rtc : 0.0, double(battle_clock_ticks_) / 60.0, battle_rtc_s_,
                  battle_rtc_s_ > 0 ? double(battle_clock_ticks_) / 60.0 / battle_rtc_s_ : 0.0,
                  battle_clock_ticks_ ? double(battle_frames_) * 60.0 / double(battle_clock_ticks_) : 0.0, paused_presents_, pad_ignored_);
    return b;
}

OverlayInfo AutoRun::overlay() const {
    OverlayInfo o;
    if (!active_ || finished_ || stage_ < 3 || stage_ > 4 || !clock_probe_) return o;
    o.show = true;
    o.round_rtc_s = round_rtc0_ >= 0 ? rtc_now_ - round_rtc0_ : 0.0;
    o.round_frames = round_rtc0_ >= 0 ? frames_last_ - round_frames0_ : 0;
    o.game_clock_s = round_rtc0_ >= 0 && scene_last_ == kSceneBattle ? double(uint16_t(game_clock_now_ - round_clock0_)) / 60.0 : -1.0;
    o.fps_rtc = fps_rtc_;
    o.window_rtc_s = speed_ ? rtc_now_ - clk0_.rtc_s : 0.0;
    return o;
}

void AutoRun::finish(const std::string& why) {
    if (!active_ || finished_) return;
    finished_ = true;
    quit_ = true;
    if (dig_) {
        std::fclose(dig_);
        dig_ = nullptr;
    }
    if (speed_) {
        std::fclose(speed_);
        speed_ = nullptr;
    }
    // frames.csv
    if (std::FILE* f = std::fopen((cfg_.out + "/frames.csv").c_str(), "w")) {
        std::fprintf(f, "t_ms,interval_us,step_us,draw_us,ds_frames,phase,hold_us\n");
        for (const FrameRow& r : rows_)
            std::fprintf(f, "%u,%u,%u,%u,%u,%u,%u\n", r.t_ms, r.interval_us, r.step_us, r.draw_us, unsigned(r.ds_frames), unsigned(r.phase),
                         r.hold_us);
        std::fclose(f);
    }
    if (std::FILE* f = std::fopen((cfg_.out + "/stats.log").c_str(), "w")) {
        for (const auto& l : sec_lines_) std::fprintf(f, "%s\n", l.c_str());
        std::fclose(f);
    }
    std::vector<uint32_t> iv, stp, drw;
    iv.reserve(rows_.size());
    uint64_t late = 0, over = 0, multi = 0, held = 0;
    uint32_t ivmax = 0;
    for (const FrameRow& r : rows_) {
        if (r.hold_us > 0) ++held;
        iv.push_back(r.interval_us);
        stp.push_back(r.step_us);
        drw.push_back(r.draw_us);
        if (r.interval_us > 25000) ++late;              // a frame that stayed on screen for 1.5 periods or more
        if (r.step_us + r.draw_us > 16683) ++over;      // own work over one DS period
        if (r.ds_frames != 1) ++multi;
        ivmax = std::max(ivmax, r.interval_us);
    }
    const double wall = t_meas_ > 0 ? (rows_.empty() ? 0.0 : rows_.back().t_ms / 1e3) : 0.0;
    const uint64_t dsf = ds_frames_meas_ ? ds_frames_meas_ : (frames_last_ > frames0_ ? frames_last_ - frames0_ : 0);
    const double fps = wall > 0 ? double(dsf) / wall : 0.0;
    const uint32_t und = underruns_last_ - underruns0_;
    const bool complete = why == "done" && fail_.empty();
    // verdict of this job (brief): 60 FPS (the DS rate 59.83: >= 59.5 over the window), no audio underrun in the window,
    // the frames presented at an even rhythm (round 7: the PACING verdict; it replaces "late == 0", which one slow step in ten
    // minutes failed), the UI self-check OK, the host's audio check OK (console: the audio meter), round 8: the SPEED line
    // (DS frames per RTC second within 59.83 +- 0.3); the digests are judged on the Mac (auto_compare.py: console vs console,
    // console vs desktop)
    const PacingVerdict pv = pacing_verdict(iv);
    bool ui_seen = false, ui_ok = false;
    for (const auto& l : check_lines_)
        if (l.rfind("uicheck texture:", 0) == 0) { ui_seen = true; ui_ok = l.rfind("uicheck texture: OK", 0) == 0; }
    std::string audio_line;
    const bool audio_ok = !audio_check_ || audio_check_(audio_line);
    bool speed_ok = false;
    const std::string sl = speed_line(&speed_ok);
    const bool pass = complete && fps >= 59.5 && und == 0 && pv.pass && ui_seen && ui_ok && audio_ok && speed_ok;
    char b[1600];
    std::snprintf(b, sizeof b,
                  "RESULT %s: why=%s window_s=%.1f presented=%zu ds_frames=%" PRIu64 " fps=%.3f "
                  "interval_us p50=%u p90=%u p99=%u max=%u late_over_25ms=%" PRIu64 " own_over_16.7ms=%" PRIu64
                  " step_us p50=%u p90=%u p99=%u draw_us p50=%u p90=%u p99=%u multi_frame_steps=%" PRIu64
                  " audio_underruns_window=%u audio_underruns_session=%u digest_lines=%" PRIu64 " ram_lines=%" PRIu64
                  " home_s=%.2f pacing=%s irregular=%" PRIu64 " irregular_run=%" PRIu64 " stalls=%" PRIu64 " held_frames=%" PRIu64
                  " paused_presents=%" PRIu64 " speed=%s uicheck=%s audio=%s%s%s",
                  !complete ? "INCOMPLETE" : pass ? "PASS" : "FAIL", why.c_str(), wall, rows_.size(), dsf, fps,
                  pct(iv, 0.5), pct(iv, 0.9), pct(iv, 0.99), ivmax, late, over, pct(stp, 0.5), pct(stp, 0.9), pct(stp, 0.99),
                  pct(drw, 0.5), pct(drw, 0.9), pct(drw, 0.99), multi, und, underruns_last_, dig_lines_, ram_lines_,
                  t_home_ >= 0 ? t_home_ - t_launch_ : -1.0, pv.pass ? "PASS" : "FAIL", pv.irregular, pv.longest_run, pv.stalls, held,
                  paused_presents_, speed_ok ? "PASS" : "FAIL", !ui_seen ? "none" : ui_ok ? "OK" : "FAIL", !audio_check_ ? "n/a" : audio_ok ? "OK" : "FAIL",
                  fail_.empty() ? "" : " fail=", fail_.c_str());
    if (std::FILE* f = std::fopen((cfg_.out + "/summary.txt").c_str(), "a")) {
        std::fprintf(f, "%s\n", b);
        std::fprintf(f, "%s\n", pv.line.c_str());
        std::fprintf(f, "%s\n", sl.c_str());
        if (!audio_line.empty()) std::fprintf(f, "%s\n", audio_line.c_str());
        if (!sec_lines_.empty()) std::fprintf(f, "last stats: %s\n", sec_lines_.back().c_str());
        for (const auto& l : check_lines_) std::fprintf(f, "%s\n", l.c_str());
        std::fclose(f);
    }
    log_(std::string("[ps4auto] ") + b);
    log_(std::string("[ps4auto] ") + pv.line);
    log_(std::string("[ps4auto] ") + sl);
    if (!audio_line.empty()) log_(std::string("[ps4auto] ") + audio_line);
    write_state(complete ? "done" : "failed " + why);
}

}  // namespace blt2::ps4
