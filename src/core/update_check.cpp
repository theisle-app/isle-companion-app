#include "update_check.h"

#include <algorithm>
#include <cstdlib>

#include "json.h"

extern "C" {
#include "../../vendor/tweetnacl/tweetnacl.h"

// TweetNaCl asks for this only to make new keys. The app never makes keys (the update key is made and kept offline,
// outside the app), so reaching it is a bug: stop rather than make a key from nothing.
void randombytes(unsigned char*, unsigned long long) { std::abort(); }
}

namespace isle {

static int b64_value(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

bool base64_decode(std::string_view in, std::vector<unsigned char>& out) {
  out.clear();
  auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
  while (!in.empty() && space(in.front())) in.remove_prefix(1);
  while (!in.empty() && space(in.back())) in.remove_suffix(1);
  if (in.empty() || in.size() % 4 != 0) return false;
  size_t pad = 0;
  if (in.back() == '=') pad++;
  if (in.size() >= 2 && in[in.size() - 2] == '=') pad++;
  for (size_t i = 0; i < in.size(); i += 4) {
    int v[4];
    for (int k = 0; k < 4; k++) {
      char c = in[i + k];
      bool tail = i + 4 == in.size() && k >= 4 - static_cast<int>(pad);
      v[k] = tail ? (c == '=' ? 0 : -1) : b64_value(c);
      if (v[k] < 0) return false;
    }
    unsigned n = (static_cast<unsigned>(v[0]) << 18) | (static_cast<unsigned>(v[1]) << 12) |
                 (static_cast<unsigned>(v[2]) << 6) | static_cast<unsigned>(v[3]);
    out.push_back(static_cast<unsigned char>(n >> 16));
    if (!(i + 4 == in.size() && pad == 2)) out.push_back(static_cast<unsigned char>(n >> 8));
    if (!(i + 4 == in.size() && pad >= 1)) out.push_back(static_cast<unsigned char>(n));
  }
  return true;
}

// S (the second half of the signature) must be below the group order L (RFC 8032 5.1.7); TweetNaCl does not check it.
static bool s_below_order(const unsigned char* s) {
  static const unsigned char L[32] = {0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7,
                                      0xa2, 0xde, 0xf9, 0xde, 0x14, 0,    0,    0,    0,    0,    0,
                                      0,    0,    0,    0,    0,    0,    0,    0,    0,    0x10};
  for (int i = 31; i >= 0; i--) {
    if (s[i] < L[i]) return true;
    if (s[i] > L[i]) return false;
  }
  return false;   // equal to L
}

bool ed25519_verify(const unsigned char pub[32], const unsigned char* msg, size_t len, const unsigned char sig[64]) {
  if (!pub || !sig || (len && !msg) || !s_below_order(sig + 32)) return false;
  std::vector<unsigned char> sm(64 + len), m(64 + len);
  std::copy(sig, sig + 64, sm.begin());
  if (len) std::copy(msg, msg + len, sm.begin() + 64);
  unsigned long long mlen = 0;
  return crypto_sign_open(m.data(), &mlen, sm.data(), sm.size(), pub) == 0 && mlen == len;
}

bool parse_version(const std::string& s, int out[3]) {
  size_t at = 0;
  for (int part = 0; part < 3; part++) {
    size_t start = at;
    int v = 0;
    while (at < s.size() && s[at] >= '0' && s[at] <= '9' && at - start < 4) v = v * 10 + (s[at++] - '0');
    if (at == start) return false;
    out[part] = v;
    if (part < 2) {
      if (at >= s.size() || s[at] != '.') return false;
      at++;
    }
  }
  return at == s.size();
}

int version_cmp(const std::string& a, const std::string& b) {
  int x[3], y[3];
  bool ax = parse_version(a, x), by = parse_version(b, y);
  if (!ax || !by) return ax == by ? 0 : (ax ? 1 : -1);
  for (int i = 0; i < 3; i++)
    if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
  return 0;
}

const char* manifest_check_name(ManifestCheck c) {
  switch (c) {
    case ManifestCheck::Ok: return "ok";
    case ManifestCheck::NoSignature: return "no signature";
    case ManifestCheck::BadSignature: return "bad signature";
    case ManifestCheck::Malformed: return "malformed";
    case ManifestCheck::NotNewer: return "not newer";
  }
  return "?";
}

ManifestCheck check_update_manifest(const std::string& bytes, const std::string& sig_text, const unsigned char pub[32],
                                    const std::string& current, UpdateManifest& out) {
  out = {};
  bool blank = true;
  for (char c : sig_text)
    if (c != ' ' && c != '\t' && c != '\r' && c != '\n') { blank = false; break; }
  if (blank) return ManifestCheck::NoSignature;
  std::vector<unsigned char> sig;
  if (!base64_decode(sig_text, sig) || sig.size() != 64) return ManifestCheck::BadSignature;
  if (!ed25519_verify(pub, reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size(), sig.data()))
    return ManifestCheck::BadSignature;
  // Signed: now its contents may be read.
  JsonValue v;
  if (!json_parse(bytes, v) || v.type != JsonValue::Type::Object) return ManifestCheck::Malformed;
  const JsonValue* ver = v.get("version");
  const JsonValue* sha = v.get("sha256");
  int parts[3];
  if (!ver || ver->type != JsonValue::Type::String || !parse_version(ver->str, parts)) return ManifestCheck::Malformed;
  if (!sha || sha->type != JsonValue::Type::String || sha->str.size() != 64) return ManifestCheck::Malformed;
  for (char c : sha->str)
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return ManifestCheck::Malformed;
  // Never back to an older or the same version, even a signed one (an old signed file served again).
  if (version_cmp(ver->str, current) <= 0) return ManifestCheck::NotNewer;
  out.version = ver->str;
  out.sha256 = sha->str;
  return ManifestCheck::Ok;
}

}  // namespace isle
