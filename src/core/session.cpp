#include "session.h"

#include <cmath>

#include "json.h"

namespace isle {

std::string Session::server_key() const {
  if (!connected) return {};
  // Always the game address: every log has it. The server ID is only logged when one more category is switched on, and
  // players with and without it would end up in different voice rooms on the same server.
  return !server_address.empty() ? "addr:" + server_address : std::string();
}

void Session::clear_trail() {
  trail.clear();
  trail.emplace_back();
  trail_points_ = 0;
}

void Session::start_segment() {
  if (!trail.back().empty()) trail.emplace_back();
}

void Session::add_trail(double x, double y) {
  auto* seg = &trail.back();
  if (!seg->empty()) {
    const auto& q = seg->back();
    double d = std::hypot(x - q.x, y - q.y);
    if (d < kTrailMinStepCm) return;
    if (d > kTrailBreakCm) {
      trail.emplace_back();
      seg = &trail.back();
    }
  }
  seg->push_back({x, y});
  if (++trail_points_ > kMaxTrailPoints) {
    auto& first = trail.front();
    size_t drop = std::min(first.size(), trail_points_ - kMaxTrailPoints + 1000);
    first.erase(first.begin(), first.begin() + static_cast<long>(drop));
    trail_points_ -= drop;
    if (first.empty() && trail.size() > 1) trail.erase(trail.begin());
  }
}

bool Session::apply(const LogEvent& e) {
  using K = LogEvent::Kind;
  switch (e.kind) {
    case K::LogOpen: {
      long long n = session_number + 1;
      *this = Session();
      session_number = n;
      game_started_text = e.text;
      return true;
    }
    case K::Version:
      game_version = e.text;
      return true;
    case K::Server:
      if (!e.server_id.empty()) server_id = e.server_id;
      if (!e.address.empty()) {
        // The queue response (it carries the ID) gives the queue's own port, not the game's; the Browse line that
        // follows gives the game address and replaces it.
        if (server_address.empty() || e.server_id.empty()) server_address = e.address;
      }
      return true;
    case K::Map:
      map = e.map;
      connected = true;
      species.clear();
      pawn.clear();
      has_position = false;
      clear_trail();
      return true;
    case K::Engine:
      engine = e.text;
      return true;
    case K::LoggingOn:
      logging_on = true;
      return true;
    case K::Cursor:
      menu_open = e.cursor_free;
      return true;
    case K::Presence:
      state = e.state;
      state_text = e.text;
      if (e.state == GameState::MainMenu) {
        connected = false;
        menu_open = false;
        server_id.clear();
        server_address.clear();
        map.clear();
        species.clear();
        pawn.clear();
      }
      return true;
    case K::Pawn:
      if (e.pawn != pawn) start_segment();
      pawn = e.pawn;
      species = e.species;
      return true;
    case K::Position:
      add_trail(e.pos.x, e.pos.y);
      position = e;
      has_position = true;
      position_count++;
      logging_on = true;
      return false;
    default:
      return false;
  }
}

// `positions` grows with every line: the change check in the worker leaves it out by asking for `counter` = false.
std::string Session::session_json(bool counter) const {
  JsonWriter w;
  w.begin_object()
      .kv("t", "session")
      .kv("session", static_cast<int64_t>(session_number))
      .kv_opt("gameStarted", game_started_text)
      .kv_opt("version", game_version)
      .kv("state", game_state_name(state))
      .kv_opt("stateText", state_text)
      .kv("connected", connected)
      .kv_opt("map", map)
      .kv_opt("serverId", server_id)
      .kv_opt("serverAddress", server_address)
      .kv_opt("serverKey", server_key())
      .kv_opt("species", species)
      .kv_opt("pawn", pawn)
      .kv("loggingOn", logging_on)
      .kv_opt("engine", engine)
      .kv("positions", static_cast<int64_t>(counter ? position_count : (position_count > 0 ? 1 : 0)))
      .end_object();
  return w.str();
}

std::string Session::position_json(bool live) const {
  JsonWriter w;
  w.begin_object().kv("t", "pos");
  if (!has_position) {
    w.key("pos").null();
  } else {
    const auto& p = position;
    w.key("pos").begin_object()
        .key("time").value(p.time, 3)
        .key("x").value(p.pos.x, 1).key("y").value(p.pos.y, 1).key("z").value(p.pos.z, 1)
        .key("vx").value(p.vel.x, 1).key("vy").value(p.vel.y, 1).key("vz").value(p.vel.z, 1)
        .key("yaw").value(p.yaw, 2)
        .kv("mode", p.mode)
        .kv("live", live)
        .end_object();
  }
  w.end_object();
  return w.str();
}

std::string Session::trail_json() const {
  JsonWriter w;
  w.begin_object().kv("t", "trail").key("segments").begin_array();
  for (const auto& seg : trail) {
    if (seg.empty()) continue;
    w.begin_array();
    for (const auto& p : seg) {
      w.begin_array().value(p.x, 0).value(p.y, 0).end_array();
    }
    w.end_array();
  }
  w.end_array().end_object();
  return w.str();
}

static void line_fields(JsonWriter& w, const ForwardedLine& l) {
  w.kv("n", static_cast<int64_t>(l.n)).kv("kind", l.kind ? l.kind : "").kv("text", l.text).key("at");
  if (l.at > 0) w.value(l.at, 3); else w.null();
}

ForwardedLine LineLog::add(ForwardedLine l) {
  if (!l.kind) return l;
  l.n = ++next_;
  if (lines_.size() >= kMaxLines) {
    auto once = [](const ForwardedLine& x) {
      std::string k = x.kind ? x.kind : "";
      return k == "open" || k == "engine" || k == "version" || k == "logging";
    };
    auto it = lines_.begin();
    while (it != lines_.end() && once(*it)) ++it;
    if (it != lines_.end()) lines_.erase(it); else lines_.pop_front();
  }
  lines_.push_back(l);
  return l;
}

std::string LineLog::json() const {
  JsonWriter w;
  w.begin_array();
  for (const auto& l : lines_) { w.begin_object(); line_fields(w, l); w.end_object(); }
  w.end_array();
  return w.str();
}

std::string LineLog::message(const ForwardedLine& l) {
  JsonWriter w;
  w.begin_object().kv("t", "line");
  line_fields(w, l);
  w.end_object();
  return w.str();
}

}  // namespace isle
