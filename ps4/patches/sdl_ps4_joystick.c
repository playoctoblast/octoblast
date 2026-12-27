/*
  [3.5 PS4-KOL] Octoblast's replacement for PacBrew SDL 2.0.18's src/joystick/ps4/SDL_sysjoystick.c (derived from it; the SDL
  licence below stays). ps4/patches/sdl_ps4pad_patch.py copies this file over the unpacked COPY of the source when ps4/tools/
  build_sdl.sh builds SDL (the downloaded folder is never modified); ps4/tests/pad_driver_test.cpp compiles THIS file against a fake
  console (scePad*, sceUserService*) and a recording stand-in for SDL's joystick core.

  What the stock driver did and why it is replaced (docs/v35/PS4-KOL.md):
    * PS4_JoystickDetect counted the pads at every update but never told SDL: no SDL_JOYDEVICEADDED / REMOVED ever came, so a
      controller switched on after the app started stayed unknown (ACIK_ISLER PS4-9-NOHOTPLUG);
    * the SDL instance id was the DEVICE index and indexed the scePadOpen handles by place in the login list (PS4-9-PADGAP: a user
      without a pad shifted every later pad onto the wrong handle);
    * scePadReadState's `connected` flag was never read: a controller that went away kept its last (or an all-zero, "stick fully
      left") state.
  Now:
    * a table of up to four pad slots (one per login user that has a pad). The SDL instance id is a fresh SDL_GetNextJoystickInstanceID
      per pad, the device list is the used slots in slot order, so devices can come and go;
    * Detect (at most every 250 ms) scans the login user list: a user with a connected pad that holds no slot gets one (scePadOpen), SDL
      is told (SDL_PrivateJoystickAdded); a slot whose user left the list is closed, SDL is told (SDL_PrivateJoystickRemoved);
    * Update reads the state; `connected` (once it has been seen set on that handle: a handle whose flag never reads 1 is treated as
      before) or a failed read for 15 updates in a row makes the pad AWAY: it reports a NEUTRAL state (buttons up, sticks centred,
      triggers released) until it answers again; the handle stays open, so the pad that comes back is the same SDL joystick (same
      instance, the same player in a running game). PS4_PadInfo() tells the host which pads are away and which login place they have;
    * the GUID carries a tag of the pad's user (a hash, never the id), so two DualShocks no longer look identical to an input config.
  Nothing here calls a function the old driver did not (scePadOpen, scePadReadState, scePadClose, scePadSetVibration,
  scePadSetLightBar, sceUserServiceGetLoginUserIdList): no new import.
*/
/*
  Simple DirectMedia Layer
  Copyright (C) 1997-2015 Sam Lantinga <slouken@libsdl.org>

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely, subject to the following restrictions:

  1. The origin of this software must not be misrepresented; you must not
     claim that you wrote the original software. If you use this software
     in a product, an acknowledgment in the product documentation would be
     appreciated but is not required.
  2. Altered source versions must be plainly marked as such, and must not be
     misrepresented as being the original software.
  3. This notice may not be removed or altered from any source distribution.
*/
#include "../../SDL_internal.h"

#if SDL_JOYSTICK_PS4

/* This is the PS4 implementation of the SDL joystick API */
#include <orbis/Pad.h>
#include <orbis/UserService.h>

#include "../SDL_sysjoystick.h"
#include "SDL_events.h"
#include "SDL_error.h"
#include "SDL_timer.h"
#include "SDL_log.h"

#undef ORBIS_USER_SERVICE_USER_ID_INVALID   /* the OpenOrbis header says -1; the comparisons below are on the unsigned value */
#define ORBIS_USER_SERVICE_USER_ID_INVALID 0xFFFFFFFF
#define ORBIS_PAD_ERROR_ALREADY_OPENED 0x80920004
#define ORBIS_PAD_ERROR_DEVICE_NOT_CONNECTED 0x80920007

#define ORBIS_PAD_BUTTON_DUMMY 0
#define ORBIS_PAD_AXIS_LX   0
#define ORBIS_PAD_AXIS_LY   1
#define ORBIS_PAD_AXIS_RX   2
#define ORBIS_PAD_AXIS_RY   3
#define ORBIS_PAD_AXIS_L2   4
#define ORBIS_PAD_AXIS_R2   5

#define PS4PAD_SLOTS ORBIS_USER_SERVICE_MAX_LOGIN_USERS
#define PS4PAD_SCAN_MS 250      /* the login list is read this often (Init: at once) */
#define PS4PAD_AWAY_READS 15    /* consecutive reads without a connected pad (0.25 s at 60 Hz) before a pad counts as away */

extern void PS4_LoadModules();

typedef struct {
    int used;                   /* 1 = this slot holds an open pad handle */
    int32_t user;               /* the login user it belongs to */
    int place;                  /* that user's place in the login list at the last scan (log text only) */
    int32_t handle;             /* scePadOpen's handle */
    SDL_JoystickID instance;    /* the SDL instance id of this pad */
    int away;                   /* 1 = the pad does not answer: neutral state is reported */
    int seen_connected;         /* the state's `connected` flag read 1 at least once on this handle */
    int bad_reads;              /* consecutive reads that were not "connected" */
    unsigned int old_buttons;
    unsigned char old_lx, old_ly, old_rx, old_ry, old_lt, old_rt;
} PS4PadSlot;

static PS4PadSlot g_slots[PS4PAD_SLOTS];
static int g_announce = 0;      /* SDL is told about arrivals and departures (not during Init: the host enumerates at start) */
static Uint32 g_last_scan = 0;
static int g_scanned = 0;
static int g_list_failed = 0;

// "Sony DualShock 4 V2" buttons layout
static const unsigned int button_map[] = {
        ORBIS_PAD_BUTTON_CROSS,     // a:b0
        ORBIS_PAD_BUTTON_CIRCLE,    // b:b1
        ORBIS_PAD_BUTTON_SQUARE,    // x:b2
        ORBIS_PAD_BUTTON_TRIANGLE,  // y:b3
        ORBIS_PAD_BUTTON_OPTIONS,   // back:b4
        ORBIS_PAD_BUTTON_DUMMY,     // guide:b5
        ORBIS_PAD_BUTTON_TOUCH_PAD, // start:b6
        ORBIS_PAD_BUTTON_L3,        // leftstick:b7
        ORBIS_PAD_BUTTON_R3,        // rightstick:b8
        ORBIS_PAD_BUTTON_L1,        // leftshoulder:b9
        ORBIS_PAD_BUTTON_R1,        // rightshoulder:b10
        ORBIS_PAD_BUTTON_UP,        // dpup:b11
        ORBIS_PAD_BUTTON_DOWN,      // dpdown:b12
        ORBIS_PAD_BUTTON_LEFT,      // dpleft:b13
        ORBIS_PAD_BUTTON_RIGHT,     // dpright:b14
        ORBIS_PAD_BUTTON_L2,        // lefttrigger:b15
        ORBIS_PAD_BUTTON_R2         // righttrigger:b16
};

/* Map analog inputs to -32768 -> 32767 */
static int analog_map[256];

typedef struct {
    int x;
    int y;
} point;

/* 4 points define the bezier-curve. */
/* The Vita has a good amount of analog travel, so use a linear curve */
static point a = {0, 0};
static point b = {0, 0};
static point c = {128, 32767};
static point d = {128, 32767};

/* simple linear interpolation between two points */
static SDL_INLINE void lerp(point *dest, point *first, point *second, float t) {
    dest->x = first->x + (second->x - first->x) * t;
    dest->y = first->y + (second->y - first->y) * t;
}

/* evaluate a point on a bezier-curve. t goes from 0 to 1.0 */
static int calc_bezier_y(float t) {
    point ab, bc, cd, abbc, bccd, dest;
    lerp(&ab, &a, &b, t);           /* point between a and b */
    lerp(&bc, &b, &c, t);           /* point between b and c */
    lerp(&cd, &c, &d, t);           /* point between c and d */
    lerp(&abbc, &ab, &bc, t);       /* point between ab and bc */
    lerp(&bccd, &bc, &cd, t);       /* point between bc and cd */
    lerp(&dest, &abbc, &bccd, t);   /* point on the bezier-curve */
    return dest.y;
}

/* ---- the slot table ------------------------------------------------------------------------------------------------ */

static int device_count(void) {
    int i, n = 0;
    for (i = 0; i < PS4PAD_SLOTS; i++)
        if (g_slots[i].used) n++;
    return n;
}

/* the slot of the device_index-th used slot (slot order), or -1 */
static int slot_of_device(int device_index) {
    int i, n = 0;
    if (device_index < 0) return -1;
    for (i = 0; i < PS4PAD_SLOTS; i++) {
        if (!g_slots[i].used) continue;
        if (n == device_index) return i;
        n++;
    }
    return -1;
}

static int slot_of_instance(SDL_JoystickID instance) {
    int i;
    for (i = 0; i < PS4PAD_SLOTS; i++)
        if (g_slots[i].used && g_slots[i].instance == instance) return i;
    return -1;
}

static int slot_of_user(int32_t user) {
    int i;
    for (i = 0; i < PS4PAD_SLOTS; i++)
        if (g_slots[i].used && g_slots[i].user == user) return i;
    return -1;
}

/* a short tag of the user for the GUID: FNV-1a over the id's bytes, never the id itself */
static Uint32 user_tag(int32_t user) {
    Uint32 h = 2166136261u;
    int i;
    for (i = 0; i < 4; i++) {
        h ^= (Uint32)(((Uint32)user >> (8 * i)) & 0xFFu);
        h *= 16777619u;
    }
    return h;
}

static void slot_clear(PS4PadSlot *s) {
    SDL_memset(s, 0, sizeof(*s));
    s->handle = -1;
}

/* scan the login list: departures first (a user that left closes its pad), then arrivals */
static void scan_users(int announce) {
    OrbisUserServiceLoginUserIdList users;
    int i, k;
    int32_t ret;

    SDL_memset(&users, 0xFF, sizeof(users));
    ret = sceUserServiceGetLoginUserIdList(&users);
    if (ret != 0) {
        if (!g_list_failed) SDL_Log("PS4_JoystickDetect: sceUserServiceGetLoginUserIdList failed (0x%08x)\n", (unsigned)ret);
        g_list_failed = 1;
        return;
    }
    g_list_failed = 0;

    for (k = 0; k < PS4PAD_SLOTS; k++) {
        PS4PadSlot *s = &g_slots[k];
        int still = 0;
        if (!s->used) continue;
        for (i = 0; i < PS4PAD_SLOTS; i++) {
            if ((Uint32)users.userId[i] == ORBIS_USER_SERVICE_USER_ID_INVALID) continue;
            if (users.userId[i] == s->user) { still = 1; s->place = i; break; }
        }
        if (!still) {
            const SDL_JoystickID inst = s->instance;
            const int place = s->place;
            SDL_Log("PS4_Pad: pad of login place %d left (its user logged out), SDL instance %d\n", place, (int)inst);
            scePadClose(s->handle);
            slot_clear(s);
            if (announce) SDL_PrivateJoystickRemoved(inst);
        }
    }

    for (i = 0; i < PS4PAD_SLOTS; i++) {
        int32_t handle;
        int free_slot = -1;
        if ((Uint32)users.userId[i] == ORBIS_USER_SERVICE_USER_ID_INVALID) continue;
        if (slot_of_user(users.userId[i]) >= 0) continue;
        for (k = 0; k < PS4PAD_SLOTS; k++)
            if (!g_slots[k].used) { free_slot = k; break; }
        if (free_slot < 0) break;

        handle = scePadOpen(users.userId[i], 0, 0, NULL);
        if (handle == ORBIS_PAD_ERROR_DEVICE_NOT_CONNECTED) continue;   /* no pad on this user (yet) */
        if (handle == ORBIS_PAD_ERROR_ALREADY_OPENED) continue;         /* not ours: nothing to read it with */
        if (handle < 1) continue;

        slot_clear(&g_slots[free_slot]);
        g_slots[free_slot].used = 1;
        g_slots[free_slot].user = users.userId[i];
        g_slots[free_slot].place = i;
        g_slots[free_slot].handle = handle;
        g_slots[free_slot].instance = SDL_GetNextJoystickInstanceID();
        SDL_Log("PS4_Pad: new pad at login place %d (joysticks count: %d), SDL instance %d\n", i, device_count(),
                (int)g_slots[free_slot].instance);
        if (announce) SDL_PrivateJoystickAdded(g_slots[free_slot].instance);
    }
}

void PS4_JoystickDetect(void) {
    const Uint32 now = SDL_GetTicks();
    if (g_scanned && (Uint32)(now - g_last_scan) < PS4PAD_SCAN_MS) return;
    g_last_scan = now;
    g_scanned = 1;
    scan_users(g_announce);
}

/* Function to scan the system for joysticks.
 * Joystick 0 should be the system default joystick.
 * It should return number of joysticks, or -1 on an unrecoverable fatal error.
 */
int PS4_JoystickInit(void) {
    int i;
    uint32_t ret;

    // initialize modules if not already done
    PS4_LoadModules();

    ret = scePadInit();
    if (ret != 0) {
        return SDL_SetError("PS4_JoystickInit: scePadInit failed (0x%08x)\n", ret);
    }

    /* Create an accurate map from analog inputs (0 to 255)
       to SDL joystick positions (-32768 to 32767) */
    for (i = 0; i < 128; i++) {
        float t = (float) i / 127.0f;
        analog_map[i + 128] = calc_bezier_y(t);
        analog_map[127 - i] = -1 * analog_map[i + 128];
    }

    for (i = 0; i < PS4PAD_SLOTS; i++) slot_clear(&g_slots[i]);
    g_announce = 0;
    g_scanned = 0;
    g_list_failed = 0;
    PS4_JoystickDetect();   /* the pads that are there now: counted, not announced (the host enumerates them) */
    g_announce = 1;

    return device_count();
}

int PS4_JoystickGetCount() {
    return device_count();
}

/* Function to perform the mapping from device index to the instance id for this index */
SDL_JoystickID PS4_JoystickGetDeviceInstanceID(int device_index) {
    const int s = slot_of_device(device_index);
    return s >= 0 ? g_slots[s].instance : -1;
}

/* Function to get the device-dependent name of a joystick */
const char *PS4_JoystickGetDeviceName(int index) {
    if (slot_of_device(index) < 0) {
        return NULL;
    } else {
        return "Sony DualShock 4 V2";
    }
}

static int
PS4_JoystickGetDevicePlayerIndex(int device_index) {
    return -1;
}

static void
PS4_JoystickSetDevicePlayerIndex(int device_index, int player_index) {
}

/* Function to open a joystick for use.
   The joystick to open is specified by the device index.
   This should fill the nbuttons and naxes fields of the joystick structure.
   It returns 0, or -1 if there is an error.
 */
int PS4_JoystickOpen(SDL_Joystick *joystick, int device_index) {
    const int s = slot_of_device(device_index);
    if (s < 0) {
        return SDL_SetError("PS4_JoystickOpen: no pad at device index %d", device_index);
    }
    joystick->nbuttons = SDL_arraysize(button_map);
    joystick->naxes = 6;
    joystick->nhats = 1;
    joystick->instance_id = g_slots[s].instance;

    return 0;
}

/* one pad's state in the units of the console's pad data; a pad that is away reports the neutral one */
static void read_pad_state(PS4PadSlot *s, unsigned int *buttons, unsigned char *lx, unsigned char *ly, unsigned char *rx,
                           unsigned char *ry, unsigned char *l2, unsigned char *r2) {
    OrbisPadData pad;
    int32_t rc;
    int good;

    SDL_memset(&pad, 0, sizeof(pad));
    rc = scePadReadState(s->handle, &pad);
    good = (rc == 0) && pad.connected;
    if (rc == 0 && pad.connected) s->seen_connected = 1;
    /* a handle whose flag never read 1 is trusted as before (only a failed read counts), so a console that fills the flag
       differently cannot silence a working pad */
    if (rc == 0 && !s->seen_connected) good = 1;

    if (good) {
        s->bad_reads = 0;
        if (s->away) {
            s->away = 0;
            SDL_Log("PS4_Pad: pad of login place %d is back (SDL instance %d)\n", s->place, (int)s->instance);
        }
    } else {
        if (s->bad_reads < 1000000) s->bad_reads++;
        if (!s->away && s->bad_reads >= PS4PAD_AWAY_READS) {
            s->away = 1;
            SDL_Log("PS4_Pad: pad of login place %d is away (SDL instance %d): neutral state until it answers\n", s->place,
                    (int)s->instance);
        }
    }

    if (s->away || !good) {
        if (s->away) {
            *buttons = 0;
            *lx = *ly = *rx = *ry = 128;
            *l2 = *r2 = 0;
            return;
        }
        /* not yet away (a short gap): keep the last reported state */
        *buttons = s->old_buttons;
        *lx = s->old_lx; *ly = s->old_ly; *rx = s->old_rx; *ry = s->old_ry;
        *l2 = s->old_lt; *r2 = s->old_rt;
        return;
    }
    *buttons = pad.buttons;
    *lx = pad.leftStick.x;
    *ly = pad.leftStick.y;
    *rx = pad.rightStick.x;
    *ry = pad.rightStick.y;
    *l2 = pad.analogButtons.l2;
    *r2 = pad.analogButtons.r2;
}

/* Function to update the state of a joystick - called as a device poll.
 * This function shouldn't update the joystick structure directly,
 * but instead should call SDL_PrivateJoystick*() to deliver events
 * and update joystick device state.
 */
static void PS4_JoystickUpdate(SDL_Joystick *joystick) {
    int i;
    unsigned int buttons;
    unsigned int changed;
    unsigned char hat = 0;
    unsigned char lx, ly, rx, ry, l2, r2;
    PS4PadSlot *s;
    const int slot = slot_of_instance(joystick->instance_id);

    if (slot < 0) {
        return;   /* the pad is gone (its user logged out): SDL has been told, the host closes the joystick */
    }
    s = &g_slots[slot];

    read_pad_state(s, &buttons, &lx, &ly, &rx, &ry, &l2, &r2);

    // Axes
    if (s->old_lx != lx) {
        SDL_PrivateJoystickAxis(joystick, ORBIS_PAD_AXIS_LX, analog_map[lx]);
        s->old_lx = lx;
    }
    if (s->old_ly != ly) {
        SDL_PrivateJoystickAxis(joystick, ORBIS_PAD_AXIS_LY, analog_map[ly]);
        s->old_ly = ly;
    }
    if (s->old_rx != rx) {
        SDL_PrivateJoystickAxis(joystick, ORBIS_PAD_AXIS_RX, analog_map[rx]);
        s->old_rx = rx;
    }
    if (s->old_ry != ry) {
        SDL_PrivateJoystickAxis(joystick, ORBIS_PAD_AXIS_RY, analog_map[ry]);
        s->old_ry = ry;
    }
    if (s->old_lt != l2) {
        SDL_PrivateJoystickAxis(joystick, ORBIS_PAD_AXIS_L2, analog_map[l2]);
        s->old_lt = l2;
    }
    if (s->old_rt != r2) {
        SDL_PrivateJoystickAxis(joystick, ORBIS_PAD_AXIS_R2, analog_map[r2]);
        s->old_rt = r2;
    }

    // Buttons
    changed = s->old_buttons ^ buttons;
    s->old_buttons = buttons;

    if (changed) {
        for (i = 0; i < SDL_arraysize(button_map); i++) {
            if (changed & button_map[i]) {
                SDL_PrivateJoystickButton(
                        joystick, i, (buttons & button_map[i]) ? SDL_PRESSED : SDL_RELEASED);
            }
        }
        // the hat follows the d-pad buttons as a whole (the stock driver sent only the buttons that changed in this update)
        if (buttons & ORBIS_PAD_BUTTON_UP) hat |= SDL_HAT_UP;
        if (buttons & ORBIS_PAD_BUTTON_DOWN) hat |= SDL_HAT_DOWN;
        if (buttons & ORBIS_PAD_BUTTON_LEFT) hat |= SDL_HAT_LEFT;
        if (buttons & ORBIS_PAD_BUTTON_RIGHT) hat |= SDL_HAT_RIGHT;
        // send hat events now
        SDL_PrivateJoystickHat(joystick, 0, hat);
    }
}

/* Function to close a joystick after use */
void PS4_JoystickClose(SDL_Joystick *joystick) {
    const int slot = slot_of_instance(joystick->instance_id);
    if (slot < 0) {
        return;   /* already closed with its user's logout */
    }
    /* the last user of this joystick let go while its pad is still there: the handle is closed and the slot freed; the next scan
       finds the pad again and announces it as a new device */
    scePadClose(g_slots[slot].handle);
    slot_clear(&g_slots[slot]);
}

/* Function to perform any system-specific joystick related cleanup */
void PS4_JoystickQuit(void) {
}

SDL_JoystickGUID PS4_JoystickGetDeviceGUID(int device_index) {
    SDL_JoystickGUID guid;
    /* the GUID is the first 12 chars of the name and a 4-byte tag of the pad's user (two pads must not look identical) */
    const char *name = PS4_JoystickGetDeviceName(device_index);
    const int s = slot_of_device(device_index);
    SDL_zero(guid);
    if (name) SDL_memcpy(&guid, name, SDL_min(sizeof(guid) - 4, SDL_strlen(name)));
    if (s >= 0) {
        const Uint32 t = user_tag(g_slots[s].user);
        guid.data[12] = (Uint8)(t & 0xFF);
        guid.data[13] = (Uint8)((t >> 8) & 0xFF);
        guid.data[14] = (Uint8)((t >> 16) & 0xFF);
        guid.data[15] = (Uint8)((t >> 24) & 0xFF);
    }
    return guid;
}

/* For the host (main_ps4.cpp): what the driver knows about the pad with this SDL instance id. 0 = found. `user` is the login user's id
   (the host uses it for the keyboard and the microphone and never logs it), `place` its place in the login list, `away` 1 while
   the pad does not answer. */
int PS4_PadInfo(int instance_id, int *user, int *place, int *away) {
    const int s = slot_of_instance((SDL_JoystickID)instance_id);
    if (s < 0) return -1;
    if (user) *user = (int)g_slots[s].user;
    if (place) *place = g_slots[s].place;
    if (away) *away = g_slots[s].away;
    return 0;
}

static int
PS4_JoystickRumble(SDL_Joystick *joystick, Uint16 low_frequency_rumble, Uint16 high_frequency_rumble) {
    const int slot = slot_of_instance(joystick->instance_id);
    OrbisPadVibeParam param;
    if (slot < 0) {
        return SDL_SetError("PS4_JoystickRumble: no such pad: %i\n", (int)joystick->instance_id);
    }
    param.lgMotor = high_frequency_rumble / 256;
    param.smMotor = low_frequency_rumble / 256;
    scePadSetVibration(g_slots[slot].handle, &param);

    return 0;
}

static int
PS4_JoystickRumbleTriggers(SDL_Joystick *joystick, Uint16 left, Uint16 right) {
    return SDL_Unsupported();
}

static Uint32
PS4_JoystickGetCapabilities(SDL_Joystick *joystick) {
    // always return LED and rumble supported for now
    return SDL_JOYCAP_LED | SDL_JOYCAP_RUMBLE;
}


static int
PS4_JoystickSetLED(SDL_Joystick *joystick, Uint8 red, Uint8 green, Uint8 blue) {
    const int slot = slot_of_instance(joystick->instance_id);
    OrbisPadColor color;
    if (slot < 0) {
        return SDL_SetError("PS4_JoystickSetLED: no such pad: %i\n", (int)joystick->instance_id);
    }
    color.r = red;
    color.g = green;
    color.b = blue;
    color.a = 255;
    scePadSetLightBar(g_slots[slot].handle, &color);

    return 0;
}

static int
PS4_JoystickSendEffect(SDL_Joystick *joystick, const void *data, int size) {
    return SDL_Unsupported();
}

static int
PS4_JoystickSetSensorsEnabled(SDL_Joystick *joystick, SDL_bool enabled) {
    return SDL_Unsupported();
}

static SDL_bool
PS4_JoystickGetGamepadMapping(int device_index, SDL_GamepadMapping *out) {
    out->a.kind = EMappingKind_Button;
    out->a.target = 0;
    out->b.kind = EMappingKind_Button;
    out->b.target = 1;
    out->x.kind = EMappingKind_Button;
    out->x.target = 2;
    out->y.kind = EMappingKind_Button;
    out->y.target = 3;
    out->back.kind = EMappingKind_Button;
    out->back.target = 4;
    //out->guide.kind = EMappingKind_Button;
    //out->guide.target = 5;
    out->start.kind = EMappingKind_Button;
    out->start.target = 6;
    out->leftstick.kind = EMappingKind_Button;
    out->leftstick.target = 7;
    out->rightstick.kind = EMappingKind_Button;
    out->rightstick.target = 8;
    out->leftshoulder.kind = EMappingKind_Button;
    out->leftshoulder.target = 9;
    out->rightshoulder.kind = EMappingKind_Button;
    out->rightshoulder.target = 10;
    out->dpup.kind = EMappingKind_Button;
    out->dpup.target = 11;
    out->dpdown.kind = EMappingKind_Button;
    out->dpdown.target = 12;
    out->dpleft.kind = EMappingKind_Button;
    out->dpleft.target = 13;
    out->dpright.kind = EMappingKind_Button;
    out->dpright.target = 14;
    out->leftx.kind = EMappingKind_Axis;
    out->leftx.target = ORBIS_PAD_AXIS_LX;
    out->lefty.kind = EMappingKind_Axis;
    out->lefty.target = ORBIS_PAD_AXIS_LY;
    out->rightx.kind = EMappingKind_Axis;
    out->rightx.target = ORBIS_PAD_AXIS_RX;
    out->righty.kind = EMappingKind_Axis;
    out->righty.target = ORBIS_PAD_AXIS_RY;
    out->lefttrigger.kind = EMappingKind_Axis;
    out->lefttrigger.target = ORBIS_PAD_AXIS_L2;
    out->righttrigger.kind = EMappingKind_Axis;
    out->righttrigger.target = ORBIS_PAD_AXIS_R2;

    return SDL_TRUE;
}

SDL_JoystickDriver SDL_PS4_JoystickDriver = {
        PS4_JoystickInit,
        PS4_JoystickGetCount,
        PS4_JoystickDetect,
        PS4_JoystickGetDeviceName,
        PS4_JoystickGetDevicePlayerIndex,
        PS4_JoystickSetDevicePlayerIndex,
        PS4_JoystickGetDeviceGUID,
        PS4_JoystickGetDeviceInstanceID,

        PS4_JoystickOpen,

        PS4_JoystickRumble,
        PS4_JoystickRumbleTriggers,

        PS4_JoystickGetCapabilities,
        PS4_JoystickSetLED,
        PS4_JoystickSendEffect,
        PS4_JoystickSetSensorsEnabled,

        PS4_JoystickUpdate,
        PS4_JoystickClose,
        PS4_JoystickQuit,
        PS4_JoystickGetGamepadMapping
};

#endif /* SDL_JOYSTICK_PS4 */

/* vi: set ts=4 sw=4 expandtab: */
