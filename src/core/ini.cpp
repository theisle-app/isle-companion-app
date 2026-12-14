#include "ini.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <functional>

#include "platform.h"

namespace isle {

const KeyValues& app_keys() {
  static const KeyValues k = {{"LogNetPlayerMovement", "VeryVerbose"}, {"LogPlayerController", "Verbose"}};
  return k;
}

const char* ini_status_name(IniStatus s) {
  switch (s) {
    case IniStatus::NoConfigFolder: return "NoConfigFolder";
    case IniStatus::Applied: return "Applied";
    case IniStatus::Conflict: return "Conflict";
    default: return "NotApplied";
  }
}

// ---------- text helpers ----------
static std::string trim(const std::string& s) {
  size_t a = 0, b = s.size();
  while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) a++;
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) b--;
  return s.substr(a, b - a);
}
static bool iequals(const std::string& a, const std::string& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); i++)
    if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
  return true;
}
static std::string detect_newline(const std::string& t) {
  if (t.find("\r\n") != std::string::npos) return "\r\n";
  if (t.find('\n') != std::string::npos) return "\n";
  return "\r\n";
}
static std::vector<std::string> split_lines(const std::string& text, bool& ends_nl) {
  ends_nl = !text.empty() && text.back() == '\n';
  std::vector<std::string> lines;
  std::string cur;
  for (size_t i = 0; i < text.size(); i++) {
    char c = text[i];
    if (c == '\r' && i + 1 < text.size() && text[i + 1] == '\n') continue;
    if (c == '\n') { lines.push_back(cur); cur.clear(); continue; }
    cur += c;
  }
  if (!ends_nl) lines.push_back(cur);
  if (lines.size() == 1 && lines[0].empty()) lines.clear();
  return lines;
}
static std::string join_lines(const std::vector<std::string>& lines, const std::string& nl, bool ends_nl) {
  if (lines.empty()) return "";
  std::string s;
  for (size_t i = 0; i < lines.size(); i++) {
    if (i) s += nl;
    s += lines[i];
  }
  if (ends_nl) s += nl;
  return s;
}
static bool is_header(const std::string& line, std::string* name = nullptr) {
  std::string t = trim(line);
  if (t.size() > 2 && t.front() == '[' && t.back() == ']') {
    if (name) *name = trim(t.substr(1, t.size() - 2));
    return true;
  }
  return false;
}
// [start, end): start = header line index, end = next header or size. start = -1 if absent. Uses the LAST header.
static std::pair<long, long> find_section(const std::vector<std::string>& lines, const std::string& section) {
  long start = -1;
  for (size_t i = 0; i < lines.size(); i++) {
    std::string n;
    if (is_header(lines[i], &n) && iequals(n, section)) start = static_cast<long>(i);
  }
  if (start < 0) return {-1, -1};
  long end = static_cast<long>(lines.size());
  for (size_t i = static_cast<size_t>(start) + 1; i < lines.size(); i++)
    if (is_header(lines[i])) { end = static_cast<long>(i); break; }
  return {start, end};
}
static bool parse_kv(const std::string& line, std::string& k, std::string& v) {
  std::string t = trim(line);
  if (t.empty() || t[0] == ';' || t[0] == '#') return false;
  size_t eq = t.find('=');
  if (eq == std::string::npos || eq == 0) return false;
  k = trim(t.substr(0, eq));
  v = trim(t.substr(eq + 1));
  return true;
}
static bool find_key(const std::vector<std::string>& lines, std::pair<long, long> r, const std::string& key,
                     std::string& value) {
  bool found = false;
  if (r.first < 0) return false;
  for (long i = r.first + 1; i < r.second; i++) {
    std::string k, v;
    if (parse_kv(lines[static_cast<size_t>(i)], k, v) && iequals(k, key)) { value = v; found = true; }
  }
  return found;
}

EnsureResult ini_ensure_keys(const std::string& text, const std::string& section, const KeyValues& keys) {
  EnsureResult r;
  std::string nl = detect_newline(text);
  bool ends_nl;
  auto lines = split_lines(text, ends_nl);
  auto range = find_section(lines, section);
  KeyValues missing;
  for (const auto& kv : keys) {
    std::string v;
    if (!find_key(lines, range, kv.first, v)) missing.push_back(kv);
    else if (!iequals(v, kv.second)) r.conflicting.push_back(kv.first);
  }
  if (missing.empty()) { r.text = text; return r; }
  std::vector<std::string> add;
  for (const auto& kv : missing) add.push_back(kv.first + "=" + kv.second);
  if (range.first < 0) {
    while (!lines.empty() && trim(lines.back()).empty()) lines.pop_back();
    if (!lines.empty()) lines.push_back("");
    lines.push_back("[" + section + "]");
    lines.insert(lines.end(), add.begin(), add.end());
    r.created_section = true;
    ends_nl = true;
  } else {
    long at = range.second;
    while (at > range.first + 1 && trim(lines[static_cast<size_t>(at - 1)]).empty()) at--;
    lines.insert(lines.begin() + at, add.begin(), add.end());
    if (static_cast<size_t>(at) + add.size() == lines.size()) ends_nl = true;
  }
  for (const auto& kv : missing) r.added.push_back(kv.first);
  r.text = join_lines(lines, nl, ends_nl);
  return r;
}

std::string ini_remove_keys(const std::string& text, const std::string& section, const KeyValues& keys,
                            bool remove_section_if_empty) {
  std::string nl = detect_newline(text);
  bool ends_nl;
  auto lines = split_lines(text, ends_nl);
  auto range = find_section(lines, section);
  if (range.first < 0) return text;
  bool changed = false;
  for (long i = range.second - 1; i > range.first; i--) {
    std::string k, v;
    if (!parse_kv(lines[static_cast<size_t>(i)], k, v)) continue;
    for (const auto& kv : keys) {
      if (iequals(k, kv.first) && iequals(v, kv.second)) {
        lines.erase(lines.begin() + i);
        range.second--;
        changed = true;
        break;
      }
    }
  }
  if (!changed) return text;
  if (remove_section_if_empty) {
    bool empty = true;
    for (long i = range.first + 1; i < range.second; i++)
      if (!trim(lines[static_cast<size_t>(i)]).empty()) { empty = false; break; }
    if (empty) {
      lines.erase(lines.begin() + range.first, lines.begin() + range.second);
      size_t start = static_cast<size_t>(range.first);
      if (start > 0 && start == lines.size() && trim(lines[start - 1]).empty()) lines.erase(lines.begin() + (start - 1));
    }
  }
  return join_lines(lines, nl, ends_nl);
}

std::string ini_get(const std::string& text, const std::string& section, const std::string& key, bool& found) {
  bool ends_nl;
  auto lines = split_lines(text, ends_nl);
  std::string v;
  found = find_key(lines, find_section(lines, section), key, v);
  return v;
}

// ---------- encodings ----------
static void append_utf8(std::string& o, uint32_t cp) {
  if (cp < 0x80) o += static_cast<char>(cp);
  else if (cp < 0x800) { o += static_cast<char>(0xC0 | (cp >> 6)); o += static_cast<char>(0x80 | (cp & 0x3F)); }
  else if (cp < 0x10000) { o += static_cast<char>(0xE0 | (cp >> 12)); o += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); o += static_cast<char>(0x80 | (cp & 0x3F)); }
  else { o += static_cast<char>(0xF0 | (cp >> 18)); o += static_cast<char>(0x80 | ((cp >> 12) & 0x3F)); o += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); o += static_cast<char>(0x80 | (cp & 0x3F)); }
}

std::string ini_decode(const std::vector<unsigned char>& b, IniEncoding& enc) {
  if (b.size() >= 2 && b[0] == 0xFF && b[1] == 0xFE) {
    enc = IniEncoding::Utf16Le;
    std::string o;
    for (size_t i = 2; i + 1 < b.size(); i += 2) {
      uint32_t u = b[i] | (b[i + 1] << 8);
      if (u >= 0xD800 && u < 0xDC00 && i + 3 < b.size()) {
        uint32_t lo = b[i + 2] | (b[i + 3] << 8);
        if (lo >= 0xDC00 && lo < 0xE000) { u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00); i += 2; }
      }
      append_utf8(o, u);
    }
    return o;
  }
  if (b.size() >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF) {
    enc = IniEncoding::Utf8Bom;
    return std::string(b.begin() + 3, b.end());
  }
  enc = IniEncoding::Utf8;
  return std::string(b.begin(), b.end());
}

std::vector<unsigned char> ini_encode(const std::string& t, IniEncoding enc) {
  std::vector<unsigned char> o;
  if (enc == IniEncoding::Utf16Le) {
    o = {0xFF, 0xFE};
    for (size_t i = 0; i < t.size();) {
      unsigned char c = static_cast<unsigned char>(t[i]);
      uint32_t cp;
      int n;
      if (c < 0x80) { cp = c; n = 1; }
      else if ((c >> 5) == 6 && i + 1 < t.size()) { cp = ((c & 0x1F) << 6) | (t[i + 1] & 0x3F); n = 2; }
      else if ((c >> 4) == 14 && i + 2 < t.size()) { cp = ((c & 0x0F) << 12) | ((t[i + 1] & 0x3F) << 6) | (t[i + 2] & 0x3F); n = 3; }
      else if ((c >> 3) == 30 && i + 3 < t.size()) { cp = ((c & 0x07) << 18) | ((t[i + 1] & 0x3F) << 12) | ((t[i + 2] & 0x3F) << 6) | (t[i + 3] & 0x3F); n = 4; }
      else { cp = 0xFFFD; n = 1; }
      i += static_cast<size_t>(n);
      if (cp >= 0x10000) {
        uint32_t v = cp - 0x10000;
        uint32_t hi = 0xD800 + (v >> 10), lo = 0xDC00 + (v & 0x3FF);
        o.push_back(hi & 0xFF); o.push_back(hi >> 8); o.push_back(lo & 0xFF); o.push_back(lo >> 8);
      } else {
        o.push_back(cp & 0xFF); o.push_back((cp >> 8) & 0xFF);
      }
    }
    return o;
  }
  if (enc == IniEncoding::Utf8Bom) o = {0xEF, 0xBB, 0xBF};
  o.insert(o.end(), t.begin(), t.end());
  return o;
}

// ---------- EngineIni ----------
EngineIni::EngineIni(std::string config_root, std::string backup_dir)
    : config_root_(std::move(config_root)), backup_dir_(std::move(backup_dir)) {}

std::string EngineIni::find_ini_path() const {
  for (const char* p : {"WindowsClient", "Windows"}) {
    std::string d = join_path(config_root_, p);
    if (dir_exists(d)) return join_path(d, "Engine.ini");
  }
  return {};
}

IniStatus EngineIni::status() const {
  std::string path = find_ini_path();
  if (path.empty()) return IniStatus::NoConfigFolder;
  std::vector<unsigned char> bytes;
  if (!file_exists(path) || !read_all_capped(path, bytes, kMaxIniBytes)) return IniStatus::NotApplied;
  IniEncoding enc;
  std::string text = ini_decode(bytes, enc);
  bool conflict = false;
  for (const auto& kv : app_keys()) {
    bool found;
    std::string v = ini_get(text, kIniSection, kv.first, found);
    if (!found) return IniStatus::NotApplied;
    if (!iequals(v, kv.second)) conflict = true;
  }
  return conflict ? IniStatus::Conflict : IniStatus::Applied;
}

static const char* kReadOnlyApply =
    "Engine.ini is read-only. The app leaves it as it is; clear the read-only attribute to let the app add its lines.";
static const char* kReadOnlyRemove =
    "Engine.ini is read-only, so the app's lines cannot be changed. Clear the read-only attribute, or edit the lines "
    "yourself.";

static const char* kNoFolder = "The game's config folder was not found. Start the game once first.";
static const char* kNoFolderRestore = "The game's config folder was not found.";
static const char* kTooLarge = "Engine.ini is larger than 1 MB, which a settings file never is, so the app leaves it alone.";
static const char* kUnreadable = "Engine.ini could not be read.";
static const char* kNotDeleted = "Engine.ini could not be deleted.";
static const char* kReadOnly = "Engine.ini is read-only.";
static const char* kBackupUnreadable = "Engine.ini could not be read for the backup.";
static const char* kBackupNotSaved = "The backup folder could not be written.";
static const char* kBackupUnknown = "Not a backup name.";
static const char* kBackupMissing = "That backup was not found.";

const char* ini_error_code(const std::string& error) {
  if (error.empty()) return "";
  const std::pair<const char*, const char*> known[] = {
      {kNoFolder, "ini-no-folder"}, {kNoFolderRestore, "ini-no-folder"}, {kTooLarge, "ini-too-large"},
      {kUnreadable, "ini-unreadable"}, {kNotDeleted, "ini-not-deleted"}, {kReadOnly, "ini-read-only"},
      {kReadOnlyApply, "ini-read-only-apply"}, {kReadOnlyRemove, "ini-read-only-remove"},
      {kBackupUnreadable, "backup-unreadable"}, {kBackupNotSaved, "backup-not-saved"},
      {kBackupUnknown, "backup-unknown"}, {kBackupMissing, "backup-missing"}};
  for (const auto& [text, code] : known)
    if (error == text) return code;
  return "ini-not-saved";   // the only other source of a text: Windows' own, when the file could not be written
}

static bool same_entry(const IniEntry& a, const IniEntry& b) {
  return iequals(a.section, b.section) && iequals(a.key, b.key) && iequals(a.value, b.value);
}
static bool contains_entry(const std::vector<IniEntry>& v, const IniEntry& e) {
  for (const auto& x : v)
    if (same_entry(x, e)) return true;
  return false;
}
static bool section_exists(const std::string& text, const std::string& section) {
  bool ends;
  auto lines = split_lines(text, ends);
  return find_section(lines, section).first >= 0;
}

void clear_ownership(IniOwnership& own) {
  own.added.clear();
  own.created_sections.clear();
  own.created_file = false;
  own.ini_path.clear();
  own.applied_at_local.clear();
}

bool EngineIni::read_current(std::string& path, bool& exists, std::string& text, IniEncoding& enc, std::string& error) const {
  path = find_ini_path();
  if (path.empty()) { error = kNoFolder; return false; }
  exists = file_exists(path);
  enc = IniEncoding::Utf8;
  text.clear();
  if (!exists) return true;
  std::vector<unsigned char> bytes;
  bool too_big = false;
  if (!read_all_capped(path, bytes, kMaxIniBytes, &too_big)) {
    error = too_big ? kTooLarge : kUnreadable;
    return false;
  }
  text = ini_decode(bytes, enc);
  return true;
}

bool EngineIni::in_sync(const std::vector<IniEntry>& desired, const IniOwnership& own) const {
  std::string path, text, err;
  bool exists;
  IniEncoding enc;
  if (!read_current(path, exists, text, enc, err)) return true;  // nothing can be done anyway
  for (const auto& d : desired) {
    bool found;
    ini_get(text, d.section, d.key, found);
    if (!found) return false;  // missing: add it (also when the game dropped one of ours)
  }
  for (const auto& o : own.added) {
    if (contains_entry(desired, o)) continue;
    bool found;
    std::string v = ini_get(text, o.section, o.key, found);
    if (found && iequals(v, o.value)) return false;  // ours and no longer wanted: remove it
  }
  return true;
}

bool EngineIni::sync(const std::vector<IniEntry>& desired, IniOwnership& own, std::string& error) {
  std::string path, text;
  bool exists;
  IniEncoding enc;
  if (!read_current(path, exists, text, enc, error)) return false;
  const std::string before = text;

  // 1. Our own lines that are no longer wanted (only where the value is still ours).
  std::vector<IniEntry> keep;
  for (const auto& o : own.added) {
    if (contains_entry(desired, o)) { keep.push_back(o); continue; }
    bool created = false;
    for (const auto& c : own.created_sections) created |= iequals(c, o.section);
    text = ini_remove_keys(text, o.section, {{o.key, o.value}}, created);
  }

  // 2. Wanted lines that are missing, section by section. A key the user set to another value stays theirs.
  std::vector<IniEntry> added_now;
  std::vector<std::string> sections;
  for (const auto& d : desired) {
    bool seen = false;
    for (const auto& x : sections) seen |= iequals(x, d.section);
    if (!seen) sections.push_back(d.section);
  }
  bool core_added = false;
  for (const auto& sec : sections) {
    KeyValues kvs;
    for (const auto& d : desired)
      if (iequals(d.section, sec)) kvs.push_back({d.key, d.value});
    auto r = ini_ensure_keys(text, sec, kvs);
    text = r.text;
    for (const auto& k : r.added) {
      for (const auto& d : desired)
        if (iequals(d.section, sec) && iequals(d.key, k)) added_now.push_back(d);
      if (iequals(sec, kIniSection)) core_added = true;
    }
    if (r.created_section) {
      bool have = false;
      for (const auto& c : own.created_sections) have |= iequals(c, sec);
      if (!have) own.created_sections.push_back(sec);
    }
  }

  if (text != before) {
    if (exists && is_read_only(path)) { error = added_now.empty() ? kReadOnlyRemove : kReadOnlyApply; return false; }
    if (exists && !backup(path, error)) return false;  // no change without a backup
    bool created_file = own.created_file || !exists;
    if (created_file && trim(text).empty()) {
      if (exists && !delete_file(path)) { error = kNotDeleted; return false; }
    } else if (!write_atomic(path, ini_encode(text, enc), error)) {
      return false;
    }
    own.created_file = created_file && file_exists(path);
  }

  // Record what is ours now.
  for (const auto& a : added_now)
    if (!contains_entry(keep, a)) keep.push_back(a);
  own.added = keep;
  std::vector<std::string> secs;
  for (const auto& c : own.created_sections)
    if (section_exists(text, c)) secs.push_back(c);
  own.created_sections = secs;
  if (own.added.empty()) {
    clear_ownership(own);
  } else {
    own.ini_path = path;
    if (core_added) own.applied_at_local = local_time_text();
  }
  return true;
}

int EngineIni::current_int(const std::string& section, const std::string& key) const {
  std::string path, text, err;
  bool exists, found;
  IniEncoding enc;
  if (!read_current(path, exists, text, enc, err)) return -1;
  std::string v = ini_get(text, section, key, found);
  return found ? std::atoi(v.c_str()) : -1;
}

std::string EngineIni::original_backup_path() const { return join_path(backup_dir_, "Engine-original.ini"); }

std::string EngineIni::new_backup_path() const {
  std::string stamp = local_stamp();
  std::string p = join_path(backup_dir_, "Engine-" + stamp + ".ini");
  for (int i = 1; file_exists(p); i++) {
    char suf[16];
    std::snprintf(suf, sizeof suf, "-%02d", i);
    p = join_path(backup_dir_, "Engine-" + stamp + suf + ".ini");
  }
  return p;
}

std::vector<BackupInfo> EngineIni::list_backups(bool include_original) const {
  std::vector<BackupInfo> r;
  for (const auto& e : list_files(backup_dir_)) {
    if (e.name.rfind("Engine-", 0) != 0 || e.name.size() < 11 || e.name.compare(e.name.size() - 4, 4, ".ini") != 0)
      continue;
    if (iequals(e.name, "Engine-original.ini")) continue;
    r.push_back({e.name, join_path(backup_dir_, e.name), e.size, false});
  }
  std::sort(r.begin(), r.end(), [](const BackupInfo& a, const BackupInfo& b) { return a.name > b.name; });
  if (include_original && file_exists(original_backup_path())) {
    std::vector<unsigned char> d;
    read_all_capped(original_backup_path(), d, kMaxIniBytes);
    r.push_back({"Engine-original.ini", original_backup_path(), d.size(), true});
  }
  return r;
}

bool EngineIni::backup(const std::string& path, std::string& error) {
  error.clear();
  make_dirs(backup_dir_);
  std::vector<unsigned char> bytes;
  if (!read_all_capped(path, bytes, kMaxIniBytes)) { error = kBackupUnreadable; return false; }
  if (!file_exists(original_backup_path()) && !write_file(original_backup_path(), bytes)) {
    error = kBackupNotSaved;
    return false;
  }
  for (const auto& b : list_backups(false)) {
    if (b.size != bytes.size()) continue;
    std::vector<unsigned char> other;
    if (read_all_capped(b.path, other, kMaxIniBytes) && other == bytes) {
      // Same content already kept: make it the newest instead of adding a copy.
      move_file(b.path, new_backup_path());
      return true;  // the content is backed up either way
    }
  }
  std::string dest = new_backup_path();
  if (!write_file(dest, bytes)) { error = kBackupNotSaved; return false; }
  auto all = list_backups(false);
  for (size_t i = kMaxBackups; i < all.size(); i++) {
    clear_read_only(all[i].path);
    delete_file(all[i].path);
  }
  return true;
}

bool EngineIni::restore(const std::string& backup_name, IniOwnership& own, std::string& error) {
  std::string path = find_ini_path();
  if (path.empty()) { error = kNoFolderRestore; return false; }
  // Only a name the backup list itself offers (no paths, devices or streams).
  std::string src;
  for (const auto& b : list_backups(true))
    if (b.name == backup_name) src = b.path;
  if (src.empty()) { error = kBackupUnknown; return false; }
  std::vector<unsigned char> bytes;
  if (!file_exists(src) || !read_all_capped(src, bytes, kMaxIniBytes)) { error = kBackupMissing; return false; }
  if (file_exists(path)) {
    if (is_read_only(path)) { error = kReadOnly; return false; }
    if (!backup(path, error)) return false;
  }
  if (!write_atomic(path, bytes, error)) return false;
  clear_ownership(own);  // ownership starts afresh
  // A copy made while logging was on holds our own lines: they stay ours, so turning logging off takes them out again.
  // Anything the very first copy (from before the app) already had is the player's own.
  IniEncoding enc;
  std::string text = ini_decode(bytes, enc), before;
  std::vector<unsigned char> orig;
  if (!read_all_capped(original_backup_path(), orig, kMaxIniBytes)) return true;   // cannot tell whose lines they are: leave them
  before = ini_decode(orig, enc);
  for (const auto& kv : app_keys()) {
    bool found, had;
    std::string v = ini_get(text, kIniSection, kv.first, found);
    ini_get(before, kIniSection, kv.first, had);
    if (found && !had && iequals(v, kv.second)) own.added.push_back({kIniSection, kv.first, kv.second});
  }
  if (own.added.empty()) return true;
  bool found, had;
  std::string keep = ini_get(text, kLogFilesSection, kKeepLogsKey, found);
  ini_get(before, kLogFilesSection, kKeepLogsKey, had);
  if (found && !had) own.added.push_back({kLogFilesSection, kKeepLogsKey, keep});
  for (const auto& a : own.added)
    if (!section_exists(before, a.section) && std::find(own.created_sections.begin(), own.created_sections.end(), a.section) == own.created_sections.end())
      own.created_sections.push_back(a.section);
  own.ini_path = path;
  return true;
}

// ---------- coordinator ----------
std::vector<IniEntry> desired_entries(const IniPolicy& p) {
  std::vector<IniEntry> d;
  if (!p.logging_enabled) return d;
  for (const auto& kv : app_keys()) d.push_back({kIniSection, kv.first, kv.second});
  if (p.keep_logs >= 0) d.push_back({kLogFilesSection, kKeepLogsKey, std::to_string(p.keep_logs)});
  return d;
}

std::string IniCoordinator::signature() const {
  std::string p = ini_.find_ini_path();
  if (p.empty() || !file_exists(p)) return p + "|missing";
  std::vector<unsigned char> d;
  bool too_big = false;
  read_all_capped(p, d, kMaxIniBytes, &too_big);
  if (too_big) return p + "|too big";   // left alone until it shrinks
  // Content plus read-only flag: any change by the user or the game re-enables a retry.
  return p + "|" + std::to_string(d.size()) + "|" + (is_read_only(p) ? "ro" : "rw") + "|" +
         std::to_string(std::hash<std::string>{}(std::string(d.begin(), d.end())));
}

bool IniCoordinator::tick(bool game_running) {
  status_ = ini_.status();
  if (status_ == IniStatus::NoConfigFolder) { waiting_ = false; return false; }
  auto desired = desired_entries(policy_);
  bool needs = !ini_.in_sync(desired, own_);
  if (game_running) {
    waiting_ = needs;
    return false;
  }
  waiting_ = false;
  if (!needs) { error_.clear(); failed_ = false; return false; }
  // After a failed write, do not retry until the file changes or a minute passes.
  if (failed_ && signature() == failed_sig_ && now_unix() - failed_at_ < 60) return false;
  std::string err;
  bool ok = ini_.sync(desired, own_, err);
  status_ = ini_.status();
  if (ok) {
    error_.clear();
    failed_ = false;
  } else {
    error_ = err;
    failed_ = true;
    failed_sig_ = signature();
    failed_at_ = now_unix();
  }
  return true;
}

bool IniCoordinator::on_exit(bool game_running, bool& changed) {
  changed = false;
  if (!policy_.only_while_app_runs || own_.added.empty()) return true;
  if (game_running) return false;
  std::string err;
  bool ok = ini_.sync({}, own_, err);
  changed = true;
  if (!ok) error_ = err;
  return ok;
}

}  // namespace isle
