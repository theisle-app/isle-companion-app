// Turns single lines of TheIsle.log into events. Mirrors the tested C# LogParser (same lines, same results).
#pragma once
#include <string>
#include <string_view>

namespace isle {

enum class GameState { Unknown, MainMenu, Selecting, Loading, Playing, Other };
const char* game_state_name(GameState s);

struct Vec3 {
  double x = 0, y = 0, z = 0;
};

struct LogEvent {
  enum class Kind { None, LogOpen, Position, Pawn, Map, Server, Presence, Version, Cursor, LoggingOn, Engine} kind = Kind::None;
  double time = 0;  // UTC seconds since 1970 from the line's [yyyy.MM.dd-HH.mm.ss:fff] prefix; 0 if none
  // Position
  Vec3 pos, vel;
  double yaw = 0;
  std::string mode;
  // Pawn / Map / Server / Presence / Version / LogOpen
  std::string pawn, species;
  std::string level, map;
  std::string server_id, address;
  GameState state = GameState::Unknown;
  std::string text;  // presence text, version string, or the "Log file open, ..." line
  bool cursor_free = false;  // Cursor: the game let go of the mouse (a menu or the chat is open)
};

// Cheap test on raw text: could parse_line() return an event for this line?
bool may_matter(std::string_view line);

// Returns an event with kind None for lines the app does not use.
LogEvent parse_line(std::string_view line);

std::string species_from_pawn(std::string_view pawn);
std::string map_from_level(std::string_view level);
double parse_log_time(std::string_view line);  // 0 if no prefix

// ---- Lines passed on to the page as they are (the page reads species, map, server and game state itself) ----
// Only lines parse_line() accepted (the game's time and their own category at the very start), of these kinds: the game's
// start, the body (species), map, presence, server (queue and browse), game version, engine version and "logging
// raised". Positions and the mouse capture stay in the app. Chat cannot pass: it is never at the start of a line.
struct ForwardedLine {
  const char* kind = nullptr;   // "open", "body", "map", "presence", "server", "version", "engine", "logging"
  std::string text;             // the line from its log category on, without the game's time; at most kMaxText bytes
  double at = 0;                // the line's own time (UTC seconds), 0 for the start-up lines without one
  long long n = 0;              // its number in the order the app read it (LineLog), so the page can skip a repeat
  static constexpr size_t kMaxText = 300;
};
// The page's name for a kind of line, or nullptr for the kinds that are not passed on.
const char* forward_kind(LogEvent::Kind k);
// What the page gets of `line` (already parsed into `e`): false when it is not passed on. A Steam ID never goes along:
// a "LogNet: Browse:" line ends before its '?' (the Steam ID follows it), and any Steam ID left in a line is cut out.
bool forward_line(std::string_view line, const LogEvent& e, ForwardedLine& out);

}  // namespace isle
