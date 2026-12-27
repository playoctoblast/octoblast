// android/src/android_keyboard.cpp -- MUI-2: the soft keyboard's height for the room chat (UiWindow::kb_inset_px).
//
// OctoblastActivity's window-insets listener calls nativeKeyboardInset(px) whenever the keyboard shows, moves or hides; the host loop
// reads host::g_keyboard_inset_px into every frame's UiWindow (host_loop.cpp build_input), and the room chat lifts itself over it.
// The window is not resized or panned (windowSoftInputMode = adjustNothing), so the surface keeps its size and only the UI moves.
#include <jni.h>

#include "host/common/input_kind.h"   // [3.7 Y-CILA] g_hw_keyboard_state
#include "host/desktop/touch_pad_input.h"

extern "C" JNIEXPORT void JNICALL Java_com_octoblast_app_OctoblastActivity_nativeKeyboardInset(JNIEnv*, jclass, jint px) {
  blt2::host::g_keyboard_inset_px.store(px < 0 ? 0 : int(px), std::memory_order_relaxed);
}

// [3.7 Y-CILA] Y-MOB-2 / Y-MOB-3: OctoblastActivity reports whether a hardware keyboard is attached (a real, alphabetic input device that is
// not a game pad), at the start and whenever an input device comes, goes or changes; the host loop's build_input shows the keyboard page
// while one is attached (input_kind.h hardware_keyboard_present).
extern "C" JNIEXPORT void JNICALL Java_com_octoblast_app_OctoblastActivity_nativeHardwareKeyboard(JNIEnv*, jclass, jboolean attached) {
  blt2::host::g_hw_keyboard_state.store(attached ? 1 : 0, std::memory_order_relaxed);
}
