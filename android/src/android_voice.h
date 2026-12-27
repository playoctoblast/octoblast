// android/src/android_voice.h -- AND-10: what the other native files of the Android app call (docs/v35/AND-10.md).
#pragma once

// the app went to the background (true) or is on screen again (false): called by android_lifecycle.cpp on the activity's thread
void octo_voice_set_background(bool bg);
