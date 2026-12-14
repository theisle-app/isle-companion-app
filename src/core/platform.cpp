#include "platform.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shlobj.h>
#include <tlhelp32.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#endif

namespace isle {

#ifdef _WIN32

static std::wstring W(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}
static std::string U(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
  std::string s(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
  return s;
}
static std::string last_error_text() {
  DWORD e = GetLastError();
  wchar_t* buf = nullptr;
  FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e,
                 0, reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
  std::string msg = buf ? U(buf) : ("error " + std::to_string(e));
  if (buf) LocalFree(buf);
  while (!msg.empty() && (msg.back() == '\n' || msg.back() == '\r' || msg.back() == ' ')) msg.pop_back();
  return msg;
}

bool read_shared(const std::string& path, uint64_t offset, size_t max_bytes, std::vector<unsigned char>& out,
                 uint64_t& size_out) {
  out.clear();
  HANDLE h = CreateFileW(W(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  LARGE_INTEGER sz;
  if (!GetFileSizeEx(h, &sz)) { CloseHandle(h); return false; }
  size_out = static_cast<uint64_t>(sz.QuadPart);
  if (offset < size_out && max_bytes > 0) {
    uint64_t want = size_out - offset;
    if (want > max_bytes) want = max_bytes;
    out.resize(static_cast<size_t>(want));
    LARGE_INTEGER pos;
    pos.QuadPart = static_cast<LONGLONG>(offset);
    SetFilePointerEx(h, pos, nullptr, FILE_BEGIN);
    size_t got = 0;
    while (got < out.size()) {
      DWORD n = 0;
      DWORD chunk = static_cast<DWORD>(std::min<size_t>(out.size() - got, 1 << 20));
      if (!ReadFile(h, out.data() + got, chunk, &n, nullptr) || n == 0) break;
      got += n;
    }
    out.resize(got);
  }
  CloseHandle(h);
  return true;
}

bool file_exists(const std::string& path) {
  DWORD a = GetFileAttributesW(W(path).c_str());
  return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
bool dir_exists(const std::string& path) {
  DWORD a = GetFileAttributesW(W(path).c_str());
  return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
bool is_read_only(const std::string& path) {
  DWORD a = GetFileAttributesW(W(path).c_str());
  return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_READONLY);
}
bool make_dirs(const std::string& path) {
  if (dir_exists(path)) return true;
  int r = SHCreateDirectoryExW(nullptr, W(path).c_str(), nullptr);
  return r == ERROR_SUCCESS || r == ERROR_ALREADY_EXISTS || dir_exists(path);
}
bool delete_file(const std::string& path) { return DeleteFileW(W(path).c_str()) != 0; }
bool clear_read_only(const std::string& path) {
  DWORD a = GetFileAttributesW(W(path).c_str());
  if (a == INVALID_FILE_ATTRIBUTES) return false;
  return SetFileAttributesW(W(path).c_str(), a & ~static_cast<DWORD>(FILE_ATTRIBUTE_READONLY)) != 0;
}
bool write_file(const std::string& path, const std::vector<unsigned char>& data) {
  HANDLE h = CreateFileW(W(path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  DWORD n = 0;
  bool ok = data.empty() || (WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &n, nullptr) && n == data.size());
  CloseHandle(h);
  return ok;
}
bool write_atomic(const std::string& path, const std::vector<unsigned char>& data, std::string& error) {
  std::string tmp = path + ".isle-companion.tmp";
  if (!write_file(tmp, data)) { error = last_error_text(); DeleteFileW(W(tmp).c_str()); return false; }
  if (!MoveFileExW(W(tmp).c_str(), W(path).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    error = last_error_text();
    DeleteFileW(W(tmp).c_str());
    return false;
  }
  return true;
}
bool move_file(const std::string& from, const std::string& to) {
  return MoveFileExW(W(from).c_str(), W(to).c_str(), MOVEFILE_WRITE_THROUGH) != 0;
}
bool copy_file_to(const std::string& from, const std::string& to) {
  return CopyFileW(W(from).c_str(), W(to).c_str(), FALSE) != 0;
}
std::vector<DirEntry> list_files(const std::string& dir) {
  std::vector<DirEntry> r;
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileW(W(join_path(dir, "*")).c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return r;
  do {
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
    DirEntry e;
    e.name = U(fd.cFileName);
    e.size = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
    r.push_back(e);
  } while (FindNextFileW(h, &fd));
  FindClose(h);
  return r;
}
std::string local_app_data() {
  PWSTR p = nullptr;
  std::string r;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p))) r = U(p);
  if (p) CoTaskMemFree(p);
  return r;
}
std::string local_stamp() {
  SYSTEMTIME t;
  GetLocalTime(&t);
  char buf[40];
  std::snprintf(buf, sizeof buf, "%04d%02d%02d-%02d%02d%02d-%03d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
                t.wSecond, t.wMilliseconds);
  return buf;
}
std::string local_time_text() {
  SYSTEMTIME t;
  GetLocalTime(&t);
  char buf[40];
  std::snprintf(buf, sizeof buf, "%04d-%02d-%02d %02d:%02d:%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
  return buf;
}
bool process_running(const std::string& exe_name) {
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE) return false;
  PROCESSENTRY32W pe;
  pe.dwSize = sizeof pe;
  bool found = false;
  std::wstring want = W(exe_name);
  if (Process32FirstW(snap, &pe)) {
    do {
      if (_wcsicmp(pe.szExeFile, want.c_str()) == 0) { found = true; break; }
    } while (Process32NextW(snap, &pe));
  }
  CloseHandle(snap);
  return found;
}

bool other_isle_running(const std::string& evrima) {
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE) return false;
  PROCESSENTRY32W pe;
  pe.dwSize = sizeof pe;
  bool found = false;
  for (BOOL ok = Process32FirstW(snap, &pe); ok && !found; ok = Process32NextW(snap, &pe)) {
    std::string name;   // these names are plain ASCII; anything else cannot match
    for (const wchar_t* p = pe.szExeFile; *p; p++) name += *p < 128 ? static_cast<char>(*p) : '?';
    found = is_other_isle(name, evrima);
  }
  CloseHandle(snap);
  return found;
}

#else  // ---------------- Linux (tests) ----------------

bool read_shared(const std::string& path, uint64_t offset, size_t max_bytes, std::vector<unsigned char>& out,
                 uint64_t& size_out) {
  out.clear();
  FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) return false;
  std::fseek(f, 0, SEEK_END);
  long sz = std::ftell(f);
  size_out = sz < 0 ? 0 : static_cast<uint64_t>(sz);
  if (offset < size_out && max_bytes > 0) {
    uint64_t want = size_out - offset;
    if (want > max_bytes) want = max_bytes;
    out.resize(static_cast<size_t>(want));
    std::fseek(f, static_cast<long>(offset), SEEK_SET);
    size_t got = std::fread(out.data(), 1, out.size(), f);
    out.resize(got);
  }
  std::fclose(f);
  return true;
}
bool file_exists(const std::string& path) { struct stat st; return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode); }
bool dir_exists(const std::string& path) { struct stat st; return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode); }
bool is_read_only(const std::string& path) {
  struct stat st;
  return stat(path.c_str(), &st) == 0 && !(st.st_mode & (S_IWUSR | S_IWGRP | S_IWOTH));
}
bool make_dirs(const std::string& path) {
  if (path.empty() || dir_exists(path)) return true;
  make_dirs(parent_dir(path));
  return mkdir(path.c_str(), 0755) == 0 || dir_exists(path);
}
bool delete_file(const std::string& path) { return unlink(path.c_str()) == 0; }
bool clear_read_only(const std::string& path) {
  struct stat st;
  if (stat(path.c_str(), &st) != 0) return false;
  return chmod(path.c_str(), st.st_mode | S_IWUSR) == 0;
}
bool write_file(const std::string& path, const std::vector<unsigned char>& data) {
  FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) return false;
  bool ok = data.empty() || std::fwrite(data.data(), 1, data.size(), f) == data.size();
  return std::fclose(f) == 0 && ok;
}
bool write_atomic(const std::string& path, const std::vector<unsigned char>& data, std::string& error) {
  std::string tmp = path + ".isle-companion.tmp";
  if (!write_file(tmp, data)) { error = std::strerror(errno); unlink(tmp.c_str()); return false; }
  if (std::rename(tmp.c_str(), path.c_str()) != 0) { error = std::strerror(errno); unlink(tmp.c_str()); return false; }
  return true;
}
bool move_file(const std::string& from, const std::string& to) {
  if (file_exists(to)) return false;  // same as Windows MoveFileEx without REPLACE_EXISTING
  return std::rename(from.c_str(), to.c_str()) == 0;
}
bool copy_file_to(const std::string& from, const std::string& to) {
  std::vector<unsigned char> d;
  return read_all_shared(from, d) && write_file(to, d);
}
std::vector<DirEntry> list_files(const std::string& dir) {
  std::vector<DirEntry> r;
  DIR* d = opendir(dir.c_str());
  if (!d) return r;
  while (dirent* e = readdir(d)) {
    std::string p = join_path(dir, e->d_name);
    struct stat st;
    if (stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode)) r.push_back({e->d_name, static_cast<uint64_t>(st.st_size)});
  }
  closedir(d);
  return r;
}
std::string local_app_data() {
  if (const char* v = std::getenv("ISLE_LOCALAPPDATA")) return v;
  const char* h = std::getenv("HOME");
  return std::string(h ? h : "/tmp") + "/.local/share";
}
std::string local_stamp() {
  timeval tv;
  gettimeofday(&tv, nullptr);
  std::tm t{};
  time_t s = tv.tv_sec;
  localtime_r(&s, &t);
  char buf[40];
  std::snprintf(buf, sizeof buf, "%04d%02d%02d-%02d%02d%02d-%03d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour,
                t.tm_min, t.tm_sec, static_cast<int>(tv.tv_usec / 1000));
  return buf;
}
std::string local_time_text() {
  time_t s = std::time(nullptr);
  std::tm t{};
  localtime_r(&s, &t);
  char buf[40];
  std::strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S", &t);
  return buf;
}
bool process_running(const std::string&) { return false; }
bool other_isle_running(const std::string&) { return false; }

#endif

bool read_all_shared(const std::string& path, std::vector<unsigned char>& out) {
  uint64_t size = 0;
  return read_shared(path, 0, static_cast<size_t>(-1) >> 1, out, size);
}

bool read_all_capped(const std::string& path, std::vector<unsigned char>& out, size_t cap, bool* too_big) {
  if (too_big) *too_big = false;
  uint64_t size = 0;
  if (!read_shared(path, 0, cap + 1, out, size)) return false;
  if (size > cap || out.size() > cap) {
    out.clear();
    if (too_big) *too_big = true;
    return false;
  }
  return true;
}

std::string join_path(const std::string& a, const std::string& b) {
  if (a.empty()) return b;
#ifdef _WIN32
  const char sep = '\\';
#else
  const char sep = '/';
#endif
  if (a.back() == '\\' || a.back() == '/') return a + b;
  return a + sep + b;
}

std::string parent_dir(const std::string& path) {
  auto i = path.find_last_of("\\/");
  return i == std::string::npos ? std::string() : path.substr(0, i);
}

double now_unix() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count() / 1000.0;
}

bool is_app_copy(const std::string& running, const std::string& me) {
  auto lower = [](const std::string& x) {
    std::string r;
    for (char c : x) r += static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
    return r;
  };
  std::string p = lower(running), m = lower(me), old = m + ".old";
  if (m.empty() || p.empty()) return false;
  if (p == m) return true;
  return p.size() >= old.size() && p.compare(0, old.size(), old) == 0 && (p.size() == old.size() || p[old.size()] == '-');
}

bool is_other_isle(const std::string& exe_name, const std::string& evrima) {
  std::string n, e;
  for (char c : exe_name) n += static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
  for (char c : evrima) e += static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
  const std::string end = "-shipping.exe";
  return n != e && n.rfind("theisle", 0) == 0 && n.size() > end.size() && n.compare(n.size() - end.size(), end.size(), end) == 0 &&
         n.find("server") == std::string::npos;
}

}  // namespace isle
