// ps4/src/ps4_ime.h -- [3.5 PS4-KLAVYE] the PS4 system keyboard (libSceImeDialog) on the app's text fields (docs/v35/PS4-KLAVYE.md).
//
// The shape of the Switch host's keyboards (app20/host/switch/main_switch.cpp detect_swkbd_activation / kbd_tick, swkbd_bridge.*):
//   * a text field (ui::text_field, an ImGui InputText) that becomes ACTIVE right after a pad press opens the system keyboard for the
//     user of that pad, with the field's text and the field's own limit (ui::text_field_max_chars); an activation that no press caused
//     is let go (ClearActiveID), so no screen opens a keyboard by itself;
//   * the dialog is NOT modal for our loop: it is polled once per frame (sceImeDialogGetStatus) on the main thread before ImGui's
//     frame, so the main loop, the lobby threads and the session keep running while it is open (the Switch's inline keyboard, not its
//     blocking swkbdShow);
//   * the result goes into the field through the Switch's own ImGui bridge (sw_probe::swkbd_feed_result: select all, the text, Enter;
//     Escape on cancel), cut to the field's limit by UTF-8 characters (sw_probe::swkbd_clip_utf8), so every rule after the field
//     (player 1's name: 10 characters, trim; the guests' names; the servers' cleaning) is the same code as on every other platform;
//   * never in a match (no field is drawn there); a session that starts while it is open aborts it (a room's match starting under a
//     joiner who types in the chat).
// Portable C++ and ImGui only (no SDL, no Orbis header): the console's five calls come in as ImeDialogApi (main_ps4.cpp takes them from
// the loaded libSceImeDialog with sceKernelDlsym); the host test (ps4/tests/ime_test.cpp) gives fakes.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

struct ImGuiIO;

namespace blt2::ps4ime {

// SceImeDialogParam as libSceImeDialog reads it (the toolchain's orbis/_types/ime_dialog.h OrbisImeDialogSetting, field for field).
// One correction: the PS4's text type is 16 bits (UTF-16), while this toolchain's target (x86_64-pc-freebsd12) has a 32-bit wchar_t,
// so the three text pointers are char16_t here (main_ps4.cpp checks size and offsets against the toolchain's struct).
struct ImeDialogParam {
    int32_t user_id;
    int32_t type;                    // 0 default, 4 number
    uint64_t supported_languages;    // 0 = the system's
    int32_t enter_label;             // 0 default
    int32_t input_method;            // 0 default
    void* filter;                    // none
    uint32_t option;                 // 0
    uint32_t max_text_length;        // UTF-16 units, 1..2048
    char16_t* input_text_buffer;     // in: the field's text; out: the typed text (max_text_length + 1 units, 0-terminated)
    float posx, posy;                // 1920x1080 coordinates
    int32_t horizontal_alignment;    // 1 centre
    int32_t vertical_alignment;      // 1 centre
    const char16_t* placeholder;     // none
    const char16_t* title;           // none
    int8_t reserved[16];
};
static_assert(sizeof(ImeDialogParam) == 96, "SceImeDialogParam is 96 bytes");
static_assert(offsetof(ImeDialogParam, input_text_buffer) == 40 && offsetof(ImeDialogParam, title) == 72, "SceImeDialogParam layout");

struct ImeDialogResult {
    int32_t end_status;   // 0 OK, 1 cancelled by the user, 2 aborted
    int8_t reserved[12];
};
static_assert(sizeof(ImeDialogResult) == 16, "SceImeDialogResult is 16 bytes");

// the five calls of libSceImeDialog (all null = no system keyboard)
struct ImeDialogApi {
    int32_t (*init)(const ImeDialogParam*, void* extended) = nullptr;
    int32_t (*status)() = nullptr;   // 0 none, 1 running, 2 finished
    int32_t (*result)(ImeDialogResult*) = nullptr;
    int32_t (*term)() = nullptr;
    int32_t (*abort)() = nullptr;
    bool ok() const { return init && status && result && term && abort; }
};

constexpr int32_t kStatusNone = 0, kStatusRunning = 1, kStatusFinished = 2;
constexpr int32_t kEndOk = 0, kEndCancel = 1, kEndAbort = 2;
constexpr int kMaxUnits = 512;      // our longest field (no limit = the Switch's 500 characters, swkbd_clamp_max_len)
constexpr int kPressFrames = 6;     // an activation at most this many frames after a pad press is the user's (the Switch: 2)

// UTF-8 -> UTF-16: invalid bytes are dropped; at most `max_units` units (never half a surrogate pair)
std::u16string utf8_to_utf16(const std::string& s, size_t max_units);
// UTF-16 -> UTF-8 up to the first 0 or `n` units; unpaired surrogates and control characters (U+0000..U+001F, U+007F) are dropped
std::string utf16_to_utf8(const char16_t* s, size_t n);

// the main loop's part: one dialog at a time, never blocking
class ImeHost {
public:
    using Log = std::function<void(const std::string&)>;
    using MaxChars = std::function<int(unsigned int imgui_id)>;   // ui::text_field_max_chars (0 = no limit known)
    ImeHost(const ImeDialogApi& api, Log log, MaxChars max_chars_of)
        : api_(api), log_(std::move(log)), max_chars_of_(std::move(max_chars_of)) {}
    bool available() const { return api_.ok(); }
    bool running() const { return state_ != State::Idle; }

    // a pad pressed a button (frame number of the main loop, the user of that pad, -1 unknown)
    void note_press(uint64_t frame, int32_t user_id) {
        press_frame_ = frame;
        press_user_ = user_id;
        have_press_ = true;
    }
    // BEFORE ImGui::NewFrame: polls the dialog; a finished one hands its text to the field that opened it (if that field is still
    // the active one; otherwise the text is dropped and logged). Returns true on the frame the dialog closed.
    bool before_frame(ImGuiIO& io);
    // AFTER the UI drew (ImGui's ActiveID is this frame's): a field that became active opens the dialog when a press caused it and
    // no match runs; otherwise the activation is let go. `fallback_user`: asked only when a keyboard opens and the press did not name
    // a user (the first login user).
    void after_draw(uint64_t frame, bool match, const std::function<int32_t()>& fallback_user);
    // a session starts / the app leaves: an open dialog is aborted (its text is dropped)
    void abort(const char* why);

    // counters for the log / tests
    int opened() const { return opened_; }
    int failed() const { return failed_; }

private:
    enum class State { Idle, Running, Aborting };
    bool open_for(unsigned int field, const std::string& text, int max_chars, bool numpad, int32_t user);

    ImeDialogApi api_;
    Log log_;
    MaxChars max_chars_of_;
    State state_ = State::Idle;
    unsigned int field_ = 0;        // the ImGui id of the field the dialog belongs to
    unsigned int prev_field_ = 0;   // the field already handled (the Switch's prev_text_id_)
    int max_chars_ = 0;
    char16_t buf_[kMaxUnits + 1] = {};
    uint64_t press_frame_ = 0;
    int32_t press_user_ = -1;
    bool have_press_ = false;
    int opened_ = 0, failed_ = 0;
};

}  // namespace blt2::ps4ime
