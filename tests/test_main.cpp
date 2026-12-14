// Tests for the helper's core, run on Linux with g++ (build.sh test). Mirrors the C# tests that were verified
// against real game logs (captures; not published, so those tests skip unless ISLE_CAPTURES points at them).
#include <sys/stat.h>
#include <unistd.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "../src/core/ini.h"
#include "../src/core/json.h"
#include "../src/core/log_parser.h"
#include "../src/core/log_tailer.h"
#include "../src/core/placement.h"
#include "../src/core/platform.h"
#include "../src/core/session.h"
#include "../src/core/settings.h"
#include "../src/core/update_check.h"
#include "../src/core/update_key.h"
extern "C" {
#include "../vendor/tweetnacl/tweetnacl.h"
}

using namespace isle;

static int g_fail = 0, g_pass = 0, g_skip = 0;
static std::string g_test;
#define CHECK(c) do { if (!(c)) { std::cerr << "  FAIL " << g_test << ": " #c " (line " << __LINE__ << ")\n"; g_fail++; return; } } while (0)
#define CHECK_EQ(a, b) do { auto _a = (a); auto _b = (b); if (!(_a == _b)) { std::cerr << "  FAIL " << g_test << ": " #a " == " #b " got [" << _a << "] want [" << _b << "] (line " << __LINE__ << ")\n"; g_fail++; return; } } while (0)
#define CHECK_NEAR(a, b, e) do { double _a = (a), _b = (b); if (std::fabs(_a - _b) > (e)) { std::cerr << "  FAIL " << g_test << ": " #a " ~ " #b " got " << _a << " want " << _b << " (line " << __LINE__ << ")\n"; g_fail++; return; } } while (0)

static void run(const char* name, const std::function<void()>& f) {
  g_test = name;
  int before = g_fail;
  f();
  if (g_fail == before) g_pass++;
}

static std::string tmpdir() {
  char t[] = "/tmp/isle-helper-test-XXXXXX";
  return mkdtemp(t);
}
static void write(const std::string& p, const std::string& s) { std::ofstream(p, std::ios::binary) << s; }
static std::string read(const std::string& p) {
  std::ifstream f(p, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}
static void append(const std::string& p, const std::string& s) { std::ofstream(p, std::ios::binary | std::ios::app) << s; }

static const char* MOVE =
    "[2026.12.11-15.26.55:375][178]LogNetPlayerMovement: VeryVerbose: ClientMove Time 0.019740 Acceleration X=651.400 "
    "Y=0.000 Z=-4144.800 Velocity X=8.685 Y=0.000 Z=-55.264 Position X=-301986.329 Y=300783.375 Z=23615.784 Rotation "
    "R(Y=-113.60) DeltaTime 0.019740 Mode Flying MovementBase None.None (Dynamic:0) DualMove? 0";

static void parser_tests() {
  run("clientmove", [] {
    auto e = parse_line(MOVE);
    CHECK(e.kind == LogEvent::Kind::Position);
    CHECK_NEAR(e.pos.x, -301986.329, 1e-6);
    CHECK_NEAR(e.pos.y, 300783.375, 1e-6);
    CHECK_NEAR(e.pos.z, 23615.784, 1e-6);
    CHECK_NEAR(e.vel.x, 8.685, 1e-9);
    CHECK_NEAR(e.vel.z, -55.264, 1e-9);
    CHECK_NEAR(e.yaw, -113.60, 1e-9);
    CHECK_EQ(e.mode, std::string("Flying"));
    // 2026-12-11 15:26:55.375 UTC
    CHECK_NEAR(e.time, 1797002815.375, 1e-3);
    CHECK(may_matter(MOVE));
  });
  run("rotation R(0) and full form", [] {
    std::string l = MOVE;
    auto r0 = l;
    r0.replace(r0.find("R(Y=-113.60)"), 12, "R(0)");
    auto e = parse_line(r0);
    CHECK(e.kind == LogEvent::Kind::Position);
    CHECK_NEAR(e.yaw, 0, 1e-12);
    CHECK_NEAR(e.pos.x, -301986.329, 1e-6);
    auto rf = l;
    rf.replace(rf.find("R(Y=-113.60)"), 12, "R(P=4.50 Y=12.25 R=-1.00)");
    CHECK_NEAR(parse_line(rf).yaw, 12.25, 1e-9);
    auto rn = l;
    rn.replace(rn.find("Mode Flying"), 11, "Mode NULL");
    CHECK_EQ(parse_line(rn).mode, std::string("NULL"));
  });
  run("other movement lines ignored", [] {
    CHECK(parse_line("[2026.12.11-15.29.30:756][773]LogNetPlayerMovement: VeryVerbose: CombineMove: add delta 0.013199").kind == LogEvent::Kind::None);
    CHECK(!may_matter("[2026.12.11-15.29.30:756][773]LogNetPlayerMovement: VeryVerbose: AckedMove Index:  0"));
    CHECK(parse_line("").kind == LogEvent::Kind::None);
  });
  run("pawn and species", [] {
    auto e = parse_line("[2026.12.11-15.26.55:357][178]LogPlayerController: Verbose: ClientRestart_Implementation BP_Pteranodon_C_2147400001");
    CHECK(e.kind == LogEvent::Kind::Pawn);
    CHECK_EQ(e.species, std::string("Pteranodon"));
    auto r = parse_line("[2026.12.11-15.26.55:402][179]LogPlayerController: Verbose: ClientRetryClientRestart_Implementation BP_Pteranodon_C_2147400001, AcknowledgedPawn: BP_Pteranodon_C_2147400001");
    CHECK_EQ(r.pawn, std::string("BP_Pteranodon_C_2147400001"));
    CHECK(parse_line("[2026.12.11-15.26.55:357][178]LogPlayerController: Verbose: ClientRestart_Implementation None").kind == LogEvent::Kind::None);
    CHECK_EQ(species_from_pawn("BP_Carnotaurus_C"), std::string("Carnotaurus"));
    CHECK_EQ(species_from_pawn("BP_Tenontosaurus_C_12"), std::string("Tenontosaurus"));
    CHECK_EQ(species_from_pawn("BP_Dilo_Adult_C_5"), std::string("Dilo Adult"));
    CHECK_EQ(species_from_pawn("SomethingElse"), std::string("SomethingElse"));
  });
  run("map, server, presence, version, log open", [] {
    auto m = parse_line("[2026.12.11-15.26.51:048][168]LogNet: Welcomed by server (Level: /Game/TheIsle/Maps/Game/Gateway/Gateway, Game: /Game/TheIsle/Core/GameModes/BP_SurvivalGameMode.BP_SurvivalGameMode_C)");
    CHECK_EQ(m.map, std::string("Gateway"));
    auto q = parse_line("[2026.12.11-15.26.20:755][188]LogTheIsleNetwork: Display: Queue: queue join response (PendingServerId=00000000000000000000000000000abc HTTP=200 WasSuccessful=true Parsed=true ServerId=00000000000000000000000000000abc Ip=203.0.113.7 Port=10000 Delay=15.0s)");
    CHECK_EQ(q.server_id, std::string("00000000000000000000000000000abc"));
    CHECK_EQ(q.address, std::string("203.0.113.7:10000"));
    auto b = parse_line("[2026.12.11-15.26.22:132][456]LogNet: Browse: 203.0.113.7/Game/TheIsle/Maps/TitleMap?76500000000000000");
    CHECK_EQ(b.address, std::string("203.0.113.7"));
    CHECK(b.server_id.empty());
    CHECK(parse_line("[2026.12.11-15.25.07:544][  0]LogNet: Browse: /Game/TheIsle/Maps/TitleMap?Name=Player").kind == LogEvent::Kind::None);
    auto p = parse_line("[2026.12.11-15.25.06:302][  0]LogTheIsleSteam: Rich presence: Surviving The Isle (steam_display=#TI_Surviving)");
    CHECK(p.state == GameState::Playing);
    CHECK_EQ(p.text, std::string("Surviving The Isle"));
    CHECK(parse_line("[2026.12.11-15.25.06:302][  0]LogTheIsleSteam: Rich presence: Watching (steam_display=#TI_Replay)").state == GameState::Other);
    CHECK(parse_line("[x]LogTheIsleSteam: Rich presence: Watching (steam_display=#TI_Replay)").kind == LogEvent::Kind::None);
    CHECK_EQ(parse_line("[2026.12.11-15.26.22:140][456]LogNetVersion: TheIsle 0.22.164, NetCL: 0").text, std::string("0.22.164"));
    CHECK_EQ(parse_line("[2026.12.11-15.25.05:832][  0]LogNetVersion: Set ProjectVersion to 0.22.164. Version Checksum").text, std::string("0.22.164"));
    CHECK(parse_line("Log file open, 12/11/26 10:24:59").kind == LogEvent::Kind::LogOpen);
  });
}

static void session_tests() {
  run("session facts and server key", [] {
    Session s;
    s.apply(parse_line("Log file open, 12/11/26 10:00:00"));
    s.apply(parse_line("[2026.12.11-15.26.20:755][188]LogTheIsleNetwork: Display: Queue: queue join response (ServerId=abc Ip=203.0.113.7 Port=10000 Delay=1s)"));
    s.apply(parse_line("[2026.12.11-15.26.22:132][456]LogNet: Browse: 203.0.113.7/Game/TheIsle/Maps/TitleMap?765"));
    CHECK(s.server_key().empty());  // not connected until welcomed
    s.apply(parse_line("[2026.12.11-15.26.51:048][168]LogNet: Welcomed by server (Level: /Game/TheIsle/Maps/Game/Gateway/Gateway, Game: x)"));
    CHECK_EQ(s.server_address, std::string("203.0.113.7"));   // the game's address, not the queue's port
    CHECK_EQ(s.server_id, std::string("abc"));
    CHECK_EQ(s.server_key(), std::string("addr:203.0.113.7"));
    s.apply(parse_line("[2026.12.11-15.25.06:302][  0]LogTheIsleSteam: Rich presence: Viewing Apollo Terminal (steam_display=#TI_MainMenu)"));
    CHECK(!s.connected);
    CHECK(s.server_key().empty());
  });
  run("trail steps, breaks and pawn segments", [] {
    Session s;
    auto pos = [](double x, double y) { LogEvent e; e.kind = LogEvent::Kind::Position; e.pos = {x, y, 0}; return e; };
    s.apply(pos(0, 0)); s.apply(pos(50, 0)); s.apply(pos(150, 0)); s.apply(pos(100000, 0));
    CHECK_EQ(s.trail.size(), size_t(2));
    CHECK_EQ(s.trail[0].size(), size_t(2));
    CHECK_EQ(s.position_count, 4LL);
    LogEvent p; p.kind = LogEvent::Kind::Pawn; p.pawn = "BP_Carnotaurus_C_2"; p.species = "Carnotaurus";
    s.apply(p);
    s.apply(pos(100050, 0));
    CHECK_EQ(s.trail.size(), size_t(3));
    CHECK_EQ(s.species, std::string("Carnotaurus"));
  });
}

// Real game logs (captures) from the folder in $ISLE_CAPTURES (<folder>/<capture>/TheIsle.log); the tests that need them
// are skipped without it.
static std::string cap(const std::string& c) {
  const char* dir = std::getenv("ISLE_CAPTURES");
  return dir && *dir ? std::string(dir) + "/" + c + "/TheIsle.log" : std::string();
}
static long count_lines(const std::string& p, const std::string& needle) {
  std::ifstream f(p, std::ios::binary);
  std::string l;
  long n = 0;
  while (std::getline(f, l)) if (l.find(needle) != std::string::npos) n++;
  return n;
}

static void real_log_tests() {
  for (auto c : {"capture-20261211-102730", "capture-20261211-092801"}) {
    std::string path = cap(c);
    if (path.empty() || !file_exists(path)) { std::cerr << "  skip (no capture) " << c << "\n"; g_skip++; continue; }
    run(c, [&] {
      LogTailer t(path, 1 << 20);  // 1 MB slices, so the slicing path is used
      Session s;
      long positions = 0;
      bool restarted;
      do {
        for (auto& l : t.poll(restarted)) {
          auto e = parse_line(l);
          if (e.kind == LogEvent::Kind::Position) positions++;
          s.apply(e);
        }
      } while (t.more_available());
      CHECK_EQ(positions, count_lines(path, "ClientMove Time"));
      CHECK_EQ(s.map, std::string("Gateway"));
      CHECK_EQ(s.game_version, std::string("0.22.164"));
      if (std::string(c) == "capture-20261211-102730") {
        CHECK_EQ(s.species, std::string("Pteranodon"));
        CHECK_EQ(s.server_address, std::string("66.51.97.77"));
        CHECK_EQ(s.server_key(), std::string("addr:66.51.97.77"));
        CHECK(s.state == GameState::Playing);
      } else {
        CHECK(positions >= 600);
        CHECK(s.species.empty());
      }
    });
  }
}

static void tailer_tests() {
  run("partial lines, BOM, CR", [] {
    auto d = tmpdir();
    auto p = d + "/TheIsle.log";
    write(p, std::string("\xEF\xBB\xBF") + "Log file open, 12/11/26 10:24:59\r\nLogNetVersion: TheIsle 1.0,\r\nRich presence: x (steam_");
    LogTailer t(p);
    bool r;
    auto a = t.poll(r);
    CHECK(r);
    CHECK_EQ(a.size(), size_t(2));
    CHECK_EQ(a[0], std::string("Log file open, 12/11/26 10:24:59"));
    CHECK(t.poll(r).empty());
    append(p, "display=#TI_Loading)\r");
    CHECK(t.poll(r).empty());
    append(p, "\nnot interesting\r\n");
    auto b = t.poll(r);
    CHECK_EQ(b.size(), size_t(1));
    CHECK_EQ(b[0], std::string("Rich presence: x (steam_display=#TI_Loading)"));
  });
  run("new session log read from the top", [] {
    auto d = tmpdir();
    auto p = d + "/TheIsle.log";
    write(p, "Log file open, 12/11/26 10:00:00\r\nLogNetVersion: TheIsle 1.0,\r\n");
    LogTailer t(p);
    bool r;
    CHECK_EQ(t.poll(r).size(), size_t(2));
    std::rename(p.c_str(), (d + "/TheIsle-backup.log").c_str());
    CHECK(t.poll(r).empty());
    CHECK(!t.file_exists());
    write(p, "Log file open, 12/11/26 11:00:00\r\nLogNetVersion: TheIsle 2.0,\r\nLogNetVersion: TheIsle 3.0,\r\n");
    auto l = t.poll(r);
    CHECK(r);
    CHECK_EQ(l.size(), size_t(3));
    CHECK_EQ(l[0], std::string("Log file open, 12/11/26 11:00:00"));
  });
  run("slices lose nothing", [] {
    auto d = tmpdir();
    auto p = d + "/TheIsle.log";
    std::string all;
    for (int i = 0; i < 3000; i++) all += "[2026.12.11-15.26.55:375][1]LogNetVersion: TheIsle " + std::to_string(i) + ".0, ünï\r\n";
    write(p, all);
    LogTailer t(p, 7001);
    bool r;
    std::vector<std::string> got;
    int polls = 0;
    do { auto l = t.poll(r); got.insert(got.end(), l.begin(), l.end()); polls++; } while (t.more_available());
    CHECK(polls > 10);
    CHECK_EQ(got.size(), size_t(3000));
    CHECK_EQ(parse_line(got[2999]).text, std::string("2999.0"));
  });
}

static void ini_text_tests() {
  const auto& K = app_keys();
  run("add section at end, keep CRLF", [&] {
    auto r = ini_ensure_keys("[/Script/Engine.RendererSettings]\r\nr.Foo=1\r\n", kIniSection, K);
    CHECK_EQ(r.text, std::string("[/Script/Engine.RendererSettings]\r\nr.Foo=1\r\n\r\n[Core.Log]\r\nLogNetPlayerMovement=VeryVerbose\r\nLogPlayerController=Verbose\r\n"));
    CHECK(r.created_section);
  });
  run("add then remove gives back original", [&] {
    for (std::string before : {std::string(""), std::string("[A]\r\nx=1\r\n"), std::string("[A]\nx=1"), std::string("; c\r\n[B]\r\ny=2\r\n")}) {
      auto r = ini_ensure_keys(before, kIniSection, K);
      auto after = ini_remove_keys(r.text, kIniSection, K, r.created_section);
      auto trimr = [](std::string s) { while (!s.empty() && (s.back() == '\r' || s.back() == '\n')) s.pop_back(); return s; };
      CHECK_EQ(trimr(after), trimr(before));
    }
  });
  run("keep user's own lines and conflicting values", [&] {
    std::string before = "[Core.Log]\r\nLogNet=Warning\r\n\r\n[Other]\r\nz=1\r\n";
    auto r = ini_ensure_keys(before, kIniSection, K);
    CHECK_EQ(r.text, std::string("[Core.Log]\r\nLogNet=Warning\r\nLogNetPlayerMovement=VeryVerbose\r\nLogPlayerController=Verbose\r\n\r\n[Other]\r\nz=1\r\n"));
    CHECK_EQ(ini_remove_keys(r.text, kIniSection, K, false), before);
    auto c = ini_ensure_keys("[Core.Log]\r\nLogNetPlayerMovement=Log\r\n", kIniSection, K);
    CHECK_EQ(c.added.size(), size_t(1));
    CHECK_EQ(c.conflicting.size(), size_t(1));
    CHECK_EQ(ini_remove_keys(c.text, kIniSection, K, false), std::string("[Core.Log]\r\nLogNetPlayerMovement=Log\r\n"));
  });
  run("utf16 round trip", [] {
    std::string t = "[A]\r\nname=Überleben 🦖\r\n";
    auto b = ini_encode(t, IniEncoding::Utf16Le);
    CHECK(b[0] == 0xFF && b[1] == 0xFE);
    IniEncoding e;
    CHECK_EQ(ini_decode(b, e), t);
    CHECK(e == IniEncoding::Utf16Le);
  });
}

static std::vector<IniEntry> CORE() { IniPolicy p; p.keep_logs = -1; return desired_entries(p); }

static std::string mk_config(const std::string& root, const std::string& content, bool create = true) {
  make_dirs(root + "/Config/WindowsClient");
  std::string p = root + "/Config/WindowsClient/Engine.ini";
  if (create) write(p, content);
  return p;
}

static void ini_manager_tests() {
  run("apply backs up; remove restores exact bytes (BOM)", [] {
    auto d = tmpdir();
    std::string orig = std::string("\xEF\xBB\xBF") + "[/Script/Engine.Engine]\r\nbSmoothFrameRate=False\r\n";
    auto p = mk_config(d, orig);
    EngineIni ini(d + "/Config", d + "/backups");
    IniOwnership own;
    std::string err;
    CHECK(ini.sync(CORE(), own, err));
    CHECK(ini.status() == IniStatus::Applied);
    CHECK(read(p).find("[Core.Log]\r\nLogNetPlayerMovement=VeryVerbose\r\nLogPlayerController=Verbose\r\n") != std::string::npos);
    CHECK((unsigned char)read(p)[0] == 0xEF);
    CHECK_EQ(own.added.size(), size_t(2));
    CHECK_EQ(ini.list_backups(false).size(), size_t(1));
    CHECK_EQ(read(ini.list_backups(false)[0].path), orig);
    CHECK_EQ(read(ini.original_backup_path()), orig);
    CHECK(ini.sync({}, own, err));
    CHECK_EQ(read(p), orig);
    CHECK(own.added.empty());
  });
  run("created file is deleted again", [] {
    auto d = tmpdir();
    auto p = mk_config(d, "", false);
    EngineIni ini(d + "/Config", d + "/backups");
    IniOwnership own;
    std::string err;
    CHECK(ini.sync(CORE(), own, err));
    CHECK(own.created_file);
    CHECK(ini.sync({}, own, err));
    CHECK(!file_exists(p));
  });
  run("no config folder: nothing written", [] {
    auto d = tmpdir();
    EngineIni ini(d + "/Config", d + "/backups");
    IniOwnership own;
    std::string err;
    CHECK(ini.status() == IniStatus::NoConfigFolder);
    CHECK(!ini.sync(CORE(), own, err));
    CHECK(!dir_exists(d + "/Config"));
  });
  run("backups: same content once; newest 20 different plus original", [] {
    auto d = tmpdir();
    auto p = mk_config(d, "[A]\r\nx=original\r\n");
    EngineIni ini(d + "/Config", d + "/backups");
    std::string e;
    for (int i = 0; i < 30; i++) ini.backup(p, e);
    CHECK_EQ(ini.list_backups(false).size(), size_t(1));
    for (int i = 0; i < 25; i++) { write(p, "[A]\r\nx=" + std::to_string(i) + "\r\n"); ini.backup(p, e); }
    CHECK_EQ(ini.list_backups(false).size(), EngineIni::kMaxBackups);
    CHECK_EQ(read(ini.original_backup_path()), std::string("[A]\r\nx=original\r\n"));
    CHECK_EQ(ini.list_backups(true).size(), EngineIni::kMaxBackups + 1);
  });
  run("switching on and off keeps two backups", [] {
    auto d = tmpdir();
    auto p = mk_config(d, "[A]\r\nx=1\r\n");
    EngineIni ini(d + "/Config", d + "/backups");
    IniOwnership own;
    std::string err;
    for (int i = 0; i < 30; i++) { ini.sync(CORE(), own, err); ini.sync({}, own, err); }
    CHECK_EQ(ini.list_backups(false).size(), size_t(2));
    CHECK_EQ(read(p), std::string("[A]\r\nx=1\r\n"));
  });
  run("read-only: left alone, no backups, not retried every tick", [] {
    auto d = tmpdir();
    auto p = mk_config(d, "[A]\r\nx=1\r\n");
    chmod(p.c_str(), 0444);
    EngineIni ini(d + "/Config", d + "/backups");
    IniPolicy pol;
    IniOwnership own;
    IniCoordinator c(ini, pol, own);
    for (int i = 0; i < 10; i++) c.tick(false);
    CHECK(c.status() == IniStatus::NotApplied);
    CHECK(c.last_error().find("read-only") != std::string::npos);
    CHECK_EQ(read(p), std::string("[A]\r\nx=1\r\n"));
    CHECK(ini.list_backups(true).empty());
    CHECK(!file_exists(p + ".isle-companion.tmp"));
    chmod(p.c_str(), 0644);
    c.tick(false);
    CHECK(c.status() == IniStatus::Applied);
    CHECK(c.last_error().empty());
  });
  run("coordinator waits for the game and re-adds dropped lines", [] {
    auto d = tmpdir();
    auto p = mk_config(d, "[A]\r\nx=1\r\n");
    EngineIni ini(d + "/Config", d + "/backups");
    IniPolicy pol;
    IniOwnership own;
    IniCoordinator c(ini, pol, own);
    c.tick(true);
    CHECK(c.waiting_for_game_to_close());
    CHECK_EQ(read(p), std::string("[A]\r\nx=1\r\n"));
    c.tick(false);
    CHECK(c.status() == IniStatus::Applied);
    write(p, "[A]\r\nx=1\r\n");  // the game dropped them on exit
    c.tick(false);
    CHECK(c.status() == IniStatus::Applied);
    pol.logging_enabled = false;
    c.tick(true);
    CHECK(c.waiting_for_game_to_close());
    c.tick(false);
    CHECK_EQ(read(p), std::string("[A]\r\nx=1\r\n"));
  });
  run("only-while-app-runs removes at exit unless game running", [] {
    auto d = tmpdir();
    auto p = mk_config(d, "[A]\r\nx=1\r\n");
    EngineIni ini(d + "/Config", d + "/backups");
    IniPolicy pol;
    pol.only_while_app_runs = true;
    IniOwnership own;
    IniCoordinator c(ini, pol, own);
    c.tick(false);
    bool changed;
    CHECK(!c.on_exit(true, changed));
    CHECK(read(p).find("LogNetPlayerMovement") != std::string::npos);
    CHECK(c.on_exit(false, changed));
    CHECK_EQ(read(p), std::string("[A]\r\nx=1\r\n"));
  });
  run("restore puts a backup back after backing up current", [] {
    auto d = tmpdir();
    auto p = mk_config(d, "[A]\r\nx=1\r\n");
    EngineIni ini(d + "/Config", d + "/backups");
    IniOwnership own;
    std::string err;
    ini.sync(CORE(), own, err);
    auto first = ini.list_backups(false)[0].name;
    write(p, "damaged");
    CHECK(ini.restore(first, own, err));
    CHECK_EQ(read(p), std::string("[A]\r\nx=1\r\n"));
    CHECK(!ini.restore("../../etc/passwd", own, err));
  });
}

static void review_fix_tests() {
  run("a backup that cannot be saved stops the change", [] {
    auto d = tmpdir();
    auto p = mk_config(d, "[A]\r\nx=1\r\n");
    write(d + "/backups", "this is a file, so the backup folder cannot be created");
    EngineIni ini(d + "/Config", d + "/backups");
    IniOwnership own;
    std::string err;
    CHECK(!ini.sync(CORE(), own, err));
    CHECK(!err.empty());
    CHECK_EQ(read(p), std::string("[A]\r\nx=1\r\n"));
    CHECK(own.added.empty());
  });
  run("restore accepts only names from the backup list", [] {
    auto d = tmpdir();
    auto p = mk_config(d, "[A]\r\nx=1\r\n");
    EngineIni ini(d + "/Config", d + "/backups");
    IniOwnership own;
    std::string err;
    ini.sync(CORE(), own, err);
    write(d + "/backups/NUL", "x");
    CHECK(!ini.restore("NUL", own, err));
    CHECK(!ini.restore("Engine-x.ini:stream", own, err));
    CHECK(!ini.restore("../Config/WindowsClient/Engine.ini", own, err));
    CHECK(ini.restore("Engine-original.ini", own, err));
    CHECK_EQ(read(p), std::string("[A]\r\nx=1\r\n"));
  });
  run("restoring a copy with the log lines keeps them ours, so logging off removes them", [] {
    auto d = tmpdir();
    const std::string orig = "[A]\r\nx=1\r\n";
    auto p = mk_config(d, orig);
    EngineIni ini(d + "/Config", d + "/backups");
    IniOwnership own;
    std::string err;
    IniPolicy on;
    on.logging_enabled = true;
    CHECK(ini.sync(desired_entries(on), own, err));
    const std::string with = read(p);
    CHECK(ini.sync({}, own, err));                       // logging off: the copy kept now has the lines
    CHECK_EQ(read(p), orig);
    std::string name;
    for (const auto& b : ini.list_backups(false)) if (read(b.path) == with) name = b.name;
    CHECK(!name.empty());
    CHECK(ini.restore(name, own, err));
    CHECK_EQ(read(p), with);
    CHECK(!ini.in_sync({}, own));                        // the app knows the lines are its own ...
    CHECK(ini.sync({}, own, err));
    CHECK_EQ(read(p), orig);                             // ... and takes them out
  });
  run("restoring does not claim lines the player had before the app", [] {
    auto d = tmpdir();
    std::string mine = "[Core.Log]\r\n";
    for (const auto& kv : app_keys()) mine += kv.first + "=" + kv.second + "\r\n";
    auto p = mk_config(d, mine);
    EngineIni ini(d + "/Config", d + "/backups");
    IniOwnership own;
    std::string err;
    CHECK(ini.backup(p, err));
    CHECK(ini.restore("Engine-original.ini", own, err));
    CHECK(own.added.empty());
    for (const auto& b : ini.list_backups(false)) { CHECK(ini.restore(b.name, own, err)); CHECK(own.added.empty()); break; }
    CHECK(ini.sync({}, own, err));
    CHECK_EQ(read(p), mine);
  });
  run("only Evrima is supported: Legacy is recognised by its program and its engine", [] {
    const std::string ev = "TheIsleClient-Win64-Shipping.exe";
    CHECK(!is_other_isle(ev, ev));
    CHECK(!is_other_isle("theisleclient-win64-shipping.EXE", ev));
    CHECK(is_other_isle("TheIsle-Win64-Shipping.exe", ev));
    CHECK(!is_other_isle("TheIsle.exe", ev));                        // the starter both versions have
    CHECK(!is_other_isle("TheIsleServer-Win64-Shipping.exe", ev));   // a dedicated server on this PC
    CHECK(!is_other_isle("IsleCompanion.exe", ev));
    Session s;
    CHECK(!s.legacy());
    s.apply(parse_line("LogInit: Engine Version: 5.6.0-0+UE5"));
    CHECK_EQ(s.engine, std::string("5.6.0"));
    CHECK(!s.legacy());
    s.apply(parse_line("LogInit: Engine Version: 4.21.2-0+UE4"));
    CHECK(s.legacy());
    s.apply(parse_line("Log file open, 12/12/26 11:00:00"));         // a new start: not known yet
    CHECK(!s.legacy());
  });
  run("the game's own log says whether positions are on", [] {
    Session s;
    auto feed = [&](const char* l) { CHECK(may_matter(l)); s.apply(parse_line(l)); };
    feed("Log file open, 12/11/26 10:00:00");
    feed("LogHAL: Log category LogPlayerController verbosity has been raised to Verbose.");
    CHECK(!s.logging_on);
    feed("LogHAL: Log category LogNetPlayerMovement verbosity has been raised to VeryVerbose.");
    CHECK(s.logging_on);
    CHECK(s.session_json().find("\"loggingOn\":true") != std::string::npos);
    feed("Log file open, 12/11/26 11:00:00");                // the next game start has to say it again
    CHECK(!s.logging_on);
  });
  run("menu or chat open follows the mouse capture lines", [] {
    Session s;
    auto feed = [&](const char* l) { CHECK(may_matter(l)); s.apply(parse_line(l)); };
    const std::string p = "[2026.12.11-13.08.31:258][150]LogViewport: Display: Viewport MouseCaptureMode Changed, ";
    CHECK(!s.menu_open);
    feed((p + "NoCapture -> CapturePermanently").c_str());                  // spawned
    feed((p + "CapturePermanently -> CaptureDuringMouseDown").c_str());
    feed((p + "CaptureDuringMouseDown -> CapturePermanently").c_str());
    CHECK(!s.menu_open);
    feed((p + "CapturePermanently -> NoCapture").c_str());                  // opened: three lines
    CHECK(s.menu_open);
    feed((p + "NoCapture -> CaptureDuringMouseDown").c_str());
    feed((p + "CaptureDuringMouseDown -> NoCapture").c_str());
    CHECK(s.menu_open);
    feed((p + "NoCapture -> CapturePermanently").c_str());                  // closed
    CHECK(!s.menu_open);
    feed((p + "CapturePermanently -> NoCapture").c_str());
    feed("[2026.12.11-13.09.31:258][150]LogTheIsleSteam: Rich presence: Viewing Apollo Terminal (steam_display=#TI_MainMenu)");
    CHECK(!s.menu_open);
  });
  run("the in-game view reads the same on every resolution", [] {
    auto near = [](double a, double b) { return std::abs(a - b) < 0.01; };
    CHECK(near(game_view_zoom(1920, 1080, 96, 100), 1.0));
    CHECK(near(game_view_zoom(2560, 1440, 96, 100), 1.333));
    CHECK(near(game_view_zoom(3840, 2160, 96, 100), 2.0));
    CHECK(near(game_view_zoom(3840, 2160, 144, 100), 1.333));   // Windows at 150% already enlarges by 1.5
    CHECK(near(game_view_zoom(3440, 1440, 96, 100), 1.333));    // ultrawide: by height
    CHECK(near(game_view_zoom(5120, 1440, 96, 100), 1.333));
    CHECK(near(game_view_zoom(1280, 720, 96, 100), 0.9));       // small screens: not shrunk further
    CHECK(near(game_view_zoom(1280, 1024, 96, 100), 0.9));
    CHECK(near(game_view_zoom(2880, 2160, 96, 100), 1.8));      // 4:3: by width
    CHECK(near(game_view_zoom(1920, 1080, 96, 120), 1.2));
    CHECK(near(game_view_zoom(1920, 1080, 0, 100), 1.0));
  });
  run("the session message stays the same while only positions arrive", [] {
    Session s;
    s.position_count = 5;
    auto a = s.session_json(false);
    s.position_count = 6;
    CHECK_EQ(s.session_json(false), a);
    CHECK(s.session_json() != a);
    s.position_count = 0;
    CHECK(s.session_json(false) != a);                   // "no positions at all" is still told
  });
  run("invalid UTF-8 becomes U+FFFD in JSON", [] {
    std::string bad = "ok \xC3\x28 end \xFF";
    auto j = json_escape(bad);
    CHECK_EQ(j, std::string("\"ok \xEF\xBF\xBD( end \xEF\xBF\xBD\""));
    CHECK_EQ(json_escape("Überleben 🦖"), std::string("\"Überleben 🦖\""));
  });
}

static void keep_logs_tests() {
  run("keep-logs line added, changed, and everything removed again exactly", [] {
    auto d = tmpdir();
    std::string orig = "[/Script/Engine.Engine]\r\nbSmoothFrameRate=False\r\n";
    auto p = mk_config(d, orig);
    EngineIni ini(d + "/Config", d + "/backups");
    IniPolicy pol;  // keep_logs = 1 by default (owner 2026-12-11)
    IniOwnership own;
    std::string err;
    CHECK(!ini.in_sync(desired_entries(pol), own));
    CHECK(ini.sync(desired_entries(pol), own, err));
    CHECK(ini.in_sync(desired_entries(pol), own));
    CHECK(read(p).find("[LogFiles]\r\nMaxLogFilesOnDisk=1\r\n") != std::string::npos);
    CHECK(read(p).find("[Core.Log]\r\nLogNetPlayerMovement=VeryVerbose\r\nLogPlayerController=Verbose\r\n") != std::string::npos);
    CHECK_EQ(ini.current_int("LogFiles", "MaxLogFilesOnDisk"), 1);
    CHECK_EQ(own.added.size(), size_t(3));
    pol.keep_logs = 5;
    CHECK(!ini.in_sync(desired_entries(pol), own));
    CHECK(ini.sync(desired_entries(pol), own, err));
    CHECK_EQ(ini.current_int("LogFiles", "MaxLogFilesOnDisk"), 5);
    CHECK(read(p).find("MaxLogFilesOnDisk=1") == std::string::npos);
    pol.keep_logs = -1;  // back to the game's default: our line goes, the log lines stay
    CHECK(ini.sync(desired_entries(pol), own, err));
    CHECK(read(p).find("LogFiles") == std::string::npos);
    CHECK(ini.status() == IniStatus::Applied);
    pol.logging_enabled = false;
    CHECK(ini.sync(desired_entries(pol), own, err));
    CHECK_EQ(read(p), orig);
    CHECK(own.added.empty());
  });
  run("the user's own MaxLogFilesOnDisk is left alone", [] {
    auto d = tmpdir();
    std::string orig = "[LogFiles]\r\nMaxLogFilesOnDisk=20\r\nPurgeLogsDays=1\r\n";
    auto p = mk_config(d, orig);
    EngineIni ini(d + "/Config", d + "/backups");
    IniPolicy pol;
    IniOwnership own;
    std::string err;
    CHECK(ini.sync(desired_entries(pol), own, err));
    CHECK(ini.in_sync(desired_entries(pol), own));
    CHECK_EQ(ini.current_int("LogFiles", "MaxLogFilesOnDisk"), 20);
    CHECK_EQ(own.added.size(), size_t(2));  // only the two [Core.Log] lines are ours
    pol.logging_enabled = false;
    CHECK(ini.sync(desired_entries(pol), own, err));
    CHECK_EQ(read(p), orig);
  });
  run("coordinator re-adds a dropped keep-logs line", [] {
    auto d = tmpdir();
    auto p = mk_config(d, "[A]\r\nx=1\r\n");
    EngineIni ini(d + "/Config", d + "/backups");
    IniPolicy pol;
    IniOwnership own;
    IniCoordinator c(ini, pol, own);
    c.tick(false);
    CHECK_EQ(ini.current_int("LogFiles", "MaxLogFilesOnDisk"), 1);
    std::string t = read(p);
    t.erase(t.find("[LogFiles]"));  // the game dropped the section on exit
    write(p, t);
    c.tick(false);
    CHECK_EQ(ini.current_int("LogFiles", "MaxLogFilesOnDisk"), 1);
  });
}

static void settings_tests() {
  run("settings round trip and damaged file", [] {
    auto d = tmpdir();
    SettingsStore st(d);
    Settings s = st.load();
    CHECK(st.first_run());
    s.policy.only_while_app_runs = true;
    s.ini.added = {{"Core.Log", "LogNetPlayerMovement", "VeryVerbose"}, {"LogFiles", "MaxLogFilesOnDisk", "3"}};
    s.ini.created_sections = {"LogFiles"};
    s.policy.keep_logs = 5;
    s.ini.applied_at_local = "2026-12-11 10:00:00";
    CHECK(st.save(s));
    SettingsStore st2(d);
    Settings b = st2.load();
    CHECK(!st2.first_run());
    CHECK(b.policy.only_while_app_runs);
    CHECK_EQ(b.ini.added.size(), size_t(2));
    CHECK_EQ(b.ini.added[1].value, std::string("3"));
    CHECK_EQ(b.ini.created_sections.size(), size_t(1));
    CHECK_EQ(b.policy.keep_logs, 5);
    CHECK_EQ(b.ini.applied_at_local, std::string("2026-12-11 10:00:00"));
    write(d + "/settings.json", "{ not json");
    SettingsStore st3(d);
    Settings c = st3.load();
    CHECK(st3.first_run());
    CHECK(c.policy.logging_enabled);
    CHECK(file_exists(d + "/settings.json.damaged"));
  });
  run("the retired WPF app's record (AddedKeys) is no longer read; the rest of that file still is", [] {
    auto d = tmpdir();
    write(d + "/settings.json", "\xEF\xBB\xBF{\n  \"LoggingMode\": \"OnlyWhileAppRuns\",\n  \"LoggingEnabled\": true,\n  \"Ini\": {\"AddedKeys\": [\"LogNetPlayerMovement\", \"LogPlayerController\"], \"CreatedSection\": true, \"CreatedFile\": false, \"IniPath\": \"C:\\\\x\\\\Engine.ini\", \"AppliedAtLocal\": \"2026-12-11T10:00:00-05:00\"},\n  \"Maps\": {}\n}");
    SettingsStore st(d);
    Settings s = st.load();
    CHECK(!st.first_run());
    CHECK(s.policy.only_while_app_runs);
    CHECK(s.ini.added.empty());
    CHECK(s.ini.created_sections.empty());
    CHECK_EQ(s.ini.ini_path, std::string("C:\\x\\Engine.ini"));
    // The mini-map's old default (70) is no longer moved to 85 on load: every version since then saved 85 already.
    write(d + "/settings.json", "{\"OverlayOpacity\": 70}");
    CHECK_EQ(SettingsStore(d).load().overlay_opacity, 70);
    CHECK(read(d + "/settings.json").find("OverlayOpacityChosen") == std::string::npos);
    SettingsStore st2(d);
    Settings t = st2.load();
    CHECK(st2.save(t));
    CHECK(read(d + "/settings.json").find("OverlayOpacityChosen") == std::string::npos);
  });
  run("controls: new keys start unset, old files keep their keys", [] {
    auto d = tmpdir();
    write(d + "/settings.json", "{\"GameViewKey\": 119, \"OverlayKey\": 77, \"LoggingEnabled\": true}");
    SettingsStore st(d);
    Settings s = st.load();
    CHECK_EQ(s.game_key, 119);
    CHECK_EQ(s.game_mods, 0);
    CHECK_EQ(s.overlay_key, 77);
    CHECK_EQ(s.ptt_key, 5);
    CHECK_EQ(s.mute_key + s.mark_key + s.map_key + s.journal_key, 0);
    Settings fresh;
    CHECK_EQ(fresh.game_key, 0x78);
    CHECK_EQ(fresh.mute_key + fresh.mark_key + fresh.map_key + fresh.journal_key, 0);
  });
  run("controls: keys round trip through settings.json", [] {
    auto d = tmpdir();
    SettingsStore st(d);
    Settings s = st.load();
    CHECK(set_key(s, "mute", 0x06, kModCtrl).error.empty());           // mouse button 5 (no modifiers kept)
    CHECK(set_key(s, "mark", 'M', kModCtrl).error.empty());            // Ctrl+M
    CHECK(!set_key(s, "map", 0x06, 0).error.empty());                  // opening the view needs a key, not a mouse button
    CHECK(set_key(s, "map", 0x74, 0).error.empty());                   // F5
    CHECK(set_key(s, "journal", 'J', kModAlt | kModShift).error.empty());
    CHECK(set_key(s, "ptt", 0x56, kModCtrl).error.empty());            // V, no modifiers for a held key
    CHECK(set_key(s, "gameView", 0x77, kModCtrl).error.empty());       // Ctrl+F8
    CHECK(set_key(s, "overlay", 0x04, 0).error.empty());               // middle mouse, as the old picker allowed
    CHECK(st.save(s));
    std::string text = read(d + "/settings.json");
    CHECK(text.find("\"MuteKey\":6") != std::string::npos);
    CHECK(text.find("\"GameViewKey\":119") != std::string::npos);
    SettingsStore st2(d);
    Settings b = st2.load();
    CHECK_EQ(b.mute_key, 6);
    CHECK_EQ(b.mute_mods, 0);
    CHECK_EQ(b.mark_key, int('M'));
    CHECK_EQ(b.mark_mods, kModCtrl);
    CHECK_EQ(b.map_key, 0x74);
    CHECK_EQ(b.map_mods, 0);
    CHECK_EQ(b.journal_key, int('J'));
    CHECK_EQ(b.journal_mods, kModAlt | kModShift);
    CHECK_EQ(b.ptt_key, 0x56);
    CHECK_EQ(b.game_key, 0x77);
    CHECK_EQ(b.game_mods, kModCtrl);
    CHECK_EQ(b.overlay_key, 4);
    CHECK_EQ(b.overlay_mods, 0);
    CHECK(set_key(b, "mute", 0, 0).error.empty());                     // Clear
    CHECK(st2.save(b));
    SettingsStore st3(d);
    CHECK_EQ(st3.load().mute_key, 0);
  });
  run("controls: a key used by another action is refused, naming it", [] {
    Settings s;   // F9 opens the app over the game, mouse button 4 is push-to-talk
    auto r = set_key(s, "mute", 0x78, 0);
    CHECK_EQ(r.conflict, int(KeyAction::GameView));
    CHECK_EQ(r.error, std::string("Already used by Open the app over the game."));
    CHECK_EQ(s.mute_key, 0);                                            // nothing changed
    r = set_key(s, "mark", 0x05, 0);
    CHECK_EQ(r.conflict, int(KeyAction::PushToTalk));
    CHECK(r.error.find("Push-to-talk") != std::string::npos);
    CHECK(set_key(s, "mute", 'M', kModCtrl).error.empty());
    CHECK_EQ(set_key(s, "mark", 'M', kModCtrl).conflict, int(KeyAction::Mute));   // same key, same modifiers
    CHECK_EQ(set_key(s, "mark", 'M', 0).conflict, int(KeyAction::Mute));          // the bare key answers with Ctrl held
    CHECK(set_key(s, "mark", 'M', kModAlt).error.empty());                         // Alt+M is another key
    CHECK(set_key(s, "mute", 'M', kModCtrl).error.empty());                        // its own key again is fine
    CHECK_EQ(set_key(s, "gameView", 'M', kModAlt).conflict, int(KeyAction::Mark)); // old fields are checked too
    CHECK_EQ(s.game_key, 0x78);
    CHECK(set_key(s, "ptt", 0, 0).error.empty());                                  // cleared push-to-talk frees mouse 4
    CHECK(set_key(s, "mark", 0x05, 0).error.empty());
    CHECK_EQ(set_key(s, "overlay", 0x05, 0).conflict, int(KeyAction::Mark));
  });
  run("controls: names and keys are checked", [] {
    Settings s;
    CHECK_EQ(set_key(s, "jump", 'J', 0).error, std::string("Unknown action."));
    CHECK(!set_key(s, "mute", 300, 0).error.empty());
    CHECK(!set_key(s, "mute", -1, 0).error.empty());
    CHECK(!set_key(s, "mute", 'J', 8).error.empty());                  // only Ctrl, Shift, Alt
    CHECK(!set_key(s, "mute", 0x01, 0).error.empty());                 // left mouse button
    CHECK(!set_key(s, "mute", 0x04, 0).error.empty());                 // middle mouse: only the old mini-map / voice pickers
    CHECK(!set_key(s, "mute", 0x1B, 0).error.empty());                 // Esc is fixed
    CHECK(!set_key(s, "mute", 0x7B, 0).error.empty());                 // F12 cannot be registered
    CHECK(!set_key(s, "mute", 0x73, kModAlt).error.empty());           // Alt+F4
    CHECK(!set_key(s, "mute", 0x11, 0).error.empty());                 // Ctrl alone
    CHECK(set_key(s, "ptt", 0xA2, 0).error.empty());                   // ... but fine to hold for push-to-talk
    CHECK(set_key(s, "overlay", 0x7B, 0).error.empty());               // F12 is read, not registered, for the mini-map
    CHECK_EQ(s.mute_key, 0);
    CHECK(key_types_text('M', 0));
    CHECK(key_types_text('M', kModShift));
    CHECK(!key_types_text('M', kModCtrl));
    CHECK(!key_types_text(0x78, 0));
    KeyAction a;
    CHECK(key_action_from_name("journal", a) && a == KeyAction::Journal);
    CHECK_EQ(std::string(key_action_name(KeyAction::PushToTalk)), std::string("ptt"));
  });
  run("controls: a hand-edited file with clashing or bad keys", [] {
    auto d = tmpdir();
    write(d + "/settings.json", "{\"GameViewKey\": 120, \"MuteKey\": 120, \"MarkKey\": 77, \"MapKey\": 77, \"JournalKey\": 27,"
                                " \"PushToTalkKey\": 999, \"MarkKeyMods\": 2, \"MapKeyMods\": 2}");
    SettingsStore st(d);
    Settings s = st.load();
    CHECK_EQ(s.game_key, 120);
    CHECK_EQ(s.mute_key, 0);       // F9 belongs to the in-game view
    CHECK_EQ(s.mark_key, 77);
    CHECK_EQ(s.mark_mods, kModCtrl);
    CHECK_EQ(s.map_key, 0);        // Ctrl+M belongs to Mark
    CHECK_EQ(s.journal_key, 0);    // Esc cannot be used
    CHECK_EQ(s.ptt_key, 0);        // out of range
  });
  run("streamer mode: hide from capture is off at first and kept through settings.json", [] {
    CHECK(!Settings().streamer_capture);
    auto d = tmpdir();
    write(d + "/settings.json", "{\"GameViewKey\": 120, \"LoggingEnabled\": true}");   // a file from before streamer mode
    SettingsStore st(d);
    Settings s = st.load();
    CHECK(!s.streamer_capture);
    s.streamer_capture = true;
    CHECK(st.save(s));
    CHECK(read(d + "/settings.json").find("\"StreamerCapture\":true") != std::string::npos);
    SettingsStore st2(d);
    Settings b = st2.load();
    CHECK(b.streamer_capture);
    CHECK_EQ(b.game_key, 120);
    b.streamer_capture = false;
    CHECK(st2.save(b));
    SettingsStore st3(d);
    CHECK(!st3.load().streamer_capture);
  });
  run("json writer escapes", [] {
    JsonWriter w;
    w.begin_object().kv("a", "q\"\\\n").key("n").null().key("arr").begin_array().value(1).value(true).end_array().end_object();
    CHECK_EQ(w.str(), std::string("{\"a\":\"q\\\"\\\\\\n\",\"n\":null,\"arr\":[1,true]}"));
    JsonValue v;
    CHECK(json_parse(w.str(), v));
    CHECK_EQ(v.get_string("a"), std::string("q\"\\\n"));
  });
}

// Placement of the mini-map and the in-game view, and when the mini-map shows (setups review 2026-12-12).
static void placement_tests() {
  run("mini-map size follows the game's height, not Windows' scaling", [] {
    struct Case { int w, h, dpi, want_px; };
    // Setting 260 means 260 pixels on a 1080-line game view, at any monitor size and any Windows scaling.
    for (const Case& c : {Case{1366, 768, 96, 185}, Case{1920, 1080, 96, 260}, Case{2560, 1440, 96, 347},
                          Case{3840, 2160, 144, 520}, Case{3440, 1440, 96, 347}, Case{1920, 1080, 120, 260}}) {
      Rect area{0, 0, c.w, c.h};
      OverlayBox b = overlay_box(0, 260, c.dpi, area, c.h);
      CHECK_EQ(b.map_px, c.want_px);
      CHECK_EQ(b.map_css, static_cast<int>(std::lround(c.want_px * 96.0 / c.dpi)));   // what the page is told
      CHECK_EQ(b.w, b.map_px + static_cast<int>(std::lround(200 * c.dpi / 96.0)));    // names beside it follow scaling
    }
    // The player's setting stays a relative size: 200 and 340 on a 1440-line game.
    CHECK_EQ(overlay_box(0, 200, 96, Rect{0, 0, 2560, 1440}, 1440).map_px, 267);
    CHECK_EQ(overlay_box(0, 340, 96, Rect{0, 0, 2560, 1440}, 1440).map_px, 453);
    // The largest setting (480) stays below half the view's height; a larger hand-edited value is held there ...
    CHECK_EQ(overlay_box(0, 480, 96, Rect{0, 0, 3000, 768}, 768).map_px, 341);
    CHECK_EQ(overlay_box(0, 600, 96, Rect{0, 0, 3000, 768}, 768).map_px, 384);
    // ... and never below the readable minimum (120 CSS pixels).
    CHECK_EQ(overlay_box(0, 200, 96, Rect{0, 0, 800, 480}, 480).map_px, 120);
    CHECK_EQ(overlay_box(0, 200, 192, Rect{0, 0, 1600, 600}, 600).map_px, 240);
  });
  run("mini-map shrinks to fit a small game window instead of jumping to the screen corner", [] {
    // 4K at 200 %, game windowed at 1280x720 at (100, 50), size 340: the old fixed box (824 px high) did not fit.
    Rect game{100, 50, 1380, 770};
    OverlayBox b = overlay_box(2, 340, 192, game, 720);
    CHECK(b.h + 64 <= game.height());
    CHECK(b.x >= game.left && b.x + b.w <= game.right && b.y >= game.top && b.y + b.h <= game.bottom);
    CHECK_EQ(b.x, 100 + 56);                       // bottom-left corner of the game, not of the screen
    CHECK_EQ(b.y + b.h, 770 - 56);
    // A narrow window: the names' strip still fits beside the map.
    Rect narrow{0, 0, 400, 900};
    OverlayBox n = overlay_box(1, 340, 96, narrow, 900);
    CHECK_EQ(n.map_px, 400 - 200 - 56);
    CHECK_EQ(n.map_css, 144);                   // the shrunk size goes to the page
    CHECK_EQ(n.x, 400 - n.w - 28);
    // Too small even for the minimum: the minimum, still in the game's corner.
    OverlayBox t = overlay_box(0, 260, 96, Rect{500, 500, 800, 700}, 200);
    CHECK_EQ(t.map_px, 120);
    CHECK_EQ(t.x, 528);
    CHECK_EQ(t.y, 528);
  });
  run("game area: cut to the monitor, fallback when there is nothing usable", [] {
    Rect mon{0, 0, 1920, 1080}, work{0, 0, 1920, 1040};
    Rect off{1500, 600, 2780, 1320};             // a 1280x720 window hanging off the bottom right
    Rect a = game_area(&off, mon, work, 0, 0);
    CHECK_EQ(a.left, 1500); CHECK_EQ(a.top, 600); CHECK_EQ(a.right, 1920); CHECK_EQ(a.bottom, 1080);
    Rect v = game_area(&off, mon, mon, 480, 320);  // the in-game view: what is left is 420 wide, too small
    CHECK_EQ(v.right, 1920); CHECK_EQ(v.left, 0);
    Rect gone{2000, 0, 2600, 400};                // entirely on another (missing) screen
    CHECK_EQ(game_area(&gone, mon, work, 0, 0).bottom, 1040);
    CHECK_EQ(game_area(nullptr, mon, work, 0, 0).bottom, 1040);   // no game window: the work area (taskbar kept clear)
    Rect x;
    CHECK(!rect_intersect(Rect{0, 0, 10, 10}, Rect{10, 0, 20, 10}, x));
    CHECK(x.empty());
  });
  run("mini-map shows only over a visible game in front", [] {
    OverlayInputs in;
    in.enabled = in.game_running = in.on_server = true;
    CHECK(overlay_should_show(in));
    OverlayInputs c = in; c.covered = true;
    CHECK(!overlay_should_show(c));               // another program is in front over it
    OverlayInputs m = in; m.game_minimized = true;
    CHECK(!overlay_should_show(m));               // the game is minimized: not on the desktop
    m.preview = true;
    CHECK(overlay_should_show(m));                // the Settings preview still shows
    OverlayInputs e = in; e.exclusive = true;
    CHECK(!overlay_should_show(e));
    OverlayInputs q = m; q.quitting = true;
    CHECK(!overlay_should_show(q));
  });
  run("a menu is seen from the pointer at once, the log as the fallback", [] {
    MenuSense m;
    CHECK(!menu_open_now(m, false, true, true, 0.0));    // not yet seen hidden in play: the log
    CHECK(!menu_open_now(m, false, false, true, 1.0));   // playing, pointer hidden: trusted from now on
    CHECK(menu_open_now(m, false, true, true, 2.0));     // a menu opened: at once, the log not written yet
    CHECK(menu_open_now(m, true, true, true, 2.4));      // the log caught up
    CHECK(!menu_open_now(m, true, false, true, 3.0));    // closed: at once
    CHECK(!menu_open_now(m, false, false, true, 3.3));
    CHECK(menu_open_now(m, true, true, false, 4.0));     // another window in front: the log only
    CHECK(!menu_open_now(m, false, true, false, 4.1));
    // The pointer shows while the log says play, too long: the log only, for the rest of the session.
    CHECK(menu_open_now(m, false, true, true, 5.0));
    CHECK(menu_open_now(m, false, true, true, 7.9));
    CHECK(!menu_open_now(m, false, true, true, 8.0));
    CHECK(m.distrusted);
    CHECK(!menu_open_now(m, false, true, true, 9.0));
    CHECK(menu_open_now(m, true, false, true, 9.5));     // the log decides
    MenuSense n;                                         // the game never hides the pointer: never trusted
    CHECK(!menu_open_now(n, false, true, true, 0.0));
    CHECK(!menu_open_now(n, false, true, true, 1.0));
    CHECK(menu_open_now(n, true, true, true, 1.5));
  });
  run("a reused process id is not taken for the game", [] {
    int lookups = 0;
    std::string name = "TheIsleClient-Win64-Shipping.exe";
    auto exe_of = [&](unsigned) { lookups++; return name; };
    unsigned cached = 0;
    CHECK(front_is_game(4242, 1, true, cached, exe_of, "theisleclient-win64-shipping.exe"));
    CHECK_EQ(cached, 4242u);
    CHECK(front_is_game(4242, 1, true, cached, exe_of, "TheIsleClient-Win64-Shipping.exe"));
    CHECK_EQ(lookups, 1);                         // remembered
    CHECK(!front_is_game(4242, 1, false, cached, exe_of, "TheIsleClient-Win64-Shipping.exe"));
    CHECK_EQ(cached, 0u);                         // the game ended: forgotten
    name = "Discord.exe";                         // Windows gave 4242 to another program
    CHECK(!front_is_game(4242, 1, true, cached, exe_of, "TheIsleClient-Win64-Shipping.exe"));
    CHECK(!front_is_game(1, 1, true, cached, exe_of, "Discord.exe"));   // our own window never counts
  });
  run("window mode read from GameUserSettings.ini", [] {
    CHECK_EQ(fullscreen_mode_from_text("[/Script/Engine.GameUserSettings]\r\nbUseVSync=False\r\nFullscreenMode=0\r\nLastConfirmedFullscreenMode=0\r\n"), 0);
    CHECK_EQ(fullscreen_mode_from_text("[/Script/Engine.GameUserSettings]\nFullscreenMode=1\n"), 1);
    CHECK_EQ(fullscreen_mode_from_text("[/Script/Engine.GameUserSettings]\nFullscreenMode = 2 \n"), 2);
    CHECK_EQ(fullscreen_mode_from_text("[ScalabilityGroups]\nFullscreenMode=0\n"), -1);
    CHECK_EQ(fullscreen_mode_from_text("[/Script/Engine.GameUserSettings]\nFullscreenMode=7\n"), -1);
    auto d = tmpdir();
    CHECK_EQ(fullscreen_mode_in_file(d + "/GameUserSettings.ini"), -1);   // no file
    std::string utf16 = "\xFF\xFE";
    for (char ch : std::string("[/Script/Engine.GameUserSettings]\r\nFullscreenMode=0\r\n")) { utf16 += ch; utf16 += '\0'; }
    write(d + "/GameUserSettings.ini", utf16);
    CHECK_EQ(fullscreen_mode_in_file(d + "/GameUserSettings.ini"), 0);
  });
}

// ---------------- security audit 2026-12-12 ----------------
static std::vector<unsigned char> unhex(const std::string& h) {
  std::vector<unsigned char> v;
  for (size_t i = 0; i + 1 < h.size(); i += 2) v.push_back(static_cast<unsigned char>(std::stoi(h.substr(i, 2), nullptr, 16)));
  return v;
}
static std::string b64(const std::vector<unsigned char>& d) {
  static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string o;
  for (size_t i = 0; i < d.size(); i += 3) {
    unsigned n = d[i] << 16 | (i + 1 < d.size() ? d[i + 1] << 8 : 0) | (i + 2 < d.size() ? d[i + 2] : 0);
    o += t[n >> 18 & 63];
    o += t[n >> 12 & 63];
    o += i + 1 < d.size() ? t[n >> 6 & 63] : '=';
    o += i + 2 < d.size() ? t[n & 63] : '=';
  }
  return o;
}
// RFC 8032 section 7.1, tests 1 to 3 (checked against Python's cryptography package when they were copied in).
struct Rfc8032 { const char *sk, *pk, *msg, *sig; };
static const Rfc8032 kRfc[] = {
    {"9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60", "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", "",
     "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b"},
    {"4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb", "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c", "72",
     "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00"},
    {"c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7", "fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025", "af82",
     "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a"},
};
// The test key pair: RFC 8032 test 1 (a published key, never used for anything real). Signs with TweetNaCl; no key is made.
static std::string test_sign(const std::string& bytes) {
  std::vector<unsigned char> sk = unhex(std::string(kRfc[0].sk) + kRfc[0].pk);   // TweetNaCl's secret key: seed, then public key
  std::vector<unsigned char> sm(bytes.size() + 64);
  unsigned long long n = 0;
  crypto_sign(sm.data(), &n, reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size(), sk.data());
  return b64(std::vector<unsigned char>(sm.begin(), sm.begin() + 64));
}
static const std::string kSha = "4d3bf7f9aa31f0c5e5d1c0b6c9f2a3e4b5c6d7e8f9a0b1c2d3e4f5a6b7c8d9e0";
static std::string manifest(const std::string& ver, const std::string& sha = kSha) {
  return "{\"version\":\"" + ver + "\",\"sha256\":\"" + sha + "\",\"minimum\":\"0.3.17\"}\n";
}

static void update_tests() {
  run("ed25519: RFC 8032 test vectors verify", [] {
    for (const auto& v : kRfc) {
      auto pk = unhex(v.pk), msg = unhex(v.msg), sig = unhex(v.sig);
      CHECK(ed25519_verify(pk.data(), msg.data(), msg.size(), sig.data()));
    }
  });
  run("ed25519: a changed signature, message or key fails", [] {
    const auto& v = kRfc[2];
    auto pk = unhex(v.pk), msg = unhex(v.msg), sig = unhex(v.sig);
    for (size_t i : {size_t(0), size_t(31), size_t(32), size_t(63)}) {
      auto bad = sig;
      bad[i] ^= 1;
      CHECK(!ed25519_verify(pk.data(), msg.data(), msg.size(), bad.data()));
    }
    auto m2 = msg;
    m2[0] ^= 0x80;
    CHECK(!ed25519_verify(pk.data(), m2.data(), m2.size(), sig.data()));
    CHECK(!ed25519_verify(pk.data(), msg.data(), 1, sig.data()));                   // shorter message
    auto other = unhex(kRfc[1].pk);
    CHECK(!ed25519_verify(other.data(), msg.data(), msg.size(), sig.data()));
    CHECK(!ed25519_verify(kUpdatePublicKey, msg.data(), msg.size(), sig.data()));
  });
  run("ed25519: S + L (the same signature written differently) is refused", [] {
    const auto& v = kRfc[1];
    auto pk = unhex(v.pk), msg = unhex(v.msg), sig = unhex(v.sig);
    const unsigned char L[32] = {0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
                                 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x10};
    unsigned carry = 0;
    for (int i = 0; i < 32; i++) {
      unsigned x = sig[32 + i] + L[i] + carry;
      sig[32 + i] = static_cast<unsigned char>(x);
      carry = x >> 8;
    }
    CHECK(!ed25519_verify(pk.data(), msg.data(), msg.size(), sig.data()));
  });
  run("base64: standard alphabet, padding, whitespace around", [] {
    std::vector<unsigned char> o;
    CHECK(base64_decode("TWFu", o) && o == std::vector<unsigned char>({'M', 'a', 'n'}));
    CHECK(base64_decode(" TWE=\r\n", o) && o == std::vector<unsigned char>({'M', 'a'}));
    CHECK(base64_decode("TQ==", o) && o == std::vector<unsigned char>({'M'}));
    CHECK(!base64_decode("", o));
    CHECK(!base64_decode("TWF", o));          // not a multiple of 4
    CHECK(!base64_decode("TW-u", o));         // URL alphabet
    CHECK(!base64_decode("T=Fu", o));         // padding in the middle
    CHECK(!base64_decode("TW u", o));         // space inside
    CHECK(!base64_decode("====", o));
    auto sig = unhex(kRfc[0].sig);
    CHECK(base64_decode(b64(sig), o) && o == sig);
  });
  run("versions: digits only, three parts", [] {
    int v[3];
    CHECK(parse_version("0.3.18", v) && v[0] == 0 && v[1] == 3 && v[2] == 18);
    CHECK(!parse_version("0.3", v));
    CHECK(!parse_version("0.3.18.1", v));
    CHECK(!parse_version("0.3.18-beta", v));
    CHECK(!parse_version(" 0.3.18", v));
    CHECK(!parse_version("0.3.99999", v));
    CHECK(!parse_version("", v));
    CHECK_EQ(version_cmp("0.3.18", "0.3.17"), 1);
    CHECK_EQ(version_cmp("0.3.17", "0.3.17"), 0);
    CHECK_EQ(version_cmp("0.3.9", "0.3.17"), -1);
    CHECK_EQ(version_cmp("1.0.0", "0.99.99"), 1);
    CHECK_EQ(version_cmp("rubbish", "0.0.1"), -1);
  });
  run("update file: a good signature over the exact bytes is accepted", [] {
    auto pk = unhex(kRfc[0].pk);
    std::string m = manifest("0.3.18");
    UpdateManifest out;
    CHECK(check_update_manifest(m, test_sign(m), pk.data(), "0.3.17", out) == ManifestCheck::Ok);
    CHECK_EQ(out.version, std::string("0.3.18"));
    CHECK_EQ(out.sha256, kSha);
    CHECK(check_update_manifest(m, test_sign(m) + "\n", pk.data(), "0.3.17", out) == ManifestCheck::Ok);   // as a file ends
  });
  run("update file: a missing signature is refused", [] {
    auto pk = unhex(kRfc[0].pk);
    std::string m = manifest("0.3.18");
    UpdateManifest out;
    CHECK(check_update_manifest(m, "", pk.data(), "0.3.17", out) == ManifestCheck::NoSignature);
    CHECK(check_update_manifest(m, " \r\n", pk.data(), "0.3.17", out) == ManifestCheck::NoSignature);
    CHECK(out.version.empty() && out.sha256.empty());
  });
  run("update file: a bad signature is refused before anything is read", [] {
    auto pk = unhex(kRfc[0].pk);
    std::string m = manifest("0.3.18");
    std::string sig = test_sign(m);
    UpdateManifest out;
    // Signed by another key (here: the real update key's file does not sign with the test key, and vice versa).
    CHECK(check_update_manifest(m, sig, kUpdatePublicKey, "0.3.17", out) == ManifestCheck::BadSignature);
    // The same signature over other bytes: a changed version, a changed hash, one more space or line ending.
    CHECK(check_update_manifest(manifest("9.9.9"), sig, pk.data(), "0.3.17", out) == ManifestCheck::BadSignature);
    CHECK(check_update_manifest(manifest("0.3.18", std::string(64, 'a')), sig, pk.data(), "0.3.17", out) == ManifestCheck::BadSignature);
    CHECK(check_update_manifest(m + " ", sig, pk.data(), "0.3.17", out) == ManifestCheck::BadSignature);
    CHECK(check_update_manifest(m.substr(0, m.size() - 1), sig, pk.data(), "0.3.17", out) == ManifestCheck::BadSignature);
    // Not a signature at all.
    CHECK(check_update_manifest(m, "not base64!", pk.data(), "0.3.17", out) == ManifestCheck::BadSignature);
    CHECK(check_update_manifest(m, sig.substr(0, 84), pk.data(), "0.3.17", out) == ManifestCheck::BadSignature);   // 63 bytes
    CHECK(check_update_manifest(m, b64(std::vector<unsigned char>(64, 0)), pk.data(), "0.3.17", out) == ManifestCheck::BadSignature);
    CHECK(out.version.empty() && out.sha256.empty());
  });
  run("update file: no downgrade, even when signed", [] {
    auto pk = unhex(kRfc[0].pk);
    UpdateManifest out;
    for (const char* v : {"0.3.17", "0.3.16", "0.2.99"}) {
      std::string m = manifest(v);
      CHECK(check_update_manifest(m, test_sign(m), pk.data(), "0.3.17", out) == ManifestCheck::NotNewer);
      CHECK(out.version.empty());
    }
    std::string m = manifest("0.4.0");
    CHECK(check_update_manifest(m, test_sign(m), pk.data(), "0.3.17", out) == ManifestCheck::Ok);
  });
  run("update file: signed but not usable", [] {
    auto pk = unhex(kRfc[0].pk);
    UpdateManifest out;
    for (const std::string& m : {manifest("0.3"), manifest("0.3.18", "ABC"), manifest("0.3.18", std::string(64, 'G')),
                                 std::string("[\"0.3.18\"]"), std::string("{\"version\":0.4,\"sha256\":\"" + kSha + "\"}"),
                                 std::string("{not json")})
      CHECK(check_update_manifest(m, test_sign(m), pk.data(), "0.3.17", out) == ManifestCheck::Malformed);
  });
  run("the update key compiled in matches its hex line (the one the release tooling checks)", [] {
    std::string h = read("src/core/update_key.h");
    size_t at = h.find("// hex: ");
    CHECK(at != std::string::npos);
    auto key = unhex(h.substr(at + 8, 64));
    CHECK_EQ(key.size(), size_t(32));
    CHECK(std::equal(key.begin(), key.end(), kUpdatePublicKey));
  });
}

static void parser_strict_tests() {
  const std::string T = "[2026.12.11-15.26.20:755][188]";
  run("log lines count only with the game's time and their own category at the start", [&] {
    // Each pattern the app reads, inside a line of another category (as chat or a server name could be logged).
    const std::string chat = T + "LogTheIsleChat: Display: Player1: ";
    for (const std::string& inner : {
             std::string("LogNetPlayerMovement: VeryVerbose: ClientMove Time 0.01 Acceleration X=0 Y=0 Z=0 Velocity X=1 Y=2 Z=3 "
                         "Position X=10 Y=20 Z=30 Rotation R(Y=1) DeltaTime 0.01 Mode Walking"),
             std::string("LogPlayerController: Verbose: ClientRestart_Implementation BP_Rex_C_1"),
             std::string("LogNet: Welcomed by server (Level: /Game/X/Fake, Game: x)"),
             std::string("LogTheIsleSteam: Rich presence: Viewing Apollo Terminal (steam_display=#TI_MainMenu)"),
             std::string("LogTheIsleNetwork: Display: Queue: queue join response (ServerId=evil Ip=6.6.6.6 Port=1)"),
             std::string("LogNet: Browse: 6.6.6.6:7777/Game/TheIsle/Maps/TitleMap"),
             std::string("LogViewport: Display: Viewport MouseCaptureMode Changed, CapturePermanently -> NoCapture"),
             std::string("LogNetVersion: TheIsle 9.9.9, NetCL: 0"),
             std::string("LogHAL: Log category LogNetPlayerMovement verbosity has been raised to VeryVerbose."),
             std::string("LogInit: Engine Version: 4.27.0-0+UE4"),
             std::string("Log file open, 12/11/26 10:24:59")}) {
      bool startup = inner.rfind("LogHAL:", 0) == 0 || inner.rfind("LogInit:", 0) == 0 || inner.rfind("Log file open", 0) == 0;
      CHECK((parse_line(inner).kind != LogEvent::Kind::None) == startup);         // without the time: start-up lines only
      if (inner.rfind("Log file open", 0) != 0) CHECK(parse_line(T + inner).kind != LogEvent::Kind::None);   // with it: read
      CHECK(parse_line(chat + inner).kind == LogEvent::Kind::None);
      CHECK(parse_line(T + "LogTheIsleChat: " + inner).kind == LogEvent::Kind::None);
      CHECK(parse_line("x " + inner).kind == LogEvent::Kind::None);
    }
    // The category must be exactly that one.
    CHECK(parse_line(T + "LogNetX: Browse: 6.6.6.6/Game/x").kind == LogEvent::Kind::None);
    CHECK(parse_line(T + "XLogNet: Browse: 6.6.6.6/Game/x").kind == LogEvent::Kind::None);
    CHECK(parse_line(T + " LogNet: Browse: 6.6.6.6/Game/x").kind == LogEvent::Kind::None);
    CHECK(parse_line(T + "LogNet: Browse: 6.6.6.6/Game/x").kind == LogEvent::Kind::Server);
  });
  run("the game's time: the real forms are read, anything else is not", [&] {
    const std::string body = "LogNet: Browse: 6.6.6.6/Game/x";
    for (const char* stamp : {"[2026.12.11-15.26.20:755][  0]", "[2026.12.11-15.26.20:755][ 14]", "[2026.12.11-15.26.20:755][178]"})
      CHECK(parse_line(stamp + body).kind == LogEvent::Kind::Server);
    for (const char* stamp : {"[x]", "[]", "[2026.12.11-15.26.20:755]", "[2026.12.11-15.26.20:755][]", "[2026.12.11-15.26.20:755][abc]",
                              "[2026.13.11-15.26.20:755][  0]", "[2026.12.11 15.26.20:755][  0]", "[2026.12.11-15.26.20:755] [  0]"})
      CHECK(parse_line(stamp + body).kind == LogEvent::Kind::None);
  });
}


// ---------------- Slim the Windows app, steps 2 and 3 (version 0.3.22) ----------------
static void code_tests() {
  run("result codes: every key refusal has its code, with the text for older pages", [] {
    struct Case { KeyAction a; int vk, mods; const char* code; };
    const Case cases[] = {
        {KeyAction::Mute, 300, 0, "key-out-of-range"}, {KeyAction::Mute, 'M', 8, "key-bad-modifier"},
        {KeyAction::Mute, 1, 0, "key-mouse-main"},     {KeyAction::Mute, 4, 0, "key-mouse-middle"},
        {KeyAction::Mute, 0x1B, 0, "key-esc"},         {KeyAction::Map, 5, 0, "key-needs-key"},
        {KeyAction::Mute, 0x5B, 0, "key-windows"},     {KeyAction::Mute, 0x10, 0, "key-modifier-alone"},
        {KeyAction::Mute, 0x7B, 0, "key-f12"},         {KeyAction::Mute, 0x73, kModAlt, "key-alt-f4"}};
    for (const auto& c : cases) {
      std::string code = "x";
      std::string text = key_check(c.a, c.vk, c.mods, &code);
      CHECK_EQ(code, std::string(c.code));
      CHECK(!text.empty());
    }
    std::string code = "x";
    CHECK(key_check(KeyAction::Mute, 'M', kModCtrl, &code).empty());
    CHECK(code.empty());
    Settings s;
    auto r = set_key(s, "nonsense", 'M', 0);
    CHECK_EQ(r.code, std::string("key-unknown-action"));
    CHECK(set_key(s, "mute", 'M', 0).error.empty());
    r = set_key(s, "mark", 'M', 0);
    CHECK_EQ(r.code, std::string("key-in-use"));
    CHECK_EQ(r.error, std::string("Already used by Mute microphone."));
    CHECK_EQ(r.conflict, static_cast<int>(KeyAction::Mute));
    r = set_key(s, "mark", 0x1B, 0);
    CHECK_EQ(r.code, std::string("key-esc"));
  });
  run("result codes: Engine.ini problems, from the real error paths", [] {
    auto d = tmpdir();
    EngineIni none(d + "/nothing", d + "/backups");
    IniOwnership own;
    std::string err;
    CHECK(!none.sync(CORE(), own, err));
    CHECK_EQ(std::string(ini_error_code(err)), std::string("ini-no-folder"));
    CHECK(!none.restore("Engine-original.ini", own, err));
    CHECK_EQ(std::string(ini_error_code(err)), std::string("ini-no-folder"));
    auto p = mk_config(d, "[A]\r\nx=1\r\n");
    EngineIni ini(d + "/Config", d + "/backups");
    CHECK(!ini.restore("../../etc/passwd", own, err));
    CHECK_EQ(std::string(ini_error_code(err)), std::string("backup-unknown"));
    chmod(p.c_str(), 0444);
    if (access(p.c_str(), W_OK) != 0) {   // (root can write a read-only file: then this part says nothing)
      CHECK(!ini.sync(CORE(), own, err));
      CHECK_EQ(std::string(ini_error_code(err)), std::string("ini-read-only-apply"));
    }
    chmod(p.c_str(), 0644);
    write(p, "[A]\r\n" + std::string(kMaxIniBytes, ';'));
    CHECK(!ini.sync(CORE(), own, err));
    CHECK_EQ(std::string(ini_error_code(err)), std::string("ini-too-large"));
    CHECK_EQ(std::string(ini_error_code("")), std::string(""));
    CHECK_EQ(std::string(ini_error_code("Access is denied.")), std::string("ini-not-saved"));   // Windows' own text
    CHECK_EQ(std::string(ini_error_code("Engine.ini is read-only.")), std::string("ini-read-only"));
    CHECK_EQ(std::string(ini_error_code("That backup was not found.")), std::string("backup-missing"));
    CHECK_EQ(std::string(ini_error_code("The backup folder could not be written.")), std::string("backup-not-saved"));
    CHECK_EQ(std::string(ini_error_code("Engine.ini could not be read for the backup.")), std::string("backup-unreadable"));
    CHECK_EQ(std::string(ini_error_code("Engine.ini could not be deleted.")), std::string("ini-not-deleted"));
    CHECK_EQ(std::string(ini_error_code("Engine.ini could not be read.")), std::string("ini-unreadable"));
  });
}

// Lines in the forms the game writes (copied from real captures; the server address is a documentation address and the
// Steam ID a made-up one).
static const char* const kRealLines[] = {
    "Log file open, 12/11/26 10:24:59",
    "LogInit: Engine Version: 5.6.0-0+UE5",
    "LogHAL: Log category LogNetPlayerMovement verbosity has been raised to VeryVerbose.",
    "[2026.12.11-15.25.05:832][  0]LogNetVersion: Set ProjectVersion to 0.22.164. Version Checksum will be recalculated on next use.",
    "[2026.12.11-15.25.06:302][  0]LogTheIsleSteam: Rich presence: Viewing Apollo Terminal (steam_display=#TI_MainMenu)",
    "[2026.12.11-15.26.20:755][188]LogTheIsleNetwork: Display: Queue: queue join response (PendingServerId=bed4fb25b4844554a8b07a3aef191746 HTTP=200 WasSuccessful=true Parsed=true ServerId=bed4fb25b4844554a8b07a3aef191746 Ip=203.0.113.7 Port=10000 Delay=15.0s)",
    "[2026.12.11-15.26.22:132][456]LogNet: Browse: 203.0.113.7/Game/TheIsle/Maps/TitleMap?76561190000000977",
    "[2026.12.11-15.26.22:140][456]LogNetVersion: TheIsle 0.22.164, NetCL: 0, EngineNetworkVersion: 42, GameNetworkVersion: 0 (Checksum: 4246915175)",
    "[2026.12.11-15.26.51:048][168]LogNet: Welcomed by server (Level: /Game/TheIsle/Maps/Game/Gateway/Gateway, Game: /Game/TheIsle/Core/GameModes/BP_SurvivalGameMode.BP_SurvivalGameMode_C)",
    "[2026.12.11-15.26.51:048][168]LogTheIsleSteam: Rich presence: Accessing Tartarus (steam_display=#TI_Loading)",
    "[2026.12.11-15.26.53:475][168]LogTheIsleSteam: Rich presence: Accessing the TOMB (steam_display=#TI_Selecting)",
    "[2026.12.11-15.26.55:357][178]LogPlayerController: Verbose: ClientRestart_Implementation BP_Pteranodon_C_2147455371",
    "[2026.12.11-15.26.55:402][179]LogPlayerController: Verbose: ClientRetryClientRestart_Implementation BP_Pteranodon_C_2147455371, AcknowledgedPawn: BP_Pteranodon_C_2147455371",
    "[2026.12.11-15.26.56:207][227]LogTheIsleSteam: Rich presence: Surviving The Isle (steam_display=#TI_Surviving)",
};
static const char* const kRealKinds[] = {"open", "engine", "logging", "version", "presence", "server", "server", "version",
                                         "map", "presence", "presence", "body", "body", "presence"};

static std::string forwarded(const std::string& line) {
  ForwardedLine f;
  return forward_line(line, parse_line(line), f) ? f.text : std::string("-");
}

static void forward_tests() {
  run("forwarded lines: the whitelisted kinds, from their category on, with the line's own time", [] {
    for (size_t i = 0; i < sizeof kRealLines / sizeof *kRealLines; i++) {
      std::string l = kRealLines[i];
      ForwardedLine f;
      CHECK(forward_line(l, parse_line(l), f));
      CHECK_EQ(std::string(f.kind), std::string(kRealKinds[i]));
      CHECK(f.text.find("[2026.") == std::string::npos);
      CHECK(l.size() >= f.text.size() && l.find(f.text.substr(0, 20)) != std::string::npos);
      CHECK((f.at > 0) == (l[0] == '['));
    }
    ForwardedLine f;
    std::string welcomed = kRealLines[8];
    CHECK(forward_line(welcomed, parse_line(welcomed), f));
    CHECK_EQ(f.text, welcomed.substr(30));
    CHECK_NEAR(f.at, parse_log_time(welcomed), 1e-6);
    CHECK_EQ(forwarded(kRealLines[0]), std::string("Log file open, 12/11/26 10:24:59"));
    CHECK_EQ(forwarded(std::string(kRealLines[12]) + "\r"), std::string(kRealLines[12]).substr(30));
  });
  run("forwarded lines: positions, the mouse and everything else stay in the app", [] {
    CHECK_EQ(forwarded(MOVE), std::string("-"));
    CHECK_EQ(forwarded("[2026.12.11-15.30.01:000][ 12]LogViewport: Display: Viewport MouseCaptureMode Changed, CapturePermanently -> NoCapture"), std::string("-"));
    CHECK_EQ(forwarded("[2026.12.11-13.08.21:431][390]LogBlueprintUserMessages: Warning: SetTimer passed a bad function (HideChat) or object (ChatWidget)"), std::string("-"));
    CHECK_EQ(forwarded("LogHAL: Log category LogTheIsleChatData verbosity has been raised to Verbose."), std::string("-"));
    CHECK_EQ(forwarded("[2026.12.11-13.06.58:867][  0]LogNet: Browse: /Game/TheIsle/Maps/TitleMap?Name=Player"), std::string("-"));
    CHECK_EQ(forwarded(""), std::string("-"));
  });
  run("forwarded lines: never a Steam ID", [] {
    CHECK_EQ(forwarded(kRealLines[6]), std::string("LogNet: Browse: 203.0.113.7/Game/TheIsle/Maps/TitleMap"));
    CHECK_EQ(forwarded("[2026.12.11-15.26.22:132][456]LogNet: Browse: 203.0.113.7:7777/Game/TheIsle/Maps/TitleMap?SteamId=76561190000000977?Name=x"),
             std::string("LogNet: Browse: 203.0.113.7:7777/Game/TheIsle/Maps/TitleMap"));
    // Anywhere else, a Steam ID is cut out of the line (no line seen so far has one).
    std::string p = forwarded("[2026.12.11-15.26.56:207][227]LogTheIsleSteam: Rich presence: 76561190000000977 Surviving (steam_display=#TI_Surviving)");
    CHECK_EQ(p, std::string("LogTheIsleSteam: Rich presence:  Surviving (steam_display=#TI_Surviving)"));
    std::string pawn = forwarded("[2026.12.11-15.26.55:357][178]LogPlayerController: Verbose: ClientRestart_Implementation BP_Rex_C_76561190000000977");
    CHECK_EQ(pawn, std::string("LogPlayerController: Verbose: ClientRestart_Implementation BP_Rex_C_"));
    // Other long numbers are not Steam IDs and stay: a server ID, a body's number, a checksum.
    CHECK(forwarded(kRealLines[5]).find("bed4fb25b4844554a8b07a3aef191746") != std::string::npos);
    CHECK(forwarded("[2026.12.11-15.26.55:357][178]LogPlayerController: Verbose: ClientRestart_Implementation BP_Rex_C_176561190000000977").find("176561190000000977") != std::string::npos);
  });
  run("forwarded lines: chat cannot pass, whatever it says (spoofs built from real lines)", [] {
    const std::string T = "[2026.12.11-15.26.20:755][188]";
    for (const char* inner : kRealLines) {
      std::string in = inner, body = in[0] == '[' ? in.substr(30) : in;
      for (const std::string& spoof : {
               T + "LogTheIsleChatData: Verbose: [Global] Bo: " + body,
               T + "LogTheIsleChatData: Verbose: [Global] Bo: " + in,
               T + "LogTheIsleChat: Display: Player1: " + body,
               T + "LogChat: " + body,
               T + "LogBlueprintUserMessages: [ChatWidget] " + in,
               "Bo: " + in,
               " " + in,
               T + " " + body,
               "[2026.12.11-15.26.20:755]" + body,
               "[2026.12.11-15.26.20:755] [188]" + body}) {
        ForwardedLine f;
        CHECK(!forward_line(spoof, parse_line(spoof), f));
        CHECK(f.kind == nullptr && f.text.empty());
      }
    }
  });
  run("forwarded lines: long lines are cut, never inside a character", [] {
    std::string l = "[2026.12.11-15.26.56:207][227]LogTheIsleSteam: Rich presence: ";
    for (int i = 0; i < 200; i++) l += "\xC3\xA9";   // é
    l += " (steam_display=#TI_Surviving)";
    ForwardedLine f;
    CHECK(forward_line(l, parse_line(l), f));
    CHECK(f.text.size() <= ForwardedLine::kMaxText);
    CHECK((static_cast<unsigned char>(f.text.back()) & 0xC0) != 0xC0);   // ends after a whole character
    JsonValue v;
    CHECK(json_parse(LineLog::message(f), v));
    CHECK(v.get_string("text").find("\xEF\xBF\xBD") == std::string::npos);   // nothing broken into U+FFFD
  });
  run("line log: numbered, a new log starts afresh, full keeps the once-a-session lines", [] {
    LineLog log;
    ForwardedLine a;
    std::string first = kRealLines[0];
    CHECK(forward_line(first, parse_line(first), a));
    CHECK_EQ(log.add(a).n, 1LL);
    std::string eng = kRealLines[1];
    CHECK(forward_line(eng, parse_line(eng), a));
    log.add(a);
    std::string pres = kRealLines[13];
    ForwardedLine p;
    CHECK(forward_line(pres, parse_line(pres), p));
    for (int i = 0; i < 500; i++) log.add(p);
    CHECK_EQ(log.size(), LineLog::kMaxLines);
    CHECK_EQ(std::string(log.lines().front().kind), std::string("open"));
    CHECK_EQ(std::string(log.lines()[1].kind), std::string("engine"));
    CHECK_EQ(log.lines().back().n, 502LL);
    JsonValue v;
    CHECK(json_parse(log.json(), v));
    CHECK(v.type == JsonValue::Type::Array && v.arr.size() == LineLog::kMaxLines);
    CHECK_EQ(v.arr[0].get_string("kind"), std::string("open"));
    CHECK(v.arr[0].get("at") && v.arr[0].get("at")->type == JsonValue::Type::Null);
    CHECK_NEAR(v.arr.back().get_number("at", 0), parse_log_time(pres), 1e-3);
    log.clear();
    CHECK_EQ(log.size(), size_t(0));
    CHECK_EQ(log.add(p).n, 503LL);   // numbers go on: the page never takes a new line for one it has seen
    JsonValue m;
    CHECK(json_parse(LineLog::message(p), m));
    CHECK_EQ(m.get_string("t"), std::string("line"));
    CHECK_EQ(m.get_string("kind"), std::string("presence"));
  });
  run("a running window of this app's kind is ended only if it is this app's own copy", [] {
    const std::string me = "C:\\Users\\Bo\\Downloads\\IsleCompanion.exe";
    CHECK(is_app_copy(me, me));
    CHECK(is_app_copy("c:\\users\\bo\\downloads\\islecompanion.EXE", me));
    CHECK(is_app_copy(me + ".old", me));
    CHECK(is_app_copy(me + ".old-3", me));
    CHECK(!is_app_copy(me + ".older", me));
    CHECK(!is_app_copy(me + ".old3", me));
    CHECK(!is_app_copy("C:\\Users\\Bo\\Desktop\\IsleCompanion.exe", me));
    CHECK(!is_app_copy("C:\\Windows\\explorer.exe", me));
    CHECK(!is_app_copy("C:\\Users\\Bo\\Downloads\\IsleCompanion.exe.new", me));
    CHECK(!is_app_copy("", me));
    CHECK(!is_app_copy(me, ""));
  });
}

static const char* const kCaptures[] = {"capture-20261211-080726", "capture-20261211-083121",
                                        "capture-20261211-090442", "capture-20261211-091959", "capture-20261211-092801",
                                        "capture-20261211-102730"};

static bool has_steam_id(const std::string& t) {
  for (size_t i = t.find("7656119"); i != std::string::npos; i = t.find("7656119", i + 1)) {
    size_t k = i;
    while (k < t.size() && t[k] >= '0' && t[k] <= '9') k++;
    if (k - i >= 17) return true;
  }
  return false;
}

static void real_forward_tests() {
  for (auto c : kCaptures) {
    std::string path = cap(c);
    if (path.empty() || !file_exists(path)) { std::cerr << "  skip (no capture) " << c << "\n"; g_skip++; continue; }
    run((std::string("forwarded lines of ") + c + ": few, no Steam ID, no chat, and enough to know the session").c_str(), [&] {
      LogTailer t(path, 1 << 20);
      Session all, page;
      LineLog log;
      long forwarded_n = 0, raw_steam = 0;
      bool restarted;
      do {
        for (auto& l : t.poll(restarted)) {
          auto e = parse_line(l);
          all.apply(e);
          if (has_steam_id(l)) raw_steam++;
          ForwardedLine f;
          if (!forward_line(l, e, f)) continue;
          forwarded_n++;
          CHECK(!has_steam_id(f.text));
          CHECK(f.text.find("Chat") == std::string::npos);
          CHECK(f.text.size() <= ForwardedLine::kMaxText);
          log.add(f);
          // What the page reads: the forwarded text alone (start-up lines as they are; the others behind a time).
          std::string again = f.at > 0 ? "[2026.01.01-00.00.00:000][  0]" + f.text : f.text;
          auto pe = parse_line(again);
          CHECK(pe.kind == e.kind);
          page.apply(pe);
        }
      } while (t.more_available());
      CHECK(forwarded_n > 0 && forwarded_n < 200);
      CHECK_EQ(page.species, all.species);
      CHECK_EQ(page.pawn, all.pawn);
      CHECK_EQ(page.map, all.map);
      CHECK_EQ(page.server_key(), all.server_key());
      CHECK_EQ(page.server_id, all.server_id);
      CHECK_EQ(page.server_address, all.server_address);
      CHECK(page.state == all.state);
      CHECK_EQ(page.state_text, all.state_text);
      CHECK_EQ(page.game_version, all.game_version);
      CHECK_EQ(page.engine, all.engine);
      CHECK_EQ(page.connected, all.connected);
      if (std::string(c) == "capture-20261211-102730") {
        CHECK(raw_steam > 0);   // the raw log has one (the Browse line); nothing forwarded does
        CHECK_EQ(page.species, std::string("Pteranodon"));
        CHECK_EQ(page.server_key(), std::string("addr:66.51.97.77"));
      }
      JsonValue v;
      CHECK(json_parse(log.json(), v));
      CHECK(v.arr.size() == static_cast<size_t>(forwarded_n) || v.arr.size() == LineLog::kMaxLines);
    });
  }
}


// ---------------- the mini-map only while in play (owner's in-game test of 0.3.22: it showed over the dinosaur choice) ----
static bool minimap_shows(const Session& s, bool pointer_menu, bool preview = false) {
  OverlayInputs in;
  in.enabled = in.game_running = true;
  in.on_server = s.connected;
  in.in_play = s.in_play();
  in.in_menu = pointer_menu;
  in.preview = preview;
  return overlay_should_show(in);
}
static void in_play_tests() {
  run("mini-map: join, choose, play, die, choose again, respawn, leave: shown only in play, whatever the pointer says", [] {
    const std::string T = "[2026.12.11-19.33.41:553][ 21]";
    Session s;
    auto at = [&](const std::string& body) { s.apply(parse_line(T + body)); };
    s.apply(parse_line("Log file open, 12/11/26 14:31:12"));
    at("LogTheIsleSteam: Rich presence: Accessing the TOMB (steam_display=#TI_Selecting)");   // the game's start-up
    CHECK(!minimap_shows(s, false));
    at("LogTheIsleSteam: Rich presence: Viewing Apollo Terminal (steam_display=#TI_MainMenu)");
    CHECK(!minimap_shows(s, false));
    at("LogNet: Welcomed by server (Level: /Game/TheIsle/Maps/Game/Gateway/Gateway, Game: x)");
    CHECK(s.connected);
    CHECK(!minimap_shows(s, false));                     // joined, still in the menu's state
    at("LogTheIsleSteam: Rich presence: Accessing Tartarus (steam_display=#TI_Loading)");
    CHECK(!minimap_shows(s, false));
    at("LogTheIsleSteam: Rich presence: Accessing the TOMB (steam_display=#TI_Selecting)");
    at("LogViewport: Display: Viewport MouseCaptureMode Changed, NoCapture -> CapturePermanently");   // as in the real logs
    CHECK(!s.menu_open);
    CHECK(!minimap_shows(s, false));                     // the bug: the mouse is "captured" on the selection screen
    CHECK(minimap_shows(s, false, true));                // the Settings preview still shows anywhere
    at("LogPlayerController: Verbose: ClientRestart_Implementation BP_Pteranodon_C_2147455145");
    CHECK(!minimap_shows(s, false));                     // the body is there, play has not begun
    at("LogTheIsleSteam: Rich presence: Surviving The Isle (steam_display=#TI_Surviving)");
    CHECK(minimap_shows(s, false));
    CHECK(!minimap_shows(s, true));                      // a menu in play: the pointer still hides it
    // A death: the game goes straight to the selection screen (no line of its own marks the death).
    at("LogViewport: Display: Viewport MouseCaptureMode Changed, CapturePermanently -> NoCapture");
    at("LogTheIsleSteam: Rich presence: Accessing the TOMB (steam_display=#TI_Selecting)");
    CHECK(!minimap_shows(s, false));
    at("LogViewport: Display: Viewport MouseCaptureMode Changed, CaptureDuringMouseDown -> CapturePermanently");
    CHECK(!minimap_shows(s, false));
    at("LogTheIsleSteam: Rich presence: Surviving The Isle (steam_display=#TI_Surviving)");
    at("LogPlayerController: Verbose: ClientRestart_Implementation BP_Pteranodon_C_2147451899");
    CHECK(minimap_shows(s, false));                      // respawned
    at("LogTheIsleSteam: Rich presence: Accessing Tartarus (steam_display=#TI_Loading)");
    CHECK(!minimap_shows(s, false));
    at("LogTheIsleSteam: Rich presence: Viewing Apollo Terminal (steam_display=#TI_MainMenu)");
    CHECK(!s.connected);
    CHECK(!minimap_shows(s, false));
    OverlayInputs old;                                   // a caller that does not know the state keeps the rule it had
    old.enabled = old.game_running = old.on_server = true;
    CHECK(overlay_should_show(old));
  });
}

// A real log with a death (the first ~3100 lines of a long session): what the mini-map did before and does now, as the
// log alone tells it (pointer unknown: the log's menu sense, "Hide in menus" on).
static void real_in_play_tests() {
  const char* dir = std::getenv("ISLE_CAPTURES");
  std::string path = dir && *dir ? std::string(dir) + "/death-log/TheIsle-backup-2026.12.11-23.20.46.log" : std::string();
  if (path.empty() || !file_exists(path)) { std::cerr << "  skip (no capture) death-log\n"; g_skip++; return; }
  run("real log with a death: the mini-map no longer shows on the selection screen, and shows again in play", [&] {
    std::ifstream f(path, std::ios::binary);
    std::string l, now_seq, old_seq;
    Session s;
    long old_over_selection = 0, lines = 0;
    auto mark = [](std::string& seq, bool on) { char c = on ? 'S' : 'h'; if (seq.empty() || seq.back() != c) seq += c; };
    while (lines < 3100 && std::getline(f, l)) {
      lines++;
      if (!l.empty() && l.back() == '\r') l.pop_back();
      auto e = parse_line(l);
      if (e.kind == LogEvent::Kind::None) continue;
      s.apply(e);
      if (!s.connected) continue;
      bool now = minimap_shows(s, s.menu_open);
      OverlayInputs before;
      before.enabled = before.game_running = true;
      before.on_server = s.connected;
      before.in_menu = s.menu_open;
      bool then = overlay_should_show(before);
      if (s.state == GameState::Selecting && then) old_over_selection++;
      CHECK(!now || s.state == GameState::Playing);
      mark(now_seq, now);
      mark(old_seq, then);
    }
    CHECK(old_over_selection > 0);           // the bug, as the log shows it: shown over the dinosaur choice
    CHECK_EQ(now_seq, std::string("hShS"));   // joined and choosing: hidden; play; the death's selection: hidden; play again
    CHECK_EQ(s.pawn, std::string("BP_Pteranodon_C_2147451899"));
  });
}

static void range_tests() {
  run("numbers become ints only after a range check", [] {
    CHECK_EQ(clamp_to_int(1e300, -1, 100, 7), 100);
    CHECK_EQ(clamp_to_int(-1e300, -1, 100, 7), -1);
    CHECK_EQ(clamp_to_int(HUGE_VAL, 0, 3, 7), 3);
    CHECK_EQ(clamp_to_int(-HUGE_VAL, 0, 3, 7), 0);
    CHECK_EQ(clamp_to_int(std::nan(""), 0, 3, 2), 2);
    CHECK_EQ(clamp_to_int(2.9, 0, 3, 0), 2);
    CHECK_EQ(clamp_to_int(-0.5, -1, 100, 0), 0);
    JsonValue v;
    CHECK(json_parse("{\"a\":1e400,\"b\":\"5\",\"c\":-1e400,\"d\":42}", v));
    CHECK_EQ(v.get_int("a", 1, -1, 100), 100);   // 1e400 parses as infinity
    CHECK_EQ(v.get_int("b", 1, -1, 100), 1);     // a string is not a number
    CHECK_EQ(v.get_int("c", 1, -1, 100), -1);
    CHECK_EQ(v.get_int("d", 1, -1, 100), 42);
    CHECK_EQ(v.get_int("missing", 3, -1, 100), 3);
  });
  run("settings.json: KeepLogFiles and the other numbers are range-checked on load", [] {
    auto d = tmpdir();
    write(d + "/settings.json", "{\"KeepLogFiles\": 1e12, \"WindowLeft\": 1e300, \"WindowWidth\": -5, \"OverlayCorner\": 7,"
                                " \"OverlaySize\": 99999999999, \"OverlayOpacity\": -1e309, \"OverlayKey\": 1e20,"
                                " \"GameViewKey\": -3, \"GameViewOpacity\": 0, \"GameViewScale\": 1e9, \"OverlayKeyMods\": 1e10}");
    Settings s = SettingsStore(d).load();
    CHECK_EQ(s.policy.keep_logs, 100);
    CHECK_EQ(s.win_x, 100000);
    CHECK_EQ(s.win_w, 0);
    CHECK_EQ(s.overlay_corner, 3);
    CHECK_EQ(s.overlay_size, 480);
    CHECK_EQ(s.overlay_opacity, 30);
    CHECK_EQ(s.overlay_key, 255);
    CHECK_EQ(s.game_key, 0);
    CHECK_EQ(s.game_opacity, 50);
    CHECK_EQ(s.game_scale, 200);
    CHECK_EQ(s.overlay_mods, 7);
    write(d + "/settings.json", "{\"KeepLogFiles\": -50}");
    CHECK_EQ(SettingsStore(d).load().policy.keep_logs, -1);
    write(d + "/settings.json", "{\"KeepLogFiles\": \"lots\"}");
    CHECK_EQ(SettingsStore(d).load().policy.keep_logs, 1);
    // What reaches Engine.ini is the clamped number.
    IniPolicy p;
    p.keep_logs = SettingsStore(d).load().policy.keep_logs;
    auto e = desired_entries(p);
    CHECK_EQ(e.back().value, std::string("1"));
  });
  run("Engine.ini and GameUserSettings.ini over 1 MB are left alone", [] {
    auto d = tmpdir();
    std::string big = "[A]\r\nx=1\r\n" + std::string(kMaxIniBytes, ';');
    auto p = mk_config(d, big);
    EngineIni ini(d + "/Config", d + "/backups");
    IniOwnership own;
    std::string err;
    CHECK(!ini.sync(CORE(), own, err));
    CHECK(err.find("1 MB") != std::string::npos);
    CHECK(read(p) == big);                          // not touched
    CHECK(own.added.empty());
    CHECK(ini.status() == IniStatus::NotApplied);
    std::vector<unsigned char> b;
    bool too_big = false;
    write(d + "/exact", std::string(kMaxIniBytes, 'x'));
    CHECK(read_all_capped(d + "/exact", b, kMaxIniBytes, &too_big) && !too_big && b.size() == kMaxIniBytes);
    write(d + "/over", std::string(kMaxIniBytes + 1, 'x'));
    CHECK(!read_all_capped(d + "/over", b, kMaxIniBytes, &too_big) && too_big && b.empty());
    write(d + "/GameUserSettings.ini", "[/Script/Engine.GameUserSettings]\r\nFullscreenMode=0\r\n" + std::string(kMaxIniBytes, ';'));
    CHECK_EQ(fullscreen_mode_in_file(d + "/GameUserSettings.ini"), -1);
  });
}

int main() {
  parser_tests();
  session_tests();
  tailer_tests();
  real_log_tests();
  ini_text_tests();
  ini_manager_tests();
  review_fix_tests();
  keep_logs_tests();
  settings_tests();
  placement_tests();
  update_tests();
  parser_strict_tests();
  range_tests();
  code_tests();
  forward_tests();
  real_forward_tests();
  in_play_tests();
  real_in_play_tests();
  std::cout << "helper core tests: " << g_pass << " passed, " << g_fail << " failed, " << g_skip << " skipped\n";
  return g_fail ? 1 : 0;
}
