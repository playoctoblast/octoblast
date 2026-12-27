// ps4/tests/ime_test.cpp -- [3.5 PS4-KLAVYE] host unit test of ps4/src/ps4_ime.{h,cpp}: the UTF-8 / UTF-16 conversions and the main
// loop's keyboard (ImeHost) against a fake libSceImeDialog, on a headless Dear ImGui with a real InputText (as app20/host/switch/tests/
// test_swkbd_bridge.cpp). Build (from the repo root):
//   c++ -std=c++20 -O1 -Wall -Wextra -Iapp20 -Iapp20/third_party/imgui -Ips4/src ps4/tests/ime_test.cpp ps4/src/ps4_ime.cpp
//       app20/host/switch/swkbd_bridge.cpp app20/third_party/imgui/imgui{,_draw,_tables,_widgets}.cpp -o ime_test
#include "ps4_ime.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "imgui.h"
#include "imgui_internal.h"

using namespace blt2::ps4ime;

namespace {

int g_fail = 0;
#define CHECK(c, ...)                                                       \
    do {                                                                    \
        if (!(c)) {                                                         \
            std::fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);       \
            std::fprintf(stderr, __VA_ARGS__);                              \
            std::fprintf(stderr, "\n");                                     \
            ++g_fail;                                                       \
        }                                                                   \
    } while (0)

// ---- a fake libSceImeDialog ----
struct Fake {
    int inits = 0, aborts = 0, terms = 0;
    int32_t init_rc = 0;
    int32_t status = kStatusNone;
    int32_t end = kEndOk;
    ImeDialogParam last{};
    std::u16string given;   // what the dialog was opened with
    std::u16string typed;   // what the "user" types (written into the buffer on finish)
} F;
int32_t f_init(const ImeDialogParam* p, void*) {
    ++F.inits;
    F.last = *p;
    F.given = p->input_text_buffer;
    if (F.init_rc < 0) return F.init_rc;
    F.status = kStatusRunning;
    return 0;
}
int32_t f_status() { return F.status; }
int32_t f_result(ImeDialogResult* r) {
    r->end_status = F.end;
    return 0;
}
int32_t f_term() {
    ++F.terms;
    F.status = kStatusNone;
    return 0;
}
int32_t f_abort() {
    ++F.aborts;
    F.end = kEndAbort;
    F.status = kStatusFinished;
    return 0;
}
// the user finishes: the typed text lands in the dialog's buffer
void finish(bool ok, const std::u16string& text) {
    std::memset(F.last.input_text_buffer, 0, (F.last.max_text_length + 1) * sizeof(char16_t));
    const size_t n = std::min<size_t>(text.size(), F.last.max_text_length);
    std::memcpy(F.last.input_text_buffer, text.data(), n * sizeof(char16_t));
    F.end = ok ? kEndOk : kEndCancel;
    F.status = kStatusFinished;
}
ImeDialogApi fake_api() {
    ImeDialogApi a;
    a.init = f_init;
    a.status = f_status;
    a.result = f_result;
    a.term = f_term;
    a.abort = f_abort;
    return a;
}

std::vector<std::string> g_log;

// ---- a headless ImGui with one InputText ----
struct Gui {
    ImGuiContext* ctx;
    Gui() {
        ctx = ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(1280, 720);
        io.DeltaTime = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        unsigned char* px = nullptr;
        int w = 0, h = 0;
        io.Fonts->GetTexDataAsRGBA32(&px, &w, &h);
        io.Fonts->SetTexID((ImTextureID)(intptr_t)1);
    }
    ~Gui() { ImGui::DestroyContext(ctx); }
};

struct Loop {
    ImeHost& ime;
    char buf[64] = {};
    uint64_t frame = 100;
    bool match = false;
    bool draw_field = true;
    bool numbers = false;
    int submitted = 0;
    bool escape_seen = false;
    // one main-loop frame: before_frame, NewFrame, the field, after_draw, Render (main_ps4.cpp's order)
    void tick(bool focus = false) {
        ImGuiIO& io = ImGui::GetIO();
        (void)ime.before_frame(io);
        ImGui::NewFrame();
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && ImGui::GetActiveID() == 0) escape_seen = true;
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(1280, 720));
        ImGui::Begin("w", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings);
        if (draw_field) {
            if (focus) ImGui::SetKeyboardFocusHere();
            ImGuiInputTextFlags fl = ImGuiInputTextFlags_EnterReturnsTrue | (numbers ? ImGuiInputTextFlags_CharsDecimal : 0);
            if (ImGui::InputText("##field_name", buf, sizeof buf, fl)) ++submitted;
        }
        ImGui::End();
        ime.after_draw(frame, match, [] { return int32_t(0x1001); });
        ImGui::Render();
        ++frame;
    }
    // a pad press, then the field takes the focus (the guest sheet's focus_now, or the press on the field)
    void press_and_focus(int32_t user) {
        ime.note_press(frame, user);
        tick(true);
        tick();
    }
};

void reset_fake() { F = Fake{}; }

void test_utf() {
    // Turkish letters both ways (all BMP, one unit each)
    const std::string tr = "\xC3\x87" "a\xC4\x9F" "lar \xC5\x9E" "ahin \xC4\xB0\xC4\xB1\xC3\xB6\xC3\xBC";   // Çağlar Şahin İıöü
    const std::u16string u = utf8_to_utf16(tr, 100);
    CHECK(u.size() == 17, "utf16 units %zu", u.size());
    CHECK(u[0] == 0x00C7 && u[2] == 0x011F && u[7] == 0x015E && u[13] == 0x0130 && u[14] == 0x0131, "Turkish code points");
    CHECK(utf16_to_utf8(u.c_str(), u.size()) == tr, "round trip");
    // a 4-byte character is a surrogate pair and the limit never cuts it in half
    const std::string emoji = "A\xF0\x9F\x98\x80" "B";   // A😀B
    CHECK(utf8_to_utf16(emoji, 10).size() == 4, "pair");
    CHECK(utf8_to_utf16(emoji, 2) == std::u16string(u"A"), "no half pair");
    CHECK(utf16_to_utf8(utf8_to_utf16(emoji, 10).c_str(), 10) == emoji, "pair round trip");
    // invalid UTF-8 bytes are dropped; an overlong form too
    CHECK(utf8_to_utf16("a\xFF" "b\xC0\xAF" "c\x80", 10) == std::u16string(u"abc"), "invalid dropped");
    // unpaired surrogates and control characters are dropped from the dialog's text
    const char16_t odd[] = {u'x', 0xD800, u'y', 0xDC00, u'\n', 0x7F, u'\t', u'z', 0};
    CHECK(utf16_to_utf8(odd, 16) == "xyz", "odd -> '%s'", utf16_to_utf8(odd, 16).c_str());
    CHECK(utf16_to_utf8(nullptr, 4).empty(), "null");
}

void test_name_entered_and_cut_to_the_limit() {
    reset_fake();
    Gui gui;
    ImeHost ime(fake_api(), [](const std::string& l) { g_log.push_back(l); }, [](unsigned int) { return 10; });
    Loop L{ime};
    std::snprintf(L.buf, sizeof L.buf, "Ay\xC5\x9F" "e");   // Ayşe
    L.press_and_focus(0x2002);
    CHECK(F.inits == 1, "the dialog opened once (%d)", F.inits);
    CHECK(ime.running(), "running");
    CHECK(F.last.user_id == 0x2002, "the pressing pad's user 0x%x", unsigned(F.last.user_id));
    CHECK(F.last.max_text_length == 10 && F.last.type == 0, "limit %u type %d", F.last.max_text_length, int(F.last.type));
    CHECK(F.given == std::u16string(u"Ayşe"), "the field's text is given");
    CHECK(F.last.posx == 960.0f && F.last.horizontal_alignment == 1 && F.last.title == nullptr, "centred, no title");
    // the loop keeps running while it is open: frames pass, nothing is fed
    for (int i = 0; i < 30; ++i) L.tick();
    CHECK(ime.running() && L.submitted == 0, "still open after 30 frames");
    CHECK(ImGui::GetActiveID() != 0, "the field stays active under the dialog");
    // "Gökçe Kayra Uzun" (16) is typed: the field gets its first 10 characters and submits once
    finish(true, u"Gökçe Kayra Uzun");
    for (int i = 0; i < 6; ++i) L.tick();
    CHECK(!ime.running() && F.terms == 1, "closed and terminated");
    CHECK(std::strcmp(L.buf, "G\xC3\xB6k\xC3\xA7" "e Kayr") == 0, "field '%s'", L.buf);   // 10 characters: the dialog itself stops at 10 units
    CHECK(L.submitted == 1, "submitted %d", L.submitted);
    CHECK(ImGui::GetActiveID() == 0, "the field let go");
    // the next press on the field opens it again
    L.press_and_focus(0x2002);
    CHECK(F.inits == 2 && ime.running(), "opened again");
    CHECK(F.given == std::u16string(u"Gökçe Kayr"), "with the new text");
    // cancel: the field keeps its text, nothing submitted, and no Escape reaches the screen (only the field saw it)
    finish(false, u"xxx");
    for (int i = 0; i < 6; ++i) L.tick();
    CHECK(std::strcmp(L.buf, "G\xC3\xB6k\xC3\xA7" "e Kayr") == 0 && L.submitted == 1, "cancel keeps '%s'", L.buf);
    CHECK(ImGui::GetActiveID() == 0 && !L.escape_seen, "cancel let go, escape stayed in the field");
}

void test_the_ime_limit_is_the_fields_and_the_cut_is_by_characters() {
    reset_fake();
    Gui gui;
    ImeHost ime(fake_api(), [](const std::string& l) { g_log.push_back(l); }, [](unsigned int) { return 0; });   // no limit known
    Loop L{ime};
    L.press_and_focus(1);
    CHECK(F.last.max_text_length == 63, "no field limit: the buffer's (64 - 1) = %u", F.last.max_text_length);
    // a dialog that returned more than asked (its own limit is units; ours is characters): cut by UTF-8 characters
    reset_fake();
    ImeHost ime2(fake_api(), [](const std::string& l) { g_log.push_back(l); }, [](unsigned int) { return 3; });
    Loop L2{ime2};
    L2.press_and_focus(1);
    // write 5 characters behind the dialog's back
    char16_t* b = F.last.input_text_buffer;
    const char16_t five[] = {u'Ç', u'ğ', u'a', u'b', u'c', 0};
    std::memcpy(b, five, sizeof five);
    F.end = kEndOk;
    F.status = kStatusFinished;
    for (int i = 0; i < 6; ++i) L2.tick();
    CHECK(std::strcmp(L2.buf, "\xC3\x87\xC4\x9F" "a") == 0, "cut to 3 characters: '%s'", L2.buf);
}

void test_numbers_field() {
    reset_fake();
    Gui gui;
    ImeHost ime(fake_api(), [](const std::string& l) { g_log.push_back(l); }, [](unsigned int) { return 5; });
    Loop L{ime};
    L.numbers = true;
    L.press_and_focus(1);
    CHECK(F.last.type == 4 && F.last.max_text_length == 5, "number pad, 5 (type %d, %u)", int(F.last.type), F.last.max_text_length);
}

void test_no_keyboard_without_a_press_or_in_a_match() {
    reset_fake();
    Gui gui;
    ImeHost ime(fake_api(), [](const std::string& l) { g_log.push_back(l); }, [](unsigned int) { return 10; });
    Loop L{ime};
    // a field that takes the focus by itself (a screen restored its focus) long after any press: let go, no dialog
    ime.note_press(L.frame, 1);
    L.frame += kPressFrames + 5;
    L.tick(true);
    L.tick();
    CHECK(F.inits == 0 && ImGui::GetActiveID() == 0, "no press: let go (inits %d)", F.inits);
    // in a match: never
    L.match = true;
    L.press_and_focus(1);
    CHECK(F.inits == 0 && ImGui::GetActiveID() == 0, "match: let go");
    L.match = false;
    // one press opens one keyboard: after it closed, the field focusing again by itself does not reopen it
    L.press_and_focus(1);
    CHECK(F.inits == 1, "the press opens it");
    finish(true, u"Ece");
    L.tick();
    L.tick(true);
    L.tick();
    CHECK(F.inits == 1 && !ime.running(), "no second keyboard from the same press");
}

void test_init_failure_lets_the_field_go() {
    reset_fake();
    F.init_rc = int32_t(0x80bc0001u);
    Gui gui;
    ImeHost ime(fake_api(), [](const std::string& l) { g_log.push_back(l); }, [](unsigned int) { return 10; });
    Loop L{ime};
    L.press_and_focus(1);
    CHECK(F.inits == 1 && !ime.running() && ime.failed() == 1, "failed once");
    CHECK(ImGui::GetActiveID() == 0, "the field let go");
    // a pad whose user is unknown: the first login user (the loop's fallback 0x1001)
    reset_fake();
    ImeHost ime2(fake_api(), [](const std::string& l) { g_log.push_back(l); }, [](unsigned int) { return 10; });
    Loop L2{ime2};
    ime2.note_press(L2.frame, -1);
    L2.tick(true);
    L2.tick();
    CHECK(F.inits == 1 && F.last.user_id == 0x1001, "no pad user: the first login user (fallback) 0x%x", unsigned(F.last.user_id));
}

void test_abort_when_a_session_starts_and_a_vanished_field() {
    reset_fake();
    Gui gui;
    ImeHost ime(fake_api(), [](const std::string& l) { g_log.push_back(l); }, [](unsigned int) { return 120; });
    Loop L{ime};
    std::snprintf(L.buf, sizeof L.buf, "selam");
    L.press_and_focus(1);
    CHECK(ime.running(), "open");
    ime.abort("a session starts");
    CHECK(F.aborts == 1, "aborted");
    for (int i = 0; i < 4; ++i) L.tick();
    CHECK(!ime.running() && F.terms == 1, "terminated after the abort");
    CHECK(std::strcmp(L.buf, "selam") == 0 && L.submitted == 0 && ImGui::GetActiveID() == 0, "nothing fed, field let go");
    // the field disappears while the dialog is open (the screen changed): the text is dropped and no Escape/Enter leaks to the screen
    L.press_and_focus(1);
    CHECK(ime.running(), "open again");
    L.draw_field = false;
    L.tick();
    L.tick();
    finish(true, u"gone");
    for (int i = 0; i < 4; ++i) L.tick();
    CHECK(!ime.running() && !L.escape_seen && L.submitted == 0, "dropped quietly");
    bool logged = false;
    for (const auto& l : g_log) logged |= l.find("the field is gone") != std::string::npos;
    CHECK(logged, "the drop is logged");
}

void test_without_the_module_nothing_changes() {
    reset_fake();
    Gui gui;
    ImeHost ime(ImeDialogApi{}, [](const std::string& l) { g_log.push_back(l); }, [](unsigned int) { return 10; });
    CHECK(!ime.available(), "no api");
    Loop L{ime};
    L.press_and_focus(1);
    CHECK(F.inits == 0 && ImGui::GetActiveID() != 0, "the field behaves as before (active, no dialog)");
    ime.abort("x");
    CHECK(F.aborts == 0, "nothing to abort");
}

}  // namespace

int main() {
    test_utf();
    test_name_entered_and_cut_to_the_limit();
    test_the_ime_limit_is_the_fields_and_the_cut_is_by_characters();
    test_numbers_field();
    test_no_keyboard_without_a_press_or_in_a_match();
    test_init_failure_lets_the_field_go();
    test_abort_when_a_session_starts_and_a_vanished_field();
    test_without_the_module_nothing_changes();
    std::printf("ime_test: %s (%d failures)\n", g_fail ? "FAIL" : "OK", g_fail);
    return g_fail ? 1 : 0;
}
