// app20/host/desktop/file_dialog.h -- [v3-pub] the system "open a file" dialog for the Kurulum's "Dosya seç" (track A).
//   macOS    NSOpenPanel (file_dialog_macos.mm)
//   Windows  GetOpenFileNameW (comdlg32)
//   Linux    zenity, when installed
// Blocking, main thread, between two frames (the app is idle on the Kurulum board). Any file type is allowed: the app
// recognises the files by content (app/setup.cpp), never by name or extension.
#pragma once

#include <optional>
#include <string>

struct SDL_Window;

namespace blt2::host {

bool file_dialog_available();
// The chosen file as a UTF-8 path, or nullopt (cancelled, or no dialog on this system). `title`: the dialog's title.
std::optional<std::string> pick_open_file(const std::string& title, SDL_Window* parent);

}  // namespace blt2::host
