// ps4/src/ps4_ime.cpp -- [3.5 PS4-KLAVYE] the PS4 system keyboard on the app's text fields (ps4_ime.h, docs/v35/PS4-KLAVYE.md).
#include "ps4_ime.h"

#include <cstdio>
#include <cstring>

#include "host/switch/swkbd_bridge.h"   // the Switch's ImGui bridge and limit rules, shared as they are
#include "imgui.h"
#include "imgui_internal.h"

namespace blt2::ps4ime {

std::u16string utf8_to_utf16(const std::string& s, size_t max_units) {
    std::u16string out;
    const auto* p = reinterpret_cast<const unsigned char*>(s.data());
    const size_t n = s.size();
    for (size_t i = 0; i < n;) {
        uint32_t cp = 0;
        size_t len = 0;
        const unsigned char c = p[i];
        if (c < 0x80) { cp = c; len = 1; }
        else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; len = 2; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; len = 3; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; len = 4; }
        else { ++i; continue; }   // a stray continuation byte or an invalid lead
        if (i + len > n) break;
        bool bad = false;
        for (size_t k = 1; k < len; ++k) {
            if ((p[i + k] & 0xC0) != 0x80) { bad = true; break; }
            cp = (cp << 6) | (p[i + k] & 0x3F);
        }
        const uint32_t min_cp = len == 2 ? 0x80 : len == 3 ? 0x800 : len == 4 ? 0x10000 : 0;
        if (bad || cp < min_cp || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) { ++i; continue; }
        i += len;
        if (cp >= 0x10000) {
            if (out.size() + 2 > max_units) break;
            cp -= 0x10000;
            out.push_back(char16_t(0xD800 + (cp >> 10)));
            out.push_back(char16_t(0xDC00 + (cp & 0x3FF)));
        } else {
            if (out.size() + 1 > max_units) break;
            out.push_back(char16_t(cp));
        }
    }
    return out;
}

std::string utf16_to_utf8(const char16_t* s, size_t n) {
    std::string out;
    if (!s) return out;
    for (size_t i = 0; i < n && s[i] != 0; ++i) {
        uint32_t cp = s[i];
        if (cp >= 0xD800 && cp <= 0xDBFF) {
            if (i + 1 < n && s[i + 1] >= 0xDC00 && s[i + 1] <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (uint32_t(s[i + 1]) - 0xDC00);
                ++i;
            } else {
                continue;   // an unpaired high surrogate
            }
        } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
            continue;       // an unpaired low surrogate
        }
        if (cp < 0x20 || cp == 0x7F) continue;   // no control characters in a one-line field
        if (cp < 0x80) {
            out.push_back(char(cp));
        } else if (cp < 0x800) {
            out.push_back(char(0xC0 | (cp >> 6)));
            out.push_back(char(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(char(0xE0 | (cp >> 12)));
            out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(char(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(char(0xF0 | (cp >> 18)));
            out.push_back(char(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(char(0x80 | (cp & 0x3F)));
        }
    }
    return out;
}

bool ImeHost::open_for(unsigned int field, const std::string& text, int max_chars, bool numpad, int32_t user) {
    char b[200];
    if (user < 0) {
        ++failed_;
        log_("ime: no user for the keyboard (no login user list): the field is let go");
        return false;
    }
    const std::u16string u = utf8_to_utf16(text, size_t(max_chars));
    std::memset(buf_, 0, sizeof buf_);
    std::memcpy(buf_, u.data(), u.size() * sizeof(char16_t));
    ImeDialogParam p;
    std::memset(&p, 0, sizeof p);
    p.user_id = user;
    p.type = numpad ? 4 : 0;
    p.max_text_length = uint32_t(max_chars);
    p.input_text_buffer = buf_;
    p.posx = 960.0f;
    p.posy = 540.0f;
    p.horizontal_alignment = 1;
    p.vertical_alignment = 1;
    const int32_t r = api_.init(&p, nullptr);
    if (r < 0) {
        ++failed_;
        std::snprintf(b, sizeof b, "ime: sceImeDialogInit (user 0x%x, max %d%s) failed 0x%08x: the field is let go", unsigned(user),
                      max_chars, numpad ? ", numbers" : "", unsigned(r));
        log_(b);
        return false;
    }
    state_ = State::Running;
    field_ = field;
    max_chars_ = max_chars;
    ++opened_;
    std::snprintf(b, sizeof b, "ime: keyboard open (user 0x%x, max %d%s, %zu characters given)", unsigned(user), max_chars,
                  numpad ? ", numbers" : "", size_t(sw_probe::swkbd_utf8_chars(text.c_str())));
    log_(b);
    return true;
}

void ImeHost::after_draw(uint64_t frame, bool match, const std::function<int32_t()>& fallback_user) {
    if (!available()) return;   // no system keyboard: the fields behave as before this job
    const ImGuiID active = ImGui::GetActiveID();
    ImGuiInputTextState* st = active ? ImGui::GetInputTextState(active) : nullptr;
    if (st == nullptr) {
        prev_field_ = 0;
        return;
    }
    if (active == prev_field_) return;
    prev_field_ = active;
    const bool by_press = have_press_ && frame >= press_frame_ && frame - press_frame_ <= uint64_t(kPressFrames);
    if (running() || match || !by_press) {
        ImGui::ClearActiveID();   // no keyboard that the user did not ask for (and never two, never in a match)
        if (match || running()) log_(match ? "ime: a field in a match is let go" : "ime: a second field while the keyboard is open is let go");
        return;
    }
    have_press_ = false;   // one press opens one keyboard
    std::string text;
    if (st->TextA.Data != nullptr && st->TextLen > 0) text.assign(st->TextA.Data, size_t(st->TextLen));
    const int max_chars = sw_probe::swkbd_field_max_len(max_chars_of_ ? max_chars_of_(active) : 0, st->BufCapacity);
    const bool numpad = sw_probe::swkbd_wants_numpad(st->Flags);
    const int32_t user = press_user_ >= 0 ? press_user_ : fallback_user ? fallback_user() : -1;
    if (!open_for(active, sw_probe::swkbd_clip_utf8(text.c_str(), max_chars), max_chars, numpad, user)) ImGui::ClearActiveID();
}

bool ImeHost::before_frame(ImGuiIO& io) {
    if (state_ == State::Idle) return false;
    const int32_t s = api_.status();
    if (s == kStatusRunning) return false;
    ImeDialogResult r;
    std::memset(&r, 0, sizeof r);
    const int32_t rr = s == kStatusFinished ? api_.result(&r) : -1;
    const bool aborting = state_ == State::Aborting;
    const bool ok = !aborting && s == kStatusFinished && rr >= 0 && r.end_status == kEndOk;
    const std::string typed = utf16_to_utf8(buf_, kMaxUnits);
    const std::string got = sw_probe::swkbd_clip_utf8(typed.c_str(), max_chars_);
    const int32_t rt = api_.term();
    state_ = State::Idle;
    char b[240];
    std::snprintf(b, sizeof b, "ime: keyboard closed: status %d, result 0x%x end %d -> %s (%d characters%s); term 0x%x", int(s),
                  unsigned(rr), int(r.end_status), aborting ? "aborted" : ok ? "entered" : "cancelled",
                  sw_probe::swkbd_utf8_chars(got.c_str()), got.size() != typed.size() ? ", cut to the limit" : "", unsigned(rt));
    log_(b);
    if (ImGui::GetActiveID() != field_) {
        if (!aborting) log_("ime: the field is gone: the text is dropped");
        return true;
    }
    if (aborting) {
        ImGui::ClearActiveID();
        return true;
    }
    sw_probe::swkbd_feed_result(io, ok, got.c_str());
    return true;
}

void ImeHost::abort(const char* why) {
    if (state_ != State::Running) return;
    const int32_t r = api_.abort();
    char b[160];
    std::snprintf(b, sizeof b, "ime: keyboard aborted (%s): 0x%x", why ? why : "-", unsigned(r));
    log_(b);
    if (r < 0) {   // it cannot be aborted: end it here (term), the field is let go on the next frame
        (void)api_.term();
        state_ = State::Idle;
        return;
    }
    state_ = State::Aborting;
}

}  // namespace blt2::ps4ime
