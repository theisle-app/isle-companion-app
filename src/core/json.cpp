#include "json.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace isle {

// Length of a valid UTF-8 sequence starting at s[i], or 0 if invalid.
static size_t utf8_len(const std::string& s, size_t i) {
  unsigned char c = static_cast<unsigned char>(s[i]);
  size_t n = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
  if (n == 0 || i + n > s.size()) return 0;
  for (size_t k = 1; k < n; k++)
    if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return 0;
  if (n == 2 && c < 0xC2) return 0;  // overlong
  return n;
}

// Invalid UTF-8 (which would make the whole message undeliverable to the page) becomes U+FFFD.
std::string json_escape(const std::string& in) {
  std::string s;
  s.reserve(in.size());
  for (size_t i = 0; i < in.size();) {
    size_t n = utf8_len(in, i);
    if (n == 0) { s += "\xEF\xBF\xBD"; i++; continue; }
    s.append(in, i, n);
    i += n;
  }
  std::string o;
  o.reserve(s.size() + 2);
  o += '"';
  for (unsigned char c : s) {
    switch (c) {
      case '"': o += "\\\""; break;
      case '\\': o += "\\\\"; break;
      case '\n': o += "\\n"; break;
      case '\r': o += "\\r"; break;
      case '\t': o += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof buf, "\\u%04x", c);
          o += buf;
        } else {
          o += static_cast<char>(c);
        }
    }
  }
  o += '"';
  return o;
}

void JsonWriter::comma() {
  if (after_key_) { after_key_ = false; return; }
  if (!first_.empty()) {
    if (!first_.back()) out_ += ',';
    first_.back() = false;
  }
}
JsonWriter& JsonWriter::begin_object() { comma(); out_ += '{'; first_.push_back(true); return *this; }
JsonWriter& JsonWriter::end_object() { out_ += '}'; first_.pop_back(); return *this; }
JsonWriter& JsonWriter::begin_array() { comma(); out_ += '['; first_.push_back(true); return *this; }
JsonWriter& JsonWriter::end_array() { out_ += ']'; first_.pop_back(); return *this; }
JsonWriter& JsonWriter::key(const std::string& k) { comma(); out_ += json_escape(k); out_ += ':'; after_key_ = true; return *this; }
JsonWriter& JsonWriter::value(const std::string& s) { comma(); out_ += json_escape(s); return *this; }
JsonWriter& JsonWriter::value(const char* s) { return value(std::string(s ? s : "")); }
JsonWriter& JsonWriter::value(double d, int decimals) {
  comma();
  if (!std::isfinite(d)) { out_ += "null"; return *this; }
  char buf[64];
  std::snprintf(buf, sizeof buf, "%.*f", decimals, d);
  out_ += buf;
  return *this;
}
JsonWriter& JsonWriter::value(int64_t i) { comma(); out_ += std::to_string(i); return *this; }
JsonWriter& JsonWriter::value(bool b) { comma(); out_ += b ? "true" : "false"; return *this; }
JsonWriter& JsonWriter::null() { comma(); out_ += "null"; return *this; }
JsonWriter& JsonWriter::raw(const std::string& json) { comma(); out_ += json; return *this; }

// ---- Parser ----
const JsonValue* JsonValue::get(const std::string& k) const {
  if (type != Type::Object) return nullptr;
  auto it = obj.find(k);
  return it == obj.end() ? nullptr : &it->second;
}
std::string JsonValue::get_string(const std::string& k, const std::string& def) const {
  auto v = get(k);
  return v && v->type == Type::String ? v->str : def;
}
bool JsonValue::get_bool(const std::string& k, bool def) const {
  auto v = get(k);
  return v && v->type == Type::Bool ? v->b : def;
}
double JsonValue::get_number(const std::string& k, double def) const {
  auto v = get(k);
  return v && v->type == Type::Number ? v->num : def;
}

int clamp_to_int(double v, int lo, int hi, int def) {
  if (!(v == v)) return def;   // NaN
  if (v <= lo) return lo;
  if (v >= hi) return hi;
  return static_cast<int>(v);
}

int JsonValue::get_int(const std::string& k, int def, int lo, int hi) const {
  auto v = get(k);
  return v && v->type == Type::Number ? clamp_to_int(v->num, lo, hi, def) : def;
}

namespace {
struct Parser {
  const std::string& s;
  size_t i = 0;
  int depth = 0;
  void ws() { while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) i++; }
  bool lit(const char* w) {
    size_t n = 0;
    while (w[n]) n++;
    if (s.compare(i, n, w) != 0) return false;
    i += n;
    return true;
  }
  static void put_utf8(std::string& o, unsigned cp) {
    if (cp < 0x80) o += static_cast<char>(cp);
    else if (cp < 0x800) { o += static_cast<char>(0xC0 | (cp >> 6)); o += static_cast<char>(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) { o += static_cast<char>(0xE0 | (cp >> 12)); o += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); o += static_cast<char>(0x80 | (cp & 0x3F)); }
    else { o += static_cast<char>(0xF0 | (cp >> 18)); o += static_cast<char>(0x80 | ((cp >> 12) & 0x3F)); o += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); o += static_cast<char>(0x80 | (cp & 0x3F)); }
  }
  bool hex4(unsigned& v) {
    if (i + 4 > s.size()) return false;
    v = 0;
    for (int k = 0; k < 4; k++) {
      char c = s[i++];
      v <<= 4;
      if (c >= '0' && c <= '9') v |= c - '0';
      else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
      else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
      else return false;
    }
    return true;
  }
  bool string(std::string& o) {
    if (i >= s.size() || s[i] != '"') return false;
    i++;
    while (i < s.size()) {
      char c = s[i++];
      if (c == '"') return true;
      if (c != '\\') { o += c; continue; }
      if (i >= s.size()) return false;
      char e = s[i++];
      switch (e) {
        case '"': o += '"'; break;
        case '\\': o += '\\'; break;
        case '/': o += '/'; break;
        case 'b': o += '\b'; break;
        case 'f': o += '\f'; break;
        case 'n': o += '\n'; break;
        case 'r': o += '\r'; break;
        case 't': o += '\t'; break;
        case 'u': {
          unsigned cp;
          if (!hex4(cp)) return false;
          if (cp >= 0xD800 && cp < 0xDC00 && i + 6 <= s.size() && s[i] == '\\' && s[i + 1] == 'u') {
            i += 2;
            unsigned lo;
            if (!hex4(lo)) return false;
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
          }
          put_utf8(o, cp);
          break;
        }
        default: return false;
      }
    }
    return false;
  }
  bool value(JsonValue& v) {
    if (++depth > 64) return false;
    ws();
    if (i >= s.size()) return false;
    char c = s[i];
    bool ok = true;
    if (c == '{') {
      v.type = JsonValue::Type::Object;
      i++;
      ws();
      if (i < s.size() && s[i] == '}') { i++; }
      else {
        while (true) {
          ws();
          std::string k;
          if (!string(k)) { ok = false; break; }
          ws();
          if (i >= s.size() || s[i] != ':') { ok = false; break; }
          i++;
          JsonValue child;
          if (!value(child)) { ok = false; break; }
          v.obj[k] = std::move(child);
          ws();
          if (i < s.size() && s[i] == ',') { i++; continue; }
          if (i < s.size() && s[i] == '}') { i++; break; }
          ok = false;
          break;
        }
      }
    } else if (c == '[') {
      v.type = JsonValue::Type::Array;
      i++;
      ws();
      if (i < s.size() && s[i] == ']') { i++; }
      else {
        while (true) {
          JsonValue child;
          if (!value(child)) { ok = false; break; }
          v.arr.push_back(std::move(child));
          ws();
          if (i < s.size() && s[i] == ',') { i++; continue; }
          if (i < s.size() && s[i] == ']') { i++; break; }
          ok = false;
          break;
        }
      }
    } else if (c == '"') {
      v.type = JsonValue::Type::String;
      ok = string(v.str);
    } else if (lit("true")) { v.type = JsonValue::Type::Bool; v.b = true; }
    else if (lit("false")) { v.type = JsonValue::Type::Bool; v.b = false; }
    else if (lit("null")) { v.type = JsonValue::Type::Null; }
    else {
      const char* start = s.c_str() + i;
      char* end = nullptr;
      v.num = std::strtod(start, &end);
      if (end == start) ok = false;
      else { v.type = JsonValue::Type::Number; i += static_cast<size_t>(end - start); }
    }
    depth--;
    return ok;
  }
};
}  // namespace

bool json_parse(const std::string& text, JsonValue& out) {
  Parser p{text};
  if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF) p.i = 3;  // UTF-8 BOM
  if (!p.value(out)) return false;
  p.ws();
  return p.i == text.size();
}

}  // namespace isle
