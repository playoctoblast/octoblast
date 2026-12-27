// ps4/tests/pad_watch_test.cpp -- [3.5 PS4-KOL] host unit test of ps4/src/ps4_padwatch.h: the away rules (in a game nothing is closed, outside a game
// a pad away for 3 s is let go), the login list watch (places, never ids) and the microphone re-probe rule.
//   c++ -std=c++20 -O1 -Wall -Wextra -Ips4/src ps4/tests/pad_watch_test.cpp -o pad_watch_test && ./pad_watch_test
#include "ps4_padwatch.h"

#include <cstdio>

using namespace blt2::ps4pad;

namespace {
int g_fail = 0;
#define CHECK(c)                                                    \
    do {                                                            \
        if (!(c)) {                                                 \
            std::printf("FAIL line %d: %s\n", __LINE__, #c);        \
            ++g_fail;                                               \
        }                                                           \
    } while (0)

PadSnap pad(int id, int place, bool away) {
    PadSnap p;
    p.id = id;
    p.place = place;
    p.away = away;
    return p;
}
bool has(const std::vector<WatchAction>& v, WatchAction::Kind k, int id) {
    for (const auto& a : v)
        if (a.kind == k && a.id == id) return true;
    return false;
}

void test_away_in_game() {
    AwayWatch w;
    CHECK(w.update(0.0, {pad(0, 0, false), pad(1, 1, false)}, true).empty());
    auto a = w.update(0.5, {pad(0, 0, false), pad(1, 1, true)}, true);
    CHECK(a.size() == 1 && a[0].kind == WatchAction::Kind::Away && a[0].id == 1 && a[0].in_game);
    // a game: never let go, however long
    CHECK(w.update(5.0, {pad(0, 0, false), pad(1, 1, true)}, true).empty());
    CHECK(w.update(120.0, {pad(0, 0, false), pad(1, 1, true)}, true).empty());
    auto b = w.update(130.0, {pad(0, 0, false), pad(1, 1, false)}, true);
    CHECK(b.size() == 1 && b[0].kind == WatchAction::Kind::Back && b[0].id == 1 && b[0].away_s > 129.0 && b[0].in_game);
    CHECK(w.away_count() == 0);
}

void test_away_in_menu() {
    AwayWatch w;
    auto a = w.update(0.0, {pad(0, 0, true), pad(1, 1, false)}, false);
    CHECK(a.size() == 1 && a[0].kind == WatchAction::Kind::Away && !a[0].in_game);
    CHECK(w.update(2.5, {pad(0, 0, true), pad(1, 1, false)}, false).empty());   // not yet 3 s
    auto d = w.update(3.0, {pad(0, 0, true), pad(1, 1, false)}, false);
    CHECK(d.size() == 1 && d[0].kind == WatchAction::Kind::Drop && d[0].id == 0 && d[0].away_s >= 3.0);
    // the host closed it: it is not in the list any more, nothing more happens, no stale state
    CHECK(w.update(3.5, {pad(1, 1, false)}, false).empty() && w.away_count() == 0);
    // it comes back later as a NEW arrival (another instance id): nothing here
    CHECK(w.update(10.0, {pad(1, 1, false), pad(2, 0, false)}, false).empty());
    // a short gap in a menu: Away then Back, no Drop
    AwayWatch v;
    v.update(0.0, {pad(0, 0, true)}, false);
    auto b = v.update(1.0, {pad(0, 0, false)}, false);
    CHECK(b.size() == 1 && b[0].kind == WatchAction::Kind::Back && !b[0].in_game);
    CHECK(v.update(9.0, {pad(0, 0, false)}, false).empty());
}

void test_game_ends_while_away() {
    AwayWatch w;
    w.update(0.0, {pad(0, 0, false), pad(1, 1, true)}, true);
    CHECK(w.update(60.0, {pad(0, 0, false), pad(1, 1, true)}, true).empty());   // a game
    // the game ended; the pad has been away for a minute: let go at the next look
    auto d = w.update(60.5, {pad(0, 0, false), pad(1, 1, true)}, false);
    CHECK(d.size() == 1 && d[0].kind == WatchAction::Kind::Drop && d[0].id == 1);
}

void test_two_away_and_back_in_the_other_order() {
    // three pads in a game; pads 1 and 2 go away, 2 returns first, then 1; nothing is closed, each Back names its own pad
    AwayWatch w;
    CHECK(w.update(0.0, {pad(0, 0, false), pad(1, 1, false), pad(2, 2, false)}, true).empty());
    auto a = w.update(1.0, {pad(0, 0, false), pad(1, 1, true), pad(2, 2, true)}, true);
    CHECK(a.size() == 2 && has(a, WatchAction::Kind::Away, 1) && has(a, WatchAction::Kind::Away, 2));
    auto b = w.update(8.0, {pad(0, 0, false), pad(1, 1, true), pad(2, 2, false)}, true);
    CHECK(b.size() == 1 && b[0].kind == WatchAction::Kind::Back && b[0].id == 2);
    auto c = w.update(9.0, {pad(0, 0, false), pad(1, 1, false), pad(2, 2, false)}, true);
    CHECK(c.size() == 1 && c[0].kind == WatchAction::Kind::Back && c[0].id == 1);
    // a fourth pad arrives while another is away: no effect on the rest
    AwayWatch x;
    x.update(0.0, {pad(0, 0, false), pad(1, 1, true)}, true);
    CHECK(x.update(1.0, {pad(0, 0, false), pad(1, 1, true), pad(3, 2, false)}, true).empty());
    CHECK(x.away_count() == 1);
}

void test_pad_vanishes() {
    AwayWatch w;
    w.update(0.0, {pad(5, 0, true)}, true);
    CHECK(w.away_count() == 1);
    w.update(1.0, {}, true);   // closed by a logout: forgotten
    CHECK(w.away_count() == 0);
    // text of the actions carries places, not ids of users
    WatchAction a;
    a.kind = WatchAction::Kind::Drop;
    a.id = 7;
    a.place = 2;
    a.away_s = 3.2;
    CHECK(a.line().find("login place 2") != std::string::npos && a.line().find("let go") != std::string::npos);
}

void test_login_watch() {
    LoginWatch lw;
    const int32_t one[4] = {1234, -1, -1, -1}, two[4] = {1234, 5678, -1, -1}, moved[4] = {-1, 5678, -1, -1};
    CHECK(LoginWatch::mask_of(one, 4) == 1u && LoginWatch::mask_of(two, 4) == 3u && LoginWatch::mask_of(moved, 4) == 2u);
    std::string t = lw.update(LoginWatch::mask_of(one, 4));
    CHECK(t == "login users: 1 at places 0");
    CHECK(lw.update(LoginWatch::mask_of(one, 4)).empty());
    t = lw.update(LoginWatch::mask_of(two, 4));
    CHECK(t.find("a user signed in") != std::string::npos && t.find("places 0,1") != std::string::npos);
    t = lw.update(LoginWatch::mask_of(moved, 4));
    CHECK(t.find("signed out") != std::string::npos && t.find("places 1") != std::string::npos);
    CHECK(lw.update(0).find("none") != std::string::npos);
    // no id ever appears in a line
    CHECK(t.find("1234") == std::string::npos && t.find("5678") == std::string::npos);
}

void test_mic_reprobe() {
    const std::vector<int32_t> probed = {11}, now_two = {11, 22}, now_other = {22};
    // never while one runs or before one finished
    CHECK(!mic_reprobe_wanted(false, false, false, 0, false, probed, now_two));
    CHECK(!mic_reprobe_wanted(true, true, false, 0, false, probed, now_two));
    // no combination ever worked and somebody new is signed in: probe again
    CHECK(mic_reprobe_wanted(true, false, false, 0, false, probed, now_two));
    // nothing new: no
    CHECK(!mic_reprobe_wanted(true, false, false, 0, false, probed, probed));
    // a working combination of the system user is never touched by a login change
    CHECK(!mic_reprobe_wanted(true, false, true, 0xFF, true, probed, now_two));
    CHECK(!mic_reprobe_wanted(true, false, true, 0xFF, true, probed, {}));
    // a working combination of a login user who is still signed in: left alone, a new user does not matter
    CHECK(!mic_reprobe_wanted(true, false, true, 11, false, probed, now_two));
    // the working combination's user signed out: probe again
    CHECK(mic_reprobe_wanted(true, false, true, 11, false, probed, now_other));
}
}  // namespace

int main() {
    test_away_in_game();
    test_away_in_menu();
    test_game_ends_while_away();
    test_two_away_and_back_in_the_other_order();
    test_pad_vanishes();
    test_login_watch();
    test_mic_reprobe();
    if (g_fail) {
        std::printf("pad_watch_test: %d FAILURES\n", g_fail);
        return 1;
    }
    std::printf("pad_watch_test: OK (0 failures)\n");
    return 0;
}
