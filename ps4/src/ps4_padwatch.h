// ps4/src/ps4_padwatch.h -- [3.5 PS4-KOL] what the PS4 host does about controllers that come, go and return while the app runs.
// Portable (no SDL, no Orbis header): ps4/tests/pad_watch_test.cpp runs it; main_ps4.cpp feeds it twice a second.
//
// The console driver (ps4/patches/sdl_ps4_joystick.c) tells SDL about a pad that appears (SDL_JOYDEVICEADDED) and one whose user logs
// out (SDL_JOYDEVICEREMOVED), and keeps a pad that merely stopped answering (switched off, flat battery, out of range) OPEN, reporting
// a neutral state while it is away: the same SDL joystick, so the same player when it answers again. Two rules sit on top, here:
//   * in a GAME nothing is closed: a pad that is away stands neutral and its player stays where it is; when the pad answers again the
//     game goes on with it, no matter how long it was away (the Party board of the next game shows the player as before);
//   * outside a game (Ana ekran, the Parti board, a room, Ayarlar) a pad that has been away for kDropAfterS seconds is let go like a
//     removed one (the app's pad list and the Parti board's local player for that pad go, as the Switch host does at once on its
//     SW-A3 resync): "pad 1" must always be a pad that works, or the menus could not be driven; the driver announces it again as a new
//     arrival when it answers, and its press joins the party as before ("Kontrolcü eklemek için bir tuşa bas").
// Also here: the login list watch (who is signed in, as places 0..3, never as ids) for the log and for the microphone probe.
#pragma once

#include <cstdint>
#include <cstdio>
#include <iterator>
#include <map>
#include <string>
#include <vector>

namespace blt2::ps4pad {

constexpr double kDropAfterS = 3.0;   // a pad away this long outside a game is let go

// One open pad as the driver reports it right now.
struct PadSnap {
    int id = -1;           // SDL instance id
    int place = -1;        // the pad's user's place in the login list (log text only)
    bool away = false;     // the driver reports the neutral state
};

struct WatchAction {
    enum class Kind { Away, Back, Drop } kind = Kind::Away;
    int id = -1;
    int place = -1;
    double away_s = 0;     // Back / Drop: how long the pad was away
    bool in_game = false;  // Away / Back: a game was running
    std::string line() const {
        char b[200];
        if (kind == Kind::Away)
            std::snprintf(b, sizeof b, "pad id %d (login place %d) is away%s", id, place,
                          in_game ? ": a game is running, it stands neutral and keeps its player" : ": a menu, it is let go if it stays away");
        else if (kind == Kind::Back)
            std::snprintf(b, sizeof b, "pad id %d (login place %d) is back after %.1f s%s", id, place, away_s,
                          in_game ? ": its player plays on" : "");
        else
            std::snprintf(b, sizeof b, "pad id %d (login place %d) let go: away %.1f s outside a game (it comes back as a new arrival)", id, place,
                          away_s);
        return b;
    }
};

class AwayWatch {
public:
    // `pads` = every pad the host holds open; `in_game` = a game's session is running. Returns what changed since the last call.
    // A Drop is returned once; the host closes that pad, which then no longer appears in `pads`.
    std::vector<WatchAction> update(double now_s, const std::vector<PadSnap>& pads, bool in_game) {
        std::vector<WatchAction> out;
        for (const PadSnap& p : pads) {
            auto it = since_.find(p.id);
            if (p.away && it == since_.end()) {
                since_[p.id] = now_s;
                out.push_back({WatchAction::Kind::Away, p.id, p.place, 0, in_game});
            } else if (!p.away && it != since_.end()) {
                out.push_back({WatchAction::Kind::Back, p.id, p.place, now_s - it->second, in_game});
                since_.erase(it);
            } else if (p.away && it != since_.end() && !in_game && now_s - it->second >= kDropAfterS) {
                out.push_back({WatchAction::Kind::Drop, p.id, p.place, now_s - it->second, false});
                since_.erase(it);
            }
        }
        for (auto it = since_.begin(); it != since_.end();) {   // a pad that is not held any more: forgotten
            bool held = false;
            for (const PadSnap& p : pads) held = held || p.id == it->first;
            it = held ? std::next(it) : since_.erase(it);
        }
        return out;
    }
    size_t away_count() const { return since_.size(); }

private:
    std::map<int, double> since_;   // pad id -> when it went away
};

// The login list as places: bit i = a user is signed in at place i of the list (0..3). Ids never leave the program.
struct LoginWatch {
    unsigned mask = 0;
    bool known = false;

    static unsigned mask_of(const int32_t* ids, int n_ids, int32_t invalid = -1) {
        unsigned m = 0;
        for (int i = 0; i < n_ids && i < 4; ++i)
            if (ids[i] != invalid) m |= 1u << i;
        return m;
    }
    static std::string places(unsigned m) {
        std::string s;
        for (int i = 0; i < 4; ++i)
            if (m & (1u << i)) s += (s.empty() ? "" : ",") + std::to_string(i);
        return s.empty() ? "none" : s;
    }
    // "" while nothing changed; else the log text
    std::string update(unsigned now_mask) {
        if (known && now_mask == mask) return std::string();
        const unsigned before = mask;
        const bool first = !known;
        mask = now_mask;
        known = true;
        auto count = [](unsigned m) { int c = 0; for (; m; m &= m - 1) ++c; return c; };
        char b[160];
        if (first)
            std::snprintf(b, sizeof b, "login users: %d at places %s", count(now_mask), places(now_mask).c_str());
        else if (count(now_mask) > count(before))
            std::snprintf(b, sizeof b, "login: a user signed in; now %d at places %s (before: %s)", count(now_mask), places(now_mask).c_str(),
                          places(before).c_str());
        else if (count(now_mask) < count(before))
            std::snprintf(b, sizeof b, "logout: a user signed out; now %d at places %s (before: %s)", count(now_mask), places(now_mask).c_str(),
                          places(before).c_str());
        else
            std::snprintf(b, sizeof b, "login list: users moved; places %s (before: %s)", places(now_mask).c_str(), places(before).c_str());
        return b;
    }
};

// The microphone probe heard a best combination for `best_user` (a login user's id, or the console's system user, which is
// never in the list). After the login list changed: when the best combination belongs to a login user who is gone, or no
// combination was ever heard and a user is signed in who the earlier probe did not know, a new probe is worth its seconds.
// `probe_users` = the ids the last probe tried; `now_users` = the ids in the list now.
inline bool mic_reprobe_wanted(bool probe_done, bool probe_running, bool have_best, int32_t best_user, bool best_is_system_user,
                               const std::vector<int32_t>& probe_users, const std::vector<int32_t>& now_users) {
    if (!probe_done || probe_running) return false;
    auto has = [](const std::vector<int32_t>& v, int32_t x) {
        for (int32_t y : v) if (y == x) return true;
        return false;
    };
    if (have_best) return !best_is_system_user && !has(now_users, best_user);   // the user of the working combination went
    for (int32_t u : now_users)
        if (!has(probe_users, u)) return true;   // nothing worked so far and somebody new is signed in
    return false;
}

}  // namespace blt2::ps4pad
