// app20/host/desktop/app_log.h -- [3.6 A-019 MAC-OPEN-GUNLUK] the desktop app's own log file.
//
// The Mac (and Windows) app wrote its diagnostics only to stderr. Started from Finder, with `open`, from the Dock or by a
// double click, stderr goes nowhere, so after a device session nothing of the Mac side could be examined. This keeps a copy
// of everything the process writes to stderr in <data folder>/logs/app20.log (the folder the app's "Günlüğü göster"
// button opens; the Switch and the PS4 call the same file <data>/app20.log). It does not change where stderr goes for a
// developer or a test: the original stderr (a terminal, a pipe, a file) still gets every byte, so the gates that read
// stderr see what they saw before. Mechanism: fd 2 is replaced by a pipe; one thread copies the pipe to the file and to
// the saved original. Never touches saves, settings or the live app's folder (the folder is the machine's own data
// folder: "Octoblast TEST" for the TEST channel, "Octoblast" for the live one, BLT2_CONFIG_DIR for tests).
//
// Rotation, size bounded: a start moves the previous app20.log to app20.prev.log (one generation, replacing an older one);
// while running, a file over `max_bytes` is moved to app20.prev.log too and a fresh one is started, so the two files
// together never exceed about 2 x max_bytes. BLT2_APP_LOG=off turns it off; BLT2_APP_LOG_MAX_KB=N sets the bound (tests).
#pragma once

#include <cstdint>
#include <string>

namespace blt2::host {

constexpr uint64_t kAppLogDefaultMaxBytes = 8ull << 20;   // 8 MiB per generation

class AppLog {
 public:
  // Rotate and open <dir>/app20.log, then route stderr through it. Creates `dir`. false (and stderr untouched) when the folder
  // or the file cannot be made, or when already started. `keep_original`: also write to the stderr the process had (always
  // true in the app; false only lets a test prove the file alone).
  static bool start(const std::string& dir, uint64_t max_bytes = kAppLogDefaultMaxBytes, bool keep_original = true);
  // Restore stderr, drain the pipe into the file, join the thread. No-op when not started.
  static void stop();
  static bool running();
  static std::string path();   // the current file ("" when not started)
  // The folder to use for a data-folder pair as the app resolves them (logs/, else the root: a bundle-resident data folder).
  static std::string dir_for(const std::string& logs, const std::string& root);
};

}  // namespace blt2::host
