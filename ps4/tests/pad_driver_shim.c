/* ps4/tests/pad_driver_shim.c -- [3.5 PS4-KOL] the C side of pad_driver_test: a window onto the patched driver (ps4/patches/sdl_ps4_joystick.c) with SDL's real
   internal headers (the struct layouts), so the C++ test does not need them. Compiled together with the driver by host_tests.sh. */
#include "../../SDL_internal.h"
#include "../SDL_sysjoystick.h"

extern SDL_JoystickDriver SDL_PS4_JoystickDriver;

int shim_joystick_size(void) { return (int)sizeof(SDL_Joystick); }
void shim_update(SDL_Joystick *j) { SDL_PS4_JoystickDriver.Update(j); }
int shim_open(SDL_Joystick *j, int dev) { return SDL_PS4_JoystickDriver.Open(j, dev); }
void shim_close(SDL_Joystick *j) { SDL_PS4_JoystickDriver.Close(j); }
int shim_count(void) { return SDL_PS4_JoystickDriver.GetCount(); }
int shim_init(void) { return SDL_PS4_JoystickDriver.Init(); }
void shim_detect(void) { SDL_PS4_JoystickDriver.Detect(); }
int shim_instance_of_device(int dev) { return (int)SDL_PS4_JoystickDriver.GetDeviceInstanceID(dev); }
int shim_instance_of_joystick(SDL_Joystick *j) { return (int)j->instance_id; }
int shim_nbuttons(SDL_Joystick *j) { return j->nbuttons; }
int shim_naxes(SDL_Joystick *j) { return j->naxes; }
const char *shim_name(int dev) { return SDL_PS4_JoystickDriver.GetDeviceName(dev); }
void shim_guid(int dev, unsigned char out[16]) {
    SDL_JoystickGUID g = SDL_PS4_JoystickDriver.GetDeviceGUID(dev);
    SDL_memcpy(out, g.data, 16);
}
int shim_rumble(SDL_Joystick *j) { return SDL_PS4_JoystickDriver.Rumble(j, 1000, 2000); }
int shim_led(SDL_Joystick *j) { return SDL_PS4_JoystickDriver.SetLED(j, 1, 2, 3); }
