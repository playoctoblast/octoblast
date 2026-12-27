// app20/tests/app_tests/test_n_cila.cpp -- [3.7 N-CILA] the pure rules of docs/v37/N-CILA.md (app/durum_rules.h): whom the held OK waits
// for (R-DURUM-1, REV-1) and when a newcomer stops waiting for a state nobody sends (N-HOSTDONUS KI-2). Synthetic times only.
#include <map>

#include "app/durum_rules.h"
#include "test_main.h"

using namespace blt2::durum_rules;

TEST(n_cila_the_held_ok_names_who_waits_longest) {
  const double J = 1000.0;
  CHECK_EQ(held_for({}, J), -1);
  CHECK_EQ(held_for({{3, J - 200}}, J), 3);                      // granted during the round
  CHECK_EQ(held_for({{5, J + 2}}, J), 5);
  CHECK_EQ(held_for({{1, J + 20}, {4, J + 5}}, J), 4);           // a lower index that came later does not take the card over (REV-1)
  CHECK_EQ(held_for({{1, J + 20}, {4, J - 90}, {6, J}}, J), 4);
}

TEST(n_cila_a_grant_after_the_relays_minute_does_not_hold_the_ok) {
  const double J = 1000.0;
  CHECK_EQ(held_for({{2, J + 59.9}}, J), 2);
  CHECK_EQ(held_for({{2, J + 60.0}}, J), -1);                    // R-DURUM-1: the relay waits for the next round's J with it
  CHECK_EQ(held_for({{2, J + 63.0}, {5, J + 10}}, J), 5);
  // so whatever is held shows seconds left for as long as the relay can still take the newcomer into this round
  for (double t = J + 60; t < J + 70; t += 0.5) CHECK(!ok_hold(t, J, true, held_for({{2, t}}, J) >= 0).on);
}

TEST(n_cila_no_sender_is_a_verdict_after_fifteen_seconds) {
  NoSender s;
  int looks = 0;
  double gave_up = -1;
  for (int i = 0; i < 2000 && gave_up < 0; ++i) {   // 0.1 s ticks; the uploader's registration goes at t = 30
    const double t = 100.0 + i / 10.0;
    if (!s.look(t, true)) continue;
    ++looks;
    if (s.seen(t, true, t < 130.0)) gave_up = t;
  }
  CHECK(gave_up >= 145.0 && gave_up <= 150.5);
  CHECK(looks >= 8 && looks <= 10);                              // one list every 5 s, none in the first 10 s
}

TEST(n_cila_no_sender_never_gives_up_on_a_room_that_sends) {
  NoSender s;
  for (int i = 0; i < 12000; ++i) {                              // a 20 minute round with the uploader there
    const double t = i / 10.0;
    if (s.look(t, true)) CHECK(!s.seen(t, true, true));
  }
  // registered again within the 15 s: no verdict, and the count starts over
  CHECK(!s.seen(2000, true, false));
  CHECK(!s.seen(2010, true, false));
  CHECK(!s.seen(2014, true, true));
  CHECK(!s.seen(2016, true, false));
  CHECK(!s.seen(2030, true, false));
  CHECK(s.seen(2031, true, false));
  // a room that is not listed, or runs no match, is no verdict (a cast room; the list between two matches)
  CHECK(!s.seen(2032, false, false));
  CHECK(!s.seen(2047, true, false));
  // the wait is over (the state is in, or refused): everything starts over, a late answer changes nothing
  CHECK(!s.look(2050, false));
  CHECK(!s.seen(2100, true, false));
  CHECK(!s.look(2100, true));
  CHECK(!s.look(2109, true));
  CHECK(s.look(2110.5, true));
}
