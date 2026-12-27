// app20/host/switch/voice_nx.cpp -- see voice_nx.h. Switch only (libnx).
#include "voice_nx.h"

#include <switch.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

#include "audin_client.h"

namespace blt2::switch_host::voice_nx {

namespace {

// ── the static audio pool (plan 4.5, review finding R3) ──────────────────────────────────────────────────────────────
// Every buffer an audio service may write to or read from: 0x1000-aligned, allocated with the program, never freed or used
// for anything else. A buffer's tag is its descriptor's address (libnx's convention), so the descriptors are static too.
alignas(0x1000) uint8_t g_cap_mem[voice_cap::kSlots][voice_cap::kSlotBytes];
AudioInBuffer g_cap_desc[voice_cap::kSlots];
alignas(0x1000) uint8_t g_out_mem[voice_out::kSlots][voice_out::kSlotBytes];
AudioOutBuffer g_out_desc[voice_out::kSlots];

uint64_t tick_us() { return armTicksToNs(armGetSystemTick()) / 1000u; }

bool timed_out(Result rc) { return R_VALUE(rc) == KERNELRESULT(TimedOut); }

// ── audin:u through our own client (audin_client.c), the capture owner thread only ──────────────────────────────────
class NxAudin final : public voice_cap::AudinApi {
 public:
  NxAudin() { ueventCreate(&wish_, true); }
  ~NxAudin() override {
    if (dev_.open) swvAudinClose(&dev_);
    if (mgr_.ok) swvAudinMgrClose(&mgr_);
  }
  uint32_t mgr_open() override {
    if (mgr_.ok) return 0;
    return swvAudinMgrOpen(&mgr_);
  }
  void mgr_close() override { swvAudinMgrClose(&mgr_); }
  uint32_t list(bool filtered, std::vector<std::string>* names) override {
    static char buf[8 * SWV_AUDIN_NAME_LEN];   // static: never on the owner's stack
    u32 n = 0;
    const Result rc = swvAudinList(&mgr_, filtered, buf, 8, &n);
    if (R_FAILED(rc)) return rc;
    names->clear();
    for (u32 i = 0; i < n; ++i) names->emplace_back(buf + size_t(i) * SWV_AUDIN_NAME_LEN);
    return 0;
  }
  uint32_t open(const std::string& name, uint32_t rate, uint32_t channels, voice_cap::DevInfo* out) override {
    if (dev_.open) swvAudinClose(&dev_);
    const Result rc = swvAudinOpen(&mgr_, name.c_str(), rate, channels, &dev_);
    if (R_FAILED(rc)) return rc;
    out->name = dev_.name;
    out->rate = dev_.rate;
    out->channels = dev_.channels;
    out->pcm_format = dev_.pcm_format;
    return 0;
  }
  uint32_t start() override { return swvAudinStart(&dev_); }
  uint32_t stop() override { return swvAudinStop(&dev_); }
  uint32_t append(int slot, size_t data_bytes) override {
    AudioInBuffer& b = g_cap_desc[slot];
    std::memset(&b, 0, sizeof b);
    b.buffer = g_cap_mem[slot];
    b.buffer_size = voice_cap::kSlotBytes;
    b.data_size = data_bytes;
    b.data_offset = 0;
    return swvAudinAppend(&dev_, &b);
  }
  uint32_t released(int* slots, size_t* bytes, int max, int* n) override {
    AudioInBuffer* rel[voice_cap::kSlots] = {};
    u32 cnt = 0;
    const Result rc = swvAudinReleased(&dev_, rel, u32(std::min(max, voice_cap::kSlots)), &cnt);
    if (R_FAILED(rc)) return rc;
    int k = 0;
    for (u32 i = 0; i < cnt; ++i) {
      int s = -1;
      for (int j = 0; j < voice_cap::kSlots; ++j) {
        if (rel[i] == &g_cap_desc[j]) s = j;
      }
      slots[k] = s;   // -1: not one of ours (the owner never touches it)
      bytes[k] = s >= 0 ? size_t(g_cap_desc[s].data_size) : 0;
      ++k;
    }
    *n = k;
    return 0;
  }
  void close() override { swvAudinClose(&dev_); }
  const uint8_t* slot_data(int slot) const override { return g_cap_mem[slot]; }
  void wait(uint64_t timeout_us) override {
    s32 idx = -1;
    if (dev_.open && dev_.ev_ok) {
      waitMulti(&idx, timeout_us * 1000u, waiterForEvent(&dev_.ev), waiterForUEvent(&wish_));
    } else {
      waitSingle(waiterForUEvent(&wish_), timeout_us * 1000u);
    }
  }
  void wake() override { ueventSignal(&wish_); }
  uint64_t now_us() const override { return tick_us(); }

 private:
  SwvAudinMgr mgr_{};
  SwvAudinDev dev_{};
  UEvent wish_{};
};

// ── audout, the room output owner thread only ─────────────────────────────────────────────────────────────────────────
class NxAudout final : public voice_out::AudoutApi {
 public:
  NxAudout() { ueventCreate(&wish_, true); }
  ~NxAudout() override {
    if (init_) audoutExit();
  }
  uint32_t init(uint32_t* rate, uint32_t* channels) override {
    const Result rc = audoutInitialize();
    if (R_FAILED(rc)) return rc;
    init_ = true;
    *rate = audoutGetSampleRate();
    *channels = audoutGetChannelCount();
    return 0;
  }
  uint32_t start() override { return audoutStartAudioOut(); }
  uint32_t append(int slot, size_t data_bytes) override {
    AudioOutBuffer& b = g_out_desc[slot];
    std::memset(&b, 0, sizeof b);
    b.buffer = g_out_mem[slot];
    b.buffer_size = voice_out::kSlotBytes;
    b.data_size = data_bytes;
    b.data_offset = 0;
    return audoutAppendAudioOutBuffer(&b);
  }
  uint32_t wait_released(int* slots, int max, int* n, uint64_t timeout_us) override {
    *n = 0;
    AudioOutBuffer* rel = nullptr;
    u32 cnt = 0;
    Result rc = audoutWaitPlayFinish(&rel, &cnt, timeout_us * 1000u);
    if (timed_out(rc)) return 0;
    if (R_FAILED(rc)) return rc;
    for (int guard = 0; guard < voice_out::kSlots && rel && cnt > 0 && *n < max; ++guard) {
      int s = -1;
      for (int j = 0; j < voice_out::kSlots; ++j) {
        if (rel == &g_out_desc[j]) s = j;
      }
      slots[(*n)++] = s;
      rel = nullptr;
      cnt = 0;
      rc = audoutGetReleasedAudioOutBuffer(&rel, &cnt);
      if (R_FAILED(rc)) break;
    }
    return 0;
  }
  uint32_t stop() override { return audoutStopAudioOut(); }
  void exit() override {
    if (init_) audoutExit();
    init_ = false;
  }
  int16_t* slot_mem(int slot) override { return reinterpret_cast<int16_t*>(g_out_mem[slot]); }
  void wait_wish(uint64_t timeout_us) override { waitSingle(waiterForUEvent(&wish_), timeout_us * 1000u); }
  void wake() override { ueventSignal(&wish_); }
  uint64_t now_us() const override { return tick_us(); }

 private:
  bool init_ = false;
  UEvent wish_{};
};

// ── threads ───────────────────────────────────────────────────────────────────────────────────────────────────────────
class NxThread final : public voice::ThreadHandle {
 public:
  explicit NxThread(std::function<void()> body) : body_(std::move(body)) {}
  ~NxThread() override { join(); }
  bool start(const char* name, size_t stack, int prio) {
    struct Try {
      int prio, core;
    };
    const Try tries[] = {{prio, kVoiceCore}, {kFallbackPrio, kVoiceCore}, {kFallbackPrio, -2}};
    Result rc = 0;
    for (const Try& t : tries) {
      rc = threadCreate(&t_, &NxThread::entry, this, nullptr, stack, t.prio, t.core);
      if (R_SUCCEEDED(rc)) {
        rc = threadStart(&t_);
        if (R_SUCCEEDED(rc)) {
          started_ = true;
          std::fprintf(stderr, "[blt2][switch][voice] thread %s: stack %zu KB, asked prio 0x%X core %d\n", name, stack / 1024,
                       unsigned(t.prio), t.core);
          return true;
        }
        threadClose(&t_);
      }
      std::fprintf(stderr, "[blt2][switch][voice] thread %s: prio 0x%X core %d refused rc=0x%X\n", name, unsigned(t.prio), t.core,
                   unsigned(rc));
    }
    return false;
  }
  void join() override {
    if (!started_) return;
    threadWaitForExit(&t_);
    threadClose(&t_);
    started_ = false;
  }

 private:
  static void entry(void* arg) { static_cast<NxThread*>(arg)->body_(); }
  Thread t_{};
  std::function<void()> body_;
  bool started_ = false;
};

}  // namespace

std::unique_ptr<voice_cap::AudinApi> make_audin() { return std::make_unique<NxAudin>(); }
std::unique_ptr<voice_out::AudoutApi> make_audout() { return std::make_unique<NxAudout>(); }

std::unique_ptr<voice::ThreadHandle> spawn(const char* name, std::function<void()> body, size_t stack, int prio) {
  auto t = std::make_unique<NxThread>(std::move(body));
  if (!t->start(name, stack, prio)) return nullptr;
  return t;
}

void on_thread_start(const char* name) {
  s32 prio = -1;
  svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
  std::fprintf(stderr, "[blt2][switch][voice] %s runs on core %u at prio 0x%X\n", name, unsigned(svcGetCurrentProcessorNumber()),
               unsigned(prio));
}

void log_process_limits() {
  u64 cores = 0, prios = 0;
  const Result rc1 = svcGetInfo(&cores, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0);
  const Result rc2 = svcGetInfo(&prios, InfoType_PriorityMask, CUR_PROCESS_HANDLE, 0);
  std::fprintf(stderr, "[blt2][switch][voice] process core mask 0x%llX (rc 0x%X), priority mask 0x%016llX (rc 0x%X)\n",
               (unsigned long long)cores, unsigned(rc1), (unsigned long long)prios, unsigned(rc2));
}

}  // namespace blt2::switch_host::voice_nx
