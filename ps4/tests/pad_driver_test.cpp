// ps4/tests/pad_driver_test.cpp -- [3.5 PS4-KOL] the console's SDL joystick driver as patched (ps4/patches/sdl_ps4_joystick.c), run on this Mac against
// a FAKE console (scePad*, sceUserServiceGetLoginUserIdList) and a recording stand-in for SDL's joystick core. host_tests.sh builds the real driver
// source in a copy of the SDL tree (the stock file replaced by ps4/patches/sdl_ps4pad_patch.py), with SDL's own headers, and links this file.
//
// What it proves (the pad table of ACIK_ISLER PS4-9-NOHOTPLUG / PS4-9-PADGAP): a pad that is switched on after the start is announced
// (SDL_JOYDEVICEADDED) and gets events; one that leaves (its user signs out) is announced removed; a pad that stops answering stands neutral
// and, when it answers again, is the SAME joystick (same instance id, so the same player); two pads that leave and return in the other order
// return to themselves; a third pad arrives; a user without a pad does not shift the others; two pads have different GUIDs, the same user
// the same GUID after a new login; the stock bugs (instance id = device index, handles indexed by place, `connected` never read) are gone.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

// the console's own headers (OpenOrbis): the fake below implements exactly their declarations
#include <orbis/Pad.h>
#include <orbis/UserService.h>

// ---- the C side (pad_driver_shim.c, with SDL's headers) -----------------------------------------------------------------------------
struct SDL_Joystick;
extern "C" {
int shim_joystick_size(void);
void shim_update(SDL_Joystick*);
int shim_open(SDL_Joystick*, int dev);
void shim_close(SDL_Joystick*);
int shim_count(void);
int shim_init(void);
void shim_detect(void);
int shim_instance_of_device(int dev);
int shim_instance_of_joystick(SDL_Joystick*);
int shim_nbuttons(SDL_Joystick*);
int shim_naxes(SDL_Joystick*);
const char* shim_name(int dev);
void shim_guid(int dev, unsigned char out[16]);
int shim_rumble(SDL_Joystick*);
int shim_led(SDL_Joystick*);
int PS4_PadInfo(int instance_id, int* user, int* place, int* away);
}

namespace {

int g_fail = 0;
#define CHECK(c)                                                    \
    do {                                                            \
        if (!(c)) {                                                 \
            std::printf("FAIL line %d: %s\n", __LINE__, #c);        \
            ++g_fail;                                               \
        }                                                           \
    } while (0)

// ---- the fake console ---------------------------------------------------------------------------------------------------------------
constexpr int32_t kErrNotConnected = int32_t(0x80920007u), kErrAlreadyOpened = int32_t(0x80920004u);
struct FakePad {
    bool connected = false;      // the controller is on and assigned to the user
    bool opened = false;         // a handle is open
    uint32_t buttons = 0;        // what the hardware says (ORBIS_PAD_BUTTON_* bits)
    uint8_t lx = 128, ly = 128, rx = 128, ry = 128, l2 = 0, r2 = 0;
    bool flag_filled = true;     // the state's `connected` field is filled in
    bool read_fails = false;     // scePadReadState returns an error
};
std::map<int32_t, FakePad> g_pads;    // by user id
std::vector<int32_t> g_login = {-1, -1, -1, -1};   // the login list: user ids by place, -1 = nobody
uint32_t g_ticks = 100000;
int g_vibe = 0, g_led = 0;

int32_t handle_of(int32_t user) { return 100 + user % 1000; }
FakePad* by_handle(int32_t h) {
    for (auto& kv : g_pads)
        if (kv.second.opened && handle_of(kv.first) == h) return &kv.second;
    return nullptr;
}

// ---- the recording stand-in for SDL's joystick core ----------------------------------------------------------------------------------
struct Ev {
    char kind;       // 'A' added, 'R' removed, 'x' axis, 'b' button, 'h' hat
    int a = 0;       // instance (A, R) / axis / button / hat value
    int b = 0;       // axis value / button state
    std::string who; // 'x', 'b', 'h': the label of the joystick object
};
std::vector<Ev> g_ev;
std::map<SDL_Joystick*, std::string> g_label;

std::vector<Ev> take() {
    std::vector<Ev> v;
    v.swap(g_ev);
    return v;
}
int count_of(const std::vector<Ev>& v, char kind, const std::string& who = "") {
    int n = 0;
    for (const Ev& e : v)
        if (e.kind == kind && (who.empty() || e.who == who)) ++n;
    return n;
}
bool axis_is(const std::vector<Ev>& v, const std::string& who, int axis, int value) {
    for (const Ev& e : v)
        if (e.kind == 'x' && e.who == who && e.a == axis && e.b == value) return true;
    return false;
}
bool button_is(const std::vector<Ev>& v, const std::string& who, int button, int state) {
    for (const Ev& e : v)
        if (e.kind == 'b' && e.who == who && e.a == button && e.b == state) return true;
    return false;
}

}  // namespace

extern "C" {
// scePad / sceUserService (the declarations of the real headers: int32_t, with C linkage)
int32_t scePadInit(void) { return 0; }
int32_t scePadOpen(int32_t user, int32_t, int32_t, void*) {
    auto it = g_pads.find(user);
    if (it == g_pads.end() || !it->second.connected) return kErrNotConnected;
    if (it->second.opened) return kErrAlreadyOpened;
    it->second.opened = true;
    return handle_of(user);
}
int32_t scePadClose(int32_t h) {
    FakePad* p = by_handle(h);
    if (!p) return -1;
    p->opened = false;
    return 0;
}
int32_t scePadSetVibration(int32_t h, const OrbisPadVibeParam*) { ++g_vibe; return by_handle(h) ? 0 : -1; }
int32_t scePadSetLightBar(int32_t h, OrbisPadColor*) { ++g_led; return by_handle(h) ? 0 : -1; }
int32_t scePadReadState(int32_t h, OrbisPadData* d) {
    FakePad* p = by_handle(h);
    if (!p) return -1;
    if (p->read_fails) return int32_t(0x80920001u);
    std::memset(d, 0, sizeof *d);
    d->buttons = p->buttons;
    d->leftStick.x = p->lx;
    d->leftStick.y = p->ly;
    d->rightStick.x = p->rx;
    d->rightStick.y = p->ry;
    d->analogButtons.l2 = p->l2;
    d->analogButtons.r2 = p->r2;
    d->connected = (p->connected && p->flag_filled) ? 1 : 0;
    return 0;
}
int32_t sceUserServiceGetLoginUserIdList(OrbisUserServiceLoginUserIdList* l) {
    for (int i = 0; i < ORBIS_USER_SERVICE_MAX_LOGIN_USERS; ++i) l->userId[i] = g_login[size_t(i)];
    return 0;
}

// SDL's side (the libc functions SDL wraps, the joystick core's internals the driver calls)
void* SDL_memset(void* d, int c, size_t n) { return std::memset(d, c, n); }
void* SDL_memcpy(void* d, const void* sr, size_t n) { return std::memcpy(d, sr, n); }
size_t SDL_strlen(const char* s) { return std::strlen(s); }
void PS4_LoadModules(void) {}
uint32_t SDL_GetTicks(void) { return g_ticks; }
int SDL_SetError(const char*, ...) { return -1; }
int SDL_Error(int) { return -1; }
void SDL_Log(const char* fmt, ...) {
    char b[300];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (std::getenv("PAD_DRIVER_TEST_VERBOSE")) std::printf("  [SDL_Log] %s", b);
}
static int32_t g_next_instance = 0;
int32_t SDL_GetNextJoystickInstanceID(void) { return g_next_instance++; }
void SDL_PrivateJoystickAdded(int32_t inst) { g_ev.push_back({'A', inst, 0, ""}); }
void SDL_PrivateJoystickRemoved(int32_t inst) { g_ev.push_back({'R', inst, 0, ""}); }
int SDL_PrivateJoystickAxis(SDL_Joystick* j, uint8_t axis, int16_t v) { g_ev.push_back({'x', axis, v, g_label[j]}); return 1; }
int SDL_PrivateJoystickButton(SDL_Joystick* j, uint8_t b, uint8_t st) { g_ev.push_back({'b', b, st, g_label[j]}); return 1; }
int SDL_PrivateJoystickHat(SDL_Joystick* j, uint8_t, uint8_t v) { g_ev.push_back({'h', v, 0, g_label[j]}); return 1; }
}

namespace {

constexpr uint32_t kCross = 0x4000, kCircle = 0x2000, kUp = 0x0010;
constexpr int kUserA = 1001, kUserB = 1002, kUserC = 1003, kUserD = 1004, kUserE = 1005;

struct Joy {
    std::vector<char> mem;
    SDL_Joystick* j = nullptr;
    int open_dev = -1;
};

void reset_console() {
    g_pads.clear();
    g_login = {-1, -1, -1, -1};
    g_ev.clear();
    g_label.clear();
    g_ticks += 10000;
}
// SDL_JoystickUpdate: every open joystick, then the scan
void tick(std::vector<Joy*>& open, uint32_t ms = 20) {
    g_ticks += ms;
    for (Joy* j : open) shim_update(j->j);
    shim_detect();
}
void ticks(std::vector<Joy*>& open, int n, uint32_t ms = 20) {
    for (int i = 0; i < n; ++i) tick(open, ms);
}
void open_joy(Joy& j, int dev, const std::string& label, std::vector<Joy*>& open) {
    j.mem.assign(size_t(shim_joystick_size()) + 64, 0);
    j.j = reinterpret_cast<SDL_Joystick*>(j.mem.data());
    CHECK(shim_open(j.j, dev) == 0);
    j.open_dev = dev;
    g_label[j.j] = label;
    open.push_back(&j);
}
void close_joy(Joy& j, std::vector<Joy*>& open) {
    shim_close(j.j);
    for (size_t i = 0; i < open.size(); ++i)
        if (open[i] == &j) open.erase(open.begin() + long(i));
}
void connect(int32_t user, int place) {
    g_pads[user].connected = true;
    g_login[size_t(place)] = user;
}
std::string guid_of(int dev) {
    unsigned char g[16];
    shim_guid(dev, g);
    char b[40];
    for (int i = 0; i < 16; ++i) std::snprintf(b + 2 * i, 3, "%02x", g[i]);
    return b;
}
int away_of(int inst) {
    int user = -1, place = -1, away = -1;
    return PS4_PadInfo(inst, &user, &place, &away) == 0 ? away : -1;
}
int place_of(int inst) {
    int user = -1, place = -1, away = -1;
    return PS4_PadInfo(inst, &user, &place, &away) == 0 ? place : -2;
}

// ---- the tests ----------------------------------------------------------------------------------------------------------------------
void test_start_and_arrival() {
    reset_console();
    g_next_instance = 0;
    connect(kUserA, 0);
    CHECK(shim_init() == 1);   // one pad at the start
    CHECK(count_of(take(), 'A') == 0);   // counted, not announced: the host enumerates at the start
    CHECK(shim_count() == 1 && shim_instance_of_device(0) == 0);
    CHECK(std::strcmp(shim_name(0), "Sony DualShock 4 V2") == 0 && shim_name(1) == nullptr);
    std::vector<Joy*> open;
    Joy A;
    open_joy(A, 0, "A", open);
    CHECK(shim_instance_of_joystick(A.j) == 0 && shim_nbuttons(A.j) == 17 && shim_naxes(A.j) == 6);
    CHECK(shim_rumble(A.j) == 0 && g_vibe == 1 && shim_led(A.j) == 0 && g_led == 1);
    tick(open);
    take();
    // a second user signs in with no pad yet: nothing
    g_login[1] = kUserB;
    ticks(open, 20);
    CHECK(shim_count() == 1 && count_of(take(), 'A') == 0);
    // its controller is switched on: announced at the next scan (not before: 250 ms throttle), as a NEW instance id
    g_ticks += 300;
    shim_detect();   // a scan right now: the next one is 250 ms away
    g_pads[kUserB].connected = true;
    tick(open, 100);
    CHECK(shim_count() == 1);   // the scan is throttled
    tick(open, 200);
    std::vector<Ev> e = take();
    CHECK(shim_count() == 2 && count_of(e, 'A') == 1 && e.back().a == 1);
    CHECK(shim_instance_of_device(0) == 0 && shim_instance_of_device(1) == 1);
    CHECK(place_of(1) == 1 && away_of(1) == 0 && place_of(0) == 0);
    // the two pads do not look alike (the input config can tell them apart), and a user's GUID is the same every time
    CHECK(guid_of(0) != guid_of(1) && guid_of(0).substr(0, 24) == guid_of(1).substr(0, 24));
    Joy B;
    open_joy(B, 1, "B", open);
    // the buttons of each pad reach its own joystick
    g_pads[kUserA].buttons = kCross;
    g_pads[kUserB].buttons = kCircle | kUp;
    tick(open);
    e = take();
    CHECK(button_is(e, "A", 0, 1) && !button_is(e, "A", 1, 1) && button_is(e, "B", 1, 1) && button_is(e, "B", 11, 1) && !button_is(e, "B", 0, 1));
    g_pads[kUserA].buttons = 0;
    g_pads[kUserB].buttons = 0;
    tick(open);
    e = take();
    CHECK(button_is(e, "A", 0, 0) && button_is(e, "B", 1, 0) && button_is(e, "B", 11, 0));
    close_joy(A, open);
    close_joy(B, open);
}

void test_away_and_return_same_joystick() {
    reset_console();
    g_next_instance = 0;
    connect(kUserA, 0);
    connect(kUserB, 1);
    CHECK(shim_init() == 2);
    take();
    std::vector<Joy*> open;
    Joy A, B;
    open_joy(A, 0, "A", open);
    open_joy(B, 1, "B", open);
    g_pads[kUserB].buttons = kCircle;
    g_pads[kUserB].lx = 255;
    tick(open);
    take();
    // pad B is switched off: the console says connected = 0 and (to be sure the driver ignores the rest) garbage in the buttons and sticks
    g_pads[kUserB].connected = false;
    g_pads[kUserB].buttons = kCross | kUp;
    g_pads[kUserB].lx = 0;
    ticks(open, 14);
    std::vector<Ev> e = take();
    CHECK(away_of(1) == 0);                  // 14 reads: still the short gap
    CHECK(count_of(e, 'b', "B") == 0);       // the last state is held, garbage is not reported
    tick(open);
    e = take();
    CHECK(away_of(1) == 1);                  // the 15th: away
    CHECK(button_is(e, "B", 1, 0));          // the held circle is released ...
    CHECK(axis_is(e, "B", 0, 0));            // ... the stick is centred (value 0)
    CHECK(!button_is(e, "B", 0, 1) && !button_is(e, "B", 11, 1));   // the garbage never shows
    ticks(open, 40);
    e = take();
    CHECK(count_of(e, 'b', "B") == 0 && count_of(e, 'x', "B") == 0);   // while away: neutral, no events at all
    CHECK(shim_count() == 2 && count_of(e, 'R') == 0);                 // still listed, never announced removed
    // pad A is unaffected
    g_pads[kUserA].buttons = kCross;
    tick(open);
    CHECK(button_is(take(), "A", 0, 1));
    g_pads[kUserA].buttons = 0;
    tick(open);
    take();
    // back: the same joystick, the same instance, no new arrival; its state flows again
    g_pads[kUserB].connected = true;
    g_pads[kUserB].buttons = kCircle;
    g_pads[kUserB].lx = 128;
    tick(open);
    e = take();
    CHECK(away_of(1) == 0 && count_of(e, 'A') == 0 && count_of(e, 'R') == 0);
    CHECK(button_is(e, "B", 1, 1));
    CHECK(shim_instance_of_device(1) == 1 && shim_instance_of_joystick(B.j) == 1);
    close_joy(A, open);
    close_joy(B, open);
}

void test_two_away_return_in_the_other_order() {
    reset_console();
    g_next_instance = 0;
    connect(kUserA, 0);
    connect(kUserB, 1);
    connect(kUserC, 2);
    CHECK(shim_init() == 3);
    take();
    std::vector<Joy*> open;
    Joy A, B, C;
    open_joy(A, 0, "A", open);
    open_joy(B, 1, "B", open);
    open_joy(C, 2, "C", open);
    tick(open);
    take();
    g_pads[kUserB].connected = false;
    g_pads[kUserC].connected = false;
    ticks(open, 20);
    take();
    CHECK(away_of(1) == 1 && away_of(2) == 1 && away_of(0) == 0);
    // C answers first, then B: each is its own joystick again
    g_pads[kUserC].connected = true;
    g_pads[kUserC].buttons = kCross;
    tick(open);
    std::vector<Ev> e = take();
    CHECK(away_of(2) == 0 && away_of(1) == 1);
    CHECK(button_is(e, "C", 0, 1) && count_of(e, 'b', "B") == 0);
    g_pads[kUserC].buttons = 0;
    g_pads[kUserB].connected = true;
    g_pads[kUserB].buttons = kCircle;
    tick(open);
    e = take();
    CHECK(away_of(1) == 0);
    CHECK(button_is(e, "B", 1, 1) && button_is(e, "C", 0, 0) && count_of(e, 'A') == 0);
    CHECK(shim_instance_of_joystick(B.j) == 1 && shim_instance_of_joystick(C.j) == 2);
    // a fourth pad arrives meanwhile
    g_login[3] = kUserD;
    g_pads[kUserD].connected = true;
    tick(open, 300);
    e = take();
    CHECK(shim_count() == 4 && count_of(e, 'A') == 1 && place_of(3) == 3);
    // a fifth user does not fit (four login users at most on the console, and the table has four slots)
    g_pads[kUserD].buttons = kCross;
    tick(open);
    take();
    for (Joy* j : std::vector<Joy*>(open)) close_joy(*j, open);
}

void test_logout_login_and_gap() {
    reset_console();
    g_next_instance = 0;
    // the PADGAP case: user 0 has no pad, user 1 has: the pad is device 0, its events flow, its place is 1 (the stock driver read handle 0)
    g_login[0] = kUserA;
    connect(kUserB, 1);
    CHECK(shim_init() == 1);
    take();
    std::vector<Joy*> open;
    Joy B;
    open_joy(B, 0, "B", open);
    g_pads[kUserB].buttons = kCircle;
    tick(open);
    CHECK(button_is(take(), "B", 1, 1));
    CHECK(place_of(shim_instance_of_device(0)) == 1);
    const std::string guid_b = guid_of(0);
    // user A's controller comes on: a second device, announced; B stays device 0 or 1 by slot order, never confused
    connect(kUserA, 0);
    ticks(open, 20);
    std::vector<Ev> e = take();
    CHECK(shim_count() == 2 && count_of(e, 'A') == 1);
    CHECK(guid_of(0) != guid_of(1));
    Joy A;
    const int dev_a = guid_of(0) == guid_b ? 1 : 0;
    open_joy(A, dev_a, "A", open);
    g_pads[kUserA].buttons = kCross;
    tick(open);
    e = take();
    CHECK(button_is(e, "A", 0, 1) && !button_is(e, "B", 0, 1));
    // user B signs out: its pad is announced removed, user A is untouched, the device list shrinks
    const int inst_b = shim_instance_of_joystick(B.j);
    g_login[1] = -1;
    g_pads[kUserB].connected = false;
    ticks(open, 20);
    e = take();
    CHECK(count_of(e, 'R') == 1);
    bool removed_b = false;
    for (const Ev& v : e) removed_b = removed_b || (v.kind == 'R' && v.a == inst_b);
    CHECK(removed_b && shim_count() == 1 && PS4_PadInfo(inst_b, nullptr, nullptr, nullptr) != 0);
    g_pads[kUserA].buttons = 0;
    tick(open);
    CHECK(button_is(take(), "A", 0, 0));   // A still plays
    // the host closes B's joystick afterwards (its handle is already closed with the logout: nothing breaks)
    close_joy(B, open);
    // user B signs in again with its controller: a NEW instance, the SAME GUID (the GUID follows the user, not the place or the instance)
    g_login[2] = kUserB;   // another place this time
    connect(kUserB, 2);
    ticks(open, 20);
    e = take();
    CHECK(count_of(e, 'A') == 1 && shim_count() == 2);
    int dev_b2 = -1;
    for (int d = 0; d < shim_count(); ++d)
        if (guid_of(d) == guid_b) dev_b2 = d;
    CHECK(dev_b2 >= 0);
    CHECK(shim_instance_of_device(dev_b2) > inst_b);
    for (Joy* j : std::vector<Joy*>(open)) close_joy(*j, open);
}

void test_host_closes_a_connected_pad_and_odd_flags() {
    reset_console();
    g_next_instance = 0;
    connect(kUserA, 0);
    CHECK(shim_init() == 1);
    take();
    std::vector<Joy*> open;
    Joy A;
    open_joy(A, 0, "A", open);
    tick(open);
    take();
    // the host lets the joystick go while the pad is on (a drop outside a game): the slot is freed and the next scan finds the pad again
    close_joy(A, open);
    CHECK(shim_count() == 0);
    ticks(open, 20);
    std::vector<Ev> e = take();
    CHECK(shim_count() == 1 && count_of(e, 'A') == 1 && shim_instance_of_device(0) == 1);   // a fresh instance
    // an away pad that the host let go stays gone until it answers: scePadOpen says "not connected"
    Joy A2;
    open_joy(A2, 0, "A2", open);
    g_pads[kUserA].connected = false;
    ticks(open, 20);
    take();
    close_joy(A2, open);
    ticks(open, 40);
    CHECK(shim_count() == 0 && count_of(take(), 'A') == 0);
    g_pads[kUserA].connected = true;
    ticks(open, 20);
    CHECK(shim_count() == 1 && count_of(take(), 'A') == 1);

    // a console that never fills the `connected` flag: the pad works as before and is never "away"
    reset_console();
    connect(kUserB, 0);
    g_pads[kUserB].flag_filled = false;
    CHECK(shim_init() == 1);
    take();
    Joy B;
    open_joy(B, 0, "B", open);
    g_pads[kUserB].buttons = kCross;
    ticks(open, 40);
    std::vector<Ev> f = take();
    CHECK(away_of(shim_instance_of_device(0)) == 0 && button_is(f, "B", 0, 1));
    // ... but a pad whose reads FAIL is away after 15 and reports neutral (the stock driver reported "stick fully left")
    g_pads[kUserB].read_fails = true;
    ticks(open, 20);
    f = take();
    CHECK(away_of(shim_instance_of_device(0)) == 1 && button_is(f, "B", 0, 0));
    g_pads[kUserB].read_fails = false;
    tick(open);
    CHECK(away_of(shim_instance_of_device(0)) == 0);
    close_joy(B, open);
}

void test_other_users_and_limits() {
    reset_console();
    g_next_instance = 0;
    // a user whose pad is somebody else's handle (already open): ignored, no device, no crash
    g_login[0] = kUserA;
    connect(kUserA, 0);
    g_pads[kUserA].opened = true;   // not ours
    CHECK(shim_init() == 0);
    // the login list holds the id twice in a row of scans: one slot per user
    g_pads[kUserA].opened = false;
    std::vector<Joy*> open;
    ticks(open, 20);
    CHECK(shim_count() == 1);
    ticks(open, 40);
    CHECK(shim_count() == 1);
    // four users with pads: four devices; a signed-out user's slot is reused by the next one with a fresh instance id
    connect(kUserB, 1);
    connect(kUserC, 2);
    connect(kUserD, 3);
    ticks(open, 20);
    CHECK(shim_count() == 4);
    take();
    g_login[1] = -1;
    g_pads[kUserB].connected = false;
    ticks(open, 20);
    CHECK(shim_count() == 3);
    g_login[1] = kUserE;
    connect(kUserE, 1);
    ticks(open, 20);
    std::vector<Ev> e = take();
    CHECK(shim_count() == 4 && count_of(e, 'A') == 1 && count_of(e, 'R') == 1);
    int newest = -1;
    for (int d = 0; d < 4; ++d) newest = std::max(newest, shim_instance_of_device(d));
    CHECK(newest >= 4);   // instance ids only grow
}

}  // namespace

int main() {
    test_start_and_arrival();
    test_away_and_return_same_joystick();
    test_two_away_return_in_the_other_order();
    test_logout_login_and_gap();
    test_host_closes_a_connected_pad_and_odd_flags();
    test_other_users_and_limits();
    if (g_fail) {
        std::printf("pad_driver_test: %d FAILURES\n", g_fail);
        return 1;
    }
    std::printf("pad_driver_test: OK (0 failures)\n");
    return 0;
}
