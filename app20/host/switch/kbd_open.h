// app20/host/switch/kbd_open.h -- [3.7 X-KONSOL H-024] when a text field opens the console's keyboard. Portable (host test: test_kbd_open).
//
//   * KbdOpen: a field opens the keyboard at the moment it becomes the active one, whatever made it active (the confirm button, a tap on
//     the field, a tap on a text that turns into a field when the finger lifts, a guest's own pad). Before 3.7 the host asked for a press
//     at most two frames old and let the field go otherwise: a tap stamps its time when the finger comes down, so a tap on the room's name
//     (the field appears after the lift) never opened the keyboard. No screen of the console makes a field active by itself.
//     One activation opens one keyboard: the same field opens it again only after it was let go (a cancel lets it go).
//     [3.7 T-CILASON 5] XK-R3: a touch beside an open keyboard closes it, and the field is let go with it. When that touch is on the same field,
//     Dear ImGui makes the field active again at once: again() says so and the host lets it go once more, so that the keyboard is closed and the
//     field is free; the next touch opens it. Before, the field stayed active without a keyboard and no touch ever opened one.
//   * KbdHold: the button that closed the keyboard is often still down when the boards get their input back. Until every button is up
//     nothing of the pads reaches them, so that press neither opens the keyboard again nor closes what lies under it.
#pragma once

namespace blt2::switch_host {

class KbdOpen {
public:
    // once per drawn frame; `field` = the active text field's id (0 = none). True: open the keyboard for it now
    bool step(unsigned field) {
        const bool open = field != 0 && field != handled_;
        handled_ = field;
        if (up_ && --left_ <= 0) closed_ = 0, up_ = false;
        return open;
    }

    // a finger came down beside the keyboard of `field` and closed it; the host lets the field go
    void closed_by_touch(unsigned field) {
        handled_ = 0;
        closed_ = field;
        up_ = false;
    }
    // the finger lifted (ImGui may read a short tap's press and release in two frames: the rule holds for two more)
    void finger_up() {
        up_ = closed_ != 0;
        left_ = 2;
    }
    // before step(): is `field` active again by the touch that closed its keyboard? Then the host lets it go and hands step() a 0
    bool again(unsigned field) const { return field != 0 && field == closed_; }

private:
    unsigned handled_ = 0;
    unsigned closed_ = 0;
    int left_ = 0;
    bool up_ = false;
};

class KbdHold {
public:
    void closed() { on_ = true; }
    bool on() const { return on_; }
    // once per frame, after the events: is any button of any pad down?
    void frame(bool any_down) {
        if (!any_down) on_ = false;
    }

private:
    bool on_ = false;
};

}  // namespace blt2::switch_host
