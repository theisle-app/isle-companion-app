// Where the mini-map and the in-game view go, and when the mini-map shows (setups review 2026-12-12). Plain arithmetic
// and rules only, so they are tested on Linux; the window code in main.cpp feeds them what Windows reports.
#pragma once
#include <functional>
#include <string>

namespace isle {

// A rectangle in screen pixels (same layout as Windows' RECT: right and bottom are outside).
struct Rect {
  int left = 0, top = 0, right = 0, bottom = 0;
  int width() const { return right - left; }
  int height() const { return bottom - top; }
  bool empty() const { return right <= left || bottom <= top; }
};
// The overlap of a and b; false (and out empty) when they do not overlap.
bool rect_intersect(const Rect& a, const Rect& b, Rect& out);

// The part of the screen the game draws in: its client area cut to its monitor (a window partly off-screen keeps
// everything on the screen). `fallback` when there is no game area or what is left is smaller than min_w x min_h.
Rect game_area(const Rect* client, const Rect& monitor, const Rect& fallback, int min_w, int min_h);

// The mini-map window: the map in the chosen corner of `area`, with room for names beside it and a tag above or below.
constexpr int kOverlaySideCss = 200, kOverlayTagCss = 40, kOverlayMarginCss = 28;   // CSS pixels (grow with Windows scaling)
constexpr int kOverlayMinCss = 120;   // the map is never drawn smaller than this, so it stays readable
struct OverlayBox {
  int x = 0, y = 0, w = 0, h = 0;   // the window, in screen pixels
  int map_px = 0;                   // the map's side in screen pixels
  int map_css = 0;                  // the same in the page's CSS pixels (sent to the page in the layout message)
};
// corner: 0 top-left, 1 top-right, 2 bottom-left, 3 bottom-right. setting: the player's size (200/260/340), meaning
// that many pixels on a game view 1080 pixels high; it follows the game's height (owner 2026-12-12: "Follow the game's
// size"), not Windows' scaling. view_h: the game's client height (the area's height when there is no game window).
// The map is at most half the view's height and shrinks to fit a small game window, but not below kOverlayMinCss.
OverlayBox overlay_box(int corner, int setting, int dpi, const Rect& area, int view_h);

// Whether the mini-map shows.
struct OverlayInputs {
  bool quitting = false;
  bool preview = false;        // Settings preview: shows wherever the player is
  bool enabled = false, game_running = false, on_server = false, in_menu = false, view_open = false, toggled_off = false;
  // The game's log says the player is in play (Session::in_play: "Surviving"), not loading, in the main menu or choosing
  // a dinosaur, which is also the screen after a death. Hidden otherwise, whatever the pointer or "Hide in menus" says:
  // on the selection screen the game may hold the mouse as in play.
  bool in_play = true;
  bool game_minimized = false; // the game's window is minimized: there is nothing to show it over
  bool exclusive = false;      // the game is in exclusive fullscreen: it cannot be shown over it
  bool covered = false;        // another program's window is in front and overlaps the mini-map
};
bool overlay_should_show(const OverlayInputs& in);

// Whether a menu or the chat is open, at once. The game's log says so too, but the game writes it in bursts, so it can be
// late by a varying part of a second (owner 2026-12-12: "sometimes the timing is good and other times its not"). The
// pointer shows the moment a menu opens and hides as it closes, so while the game is in front it is followed; the log is
// the fallback. The pointer is followed only after it was seen hidden in play (log: steering), and no longer this game
// session once the two disagree for kMenuDisagreeSec on end. Only Windows' pointer is read, nothing of the game.
struct MenuSense {
  bool trusted = false;        // seen hidden while the log said the game has the mouse
  bool distrusted = false;     // they disagreed too long: the log only, until reset (a new game session)
  double disagree_since = -1;
};
constexpr double kMenuDisagreeSec = 3.0;
bool menu_open_now(MenuSense& m, bool log_menu, bool pointer_shown, bool game_front, double now_sec);

// Whether the front window's process is the game. `cached` keeps the game's process id between calls, so the process
// list is not read on every check; it is forgotten while the game is not running, because Windows reuses process ids.
// exe_of(pid) gives a process's file name.
bool front_is_game(unsigned front_pid, unsigned self_pid, bool game_running, unsigned& cached,
                   const std::function<std::string(unsigned)>& exe_of, const std::string& game_exe);

// The game's window mode from GameUserSettings.ini ([/Script/Engine.GameUserSettings] FullscreenMode):
// 0 exclusive fullscreen, 1 windowed fullscreen (borderless), 2 windowed; -1 not known. Read only.
int fullscreen_mode_from_text(const std::string& ini_text);
int fullscreen_mode_in_file(const std::string& path);
constexpr int kExclusiveFullscreen = 0;

}  // namespace isle
