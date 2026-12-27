/* ios/app/src/ios_sdl_window.c -- [3.7 Q-IOS5] SDL's one iOS window takes an OpenGL ES view (the display filters), compiled into SDL itself
 * (ios/app/CMakeLists.txt). SDL_Metal_CreateView turns an OpenGL window into a Metal one by its flags alone; SDL has no public call for the
 * other direction, and a new window would bring a new UIWindow (a flash, a new window id). This is that call's mirror. */
#include "SDL_internal.h"
#include "video/SDL_sysvideo.h"

int octo_sdl_window_for_gl(SDL_Window *window);

int octo_sdl_window_for_gl(SDL_Window *window)
{
    if (window->flags & SDL_WINDOW_OPENGL) {
        return 0;
    }
    if (SDL_GL_LoadLibrary(NULL) < 0) {
        return -1;
    }
    window->flags = (window->flags & ~SDL_WINDOW_METAL) | SDL_WINDOW_OPENGL;
    return 0;
}
