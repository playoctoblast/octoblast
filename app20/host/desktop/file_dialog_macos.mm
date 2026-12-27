// app20/host/desktop/file_dialog_macos.mm -- see file_dialog.h (track A): NSOpenPanel, modal, main thread.
#include "host/desktop/file_dialog.h"

#import <AppKit/AppKit.h>

namespace blt2::host {

bool file_dialog_available() { return true; }

std::optional<std::string> pick_open_file(const std::string& title, SDL_Window* /*parent*/) {
  @autoreleasepool {
    NSOpenPanel* panel = [NSOpenPanel openPanel];
    panel.canChooseFiles = YES;
    panel.canChooseDirectories = NO;
    panel.allowsMultipleSelection = NO;
    panel.resolvesAliases = YES;
    NSString* t = [NSString stringWithUTF8String:title.c_str()];
    if (t != nil) {
      panel.title = t;
      panel.message = t;
    }
    NSWindow* key = [NSApp keyWindow];
    const NSModalResponse r = [panel runModal];
    if (key != nil) [key makeKeyAndOrderFront:nil];   // the game window gets the keyboard back
    if (r != NSModalResponseOK || panel.URLs.count == 0) return std::nullopt;
    NSURL* url = panel.URLs.firstObject;
    const char* p = url.fileSystemRepresentation;
    if (p == nullptr || *p == 0) return std::nullopt;
    return std::string(p);
  }
}

}  // namespace blt2::host
