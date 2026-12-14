// Isle Companion helper: the small Windows part of Isle Companion.
// It does only what a website cannot:
//   1. keeps two log lines in the game's Engine.ini (only while the game is closed, with backups),
//   2. follows the game's log (TheIsle.log) live,
//   3. shows https://theisle.app/app/ in a window and hands that page the player's position, session and server.
// It never opens the game process, reads its memory, touches its network traffic, sends keys or draws in the game.

#include <string>

// Vendor patch hook (webview.h, security audit 2026-12-12 finding 6): which documents may call the bound functions.
#define WEBVIEW_ISLE_SOURCE_CHECK 1
bool isle_bridge_source_allowed(const std::string& source);

#include "webview/webview.h"

#include <bcrypt.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <winhttp.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../core/ini.h"
#include "../core/json.h"
#include "../core/log_parser.h"
#include "../core/log_tailer.h"
#include "../core/placement.h"
#include "../core/platform.h"
#include "../core/session.h"
#include "../core/settings.h"
#include "../core/update_check.h"
#include "../core/update_key.h"
#include "../../res/resource.h"

using namespace isle;

namespace {

constexpr char kVersion[] = ISLE_VERSION_STR;
const std::string kOrigin = "https://theisle.app/";
const std::string kAppUrl = "https://theisle.app/app/";
constexpr wchar_t kWindowClass[] = L"IsleCompanionHelper";
constexpr wchar_t kMutexName[] = L"Local\\IsleCompanion.Helper";
constexpr wchar_t kShowEventName[] = L"Local\\IsleCompanion.Helper.Show";
constexpr char kGameExe[] = "TheIsleClient-Win64-Shipping.exe";
constexpr UINT WM_TRAY = WM_APP + 10;
constexpr UINT WM_SHOWAPP = WM_APP + 11;
constexpr UINT WM_EXITAPP = WM_APP + 12;
constexpr UINT WM_NEWER_STARTED = WM_APP + 16;  // a newer copy was started: step aside
constexpr int kVersionNumber = ISLE_VERSION_MAJOR * 10000 + ISLE_VERSION_MINOR * 100 + ISLE_VERSION_PATCH;
constexpr UINT_PTR kRetryTimer = 1;
constexpr UINT_PTR kPageWatchTimer = 7;   // the page did not load: load it again (once)
constexpr UINT kTrayShow = 100, kTrayExit = 101;
constexpr double kLiveSeconds = 5.0;

std::wstring W(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}
std::string U(const wchar_t* w) {
  if (!w || !*w) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
  std::string s(n > 0 ? n - 1 : 0, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
  return s;
}
bool starts_with(const std::string& s, const std::string& p) { return s.rfind(p, 0) == 0; }

// ---------------- system DLLs that are not KnownDLLs (security audit 2026-12-12, finding 2) ----------------
// version, winhttp, dwmapi and bcrypt are not linked: Windows resolves linked DLLs before any of our code runs and looks
// in the exe's own folder first, so a DLL of that name planted next to the exe (Downloads, a share) would run inside
// the app. They are loaded here instead, from System32 only, on first use (wWinMain has already made System32 the only
// default place by then). A function that cannot be found is null, and its caller copes.
template <typename F>
F system_function(const wchar_t* dll, const char* name) {
  HMODULE m = LoadLibraryExW(dll, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  return m ? reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(m, name))) : nullptr;
}
// The function `fn` of `dll`, looked up once (a pointer of fn's own type, or null).
#define SYS_FN(dll, fn) ([] { static const auto p = system_function<decltype(&::fn)>(dll, #fn); return p; }())

// ---------------- state shared by the UI thread and the log thread ----------------
struct App {
  HINSTANCE hinst{};
  HWND hwnd{};
  std::unique_ptr<webview::webview> wv;
  ICoreWebView2* core{};
  NOTIFYICONDATAW nid{};

  std::string data_dir, log_path, config_root, diag_path;
  std::unique_ptr<SettingsStore> store;
  Settings settings;
  std::unique_ptr<EngineIni> ini;
  std::unique_ptr<IniCoordinator> coord;

  std::mutex mu;  // guards everything below plus settings/ini/coord
  Session session;
  LineLog lines;              // this game session's lines passed on to the page (the page reads them itself)
  bool game_running = false;
  bool other_build = false;   // another version of The Isle (Legacy) is running; only Evrima is supported
  bool log_exists = false;
  bool catching_up = false;
  int fullscreen_mode = -1;   // the game's window mode from its GameUserSettings.ini (placement.h), -1 not known

  std::atomic<bool> page_ready{false};
  std::atomic<bool> visible{true};
  std::atomic<bool> quitting{false};
  std::atomic<bool> want_snapshot{false};
  std::atomic<bool> offline_page{false};
  std::atomic<bool> background_updates{false};  // page asked for positions while hidden (voice chat)
  std::thread worker;
};
App g;
std::string g_notify_tag;   // the tag of the notification on screen (show_notification), for its click (UI thread)

// ---------------- mini-map overlay state (code further down) ----------------
struct Overlay {
  HWND hwnd{};
  std::unique_ptr<webview::webview> wv;
  ICoreWebView2* core{};
  std::atomic<bool> ready{false}, shown{false}, toggled_off{false}, want_snapshot{false}, failed{false};
  std::atomic<long long> preview_until{0};   // GetTickCount64 time until which the mini-map shows without the game
  std::atomic<int> problem{0};   // 0 none, 1 window could not be made, 2 web view could not start, 3 page did not load
  bool menu_timer = false;   // kMenuTimer running (UI thread)
  int corner = -1, size = 0, dpi = 96;   // the layout last sent to the page
};
// The overlay window is larger than the map (room for speaker names beside it and a "You are talking" tag), and is
// cut to the shapes the page reports, so only the map and the tags cover the game.
constexpr int kOverlaySide = 200, kOverlayTag = 40;   // logical pixels
Overlay g_ov;
constexpr UINT WM_OVERLAY_UPDATE = WM_APP + 14;
// The game runs in exclusive fullscreen: neither the mini-map nor the in-game view can be shown over it (review #4).
std::atomic<bool> g_exclusive{false};
constexpr UINT_PTR kMenuTimer = 9;
constexpr UINT_PTR kCloseViewTimer = 10;   // closing the view waits for the key that closed it to be let go    // a menu opening or closing, from the pointer (menu_now)
constexpr UINT_PTR kFollowTimer = 8;   // the last of a quick series of game window moves (review #7)

// ---------------- the app over the game: state (code further down) ----------------
// The main window itself moves over the game and back, so everything (voice, the life in progress, open panels) simply
// carries on. Opened by a key while the game is in front; takes the mouse until it is closed.
constexpr UINT WM_GAMEVIEW = WM_APP + 17;   // wParam: one of these
enum : WPARAM { kViewClose = 0, kViewOpen = 1, kViewFocusLost = 2, kViewSettings = 3, kViewSyncKey = 4, kViewZoom = 5 };
struct GameView {
  std::atomic<bool> open{false};
  std::atomic<int> problem{0};   // 1: another program uses the key
  HWND game{};                   // the game's window under it, or null (opened from Settings without the game)
  WINDOWPLACEMENT placement{};
  LONG_PTR style = 0, exstyle = 0;
  bool was_visible = true;
  double zoom = 1;
  int key = 0, mods = 0;         // the key registered right now
  DWORD game_pid = 0;
  bool esc = false;              // kEscKeyId is registered
  bool show_max = false;         // hidden again after the view, but it was maximized before
  // The page says it sizes itself over the game (pageZoom): the web view's zoom stays 1 and the page gets the view's size.
  // Pages from before that leave it false, and the app zooms them as before (game_view_zoom). Per page load.
  std::atomic<bool> page_zoom{false};
  int css_w = 0, css_h = 0;      // the view's size in CSS pixels at zoom 1 (UI thread writes, host_json reads)
};
GameView g_view;
constexpr int kGameKeyId = 40;   // and the next three: with Shift, Ctrl, both
constexpr int kEscKeyId = 44;    // only while the view shows a page that cannot listen itself (offline, still loading)

// ---------------- keys for actions (Settings > Controls) ----------------
// Keyboard keys of Mute, Mark, Map and Journal are registered with Windows like the in-game key (only while the game is in
// front); mouse buttons cannot be registered, so they are read by the push-to-talk thread, as is the mini-map key.
constexpr int kActionKeyId = 50;   // mute, mark, map, journal: four ids each (alone, with Shift, Ctrl, both)
constexpr UINT WM_KEY_ACTION = WM_APP + 18;   // wParam: the KeyAction whose key went down (from the polling thread)
struct ActionKey {
  KeyBinding on;                  // registered right now (mute..journal)
  std::atomic<int> problem{0};    // 1: another program uses the key
  ULONGLONG at = 0;               // when it last fired
};
ActionKey g_keys[kKeyActionCount];
std::atomic<bool> g_ptt_on{false};
std::atomic<int> g_ptt_vk{0x05};  // mouse button 4 (XBUTTON1) by default
std::atomic<int> g_poll_vk[kKeyActionCount], g_poll_mods[kKeyActionCount];   // read by the polling thread; 0 = not read


HWND game_window();                 // the game's window (UI thread), further down
std::wstring process_file(DWORD pid);   // a process's file name, further down

void diag(const std::string& msg) {
  if (g.diag_path.empty()) return;
  uint64_t size = 0;
  std::vector<unsigned char> none;
  if (read_shared(g.diag_path, 0, 0, none, size) && size > 256 * 1024) {   // diagnostics stay small (owner: bare minimum on the PC)
    delete_file(g.diag_path + ".old");
    move_file(g.diag_path, g.diag_path + ".old");
  }
  FILE* f = _wfopen(W(g.diag_path).c_str(), L"ab");
  if (!f) return;
  std::string line = local_time_text() + " " + msg + "\r\n";
  fwrite(line.data(), 1, line.size(), f);
  fclose(f);
}

void save_settings_locked() {
  // Screen coordinates of the window in its normal state (not minimized, maximized or hidden).
  RECT r;
  if (g.hwnd && !g_view.open && IsWindowVisible(g.hwnd) && !IsIconic(g.hwnd) && !IsZoomed(g.hwnd) && GetWindowRect(g.hwnd, &r)) {
    g.settings.win_x = r.left;
    g.settings.win_y = r.top;
    g.settings.win_w = r.right - r.left;
    g.settings.win_h = r.bottom - r.top;
  }
  if (!g.store->save(g.settings)) diag("Saving settings failed");
}

// ---------------- messages for the page ----------------
// Every action's key: {"gameView": {"vk", "mods", "problem"}, ..., "ptt": {..., "on"}}.
std::string keys_json_locked() {
  JsonWriter w;
  w.begin_object();
  for (int i = 0; i < kKeyActionCount; i++) {
    auto a = static_cast<KeyAction>(i);
    KeyBinding b = key_binding(g.settings, a);
    w.key(key_action_name(a)).begin_object().kv("vk", b.vk).kv("mods", b.mods)
        .kv("problem", a == KeyAction::GameView ? g_view.problem.load() : g_keys[i].problem.load());
    if (a == KeyAction::PushToTalk) w.kv("on", g_ptt_on.load());
    w.end_object();
  }
  w.end_object();
  return w.str();
}

// The text that goes along with an Engine.ini error code, for pages that do not know the code yet. Windows' own text
// (from saving the file) stays in the app's log.
std::string ini_error_text(const std::string& error) {
  if (std::string(ini_error_code(error)) == "ini-not-saved")
    return "The game's settings file (Engine.ini) could not be saved. Try again in a moment.";
  return error;
}

std::string host_json_locked() {
  JsonWriter w;
  w.begin_object()
      .kv("t", "host")
      .kv("version", kVersion)
      .kv("gameRunning", g.game_running)
      .kv("wrongBuild", g.other_build || (g.game_running && g.session.legacy()))
      .kv("onServer", g.session.connected)
      .kv("logExists", g.log_exists)
      .kv("catchingUp", g.catching_up)
      .kv("exclusiveFullscreen", g_exclusive.load())
      .key("ini").begin_object()
      .kv("status", ini_status_name(g.coord->status()))
      .kv("waitingForGameToClose", g.coord->waiting_for_game_to_close())
      .kv_opt("error", ini_error_text(g.coord->last_error()))
      .kv_opt("code", ini_error_code(g.coord->last_error()))
      .kv_opt("appliedAt", g.settings.ini.applied_at_local)
      .kv_opt("path", g.ini->find_ini_path())
      .end_object()
      .key("logging").begin_object()
      .kv("enabled", g.settings.policy.logging_enabled)
      .kv("mode", g.settings.policy.only_while_app_runs ? "onlyWhileAppRuns" : "whileInstalled")
      .kv("keepLogs", g.settings.policy.keep_logs)
      .kv("keepLogsInFile", g.ini->current_int(kLogFilesSection, kKeepLogsKey))
      .end_object()
      .kv("topmost", g.settings.always_on_top)
      .kv("closeToTray", g.settings.close_to_tray)
      .key("overlay").begin_object()
      .kv("enabled", g.settings.overlay_enabled)
      .kv("corner", g.settings.overlay_corner)
      .kv("size", g.settings.overlay_size)
      .kv("opacity", g.settings.overlay_opacity)
      .kv("key", g.settings.overlay_key)
      .kv("shown", g_ov.shown.load())
      .kv("gameRunning", g.game_running)
      .kv("problem", g_ov.problem.load())
      .kv("hideInMenus", g.settings.overlay_hide_in_menus)
      .kv("menuOpen", g.session.menu_open)
      .kv("inPlay", g.session.in_play())
      .end_object()
      .key("gameView").begin_object()
      .kv("open", g_view.open.load())
      .kv("key", g.settings.game_key)
      .kv("opacity", g.settings.game_opacity)
      .kv("scale", g.settings.game_scale)
      .kv("problem", g_view.problem.load())
      .kv("zoomByPage", g_view.page_zoom.load());
  if (g_view.open && g_view.css_w > 0) w.kv("width", g_view.css_w).kv("height", g_view.css_h);
  w.end_object()
      .key("keys").raw(keys_json_locked())
      .end_object();
  return w.str();
}

bool position_live_locked() {
  return g.session.has_position && g.session.position.time > 0 &&
         std::abs(now_unix() - g.session.position.time) <= kLiveSeconds;
}

std::string snapshot_json_locked() {
  JsonWriter w;
  w.begin_object()
      .kv("t", "snapshot")
      .key("host").raw(host_json_locked())
      .key("session").raw(g.session.session_json())
      .key("pos").raw(g.session.position_json(position_live_locked()))
      .key("trail").raw(g.session.trail_json())
      .key("lines").raw(g.lines.json())
      .end_object();
  return w.str();
}

void post_to_overlay(const std::vector<std::string>& msgs) {
  if (msgs.empty() || !g_ov.ready || !g_ov.shown || g.quitting || !g_ov.wv) return;
  std::string js = "window.__isleHost&&window.__isleHost.receive([";
  for (size_t i = 0; i < msgs.size(); i++) { if (i) js += ','; js += msgs[i]; }
  js += "]);";
  g_ov.wv->dispatch([js = std::move(js)] { if (!g.quitting && g_ov.wv) g_ov.wv->eval(js); });
}

void post_to_page(std::vector<std::string> msgs) {
  if (msgs.empty() || !g.page_ready || g.quitting || !g.wv) return;
  std::string js = "window.__isleHost&&window.__isleHost.receive([";
  for (size_t i = 0; i < msgs.size(); i++) {
    if (i) js += ',';
    js += msgs[i];
  }
  js += "]);";
  g.wv->dispatch([js = std::move(js)] {
    if (!g.quitting && g.wv && !g.offline_page) g.wv->eval(js);
  });
}

// ---------------- the log thread ----------------
void worker_loop() {
  LogTailer tailer(g.log_path);
  double last_check = 0;
  std::string last_host, last_session;
  double last_hidden_pos = 0;
  bool last_menu = false, last_connected = false, last_in_play = false;
  long long told_session = 0;
  while (!g.quitting) {
    std::vector<std::string> msgs, line_msgs;
    bool pos_changed = false, restarted_any = false, was_catching_up = false;
    for (int slice = 0; slice < 64 && !g.quitting; slice++) {
      bool restarted = false;
      auto lines = tailer.poll(restarted);
      {
        std::lock_guard<std::mutex> lk(g.mu);
        if (restarted) { restarted_any = true; g.lines.clear(); line_msgs.clear(); }
        for (const auto& l : lines) {
          LogEvent e = parse_line(l);
          if (e.kind == LogEvent::Kind::None) continue;
          g.session.apply(e);
          if (e.kind == LogEvent::Kind::Position) pos_changed = true;
          // The few lines the page reads itself go along as they are (forward_line: never chat, never a Steam ID).
          ForwardedLine f;
          if (forward_line(l, e, f)) {
            if (e.kind == LogEvent::Kind::LogOpen) { g.lines.clear(); line_msgs.clear(); }
            line_msgs.push_back(LineLog::message(g.lines.add(f)));
          }
        }
        g.log_exists = tailer.file_exists();
        g.catching_up = tailer.more_available();
      }
      if (!tailer.more_available()) break;
      was_catching_up = true;
      std::this_thread::sleep_for(std::chrono::milliseconds(15));  // catch up on a big log gently
    }

    double now = now_unix();
    bool ov_now = false;
    {
      std::lock_guard<std::mutex> lk(g.mu);
      // A menu opened or closed, a server was joined or left, or play began or ended (choosing a dinosaur, a death): the
      // mini-map follows at once, not at the next check.
      ov_now = g.session.menu_open != last_menu || g.session.connected != last_connected || g.session.in_play() != last_in_play;
      last_menu = g.session.menu_open;
      last_in_play = g.session.in_play();
      // A game session without positions: note once why, so "Restart the game" can be explained afterwards.
      if (g.game_running && !g.session.logging_on && g.session.state != GameState::Unknown && told_session != g.session.session_number) {
        told_session = g.session.session_number;
        diag("This game session has no position setting. " + g.session.game_started_text + "; Engine.ini now " + ini_status_name(g.coord->status()) +
             ", lines last added " + (g.settings.ini.applied_at_local.empty() ? "never" : g.settings.ini.applied_at_local) +
             ", setting " + (g.settings.policy.logging_enabled ? "on" : "off") + (g.settings.policy.only_while_app_runs ? ", only while the app runs" : ""));
      }
      last_connected = g.session.connected;
      if (now - last_check >= 2.0) {
        last_check = now;
        g.game_running = process_running(kGameExe);
        bool other = !g.game_running && other_isle_running(kGameExe);
        if (other && !g.other_build) diag("Another version of The Isle is running; only Evrima is supported");
        g.other_build = other;
        // Read only, from the folder Engine.ini is in. 0 = exclusive fullscreen (see game_exclusive).
        std::string engine = g.game_running ? g.ini->find_ini_path() : std::string();
        g.fullscreen_mode = engine.empty() ? -1 : fullscreen_mode_in_file(join_path(parent_dir(engine), "GameUserSettings.ini"));
        std::string before_err = g.coord->last_error();
        if (g.coord->tick(g.game_running)) {
          save_settings_locked();
          if (!g.coord->last_error().empty() && g.coord->last_error() != before_err) diag("Engine.ini: " + g.coord->last_error());
          else if (g.coord->last_error().empty()) diag(std::string("Engine.ini now ") + ini_status_name(g.coord->status()));
        }
      }
      std::string host = host_json_locked();
      if (restarted_any || was_catching_up || g.want_snapshot.exchange(false)) {
        msgs.push_back(snapshot_json_locked());   // holds this session's lines: line_msgs are in it
        last_host = host;
        last_session = g.session.session_json(false);
      } else {
        if (host != last_host) { msgs.push_back(host); last_host = host; }
        // The lines first, so the page has read them when the app's own session fields arrive (it compares the two).
        for (auto& m : line_msgs) msgs.push_back(std::move(m));
        // Compared without the running position count, so it goes out when something changed, not with every position.
        std::string sess = g.session.session_json(false);
        if (sess != last_session) { msgs.push_back(g.session.session_json()); last_session = sess; }
        // While hidden, positions go out only if the page asked (voice chat), at most 5 a second.
        if (pos_changed && (g.visible || (g.background_updates && now - last_hidden_pos >= 0.2))) {
          if (!g.visible) last_hidden_pos = now;
          msgs.push_back(g.session.position_json(position_live_locked()));
        }
      }
      // The mini-map gets its own copy: a snapshot when it appears, then positions at full rate while it is shown.
      std::vector<std::string> ov;
      if (g_ov.want_snapshot.exchange(false)) ov.push_back(snapshot_json_locked());
      else if (pos_changed) ov.push_back(g.session.position_json(position_live_locked()));
      if (!ov.empty()) post_to_overlay(ov);
    }
    if ((ov_now || now - last_check < 0.15) && g.hwnd) PostMessageW(g.hwnd, WM_OVERLAY_UPDATE, 0, 0);  // right after each game check
    post_to_page(std::move(msgs));
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
}

// Re-encodes a parsed JSON value (used to relay group members to the mini-map).
void json_write(const JsonValue& v, JsonWriter& w) {
  switch (v.type) {
    case JsonValue::Type::Null: w.null(); break;
    case JsonValue::Type::Bool: w.value(v.b); break;
    case JsonValue::Type::Number: w.value(v.num, 2); break;
    case JsonValue::Type::String: w.value(v.str); break;
    case JsonValue::Type::Array: w.begin_array(); for (const auto& x : v.arr) json_write(x, w); w.end_array(); break;
    case JsonValue::Type::Object: w.begin_object(); for (const auto& [k, x] : v.obj) { w.key(k); json_write(x, w); } w.end_object(); break;
  }
}

// ---------------- page bridge (UI thread) ----------------
std::string current_source() {
  if (!g.core) return {};
  LPWSTR src = nullptr;
  std::string s;
  if (SUCCEEDED(g.core->get_Source(&src)) && src) s = U(src);
  if (src) CoTaskMemFree(src);
  return s;
}
bool from_our_site() { return starts_with(current_source(), kOrigin); }

// {ok: false, code, error}: the page says the code in its own words; the text goes along for pages that do not know the
// code yet (this release only: it can go once this version is the minimum).
std::string error_json(const std::string& code, const std::string& text) {
  JsonWriter w;
  w.begin_object().kv("ok", false).kv("code", code).kv("error", text).end_object();
  return w.str();
}

// {ok:false, code, error, conflict: the other action's name (only when that is the reason)}
std::string key_error_json(const SetKeyResult& r) {
  JsonWriter w;
  w.begin_object().kv("ok", false).kv("code", r.code).kv("error", r.error);
  if (r.conflict >= 0) w.kv("conflict", key_action_name(static_cast<KeyAction>(r.conflict)));
  w.end_object();
  return w.str();
}

// A whole number from the page, or -1 (refused by the key checks) when it is missing, fractional or absurd.
int json_int(const JsonValue& data, const std::string& k, int def) {
  const JsonValue* v = data.get(k);
  if (!v) return def;
  if (v->type != JsonValue::Type::Number || !(v->num >= -1 && v->num <= 100000) || v->num != static_cast<double>(static_cast<int>(v->num))) return -1;
  return static_cast<int>(v->num);
}

void open_folder(const std::string& dir) {
  if (dir.empty() || !dir_exists(dir)) return;
  ShellExecuteW(g.hwnd, L"open", W(dir).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void set_topmost(bool on) {
  SetWindowPos(g.hwnd, on ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

// ---------------- push-to-talk key and the keys read by polling ----------------
// While push-to-talk is selected, the helper reads one key's state (it does not take the key: the game still gets it)
// and tells the page when it goes down or up. Nothing is read while push-to-talk is off. The same thread reads the
// mini-map key (while the mini-map is on) and any action bound to a mouse button.
std::thread g_ptt_thread;

// Which keys the polling thread reads. Called after every change of the keys or of the mini-map switch.
void refresh_keys_locked() {
  for (int i = 0; i < kKeyActionCount; i++) {
    auto a = static_cast<KeyAction>(i);
    KeyBinding b = key_binding(g.settings, a);
    bool polled = a == KeyAction::Overlay ? g.settings.overlay_enabled : a != KeyAction::PushToTalk && key_is_mouse(b.vk);
    g_poll_mods[i] = b.mods;
    g_poll_vk[i] = polled ? b.vk : 0;
  }
  g_ptt_vk = g.settings.ptt_key;
}

bool key_down(int vk) { return vk > 0 && (GetAsyncKeyState(vk) & 0x8000) != 0; }
// Exactly these of Ctrl, Shift and Alt are held; no modifiers asked for means "whatever is held" (players hold Shift
// and Ctrl while moving).
bool mods_held(int mods) {
  if (!mods) return true;
  return key_down(VK_CONTROL) == ((mods & kModCtrl) != 0) && key_down(VK_SHIFT) == ((mods & kModShift) != 0) &&
         key_down(VK_MENU) == ((mods & kModAlt) != 0);
}

// Keys are read only while the game or this app (including its own boxes) is in front (security audit 2026-12-12,
// finding 4): typing in Discord, a browser or a password box never opens the microphone and is never seen. Polling
// thread only.
bool keys_apply() {
  HWND f = GetForegroundWindow();
  if (!f) return false;
  if (f == g.hwnd || (g.hwnd && GetAncestor(f, GA_ROOTOWNER) == g.hwnd)) return true;
  DWORD pid = 0;
  GetWindowThreadProcessId(f, &pid);
  if (pid == GetCurrentProcessId()) return true;
  // The game: by its process's file name, looked up again when another process comes to the front or every 2 s
  // (Windows reuses process ids).
  static DWORD last_pid = 0;
  static bool last_game = false;
  static ULONGLONG checked = 0;
  ULONGLONG now = GetTickCount64();
  if (pid != last_pid || now - checked > 2000) {
    last_pid = pid;
    checked = now;
    last_game = pid && _wcsicmp(process_file(pid).c_str(), W(kGameExe).c_str()) == 0;
  }
  return last_game;
}

void ptt_loop() {
  bool down = false;
  bool was[kKeyActionCount] = {};
  bool applied = false;
  KeyBinding seen[kKeyActionCount];
  while (!g.quitting) {
    bool any = false;
    bool wanted = g_ptt_on;
    for (int i = 0; i < kKeyActionCount; i++) wanted = wanted || g_poll_vk[i].load() != 0;
    // Not a single key state is read while another program is in front.
    bool apply = wanted && keys_apply();
    for (int i = 0; i < kKeyActionCount; i++) {
      KeyBinding b{g_poll_vk[i].load(), g_poll_mods[i].load()};
      if (!b.vk) { seen[i] = {}; was[i] = false; continue; }
      any = true;
      bool d = apply && key_down(b.vk) && mods_held(b.mods);
      // One message per press, as it goes down (not while held); a key already down when it was chosen, or when the
      // game or this app came to the front, does not count. The window decides whether it applies (which window is in front).
      if (d && !was[i] && applied && b.vk == seen[i].vk && b.mods == seen[i].mods) PostMessageW(g.hwnd, WM_KEY_ACTION, i, 0);
      was[i] = d;
      seen[i] = b;
    }
    applied = apply;
    bool now = apply && g_ptt_on && key_down(g_ptt_vk);
    if (now != down) {
      down = now;
      std::string js = std::string("window.islePushToTalk&&window.islePushToTalk(") + (now ? "true" : "false") + ")";
      g.wv->dispatch([js] { if (!g.quitting && g.wv) g.wv->eval(js); });
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(any || g_ptt_on ? 15 : 100));
  }
}

// ---------------- updates (security audit 2026-12-12, finding 1) ----------------
// Since 2026-12-12: an update must be approved by the offline update key built
// into the app, and the app asks the player before installing. So version.json counts only with a valid signature by
// that key (version.json.sig), only a newer version is offered, the player answers in the app's own question box (a
// page cannot click it), and the download must have the signed SHA-256. This does not rely on the exe's code signature.
std::atomic<bool> g_updating{false};
constexpr UINT WM_UPDATE_ASK = WM_APP + 19;   // lParam: UpdateManifest* (the window takes it over)

// HTTPS GET from our own site only. At most `cap` bytes: a larger answer fails, and `code` gets the update code for why
// (update_text). `status` gets the HTTP status (0: none).
bool https_get(const std::wstring& path, std::vector<unsigned char>& out, std::string& code, size_t cap, DWORD* status_out = nullptr) {
  out.clear();
  if (status_out) *status_out = 0;
  auto open = SYS_FN(L"winhttp.dll", WinHttpOpen);
  auto connect = SYS_FN(L"winhttp.dll", WinHttpConnect);
  auto open_request = SYS_FN(L"winhttp.dll", WinHttpOpenRequest);
  auto send = SYS_FN(L"winhttp.dll", WinHttpSendRequest);
  auto receive = SYS_FN(L"winhttp.dll", WinHttpReceiveResponse);
  auto query_headers = SYS_FN(L"winhttp.dll", WinHttpQueryHeaders);
  auto available = SYS_FN(L"winhttp.dll", WinHttpQueryDataAvailable);
  auto read = SYS_FN(L"winhttp.dll", WinHttpReadData);
  auto close = SYS_FN(L"winhttp.dll", WinHttpCloseHandle);
  if (!open || !connect || !open_request || !send || !receive || !query_headers || !available || !read || !close) {
    diag("Update: winhttp.dll could not be loaded from System32");
    code = "update-no-download";
    return false;
  }
  HINTERNET ses = open(L"IsleCompanion-Helper", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                       WINHTTP_NO_PROXY_BYPASS, 0);
  if (!ses) { code = "update-no-internet"; return false; }
  HINTERNET con = connect(ses, L"theisle.app", INTERNET_DEFAULT_HTTPS_PORT, 0);
  HINTERNET req = con ? open_request(con, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                     WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE | WINHTTP_FLAG_REFRESH)
                      : nullptr;
  bool ok = req && send(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            receive(req, nullptr);
  DWORD status = 0, len = sizeof status;
  if (ok) query_headers(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                        &status, &len, WINHTTP_NO_HEADER_INDEX);
  if (status_out) *status_out = status;
  if (ok && status == 200) {
    DWORD avail = 0;
    while (available(req, &avail) && avail > 0) {
      if (out.size() + avail > cap) {
        diag("Update download: " + U(path.c_str()) + " is larger than expected");
        code = "update-unexpected";
        ok = false;
        break;
      }
      size_t at = out.size();
      out.resize(at + avail);
      DWORD got = 0;
      if (!read(req, out.data() + at, avail, &got)) { ok = false; break; }
      out.resize(at + got);
    }
  } else if (ok) {
    diag("Update download: the site answered " + std::to_string(status) + " for " + U(path.c_str()));
    code = "update-site-busy";
    ok = false;
  } else {
    code = "update-unreachable";
  }
  if (req) close(req);
  if (con) close(con);
  close(ses);
  return ok;
}

std::string sha256_hex(const std::vector<unsigned char>& data) {
  BCRYPT_ALG_HANDLE alg = nullptr;
  unsigned char hash[32] = {};   // all zero if bcrypt is missing: then no download ever matches
  auto open = SYS_FN(L"bcrypt.dll", BCryptOpenAlgorithmProvider);
  auto hash_fn = SYS_FN(L"bcrypt.dll", BCryptHash);
  auto close = SYS_FN(L"bcrypt.dll", BCryptCloseAlgorithmProvider);
  if (open && hash_fn && close && open(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0) {
    hash_fn(alg, nullptr, 0, const_cast<PUCHAR>(data.data()), static_cast<ULONG>(data.size()), hash, sizeof hash);
    close(alg, 0);
  }
  char hex[65];
  for (int i = 0; i < 32; i++) std::snprintf(hex + i * 2, 3, "%02x", hash[i]);
  return std::string(hex, 64);
}

// The app's own text for an update code, sent along as `detail` for pages that do not know the code yet. The page has
// the same words for the code (and can change them without an app release).
std::string update_text(const std::string& code, const std::string& v) {
  if (code == "update-checking") return "Checking the latest version…";
  if (code == "update-current") return "You already have the latest version.";
  if (code == "update-ask") return "Version " + v + " is ready. Answer the question in the Isle Companion window.";
  if (code == "update-available") return "Version " + v + " is available (you have " + kVersion + ").";
  if (code == "update-downloading") return "Downloading version " + v + "…";
  if (code == "update-restarting") return "Restarting with version " + v + "…";
  if (code == "update-no-download") return "Windows' download component is missing. Download the new version from theisle.app instead.";
  if (code == "update-no-internet") return "No internet connection. Check it and try again.";
  if (code == "update-unreachable") return "Could not reach theisle.app. Check your internet connection and try again.";
  if (code == "update-site-busy") return "theisle.app could not send the update just now. Try again in a moment.";
  if (code == "update-unexpected") return "theisle.app sent something unexpected. Try again later.";
  if (code == "update-unverified")
    return "The update could not be verified, so it was not installed. You can download Isle Companion again from theisle.app.";
  if (code == "update-bad-download") return "The download did not pass its safety check, so it was not used. Try again.";
  if (code == "update-not-saved") return "The new version could not be saved in Isle Companion's folder. Download it from theisle.app instead.";
  if (code == "update-not-replaced") return "The new version could not replace this one. Close Isle Companion and download it again from theisle.app.";
  if (code == "update-blocked")
    return "Windows did not let the new version start; your security software may be blocking it. This version keeps running.";
  return "The update information could not be read. Try again in a moment.";   // update-info-unread
}

// {t: "update", state, code, detail, version?, have?}: `version` the new one, `have` the running one.
void update_status(const std::string& state, const std::string& code, const std::string& version = "") {
  JsonWriter w;
  w.begin_object().kv("t", "update").kv("state", state).kv("code", code).kv("detail", update_text(code, version));
  if (!version.empty()) w.kv("version", version).kv("have", kVersion);
  w.end_object();
  std::string js = "window.__isleHost&&window.__isleHost.receive([" + w.str() + "]);";
  g.wv->dispatch([js] { if (!g.quitting && g.wv) g.wv->eval(js); });
}
void update_failed(const std::string& code) {
  update_status("failed", code.empty() ? "update-info-unread" : code);
  g_updating = false;
}

std::wstring exe_path() {
  wchar_t buf[MAX_PATH * 2];
  DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH * 2);
  return std::wstring(buf, n);
}

// Step 1 (a page asked, e.g. the "Update now" button): read version.json and its signature. Nothing is installed here.
void run_update() {
  if (g_updating.exchange(true)) return;   // one at a time: a page cannot pile up questions
  std::thread([] {
    std::vector<unsigned char> meta, sig;
    std::string err, sig_err;
    update_status("checking", "update-checking");
    if (!https_get(L"/download/version.json", meta, err, 64 << 10)) {
      update_failed(err.empty() ? "update-info-unread" : err);
      return;
    }
    DWORD sig_status = 0;
    bool have_sig = https_get(L"/download/version.json.sig", sig, sig_err, 4 << 10, &sig_status);
    if (!have_sig && sig_status != 404) { update_failed(sig_err); return; }   // not reachable: not the same as unsigned
    auto m = std::make_unique<UpdateManifest>();
    ManifestCheck c = check_update_manifest(std::string(meta.begin(), meta.end()), have_sig ? std::string(sig.begin(), sig.end()) : std::string(),
                                            kUpdatePublicKey, kVersion, *m);
    if (c == ManifestCheck::NotNewer) { update_status("current", "update-current"); g_updating = false; return; }
    if (c != ManifestCheck::Ok) {
      diag(std::string("Update refused: version.json ") + manifest_check_name(c));
      update_failed("update-unverified");
      return;
    }
    update_status("checking", "update-ask", m->version);
    if (!PostMessageW(g.hwnd, WM_UPDATE_ASK, 0, reinterpret_cast<LPARAM>(m.get()))) { g_updating = false; return; }
    m.release();   // the window owns it now
  }).detach();
}

// Step 2 (UI thread): the player answers in the app's own box. Not now is the default button, so a key press that was
// meant for the page cannot install anything.
bool ask_install(const std::string& version) {
  enum { kInstall = 100, kNotNow = 101 };
  std::wstring head = L"Install Isle Companion " + W(version) + L"?";
  std::wstring body = L"This version is signed with Isle Companion's update key. It is downloaded from theisle.app and checked, "
                      L"then Isle Companion restarts. You have version " + W(kVersion) + L".";
  using TaskDialogIndirect_t = HRESULT(WINAPI*)(const TASKDIALOGCONFIG*, int*, int*, BOOL*);
  // Version 6 of the common controls (TaskDialog) comes through the app's manifest (side by side); without it, a plain box.
  HMODULE cc = LoadLibraryW(L"comctl32.dll");
  auto task_dialog = cc ? reinterpret_cast<TaskDialogIndirect_t>(reinterpret_cast<void*>(GetProcAddress(cc, "TaskDialogIndirect"))) : nullptr;
  if (task_dialog) {
    const TASKDIALOG_BUTTON buttons[] = {{kInstall, L"Install"}, {kNotNow, L"Not now"}};
    TASKDIALOGCONFIG c{};
    c.cbSize = sizeof c;
    c.hwndParent = g.hwnd;
    c.hInstance = g.hinst;
    c.dwFlags = TDF_POSITION_RELATIVE_TO_WINDOW | TDF_ALLOW_DIALOG_CANCELLATION;
    c.pszWindowTitle = L"Isle Companion";
    c.pszMainInstruction = head.c_str();
    c.pszContent = body.c_str();
    c.pButtons = buttons;
    c.cButtons = 2;
    c.nDefaultButton = kNotNow;
    int pressed = 0;
    if (SUCCEEDED(task_dialog(&c, &pressed, nullptr, nullptr))) return pressed == kInstall;
  }
  return MessageBoxW(g.hwnd, (head + L"\n\n" + body).c_str(), L"Isle Companion", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES;
}

// Step 3 (after Install): downloads the exe, checks it against the signed SHA-256, puts it in place of this exe (a running
// exe can be renamed on Windows) and starts it. The new copy waits for this one to exit.
void install_update(const UpdateManifest& m) {
  std::thread([latest = m.version, want = m.sha256] {
    std::vector<unsigned char> exe;
    std::string err;
    update_status("downloading", "update-downloading", latest);
    if (!https_get(L"/download/IsleCompanion.exe", exe, err, 64u << 20)) { update_failed(err); return; }
    if (sha256_hex(exe) != want) {
      diag("Update to " + latest + ": the download does not match the signed SHA-256");
      update_failed("update-bad-download");
      return;
    }
    std::wstring me = exe_path(), fresh = me + L".new", old;   // old: where this exe was moved to, if it was
    // Someone may already have put the new version at this exe's name (for example a copy on a network share that was
    // replaced while this one ran, with this one moved aside). Then there is nothing to swap: just start it.
    std::vector<unsigned char> current;
    bool already = read_all_shared(U(me.c_str()), current) && sha256_hex(current) == want;
    if (!already) {
      HANDLE h = CreateFileW(fresh.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
      DWORD put = 0;
      bool wrote = h != INVALID_HANDLE_VALUE && WriteFile(h, exe.data(), static_cast<DWORD>(exe.size()), &put, nullptr) && put == exe.size();
      if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
      // Move this exe aside under a free name (an older ".old" may still be in use), then put the new one in its place.
      bool moved = false;
      for (int i = 0; wrote && i < 20 && !moved; i++) {
        old = me + L".old" + (i ? L"-" + std::to_wstring(i) : L"");
        DeleteFileW(old.c_str());
        moved = MoveFileExW(me.c_str(), old.c_str(), 0) != 0;
      }
      DWORD why = moved ? 0 : GetLastError();
      if (!wrote || !moved || !MoveFileExW(fresh.c_str(), me.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        if (moved) MoveFileExW(old.c_str(), me.c_str(), MOVEFILE_REPLACE_EXISTING);  // put the old one back
        DeleteFileW(fresh.c_str());
        diag("Update could not replace the exe: wrote=" + std::to_string(wrote) + " moved=" + std::to_string(moved) +
             " error=" + std::to_string(why ? why : GetLastError()));
        update_failed(!wrote ? "update-not-saved" : "update-not-replaced");
        return;
      }
    }
    diag("Updated to " + latest + ", restarting");
    update_status("restarting", "update-restarting", latest);
    std::wstring cmd = L"\"" + me + L"\" --updated " + std::to_wstring(GetCurrentProcessId());
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(me.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
      // The new version cannot start (security software or a policy may block it). Keep running, and put this version
      // back so the next start works too.
      DWORD why = GetLastError();
      diag("Updated exe did not start, error " + std::to_string(why));
      if (!old.empty()) {
        MoveFileExW(me.c_str(), fresh.c_str(), MOVEFILE_REPLACE_EXISTING);   // fails if it was removed: fine
        if (!MoveFileExW(old.c_str(), me.c_str(), 0)) diag("The previous version could not be put back, error " + std::to_string(GetLastError()));
        DeleteFileW(fresh.c_str());
      }
      update_failed("update-blocked");
      return;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    PostMessageW(g.hwnd, WM_APP + 13, 0, 0);  // exit for the update
  }).detach();
}

// The window's answer to WM_UPDATE_ASK.
void update_question(std::unique_ptr<UpdateManifest> m) {
  if (g.quitting) { g_updating = false; return; }
  if (ask_install(m->version)) {
    diag("Update to " + m->version + ": the player chose Install");
    install_update(*m);
  } else {
    diag("Update to " + m->version + ": not now");
    update_status("available", "update-available", m->version);
    g_updating = false;
  }
}

// ---------------- Streamer mode: "Hide from capture" (owner 2026-12-12, off by default) ----------------
// The main window (also the app over the game) and the mini-map are left out of streams, recordings and screenshots
// with WDA_EXCLUDEFROMCAPTURE (Windows 10 2004, build 19041, and later). Older Windows only knows WDA_MONITOR: there
// viewers see a black box instead. Checked again with every regular update, so windows made later (the mini-map) and
// windows whose style changed (the app over the game) follow.
std::atomic<int> g_capture_mode{-1};   // what "on" does on this PC: 2 left out, 1 black box, 0 nothing; -1 not known yet
int capture_mode() {
  if (g_capture_mode < 0) {
    int mode = 1;
    using RtlGetVersion_t = LONG(WINAPI*)(OSVERSIONINFOW*);
    OSVERSIONINFOW v{};
    v.dwOSVersionInfoSize = sizeof v;
    if (auto fn = reinterpret_cast<RtlGetVersion_t>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")))
      if (fn(&v) == 0 && (v.dwMajorVersion > 10 || (v.dwMajorVersion == 10 && v.dwBuildNumber >= 19041))) mode = 2;
    g_capture_mode = mode;
  }
  return g_capture_mode;
}
const char* capture_mode_name(int mode) { return mode == 2 ? "hidden" : mode == 1 ? "black" : "none"; }
void sync_capture() {
  bool on;
  {
    std::lock_guard<std::mutex> lk(g.mu);
    on = g.settings.streamer_capture;
  }
  for (HWND h : {g.hwnd, g_ov.hwnd}) {
    if (!h) continue;
    int mode = capture_mode();
    DWORD want = !on || mode == 0 ? WDA_NONE : mode == 2 ? WDA_EXCLUDEFROMCAPTURE : WDA_MONITOR, now = 0;
    if (GetWindowDisplayAffinity(h, &now) && now == want) continue;
    if (SetWindowDisplayAffinity(h, want) || want == WDA_NONE) continue;
    // Refused: step down once (left out -> black box -> nothing), and say so in the page's setting.
    DWORD why = GetLastError();
    int lower = mode == 2 ? 1 : 0;
    if (lower == 1 && SetWindowDisplayAffinity(h, WDA_MONITOR)) g_capture_mode = 1;
    else { g_capture_mode = 0; SetWindowDisplayAffinity(h, WDA_NONE); }
    diag("Hide from capture: Windows refused mode " + std::to_string(mode) + ", error " + std::to_string(why) +
         "; now " + capture_mode_name(g_capture_mode));
  }
}

bool show_notification(const std::string& title, const std::string& text, const std::string& tag);   // further down

std::string handle_command(const std::string& args_json) {
  if (!from_our_site()) return error_json("not-allowed", "not allowed");
  JsonValue args;
  if (!json_parse(args_json, args) || args.type != JsonValue::Type::Array || args.arr.empty() ||
      args.arr[0].type != JsonValue::Type::String)
    return error_json("bad-request", "bad request");
  const std::string op = args.arr[0].str;
  JsonValue none;
  const JsonValue& data = args.arr.size() > 1 ? args.arr[1] : none;

  if (op == "overlayPreview") {   // show the mini-map for a few seconds even without the game (Settings preview)
    long long ms = data.get_int("seconds", 10, 1, 30) * 1000LL;
    g_ov.preview_until = static_cast<long long>(GetTickCount64()) + ms;
    PostMessageW(g.hwnd, WM_OVERLAY_UPDATE, 0, 0);
    // hide it again when the time is up (the regular 2 s check also does this)
    std::thread([ms] { Sleep(static_cast<DWORD>(ms) + 200); if (!g.quitting) PostMessageW(g.hwnd, WM_OVERLAY_UPDATE, 0, 0); }).detach();
    return "{\"ok\":true}";
  }
  // The relay to the mini-map (overlayVoice, overlayGroup) stays in this release: the page also tells the mini-map
  // directly (a BroadcastChannel between the two windows, which share one browser profile), and the relay goes only once
  // that has been seen working in game.
  if (op == "overlayVoice") {   // who is talking (only voices you hear) and whether you are
    JsonWriter w;
    w.begin_object().kv("t", "voice").kv("on", data.get_bool("on", false)).kv("me", data.get_bool("me", false))
        .kv("muted", data.get_bool("muted", false)).key("peers").begin_array();
    if (const JsonValue* p = data.get("peers"); p && p->type == JsonValue::Type::Array)
      for (size_t i = 0; i < p->arr.size() && i < 8; i++)
        if (p->arr[i].type == JsonValue::Type::String) w.value(p->arr[i].str.substr(0, 40));
    w.end_array().end_object();
    post_to_overlay({w.str()});
    return "{\"ok\":true}";
  }
  if (op == "overlayGroup") {
    const JsonValue* m = data.get("members");
    if (m && m->type == JsonValue::Type::Array) {
      JsonWriter w;
      w.begin_object().kv("t", "group").key("members");
      json_write(*m, w);
      w.end_object();
      post_to_overlay({w.str()});
    }
    return "{\"ok\":true}";
  }
  if (op == "setPushToTalk") {
    // Sent by the page again with every voice change, so a clash is not refused here (setKey refuses it): refusing would
    // leave push-to-talk on another key than the page shows.
    // At most one change of key a second (security audit 2026-12-12, finding 3): switching keys quickly would let a page
    // read which keys are typed. The same key again (every voice change) is not a change.
    static ULONGLONG changed_at = 0;
    int vk = json_int(data, "vk", 0);
    bool refused = false;
    if (vk > 0 && key_check(KeyAction::PushToTalk, vk, 0).empty()) {
      std::lock_guard<std::mutex> lk(g.mu);
      if (vk != g.settings.ptt_key) {
        ULONGLONG now = GetTickCount64();
        if (changed_at && now - changed_at < 1000) {
          refused = true;
        } else {
          changed_at = now;
          g.settings.ptt_key = vk;
          save_settings_locked();
          refresh_keys_locked();
        }
      }
    }
    g_ptt_on = data.get_bool("on", false);
    return refused ? error_json("key-too-soon", "The push-to-talk key was just changed. Try again in a moment.") : "{\"ok\":true}";
  }
  if (op == "setStreamer") {   // Streamer mode: {capture: bool}; the page keeps the other parts itself
    bool on;
    {
      std::lock_guard<std::mutex> lk(g.mu);
      on = data.get_bool("capture", g.settings.streamer_capture);
      if (on != g.settings.streamer_capture) {
        g.settings.streamer_capture = on;
        save_settings_locked();
        diag(std::string("Hide from capture turned ") + (on ? "on" : "off"));
      }
    }
    sync_capture();
    JsonWriter w;
    w.begin_object().kv("ok", true).key("capture").begin_object().kv("on", on)
        .kv("mode", capture_mode_name(capture_mode())).end_object().end_object();
    return w.str();
  }
  if (op == "update") {
    run_update();
    return "{\"ok\":true}";
  }
  if (op == "setBackgroundUpdates") {
    g.background_updates = data.get_bool("on", false);
    return "{\"ok\":true}";
  }
  if (op == "gameView") {
    bool open = data.get_bool("open", false);
    // A page may open the full-screen view only over the game's window (security audit 2026-12-12, finding 3): without
    // the game it would cover the whole monitor, enough for a fake prompt.
    if (open) {
      HWND game = g.game_running ? game_window() : nullptr;
      if (!game || IsIconic(game)) return error_json("game-not-running", "Start the game first: this opens over the game's window.");
    }
    PostMessageW(g.hwnd, WM_GAMEVIEW, open ? kViewOpen : kViewClose, 0);
    return "{\"ok\":true}";
  }
  if (op == "pageZoom") {   // {on}: the page sizes itself over the game; the web view's zoom stays 1 there
    bool on = data.get_bool("on", false);
    if (g_view.page_zoom.exchange(on) != on) PostMessageW(g.hwnd, WM_GAMEVIEW, kViewZoom, 0);   // an open view follows
    std::lock_guard<std::mutex> lk(g.mu);
    JsonWriter w;
    w.begin_object().kv("ok", true).key("host").raw(host_json_locked()).end_object();
    return w.str();
  }
  if (op == "notify") {   // {title, text, tag}: a Windows notification from the tray icon (moderators' help desk)
    const JsonValue* t = data.get("title");
    const JsonValue* x = data.get("text");
    if (!t || t->type != JsonValue::Type::String || (x && x->type != JsonValue::Type::String)) return error_json("bad-request", "bad request");
    bool shown = show_notification(t->str, x ? x->str : std::string(), data.get_string("tag"));
    return std::string("{\"ok\":true,\"shown\":") + (shown ? "true" : "false") + "}";
  }
  if (op == "hide") { PostMessageW(g.hwnd, WM_CLOSE, 0, 0); return "{\"ok\":true}"; }
  if (op == "exit") { PostMessageW(g.hwnd, WM_EXITAPP, 0, 0); return "{\"ok\":true}"; }

  if (op == "openFolder") {   // without our lock while Windows opens the folder: that can run our own window messages
    std::string which = data.get_string("which"), dir;
    {
      std::lock_guard<std::mutex> lk(g.mu);
      dir = which == "ini" ? parent_dir(g.ini->find_ini_path())
          : which == "backups" ? g.ini->backup_dir()
          : which == "logs" ? parent_dir(g.log_path)
                            : g.data_dir;
    }
    if (which == "backups") make_dirs(dir);
    open_folder(dir);
    std::lock_guard<std::mutex> lk(g.mu);
    JsonWriter w;
    w.begin_object().kv("ok", true).key("host").raw(host_json_locked()).end_object();
    return w.str();
  }

  std::lock_guard<std::mutex> lk(g.mu);
  if (op == "setLogging") {
    g.settings.policy.logging_enabled = data.get_bool("enabled", g.settings.policy.logging_enabled);
    g.coord->forget_failure();
    g.game_running = process_running(kGameExe);  // the cached value can be 2 s old
    g.coord->tick(g.game_running);
    save_settings_locked();
    diag(std::string("Logging setting turned ") + (g.settings.policy.logging_enabled ? "on" : "off"));
  } else if (op == "setKeepLogs") {
    g.settings.policy.keep_logs = data.get_int("n", 3, -1, 100);
    g.coord->forget_failure();
    g.game_running = process_running(kGameExe);
    g.coord->tick(g.game_running);
    save_settings_locked();
    diag("Keep old game logs: " + std::to_string(g.settings.policy.keep_logs));
  } else if (op == "setMode") {
    g.settings.policy.only_while_app_runs = data.get_string("mode") == "onlyWhileAppRuns";
    save_settings_locked();
  } else if (op == "setOverlay") {
    g.settings.overlay_enabled = data.get_bool("enabled", g.settings.overlay_enabled);
    g.settings.overlay_corner = data.get_int("corner", g.settings.overlay_corner, 0, 3);
    g.settings.overlay_size = data.get_int("size", g.settings.overlay_size, 160, 480);
    // Kept and reported (host.overlay.opacity) for pages that still send it; the mini-map takes the page's own value.
    g.settings.overlay_opacity = data.get_int("opacity", g.settings.overlay_opacity, 30, 100);
    g_ov.toggled_off = false;
    g_ov.corner = -1;   // send the layout again
    save_settings_locked();
    refresh_keys_locked();
    PostMessageW(g.hwnd, WM_OVERLAY_UPDATE, 0, 0);
  } else if (op == "setOverlayMenus") {
    g.settings.overlay_hide_in_menus = data.get_bool("on", true);
    save_settings_locked();
    PostMessageW(g.hwnd, WM_OVERLAY_UPDATE, 0, 0);
  } else if (op == "setGameView") {   // keys go through setKey (the page sends setGameView's key only to apps without it)
    g.settings.game_opacity = data.get_int("opacity", g.settings.game_opacity, 50, 100);
    g.settings.game_scale = data.get_int("scale", g.settings.game_scale, 50, 200);
    save_settings_locked();
    refresh_keys_locked();
    PostMessageW(g.hwnd, WM_GAMEVIEW, kViewSettings, 0);
  } else if (op == "setKey") {   // {action, vk, mods}: vk 0 clears
    if (!data.get("vk")) return error_json("bad-request", "bad request");
    SetKeyResult kr = set_key(g.settings, data.get_string("action"), json_int(data, "vk", 0), json_int(data, "mods", 0));
    if (!kr.error.empty()) return key_error_json(kr);
    KeyAction a = KeyAction::GameView;
    key_action_from_name(data.get_string("action"), a);
    if (a == KeyAction::GameView) g_view.problem = 0;
    g_keys[static_cast<int>(a)].problem = 0;
    save_settings_locked();
    refresh_keys_locked();
    PostMessageW(g.hwnd, WM_GAMEVIEW, kViewSyncKey, 0);   // registered again for the new key
    JsonWriter w;
    w.begin_object().kv("ok", true).key("keys").raw(keys_json_locked()).key("host").raw(host_json_locked()).end_object();
    return w.str();
  } else if (op == "getKeys") {
    JsonWriter w;
    w.begin_object().kv("ok", true).key("keys").raw(keys_json_locked()).end_object();
    return w.str();
  } else if (op == "setCloseToTray") {
    g.settings.close_to_tray = data.get_bool("on", false);
    save_settings_locked();
  } else if (op == "setTopmost") {
    g.settings.always_on_top = data.get_bool("on", false);
    if (!g_view.open) set_topmost(g.settings.always_on_top);   // otherwise when the in-game view closes
    save_settings_locked();
  } else if (op == "listBackups") {
    JsonWriter w;
    w.begin_object().kv("ok", true).key("backups").begin_array();
    for (const auto& b : g.ini->list_backups(true)) {
      w.begin_object().kv("name", b.name).kv("size", static_cast<int64_t>(b.size)).kv("original", b.original).end_object();
    }
    w.end_array().end_object();
    return w.str();
  } else if (op == "restoreBackup") {
    g.game_running = process_running(kGameExe);
    if (g.game_running) return error_json("game-running", "Close the game first; it rewrites its settings file when it closes.");
    std::string err;
    if (!g.ini->restore(data.get_string("name"), g.settings.ini, err)) {
      diag("Engine.ini not restored: " + err);
      return error_json(ini_error_code(err), ini_error_text(err));
    }
    g.settings.policy.logging_enabled = false;  // the restored file is the user's choice
    save_settings_locked();
    diag("Engine.ini restored from " + data.get_string("name"));
  } else {
    return error_json("unknown-command", "unknown command");
  }
  JsonWriter w;
  w.begin_object().kv("ok", true).key("host").raw(host_json_locked()).end_object();
  return w.str();
}

// ---------------- offline page ----------------
const char* kOfflineHtml = R"HTML(<!DOCTYPE html><html><head><meta charset="utf-8"><title>Isle Companion</title>
<style>body{margin:0;height:100vh;display:flex;align-items:center;justify-content:center;background:#121511;color:#e6e4da;
font:15px/1.6 "Segoe UI",system-ui,sans-serif}.b{max-width:460px;background:#1e231d;border:1px solid #434b3a;border-radius:2px;padding:24px 28px}
h1{font-size:19px;margin:0 0 8px}p{color:#a3aa95;margin:0 0 16px}button{background:#e6e4da;color:#14170f;border:0;border-radius:2px;
padding:9px 16px;font-weight:600;cursor:pointer}</style></head><body><div class="b"><h1>Cannot reach theisle.app</h1>
<p>Isle Companion keeps following your position and tries again by itself.
Check your internet connection.</p><button onclick="window.isleRetry&&window.isleRetry()">Try again now</button></div></body></html>)HTML";

// The offline page is shown with NavigateToString, whose navigation may be reported as a data: address. data: is allowed
// only for that one navigation, right after it was asked for here; a page cannot navigate the window to data: itself
// (security audit 2026-12-12, finding 6).
ULONGLONG g_offline_nav_until = 0;   // UI thread only

void show_offline() {
  if (g.offline_page) return;
  g.offline_page = true;
  g.page_ready = false;
  diag("Site not reachable; showing the offline page");
  g_offline_nav_until = GetTickCount64() + 5000;
  g.wv->set_html(kOfflineHtml);
  SetTimer(g.hwnd, kRetryTimer, 20000, nullptr);
}

void load_site() {
  KillTimer(g.hwnd, kRetryTimer);
  g_offline_nav_until = 0;
  g.offline_page = false;
  g.page_ready = false;
  g.wv->navigate(kAppUrl + "?helper=" + kVersion);
}

// ---------------- WebView2 event handlers ----------------
template <typename I, const IID& IID_I>
struct Handler : I {
  ULONG refs = 1;
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_I)) {
      *ppv = static_cast<I*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
  ULONG STDMETHODCALLTYPE Release() override {
    ULONG r = --refs;
    if (!r) delete this;
    return r;
  }
  virtual ~Handler() = default;
};

bool is_web_url(const std::string& u) { return starts_with(u, "https://") || starts_with(u, "http://"); }
// Opens a link in the player's normal browser: only http(s), only after a click or key press in the page, and at most 3
// in 10 seconds (security audit 2026-12-12, finding 3: a script alone could open any number of browser tabs).
void open_external(const std::string& u, bool user) {
  if (!is_web_url(u)) return;
  if (!user) { diag("Not opened in the browser: the page asked without a click"); return; }
  static std::deque<ULONGLONG> opened;   // UI thread only
  ULONGLONG now = GetTickCount64();
  while (!opened.empty() && now - opened.front() >= 10000) opened.pop_front();
  if (opened.size() >= 3) { diag("Not opened in the browser: more than 3 links in 10 s"); return; }
  opened.push_back(now);
  ShellExecuteW(g.hwnd, L"open", W(u).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

struct NavStarting : Handler<ICoreWebView2NavigationStartingEventHandler, IID_ICoreWebView2NavigationStartingEventHandler> {
  bool main;   // the main window (it shows the offline page); false for the mini-map
  explicit NavStarting(bool main_window) : main(main_window) {}
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* a) override {
    LPWSTR uri = nullptr;
    a->get_Uri(&uri);
    std::string u = U(uri);
    if (uri) CoTaskMemFree(uri);
    // Only our site may load inside the window (and the offline page, right after the app asked for it); any other link
    // opens in the normal browser, if the player clicked it.
    if (starts_with(u, kOrigin) || u == "about:blank") return S_OK;
    if (main && starts_with(u, "data:") && GetTickCount64() < g_offline_nav_until) {
      g_offline_nav_until = 0;
      return S_OK;
    }
    a->put_Cancel(TRUE);
    BOOL user = FALSE;
    a->get_IsUserInitiated(&user);
    open_external(u, user != FALSE);
    return S_OK;
  }
};
struct NewWindow : Handler<ICoreWebView2NewWindowRequestedEventHandler, IID_ICoreWebView2NewWindowRequestedEventHandler> {
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* a) override {
    LPWSTR uri = nullptr;
    a->get_Uri(&uri);
    std::string u = U(uri);
    if (uri) CoTaskMemFree(uri);
    a->put_Handled(TRUE);
    BOOL user = FALSE;
    a->get_IsUserInitiated(&user);
    open_external(u, user != FALSE);
    return S_OK;
  }
};
// Permissions: our site may use the microphone in the main window (voice chat); nothing else, and no other site. The
// clipboard is not read by any page of ours, so reading it is refused (security audit 2026-12-12, finding 3); writing
// (Copy buttons) needs no permission. The mini-map has the same handler without the microphone.
struct Permission : Handler<ICoreWebView2PermissionRequestedEventHandler, IID_ICoreWebView2PermissionRequestedEventHandler> {
  bool mic;
  explicit Permission(bool microphone) : mic(microphone) {}
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2PermissionRequestedEventArgs* a) override {
    LPWSTR uri = nullptr;
    a->get_Uri(&uri);
    std::string u = U(uri);
    if (uri) CoTaskMemFree(uri);
    COREWEBVIEW2_PERMISSION_KIND kind = COREWEBVIEW2_PERMISSION_KIND_UNKNOWN_PERMISSION;
    a->get_PermissionKind(&kind);
    bool allow = mic && starts_with(u, kOrigin) && kind == COREWEBVIEW2_PERMISSION_KIND_MICROPHONE;
    a->put_State(allow ? COREWEBVIEW2_PERMISSION_STATE_ALLOW : COREWEBVIEW2_PERMISSION_STATE_DENY);
    if (kind == COREWEBVIEW2_PERMISSION_KIND_MICROPHONE) diag(std::string("Microphone ") + (allow ? "allowed" : "denied") + " for " + u);
    return S_OK;
  }
};

// A new document is really loading: until it says hello, nothing is sent to it.
struct ContentLoading : Handler<ICoreWebView2ContentLoadingEventHandler, IID_ICoreWebView2ContentLoadingEventHandler> {
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2ContentLoadingEventArgs*) override {
    g.page_ready = false;
    g.background_updates = false;  // the new page asks again if it needs them
    if (g_view.page_zoom.exchange(false)) PostMessageW(g.hwnd, WM_GAMEVIEW, kViewZoom, 0);   // and says again how it sizes itself
    return S_OK;
  }
};
struct NavCompleted : Handler<ICoreWebView2NavigationCompletedEventHandler, IID_ICoreWebView2NavigationCompletedEventHandler> {
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs* a) override {
    BOOL ok = FALSE;
    a->get_IsSuccess(&ok);
    if (ok) return S_OK;
    COREWEBVIEW2_WEB_ERROR_STATUS st = COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;
    a->get_WebErrorStatus(&st);
    if (st == COREWEBVIEW2_WEB_ERROR_STATUS_OPERATION_CANCELED) {
      // Our guard cancelled it, or a newer navigation replaced it. If that leaves the window without our page (for
      // example a Wi-Fi login page redirecting the site), show the offline page so the retry keeps going.
      std::string src = current_source();
      if (!starts_with(src, kOrigin) && !g.offline_page) show_offline();
      return S_OK;
    }
    diag("Navigation failed, web error status " + std::to_string(static_cast<int>(st)));
    show_offline();
    return S_OK;
  }
};

// If the window's browser dies (it can after an update restart, while the old copy's browser is still shutting
// down), the window would stay black. Reload the page when only the page died; restart the helper once when the
// browser itself is gone (owner 2026-12-11: "showing a black screen").
bool g_recovered_start = false;
void restart_self(const wchar_t* why) {
  if (g_recovered_start || g.quitting) { diag("Not restarting again (already recovered once)"); return; }
  std::wstring me = exe_path(), cmd = L"\"" + me + L"\" " + why + L" " + std::to_wstring(GetCurrentProcessId());
  STARTUPINFOW si{sizeof si};
  PROCESS_INFORMATION pi{};
  if (CreateProcessW(me.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    diag("Restarting to recover the window");
    PostMessageW(g.hwnd, WM_APP + 13, 0, 0);   // exit like an update: keep the log lines, no questions
  }
}

struct ProcessFailed : Handler<ICoreWebView2ProcessFailedEventHandler, IID_ICoreWebView2ProcessFailedEventHandler> {
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs* a) override {
    COREWEBVIEW2_PROCESS_FAILED_KIND kind = COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED;
    if (a) a->get_ProcessFailedKind(&kind);
    diag("Window browser failed, kind " + std::to_string(static_cast<int>(kind)));
    if (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED) { restart_self(L"--recovered"); return S_OK; }
    // Only the page's own process matters; graphics, audio and other helper processes are restarted by WebView2 itself,
    // and reloading for them would interrupt the player. A page that hangs is reported again and again: give it a while.
    static int hung = 0;
    static ULONGLONG hung_at = 0;
    bool reload = kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED;
    if (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_UNRESPONSIVE) {
      ULONGLONG now = GetTickCount64();
      hung = now - hung_at < 60000 ? hung + 1 : 1;
      hung_at = now;
      if (hung >= 3) { reload = true; hung = 0; }
    }
    if (reload && g.wv) g.wv->dispatch([] { if (g.wv && !g.quitting) g.wv->navigate(kAppUrl); });
    return S_OK;
  }
};

void hook_webview() {
  auto ctl = g.wv->browser_controller();
  if (!ctl.ok()) return;
  auto* controller = static_cast<ICoreWebView2Controller*>(ctl.value());
  if (FAILED(controller->get_CoreWebView2(&g.core)) || !g.core) return;
  EventRegistrationToken t;
  g.core->add_NavigationStarting(new NavStarting(true), &t);
  g.core->add_NewWindowRequested(new NewWindow(), &t);
  g.core->add_NavigationCompleted(new NavCompleted(), &t);
  g.core->add_ContentLoading(new ContentLoading(), &t);
  g.core->add_PermissionRequested(new Permission(true), &t);
  g.core->add_ProcessFailed(new ProcessFailed(), &t);
  ICoreWebView2Settings* s = nullptr;
  if (SUCCEEDED(g.core->get_Settings(&s)) && s) {
    s->put_AreDevToolsEnabled(FALSE);
    s->put_IsStatusBarEnabled(FALSE);
    s->put_AreHostObjectsAllowed(FALSE);
    s->Release();
  }
}

// ---------------- mini-map overlay window ----------------
// A small always-on-top window over the game that never takes focus, showing theisle.app/app/minimap.html.
// Shows over borderless-windowed or windowed play (not exclusive fullscreen); it draws nothing inside the game.
struct OvContentLoading : Handler<ICoreWebView2ContentLoadingEventHandler, IID_ICoreWebView2ContentLoadingEventHandler> {
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2ContentLoadingEventArgs*) override {
    g_ov.ready = false;
    return S_OK;
  }
};
struct OvNavCompleted : Handler<ICoreWebView2NavigationCompletedEventHandler, IID_ICoreWebView2NavigationCompletedEventHandler> {
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs* a) override {
    BOOL ok = FALSE;
    a->get_IsSuccess(&ok);
    g_ov.failed = !ok;  // retried at the next update
    g_ov.problem = ok ? 0 : 3;
    if (!ok) diag("Mini-map page did not load");
    return S_OK;
  }
};

LRESULT CALLBACK OverlayProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_SIZE:
      if (g_ov.wv) {
        auto widget = g_ov.wv->widget();
        if (widget.ok()) {
          RECT r;
          GetClientRect(hwnd, &r);
          MoveWindow(static_cast<HWND>(widget.value()), 0, 0, r.right, r.bottom, TRUE);
        }
      }
      return 0;
    case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;  // clicking it never takes focus from the game
    case WM_CLOSE:
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

std::string source_of(ICoreWebView2* c) {
  if (!c) return {};
  LPWSTR src = nullptr;
  std::string s;
  if (SUCCEEDED(c->get_Source(&src)) && src) s = U(src);
  if (src) CoTaskMemFree(src);
  return s;
}

std::string overlay_layout_json() {
  JsonWriter w;
  // The size the map really has (it follows the game's height and shrinks to fit a small game window); the setting until
  // it has been placed. The see-through level is the page's own (no longer sent here).
  w.begin_object().kv("t", "layout").kv("corner", g.settings.overlay_corner).kv("size", g_ov.size > 0 ? g_ov.size : g.settings.overlay_size)
      .kv("side", kOverlaySide).kv("tag", kOverlayTag).end_object();
  return w.str();
}

void shape_overlay(const JsonValue& rects) {
  if (!g_ov.hwnd) return;
  RECT wr;
  GetWindowRect(g_ov.hwnd, &wr);
  int W = wr.right - wr.left, H = wr.bottom - wr.top;
  HRGN all = CreateRectRgn(0, 0, 0, 0);
  for (size_t i = 0; i < rects.arr.size() && i < 16; i++) {
    const auto& r = rects.arr[i];
    if (r.type != JsonValue::Type::Array || r.arr.size() < 5) continue;
    auto px = [&](size_t k) { return MulDiv(clamp_to_int(r.arr[k].num, -20000, 20000, 0), g_ov.dpi, 96); };
    int x = std::clamp(px(0), 0, W), y = std::clamp(px(1), 0, H);
    int x2 = std::clamp(px(0) + px(2), 0, W), y2 = std::clamp(px(1) + px(3), 0, H), rad = std::clamp(px(4), 0, 64) * 2;
    if (x2 <= x || y2 <= y) continue;
    HRGN one = CreateRoundRectRgn(x, y, x2 + 1, y2 + 1, rad, rad);
    CombineRgn(all, all, one, RGN_OR);
    DeleteObject(one);
  }
  SetWindowRgn(g_ov.hwnd, all, TRUE);   // the window owns the region from here
}

bool create_overlay() {
  // Starting the web view runs window messages until it is ready, and one of those may ask for the mini-map again.
  static bool creating = false;
  if (creating) return false;
  struct Busy { Busy() { creating = true; } ~Busy() { creating = false; } } busy;
  WNDCLASSEXW wc{sizeof wc};
  wc.hInstance = g.hinst;
  wc.lpszClassName = L"IsleCompanionOverlay";
  wc.lpfnWndProc = OverlayProc;
  wc.hCursor = nullptr;   // no pointer of its own over the game (the page has cursor: none too; owner 2026-12-12: flicker)
  wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));   // black = see-through below
  RegisterClassExW(&wc);
  g_ov.hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName,
                              L"Isle Companion mini-map", WS_POPUP, 0, 0, 260, 260, nullptr, nullptr, g.hinst, nullptr);
  if (!g_ov.hwnd) { g_ov.problem = 1; diag("Mini-map window could not be made: " + std::to_string(GetLastError())); return false; }
  sync_capture();   // Streamer mode: hidden from capture from its first frame, if chosen
  // Per-pixel see-through: the desktop compositor honours the window's alpha (blur-behind with an empty region), and
  // the web view paints a transparent background, so the page decides what is solid (owner: the map picture
  // see-through, the trail, arrow and names solid).
  DWM_BLURBEHIND bb{};
  bb.dwFlags = DWM_BB_ENABLE | DWM_BB_BLURREGION;
  bb.fEnable = TRUE;
  bb.hRgnBlur = CreateRectRgn(0, 0, -1, -1);
  if (auto blur = SYS_FN(L"dwmapi.dll", DwmEnableBlurBehindWindow)) blur(g_ov.hwnd, &bb);
  DeleteObject(bb.hRgnBlur);
  SetEnvironmentVariableW(L"WEBVIEW2_DEFAULT_BACKGROUND_COLOR", L"00000000");
  try {
    g_ov.wv = std::make_unique<webview::webview>(false, &g_ov.hwnd);
  } catch (const std::exception& e) {
    SetEnvironmentVariableW(L"WEBVIEW2_DEFAULT_BACKGROUND_COLOR", nullptr);
    diag(std::string("Mini-map web view failed: ") + e.what());
    g_ov.problem = 2;
    DestroyWindow(g_ov.hwnd);
    g_ov.hwnd = nullptr;
    return false;
  }
  SetEnvironmentVariableW(L"WEBVIEW2_DEFAULT_BACKGROUND_COLOR", nullptr);
  auto ctl = g_ov.wv->browser_controller();
  if (ctl.ok()) {
    ICoreWebView2Controller2* c2 = nullptr;
    if (SUCCEEDED(static_cast<ICoreWebView2Controller*>(ctl.value())->QueryInterface(IID_ICoreWebView2Controller2, reinterpret_cast<void**>(&c2))) && c2) {
      COREWEBVIEW2_COLOR clear{0, 0, 0, 0};
      c2->put_DefaultBackgroundColor(clear);
      c2->Release();
    }
  }
  if (ctl.ok() && SUCCEEDED(static_cast<ICoreWebView2Controller*>(ctl.value())->get_CoreWebView2(&g_ov.core)) && g_ov.core) {
    EventRegistrationToken t;
    g_ov.core->add_NavigationStarting(new NavStarting(false), &t);   // only our site loads here too
    g_ov.core->add_NewWindowRequested(new NewWindow(), &t);
    g_ov.core->add_PermissionRequested(new Permission(false), &t);   // no clipboard, no microphone
    g_ov.core->add_ContentLoading(new OvContentLoading(), &t);
    g_ov.core->add_NavigationCompleted(new OvNavCompleted(), &t);
    ICoreWebView2Settings* st = nullptr;
    if (SUCCEEDED(g_ov.core->get_Settings(&st)) && st) {
      st->put_AreDevToolsEnabled(FALSE);
      st->put_IsStatusBarEnabled(FALSE);
      st->put_AreHostObjectsAllowed(FALSE);
      st->put_AreDefaultContextMenusEnabled(FALSE);
      st->Release();
    }
  }
  g_ov.wv->bind("isleHello", [](const std::string&) -> std::string {
    if (!starts_with(source_of(g_ov.core), kOrigin)) return error_json("not-allowed", "not allowed");
    g_ov.ready = true;
    std::lock_guard<std::mutex> lk(g.mu);
    return snapshot_json_locked();
  });
  g_ov.wv->bind("isleOverlayLayout", [](const std::string&) -> std::string {
    if (!starts_with(source_of(g_ov.core), kOrigin)) return error_json("not-allowed", "not allowed");
    return overlay_layout_json();
  });
  // The page reports the rectangles it shows ([x, y, w, h, radius] in CSS pixels); the window is cut to them.
  g_ov.wv->bind("isleShape", [](const std::string& req) -> std::string {
    if (!starts_with(source_of(g_ov.core), kOrigin)) return error_json("not-allowed", "not allowed");
    JsonValue args;
    if (!json_parse(req, args) || args.arr.empty() || args.arr[0].type != JsonValue::Type::Array) return error_json("bad-request", "bad");
    shape_overlay(args.arr[0]);
    return "{\"ok\":true}";
  });
  g_ov.wv->navigate(kOrigin + "app/minimap.html?helper=" + kVersion);
  diag("Mini-map created");
  return true;
}

// The game's window: the visible top-level window of the game's process (found by name in the process list). Found again
// at most every 2 s, or when it is gone: the mini-map follows the window up to 30 times a second while it moves.
struct FindGame {
  DWORD pid;
  HWND best;
  long area;
};
struct GameWindow {
  HWND hwnd{};
  DWORD pid = 0;
  ULONGLONG at = 0;
};
GameWindow g_game;   // UI thread only
DWORD find_game_pid() {
  DWORD pid = 0;
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap != INVALID_HANDLE_VALUE) {
    PROCESSENTRY32W pe{sizeof pe};
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe))
      if (_wcsicmp(pe.szExeFile, W(kGameExe).c_str()) == 0) { pid = pe.th32ProcessID; break; }
    CloseHandle(snap);
  }
  return pid;
}
HWND game_window() {
  ULONGLONG now = GetTickCount64();
  if (g_game.at && now - g_game.at < 2000 && (!g_game.hwnd || IsWindow(g_game.hwnd))) return g_game.hwnd;
  g_game = {};
  g_game.at = now;
  g_game.pid = find_game_pid();
  if (!g_game.pid) return nullptr;
  FindGame f{g_game.pid, nullptr, 0};
  EnumWindows([](HWND h, LPARAM lp) -> BOOL {
    auto* f = reinterpret_cast<FindGame*>(lp);
    DWORD wpid = 0;
    GetWindowThreadProcessId(h, &wpid);
    RECT r;
    if (wpid == f->pid && IsWindowVisible(h) && GetWindowRect(h, &r)) {
      long a = (r.right - r.left) * (r.bottom - r.top);
      if (a > f->area) { f->area = a; f->best = h; }
    }
    return TRUE;
  }, reinterpret_cast<LPARAM>(&f));
  g_game.hwnd = f.best;
  return f.best;
}

Rect to_rect(const RECT& r) { return {r.left, r.top, r.right, r.bottom}; }
RECT to_win(const Rect& r) { return {r.left, r.top, r.right, r.bottom}; }
// The game's drawing area in screen pixels, or false (minimized, no window).
bool game_client(HWND game, Rect& out) {
  RECT cr{};
  if (!game || IsIconic(game) || !GetClientRect(game, &cr)) return false;
  POINT p{0, 0};
  ClientToScreen(game, &p);
  OffsetRect(&cr, p.x, p.y);
  out = to_rect(cr);
  return !out.empty();
}

// ---- following the game's window (review #7) ----
// Out of context like the foreground hook: Windows tells us, nothing is loaded into the game. Only the game's own
// top-level windows count; the follow-up is limited to about 30 a second, and the last move of a series is always followed.
HWINEVENTHOOK g_move_hook{}, g_min_hook{};
DWORD g_hooked_pid = 0;
ULONGLONG g_last_follow = 0;
void CALLBACK game_window_changed(HWINEVENTHOOK, DWORD ev, HWND h, LONG obj, LONG child, DWORD, DWORD) {
  if (obj != OBJID_WINDOW || child != CHILDID_SELF || !h || g.quitting || GetAncestor(h, GA_ROOT) != h) return;
  ULONGLONG now = GetTickCount64();
  if (ev != EVENT_OBJECT_LOCATIONCHANGE || now - g_last_follow >= 33) {
    g_last_follow = now;
    PostMessageW(g.hwnd, WM_OVERLAY_UPDATE, 0, 0);
  } else {
    SetTimer(g.hwnd, kFollowTimer, 40, nullptr);
  }
}
// Hooks the game's process (pid 0: none). A restarted game has a new process id and is hooked again.
void watch_game(DWORD pid) {
  if (pid == g_hooked_pid) return;
  if (g_move_hook) UnhookWinEvent(g_move_hook);
  if (g_min_hook) UnhookWinEvent(g_min_hook);
  g_move_hook = g_min_hook = nullptr;
  g_hooked_pid = pid;
  if (!pid) return;
  g_move_hook = SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, nullptr, game_window_changed, pid, 0,
                                WINEVENT_OUTOFCONTEXT);
  g_min_hook = SetWinEventHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND, nullptr, game_window_changed, pid, 0,
                               WINEVENT_OUTOFCONTEXT);
  if (!g_move_hook || !g_min_hook) diag("Following the game's window: hook failed, error " + std::to_string(GetLastError()));
}

// Exclusive fullscreen (review #4): a window over it is not seen, and taking the focus (the in-game view) minimizes the
// game. Known from the game's own settings file (FullscreenMode=0), or from Windows while the game is in front.
bool game_exclusive(bool game_front) {
  int mode;
  bool running;
  {
    std::lock_guard<std::mutex> lk(g.mu);
    mode = g.fullscreen_mode;
    running = g.game_running;
  }
  static bool d3d = false;   // what Windows said the last time the game was in front
  if (!running) {
    d3d = false;
  } else if (game_front) {
    QUERY_USER_NOTIFICATION_STATE q{};
    d3d = SUCCEEDED(SHQueryUserNotificationState(&q)) && q == QUNS_RUNNING_D3D_FULL_SCREEN;
  }
  bool ex = running && (mode == kExclusiveFullscreen || d3d);
  if (ex != g_exclusive.exchange(ex))
    diag(ex ? std::string("The game is in exclusive fullscreen (") + (d3d ? "Windows says so" : "its settings say so") +
                  "); no mini-map or in-game view"
            : "The game is no longer in exclusive fullscreen");
  return ex;
}

// Another program's window in front of the mini-map (review #1): the game, our own windows and the desktop do not count.
// A window on another part of the screen (Discord on a second monitor) leaves the mini-map where it is.
bool covered_by_front(HWND f, bool game_front, const OverlayBox& b) {
  if (!f || game_front || f == g.hwnd || f == g_ov.hwnd || GetAncestor(f, GA_ROOTOWNER) == g.hwnd) return false;
  DWORD pid = 0;
  GetWindowThreadProcessId(f, &pid);
  if (pid == GetCurrentProcessId() || f == GetShellWindow()) return false;
  wchar_t cls[16] = {};
  if (GetClassNameW(f, cls, 16) && (wcscmp(cls, L"WorkerW") == 0 || wcscmp(cls, L"Progman") == 0)) return false;
  RECT fr, x, ov{b.x, b.y, b.x + b.w, b.y + b.h};
  // The visible frame: GetWindowRect includes invisible borders that reach a few pixels onto the next monitor.
  auto frame = SYS_FN(L"dwmapi.dll", DwmGetWindowAttribute);
  if ((!frame || FAILED(frame(f, DWMWA_EXTENDED_FRAME_BOUNDS, &fr, sizeof fr))) && !GetWindowRect(f, &fr)) return false;
  return IntersectRect(&x, &fr, &ov) != 0;
}

UINT monitor_dpi(HMONITOR mon) {
  using GetDpiForMonitor_t = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
  static GetDpiForMonitor_t fn = [] {
    HMODULE shcore = LoadLibraryExW(L"shcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return shcore ? reinterpret_cast<GetDpiForMonitor_t>(GetProcAddress(shcore, "GetDpiForMonitor")) : nullptr;
  }();
  UINT dpi = 96, dy = 96;
  if (fn) fn(mon, 0, &dpi, &dy);
  return dpi ? dpi : 96;
}

// Whether a menu or the chat is open, from the pointer while the game is in front (menu_open_now; UI thread only).
MenuSense g_menu;
long long g_menu_session = -1;
bool g_menu_last = false;
bool menu_now(bool game_front) {
  bool log_menu;
  long long session;
  {
    std::lock_guard<std::mutex> lk(g.mu);
    log_menu = g.session.menu_open;
    session = g.session.session_number;
  }
  if (session != g_menu_session) { g_menu = {}; g_menu_session = session; }   // a new game session: learn again
  CURSORINFO ci{sizeof ci};
  bool shown = GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING) && ci.hCursor;
  // Over the mini-map itself the pointer is ours, not the game's: there the log decides, or the mini-map hiding and
  // coming back under the pointer flickers (owner 2026-12-12).
  if (g_ov.hwnd && IsWindowVisible(g_ov.hwnd)) {
    HWND under = WindowFromPoint(ci.ptScreenPos);
    if (under && GetAncestor(under, GA_ROOT) == g_ov.hwnd) shown = log_menu;
  }
  bool open = menu_open_now(g_menu, log_menu, shown, game_front, GetTickCount64() / 1000.0);
  static bool noted = false;
  if (g_menu.distrusted != noted) {
    noted = g_menu.distrusted;
    if (noted) diag("The pointer and the game's log disagreed about menus; the log alone decides for this game session");
  }
  return open;
}
bool game_window_front(HWND front) {
  DWORD front_pid = 0;
  if (front) GetWindowThreadProcessId(front, &front_pid);
  return g_game.pid && front_pid == g_game.pid;
}

void update_overlay() {
  bool preview = static_cast<long long>(GetTickCount64()) < g_ov.preview_until.load();
  // The game's window first: a minimized game hides the mini-map, and its process is the one whose window is followed.
  if (!g.game_running) g_game = {};
  HWND game = g.game_running ? game_window() : nullptr;
  watch_game(g.game_running ? g_game.pid : 0);
  HWND front = GetForegroundWindow();
  bool game_front = game_window_front(front);
  // Shown only while the player is on a game server (owner 2026-12-11: not in the main menu or after leaving).
  bool on_server, hide_in_menus, in_play;
  {
    std::lock_guard<std::mutex> lk(g.mu);
    on_server = g.session.connected && !g.other_build && !g.session.legacy();
    hide_in_menus = g.settings.overlay_hide_in_menus;
    in_play = g.session.in_play();   // not while loading or choosing a dinosaur (also after a death)
  }
  g_menu_last = menu_now(game_front);
  bool in_menu = hide_in_menus && g_menu_last;
  // Checked 30 times a second while it matters: on a server with the mini-map on and hiding in menus.
  bool watch = g.game_running && on_server && hide_in_menus && g.settings.overlay_enabled && !g.quitting;
  if (watch != g_ov.menu_timer) { g_ov.menu_timer = watch; if (watch) SetTimer(g.hwnd, kMenuTimer, 33, nullptr); else KillTimer(g.hwnd, kMenuTimer); }

  OverlayInputs in;
  in.quitting = g.quitting;
  in.preview = preview;
  in.enabled = g.settings.overlay_enabled;
  in.game_running = g.game_running;
  in.on_server = on_server;
  in.in_play = in_play;
  in.in_menu = in_menu;
  in.view_open = g_view.open;
  in.toggled_off = g_ov.toggled_off;
  in.game_minimized = game && IsIconic(game);
  in.exclusive = game_exclusive(game_front);

  // Where it goes: the corner of what the game draws (cut to its monitor), not of the screen: in windowed mode the game can
  // be smaller than the screen (owner 2026-12-12: "not in the correct spot"). Without a game window, the monitor's work
  // area, so a bottom corner stays clear of the taskbar.
  Rect client;
  bool has_client = game_client(game, client);
  HMONITOR mon = has_client ? MonitorFromWindow(game, MONITOR_DEFAULTTOPRIMARY) : MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(mon, &mi);
  UINT dpi = monitor_dpi(mon);
  int c = g.settings.overlay_corner;
  Rect area = game_area(has_client ? &client : nullptr, to_rect(mi.rcMonitor), to_rect(mi.rcWork), 1, 1);
  int view_h = has_client ? client.height() : mi.rcMonitor.bottom - mi.rcMonitor.top;
  OverlayBox b = overlay_box(c, g.settings.overlay_size, static_cast<int>(dpi), area, view_h);
  in.covered = !preview && covered_by_front(front, game_front, b);

  bool want = overlay_should_show(in);
  if (want && !g_ov.wv && !create_overlay()) want = false;
  if (!g_ov.hwnd) return;
  if (!want) {
    if (g_ov.shown) {
      diag(in.covered ? "Mini-map hidden: another window is in front of it" : in.game_minimized ? "Mini-map hidden: the game is minimized"
           : !in.in_play && in.on_server ? "Mini-map hidden: not in play (loading or choosing a dinosaur)" : "Mini-map hidden");
      ShowWindow(g_ov.hwnd, SW_HIDE);
      auto ctl = g_ov.wv->browser_controller();
      if (ctl.ok()) static_cast<ICoreWebView2Controller*>(ctl.value())->put_IsVisible(FALSE);
      g_ov.shown = false;
    }
    return;
  }
  if (g_ov.failed.exchange(false)) g_ov.wv->navigate(kOrigin + "app/minimap.html?helper=" + kVersion);
  bool layout_changed = g_ov.corner != c || g_ov.size != b.map_css || g_ov.dpi != static_cast<int>(dpi);
  g_ov.corner = c;
  g_ov.size = b.map_css;
  g_ov.dpi = static_cast<int>(dpi);
  if (layout_changed) {   // until the page reports its shapes, show just the map
    int mx = (c & 1) ? b.w - b.map_px : 0, my = (c & 2) ? b.h - b.map_px : 0;
    SetWindowRgn(g_ov.hwnd, CreateRoundRectRgn(mx, my, mx + b.map_px + 1, my + b.map_px + 1, MulDiv(24, dpi, 96), MulDiv(24, dpi, 96)), TRUE);
  }
  SetWindowPos(g_ov.hwnd, HWND_TOPMOST, b.x, b.y, b.w, b.h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  // Marked shown first: messages to a hidden mini-map are dropped, and a layout changed while it was hidden must reach
  // it now, or the window is cut for the new corner while the page still draws the old one.
  bool appearing = !g_ov.shown.exchange(true);
  if (layout_changed || appearing) post_to_overlay({overlay_layout_json()});
  auto ctl = g_ov.wv->browser_controller();
  if (ctl.ok()) static_cast<ICoreWebView2Controller*>(ctl.value())->put_IsVisible(TRUE);
  if (appearing) { g_ov.want_snapshot = true; diag("Mini-map shown"); }
}

// ---------------- window and tray ----------------
void tray_add() {
  g.nid = {};
  g.nid.cbSize = sizeof g.nid;
  g.nid.hWnd = g.hwnd;
  g.nid.uID = 1;
  g.nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
  g.nid.uCallbackMessage = WM_TRAY;
  g.nid.hIcon = static_cast<HICON>(LoadImageW(g.hinst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                                              GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
  wcscpy_s(g.nid.szTip, L"Isle Companion");
  Shell_NotifyIconW(NIM_ADD, &g.nid);
}
void tray_hint() {
  g_notify_tag.clear();   // this balloon is the app's own: a click on it tells the page nothing
  g.nid.uFlags = NIF_INFO;
  wcscpy_s(g.nid.szInfoTitle, L"Isle Companion is still running");
  wcscpy_s(g.nid.szInfo, L"It keeps following your position. Right-click this icon to exit.");
  g.nid.dwInfoFlags = NIIF_INFO;
  Shell_NotifyIconW(NIM_MODIFY, &g.nid);
  g.nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
}

// ---- Windows notifications for the page (moderators: a new help desk message or report) ----
// A balloon from the tray icon, only while the window cannot be seen: hidden in the tray, minimised, or behind another
// window (the game). Nothing while it is in front (the page shows its own mark and plays its own sound, so the balloon
// is silent). Only our site's page can ask (handle_command); the text is the page's, cut to 60 and 140 characters; at most
// one every 10 s for each tag. The app cannot tell whether the account is a moderator's: the page that asks is only served
// to moderators by our server, and the worst another page of our site could do is show a line of its own text.
// At most `max` UTF-16 units (the tray's own limits are 63 and 255), never half a character; a cut text ends in "…".
std::wstring clip_text(const std::string& s, size_t max) {
  std::wstring w = W(s), r;
  for (wchar_t c : w) r += c < 0x20 ? L' ' : c;   // no line breaks or other control characters
  if (r.size() <= max) return r;
  size_t n = max - 1;                                   // room for the "…"
  if (n > 0 && r[n - 1] >= 0xD800 && r[n - 1] <= 0xDBFF) n--;   // not between the two halves of a character
  return r.substr(0, n) + L'\u2026';
}
bool show_notification(const std::string& title, const std::string& text, const std::string& tag_in) {
  std::string tag;
  for (char c : tag_in.substr(0, 32))
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-') tag += c;
  if (tag.empty()) tag = "default";
  std::wstring t = clip_text(title, 60), x = clip_text(text, 140);
  if (t.empty() && x.empty()) return false;
  if (g.quitting || !g.hwnd) return false;
  bool in_front = IsWindowVisible(g.hwnd) && !IsIconic(g.hwnd) && GetForegroundWindow() == g.hwnd;
  if (in_front) return false;
  static std::vector<std::pair<std::string, ULONGLONG>> last;   // UI thread only (bound functions run there)
  ULONGLONG now = GetTickCount64();
  auto seen = std::find_if(last.begin(), last.end(), [&](const auto& e) { return e.first == tag; });
  if (seen != last.end() && now - seen->second < 10000) return false;
  if (seen != last.end()) seen->second = now;
  else {
    if (last.size() >= 16) last.erase(last.begin());
    last.emplace_back(tag, now);
  }
  NOTIFYICONDATAW n = g.nid;
  n.uFlags = NIF_INFO;
  wcsncpy_s(n.szInfoTitle, t.c_str(), _TRUNCATE);
  wcsncpy_s(n.szInfo, x.empty() ? L" " : x.c_str(), _TRUNCATE);
  n.dwInfoFlags = NIIF_USER | NIIF_NOSOUND;   // the app's own icon; the page plays its own sound
  n.hBalloonIcon = g.nid.hIcon;
  if (!Shell_NotifyIconW(NIM_MODIFY, &n)) { diag("Notification not shown: the tray refused it"); return false; }
  g_notify_tag = tag;
  if (IsIconic(g.hwnd)) {   // and the taskbar button flashes until the window is opened
    FLASHWINFO f{sizeof f, g.hwnd, FLASHW_TRAY | FLASHW_TIMERNOFG, 3, 0};
    FlashWindowEx(&f);
  }
  return true;
}

ICoreWebView2Controller* controller() {
  if (!g.wv) return nullptr;
  auto c = g.wv->browser_controller();
  return c.ok() ? static_cast<ICoreWebView2Controller*>(c.value()) : nullptr;
}

// Tells WebView2 whether the page can be seen, so a hidden or minimized window stops drawing (the page sees
// document.hidden and its animation frames stop).
void update_visibility() {
  bool vis = g.hwnd && IsWindowVisible(g.hwnd) && !IsIconic(g.hwnd);
  bool was = g.visible.exchange(vis);
  if (auto* c = controller()) c->put_IsVisible(vis ? TRUE : FALSE);
  if (vis && !was) g.want_snapshot = true;  // catch up on what happened while hidden
}

// ---------------- the app over the game ----------------
std::wstring process_file(DWORD pid) {
  std::wstring name;
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE) return name;
  PROCESSENTRY32W pe{sizeof pe};
  for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe))
    if (pe.th32ProcessID == pid) { name = pe.szExeFile; break; }
  CloseHandle(snap);
  return name;
}

bool game_in_front() {
  HWND f = GetForegroundWindow();
  if (!f) return false;
  DWORD pid = 0;
  GetWindowThreadProcessId(f, &pid);
  // The game's process id is remembered, and forgotten once the game is not running (Windows reuses ids; review #11).
  unsigned cached = g_view.game_pid;
  bool game = front_is_game(pid, GetCurrentProcessId(), g.game_running, cached,
                            [](unsigned p) { return U(process_file(p).c_str()); }, kGameExe);
  g_view.game_pid = cached;
  return game;
}

// Registers one key with Windows: with the modifiers asked for, or, without any, alone and with Shift, Ctrl and both
// (players hold those while moving). False if another program has it.
bool register_key(int id, KeyBinding b) {
  if (b.mods) return RegisterHotKey(g.hwnd, id, static_cast<UINT>(b.mods) | MOD_NOREPEAT, b.vk) != 0;
  if (!RegisterHotKey(g.hwnd, id, MOD_NOREPEAT, b.vk)) return false;
  const UINT mods[] = {0, MOD_SHIFT, MOD_CONTROL, MOD_SHIFT | MOD_CONTROL};
  for (int i = 1; i < 4; i++) RegisterHotKey(g.hwnd, id + i, mods[i] | MOD_NOREPEAT, b.vk);
  return true;
}
void unregister_key(int id) { for (int i = 0; i < 4; i++) UnregisterHotKey(g.hwnd, id + i); }

// The keys belong to us only while the game is in front: everywhere else they keep their normal meaning. A key that types
// something is also left alone while the chat or a menu is open. Registered with Windows (nothing is read or sent).
// Mouse buttons cannot be registered: the polling thread reads those.
void sync_keys() {
  KeyBinding keys[kKeyActionCount];
  bool menu;
  {
    std::lock_guard<std::mutex> lk(g.mu);
    for (int i = 0; i < kKeyActionCount; i++) keys[i] = key_binding(g.settings, static_cast<KeyAction>(i));
    menu = g.session.menu_open;
  }
  HWND front = GetForegroundWindow();
  if (!front && !g.quitting) return;   // between two windows: the next message settles it
  const KeyBinding key = keys[static_cast<int>(KeyAction::GameView)];
  bool types = key_types_text(key.vk, key.mods);
  // While the view is open the same key closes it, whatever the page is doing. A key that types something is left to the
  // page then, which knows whether a text box has the focus.
  bool ours = g_view.open && front == g.hwnd;
  bool game_front = !g.quitting && !g_view.open && game_in_front();
  KeyBinding want{};
  if (key.vk && !key_is_mouse(key.vk) && !g.quitting && (ours ? !types : game_front && !(types && menu))) want = key;
  bool esc = ours && !g.quitting && (g.offline_page || !g.page_ready);
  if (esc != g_view.esc) {
    if (esc) RegisterHotKey(g.hwnd, kEscKeyId, MOD_NOREPEAT, VK_ESCAPE);
    else UnregisterHotKey(g.hwnd, kEscKeyId);
    g_view.esc = esc;
  }
  if (want.vk != g_view.key || want.mods != g_view.mods) {
    if (g_view.key) unregister_key(kGameKeyId);
    g_view.key = g_view.mods = 0;
    if (want.vk && !register_key(kGameKeyId, want)) {
      if (g_view.problem.exchange(1) != 1) diag("The in-game key is used by another program, error " + std::to_string(GetLastError()));
    } else if (want.vk) {
      g_view.problem = 0;
      g_view.key = want.vk;
      g_view.mods = want.mods;
    }
  }
  // Mute, Mark, Map, Journal: only while the game itself is in front. In our own window the page hears its keys itself.
  for (int i = static_cast<int>(KeyAction::Mute); i < kKeyActionCount; i++) {
    KeyBinding b = keys[i], w{};
    if (b.vk && !key_is_mouse(b.vk) && game_front && !(key_types_text(b.vk, b.mods) && menu)) w = b;
    ActionKey& k = g_keys[i];
    if (w.vk == k.on.vk && w.mods == k.on.mods) continue;
    int id = kActionKeyId + (i - static_cast<int>(KeyAction::Mute)) * 4;
    if (k.on.vk) unregister_key(id);
    k.on = {};
    if (!w.vk) continue;
    if (!register_key(id, w)) {
      if (k.problem.exchange(1) != 1)
        diag(std::string("The key for ") + key_action_label(static_cast<KeyAction>(i)) + " is used by another program, error " +
             std::to_string(GetLastError()));
      continue;
    }
    k.problem = 0;
    k.on = w;
  }
}

void CALLBACK foreground_changed(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD) {
  if (g.quitting) return;
  PostMessageW(g.hwnd, WM_GAMEVIEW, kViewSyncKey, 0);
  PostMessageW(g.hwnd, WM_OVERLAY_UPDATE, 0, 0);   // the mini-map hides or comes back at once (review #1)
}

// Where it goes: exactly over what the game draws, or the whole screen when there is no game window to cover.
// A game window partly off the screen: only the part on its monitor (review #8).
RECT view_area() {
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(MonitorFromWindow(g_view.game ? g_view.game : g.hwnd, MONITOR_DEFAULTTONEAREST), &mi);
  Rect client;
  bool has = g_view.game && game_client(g_view.game, client);
  return to_win(game_area(has ? &client : nullptr, to_rect(mi.rcMonitor), to_rect(mi.rcMonitor), 480, 320));
}

void place_view() {
  RECT r = view_area(), now;
  int opacity, scale;
  {
    std::lock_guard<std::mutex> lk(g.mu);
    opacity = g.settings.game_opacity;
    scale = g.settings.game_scale;
  }
  LONG_PTR ex = (g_view.exstyle & ~static_cast<LONG_PTR>(WS_EX_LAYERED)) | (opacity < 100 ? WS_EX_LAYERED : 0);
  if ((GetWindowLongPtrW(g.hwnd, GWL_EXSTYLE) & WS_EX_LAYERED) != (ex & WS_EX_LAYERED)) SetWindowLongPtrW(g.hwnd, GWL_EXSTYLE, ex);
  if (opacity < 100) SetLayeredWindowAttributes(g.hwnd, 0, static_cast<BYTE>(255 * opacity / 100), LWA_ALPHA);
  GetWindowRect(g.hwnd, &now);
  if (!EqualRect(&now, &r))
    SetWindowPos(g.hwnd, HWND_TOPMOST, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOACTIVATE | SWP_FRAMECHANGED);
  // A page that sizes itself (pageZoom) gets zoom 1 and the view's size in CSS pixels; an older page is zoomed here.
  int dpi = static_cast<int>(GetDpiForWindow(g.hwnd));
  if (dpi < 48) dpi = 96;
  {
    std::lock_guard<std::mutex> lk(g.mu);
    g_view.css_w = MulDiv(r.right - r.left, 96, dpi);
    g_view.css_h = MulDiv(r.bottom - r.top, 96, dpi);
  }
  if (auto* c = controller())
    c->put_ZoomFactor(g_view.page_zoom ? 1.0 : game_view_zoom(r.right - r.left, r.bottom - r.top, dpi, scale));
}

void open_view() {
  if (g_view.open || g.quitting) return;
  HWND game = g.game_running ? game_window() : nullptr;
  if (game && IsIconic(game)) game = nullptr;
  // Taking the focus from a game in exclusive fullscreen minimizes it: the page says why nothing opened (review #4).
  if (game && game_exclusive(game_in_front())) { diag("In-game view not opened: the game is in exclusive fullscreen"); return; }
  g_view.game = game;
  g_view.was_visible = IsWindowVisible(g.hwnd);
  g_view.placement.length = sizeof g_view.placement;
  GetWindowPlacement(g.hwnd, &g_view.placement);
  if (IsIconic(g.hwnd)) ShowWindow(g.hwnd, SW_SHOWNOACTIVATE);
  g_view.style = GetWindowLongPtrW(g.hwnd, GWL_STYLE);
  g_view.exstyle = GetWindowLongPtrW(g.hwnd, GWL_EXSTYLE);
  if (auto* c = controller()) c->get_ZoomFactor(&g_view.zoom);
  // Hiding first avoids a half-changed window, but our own front window must not be hidden: that would hand the focus to
  // another program, and Windows may not give it back.
  bool in_front = GetForegroundWindow() == g.hwnd;
  g_view.open = true;
  if (!in_front) ShowWindow(g.hwnd, SW_HIDE);
  SetWindowLongPtrW(g.hwnd, GWL_STYLE, (g_view.style & ~static_cast<LONG_PTR>(WS_OVERLAPPEDWINDOW | WS_MAXIMIZE | WS_MINIMIZE | (in_front ? 0 : WS_VISIBLE))) | WS_POPUP);
  SetWindowPos(g.hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
  place_view();
  ShowWindow(g.hwnd, SW_SHOW);
  SetForegroundWindow(g.hwnd);
  SendMessageW(g.hwnd, WM_SIZE, 0, 0);
  // The web view only takes the keyboard once it is visible, which it is from here on.
  if (auto* c = controller()) c->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
  sync_keys();
  update_overlay();
  RECT r;
  GetWindowRect(g.hwnd, &r);
  diag("In-game view opened, " + std::to_string(r.right - r.left) + "x" + std::to_string(r.bottom - r.top) + (game ? " over the game" : " without the game") +
       (GetForegroundWindow() == g.hwnd ? "" : ", but Windows did not give it the focus"));
}

// back_to_game: the player closed it; otherwise they switched to another window, which stays in front.
void close_view(bool back_to_game) {
  if (!g_view.open) return;
  HWND game = g_view.game, front = GetForegroundWindow();
  bool topmost;
  {
    std::lock_guard<std::mutex> lk(g.mu);
    topmost = g.settings.always_on_top;
  }
  bool to_game = back_to_game && game && IsWindow(game);
  if (to_game) SetForegroundWindow(game);   // now, while the focus is still ours to give
  ShowWindow(g.hwnd, SW_HIDE);
  SetWindowLongPtrW(g.hwnd, GWL_STYLE, g_view.style & ~static_cast<LONG_PTR>(WS_MAXIMIZE | WS_MINIMIZE | WS_VISIBLE));
  SetWindowLongPtrW(g.hwnd, GWL_EXSTYLE, g_view.exstyle & ~static_cast<LONG_PTR>(WS_EX_LAYERED));
  SetWindowPos(g.hwnd, topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
  if (auto* c = controller()) c->put_ZoomFactor(g_view.zoom > 0 ? g_view.zoom : 1);
  WINDOWPLACEMENT p = g_view.placement;
  g_view.show_max = !g_view.was_visible && p.showCmd == SW_SHOWMAXIMIZED;
  if (!g_view.was_visible) p.showCmd = SW_HIDE;
  else if (p.showCmd == SW_SHOWMINIMIZED) p.showCmd = SW_SHOWMINNOACTIVE;
  else if (p.showCmd != SW_SHOWMAXIMIZED) p.showCmd = SW_SHOWNOACTIVATE;
  SetWindowPlacement(g.hwnd, &p);
  g_view.open = false;
  g_view.game = nullptr;
  SendMessageW(g.hwnd, WM_SIZE, 0, 0);
  // Back in its old place, but behind whatever is in front now: the game, or the window that was switched to.
  HWND above = to_game ? game : !back_to_game && front != g.hwnd ? front : nullptr;
  if (above) {
    bool above_topmost = (GetWindowLongPtrW(above, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    if (!topmost && !above_topmost) SetWindowPos(g.hwnd, above, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    if (GetForegroundWindow() != above) SetForegroundWindow(above);
  } else if (back_to_game && g_view.was_visible && !IsIconic(g.hwnd)) {
    SetForegroundWindow(g.hwnd);
  }
  diag(back_to_game ? "In-game view closed" : "In-game view closed: another window came to the front");
  sync_keys();
  update_overlay();
}

// Closed with a key (Esc, or the view's own key): the game gets the focus back only once that key is let go, or the
// game would see it as well: Esc closed the view and opened the game's menu (owner 2026-12-12). At most 1.5 s.
ULONGLONG g_close_since = 0;
bool closing_key_down() {
  bool down = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
  if (g_view.key && !key_is_mouse(g_view.key)) down = down || (GetAsyncKeyState(static_cast<int>(g_view.key)) & 0x8000) != 0;
  return down;
}
void close_view_after_keys() {
  if (!g_view.open) return;
  if (!closing_key_down()) { KillTimer(g.hwnd, kCloseViewTimer); g_close_since = 0; close_view(true); return; }
  if (!g_close_since) { g_close_since = GetTickCount64(); SetTimer(g.hwnd, kCloseViewTimer, 15, nullptr); }
}

// Another window took over. The web view's own boxes (a question, a list) belong to us and do not count.
void view_focus_lost() {
  if (!g_view.open) return;
  HWND f = GetForegroundWindow();
  if (!f || f == g.hwnd || GetAncestor(f, GA_ROOTOWNER) == g.hwnd) return;
  DWORD pid = 0;
  GetWindowThreadProcessId(f, &pid);
  if (pid == GetCurrentProcessId() || _wcsicmp(process_file(pid).c_str(), L"msedgewebview2.exe") == 0) return;
  close_view(false);
}

// With every regular check: follow the game's window, and close with the game.
void view_tick() {
  sync_keys();
  if (!g_view.open) return;
  if (g_view.game && (!g.game_running || !IsWindow(g_view.game) || IsIconic(g_view.game))) { close_view(false); return; }
  view_focus_lost();
  if (g_view.open) place_view();
}

// ---------------- an action's key went down ----------------
void post_hotkey(KeyAction a) {
  JsonWriter w;
  w.begin_object().kv("t", "hotkey").kv("action", key_action_name(a)).kv("gameView", g_view.open.load()).end_object();
  post_to_page({w.str()});
}

// From a registered key (WM_HOTKEY) or from the polling thread (mouse buttons, the mini-map key). Registered keys exist
// only while the game is in front (or, for the in-game key, while the view is); polled ones are checked here.
void key_action(KeyAction a, bool polled) {
  ULONGLONG now = GetTickCount64(), &at = g_keys[static_cast<int>(a)].at;
  bool again = now - at < 200;   // the same press heard twice, or the key held down
  at = now;
  if (again) return;
  switch (a) {
    case KeyAction::GameView:
      if (g_view.open) close_view_after_keys();
      else if (!polled || game_in_front()) open_view();
      break;
    case KeyAction::Overlay: {   // anywhere (the game still gets the key), except in our own window: the page has it then
      HWND f = GetForegroundWindow();
      if (f && (f == g.hwnd || GetAncestor(f, GA_ROOTOWNER) == g.hwnd)) break;
      g_ov.toggled_off = !g_ov.toggled_off;
      update_overlay();
      break;
    }
    case KeyAction::Mute:
    case KeyAction::Mark:
      if (game_in_front()) post_hotkey(a);
      break;
    case KeyAction::Map:
    case KeyAction::Journal:   // opens the app over the game, then the page switches to the panel
      if (!game_in_front()) break;
      open_view();
      post_hotkey(a);
      break;
    case KeyAction::PushToTalk:   // held, not pressed: the polling thread tells the page directly
      break;
  }
}

void show_window() {
  close_view(false);
  ShowWindow(g.hwnd, IsIconic(g.hwnd) ? SW_RESTORE : g_view.show_max ? SW_SHOWMAXIMIZED : SW_SHOW);
  g_view.show_max = false;
  SetForegroundWindow(g.hwnd);
  update_visibility();
}

void exit_app(bool interactive = true, bool for_update = false) {
  if (!g.quitting) close_view(true);   // gives the game its screen back and lets the window's place be saved
  if (g.quitting.exchange(true)) return;
  // Whatever is still busy, the process ends within a few seconds (a copy that hung while exiting left a frozen
  // window, and an update then handed over to it; owner 2026-12-11: "it's hard frozen").
  std::thread([for_update] { Sleep(for_update ? 3000 : 6000); diag("Exit took too long; ending now"); ExitProcess(0); }).detach();
  if (g.worker.joinable()) g.worker.join();
  if (g_ptt_thread.joinable()) g_ptt_thread.join();
  bool kept = false;
  {
    std::lock_guard<std::mutex> lk(g.mu);
    bool changed = false;
    bool running = process_running(kGameExe);
    if (!for_update && !g.coord->on_exit(running, changed)) kept = g.settings.policy.only_while_app_runs;
  (void)changed;
    save_settings_locked();
  }
  Shell_NotifyIconW(NIM_DELETE, &g.nid);
  if (kept && interactive)
    MessageBoxW(g.hwnd,
                L"The game is running, so position logging stays on in the game's settings file for now. Isle Companion "
                L"turns it off the next time you exit it while the game is closed.",
                L"Isle Companion", MB_OK | MB_ICONINFORMATION);
  diag("Exit");
  g.wv->terminate();
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_SIZE:
      if (g.wv) {
        auto widget = g.wv->widget();
        if (widget.ok()) {
          RECT r;
          GetClientRect(hwnd, &r);
          MoveWindow(static_cast<HWND>(widget.value()), 0, 0, r.right - r.left, r.bottom - r.top, TRUE);
        }
      }
      update_visibility();
      return 0;
    case WM_HOTKEY:
      if (wp == kEscKeyId) close_view_after_keys();
      if (wp >= kGameKeyId && wp < kGameKeyId + 4) key_action(KeyAction::GameView, false);
      if (wp >= kActionKeyId && wp < kActionKeyId + 16)
        key_action(static_cast<KeyAction>(static_cast<int>(KeyAction::Mute) + static_cast<int>(wp - kActionKeyId) / 4), false);
      return 0;
    case WM_KEY_ACTION:
      if (wp < static_cast<WPARAM>(kKeyActionCount)) key_action(static_cast<KeyAction>(wp), true);
      return 0;
    case WM_GAMEVIEW:
      if (wp == kViewOpen) open_view();
      else if (wp == kViewClose) close_view_after_keys();
      else if (wp == kViewFocusLost) view_focus_lost();
      else if (wp == kViewSyncKey) sync_keys();
      else if (wp == kViewSettings) { g_view.problem = 0; sync_keys(); if (g_view.open) place_view(); }
      else if (wp == kViewZoom) { if (g_view.open) place_view(); }
      return 0;
    case WM_CLOSE: {  // the X button quits, unless the player chose "keep running in the tray"
      if (g_view.open) { close_view(true); return 0; }   // over the game, closing only puts it away
      bool to_tray;
      {
        std::lock_guard<std::mutex> lk(g.mu);
        to_tray = g.settings.close_to_tray;
      }
      if (!to_tray) {
        exit_app();
        return 0;
      }
    }
      ShowWindow(hwnd, SW_HIDE);
      update_visibility();
      {
        std::lock_guard<std::mutex> lk(g.mu);
        if (!g.settings.tray_hint_shown) {
          g.settings.tray_hint_shown = true;
          tray_hint();
        }
        save_settings_locked();
      }
      return 0;
    case WM_TRAY:
      if (LOWORD(lp) == NIN_BALLOONUSERCLICK) {   // a click on a notification: the window, and the page is told which
        if (!g_notify_tag.empty()) {   // (a click on the app's own "still running" hint does nothing, as before)
          show_window();
          JsonWriter w;
          w.begin_object().kv("t", "notifyClicked").kv("tag", g_notify_tag).end_object();
          post_to_page({w.str()});
          g_notify_tag.clear();
        }
      } else if (LOWORD(lp) == NIN_BALLOONTIMEOUT || LOWORD(lp) == NIN_BALLOONHIDE) {
        g_notify_tag.clear();
      } else if (LOWORD(lp) == WM_LBUTTONUP || LOWORD(lp) == NIN_SELECT) {
        show_window();
      } else if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU) {
        HMENU m = CreatePopupMenu();
        AppendMenuW(m, MF_STRING, kTrayShow, L"Show Isle Companion");
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, kTrayExit, L"Exit Isle Companion");
        POINT pt;
        GetCursorPos(&pt);
        SetForegroundWindow(hwnd);
        UINT cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
        DestroyMenu(m);
        if (cmd == kTrayShow) show_window();
        if (cmd == kTrayExit) exit_app();
      }
      return 0;
    case WM_SHOWAPP:
      show_window();
      return 0;
    case WM_EXITAPP:
      exit_app();
      return 0;
    case WM_OVERLAY_UPDATE:
      view_tick();
      update_overlay();
      sync_capture();
      return 0;
    case WM_NEWER_STARTED:
      if (static_cast<int>(wp) > kVersionNumber) {
        diag("A newer copy was started; stepping aside");
        PostMessageW(hwnd, WM_APP + 13, 0, 0);
        return 1;
      }
      return 0;
    case WM_APP + 13:  // restarting into an update: keep the log setting, no questions
      exit_app(false, true);
      return 0;
    case WM_UPDATE_ASK:   // a signed, newer version: ask the player (run_update)
      update_question(std::unique_ptr<UpdateManifest>(reinterpret_cast<UpdateManifest*>(lp)));
      return 0;
    case WM_TIMER:
      if (wp == kPageWatchTimer) {
        KillTimer(hwnd, kPageWatchTimer);
        if (!g.page_ready) { diag("The page had not loaded after 20 s; loading it again"); load_site(); }
        return 0;
      }
      if (wp == kFollowTimer) {   // the game's window stopped moving: follow its last place
        KillTimer(hwnd, kFollowTimer);
        g_last_follow = GetTickCount64();
        PostMessageW(hwnd, WM_OVERLAY_UPDATE, 0, 0);
        return 0;
      }
      if (wp == kCloseViewTimer) {
        if (!g_view.open || !closing_key_down() || GetTickCount64() - g_close_since > 1500) {
          KillTimer(hwnd, kCloseViewTimer);
          g_close_since = 0;
          if (g_view.open) close_view(true);
        }
        return 0;
      }
      if (wp == kMenuTimer) {   // only a change is worth a full update
        if (menu_now(game_window_front(GetForegroundWindow())) != g_menu_last) update_overlay();
        return 0;
      }
      if (wp == kRetryTimer) load_site();
      return 0;
    case WM_QUERYENDSESSION:
      return TRUE;
    case WM_ENDSESSION:
      if (wp) exit_app(false);
      return 0;
    case WM_GETMINMAXINFO: {
      if (g_view.open) break;
      auto* mm = reinterpret_cast<MINMAXINFO*>(lp);
      mm->ptMinTrackSize = {640, 420};
      return 0;
    }
    case WM_ACTIVATE:
      if (LOWORD(wp) == WA_INACTIVE) {
        if (g_view.open) PostMessageW(hwnd, WM_GAMEVIEW, kViewFocusLost, 0);
      } else if (auto* c = controller()) c->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
      return 0;
    case WM_DPICHANGED: {  // moved to a monitor with another scale: take the size Windows suggests
      if (g_view.open) { PostMessageW(hwnd, WM_GAMEVIEW, kViewSettings, 0); return 0; }   // it has the game's size
      auto* r = reinterpret_cast<RECT*>(lp);
      SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
      return 0;
    }
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

HWND create_main_window() {
  WNDCLASSEXW wc{sizeof wc};
  wc.hInstance = g.hinst;
  wc.lpszClassName = kWindowClass;
  wc.lpfnWndProc = WndProc;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hIcon = LoadIconW(g.hinst, MAKEINTRESOURCEW(IDI_APP));
  wc.hIconSm = static_cast<HICON>(LoadImageW(g.hinst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                                             GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
  wc.hbrBackground = CreateSolidBrush(RGB(0x12, 0x15, 0x11));
  RegisterClassExW(&wc);

  int x = CW_USEDEFAULT, y = CW_USEDEFAULT, w = 1180, h = 760;
  const Settings& s = g.settings;
  if (s.win_w >= 640 && s.win_h >= 420) {
    RECT r{s.win_x, s.win_y, s.win_x + s.win_w, s.win_y + s.win_h};
    if (MonitorFromRect(&r, MONITOR_DEFAULTTONULL)) { x = s.win_x; y = s.win_y; w = s.win_w; h = s.win_h; }
  }
  HWND hwnd = CreateWindowExW(0, kWindowClass, L"Isle Companion", WS_OVERLAPPEDWINDOW, x, y, w, h, nullptr, nullptr,
                              g.hinst, nullptr);
  if (x == CW_USEDEFAULT) {
    // First run: scale the default size for the screen's DPI and centre it.
    UINT dpi = GetDpiForWindow(hwnd);
    int sw = MulDiv(w, static_cast<int>(dpi), 96), sh = MulDiv(h, static_cast<int>(dpi), 96);
    RECT wa;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    SetWindowPos(hwnd, nullptr, wa.left + ((wa.right - wa.left) - sw) / 2, wa.top + ((wa.bottom - wa.top) - sh) / 2, sw,
                 sh, SWP_NOZORDER);
  }
  return hwnd;
}

}  // namespace

// Vendor patch hook (webview.h): web messages reach the bound functions only from our site, or from the offline page while
// it is shown (its Retry button). Each bound function checks the page again (from_our_site).
bool isle_bridge_source_allowed(const std::string& source) {
  if (starts_with(source, kOrigin)) return true;
  return g.offline_page && (source == "about:blank" || starts_with(source, "data:"));
}

// The file version of the copy that owns this window (major*10000 + minor*100 + patch), or 0 if unknown.
static int running_copy_version(HWND w) {
  DWORD pid = 0;
  GetWindowThreadProcessId(w, &pid);
  HANDLE h = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr;
  if (!h) return 0;
  wchar_t path[MAX_PATH * 2];
  DWORD n = MAX_PATH * 2;
  bool ok = QueryFullProcessImageNameW(h, 0, path, &n);
  CloseHandle(h);
  if (!ok) return 0;
  auto info_size = SYS_FN(L"version.dll", GetFileVersionInfoSizeW);
  auto info = SYS_FN(L"version.dll", GetFileVersionInfoW);
  auto query = SYS_FN(L"version.dll", VerQueryValueW);
  if (!info_size || !info || !query) return 0;
  DWORD dummy = 0, size = info_size(path, &dummy);
  if (!size) return 0;
  std::vector<char> buf(size);
  VS_FIXEDFILEINFO* fi = nullptr;
  UINT len = 0;
  if (!info(path, 0, size, buf.data()) || !query(buf.data(), L"\\", reinterpret_cast<void**>(&fi), &len) || !fi)
    return 0;
  return HIWORD(fi->dwFileVersionMS) * 10000 + LOWORD(fi->dwFileVersionMS) * 100 + HIWORD(fi->dwFileVersionLS);
}

// Copies set aside by earlier updates: IsleCompanion.exe.old, .old-1, ... (ones still running stay until next time).
static void remove_old_copies() {
  std::wstring me = exe_path(), dir = me.substr(0, me.find_last_of(L"\\/") + 1);
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileW((me + L".old*").c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return;
  do { DeleteFileW((dir + fd.cFileName).c_str()); } while (FindNextFileW(h, &fd));
  FindClose(h);
}

// "--updated <pid>" / "--recovered <pid>" may end only an earlier copy of this app: the same exe, or the copy an update
// moved aside (".old", ".old-1", ...). Anyone can start the exe with any number, so any other process is left alone
// (security audit 2026-12-12, finding 8).
// The same check guards ending a copy that does not answer (a window of our class can be made by any program).
static bool is_our_copy(HANDLE h) {
  wchar_t path[MAX_PATH * 2];
  DWORD n = MAX_PATH * 2;
  if (!QueryFullProcessImageNameW(h, 0, path, &n)) return false;
  std::wstring p(path, n), me = exe_path();
  return is_app_copy(U(p.c_str()), U(me.c_str()));
}

// After an update or recovery restart: the previous copy's browser may still hold the shared browser folder for a
// few seconds after that copy exits. Wait (up to 12 s) until its lock file is free, then start our own browser.
static void wait_for_browser_folder(const std::string& data_dir) {
  std::wstring lock = W(join_path(join_path(join_path(data_dir, "web"), "EBWebView"), "lockfile"));
  for (int i = 0; i < 60; i++) {
    HANDLE h = CreateFileW(lock.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) { CloseHandle(h); return; }
    if (GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND) return;
    Sleep(200);
  }
  diag("The browser folder was still in use after 12 s; starting anyway");
}

int WINAPI wWinMain(HINSTANCE hinst, HINSTANCE, PWSTR, int show) {
  // First of all (security audit 2026-12-12, finding 2): DLLs load from System32 only, never from the exe's own folder.
  // USER_DIRS adds only folders the app adds itself: the WebView2 runtime's own folder (vendor patch in webview.h).
  SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_USER_DIRS);
  g.hinst = hinst;
  // Started by an update: wait (up to 15 s) for the previous copy to exit, then remove it.
  {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; argv && i + 1 < argc; i++) {
      if (wcscmp(argv[i], L"--recovered") == 0) g_recovered_start = true;
      if (wcscmp(argv[i], L"--updated") == 0 || wcscmp(argv[i], L"--recovered") == 0) {
        wchar_t* end = nullptr;
        unsigned long n = wcstoul(argv[i + 1], &end, 10);
        DWORD pid = end && *end == 0 && n > 0 && n <= 0xFFFFFFFFul ? static_cast<DWORD>(n) : 0;
        if (!pid || pid == GetCurrentProcessId()) continue;
        HANDLE prev = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE, FALSE, pid);
        if (!prev) prev = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (prev) {
          // Checked while the handle is held, so the number cannot be handed to another process meanwhile.
          bool ours = is_our_copy(prev);
          if (WaitForSingleObject(prev, 8000) == WAIT_TIMEOUT && ours) { TerminateProcess(prev, 0); WaitForSingleObject(prev, 3000); }
          CloseHandle(prev);
        }
      }
    }
    if (argv) LocalFree(argv);
    remove_old_copies();
  }
  HANDLE mutex = CreateMutexW(nullptr, TRUE, kMutexName);
  bool already_running = GetLastError() == ERROR_ALREADY_EXISTS;
  HANDLE show_event = CreateEventW(nullptr, FALSE, FALSE, kShowEventName);
  if (already_running) {
    // If the running copy is older, it steps aside and this one takes over; otherwise bring that window forward.
    HWND other = FindWindowW(kWindowClass, nullptr);
    int other_version = other ? running_copy_version(other) : 0;
    bool stepping_aside = false;
    if (other && other_version > 0 && other_version < kVersionNumber) {
      // An older copy (from before this hand-over existed) is running: ask it to close the way an update does, which
      // keeps the log setting.
      diag("An older copy is running; asking it to close");
      PostMessageW(other, WM_APP + 13, 0, 0);
      stepping_aside = true;
    } else if (other) {
      DWORD_PTR answer = 0;
      if (SendMessageTimeoutW(other, WM_NEWER_STARTED, kVersionNumber, 0, SMTO_ABORTIFHUNG, 3000, &answer)) {
        stepping_aside = answer == 1;
      } else {
        // The running copy does not answer at all: it is frozen. End it and take over, but only if it really is a copy of
        // this app (this exe, or one an update moved aside): any program can make a window of our class.
        DWORD pid = 0;
        GetWindowThreadProcessId(other, &pid);
        if (HANDLE h = pid ? OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr) {
          // Checked while the handle is held, so the number cannot be handed to another process meanwhile.
          if (is_our_copy(h)) {
            TerminateProcess(h, 0);
            WaitForSingleObject(h, 3000);
            stepping_aside = true;
          } else {
            diag("A window of this app's kind does not answer, but it is not this app's own copy; leaving it alone");
          }
          CloseHandle(h);
        }
      }
    }
    if (stepping_aside) {
      DWORD w = WaitForSingleObject(mutex, 30000);   // it releases the lock as it exits
      if (w != WAIT_OBJECT_0 && w != WAIT_ABANDONED) return 0;
    } else {
      if (show_event) SetEvent(show_event);
      return 0;
    }
  }
  SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);  // the game always comes first
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

  std::string lad = local_app_data();
  g.data_dir = join_path(lad, "IsleCompanion");
  make_dirs(g.data_dir);
  g.diag_path = join_path(g.data_dir, "helper.log");
  g.log_path = join_path(lad, "TheIsle\\Saved\\Logs\\TheIsle.log");
  g.config_root = join_path(lad, "TheIsle\\Saved\\Config");
  g.store = std::make_unique<SettingsStore>(g.data_dir);
  g.settings = g.store->load();
  g.ini = std::make_unique<EngineIni>(g.config_root, g.store->backup_dir());
  g.coord = std::make_unique<IniCoordinator>(*g.ini, g.settings.policy, g.settings.ini);
  refresh_keys_locked();   // before the polling thread starts
  diag(std::string("Start ") + kVersion + (g.store->first_run() ? " (first run)" : ""));

  // Everything the app keeps on the PC lives in %LOCALAPPDATA%\IsleCompanion (owner: bare minimum on the PC). The
  // window's browser profile goes in its "web" folder with a small cache.
  SetEnvironmentVariableW(L"ISLE_WEBVIEW_DATA", W(join_path(g.data_dir, "web")).c_str());
  wait_for_browser_folder(g.data_dir);
  SetEnvironmentVariableW(L"WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS", L"--disk-cache-size=4194304");

  g.hwnd = create_main_window();
  try {
    g.wv = std::make_unique<webview::webview>(false, &g.hwnd);
  } catch (const std::exception& e) {
    diag(std::string("WebView2 failed: ") + e.what());
    if (MessageBoxW(nullptr,
                    L"Isle Companion needs a part of Windows that is missing on this PC: the Microsoft Edge WebView2 "
                    L"Runtime. Open Microsoft's download page to install it?",
                    L"Isle Companion", MB_YESNO | MB_ICONWARNING) == IDYES)
      ShellExecuteW(nullptr, L"open", L"https://go.microsoft.com/fwlink/p/?LinkId=2124703", nullptr, nullptr, SW_SHOWNORMAL);
    return 1;
  }
  hook_webview();
  sync_capture();   // Streamer mode: hidden from capture before anything shows, if chosen

  g.wv->bind("isleHello", [](const std::string&) -> std::string {
    if (!from_our_site()) return error_json("not-allowed", "not allowed");
    g.page_ready = true;
    std::lock_guard<std::mutex> lk(g.mu);
    return snapshot_json_locked();
  });
  g.wv->bind("isleCommand", [](const std::string& req) -> std::string { return handle_command(req); });
  g.wv->bind("isleRetry", [](const std::string&) -> std::string {
    std::string src = current_source();
    bool offline = g.offline_page && (src == "about:blank" || starts_with(src, "data:"));
    if (!offline && !starts_with(src, kOrigin)) return "false";
    PostMessageW(g.hwnd, WM_TIMER, kRetryTimer, 0);
    return "true";
  });

  tray_add();
  if (g.settings.always_on_top) set_topmost(true);
  ShowWindow(g.hwnd, show == SW_SHOWMINNOACTIVE || show == SW_MINIMIZE ? SW_SHOWMINNOACTIVE : SW_SHOWNORMAL);
  SendMessageW(g.hwnd, WM_SIZE, 0, 0);
  load_site();
  SetTimer(g.hwnd, kPageWatchTimer, 20000, nullptr);   // if the page has not loaded in 20 s, load it again (once)

  // Tells us when another window comes to the front (from outside, nothing is loaded into other programs).
  SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, foreground_changed, 0, 0, WINEVENT_OUTOFCONTEXT);

  g.worker = std::thread(worker_loop);
  g_ptt_thread = std::thread(ptt_loop);
  std::thread([show_event] {
    while (show_event && WaitForSingleObject(show_event, INFINITE) == WAIT_OBJECT_0 && !g.quitting)
      PostMessageW(g.hwnd, WM_SHOWAPP, 0, 0);
  }).detach();

  g.wv->run();
  if (!g.quitting) exit_app();  // window destroyed some other way
  if (g.core) g.core->Release();
  if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); }  // lets a newer copy that is waiting take over
  return 0;
}
