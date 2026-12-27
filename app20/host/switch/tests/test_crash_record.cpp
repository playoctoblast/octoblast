// app20/host/switch/tests/test_crash_record.cpp -- G06 fix F4: the one-line crash record (crash_exit.cpp) on the host.
#include "crash_exit.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#define CHECK(cond, msg)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg);     \
      std::exit(1);                                                            \
    }                                                                          \
  } while (0)

using blt2::switch_host::crash::Record;
using blt2::switch_host::crash::format_record;

int main() {
  char buf[1024];
  {
    Record r;
    r.kind = "cpu_exception";
    r.thread_id = 0x4d;
    r.main_thread = true;
    r.session_live = true;
    r.has_regs = true;
    r.error_desc = 0x101;
    r.base = 0x3c83653000ull;
    r.pc = 0x3c83653000ull + 0x6a7338;
    r.lr = 0x10;   // below base: no elf offset
    r.sp = 0x7ff000;
    r.far = 0x23becee798ull;
    const size_t n = format_record(buf, sizeof buf, r);
    const std::string s(buf);
    std::printf("%s", buf);
    CHECK(n == s.size() && !s.empty() && s.back() == '\n', "one NUL-terminated line");
    CHECK(s.find("cpu_exception thread=0x4d (main) session_live=1") != std::string::npos, "head");
    CHECK(s.find("error_desc=0x101 pc=0x3c83cfa338 (elf+0x6a7338) lr=0x10 sp=0x7ff000 far=0x23becee798") !=
              std::string::npos, "registers with the ELF offset");
    CHECK(s.find(" rc=") == std::string::npos, "no rc for an exception");
  }
  {
    Record r;
    r.kind = "exit";
    r.rc = -3;
    r.caller = 0x1000 + 0x42;
    r.base = 0x1000;
    r.detail = "line1\nline2\x01";
    format_record(buf, sizeof buf, r);
    const std::string s(buf);
    std::printf("%s", buf);
    CHECK(s.find("exit thread=0x0 (worker) session_live=0 rc=-3 caller=0x1042 (elf+0x42)") != std::string::npos, "exit");
    CHECK(s.find("detail='line1?line2?'") != std::string::npos, "detail kept on one line");
    CHECK(s.find('\n') == s.size() - 1, "exactly one newline");
  }
  {  // truncation: never past cap, always terminated
    Record r;
    r.kind = "terminate";
    r.detail = "a very long what() that will not fit into the small buffer at all";
    char small[24];
    std::memset(small, 'X', sizeof small);
    const size_t n = format_record(small, sizeof small, r);
    CHECK(n == sizeof small - 1 && small[sizeof small - 1] == '\0', "truncated and terminated");
    CHECK(format_record(small, 0, r) == 0, "cap 0 writes nothing");
    char one[1] = {'X'};
    CHECK(format_record(one, 1, r) == 0 && one[0] == '\0', "cap 1 = empty string");
  }
  {
    blt2::switch_host::crash::set_session_live(true);
    CHECK(blt2::switch_host::crash::session_live(), "session flag on");
    blt2::switch_host::crash::set_session_live(false);
    CHECK(!blt2::switch_host::crash::session_live(), "session flag off");
  }
  {  // [V3-SWFILTER] the banner names the program and the channel; the build identity and the module base are in the line
#if defined(BLT2_V3_SETUP) && BLT2_V3_SETUP && defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
    const char* want = "=== Octoblast 3.7 Switch crash: abort ";
#elif defined(BLT2_V3_SETUP) && BLT2_V3_SETUP
    const char* want = "=== Octoblast 3.7 Switch TEST crash: abort ";
#else
    const char* want = "=== BLT2 2.2 Switch crash: abort ";
#endif
    Record r;
    r.kind = "abort";
    r.main_thread = true;
    r.thread_id = 0x1acb;
    r.base = 0x4ee2dbc000ull;          // crash #1 of 4 Nov with its real load address
    r.caller = 0x4ee2dc8ba4ull;
    r.build = "b445d25d88f20a922cfc34832b8da3387f4955e476d9d2e9169e55b69cdb1ff6";
    format_record(buf, sizeof buf, r);
    const std::string s(buf);
    std::printf("%s", buf);
    CHECK(s.rfind(want, 0) == 0, "banner of this channel");
    CHECK(std::string(blt2::switch_host::crash::banner()) + "abort " == want, "banner() is the line's start");
    CHECK(s.find("caller=0x4ee2dc8ba4 (elf+0xcba4)") != std::string::npos, "the caller as an ELF offset");
    CHECK(s.find(" base=0x4ee2dbc000 build=b445d25d88f20a92\n") != std::string::npos, "base, then 16 digits of the build");
    r.build = nullptr;
    format_record(buf, sizeof buf, r);
    CHECK(std::string(buf).find(" build=") == std::string::npos, "no build field without install(build)");
  }
  std::printf("test_crash_record: all checks passed.\n");
  return 0;
}
