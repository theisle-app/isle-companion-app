// File and system access the core needs, with one implementation for Windows and one for Linux (tests).
// Paths are UTF-8 strings.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace isle {

// Opens with full sharing (read, write, delete) so the game can always write, rename or replace the file.
// Reads up to max_bytes starting at offset. Returns false if the file cannot be opened (missing, locked).
// size_out receives the file's current length.
bool read_shared(const std::string& path, uint64_t offset, size_t max_bytes, std::vector<unsigned char>& out,
                 uint64_t& size_out);

bool read_all_shared(const std::string& path, std::vector<unsigned char>& out);
// The same for files that should be small (the game's .ini files): one larger than `cap` bytes is not read (false, and
// *too_big set), so a huge or endless file cannot fill the memory.
bool read_all_capped(const std::string& path, std::vector<unsigned char>& out, size_t cap, bool* too_big = nullptr);

bool file_exists(const std::string& path);
bool dir_exists(const std::string& path);
bool is_read_only(const std::string& path);
bool make_dirs(const std::string& path);
bool delete_file(const std::string& path);
bool clear_read_only(const std::string& path);

// Writes to path + ".isle-companion.tmp" and moves it over path (replacing it). Removes the temp file on failure.
bool write_atomic(const std::string& path, const std::vector<unsigned char>& data, std::string& error);
bool write_file(const std::string& path, const std::vector<unsigned char>& data);
bool move_file(const std::string& from, const std::string& to);
bool copy_file_to(const std::string& from, const std::string& to);

struct DirEntry {
  std::string name;
  uint64_t size = 0;
};
std::vector<DirEntry> list_files(const std::string& dir);

std::string join_path(const std::string& a, const std::string& b);
std::string parent_dir(const std::string& path);

// %LOCALAPPDATA% (Windows) or $ISLE_LOCALAPPDATA / $HOME/.local/share (tests).
std::string local_app_data();

// Local time "yyyyMMdd-HHmmss-fff" for backup names, and seconds since 1970 (UTC) with milliseconds.
std::string local_stamp();
double now_unix();
// Local "yyyy-MM-dd HH:mm:ss" for display.
std::string local_time_text();

// Whether a running program (its full path) is a copy of this app (`me`, its own full path): the same file, or the copy
// an update moved aside ("<me>.old", "<me>.old-1", ...). Letter case is ignored (A-Z only, so a path that differs in
// any other letter's case counts as another program). Only such a copy may ever be ended by this app.
bool is_app_copy(const std::string& running, const std::string& me);

// True if a process with this exact executable name (e.g. "TheIsleClient-Win64-Shipping.exe") is running.
// Lists process names only; never opens a process.
bool process_running(const std::string& exe_name);
// The Isle's own game programs by name: "TheIsle…-Shipping.exe", without the dedicated server. `evrima` is the name of the
// supported one; anything else that matches is another version of the game (Legacy).
bool is_other_isle(const std::string& exe_name, const std::string& evrima);
bool other_isle_running(const std::string& evrima);

}  // namespace isle
