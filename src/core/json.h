// Minimal JSON: a writer for messages to the web page, and a small parser for settings.json.
#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace isle {

// ---- Writer ----
class JsonWriter {
 public:
  JsonWriter& begin_object();
  JsonWriter& end_object();
  JsonWriter& begin_array();
  JsonWriter& end_array();
  JsonWriter& key(const std::string& k);
  JsonWriter& value(const std::string& s);
  JsonWriter& value(const char* s);
  JsonWriter& value(double d, int decimals = 3);
  JsonWriter& value(int64_t i);
  JsonWriter& value(int i) { return value(static_cast<int64_t>(i)); }
  JsonWriter& value(bool b);
  JsonWriter& null();
  JsonWriter& raw(const std::string& json);  // an already-encoded value
  // key + value helpers
  template <typename T>
  JsonWriter& kv(const std::string& k, const T& v) { key(k); return value(v); }
  JsonWriter& kv_opt(const std::string& k, const std::string& v) { key(k); return v.empty() ? null() : value(v); }
  const std::string& str() const { return out_; }

 private:
  void comma();
  std::string out_;
  std::vector<bool> first_;  // per open container: is the next element the first?
  bool after_key_ = false;
};

std::string json_escape(const std::string& s);

// ---- Parser ----
struct JsonValue {
  enum class Type { Null, Bool, Number, String, Array, Object } type = Type::Null;
  bool b = false;
  double num = 0;
  std::string str;
  std::vector<JsonValue> arr;
  std::map<std::string, JsonValue> obj;

  const JsonValue* get(const std::string& k) const;
  std::string get_string(const std::string& k, const std::string& def = "") const;
  bool get_bool(const std::string& k, bool def) const;
  double get_number(const std::string& k, double def) const;
  // A number as an int in lo..hi: clamped while still a double (a cast of a huge or infinite double is undefined).
  // `def` when missing or not a number.
  int get_int(const std::string& k, int def, int lo, int hi) const;
};

// `v` clamped to lo..hi, then made an int (whole numbers toward zero); `def` for NaN.
int clamp_to_int(double v, int lo, int hi, int def);

// Returns false on a syntax error.
bool json_parse(const std::string& text, JsonValue& out);

}  // namespace isle
