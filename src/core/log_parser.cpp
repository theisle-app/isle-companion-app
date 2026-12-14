#include "log_parser.h"

#include <cstdlib>
#include <ctime>

namespace isle {

const char* game_state_name(GameState s) {
  switch (s) {
    case GameState::MainMenu: return "MainMenu";
    case GameState::Selecting: return "Selecting";
    case GameState::Loading: return "Loading";
    case GameState::Playing: return "Playing";
    case GameState::Other: return "Other";
    default: return "Unknown";
  }
}

static bool contains(std::string_view s, std::string_view w) { return s.find(w) != std::string_view::npos; }
static bool begins(std::string_view s, std::string_view w) { return s.substr(0, w.size()) == w; }

bool may_matter(std::string_view l) {
  return contains(l, "ClientMove Time") || l.substr(0, 14) == "Log file open," ||
         contains(l, "ClientRestart_Implementation") || contains(l, "Welcomed by server") ||
         contains(l, "Rich presence:") || contains(l, "queue join response") || contains(l, "LogNet: Browse: ") ||
         contains(l, "LogNetVersion:") || contains(l, "MouseCaptureMode Changed") || contains(l, "verbosity has been raised") ||
         contains(l, "LogInit: Engine Version: ");
}

// Days from 1970-01-01 to y-m-d (proleptic Gregorian), so UTC times need no time zone.
static long long days_from_civil(int y, unsigned m, unsigned d) {
  y -= m <= 2;
  const long long era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + static_cast<long long>(doe) - 719468;
}

static bool digits(std::string_view s, size_t at, size_t n, int& v) {
  if (at + n > s.size()) return false;
  v = 0;
  for (size_t i = 0; i < n; i++) {
    char c = s[at + i];
    if (c < '0' || c > '9') return false;
    v = v * 10 + (c - '0');
  }
  return true;
}

double parse_log_time(std::string_view l) {
  // [2026.12.11-15.26.55:375]
  if (l.size() < 25 || l[0] != '[' || l[24] != ']') return 0;
  int Y, M, D, h, m, s, ms;
  if (!digits(l, 1, 4, Y) || l[5] != '.' || !digits(l, 6, 2, M) || l[8] != '.' || !digits(l, 9, 2, D) || l[11] != '-' ||
      !digits(l, 12, 2, h) || l[14] != '.' || !digits(l, 15, 2, m) || l[17] != '.' || !digits(l, 18, 2, s) ||
      l[20] != ':' || !digits(l, 21, 3, ms))
    return 0;
  if (M < 1 || M > 12 || D < 1 || D > 31) return 0;
  return static_cast<double>(days_from_civil(Y, static_cast<unsigned>(M), static_cast<unsigned>(D))) * 86400.0 +
         h * 3600.0 + m * 60.0 + s + ms / 1000.0;
}

// Where the log category starts: right after the game's "[2026.12.11-15.26.55:375][178]" (time and frame number), or
// npos when the line does not start that way. Only such lines are the game's own: text from other people (chat, names)
// can only ever appear later in a line, so every pattern below is matched right here and with its exact category
// (security audit 2026-12-12, finding 5).
static size_t after_stamp(std::string_view l) {
  if (l.size() < 28 || parse_log_time(l) <= 0 || l[25] != '[') return std::string_view::npos;
  size_t k = 26;
  while (k < l.size() && k < 26 + 10 && (l[k] == ' ' || (l[k] >= '0' && l[k] <= '9'))) k++;
  if (k == 26 || k >= l.size() || l[k] != ']') return std::string_view::npos;
  return k + 1;
}

// Reads a number right after `key` (e.g. "X="), searching from `from`. Advances `from` past it.
static bool number_after(std::string_view l, std::string_view key, size_t& from, double& v) {
  size_t i = l.find(key, from);
  if (i == std::string_view::npos) return false;
  i += key.size();
  std::string buf;
  while (i < l.size() && (l[i] == '-' || l[i] == '+' || l[i] == '.' || l[i] == 'e' || l[i] == 'E' ||
                          (l[i] >= '0' && l[i] <= '9')))
    buf += l[i++];
  if (buf.empty()) return false;
  char* end = nullptr;
  v = std::strtod(buf.c_str(), &end);
  if (end == buf.c_str()) return false;
  from = i;
  return true;
}

static std::string word_after(std::string_view l, size_t at) {
  size_t e = at;
  while (e < l.size() && l[e] != ' ' && l[e] != '\t' && l[e] != '\r') e++;
  return std::string(l.substr(at, e - at));
}

std::string species_from_pawn(std::string_view pawn) {
  std::string s(pawn);
  // strip "_C_<digits>", "_C" or "_<digits>" at the end
  auto strip_digits = [&](std::string& t) {
    size_t e = t.size();
    while (e > 0 && t[e - 1] >= '0' && t[e - 1] <= '9') e--;
    if (e < t.size() && e > 0 && t[e - 1] == '_') { t.resize(e - 1); return true; }
    return false;
  };
  std::string t = s;
  bool had_num = strip_digits(t);
  if (t.size() >= 2 && t.compare(t.size() - 2, 2, "_C") == 0) t.resize(t.size() - 2);
  else if (!had_num) t = s;
  if (t.rfind("BP_", 0) == 0) t = t.substr(3);
  for (char& c : t) if (c == '_') c = ' ';
  while (!t.empty() && t.back() == ' ') t.pop_back();
  while (!t.empty() && t.front() == ' ') t.erase(t.begin());
  return t.empty() ? std::string(pawn) : t;
}

std::string map_from_level(std::string_view level) {
  std::string_view l = level;
  while (!l.empty() && l.back() == '/') l.remove_suffix(1);
  auto i = l.find_last_of('/');
  if (i != std::string_view::npos) l = l.substr(i + 1);
  auto d = l.find('.');
  if (d != std::string_view::npos && d > 0) l = l.substr(0, d);
  return std::string(l);
}

static GameState state_from_display(std::string_view d) {
  if (!d.empty() && d[0] == '#') d.remove_prefix(1);
  if (d == "TI_MainMenu") return GameState::MainMenu;
  if (d == "TI_Selecting") return GameState::Selecting;
  if (d == "TI_Loading") return GameState::Loading;
  if (d == "TI_Surviving" || d == "TI_Playing") return GameState::Playing;
  return GameState::Other;
}

static bool is_ipv4_with_port(std::string_view s) {
  // d.d.d.d or d.d.d.d:port
  int dots = 0;
  size_t i = 0;
  for (int part = 0; part < 4; part++) {
    size_t start = i;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9') i++;
    if (i == start || i - start > 3) return false;
    if (part < 3) {
      if (i >= s.size() || s[i] != '.') return false;
      i++;
      dots++;
    }
  }
  if (i < s.size() && s[i] == ':') {
    size_t start = ++i;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9') i++;
    if (i == start) return false;
  }
  return i == s.size() && dots == 3;
}

LogEvent parse_line(std::string_view l) {
  LogEvent e;
  if (l.empty()) return e;

  // Lines the game writes at its start, before its clock is in the log: only ever at the very start of a line.
  if (begins(l, "Log file open, ")) {
    e.kind = LogEvent::Kind::LogOpen;
    std::string_view t = l;
    while (!t.empty() && (t.back() == ' ' || t.back() == '\r')) t.remove_suffix(1);
    e.text = std::string(t);
    return e;
  }
  size_t at = after_stamp(l);
  // The start-up lines below have no time in every log seen so far; one with a time would be accepted the same way.
  std::string_view early = at == std::string_view::npos ? l : l.substr(at);
  // The game itself says at its start that it took the setting: "LogHAL: Log category LogNetPlayerMovement verbosity has
  // been raised to VeryVerbose." Without this line the session has no positions, whatever Engine.ini says now.
  if (begins(early, "LogHAL: Log category LogNetPlayerMovement verbosity has been raised to VeryVerbose")) {
    e.kind = LogEvent::Kind::LoggingOn;
    return e;
  }
  // "LogInit: Engine Version: 5.6.0-0+UE5". Evrima runs on Unreal Engine 5; the old Legacy version of the game on 4.
  if (begins(early, "LogInit: Engine Version: ")) {
    size_t s = 25, k = s;
    while (k < early.size() && ((early[k] >= '0' && early[k] <= '9') || early[k] == '.')) k++;
    if (k == s) return e;
    e.kind = LogEvent::Kind::Engine;
    e.text = std::string(early.substr(s, k - s));
    return e;
  }
  if (at == std::string_view::npos) return e;   // everything else carries the game's time
  const std::string_view b = l.substr(at);       // from the log category on

  if (begins(b, "LogNetPlayerMovement: VeryVerbose: ClientMove Time ")) {
    size_t vel = b.find("Velocity X=");
    if (vel == std::string_view::npos) return e;
    double vx, vy, vz, px, py, pz;
    size_t p = vel;
    if (!number_after(b, "X=", p, vx) || !number_after(b, "Y=", p, vy) || !number_after(b, "Z=", p, vz)) return e;
    size_t pp = b.find("Position X=", p);
    if (pp == std::string_view::npos) return e;
    p = pp;
    if (!number_after(b, "X=", p, px) || !number_after(b, "Y=", p, py) || !number_after(b, "Z=", p, pz)) return e;
    size_t r = b.find("Rotation R(", p);
    if (r == std::string_view::npos) return e;
    size_t rclose = b.find(')', r);
    if (rclose == std::string_view::npos) return e;
    std::string_view rot = b.substr(r + 11, rclose - (r + 11));
    double yaw = 0;
    // FRotator compact form: "Y=-113.60", "P=1 Y=2 R=3", or "0" when all parts are zero.
    for (size_t k = 0; k + 1 < rot.size(); k++) {
      if (rot[k] == 'Y' && rot[k + 1] == '=' && (k == 0 || rot[k - 1] == ' ')) {
        size_t q = k;
        number_after(rot, "Y=", q, yaw);
        break;
      }
    }
    size_t m = b.find(" Mode ", rclose);
    if (m == std::string_view::npos) return e;
    e.kind = LogEvent::Kind::Position;
    e.time = parse_log_time(l);
    e.vel = {vx, vy, vz};
    e.pos = {px, py, pz};
    e.yaw = yaw;
    e.mode = word_after(b, m + 6);
    return e;
  }

  // "ClientRestart_Implementation BP_…" and "ClientRetryClientRestart_Implementation BP_…, AcknowledgedPawn: …"
  for (std::string_view head : {std::string_view("LogPlayerController: Verbose: ClientRestart_Implementation "),
                                std::string_view("LogPlayerController: Verbose: ClientRetryClientRestart_Implementation ")}) {
    if (!begins(b, head)) continue;
    std::string pawn = word_after(b, head.size());
    while (!pawn.empty() && pawn.back() == ',') pawn.pop_back();
    if (pawn.empty() || pawn == "None" || pawn == "none") return e;
    e.kind = LogEvent::Kind::Pawn;
    e.time = parse_log_time(l);
    e.pawn = pawn;
    e.species = species_from_pawn(pawn);
    return e;
  }

  if (begins(b, "LogNet: Welcomed by server (Level: ")) {
    size_t s = 35, k = s;
    while (k < b.size() && b[k] != ',' && b[k] != ' ' && b[k] != ')') k++;
    if (k == s) return e;
    e.kind = LogEvent::Kind::Map;
    e.time = parse_log_time(l);
    e.level = std::string(b.substr(s, k - s));
    e.map = map_from_level(e.level);
    return e;
  }

  if (begins(b, "LogTheIsleSteam: Rich presence: ")) {
    size_t i = 32;
    size_t d = b.rfind(" (steam_display=");
    if (d == std::string_view::npos || d < i) return e;
    size_t close = b.find(')', d);
    if (close == std::string_view::npos) return e;
    e.kind = LogEvent::Kind::Presence;
    e.time = parse_log_time(l);
    e.text = std::string(b.substr(i, d - i));
    e.state = state_from_display(b.substr(d + 16, close - (d + 16)));
    return e;
  }

  if (begins(b, "LogTheIsleNetwork: Display: Queue: queue join response (")) {
    // "ServerId=" preceded by a space or "(" (not "PendingServerId=").
    size_t s = std::string_view::npos;
    for (size_t k = b.find("ServerId="); k != std::string_view::npos; k = b.find("ServerId=", k + 1))
      if (k > 0 && (b[k - 1] == ' ' || b[k - 1] == '(')) { s = k; break; }
    if (s == std::string_view::npos) return e;
    std::string id = word_after(b, s + 9);
    size_t ip = b.find(" Ip=", s), port = b.find(" Port=", s);
    if (ip == std::string_view::npos || port == std::string_view::npos) return e;
    std::string ipv = word_after(b, ip + 4), portv = word_after(b, port + 6);
    if (id.empty() || ipv.empty() || portv.empty()) return e;
    e.kind = LogEvent::Kind::Server;
    e.time = parse_log_time(l);
    e.server_id = id;
    e.address = ipv + ":" + portv;
    return e;
  }

  if (begins(b, "LogNet: Browse: ")) {
    size_t s = 16;
    size_t slash = b.find('/', s);
    if (slash == std::string_view::npos || slash == s) return e;
    std::string_view host = b.substr(s, slash - s);
    if (!is_ipv4_with_port(host)) return e;  // map-only browse lines; the Steam ID after the path is never kept
    e.kind = LogEvent::Kind::Server;
    e.time = parse_log_time(l);
    e.address = std::string(host);
    return e;
  }

  if (begins(b, "LogViewport: Display: Viewport MouseCaptureMode Changed, ")) {
    // "… MouseCaptureMode Changed, NoCapture -> CapturePermanently": captured while you steer, let go while a menu or
    // the chat is open. Opening and closing write several lines; the last one counts.
    size_t a = b.find(" -> ", 57);
    if (a == std::string_view::npos) return e;
    e.kind = LogEvent::Kind::Cursor;
    e.time = parse_log_time(l);
    e.cursor_free = b.substr(a + 4, 18) != "CapturePermanently";
    return e;
  }

  size_t s = std::string_view::npos;
  if (begins(b, "LogNetVersion: TheIsle ")) s = 23;
  else if (begins(b, "LogNetVersion: Set ProjectVersion to ")) s = 37;
  if (s != std::string_view::npos) {
    size_t k = s;
    while (k < b.size() && ((b[k] >= '0' && b[k] <= '9') || b[k] == '.')) k++;
    while (k > s && b[k - 1] == '.') k--;
    if (k == s) return e;
    e.kind = LogEvent::Kind::Version;
    e.time = parse_log_time(l);
    e.text = std::string(b.substr(s, k - s));
    return e;
  }
  return e;
}

const char* forward_kind(LogEvent::Kind k) {
  using K = LogEvent::Kind;
  switch (k) {
    case K::LogOpen: return "open";
    case K::Pawn: return "body";
    case K::Map: return "map";
    case K::Presence: return "presence";
    case K::Server: return "server";
    case K::Version: return "version";
    case K::Engine: return "engine";
    case K::LoggingOn: return "logging";
    default: return nullptr;   // positions, the mouse capture, everything else
  }
}

// A Steam ID: 17 digits starting 7656119 (SteamID64 of a person), not part of a longer number.
static size_t steam_id_at(std::string_view s, size_t from) {
  for (size_t i = s.find("7656119", from); i != std::string_view::npos; i = s.find("7656119", i + 1)) {
    if (i > 0 && s[i - 1] >= '0' && s[i - 1] <= '9') continue;
    size_t k = i;
    while (k < s.size() && s[k] >= '0' && s[k] <= '9') k++;
    if (k - i == 17) return i;
  }
  return std::string_view::npos;
}

bool forward_line(std::string_view line, const LogEvent& e, ForwardedLine& out) {
  out = ForwardedLine();
  const char* kind = forward_kind(e.kind);
  if (!kind) return false;
  size_t at = after_stamp(line);
  std::string_view t = at == std::string_view::npos ? line : line.substr(at);
  while (!t.empty() && (t.back() == '\r' || t.back() == '\n' || t.back() == ' ')) t.remove_suffix(1);
  if (e.kind == LogEvent::Kind::Server && begins(t, "LogNet: Browse: ")) {
    size_t q = t.find('?');   // "LogNet: Browse: 1.2.3.4/Game/TheIsle/Maps/TitleMap?<Steam ID>"
    if (q != std::string_view::npos) t = t.substr(0, q);
  }
  std::string text(t);
  for (size_t i = steam_id_at(text, 0); i != std::string::npos; i = steam_id_at(text, i)) text.erase(i, 17);
  if (text.size() > ForwardedLine::kMaxText) {
    size_t n = ForwardedLine::kMaxText;
    while (n > 0 && (static_cast<unsigned char>(text[n]) & 0xC0) == 0x80) n--;   // not inside a UTF-8 character
    text.resize(n);
  }
  out.kind = kind;
  out.text = std::move(text);
  out.at = parse_log_time(line);
  return true;
}

}  // namespace isle
