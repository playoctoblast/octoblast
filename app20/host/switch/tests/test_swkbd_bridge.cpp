// app20/host/switch/tests/test_swkbd_bridge.cpp -- headless Dear ImGui test for swkbd_bridge and clock_hold.
#include "clock_hold.h"
#include "swkbd_bridge.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "imgui.h"
#include "imgui_internal.h"

namespace {

#define CHECK(cond, msg, ...)                                                    \
  do {                                                                           \
    if (!(cond)) {                                                               \
      std::fprintf(stderr, "FAIL [%s:%d]: " msg "\n", __FILE__, __LINE__,        \
                   ##__VA_ARGS__);                                               \
      std::exit(1);                                                              \
    }                                                                            \
  } while (0)

struct HeadlessImGui {
  ImGuiContext* ctx = nullptr;

  HeadlessImGui() {
    IMGUI_CHECKVERSION();
    ctx = ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1280.0f, 720.0f);
    io.DeltaTime = 1.0f / 60.0f;
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;

    unsigned char* pixels = nullptr;
    int w = 0, h = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
    io.Fonts->SetTexID((ImTextureID)(intptr_t)1);
  }

  ~HeadlessImGui() {
    if (ctx) {
      ImGui::DestroyContext(ctx);
    }
  }
};

struct FrameResult {
  bool returned_true = false;
  ImGuiID active_id = 0;
};

FrameResult run_one_frame(char* buf, size_t buf_size, bool activate_via_focus,
                          ImGuiInputTextFlags flags = 0,
                          ImVec2* out_item_center = nullptr) {
  ImGuiIO& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(1280.0f, 720.0f);
  io.DeltaTime = 1.0f / 60.0f;

  ImGui::NewFrame();
  ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
  ImGui::SetNextWindowSize(ImVec2(1280.0f, 720.0f));
  ImGui::Begin("test_win", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings);

  if (activate_via_focus) {
    ImGui::SetKeyboardFocusHere();
  }
  const bool ret = ImGui::InputText("##field", buf, buf_size, flags);
  if (out_item_center) {
    ImVec2 mn = ImGui::GetItemRectMin();
    ImVec2 mx = ImGui::GetItemRectMax();
    *out_item_center = ImVec2((mn.x + mx.x) * 0.5f, (mn.y + mx.y) * 0.5f);
  }

  ImGui::End();
  ImGui::Render();

  FrameResult res;
  res.returned_true = ret;
  res.active_id = ImGui::GetActiveID();
  return res;
}

FrameResult activate_field(char* buf, size_t buf_size,
                           ImGuiInputTextFlags flags = 0) {
  run_one_frame(buf, buf_size, /*activate_via_focus=*/true, flags);
  return run_one_frame(buf, buf_size, /*activate_via_focus=*/false, flags);
}

void test_case_1_and_2_ok_then_cancel() {
  HeadlessImGui gui;
  ImGuiIO& io = ImGui::GetIO();

  char buf[64] = {};
  std::snprintf(buf, sizeof(buf), "Ayse");

  FrameResult f0 = activate_field(buf, sizeof(buf));
  CHECK(f0.active_id != 0, "expected InputText to be active after activation frame");
  CHECK(ImGui::GetInputTextState(f0.active_id) != nullptr,
        "expected GetInputTextState to be non-null");

  blt2::sw_probe::swkbd_feed_ok(io, "Çağrı Öz");

  int true_count = 0;
  for (int i = 0; i < 6; ++i) {
    FrameResult fr = run_one_frame(buf, sizeof(buf), /*activate_via_focus=*/false);
    if (fr.returned_true) ++true_count;
  }

  CHECK(std::strcmp(buf, "Çağrı Öz") == 0,
        "case 1: expected buf == 'Çağrı Öz', got '%s'", buf);
  CHECK(true_count == 1,
        "case 1: expected InputText to return true once, got %d", true_count);
  CHECK(ImGui::GetActiveID() == 0,
        "case 1: expected GetActiveID() == 0, got 0x%08X", ImGui::GetActiveID());

  FrameResult f_act2 = activate_field(buf, sizeof(buf));
  CHECK(f_act2.active_id != 0, "case 2: expected InputText to be active");

  blt2::sw_probe::swkbd_feed_cancel(io);

  int cancel_true_count = 0;
  for (int i = 0; i < 4; ++i) {
    FrameResult fr = run_one_frame(buf, sizeof(buf), /*activate_via_focus=*/false);
    if (fr.returned_true) ++cancel_true_count;
  }

  CHECK(std::strcmp(buf, "Çağrı Öz") == 0,
        "case 2: expected buf unchanged ('Çağrı Öz'), got '%s'", buf);
  CHECK(cancel_true_count == 0,
        "case 2: expected InputText not to return true on cancel, got %d",
        cancel_true_count);
  CHECK(ImGui::GetActiveID() == 0,
        "case 2: expected GetActiveID() == 0 after cancel, got 0x%08X",
        ImGui::GetActiveID());
}

void test_case_3_chat_200_bytes() {
  HeadlessImGui gui;
  ImGuiIO& io = ImGui::GetIO();

  char buf[256] = {};
  std::string line_200;
  line_200.reserve(200);
  const char* pattern = "MerhabaSwitch1234567";  // 20 bytes
  for (int i = 0; i < 10; ++i) {
    line_200.append(pattern);
  }
  CHECK(line_200.size() == 200, "expected 200-byte test string");

  FrameResult f0 = activate_field(buf, sizeof(buf));
  CHECK(f0.active_id != 0, "case 3: expected InputText active");

  blt2::sw_probe::swkbd_feed_ok(io, line_200.c_str());

  int true_count = 0;
  for (int i = 0; i < 6; ++i) {
    FrameResult fr = run_one_frame(buf, sizeof(buf), /*activate_via_focus=*/false);
    if (fr.returned_true) ++true_count;
  }

  CHECK(std::strcmp(buf, line_200.c_str()) == 0,
        "case 3: expected 200-byte chat line to commit cleanly (len=%zu)",
        std::strlen(buf));
  CHECK(true_count == 1,
        "case 3: expected InputText to return true once, got %d", true_count);
  CHECK(ImGui::GetActiveID() == 0,
        "case 3: expected GetActiveID() == 0, got 0x%08X", ImGui::GetActiveID());
}

// [v3.1 CILA2-SW] W1-G04-255: the keyboards take the field's own limit (ui::text_field_max_chars) and the text that comes
// back is cut by UTF-8 characters: a two-byte Turkish letter counts as one, a cut never lands inside a character.
void test_field_limit_and_utf8_clip() {
  using namespace blt2::sw_probe;
  CHECK(swkbd_field_max_len(10, 256) == 10, "field max: name 10");
  CHECK(swkbd_field_max_len(120, 256) == 120, "field max: chat 120");
  CHECK(swkbd_field_max_len(32, 256) == 32, "field max: room name 32");
  CHECK(swkbd_field_max_len(5, 256) == 5, "field max: lobby port 5");
  CHECK(swkbd_field_max_len(0, 256) == 255, "field max: unknown -> BufCapacity fallback (255)");
  CHECK(swkbd_field_max_len(-1, 64) == 63, "field max: negative = unknown -> fallback");
  CHECK(swkbd_field_max_len(300, 256) == 255, "field max: never above the buffer clamp");
  CHECK(swkbd_field_max_len(600, 1024) == 500, "field max: never above libnx's 500");

  CHECK(swkbd_utf8_chars(nullptr) == 0, "utf8 chars: nullptr");
  CHECK(swkbd_utf8_chars("") == 0, "utf8 chars: empty");
  CHECK(swkbd_utf8_chars("Ayse") == 4, "utf8 chars: ASCII");
  CHECK(swkbd_utf8_chars("Çağrı Öz") == 8, "utf8 chars: 'Çağrı Öz' is 8 characters (11 bytes)");
  CHECK(swkbd_utf8_chars("ĞÜŞİÖÇğüşıöç") == 12, "utf8 chars: the 12 Turkish letters (24 bytes)");
  CHECK(swkbd_utf8_chars("a€😀") == 3, "utf8 chars: 3- and 4-byte characters count once");

  CHECK(swkbd_clip_utf8(nullptr, 10).empty(), "clip: nullptr");
  CHECK(swkbd_clip_utf8("Ayse", 0) == "Ayse", "clip: 0 = no limit");
  CHECK(swkbd_clip_utf8("Ayse", 10) == "Ayse", "clip: short text unchanged");
  const std::string name11 = "ŞüleÇağrıÖz";   // 11 characters, 17 bytes
  CHECK(swkbd_utf8_chars(name11.c_str()) == 11, "clip: test name has 11 characters");
  const std::string name10 = swkbd_clip_utf8(name11.c_str(), 10);
  CHECK(name10 == "ŞüleÇağrıÖ", "clip: name cut to 10 characters, got '%s'", name10.c_str());
  CHECK(swkbd_utf8_chars(name10.c_str()) == 10 && name10.size() == 16, "clip: 10 characters, 16 bytes (got %zu)",
        name10.size());
  std::string g11;
  for (int i = 0; i < 11; ++i) g11 += "ğ";
  const std::string g10 = swkbd_clip_utf8(g11.c_str(), 10);
  CHECK(g10.size() == 20 && swkbd_utf8_chars(g10.c_str()) == 10, "clip: 11 x 'ğ' -> 10 x 'ğ' (20 bytes), got %zu bytes",
        g10.size());
  std::string chat;
  for (int i = 0; i < 125; ++i) chat += "ş";   // 250 bytes
  const std::string chat120 = swkbd_clip_utf8(chat.c_str(), 120);
  CHECK(chat120.size() == 240 && swkbd_utf8_chars(chat120.c_str()) == 120, "clip: chat 125 x 'ş' -> 120 (240 bytes)");
  CHECK(swkbd_clip_utf8("a€😀b", 3) == "a€😀", "clip: multi-byte characters stay whole");

  // the clipped text through the bridge into a field: the field holds exactly the limit, whole characters
  HeadlessImGui gui;
  ImGuiIO& io = ImGui::GetIO();
  char buf[256] = {};
  FrameResult f0 = activate_field(buf, sizeof(buf));
  CHECK(f0.active_id != 0, "clip feed: expected InputText active");
  swkbd_feed_ok(io, chat120.c_str());
  for (int i = 0; i < 6; ++i) run_one_frame(buf, sizeof(buf), /*activate_via_focus=*/false);
  CHECK(std::strcmp(buf, chat120.c_str()) == 0 && swkbd_utf8_chars(buf) == 120,
        "clip feed: expected the 120-character chat line, got %d characters", swkbd_utf8_chars(buf));
}

void test_enter_returns_true_and_click_activation() {
  HeadlessImGui gui;
  ImGuiIO& io = ImGui::GetIO();

  io.ConfigMacOSXBehaviors = false;
  char buf[64] = {};
  std::snprintf(buf, sizeof(buf), "Ayse");

  ImVec2 center{};
  run_one_frame(buf, sizeof(buf), /*activate_via_focus=*/false,
                ImGuiInputTextFlags_EnterReturnsTrue, &center);

  io.AddMousePosEvent(center.x, center.y);
  io.AddMouseButtonEvent(0, true);
  FrameResult f_click =
      run_one_frame(buf, sizeof(buf), /*activate_via_focus=*/false,
                    ImGuiInputTextFlags_EnterReturnsTrue);
  CHECK(f_click.active_id != 0, "expected click to activate InputText");
  io.MouseDown[0] = false;
  blt2::sw_probe::swkbd_feed_ok(io, "Çağrı Öz");

  int true_count = 0;
  for (int i = 0; i < 6; ++i) {
    FrameResult fr =
        run_one_frame(buf, sizeof(buf), /*activate_via_focus=*/false,
                      ImGuiInputTextFlags_EnterReturnsTrue);
    if (fr.returned_true) ++true_count;
  }

  CHECK(std::strcmp(buf, "Çağrı Öz") == 0,
        "click+EnterReturnsTrue: expected 'Çağrı Öz', got '%s'", buf);
  CHECK(true_count == 1,
        "click+EnterReturnsTrue: expected true once, got %d", true_count);
  CHECK(ImGui::GetActiveID() == 0,
        "click+EnterReturnsTrue: expected GetActiveID() == 0");

  CHECK(blt2::sw_probe::swkbd_clamp_max_len(1) == 1, "clamp_max_len(1)");
  CHECK(blt2::sw_probe::swkbd_clamp_max_len(256) == 255, "clamp_max_len(256)");
  CHECK(blt2::sw_probe::swkbd_clamp_max_len(1024) == 500, "clamp_max_len(1024)");
  CHECK(!blt2::sw_probe::swkbd_wants_numpad(0), "wants_numpad(0)");
  CHECK(blt2::sw_probe::swkbd_wants_numpad(ImGuiInputTextFlags_CharsDecimal),
        "wants_numpad(CharsDecimal)");
}

void test_clock_hold_policy() {
  using namespace blt2::switch_host;
  CHECK(choose_restore_hz(0u) == kFallbackRestoreHz, "fallback restore hz when read==0");
  CHECK(choose_restore_hz(0u) == 1020000000u, "fallback restore hz is 1020 MHz");
  CHECK(choose_restore_hz(1020000000u) == 1020000000u, "restore 1020 MHz");
  CHECK(choose_restore_hz(1224000000u) == 1224000000u, "restore 1224 MHz");

  // should_reapply_clock(current, target, low_power_sustained, since_last_ms)
  CHECK(!should_reapply_clock(kTargetPlayHz, kTargetPlayHz, false, 250u),
        "no reapply when already at target");
  CHECK(!should_reapply_clock(1749300000u, kTargetPlayHz, false, 250u),
        "no reapply at 98%% of target");
  CHECK(should_reapply_clock(1020000000u, kTargetPlayHz, false, 250u),
        "reapply when dropped to 1020 MHz");
  // G06 fix F1: only a SUSTAINED low battery voltage pauses the re-apply (enough_power is not an input any more)
  CHECK(!should_reapply_clock(1020000000u, kTargetPlayHz, true, 250u),
        "no reapply while low power is sustained");
  CHECK(!should_reapply_clock(1020000000u, kTargetPlayHz, false, 100u),
        "cooldown guard (<200 ms)");

  CHECK(!is_low_power_sample(BatteryVoltage::Normal), "normal voltage is not low power");
  CHECK(!is_low_power_sample(BatteryVoltage::Unknown), "an unread voltage is not low power");
  CHECK(is_low_power_sample(BatteryVoltage::NoPerformanceBoost), "no-boost voltage is low power");
  CHECK(is_low_power_sample(BatteryVoltage::NeedsSleep), "needs-sleep voltage is low power");
  CHECK(is_low_power_sample(BatteryVoltage::NeedsShutdown), "needs-shutdown voltage is low power");
  {
    uint32_t run = 0;
    for (uint32_t i = 1; i < kLowPowerSustainSamples; ++i) {
      run = next_low_power_run(run, true);
      CHECK(!low_power_sustained(run), "not sustained after %u low samples", i);
    }
    run = next_low_power_run(run, true);
    CHECK(low_power_sustained(run), "sustained after %u low samples", kLowPowerSustainSamples);
    run = next_low_power_run(run, false);
    CHECK(run == 0u && !low_power_sustained(run), "one normal sample resets the run");
    CHECK(next_low_power_run(0xFFFFu, true) == 0xFFFFu, "the run saturates");
  }

  auto& ch = ClockHold::instance();
  ch.init();
  CHECK(!ch.is_holding(), "not holding after init");
  // G06 fix F1: handheld on battery (E10 r06: enough_power=0, voltage normal) still gets the initial 1785 MHz set
  testing::set_host_power(/*enough_power=*/false, BatteryVoltage::Normal);
  const uint32_t sets_before = testing::host_set_calls();
  ch.start(kTargetPlayHz);
  CHECK(ch.is_holding(), "holding after start");
  CHECK(testing::host_set_calls() == sets_before + 1u, "initial set happens with enough_power=0");
  CHECK(testing::host_last_set_hz() == kTargetPlayHz, "initial set targets 1785 MHz");
  CHECK(ch.target_hz() == kTargetPlayHz, "target_hz == 1785 MHz");
  CHECK(ch.restore_hz() == kFallbackRestoreHz, "restore_hz == 1020 MHz on host");
  ch.stop();
  CHECK(!ch.is_holding(), "not holding after stop");
  CHECK(testing::host_last_set_hz() == kFallbackRestoreHz, "stop restores the start clock");
  // even a low battery voltage does not skip the initial set (only the periodic re-apply pauses)
  testing::set_host_power(false, BatteryVoltage::NoPerformanceBoost);
  const uint32_t sets_before2 = testing::host_set_calls();
  ch.start(kTargetPlayHz);
  CHECK(testing::host_set_calls() == sets_before2 + 1u && testing::host_last_set_hz() == kTargetPlayHz,
        "initial set happens at a low battery voltage too");
  ch.stop();
  testing::set_host_power(true, BatteryVoltage::Normal);
  CHECK(std::strcmp(battery_voltage_name(BatteryVoltage::NoPerformanceBoost), "no_boost") == 0, "voltage names");
  ch.shutdown();
}

}  // namespace

int main() {
  test_case_1_and_2_ok_then_cancel();
  test_case_3_chat_200_bytes();
  test_field_limit_and_utf8_clip();
  test_enter_returns_true_and_click_activation();
  test_clock_hold_policy();
  std::printf("test_swkbd_bridge: all checks passed.\n");
  return 0;
}
