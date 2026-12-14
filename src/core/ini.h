// Engine.ini handling, mirroring the tested C# IniText / EngineIniManager / IniCoordinator.
#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace isle {

using KeyValues = std::vector<std::pair<std::string, std::string>>;

// The app's log setting.
const KeyValues& app_keys();
constexpr const char* kIniSection = "Core.Log";
// The game's own log clean-up (Unreal FMaintenance::DeleteOldLogs at game start): how many old logs to keep.
constexpr const char* kLogFilesSection = "LogFiles";
constexpr const char* kKeepLogsKey = "MaxLogFilesOnDisk";
// Engine.ini, its backups and GameUserSettings.ini are a few KB. A larger file is left alone, not read (audit 2026-12-12).
constexpr size_t kMaxIniBytes = 1 << 20;

// One "key=value" line in one section.
struct IniEntry {
  std::string section, key, value;
};

// ---- Text edits that touch nothing but the requested keys in one section ----
struct EnsureResult {
  std::string text;
  std::vector<std::string> added, conflicting;
  bool created_section = false;
};
EnsureResult ini_ensure_keys(const std::string& text, const std::string& section, const KeyValues& keys);
// Removes key=value lines only where the value is still the given one.
std::string ini_remove_keys(const std::string& text, const std::string& section, const KeyValues& keys,
                            bool remove_section_if_empty);
// Value of a key in the LAST section with this name; found=false if absent.
std::string ini_get(const std::string& text, const std::string& section, const std::string& key, bool& found);

// ---- File encoding ----
enum class IniEncoding { Utf8, Utf8Bom, Utf16Le };
std::string ini_decode(const std::vector<unsigned char>& bytes, IniEncoding& enc);
std::vector<unsigned char> ini_encode(const std::string& text, IniEncoding enc);

// ---- What the app itself put into Engine.ini, so it removes only that ----
struct IniOwnership {
  std::vector<IniEntry> added;               // lines the app wrote, with the value it wrote
  std::vector<std::string> created_sections;  // sections the app created (removed again when empty)
  bool created_file = false;
  std::string ini_path, applied_at_local;  // applied_at_local: when the [Core.Log] lines were last added, local time
};
void clear_ownership(IniOwnership& own);

// The result code for an error text from EngineIni or IniCoordinator ("ini-read-only", "backup-missing", ...; "" for none).
// Any text not written here is Windows' own, from saving the file: "ini-not-saved" (that text goes to the app's log only).
const char* ini_error_code(const std::string& error);

enum class IniStatus { NoConfigFolder, NotApplied, Applied, Conflict };
const char* ini_status_name(IniStatus s);

struct BackupInfo {
  std::string name, path;
  uint64_t size = 0;
  bool original = false;
};

class EngineIni {
 public:
  static constexpr size_t kMaxBackups = 3;    // plus the original (owner 2026-12-13: "why so many backups?")
  // config_root: %LOCALAPPDATA%\TheIsle\Saved\Config ; backup_dir: %LOCALAPPDATA%\IsleCompanion\backups
  EngineIni(std::string config_root, std::string backup_dir);

  std::string find_ini_path() const;  // WindowsClient first, then Windows; empty if neither folder exists
  IniStatus status() const;  // of the [Core.Log] lines
  // True if Engine.ini already holds every wanted line (or the user's own value for it) and none of the app's
  // unwanted ones.
  bool in_sync(const std::vector<IniEntry>& desired, const IniOwnership& own) const;
  // Adds missing wanted lines and removes the app's own lines that are no longer wanted, in one write with a backup
  // first. Lines the user set to other values are left alone. False with error on failure (nothing changed).
  bool sync(const std::vector<IniEntry>& desired, IniOwnership& own, std::string& error);
  int current_int(const std::string& section, const std::string& key) const;  // -1 if absent
  std::vector<BackupInfo> list_backups(bool include_original) const;
  bool restore(const std::string& backup_name, IniOwnership& own, std::string& error);
  // Makes sure a copy of this content is kept. False (with error) if it could not be saved: callers then make no change.
  bool backup(const std::string& path, std::string& error);
  const std::string& backup_dir() const { return backup_dir_; }
  std::string original_backup_path() const;

 private:
  std::string new_backup_path() const;
  bool read_current(std::string& path, bool& exists, std::string& text, IniEncoding& enc, std::string& error) const;
  std::string config_root_, backup_dir_;
};

// Keeps Engine.ini as the settings want it, writing only while the game is closed.
struct IniPolicy {
  bool logging_enabled = true;
  bool only_while_app_runs = false;
  int keep_logs = 1;  // owner 2026-12-11: default 1. [LogFiles] MaxLogFilesOnDisk; below 0: leave the game's default (no line)
};
// The lines Engine.ini should hold for this policy (none when logging is off).
std::vector<IniEntry> desired_entries(const IniPolicy& p);

class IniCoordinator {
 public:
  IniCoordinator(EngineIni& ini, IniPolicy& policy, IniOwnership& own) : ini_(ini), policy_(policy), own_(own) {}
  // Returns true if the ownership record changed (caller saves settings).
  bool tick(bool game_running);
  // At exit in "only while the app runs" mode; false if the lines had to stay (game running) or removal failed.
  bool on_exit(bool game_running, bool& changed);
  void forget_failure() { failed_ = false; }

  IniStatus status() const { return status_; }
  bool waiting_for_game_to_close() const { return waiting_; }
  const std::string& last_error() const { return error_; }

 private:
  std::string signature() const;
  EngineIni& ini_;
  IniPolicy& policy_;
  IniOwnership& own_;
  IniStatus status_ = IniStatus::NotApplied;
  bool waiting_ = false;
  std::string error_;
  bool failed_ = false;
  std::string failed_sig_;
  double failed_at_ = 0;
};

}  // namespace isle
