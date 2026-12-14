// What the helper knows about the current game session, built from log events in order. Mirrors the tested
// C# CompanionState. Not thread-safe: one thread feeds it.
#pragma once
#include <deque>
#include <string>
#include <vector>

#include "log_parser.h"

namespace isle {

struct TrailPoint {
  double x, y;
};

class Session {
 public:
  static constexpr double kTrailMinStepCm = 100;    // skip points closer than 1 m
  static constexpr double kTrailBreakCm = 30000;    // a jump over 300 m starts a new segment
  static constexpr size_t kMaxTrailPoints = 60000;

  // Applies one event. Returns true if anything other than the position changed (session facts).
  bool apply(const LogEvent& e);
  void clear_trail();

  std::string game_version, game_started_text, map, server_id, server_address, state_text, species, pawn;
  GameState state = GameState::Unknown;
  bool connected = false;  // between "Welcomed by server" and the main menu
  // In play: the game's own state is "Surviving" (TI_Surviving). Not while loading, in the main menu or choosing a dinosaur
  // (TI_Selecting), which the game also shows after a death until the new body is in the world.
  bool in_play() const { return state == GameState::Playing; }
  std::string engine;       // "5.6.0"; empty until the log said it
  // The log was written by the old Legacy version of the game, which this app does not support (owner 2026-12-12).
  bool legacy() const { return !engine.empty() && engine[0] < '5' && (engine.size() < 2 || engine[1] == '.'); }
  bool logging_on = false;  // this game session writes positions (said by the game, or seen)
  bool menu_open = false;  // in play, a menu or the chat has the mouse
  bool has_position = false;
  LogEvent position;
  long long position_count = 0;
  long long session_number = 0;  // increases with every new game log
  std::vector<std::vector<TrailPoint>> trail{std::vector<TrailPoint>{}};

  // A stable key for "which server am I on" (proximity chat channels): the server ID when the game logged one,
  // otherwise the address. Empty when not connected.
  std::string server_key() const;

  std::string session_json(bool counter = true) const;
  std::string position_json(bool live) const;
  std::string trail_json() const;

 private:
  void add_trail(double x, double y);
  void start_segment();
  size_t trail_points_ = 0;
};

// The lines of this game session passed on to the page (forward_line), so a page that loads later, or reloads, reads them
// all from the snapshot. A new game log starts it afresh. Few lines per session (joins, deaths, menus); when it is full
// the oldest go, except the ones a session has only once (start, engine, version, logging raised).
class LineLog {
 public:
  static constexpr size_t kMaxLines = 400;
  // Numbers the line (ForwardedLine::n, counting on across game sessions) and keeps it; returns the numbered line.
  ForwardedLine add(ForwardedLine l);
  void clear() { lines_.clear(); }
  size_t size() const { return lines_.size(); }
  const std::deque<ForwardedLine>& lines() const { return lines_; }
  std::string json() const;                              // [{"n", "kind", "text", "at"}, ...]
  static std::string message(const ForwardedLine& l);    // {"t": "line", "n", "kind", "text", "at"}

 private:
  std::deque<ForwardedLine> lines_;
  long long next_ = 0;
};

}  // namespace isle
