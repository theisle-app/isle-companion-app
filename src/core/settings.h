// %LOCALAPPDATA%\IsleCompanion\settings.json, with the record of which Engine.ini lines the app added. (The older
// "AddedKeys" record of the retired WPF app and of the first versions is no longer read: every version since 0.3.17
// writes "Added".)
#pragma once
#include <string>

#include "ini.h"

namespace isle {

struct Settings {
  IniPolicy policy;  // LoggingEnabled, LoggingMode
  IniOwnership ini;
  bool always_on_top = false;
  bool close_to_tray = false;  // owner 2026-12-11: the X button quits unless the player turns this on
  bool tray_hint_shown = false;
  int win_x = -1, win_y = -1, win_w = 0, win_h = 0;
  // Mini-map overlay
  bool overlay_enabled = false;
  int overlay_corner = 0;   // 0 top-left (owner default 2026-12-11), 1 top-right, 2 bottom-left, 3 bottom-right
  int overlay_size = 200;   // logical pixels; owner 2026-12-12: small by default
  int overlay_opacity = 85;   // percent; kept for pages that still send and read it (the page keeps its own since 2026-12-13)
  int overlay_key = 0;      // virtual-key code that shows/hides it; 0 = none
  int overlay_mods = 0;     // kModAlt/kModCtrl/kModShift held with it; 0 = with or without Ctrl/Shift
  bool overlay_hide_in_menus = true;  // owner 2026-12-12: "Hide mini-map in menus"
  // The whole app over the game (owner 2026-12-12)
  int game_key = 0x78;      // F9; 0 = none
  int game_mods = 0;        // as overlay_mods
  int game_opacity = 100;   // percent
  int game_scale = 100;     // percent, on top of the size worked out from the screen
  // Controls (owner 2026-12-12): one key per action, all unset at first. Push-to-talk is chosen in the page too; the
  // helper keeps the last one so a clash is known before the page has loaded.
  int ptt_key = 0x05;       // mouse button 4
  int mute_key = 0, mute_mods = 0;
  int mark_key = 0, mark_mods = 0;
  int map_key = 0, map_mods = 0;
  int journal_key = 0, journal_mods = 0;
  // Streamer mode, "Hide from capture" (owner 2026-12-12): off by default, so viewers see the app. The rest of streamer
  // mode lives in the page; this part needs the windows themselves.
  bool streamer_capture = false;
};

// ---- Keys for actions (Settings > Controls) ----
// The order is also the order of precedence when a damaged settings file holds the same key twice.
enum class KeyAction { GameView, Overlay, PushToTalk, Mute, Mark, Map, Journal };
constexpr int kKeyActionCount = 7;
// Modifier bits, the same values as Windows' MOD_ALT, MOD_CONTROL and MOD_SHIFT.
constexpr int kModAlt = 1, kModCtrl = 2, kModShift = 4;
struct KeyBinding {
  int vk = 0;     // Windows virtual-key code; 0 = none. 4, 5, 6 = middle mouse, mouse button 4, mouse button 5
  int mods = 0;   // 0 = the key alone, also answering while Ctrl and/or Shift are held (players hold them while moving)
};

const char* key_action_name(KeyAction a);    // "gameView", "overlay", "ptt", "mute", "mark", "map", "journal"
const char* key_action_label(KeyAction a);   // the name the player sees, e.g. "Mute microphone"
bool key_action_from_name(const std::string& name, KeyAction& out);
bool key_is_mouse(int vk);
// True for a key that writes a character (so it is left alone while the game's chat is open).
bool key_types_text(int vk, int mods);
KeyBinding key_binding(const Settings& s, KeyAction a);
void set_key_binding(Settings& s, KeyAction a, KeyBinding b);   // stores as given (see key_normal)
KeyBinding key_normal(KeyAction a, KeyBinding b);               // mouse buttons and push-to-talk carry no modifiers
// Why this key cannot be used for this action, or "" if it can (vk 0, no key, always can). `code`, if given, gets the
// result code the page has words for ("key-esc", ...; empty when the key can be used).
std::string key_check(KeyAction a, int vk, int mods, std::string* code = nullptr);
// The other action that already answers to this key, or -1. Same key with the same modifiers clashes, and a key without
// modifiers also clashes with any modified use of it (it answers while Ctrl/Shift are held, and the mouse and polled
// keys see the key whatever is held).
int key_conflict(const Settings& s, KeyAction a, KeyBinding b);
struct SetKeyResult {
  std::string error;   // empty: stored
  std::string code;    // the result code with the error ("key-in-use", "key-esc", ...)
  int conflict = -1;   // the KeyAction that already has the key, when that is the reason
};
// Checks the action name, the key and clashes, then stores the binding in `s` (nothing is changed on an error).
SetKeyResult set_key(Settings& s, const std::string& action, int vk, int mods);

// How much to enlarge the page in the in-game view: it is laid out for a 1080-line screen at 100% Windows scaling and
// grows with the game's window, so it reads the same on every resolution. `dpi` is already applied by the web view.
double game_view_zoom(int width_px, int height_px, int dpi, int scale_percent);


class SettingsStore {
 public:
  explicit SettingsStore(std::string data_dir);
  Settings load();  // defaults (and first_run) if missing or damaged; a damaged file is kept as settings.json.damaged
  bool save(const Settings& s);
  bool first_run() const { return first_run_; }
  const std::string& data_dir() const { return dir_; }
  std::string backup_dir() const;

 private:
  std::string dir_, file_;
  bool first_run_ = false;
};

}  // namespace isle
