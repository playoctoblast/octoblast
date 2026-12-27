// ios/app/src/ios_host.h -- Q-IOS1: the iOS halves of the seams the phones' host has (docs/v37/Q-IOS1.md). Each is installed once from
// ios_main.mm before the desktop host starts; all of them run on the main (UIKit) thread, which is also the app's own loop.
#pragma once

#include <string>

@class UIView;

namespace octo_ios {

// ios_screen.mm: the picture inside the safe area (Dynamic Island, home indicator), no status bar; the view SDL draws and takes touches in
void screen_start();
UIView* sdl_view();

// ios_files.mm: Kurulum's "Dosya seç" (host/desktop/file_dialog.h on iOS: the system's document picker, copies through setup_stage.h)
void setup_files_start(const std::string& support_dir, const std::string& settings_file);

// ios_lifecycle.mm: inactive / background / back -> ui/app_lifecycle.h, the save, the session marker, a short background task for a room
void lifecycle_start(const std::string& data_dir);

// ios_keyboard.mm: the soft keyboard's height -> host::g_keyboard_inset_px
void keyboard_start();

// ios_audio.mm: AVAudioSession category (playback: the silent switch does not mute the game); one real output for the game and the menu
// sounds (android's audio_out_mux); held while the app is hidden, opened afresh when it is back
void audio_start();
void audio_hold(bool hidden);
void audio_interrupted(bool on);   // [Q-IOS3] a call or Siri has the sound: a still output is not reopened meanwhile
void audio_lost();                 // [Q-IOS3] the system's audio server restarted: the output opens afresh

// [Q-IOS3] ios_voice.mm: the microphone (permission, category, background, calls, routes); nothing happens before the voice's first use
void voice_start();
void voice_hidden(bool hidden);
void voice_captured();
void voice_output_opened();

// [Q-IOS3] ios_input.mm: the touch buttons' tick, a hardware keyboard, the home indicator in a match
void input_start();

// [3.7 P-GALERI] ios_photos.mm: finished videos go to Photos; share_sheet_up (ios_main.mm): a share sheet still needs its file
void photos_start(const std::string& data_root);
bool share_sheet_up();
// [3.7 P-CILA4] the folder whose clips/ holds the twins of videos that moved to Photos, for the card's «Paylaş» (ios_photos.mm keep())
std::string share_twins_root();

// [3.7 Q-KOL] ios_pads.mm: game controllers (before SDL_Init); ios_fake_pads.mm: controllers without hardware for the gates, not in the live app
void pads_start();
void fake_pads_start();

// ios_lan_host.mm: the LAN server inside the app, internet hosting, and whether a Wi-Fi address is up
void net_start();

}  // namespace octo_ios
