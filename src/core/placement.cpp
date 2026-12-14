#include "placement.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <vector>

#include "ini.h"
#include "platform.h"

namespace isle {

bool rect_intersect(const Rect& a, const Rect& b, Rect& out) {
  out = {std::max(a.left, b.left), std::max(a.top, b.top), std::min(a.right, b.right), std::min(a.bottom, b.bottom)};
  if (out.empty()) { out = {}; return false; }
  return true;
}

Rect game_area(const Rect* client, const Rect& monitor, const Rect& fallback, int min_w, int min_h) {
  Rect r;
  if (client && rect_intersect(*client, monitor, r) && r.width() >= min_w && r.height() >= min_h) return r;
  return fallback;
}

OverlayBox overlay_box(int corner, int setting, int dpi, const Rect& area, int view_h) {
  if (dpi < 48) dpi = 96;
  if (view_h <= 0) view_h = area.height();
  auto px = [dpi](int css) { return static_cast<int>(std::lround(css * dpi / 96.0)); };
  const int side = px(kOverlaySideCss), tag = px(kOverlayTagCss), margin = px(kOverlayMarginCss);
  // The setting means pixels on a 1080-line game view; at most half the view's height, and small enough that the map,
  // the names beside it and the tag fit inside the area; never below the readable minimum.
  double want = setting * view_h / 1080.0;
  double most = std::min({view_h / 2.0, static_cast<double>(area.width() - side - 2 * margin),
                          static_cast<double>(area.height() - tag - 2 * margin)});
  double s = std::max(static_cast<double>(px(kOverlayMinCss)), std::min(want, most));
  OverlayBox b;
  b.map_px = static_cast<int>(std::lround(s));
  b.map_css = std::max(1, static_cast<int>(std::lround(s * 96.0 / dpi)));
  b.w = b.map_px + side;
  b.h = b.map_px + tag;
  // The map sits in the chosen corner; the room for names lies towards the middle of the screen.
  b.x = (corner & 1) ? area.right - b.w - margin : area.left + margin;
  b.y = (corner & 2) ? area.bottom - b.h - margin : area.top + margin;
  return b;
}

bool overlay_should_show(const OverlayInputs& in) {
  if (in.quitting) return false;
  if (in.preview) return true;
  return in.enabled && in.game_running && in.on_server && in.in_play && !in.in_menu && !in.view_open && !in.toggled_off &&
         !in.game_minimized && !in.exclusive && !in.covered;
}

bool menu_open_now(MenuSense& m, bool log_menu, bool pointer_shown, bool game_front, double now_sec) {
  // Another window in front shows its own pointer: the log alone.
  if (!game_front) { m.disagree_since = -1; return log_menu; }
  if (m.distrusted) return log_menu;
  if (!log_menu && !pointer_shown) m.trusted = true;
  if (log_menu != pointer_shown) {
    if (m.disagree_since < 0) m.disagree_since = now_sec;
    else if (now_sec - m.disagree_since >= kMenuDisagreeSec) { m.distrusted = true; return log_menu; }
  } else {
    m.disagree_since = -1;
  }
  return m.trusted ? pointer_shown : log_menu;
}

static bool same_name(const std::string& a, const std::string& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); i++)
    if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
  return true;
}

bool front_is_game(unsigned front_pid, unsigned self_pid, bool game_running, unsigned& cached,
                   const std::function<std::string(unsigned)>& exe_of, const std::string& game_exe) {
  if (!game_running) { cached = 0; return false; }
  if (!front_pid || front_pid == self_pid) return false;
  if (front_pid == cached) return true;
  if (!same_name(exe_of(front_pid), game_exe)) return false;
  cached = front_pid;
  return true;
}

int fullscreen_mode_from_text(const std::string& ini_text) {
  bool found = false;
  std::string v = ini_get(ini_text, "/Script/Engine.GameUserSettings", "FullscreenMode", found);
  if (!found) return -1;
  size_t a = v.find_first_not_of(" \t"), e = v.find_last_not_of(" \t\r");
  if (a == std::string::npos) return -1;
  v = v.substr(a, e - a + 1);
  if (v.size() != 1 || v[0] < '0' || v[0] > '2') return -1;
  return v[0] - '0';
}

int fullscreen_mode_in_file(const std::string& path) {
  std::vector<unsigned char> bytes;
  if (path.empty() || !read_all_capped(path, bytes, kMaxIniBytes)) return -1;
  IniEncoding enc;
  return fullscreen_mode_from_text(ini_decode(bytes, enc));
}

}  // namespace isle
