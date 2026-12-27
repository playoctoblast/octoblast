// app20/session/auto_walk.cpp -- [v3.1 REC-AUTO] see auto_walk.h.
#include "session/auto_walk.h"

#include <algorithm>
#include <cstdio>

#include "session/v22_ram.h"

namespace blt2::session::walk {

namespace {

uint32_t ram_u32(const uint8_t* ram, uint32_t size, uint32_t a) {
  const uint32_t m = size - 1u;
  return uint32_t(ram[a & m]) | (uint32_t(ram[(a + 1) & m]) << 8) | (uint32_t(ram[(a + 2) & m]) << 16) |
         (uint32_t(ram[(a + 3) & m]) << 24);
}

std::string hex2(uint32_t v) {
  char b[16];
  std::snprintf(b, sizeof b, "0x%02x", unsigned(v));
  return b;
}

std::string hex4(uint32_t v) {
  char b[16];
  std::snprintf(b, sizeof b, "0x%04x", unsigned(v));
  return b;
}

const char* role_name(Role r) { return r == Role::Client ? "client" : r == Role::Menu ? "menu" : "host"; }

}  // namespace

View read_view(const uint8_t* ram, uint32_t size) {
  View v;
  if (ram == nullptr || size != v22::kRamSize) return v;
  v.scene = ram_u32(ram, size, v22::kSceneCur);
  v.pending = ram_u32(ram, size, v22::kScenePending);
  const v22::GuardScreen g = v22::read_guard(ram, size);
  v.host_recruiting = g.active && g.host;
  v.client_waiting = g.active && !g.host;
  return v;
}

void AutoWalk::configure(Role role, Version version, const C1Gaps& gaps, bool c2, const C2Gaps& c2gaps) {
  *this = AutoWalk();
  if (role == Role::Menu && !(version == Version::C1 && c2)) {   // [KUCUK-4] only by the fades; else the boot as before
    lines_.push_back("[walk] menu: off (the intro skip needs C1+C2; BLT2_WALK_C1=0 / BLT2_WALK_C2=0 set): the boot runs as before");
    role = Role::Off;
  }
  role_ = role;
  version_ = version;
  gaps_ = gaps;
  stage_ = role == Role::Off ? Stage::Off : Stage::Boot;
  turbo_on_ = role != Role::Off && version == Version::C1;
  c2_ = role != Role::Off && version == Version::C1 && c2 ? C2Step::Logos : C2Step::Off;   // [v3.1 SWBOOT-C2]
  c2gaps_ = c2gaps;
  if (role != Role::Off && version == Version::Walk10) {
    lines_.push_back(std::string("[walk] ") + role_name(role) +
                     ": auto walk on (title and Battle Mode on DS frames 1200-1561 as 1.0; then the battle menu by "
                     "the game's state, REC-AUTO)");
  } else if (role == Role::Menu) {   // [KUCUK-4]
    lines_.push_back("[walk] menu: intro skip on (C2: the opening animation and the title by the game's fade state under the boot "
                     "fast-forward; done on Select Mode, the player chooses; ruling 255)");
  } else if (c2_ == C2Step::Logos) {
    lines_.push_back(std::string("[walk] ") + role_name(role) +
                     ": auto walk on (C1+C2: the opening animation, the title and Select Mode by the game's fade state "
                     "(1.0's frames 1200-1561 if the fades are not seen); then the battle menus by the game's fade state, "
                     "the boot fast-forward until the game's WM session starts; BLT2_WALK_C2=0 / the NRO token noc2: C1 "
                     "alone; BLT2_WALK_C1=0 / walk10: the 1.0 walk)");
  } else if (role != Role::Off) {
    lines_.push_back(std::string("[walk] ") + role_name(role) +
                     ": auto walk on (C1: title and Battle Mode on DS frames 1200-1561 as 1.0; then the battle menus by "
                     "the game's fade state, the boot fast-forward until the game's WM session starts; BLT2_WALK_C1=0 / "
                     "the NRO token walk10: the 1.0 walk)");
  }
}

void AutoWalk::log(uint64_t frame, const std::string& what) {
  lines_.push_back(std::string("[walk] ") + role_name(role_) + ": " + what + " (frame " + std::to_string(frame) + ")");
}

// 1.0 frontend.cpp step_auto_battle_inputs, the boot part, unchanged
Input AutoWalk::boot_input(uint64_t frame) {
  struct Boot {
    uint64_t at;
    uint16_t keys;
    uint16_t tx, ty;
    const char* what;
  };
  static const Boot kBoot[4] = {
      {1200, uint16_t(kKeyA | kKeyStart), 128, 96, "step 1: A+START and a touch (title)"},
      {1360, uint16_t(kKeyA | kKeyStart), 128, 96, "step 2: A+START and a touch (title)"},
      {1450, 0, 196, 96, "step 3: touch Battle Mode"},
      {1550, 0, 196, 96, "step 4: touch Battle Mode again"},
  };
  Input in;
  for (int i = 0; i < 4; ++i) {
    const Boot& b = kBoot[i];
    if (frame < b.at || frame >= b.at + kPressFrames) continue;
    in.keys = b.keys;
    in.touch = true;
    in.tx = b.tx;
    in.ty = b.ty;
    if (boot_logged_ <= i) {
      boot_logged_ = i + 1;
      log(frame, b.what);
    }
  }
  return in;
}

void AutoWalk::watch_menu(uint64_t frame, const View& v, uint64_t human, Input& in) {
  if (recovering_ && human != human_at_) {
    if (v.scene == kSceneError) {
      // [v3.5 AUTOWALK RA-3] a key on the error screen is the player dismissing it, which is what the walk's own A does:
      // the walk goes on to the menu instead of leaving the rest of the way to the player
      human_at_ = human;
      log(frame, "the player pressed a key on the error screen: the walk goes on");
    } else {
      log(frame, "the player pressed a key: the walk leaves the menus to the player");
      stage_ = Stage::Stopped;
      return;
    }
  }
  const bool nothing_pending = v.pending == kSceneNothing;
  // the battle Main Menu: kMenuStable frames in a row
  if (v.scene == kSceneMenu && nothing_pending) {
    if (++stable_ >= kMenuStable) {
      menu_at_ = frame;
      if (version_ == Version::Walk10)   // C1 presses relative to the menu's fade, never on 1.0's frames
        shift_ = menu_at_ + kMenuSettle > kDownAt ? menu_at_ + kMenuSettle - kDownAt : 0;
      stage_ = Stage::Menu;
      std::string what = "battle menu up (scene 0x01)";
      if (shift_ > 0) {
        what += "; the menu presses move " + std::to_string(shift_) + " frames past 1.0's";
        if (!recovering_) {
          recovering_ = true;
          human_at_ = human;
        }
      }
      log(frame, what);
    }
    return;
  }
  stable_ = 0;
  if (v.scene == kSceneError && nothing_pending) {
    if (error_seen_ == 0) {
      error_seen_ = frame;
      error_next_ = frame + kErrorSettle;
      log(frame, "the game shows its error screen (scene 0x0D; after a session cut short in the game's save it reads "
                 "its save-corrupted message): A follows");
      if (!recovering_) {
        recovering_ = true;
        human_at_ = human;
      }
    }
    if (frame >= error_next_ && frame >= error_until_ && error_tries_ < kErrorTries) {
      ++error_tries_;
      error_until_ = frame + kPressFrames;
      error_next_ = error_until_ + kErrorRetry;
      log(frame, "A on the error screen, try " + std::to_string(error_tries_) + " of " + std::to_string(kErrorTries));
    }
    if (frame < error_until_) in.keys = kKeyA;
  } else if (v.scene != last_scene_ && menu_logged_ < 8) {
    // the screens on the way (0x00 before the battle overlay, 0x23 a fresh save's new profile, 0x0D going): logged
    last_scene_ = v.scene;
    ++menu_logged_;
    log(frame, "waiting for the battle menu: scene " + hex2(v.scene) + ", pending " + hex2(v.pending));
  }
  if (frame >= kMenuDeadline) {
    log(frame, "the battle menu did not come (scene " + hex2(v.scene) + ", pending " + hex2(v.pending) +
                   "): the walk stops; walk to the room by hand");
    stage_ = Stage::Stopped;
    in = Input{};
  }
}

Input AutoWalk::menu_input(uint64_t frame, const View& v) {
  struct Press {
    uint64_t at;
    uint16_t keys;
    const char* what;
  };
  const bool host = role_ == Role::Host;
  const Press kHost[3] = {{kDownAt, kKeyDown, "step 5: DOWN (Multiplayer)"},
                          {kMenuAAt, kKeyA, "step 6: A (Multiplayer)"},
                          {kHostAAt, kKeyA, "step 7: A (Recruit)"}};
  const Press kClient[4] = {{kDownAt, kKeyDown, "step 5: DOWN (Multiplayer)"},
                            {kMenuAAt, kKeyA, "step 6: A (Multiplayer)"},
                            {kClientDownAt, kKeyDown, "step 7: DOWN (Join)"},
                            {kClientAAt, kKeyA, "step 8: A (Join)"}};
  const Press* p = host ? kHost : kClient;
  const int n = host ? 3 : 4;
  Input in;
  for (int i = 0; i < n; ++i) {
    const uint64_t at = p[i].at + shift_;
    if (frame < at || frame >= at + kPressFrames) continue;
    in.keys = p[i].keys;
    if (menu_logged_ < 100 + i + 1) {   // 100+: the menu presses (below 100: the waiting lines)
      menu_logged_ = 100 + i + 1;
      log(frame, p[i].what);
    }
  }
  if (done_logged_) return in;
  if (host && v.host_recruiting) {
    done_logged_ = true;
    stage_ = Stage::Done;
    log(frame, "Recruiting is open: the walk is done");
  } else if (!host && v.client_waiting) {
    done_logged_ = true;
    stage_ = Stage::Done;
    log(frame, "in a room, waiting for the host: the walk is done");
  } else {
    // the client joins in the session's join window (emu_session autojoin, up to frame 6000 + the shift)
    const uint64_t give_up = host ? kHostAAt + shift_ + kPressFrames + kDoneGrace : 6000 + shift_ + kDoneGrace;
    if (frame >= give_up) {
      done_logged_ = true;
      log(frame, std::string(host ? "Recruiting is not open" : "not in a room") + " after the last press (scene " +
                     hex2(v.scene) + ", pending " + hex2(v.pending) + "): the walk is over; go on by hand");
    }
  }
  return in;
}

// [v3.1 SWBOOT-C1] the battle menus by the game's fade state (auto_walk.h). Every decision reads the view after the
// frame before `frame`; a press is held kPressFrames frames from its frame.
void AutoWalk::c1_stop(uint64_t frame, const std::string& why) {
  log(frame, why + ": the walk stops; walk to the room by hand");
  stage_ = Stage::Stopped;
}

Input AutoWalk::c1_menu_input(uint64_t frame, const View& v) {
  const bool host = role_ == Role::Host;
  const bool clear = bright_clear(v.bright_a) && bright_clear(v.bright_b);
  if (stage_ == Stage::Menu && !done_logged_) {
    // the Main Menu's fade-in (from white) over -> its DOWN; no fade seen -> REC-AUTO's settle
    if (down_at_ == 0) {
      if (clear) {
        fade_done_ = frame;
        down_at_ = std::max(frame + gaps_.down_after_fade, menu_at_ + kC1DownFloor);
        log(frame, "the menu's fade-in is over: DOWN at frame " + std::to_string(down_at_));
      } else if (frame >= menu_at_ + kC1FadeWait) {
        down_at_ = frame;
        log(frame, "the menu's fade-in did not end (brightness " + hex2(v.bright_a) + "/" + hex2(v.bright_b) +
                       "): DOWN now");
      }
      if (down_at_ != 0) a_at_ = down_at_ + gaps_.a_after_down;
    }
    // the Multiplayer A opens a screen: a fade within kC1TakeWindow, then the Multiplayer menu's fade-in over
    if (a_at_ != 0 && a_taken_ == 0 && frame > a_at_) {
      if (!clear) {
        a_taken_ = frame;
        log(frame, "the A was taken: the screen fades");
      } else if (frame > a_at_ + kC1TakeWindow) {
        if (a_tries_ < kC1Retries) {   // [v3.5 AUTOWALK C1-1] the press was lost: again
          ++a_tries_;
          a_at_ = frame;
          log(frame, "the A (Multiplayer) was not taken: pressing again (try " + std::to_string(a_tries_ + 1) + " of " +
                         std::to_string(kC1Retries + 1) + ")");
        } else {
          c1_stop(frame, "the A (Multiplayer) was not taken (no fade within " + std::to_string(kC1TakeWindow) +
                             " frames, " + std::to_string(kC1Retries + 1) + " presses)");
          return Input{};
        }
      }
    }
    if (a_taken_ != 0 && mp_clear_ == 0) {
      if (clear) {
        mp_clear_ = frame;
        if (host) {
          final_plan_ = mp_clear_ + gaps_.after_mp_fade;
        } else {
          jdown_at_ = mp_clear_ + gaps_.after_mp_fade;
          final_plan_ = jdown_at_ + gaps_.join_a_after_down;
        }
        log(frame, std::string("the Multiplayer menu is up (its fade-in is over): ") + (host ? "A" : "DOWN") +
                       " at frame " + std::to_string(host ? final_plan_ : jdown_at_));
      } else if (frame > a_at_ + kC1MpWait) {
        c1_stop(frame, "the Multiplayer menu did not come (brightness " + hex2(v.bright_a) + "/" + hex2(v.bright_b) + ")");
        return Input{};
      }
    }
    // the Recruit / Join A: after the profile-name rule wrote the app's name (it runs once per presented step, so up to
    // ~48 frames after the profile is valid in the fast-forward), at most kC1NamerWait late
    if (final_plan_ != 0 && final_at_ == 0 && frame >= final_plan_) {
      if (v.namer_waiting && frame < final_plan_ + kC1NamerWait) {
        if (!namer_logged_) {
          namer_logged_ = true;
          log(frame, "the profile name is not written yet: the A waits for it");
        }
      } else {
        final_at_ = frame;
        if (namer_logged_)
          log(frame, v.namer_waiting ? "the profile name did not come in time: the A goes now" : "the profile name is written");
      }
    }
    if (final_at_ != 0 && final_taken_ == 0 && frame > final_at_) {
      if (!clear) {
        final_taken_ = frame;
        log(frame, "the A was taken: the screen fades");
      } else if (frame > final_at_ + kC1TakeWindow) {
        if (final_tries_ < kC1Retries) {   // [v3.5 AUTOWALK C1-1] the press was lost: again
          ++final_tries_;
          final_at_ = frame;
          log(frame, std::string("the A (") + (host ? "Recruit" : "Join") + ") was not taken: pressing again (try " +
                         std::to_string(final_tries_ + 1) + " of " + std::to_string(kC1Retries + 1) + ")");
        } else {
          c1_stop(frame, std::string("the A (") + (host ? "Recruit" : "Join") + ") was not taken (no fade within " +
                             std::to_string(kC1TakeWindow) + " frames, " + std::to_string(kC1Retries + 1) + " presses)");
          return Input{};
        }
      }
    }
  }
  // the presses, each held kPressFrames frames (a press under way also finishes after the walk is done)
  Input in;
  auto held = [&](uint64_t at) { return at != 0 && frame >= at && frame < at + kPressFrames; };
  auto say = [&](int i, const char* what) {
    if (menu_logged_ < 100 + i + 1) {   // 100+: the menu presses (below 100: the waiting lines)
      menu_logged_ = 100 + i + 1;
      log(frame, what);
    }
  };
  if (held(down_at_)) { in.keys = kKeyDown; say(0, "step 5: DOWN (Multiplayer)"); }
  if (held(a_at_)) { if (!((drop_ & kDropMpA) && a_tries_ == 0)) in.keys = kKeyA; say(1, "step 6: A (Multiplayer)"); }
  if (!host && held(jdown_at_)) {
    if (!(drop_ & kDropJoinDown)) in.keys = kKeyDown;
    say(2, "step 7: DOWN (Join)");
  }
  if (held(final_at_)) {
    if (!((drop_ & kDropFinalA) && final_tries_ == 0)) in.keys = kKeyA;
    say(host ? 2 : 3, host ? "step 7: A (Recruit)" : "step 8: A (Join)");
  }
  if (done_logged_ || stage_ != Stage::Menu) return in;
  if (host && v.host_recruiting) {
    done_logged_ = true;
    stage_ = Stage::Done;
    log(frame, "Recruiting is open: the walk is done");
  } else if (!host && v.client_waiting) {
    done_logged_ = true;
    stage_ = Stage::Done;
    log(frame, "in a room, waiting for the host: the walk is done");
  } else if (!host && v.host_recruiting) {
    c1_stop(frame, "the game opened Recruiting, not the room list (the DOWN to Join was not taken)");
    return Input{};
  } else if (host && v.client_waiting) {
    c1_stop(frame, "the game joined a room instead of opening Recruiting");
    return Input{};
  } else if (final_at_ != 0) {
    // the client joins in the session's join window (emu_session autojoin, up to frame 6000)
    const uint64_t give_up = host ? final_at_ + kPressFrames + kDoneGrace : 6000 + kDoneGrace;
    if (frame >= give_up) {
      done_logged_ = true;
      log(frame, std::string(host ? "Recruiting is not open" : "not in a room") + " after the last press (scene " +
                     hex2(v.scene) + ", pending " + hex2(v.pending) + "): the walk is over; go on by hand");
    }
  }
  return in;
}

// C1's fast-forward latch: off for good at the first of: the WM session active, the walk done, stopped or given up
void AutoWalk::c1_latch(uint64_t frame, const View& v) {
  if (v.wm_active && wm_at_ == 0) wm_at_ = frame;
  if (!turbo_on_) return;
  const char* why = v.wm_active ? "the game's WM session started"
                    : stage_ == Stage::Done ? "the walk is done"
                    : stage_ == Stage::Stopped ? "the walk stopped"
                    : done_logged_ ? "the walk gave up"
                    : nullptr;
  if (why == nullptr) return;
  turbo_on_ = false;
  log(frame, std::string("the boot fast-forward ends: ") + why);
}

// [v3.1 SWBOOT-C2] the boot screens by the fade state (auto_walk.h). Every decision reads the view after the frame before
// `frame`; a press is held kPressFrames frames from its frame and goes only on the screen its step confirmed, once.
void AutoWalk::c2_stop(uint64_t frame, const std::string& why) {
  c2_ = C2Step::Stopped;
  log(frame, "C2: " + why + ": the walk stops; walk to the room by hand");
  stage_ = Stage::Stopped;
}

Input AutoWalk::c2_input(uint64_t frame, const View& v) {
  const Tone a = tone(v.bright_a), b = tone(v.bright_b);
  const bool white = a == Tone::White && b == Tone::White;
  const bool black = a == Tone::Black && b == Tone::Black;
  const bool clear = a == Tone::Clear && b == Tone::Clear;
  auto is_w = [](Tone t) { return t == Tone::ToWhite || t == Tone::White; };
  auto is_k = [](Tone t) { return t == Tone::ToBlack || t == Tone::Black; };
  const bool to_white = (is_w(a) || is_w(b)) && !is_k(a) && !is_k(b);   // a fade to white (or white) on a screen
  const bool to_black = (is_k(a) || is_k(b)) && !is_w(a) && !is_w(b);
  const std::string tones = "brightness " + hex4(v.bright_a) + "/" + hex4(v.bright_b);
  // the boot screens keep both scene words at 0 (the battle overlay sets 0x01 after Select Mode's white): anything else
  // (Story mode, which reads the save, ...) is a screen this walk never presses on
  if (c2_ >= C2Step::Intro && c2_ <= C2Step::SelectOut && (v.scene != 0 || v.pending != 0)) {
    c2_stop(frame, "the game left its boot screens (scene " + hex2(v.scene) + ", pending " + hex2(v.pending) + ")");
    return Input{};
  }
  switch (c2_) {
    case C2Step::Logos:
      if (a == Tone::White) {
        if (frame >= kC2WatchFrom) ++c2_white_run_;
      } else {
        if (c2_white_run_ >= kC2WhiteRun && (a == Tone::ToWhite || a == Tone::Clear)) {
          c2_ = C2Step::Intro;
          c2_intro_at_ = frame + c2gaps_.intro;
          log(frame, "C2: the opening animation fades up from the logos' white (" + tones + "): A+START at frame " +
                         std::to_string(c2_intro_at_));
        }
        c2_white_run_ = 0;
      }
      if (c2_ == C2Step::Logos && frame >= kC2ArmBy && role_ == Role::Menu) {   // [KUCUK-4] nothing pressed: the boot as before
        c2_ = C2Step::Disarmed;
        stage_ = Stage::Stopped;
        log(frame, "C2: the opening animation was not seen (" + tones + "): no intro skip; the walk stops, nothing was pressed");
        break;
      }
      if (c2_ == C2Step::Logos && frame >= kC2ArmBy) {
        c2_ = C2Step::Disarmed;   // nothing pressed yet: 1.0's boot frames from here
        log(frame, "C2: the opening animation was not seen (" + tones + "): the title and Battle Mode on 1.0's frames "
                   "1200-1561");
      }
      break;
    case C2Step::Intro:
      if (frame <= c2_intro_at_) break;   // the view of the frame before the press
      if (white) {
        c2_ = C2Step::Title;
        c2_from_ = frame;
        log(frame, "C2: the opening animation was skipped (white): the title comes");
      } else if (to_black) {
        c2_stop(frame, "the screen fades to black after the press on the opening animation (" + tones + ")");
      } else if (frame >= c2_intro_at_ + kC2IntroWhite) {
        if (c2_intro_tries_ < kC2Retries) {   // [v3.5 AUTOWALK C2-1] the press was lost: again
          ++c2_intro_tries_;
          c2_intro_at_ = frame;
          log(frame, "C2: the press on the opening animation was not taken: A+START again (try " +
                         std::to_string(c2_intro_tries_ + 1) + " of " + std::to_string(kC2Retries + 1) + ")");
        } else {
          c2_stop(frame, "the press on the opening animation was not taken (no white within " + std::to_string(kC2IntroWhite) +
                             " frames, " + std::to_string(kC2Retries + 1) + " presses; " + tones + ")");
        }
      }
      break;
    case C2Step::Title:
      if (clear) {
        c2_ = C2Step::TitleOut;
        c2_title_at_ = frame + c2gaps_.title;
        c2_fading_ = false;
        log(frame, "C2: the title is up (its fade-in is over): A+START at frame " + std::to_string(c2_title_at_));
      } else if (to_black) {
        c2_stop(frame, "the screen fades to black before the title (" + tones + ")");
      } else if (frame >= c2_from_ + kC2TitleWait) {
        c2_stop(frame, "the title did not come (no fade-in from white within " + std::to_string(kC2TitleWait) + " frames; " +
                           tones + ")");
      }
      break;
    case C2Step::TitleOut:
      if (frame <= c2_title_at_) {
        if (!clear) c2_stop(frame, "the title changed before its press (" + tones + ")");
        break;
      }
      if (!c2_fading_) {
        if (to_black) {
          c2_fading_ = true;
          log(frame, "C2: the title press was taken: the screen fades to black");
        } else if (to_white) {
          c2_stop(frame, "the screen fades to white after the title press, not to black (" + tones + ")");
          break;
        } else if (frame > c2_title_at_ + kC2TakeWindow) {
          if (c2_title_tries_ < kC2Retries && clear) {   // [v3.5 AUTOWALK C2-1] the press was lost (the title still up): again
            ++c2_title_tries_;
            c2_title_at_ = frame;
            log(frame, "C2: the press on the title was not taken: A+START again (try " + std::to_string(c2_title_tries_ + 1) +
                           " of " + std::to_string(kC2Retries + 1) + ")");
            break;
          }
          c2_stop(frame, "the press on the title was not taken (no fade to black within " + std::to_string(kC2TakeWindow) +
                             " frames, " + std::to_string(c2_title_tries_ + 1) + " presses; " + tones + ")");
          break;
        }
      }
      if (c2_fading_) {
        if (black) {
          c2_ = C2Step::Select;
          c2_from_ = frame;
          log(frame, "C2: black after the title: Select Mode comes");
        } else if (to_white) {
          c2_stop(frame, "the screen fades to white after the title press, not to black (" + tones + ")");
        } else if (frame > c2_title_at_ + kC2TitleBlack) {
          c2_stop(frame, "the screen did not reach black after the title press (" + tones + ")");
        }
      }
      break;
    case C2Step::Select:
      if (c2_tap1_at_ == 0 && clear && role_ == Role::Menu) {   // [KUCUK-4] the game's own menu is up: done, no tap
        c2_ = C2Step::Done;
        c2_done_at_ = frame;
        stage_ = Stage::Done;
        done_logged_ = true;
        log(frame, "C2: Select Mode is up (its fade-in is over): the walk is done; the player chooses");
        break;
      }
      if (c2_tap1_at_ == 0) {
        if (clear) {
          c2_tap1_at_ = frame + c2gaps_.tap1;
          c2_tap2_at_ = c2_tap1_at_ + c2gaps_.tap2;
          log(frame, "C2: Select Mode is up (its fade-in is over): touch Battle Mode at frames " +
                         std::to_string(c2_tap1_at_) + " and " + std::to_string(c2_tap2_at_));
        } else if (to_white) {
          c2_stop(frame, "the screen fades to white before Select Mode (" + tones + ")");
        } else if (frame >= c2_from_ + kC2SelectWait) {
          c2_stop(frame, "Select Mode did not come (no fade-in from black within " + std::to_string(kC2SelectWait) +
                             " frames; " + tones + ")");
        }
        break;
      }
      if (frame <= c2_tap1_at_) {
        if (!clear) c2_stop(frame, "Select Mode changed before the tap (" + tones + ")");
        break;
      }
      if (to_black || (!clear && !to_white)) {
        c2_stop(frame, "the screen does not fade to white after the Battle Mode tap (" + tones + ")");
        break;
      }
      if (frame < c2_tap2_at_) break;
      // the second tap only on the unchanged Select Mode (a save whose cursor was on Battle Mode opens it on the first)
      c2_ = C2Step::SelectOut;
      c2_fading_ = to_white;
      if (to_white) {
        c2_last_tap_ = c2_tap1_at_;
        c2_tap2_at_ = 0;
        log(frame, "C2: Battle Mode opened on the first tap (the screen fades to white): no second tap");
      } else {
        c2_last_tap_ = c2_tap2_at_;
      }
      break;
    case C2Step::SelectOut:
      if (frame <= c2_last_tap_) break;
      if (to_black || (!clear && !to_white)) {
        c2_stop(frame, "the screen does not fade to white after the Battle Mode tap (" + tones + ")");
        break;
      }
      if (!c2_fading_) {
        if (to_white) {
          c2_fading_ = true;
          log(frame, "C2: the tap was taken: the screen fades to white");
        } else if (frame > c2_last_tap_ + kC2TapTake) {
          if (c2_tap_tries_ < kC2Retries && clear) {   // [v3.5 AUTOWALK C2-1] the taps were lost (Select Mode still up): again
            ++c2_tap_tries_;
            // the pair again (a lost first tap makes the second one the game's first): a first tap that opens Battle
            // Mode leaves the second one on a fading screen
            c2_tap1_at_ = frame;
            c2_tap2_at_ = c2_last_tap_ = frame + c2gaps_.tap2;
            log(frame, "C2: the Battle Mode tap was not taken: touching again (try " + std::to_string(c2_tap_tries_ + 1) + " of " +
                           std::to_string(kC2Retries + 1) + ")");
            break;
          }
          c2_stop(frame, "the Battle Mode tap was not taken (no fade to white within " + std::to_string(kC2TapTake) +
                             " frames; " + tones + ")");
          break;
        }
      }
      if (c2_fading_ && white) {
        c2_ = C2Step::Done;
        c2_done_at_ = frame;
        log(frame, "C2: Battle Mode opens (white): the battle menu comes next");
      } else if (c2_fading_ && frame > c2_last_tap_ + kC2TapWhite) {
        c2_stop(frame, "the screen did not reach white after the Battle Mode tap (" + tones + ")");
      }
      break;
    default:
      break;
  }
  if (stage_ == Stage::Stopped) return Input{};
  // the presses: 1.0's own keys and touch points (step_auto_battle_inputs), on the screens confirmed above
  Input in;
  auto held = [&](uint64_t at) { return at != 0 && frame >= at && frame < at + kPressFrames; };
  auto say = [&](int i, const char* what) {
    if (boot_logged_ <= i) {
      boot_logged_ = i + 1;
      log(frame, what);
    }
  };
  if (held(c2_intro_at_) && !((drop_ & kDropIntro) && c2_intro_tries_ == 0)) {
    in.keys = uint16_t(kKeyA | kKeyStart), in.touch = true, in.tx = 128, in.ty = 96;
    say(0, "step 1: A+START and a touch (the opening animation, C2)");
  }
  if (held(c2_title_at_) && !((drop_ & kDropTitle) && c2_title_tries_ == 0)) {
    in.keys = uint16_t(kKeyA | kKeyStart), in.touch = true, in.tx = 128, in.ty = 96;
    say(1, "step 2: A+START and a touch (title, C2)");
  }
  if (held(c2_tap1_at_) && !((drop_ & kDropTap) && c2_tap_tries_ == 0)) {
    in.keys = 0, in.touch = true, in.tx = 196, in.ty = 96;
    say(2, "step 3: touch Battle Mode (C2)");
  }
  if (held(c2_tap2_at_) && !((drop_ & kDropTap) && c2_tap_tries_ == 0)) {
    in.keys = 0, in.touch = true, in.tx = 196, in.ty = 96;
    say(3, "step 4: touch Battle Mode again (C2)");
  }
  return in;
}

Input AutoWalk::step(uint64_t frame, const View& v, uint64_t human) {
  lines_.clear();
  Input in;
  bool boot_over = false;
  switch (stage_) {
    case Stage::Off:
    case Stage::Stopped:
      return in;
    case Stage::Boot:
      // [v3.1 SWBOOT-C2] C2 presses the boot screens by their fades and hands over to WaitMenu on Select Mode's white;
      // off (or disarmed: the fades not seen) the boot steps are 1.0's frames 1200-1561
      if (c2_ != C2Step::Off && c2_ != C2Step::Disarmed) {
        in = c2_input(frame, v);
        if (stage_ == Stage::Stopped || stage_ == Stage::Done) break;   // [KUCUK-4] Done: the menu walk ends on Select Mode
        boot_over = c2_ == C2Step::Done;
      }
      if (c2_ == C2Step::Off || c2_ == C2Step::Disarmed) {
        boot_over = frame >= kMenuWatchFrom;
        if (!boot_over) in = boot_input(frame);
      }
      if (!boot_over) break;
      stage_ = Stage::WaitMenu;
      if (version_ == Version::C1 && !recovering_) {   // C1 never presses on 1.0's frames: a player's key takes over
        recovering_ = true;
        human_at_ = human;
      }
      [[fallthrough]];
    case Stage::WaitMenu:
      watch_menu(frame, v, human, in);
      break;
    case Stage::Menu:
    case Stage::Done:
      if (role_ == Role::Menu) break;   // [KUCUK-4] nothing after Select Mode
      if (recovering_ && human != human_at_ && stage_ == Stage::Menu) {
        log(frame, "the player pressed a key: the walk leaves the menus to the player");
        stage_ = Stage::Stopped;
        break;
      }
      in = version_ == Version::C1 ? c1_menu_input(frame, v) : menu_input(frame, v);
      break;
  }
  if (version_ == Version::C1) c1_latch(frame, v);
  return in;
}

bool AutoWalk::client_join_open(uint64_t frame) const {
  if (version_ == Version::C1)
    return role_ == Role::Client && (stage_ == Stage::Menu || stage_ == Stage::Done) && final_at_ != 0 &&
           frame >= final_at_ + kPressFrames;
  return role_ == Role::Client && (stage_ == Stage::Menu || stage_ == Stage::Done) &&
         frame >= kClientAAt + shift_ + kPressFrames;
}

const char* to_string(AutoWalk::Stage s) {
  switch (s) {
    case AutoWalk::Stage::Off: return "off";
    case AutoWalk::Stage::Boot: return "boot";
    case AutoWalk::Stage::WaitMenu: return "wait_menu";
    case AutoWalk::Stage::Menu: return "menu";
    case AutoWalk::Stage::Done: return "done";
    case AutoWalk::Stage::Stopped: return "stopped";
  }
  return "?";
}

const char* to_string(Version v) { return v == Version::C1 ? "C1" : "1.0"; }

}  // namespace blt2::session::walk
