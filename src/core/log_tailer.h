// Follows a log file another program is writing. Each poll opens the file (full sharing), reads only what was added,
// and closes it, so the game can always write, rename and replace its log. A new game session is noticed when the
// first 64 bytes change or the file gets shorter; the new log is then read from the top. Large logs are read in
// slices. Mirrors the tested C# LogTailer.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace isle {

class LogTailer {
 public:
  explicit LogTailer(std::string path, size_t max_bytes_per_poll = 4u << 20);

  // New complete lines that pass may_matter() (others are dropped without being kept). restarted is true when this
  // poll began reading a different file than before.
  std::vector<std::string> poll(bool& restarted);

  bool file_exists() const { return exists_; }
  bool more_available() const { return more_; }
  uint64_t offset() const { return offset_; }
  const std::string& path() const { return path_; }

 private:
  void reset();
  void split(const unsigned char* data, size_t n, std::vector<std::string>& lines);
  std::string path_;
  size_t max_per_poll_;
  uint64_t offset_ = 0;
  std::vector<unsigned char> sig_;
  bool have_sig_ = false;
  std::string partial_;
  bool exists_ = false;
  bool more_ = false;
};

}  // namespace isle
