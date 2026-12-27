// app20/app/relay_child.cpp -- the LAN server child process, desktop only (owner: track C).
//
// launcher/src/net.rs ensure_local_server, pidfile_path, pid_is_blt2_server, kill_pid, detach, one-to-one:
//   1. a blt2-server that already answers on 127.0.0.1 (discovery V2 + ListRooms) is reused;
//   2. an orphan named by the pidfile that no longer answers is killed, if it really is a blt2-server;
//   3. the TCP and the UDP port must be free;
//   4. spawn `blt2-server --mode lan --port P --idle-exit-secs 60 --pidfile F --party on [--advertise-ip IP]
//      [--k1 on --hostmig X] --l-max 9 --slow-mark on --late-fill on [--host-leave-closes on] [--rejoin on] [--event-log L]` ([v3.1 LCAP],
//      [v3.1 DEFAULTS153], [LANSRV-PAR], [3.6 C-LAN-GEC]) in its own
//      process group (Unix) / with CREATE_NEW_PROCESS_GROUP | CREATE_NO_WINDOW (Windows), stdout+stderr
//      appended to <log_dir>/blt2-server.log, so the app closing never ends a running match;
//   5. wait up to 4 s for ListRooms; a child that exits at once is reported with its log path.
// The Switch and the PS4 have no second process: supported() is false and make_relay_child() returns a null
// object (platform.can_host_lan == false, PLAN 8.1 ruling 37).
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <thread>

#include "app/app_api.h"
#include "app/internal.h"
#include "app/net_sock.h"

#if defined(__SWITCH__) || defined(__ORBIS__) || defined(__PROSPERO__)
#define BLT2_RELAY_CHILD 0
#else
#define BLT2_RELAY_CHILD 1
#endif

#if BLT2_RELAY_CHILD
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifndef CREATE_NO_WINDOW
#define CREATE_NO_WINDOW 0x08000000
#endif
#else
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif
#endif

namespace blt2::app {

namespace fs = std::filesystem;

bool RelayChild::supported() { return BLT2_RELAY_CHILD != 0; }

namespace {

class NullRelayChild final : public RelayChild {
 public:
  bool available() const override { return false; }   // [v3 T1] never a server (the default would say supported(), false here too)
  bool ensure_local_server(const RelayChildOptions&, const std::function<void(const std::string&)>&, std::string* error) override {
    if (error) *error = "LAN hosting is not available on this platform";
    return false;
  }
  bool running() const override { return false; }
  void stop() override {}
};

}  // namespace

#if BLT2_RELAY_CHILD

namespace {

#if defined(_WIN32)
using Pid = DWORD;

std::wstring widen(const std::string& s) {
  if (s.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

// CommandLineToArgvW quoting
std::wstring quote_arg(const std::wstring& a) {
  if (!a.empty() && a.find_first_of(L" \t\n\v\"") == std::wstring::npos) return a;
  std::wstring out = L"\"";
  for (size_t i = 0;; ++i) {
    size_t backslashes = 0;
    while (i < a.size() && a[i] == L'\\') {
      ++i;
      ++backslashes;
    }
    if (i == a.size()) {
      out.append(backslashes * 2, L'\\');
      break;
    }
    if (a[i] == L'"') {
      out.append(backslashes * 2 + 1, L'\\');
      out.push_back(L'"');
    } else {
      out.append(backslashes, L'\\');
      out.push_back(a[i]);
    }
  }
  out.push_back(L'"');
  return out;
}

bool pid_is_blt2_server(Pid pid) {
  HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!h) return false;
  wchar_t buf[1024];
  DWORD n = 1024;
  bool ok = false;
  if (QueryFullProcessImageNameW(h, 0, buf, &n)) ok = std::wstring(buf, n).find(L"blt2-server") != std::wstring::npos;
  CloseHandle(h);
  return ok;
}

void kill_pid(Pid pid) {
  HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
  if (!h) return;
  TerminateProcess(h, 1);
  CloseHandle(h);
}
#else
using Pid = pid_t;

bool pid_is_blt2_server(Pid pid) {
  const std::string cmd = "ps -p " + std::to_string(pid) + " -o comm= 2>/dev/null";
  FILE* f = popen(cmd.c_str(), "r");
  if (!f) return false;
  std::string out;
  char buf[256];
  while (std::fgets(buf, sizeof buf, f)) out += buf;
  pclose(f);
  return out.find("blt2-server") != std::string::npos;
}

void kill_pid(Pid pid) { ::kill(pid, SIGTERM); }
#endif

bool lobby_answers(int port) {
  auto client = make_tcp_lobby_client();
  ClientRequest req;
  req.kind = ClientRequest::Kind::ListRooms;
  return client->request("127.0.0.1:" + std::to_string(port), port, req, 0).ok;
}

class DesktopRelayChild final : public RelayChild {
 public:
  ~DesktopRelayChild() override {
#if defined(_WIN32)
    if (proc_) CloseHandle(proc_);
#endif
  }

  bool ensure_local_server(const RelayChildOptions& opt, const std::function<void(const std::string&)>& log,
                           std::string* error) override {
    if (child_alive()) return true;   // an earlier server of ours that still runs (main.rs: have_child)
    forget_child();
    const int port = opt.port;
    const std::string lo = "127.0.0.1:" + std::to_string(port);
    last_pidfile_ = opt.pidfile.empty() ? default_pidfile(port) : opt.pidfile;
    if (discover_at(lo, 300) && lobby_answers(port)) {
      if (log) log("[server] blt2-server zaten calisiyor (127.0.0.1:" + std::to_string(port) + "), yeniden kullaniliyor");
      reused_ = true;
      return true;
    }
    reused_ = false;
    // an orphan of ours that no longer answers: its pidfile names it
    const fs::path pf = fs::u8path(opt.pidfile.empty() ? default_pidfile(port) : opt.pidfile);
    last_pidfile_ = pf.u8string();
    {
      std::FILE* f = std::fopen(pf.u8string().c_str(), "rb");
      if (f) {
        char buf[64] = {0};
        const size_t n = std::fread(buf, 1, sizeof buf - 1, f);
        std::fclose(f);
        std::string t(buf, n);
        while (!t.empty() && (t.back() == '\n' || t.back() == '\r' || t.back() == ' ')) t.pop_back();
        bool digits = !t.empty() && t.size() <= 10;
        for (char c : t) digits = digits && c >= '0' && c <= '9';
        if (digits) {
          const unsigned long pid = std::stoul(t);
          if (pid > 0 && pid_is_blt2_server(static_cast<Pid>(pid))) {
            if (log) log("[server] yanit vermeyen eski blt2-server (pid " + t + ") kapatiliyor");
            kill_pid(static_cast<Pid>(pid));
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
          }
        }
        std::error_code ec;
        fs::remove(pf, ec);
      }
    }
    // the port must be free (TCP lobby; the UDP relay shares the number)
    std::string why;
    if (!net::tcp_port_free(static_cast<uint16_t>(port), &why)) {
      if (error) {
        *error = "Port " + std::to_string(port) +
                 " baska bir program tarafindan kullaniliyor (eski surum acik olabilir) / port " + std::to_string(port) +
                 " is in use by another program (an older version may be running): " + why;
      }
      return false;
    }
    if (!net::udp_port_free(static_cast<uint16_t>(port), &why)) {
      if (error) *error = "UDP port " + std::to_string(port) + " kullanimda / UDP port " + std::to_string(port) + " is in use";
      return false;
    }
    std::error_code ec;
    if (!fs::exists(fs::u8path(opt.server_bin), ec)) {
      if (error) *error = "blt2-server bulunamadi / not found: " + opt.server_bin;
      return false;
    }
    const fs::path log_dir = fs::u8path(opt.log_dir.empty() ? fs::temp_directory_path(ec).u8string() : opt.log_dir);
    fs::create_directories(log_dir, ec);
    const fs::path log_path = log_dir / "blt2-server.log";
    // release 2.2 (W5-MERGE, V22_PARTY_NET.md): `--party on` explicitly, so a LAN party room (a device adding its local
    // players) is accepted whatever the server binary's compiled default is (off in a `live-release` cargo build)
    std::vector<std::string> args = {opt.server_bin, "--mode", "lan", "--port", std::to_string(port), "--idle-exit-secs",
                                     std::to_string(opt.idle_exit_secs), "--pidfile", pf.u8string(), "--party", "on"};
    if (!opt.advertise_ip.empty() && opt.advertise_ip != "127.0.0.1") {
      args.push_back("--advertise-ip");
      args.push_back(opt.advertise_ip);
    }
    if (!opt.hostmig.empty()) {   // [v3 T2] plan finding 2: the app's own value, never the build's default or the env
      for (const char* a : {"--k1", "on", "--hostmig"}) args.push_back(a);
      args.push_back(opt.hostmig);
    }
    // [v3.1 LCAP] ruling 93: the room's creator picks the ceiling up to 150 ms, so this server's own bound is 9 (L_MAX);
    // a room without a pick keeps 83 ms (lcap::room_ceiling), as the 3.0 child's default --l-max 5
    for (const char* a : {"--l-max", "9"}) args.push_back(a);
    // [v3.1 DEFAULTS153] PLAN 8.1 ruling 153: a desktop LAN room lets 7 talk at once (the 3.1 apps decode at most 7; the
    // room's voice cap grows with it, 3584 kbps). [3.6 H-095] no --voice-talkers here any more: 7 is the server program's own
    // default now (hub.rs DEFAULT_VOICE_TALKERS / lansrv kDefaultVoiceTalkers), the one place every host type reads
    // [LANSRV-PAR] LOZ-K1, owner 23 Nov (one feature on every platform): the slow-player mark in a desktop LAN room, as
    // the Switch-hosted room (lansrv inproc_config: slow_mark on) and the live server units (ruling 151); the match
    // summary is the program's default (on)
    for (const char* a : {"--slow-mark", "on"}) args.push_back(a);
    // [3.6 C-LAN-GEC] owner decision P6 (H-094): B15 late fill in a desktop LAN room, as the live server units and the
    // device-hosted room (lansrv inproc_config: late_fill on); margin, staleness cap and rtt k are the program defaults
    for (const char* a : {"--late-fill", "on"}) args.push_back(a);
    // [3.7 Y-LANESIT] LAN-KARAR296 (H-403): ruling 296's settings, as the live server unit and the device-hosted room
    // (lansrv inproc_config): the slow mark's "replaced" rule at 60 / 300 substitutes per window, the late fill's
    // staleness cap 60 sets (1 s)
    for (const char* a : {"--slow-mark-subst", "60,300", "--late-stale", "60"}) args.push_back(a);
    if (opt.host_leave_closes) {   // [3.5 ODA-KAPAT] ruling 210: the room closes when this device's own member leaves
      for (const char* a : {"--host-leave-closes", "on"}) args.push_back(a);
    }
    if (opt.rejoin) {   // [REJOIN-LAN] the match return in this LAN room (docs/v35/REJOIN-LAN.md)
      for (const char* a : {"--rejoin", "on"}) args.push_back(a);
    }
    if (opt.rejoin && opt.takeover) {   // [BOT-1] a newcomer takes a computer seat (docs/v35/BOT-1.md)
      for (const char* a : {"--takeover", "on"}) args.push_back(a);
    }
    if (opt.rejoin) {   // [DURUM-YOLLAR] the round-start state transfer (ruling 288), said explicitly either way
      args.push_back("--seed");
      args.push_back(opt.seed ? "on" : "off");
    }
    if (opt.rejoin && !opt.replay_dir.empty()) {   // [3.7 P-YEREL] the LAN match's server recording (docs/v37/P-YEREL.md)
      for (const char* a : {"--replays", "on", "--replay-dir"}) args.push_back(a);
      args.push_back(opt.replay_dir);
      for (const char* a : {"--replay-max-mb", "512", "--replay-max-files", "100"}) args.push_back(a);
      // [3.7 Y-LANESIT] YUKLENEN-TEKRAR-NOKTA (H-410): the round points beside each file (`<id>.b5p`, as the live unit's
      // `--replay-points on`), so an uploaded LAN match has «Önceki tur» / «Sonraki tur» jumps on the server too. The host
      // sends them only with the state transfer on (--seed on); without it the folder holds no `.b5p`, as before
      for (const char* a : {"--replay-points", "on"}) args.push_back(a);
    }
    if (opt.event_log && !opt.log_dir.empty()) {   // [3.7 X-ARAC, O-025] observation only: nothing sent depends on it
      args.push_back("--event-log");
      args.push_back((log_dir / "lan-events.log").u8string());
      for (const char* a : {"--event-log-max-mb", "1", "--event-log-keep", "2"}) args.push_back(a);
    }
    if (!spawn(args, log_path.u8string(), &why)) {
      if (error) *error = "blt2-server baslatilamadi / could not start: " + why;
      return false;
    }
    const auto t0 = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - t0 < std::chrono::seconds(4)) {
      std::string status;
      if (child_exited(&status)) {
        if (error) *error = "blt2-server hemen kapandi / exited at once (" + status + "); log: " + log_path.u8string();
        forget_child();
        return false;
      }
      if (lobby_answers(port)) {
        if (log) {
          log("[server] blt2-server --mode lan baslatildi (pid " + std::to_string(static_cast<unsigned long>(pid_)) + ", port " +
              std::to_string(port) + ", log " + log_path.u8string() + ")");
        }
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (error) *error = "blt2-server yanit vermiyor / not answering";
    return false;
  }

  // Our own child only; a reused server belongs to an earlier app run (it exits by itself when idle).
  bool running() const override { return const_cast<DesktopRelayChild*>(this)->child_alive(); }

  // "LAN sunucusunu kapat": our child, or the reused server our pidfile names (checked to be a blt2-server).
  void stop() override {
    if (!child_alive() && reused_ && !last_pidfile_.empty()) {
      std::FILE* f = std::fopen(last_pidfile_.c_str(), "rb");
      if (f) {
        char buf[32] = {0};
        const size_t n = std::fread(buf, 1, sizeof buf - 1, f);
        std::fclose(f);
        const unsigned long pid = std::strtoul(std::string(buf, n).c_str(), nullptr, 10);
        if (pid > 0 && pid_is_blt2_server(static_cast<Pid>(pid))) kill_pid(static_cast<Pid>(pid));
      }
    }
    if (child_alive()) {
#if defined(_WIN32)
      TerminateProcess(proc_, 1);
      WaitForSingleObject(proc_, 2000);
#else
      ::kill(pid_, SIGTERM);
      for (int i = 0; i < 40 && !child_exited(nullptr); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
#endif
    }
    forget_child();
    reused_ = false;
  }

  bool spawned() const { return pid_ != 0; }

 private:
  static std::string default_pidfile(int port) {
    std::error_code ec;
    return (fs::temp_directory_path(ec) / ("blt2-server-" + std::to_string(port) + ".pid")).u8string();
  }

#if defined(_WIN32)
  bool spawn(const std::vector<std::string>& args, const std::string& log_path, std::string* why) {
    std::wstring cmd;
    for (const auto& a : args) {
      if (!cmd.empty()) cmd.push_back(L' ');
      cmd += quote_arg(widen(a));
    }
    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof sa;
    sa.lpSecurityDescriptor = nullptr;
    sa.bInheritHandle = TRUE;
    HANDLE logf = CreateFileW(widen(log_path).c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul;
    si.hStdOutput = logf == INVALID_HANDLE_VALUE ? nullptr : logf;
    si.hStdError = logf == INVALID_HANDLE_VALUE ? nullptr : logf;
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof pi);
    // PLAN 8.1 M6 ruling 4: no console window for a console-subsystem child; own process group so a console
    // Ctrl-C of the app never reaches the server
    const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP,
                                   nullptr, nullptr, &si, &pi);
    if (logf != INVALID_HANDLE_VALUE) CloseHandle(logf);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) {
      if (why) *why = net::error_text(static_cast<int>(GetLastError()));
      return false;
    }
    CloseHandle(pi.hThread);
    proc_ = pi.hProcess;
    pid_ = pi.dwProcessId;
    return true;
  }
  bool child_alive() {
    if (!proc_) return false;
    return WaitForSingleObject(proc_, 0) == WAIT_TIMEOUT;
  }
  bool child_exited(std::string* status) {
    if (!proc_) return false;
    if (WaitForSingleObject(proc_, 0) != WAIT_OBJECT_0) return false;
    DWORD code = 0;
    GetExitCodeProcess(proc_, &code);
    if (status) *status = "exit code: " + std::to_string(code);
    return true;
  }
  void forget_child() {
    if (proc_ && !child_alive()) {
      CloseHandle(proc_);
      proc_ = nullptr;
      pid_ = 0;
    }
  }
  HANDLE proc_ = nullptr;
  Pid pid_ = 0;
#else
  bool spawn(const std::vector<std::string>& args, const std::string& log_path, std::string* why) {
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t attr;
    posix_spawn_file_actions_init(&fa);
    posix_spawnattr_init(&attr);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, log_path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    // own process group (Rust: process_group(0)): closing the app or a terminal's Ctrl-C never ends a match
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
    posix_spawnattr_setpgroup(&attr, 0);
    std::vector<char*> argv;
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    pid_t pid = 0;
    const int rc = posix_spawn(&pid, args[0].c_str(), &fa, &attr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&attr);
    if (rc != 0) {
      if (why) *why = net::error_text(rc);
      return false;
    }
    pid_ = pid;
    exited_ = false;
    return true;
  }
  bool child_alive() {
    if (pid_ == 0 || exited_) return false;
    return !child_exited(nullptr);
  }
  bool child_exited(std::string* status) {
    if (pid_ == 0) return false;
    if (exited_) return true;
    int st = 0;
    const pid_t r = waitpid(pid_, &st, WNOHANG);
    if (r == 0) return false;
    exited_ = true;
    if (status) {
      if (r < 0) *status = "waitpid failed";
      else if (WIFEXITED(st)) *status = "exit status: " + std::to_string(WEXITSTATUS(st));
      else if (WIFSIGNALED(st)) *status = "signal: " + std::to_string(WTERMSIG(st));
      else *status = "stopped";
    }
    return true;
  }
  void forget_child() {
    if (pid_ != 0 && (exited_ || child_exited(nullptr))) {
      pid_ = 0;
      exited_ = false;
    }
  }
  Pid pid_ = 0;
  bool exited_ = false;
#endif
  bool reused_ = false;
  std::string last_pidfile_;
};

}  // namespace

std::unique_ptr<RelayChild> make_relay_child() { return std::make_unique<DesktopRelayChild>(); }

#else

std::unique_ptr<RelayChild> make_relay_child() { return std::make_unique<NullRelayChild>(); }

#endif

}  // namespace blt2::app
