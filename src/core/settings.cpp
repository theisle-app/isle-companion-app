#include "settings.h"

#include <algorithm>
#include <tuple>

#include "json.h"
#include "platform.h"

namespace isle {

SettingsStore::SettingsStore(std::string data_dir) : dir_(std::move(data_dir)), file_(join_path(dir_, "settings.json")) {}

double game_view_zoom(int width_px, int height_px, int dpi, int scale_percent) {
  if (dpi < 48) dpi = 96;
  const double w = width_px * 96.0 / dpi, h = height_px * 96.0 / dpi;
  // The smaller of the two sides decides, so a narrow or a very wide window both keep room for every panel.
  // It is not shrunk on small screens: the page rearranges itself there, and the text stays readable.
  double z = std::max(0.9, std::min(h / 1080.0, w / 1600.0));
  z *= std::max(50, std::min(200, scale_percent)) / 100.0;
  return std::max(0.5, std::min(4.0, z));
}

// ---------------- keys for actions ----------------
namespace {
const char* const kActionNames[kKeyActionCount] = {"gameView", "overlay", "ptt", "mute", "mark", "map", "journal"};
const char* const kActionLabels[kKeyActionCount] = {"Open the app over the game", "Show/hide the mini-map", "Push-to-talk",
                                                    "Mute microphone", "Mark this spot", "Open map", "Open journal"};
int idx(KeyAction a) { return static_cast<int>(a); }
// Read by polling the key's state (the game still gets the key) rather than registered with Windows.
bool polled_action(KeyAction a) { return a == KeyAction::Overlay || a == KeyAction::PushToTalk; }
}  // namespace

const char* key_action_name(KeyAction a) { return kActionNames[idx(a)]; }
const char* key_action_label(KeyAction a) { return kActionLabels[idx(a)]; }
bool key_action_from_name(const std::string& name, KeyAction& out) {
  for (int i = 0; i < kKeyActionCount; i++)
    if (name == kActionNames[i]) { out = static_cast<KeyAction>(i); return true; }
  return false;
}
bool key_is_mouse(int vk) { return vk >= 4 && vk <= 6; }
bool key_types_text(int vk, int mods) {
  if (mods & (kModCtrl | kModAlt)) return false;
  return vk == 0x20 || (vk >= '0' && vk <= 'Z') || vk >= 0xBA;   // the rule the in-game key always had
}

KeyBinding key_binding(const Settings& s, KeyAction a) {
  switch (a) {
    case KeyAction::GameView: return {s.game_key, s.game_mods};
    case KeyAction::Overlay: return {s.overlay_key, s.overlay_mods};
    case KeyAction::PushToTalk: return {s.ptt_key, 0};
    case KeyAction::Mute: return {s.mute_key, s.mute_mods};
    case KeyAction::Mark: return {s.mark_key, s.mark_mods};
    case KeyAction::Map: return {s.map_key, s.map_mods};
    case KeyAction::Journal: return {s.journal_key, s.journal_mods};
  }
  return {};
}
void set_key_binding(Settings& s, KeyAction a, KeyBinding b) {
  switch (a) {
    case KeyAction::GameView: s.game_key = b.vk; s.game_mods = b.mods; break;
    case KeyAction::Overlay: s.overlay_key = b.vk; s.overlay_mods = b.mods; break;
    case KeyAction::PushToTalk: s.ptt_key = b.vk; break;
    case KeyAction::Mute: s.mute_key = b.vk; s.mute_mods = b.mods; break;
    case KeyAction::Mark: s.mark_key = b.vk; s.mark_mods = b.mods; break;
    case KeyAction::Map: s.map_key = b.vk; s.map_mods = b.mods; break;
    case KeyAction::Journal: s.journal_key = b.vk; s.journal_mods = b.mods; break;
  }
}
KeyBinding key_normal(KeyAction a, KeyBinding b) {
  if (b.vk == 0) return {};
  b.mods &= kModAlt | kModCtrl | kModShift;
  if (key_is_mouse(b.vk) || a == KeyAction::PushToTalk) b.mods = 0;
  return b;
}

std::string key_check(KeyAction a, int vk, int mods) {
  if (vk == 0) return {};
  if (vk < 0 || vk > 254) return "That key is out of range.";
  if (mods & ~(kModAlt | kModCtrl | kModShift)) return "Only Ctrl, Shift and Alt can be held with a key.";
  if (vk <= 3 || vk == 7) return "Left and right mouse buttons cannot be used.";   // 3 = Ctrl+Break, 7 = unassigned
  if (vk == 4 && !polled_action(a)) return "Use mouse button 4 or 5, or a key.";   // the old mini-map and voice pickers allow it
  if (vk == 0x1B) return "Esc is kept for going back.";
  // A mouse button gives our window no right to take the focus, so the view could open without the keyboard and
  // close again at the next check: keys only for the actions that open it (Controls review, 2026-12-12).
  if (key_is_mouse(vk) && (a == KeyAction::GameView || a == KeyAction::Map || a == KeyAction::Journal))
    return "Opening the app over the game needs a key, not a mouse button.";
  if (vk == 0x5B || vk == 0x5C || vk == 0x5D) return "The Windows and menu keys cannot be used.";
  bool modifier = (vk >= 0x10 && vk <= 0x12) || (vk >= 0xA0 && vk <= 0xA5);
  if (modifier && a != KeyAction::PushToTalk) return "Ctrl, Shift and Alt can only be held with another key.";
  // Registered with Windows: F12 is kept for debuggers (RegisterHotKey refuses it), Alt+F4 closes the game.
  if (!polled_action(a) && !key_is_mouse(vk)) {
    if (vk == 0x7B) return "F12 is kept by Windows. Choose another key.";
    if (vk == 0x73 && (mods & kModAlt)) return "Alt+F4 closes the game.";
  }
  return {};
}

int key_conflict(const Settings& s, KeyAction a, KeyBinding b) {
  b = key_normal(a, b);
  if (!b.vk) return -1;
  for (int i = 0; i < kKeyActionCount; i++) {
    auto other = static_cast<KeyAction>(i);
    if (other == a) continue;
    KeyBinding o = key_normal(other, key_binding(s, other));
    if (o.vk == b.vk && (o.mods == b.mods || o.mods == 0 || b.mods == 0)) return i;
  }
  return -1;
}

SetKeyResult set_key(Settings& s, const std::string& action, int vk, int mods) {
  SetKeyResult r;
  KeyAction a;
  if (!key_action_from_name(action, a)) { r.error = "Unknown action."; return r; }
  r.error = key_check(a, vk, mods);
  if (!r.error.empty()) return r;
  KeyBinding b = key_normal(a, {vk, mods});
  r.conflict = key_conflict(s, a, b);
  if (r.conflict >= 0) {
    r.error = std::string("Already used by ") + kActionLabels[r.conflict] + ".";
    return r;
  }
  set_key_binding(s, a, b);
  return r;
}

std::string SettingsStore::backup_dir() const { return join_path(dir_, "backups"); }

Settings SettingsStore::load() {
  Settings s;
  std::vector<unsigned char> bytes;
  if (!file_exists(file_) || !read_all_shared(file_, bytes)) { first_run_ = true; return s; }
  JsonValue v;
  if (!json_parse(std::string(bytes.begin(), bytes.end()), v) || v.type != JsonValue::Type::Object) {
    copy_file_to(file_, file_ + ".damaged");
    first_run_ = true;
    return s;
  }
  s.policy.logging_enabled = v.get_bool("LoggingEnabled", true);
  s.policy.only_while_app_runs = v.get_string("LoggingMode", "WhileInstalled") == "OnlyWhileAppRuns";
  // -1 (the game's own default) to 100, as the page may set it; anything else is clamped before it reaches Engine.ini.
  s.policy.keep_logs = v.get_int("KeepLogFiles", 1, -1, 100);
  s.always_on_top = v.get_bool("AlwaysOnTop", false);
  s.close_to_tray = v.get_bool("CloseToTray", false);
  s.tray_hint_shown = v.get_bool("TrayHintShown", false);
  s.win_x = v.get_int("WindowLeft", -1, -100000, 100000);
  s.win_y = v.get_int("WindowTop", -1, -100000, 100000);
  s.win_w = v.get_int("WindowWidth", 0, 0, 100000);
  s.win_h = v.get_int("WindowHeight", 0, 0, 100000);
  s.overlay_enabled = v.get_bool("OverlayEnabled", false);
  s.overlay_corner = v.get_int("OverlayCorner", 0, 0, 3);
  s.overlay_size = v.get_int("OverlaySize", 200, 160, 480);
  s.overlay_opacity = v.get_int("OverlayOpacity", 85, 30, 100);
  // Owner 2026-12-11: the old default (70) was too see-through; a copy still on it moves to the new default (85).
  s.overlay_opacity_chosen = v.get_bool("OverlayOpacityChosen", false);
  if (s.overlay_opacity == 70 && !s.overlay_opacity_chosen) s.overlay_opacity = 85;
  s.overlay_key = v.get_int("OverlayKey", 0, 0, 255);
  s.overlay_hide_in_menus = v.get_bool("OverlayHideInMenus", true);
  s.game_key = v.get_int("GameViewKey", 0x78, 0, 255);
  s.game_opacity = v.get_int("GameViewOpacity", 100, 50, 100);
  s.game_scale = v.get_int("GameViewScale", 100, 50, 200);
  s.overlay_mods = v.get_int("OverlayKeyMods", 0, 0, 7);
  s.game_mods = v.get_int("GameViewKeyMods", 0, 0, 7);
  s.streamer_capture = v.get_bool("StreamerCapture", false);
  // The newer keys are checked as they are read: a key that cannot be used, or one an earlier action already has (only
  // possible in a file edited by hand), is left unset. Push-to-talk is not cleared for a clash: the page sends its own
  // choice again anyway, and older pages let it share a key with the mini-map.
  for (auto [a, key, mods, def] : {std::make_tuple(KeyAction::PushToTalk, "PushToTalkKey", "", 0x05),
                                   std::make_tuple(KeyAction::Mute, "MuteKey", "MuteKeyMods", 0),
                                   std::make_tuple(KeyAction::Mark, "MarkKey", "MarkKeyMods", 0),
                                   std::make_tuple(KeyAction::Map, "MapKey", "MapKeyMods", 0),
                                   std::make_tuple(KeyAction::Journal, "JournalKey", "JournalKeyMods", 0)}) {
    double vk = v.get_number(key, def), md = *mods ? v.get_number(mods, 0) : 0;
    KeyBinding b{vk >= 0 && vk <= 254 ? static_cast<int>(vk) : 0, md >= 0 && md <= 7 ? static_cast<int>(md) : 0};
    b = key_normal(a, b);
    if (!key_check(a, b.vk, b.mods).empty() || (a != KeyAction::PushToTalk && key_conflict(s, a, b) >= 0)) b = {};
    set_key_binding(s, a, b);
  }
  if (auto ini = v.get("Ini"); ini && ini->type == JsonValue::Type::Object) {
    if (auto added = ini->get("Added"); added && added->type == JsonValue::Type::Array) {
      for (const auto& e : added->arr)
        if (e.type == JsonValue::Type::Object && !e.get_string("Key").empty())
          s.ini.added.push_back({e.get_string("Section"), e.get_string("Key"), e.get_string("Value")});
    } else if (auto keys = ini->get("AddedKeys"); keys && keys->type == JsonValue::Type::Array) {
      // Older format (and the retired WPF app): [Core.Log] key names only, always with the app's values.
      for (const auto& k : keys->arr)
        if (k.type == JsonValue::Type::String)
          for (const auto& kv : app_keys())
            if (kv.first == k.str) s.ini.added.push_back({kIniSection, kv.first, kv.second});
      if (ini->get_bool("CreatedSection", false)) s.ini.created_sections.push_back(kIniSection);
    }
    if (auto secs = ini->get("CreatedSections"); secs && secs->type == JsonValue::Type::Array)
      for (const auto& c : secs->arr)
        if (c.type == JsonValue::Type::String) s.ini.created_sections.push_back(c.str);
    s.ini.created_file = ini->get_bool("CreatedFile", false);
    s.ini.ini_path = ini->get_string("IniPath");
    s.ini.applied_at_local = ini->get_string("AppliedAtLocal");
  }
  return s;
}

bool SettingsStore::save(const Settings& s) {
  make_dirs(dir_);
  JsonWriter w;
  w.begin_object()
      .kv("LoggingMode", s.policy.only_while_app_runs ? "OnlyWhileAppRuns" : "WhileInstalled")
      .kv("LoggingEnabled", s.policy.logging_enabled)
      .kv("KeepLogFiles", s.policy.keep_logs)
      .key("Ini").begin_object().key("Added").begin_array();
  for (const auto& e : s.ini.added)
    w.begin_object().kv("Section", e.section).kv("Key", e.key).kv("Value", e.value).end_object();
  w.end_array().key("CreatedSections").begin_array();
  for (const auto& c : s.ini.created_sections) w.value(c);
  w.end_array()
      .kv("CreatedFile", s.ini.created_file)
      .kv_opt("IniPath", s.ini.ini_path)
      .kv_opt("AppliedAtLocal", s.ini.applied_at_local)
      .end_object()
      .kv("AlwaysOnTop", s.always_on_top)
      .kv("CloseToTray", s.close_to_tray)
      .kv("TrayHintShown", s.tray_hint_shown)
      .kv("WindowLeft", s.win_x)
      .kv("WindowTop", s.win_y)
      .kv("WindowWidth", s.win_w)
      .kv("WindowHeight", s.win_h)
      .kv("OverlayEnabled", s.overlay_enabled)
      .kv("OverlayCorner", s.overlay_corner)
      .kv("OverlaySize", s.overlay_size)
      .kv("OverlayOpacity", s.overlay_opacity)
      .kv("OverlayOpacityChosen", s.overlay_opacity_chosen)
      .kv("OverlayKey", s.overlay_key)
      .kv("OverlayHideInMenus", s.overlay_hide_in_menus)
      .kv("GameViewKey", s.game_key)
      .kv("GameViewOpacity", s.game_opacity)
      .kv("GameViewScale", s.game_scale)
      .kv("GameViewKeyMods", s.game_mods)
      .kv("OverlayKeyMods", s.overlay_mods)
      .kv("PushToTalkKey", s.ptt_key)
      .kv("MuteKey", s.mute_key)
      .kv("MuteKeyMods", s.mute_mods)
      .kv("MarkKey", s.mark_key)
      .kv("MarkKeyMods", s.mark_mods)
      .kv("MapKey", s.map_key)
      .kv("MapKeyMods", s.map_mods)
      .kv("JournalKey", s.journal_key)
      .kv("JournalKeyMods", s.journal_mods)
      .kv("StreamerCapture", s.streamer_capture)
      .end_object();
  std::string err;
  const std::string& j = w.str();
  return write_atomic(file_, std::vector<unsigned char>(j.begin(), j.end()), err);
}

}  // namespace isle
