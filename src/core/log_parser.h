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

}  // namespace isle
