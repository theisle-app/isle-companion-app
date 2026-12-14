#include "log_tailer.h"

#include <cstring>

#include "log_parser.h"
#include "platform.h"

namespace isle {

static constexpr size_t kSig = 64;

LogTailer::LogTailer(std::string path, size_t max_bytes_per_poll)
    : path_(std::move(path)), max_per_poll_(max_bytes_per_poll) {}

void LogTailer::reset() {
  offset_ = 0;
  sig_.clear();
  have_sig_ = false;
  partial_.clear();
}

std::vector<std::string> LogTailer::poll(bool& restarted) {
  restarted = false;
  more_ = false;
  std::vector<std::string> lines;

  std::vector<unsigned char> head;
  uint64_t size = 0;
  if (!read_shared(path_, 0, kSig, head, size)) {
    if (exists_) reset();
    exists_ = false;
    return lines;
  }
  exists_ = true;
  bool same = have_sig_ && head.size() >= sig_.size() && std::memcmp(head.data(), sig_.data(), sig_.size()) == 0;
  if (!same || size < offset_) {
    reset();
    restarted = true;
  }
  if (!have_sig_ || sig_.size() < kSig) {
    sig_ = head;
    have_sig_ = true;
  }
  if (size <= offset_) return lines;

  std::vector<unsigned char> buf;
  uint64_t size2 = 0;
  if (!read_shared(path_, offset_, max_per_poll_, buf, size2)) return lines;
  size_t start = 0;
  if (offset_ == 0 && buf.size() >= 3 && buf[0] == 0xEF && buf[1] == 0xBB && buf[2] == 0xBF) start = 3;
  offset_ += buf.size();
  more_ = offset_ < size2;
  split(buf.data() + start, buf.size() - start, lines);
  return lines;
}

// The log is UTF-8: a line break is always a single '\n' byte, so splitting bytes never cuts a character.
void LogTailer::split(const unsigned char* data, size_t n, std::vector<std::string>& lines) {
  size_t ls = 0;
  for (size_t i = 0; i < n; i++) {
    if (data[i] != '\n') continue;
    size_t end = i;
    if (partial_.empty()) {
      if (end > ls && data[end - 1] == '\r') end--;
      std::string_view v(reinterpret_cast<const char*>(data + ls), end - ls);
      if (may_matter(v)) lines.emplace_back(v);
    } else {
      partial_.append(reinterpret_cast<const char*>(data + ls), end - ls);
      if (!partial_.empty() && partial_.back() == '\r') partial_.pop_back();
      if (may_matter(partial_)) lines.push_back(partial_);
      partial_.clear();
    }
    ls = i + 1;
  }
  if (ls < n) {
    partial_.append(reinterpret_cast<const char*>(data + ls), n - ls);
    if (partial_.size() > (1u << 20)) partial_.clear();  // a runaway line: drop it rather than grow forever
  }
}

}  // namespace isle
