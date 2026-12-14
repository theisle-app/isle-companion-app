// Checks the update file (download/version.json) before the app trusts anything in it (security audit 2026-12-12,
// finding 1). The file's exact bytes carry a detached Ed25519 signature (version.json.sig, base64) by the offline
// update key; only then are its version and SHA-256 read, and only a newer version counts.
#pragma once
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace isle {

// Standard base64 (RFC 4648, "=" padding required); whitespace around it is ignored, anything else fails.
bool base64_decode(std::string_view in, std::vector<unsigned char>& out);

// Ed25519 (RFC 8032) with TweetNaCl's verifier, plus the RFC's S < L rule (one signature per message and key).
bool ed25519_verify(const unsigned char pub[32], const unsigned char* msg, size_t len, const unsigned char sig[64]);

// "major.minor.patch", digits only, each 0..9999. False for anything else.
bool parse_version(const std::string& s, int out[3]);
// -1, 0, 1. A version that does not parse is lower than any that does.
int version_cmp(const std::string& a, const std::string& b);

enum class ManifestCheck { Ok, NoSignature, BadSignature, Malformed, NotNewer };
const char* manifest_check_name(ManifestCheck c);

struct UpdateManifest {
  std::string version;   // as signed
  std::string sha256;    // 64 lowercase hex digits, as signed
};

// `bytes`: version.json exactly as downloaded; `sig_text`: version.json.sig as downloaded (empty: missing).
// Order: signature first (nothing is parsed before it holds), then the fields, then "newer than `current`".
ManifestCheck check_update_manifest(const std::string& bytes, const std::string& sig_text, const unsigned char pub[32],
                                    const std::string& current, UpdateManifest& out);

}  // namespace isle
