// app20/tests/session_host/main_cli_only.cpp -- the main() of `blt2` until the desktop host (track A2,
// host/desktop/main_desktop.cpp) is in the tree (cmake/blt2_app.cmake picks it automatically then).
//
// CLI mode only: `blt2 [--cli] <blt2_runner command line>` behaves exactly like blt2_runner (U3_PLAN 3, CLI mode).
// Without a runner flag there is no UI to show yet: print what the binary can do and exit 2.
#include "session/session_api.h"

#include <cstdio>

int main(int argc, char** argv) {
  if (blt2::session::is_cli_invocation(argc, argv)) return blt2::session::cli_main(argc, argv);
  std::fprintf(stderr,
               "blt2 (app20, A1 build): the UI host (host/desktop) is not in this build yet.\n"
               "CLI mode: blt2 [--cli] --rom ROM [blt2_runner flags]   |   blt2 --print-identity [--engine E]\n");
  return 2;
}
