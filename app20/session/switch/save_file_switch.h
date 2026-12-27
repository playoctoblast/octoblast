// app20/session/switch/save_file_switch.h -- the Switch-only addition to save_file.h (G06 fix F5).
#pragma once
#include <string>

// Before a session reads the save: when <path> is missing or empty and <path>.bak (left by a write that stopped
// between its two renames, save_file_switch.cpp) holds an image, <path>.bak becomes <path> again. Returns true when it
// restored; `note` says what happened (also on failure), empty when there was nothing to do.
bool blt2_save_recover(const std::string& path, std::string* note);

// SW-A1 (22 Oct console trial): std::filesystem::copy_file fails on Horizon with "Function not implemented". libstdc++
// creates the target, then calls fchmod, which fsdev does not have, and returns with the target left EMPTY. This copies
// with plain fopen/fread/fwrite instead, closes the target, then checks that its size equals the source's. It never
// overwrites: an existing target is an error. On any failure a target it created is removed. `error` says why.
// session/v22_ram.cpp backup_save_once uses it on the Switch; the desktop keeps std::filesystem::copy_file.
bool blt2_file_copy_plain(const std::string& from, const std::string& to, std::string* error);

// SW-A1: a usable save backup is a regular file of exactly the save's size. The empty file the failed copy_file left on
// the console (22 Oct) is not one, so backup_save_once looks further or makes a new backup instead of trusting it.
bool blt2_backup_usable(const std::string& backup, const std::string& save);
