# Isle Companion for Windows

Isle Companion is a free companion app for The Isle (Evrima): a live map with your position, groups, proximity voice
chat and a journal. This repository holds the source of the Windows app, `IsleCompanion.exe`. Download it from
https://theisle.app/#download.

Isle Companion is an independent fan project. It is not made by, affiliated with or endorsed by Afterthought LLC, the
developer of The Isle. The Isle and its game imagery are © Afterthought LLC.

## How it works

The app is small on purpose. It does only what a website cannot do: read the game's log file on your PC and keep the
setting that makes the game write your position into it. Everything you see (the map, groups, voice, the journal) is
the website https://theisle.app/app/, shown in the app's own window, and the app hands that page your position.

The website and our server are not in this repository. See "What you can and cannot check" below.

## What it reads

- **The game's log file**, `%LOCALAPPDATA%\TheIsle\Saved\Logs\TheIsle.log`, read while the game writes it. Only these
  lines are used: the log's first line (`Log file open, ...`, when the game started), your position, speed and heading
  (`ClientMove Time`), your dinosaur (`ClientRestart_Implementation`), the map (`Welcomed by server`), the game server's
  address and ID (`LogNet: Browse:`, `queue join response`), the game state from Steam's rich presence line (main menu,
  loading, choosing a dinosaur, playing), the game version (`LogNetVersion:`, `LogInit: Engine Version:`), whether
  position logging is on (`verbosity has been raised`), and whether the mouse pointer is free (a menu or the chat is
  open). Every other line is skipped. The Steam ID in the `Browse` line is not kept.
- **The game's settings file**, `%LOCALAPPDATA%\TheIsle\Saved\Config\WindowsClient\Engine.ini` (or `...\Config\Windows\`
  if that folder is the one that exists), to see whether the position logging lines are there.
- **The game's window mode**, `GameUserSettings.ini` in the same folder, read only, every 2 seconds while the game runs,
  so the app knows when the game is in exclusive fullscreen (the mini-map cannot show over that).

## What it watches

- **Which programs are running**, by name only, every 2 seconds: whether `TheIsleClient-Win64-Shipping.exe` runs, and
  whether another version of The Isle (Legacy) does. The game's process is never opened.
- **The game's window**: where it is, its size, whether it is minimized and whether it is in front, so the mini-map
  sits in its corner. Windows tells the app about this from the outside (out-of-context window event hooks); nothing is
  loaded into the game.
- **Which window is in front**, for the same reason, and whether Windows reports a fullscreen game.
- **Whether the mouse pointer is showing** while the game is in front, so the mini-map can hide while a menu is open.
- **Keys**, only the ones you use, and only while the game or Isle Companion is in front:
  - F9 (changeable in Settings > Controls) opens the app over the game. It is registered with Windows only while the
    game is in front, so while you play the game does not get F9. The same goes for the Mute, Mark, Map and Journal keys
    if you set them (none by default), and for Esc while the app over the game is still loading.
  - Push-to-talk (mouse button 4 by default, only while push-to-talk is chosen in Voice), the mini-map key (if you set
    one) and actions on mouse buttons: the app checks whether the key is held. The game still gets these keys.
  - While another program is in front, not a single key is checked.

## What it changes on your PC

- **The game's settings file (Engine.ini).** While Position logging is on (Settings > Game log), the app keeps these
  lines in it, so the game writes your position and dinosaur into its log:

  ```
  [Core.Log]
  LogNetPlayerMovement=VeryVerbose
  LogPlayerController=Verbose

  [LogFiles]
  MaxLogFilesOnDisk=1
  ```

  The last line sets how many old game logs the game keeps (changeable in Settings; "the game's own default" writes no
  line). The app writes only while the game is closed. It keeps the file's encoding and line endings, keeps your own
  values for these keys, leaves a read-only file alone, and saves a backup first (your original file, kept always, plus
  the newest 3) in `%LOCALAPPDATA%\IsleCompanion\backups`. Switching Position logging off with the game closed takes
  out only the lines the app added (and deletes the file again if the app created it). In the mode "While app runs",
  the lines also come out when you exit Isle Companion with the game closed.
- **Its own folder**, `%LOCALAPPDATA%\IsleCompanion`: `settings.json`, the backups above, `helper.log` (a log of what
  the app did, at most 256 KB plus one older copy), and `web\`, the window's browser data (your sign-in, or without
  signing in the random key for this PC, the page's own saved settings, and a cache of at most 4 MB).
- **Updates**: the new version is saved next to `IsleCompanion.exe` and takes its place; the old copy
  (`IsleCompanion.exe.old`) is deleted at the next start.

To remove Isle Companion: close the game, switch off Settings > Game log > Position logging, exit Isle Companion, then
delete `IsleCompanion.exe` and the folder `%LOCALAPPDATA%\IsleCompanion`. The first versions kept the window's browser
data in `%APPDATA%\IsleCompanion*.exe` folders (versions up to 0.3.21 removed them at start); delete any that are left.

## What it never does

- It never opens the game's process, and never reads or changes the game's memory.
- It never loads anything into the game, and never changes the game's program files or its install folder. The only
  game file it changes is Engine.ini, as described above.
- It never touches the game's network traffic.
- It never presses keys or sends input to the game, and never draws inside the game. The mini-map and the app over the
  game are ordinary windows on top of it, so they work in borderless or windowed mode, not in exclusive fullscreen.

You can check every one of these in the code: the game's process is found by name from Windows' process list
(`process_running`, `find_game_pid`), and `OpenProcess` is used only on the program behind a window of Isle Companion's
own kind (another copy of the app), when a newer copy takes over (`src/win/main.cpp`). Such a program is ended only if
its file is this app's own exe or the copy an update moved aside (`is_app_copy`, `src/core/platform.cpp`); from 0.3.22
that check also comes before ending a copy that does not answer, since any program can make a window of that kind.

## What it sends, and where

The app itself connects only to `theisle.app`, over HTTPS:

- **The window** loads `https://theisle.app/app/` (and `app/minimap.html` for the mini-map), with the app's version in
  the address. Only theisle.app can load in the window; links to other sites open in your normal browser after you
  click them. Only theisle.app pages can talk to the app, and only theisle.app may use the microphone (for voice, in the
  main window only).
- **Updates**: when you choose Update now, the app downloads `https://theisle.app/download/version.json` and its
  signature `version.json.sig`. It goes on only if the signature is valid for the update key built into the app
  (`src/core/update_key.h`, a public key: it can only check signatures, not make them) and the version is newer. Then
  it asks you, in its own window, whether to install. Only after Install does it download `IsleCompanion.exe`, and it
  uses the file only if its SHA-256 matches the signed one.
- If the Microsoft Edge WebView2 Runtime (a part of Windows) is missing, the app offers to open Microsoft's download
  page in your browser.

Everything else goes through the website in the window. The app hands the page what it reads from the log (your
position, speed and heading, your dinosaur, the map, the game state, the game version, the game server's address and
ID) and its own state (version, settings, and the size of the window over the game). Messages about updates, Engine.ini
and key choices carry a short code (such as `update-current` or `ini-read-only`) along with the app's own sentence, so
the page can say it in its own words; Windows' own error text from saving Engine.ini stays in `helper.log`.

From 0.3.22 the app also hands the page the few log lines above that say where the game session is, as the game wrote
them: from the log category on, with the line's time, at most 300 bytes each (`forward_line` in
`src/core/log_parser.cpp`). These are the log's first line, the dinosaur, the map, the server (`queue join response`,
and `LogNet: Browse:` cut off before its `?`, where the Steam ID follows), the rich presence line, the game and engine
version, and the line that says position logging is on. Any Steam ID (17 digits starting with 7656119) left in such a
line is cut out. Positions, the mouse pointer lines and every other line are not passed on; chat cannot pass, because
each line is matched only at its very start (right after the game's time), where a chat message never stands. The app
keeps the current game session's lines (at most 400,
`LineLog` in `src/core/session.cpp`), so a page that loads later gets them too. The page reads them by the same rules as
the app; in this release it only compares its reading with the app's, and shows the app's.

The page can also ask the app for a Windows notification from its tray icon (`notify` in `src/win/main.cpp`; the
moderators' help desk page uses it for a new message or report). The text is the page's, without line breaks and cut to
60 characters for the title and 140 for the rest; it shows without a sound, at most once every 10 seconds for each kind,
and only while the Isle Companion window is not in front (hidden in the tray, minimized, or behind another window such
as the game). While the window is minimized its taskbar button also flashes. A click on the notification opens the
window and tells the page which one was clicked. Only theisle.app pages can ask; the app cannot tell whether you are a
moderator (our server sends that page to moderators only).

The page then sends to our server what the privacy page lists: in short,
your position while you play (with your Steam account if you sign in, otherwise under a random key for this PC, never
with a name), kept 90 days for your journal, groups and voice and so we can deal with abuse; anonymously, which game
version the app sees and whether your position comes through. Voice goes from the page to our voice server, only to
players close enough to hear you, only while you talk, and is never recorded.

The full account of what is kept, for how long and who sees it: https://theisle.app/privacy/

## Build it yourself

The app is built on Linux with MinGW-w64, as a single static 64-bit exe. The official builds use Debian 13 (trixie)
with these packages:

```
sudo apt install g++ g++-mingw-w64-x86-64-win32 binutils-mingw-w64-x86-64
```

Then, in this folder:

```
bash build.sh test   # builds the core with g++ and runs its tests on Linux
bash build.sh exe    # builds out/IsleCompanion.exe for Windows
bash build.sh        # both
```

`x86_64-w64-mingw32-g++` must be the `win32` thread model variant (Debian's default; check with
`update-alternatives --display x86_64-w64-mingw32-g++`). `build.sh exe` also stops if the exe would import a DLL that
Windows does not always load from System32. Some tests read real game logs, which are not published; they skip unless
`ISLE_CAPTURES` names the folder that holds them (`capture-<date>-<time>/TheIsle.log` and `death-log/`).

Building on Windows directly is not set up and has not been tried.

## Check a download

**The fingerprint.** https://theisle.app/download/version.json lists the current version and the SHA-256 of
`IsleCompanion.exe`, and the download section of https://theisle.app/ shows the same number. On Windows, compare it
with:

```
certutil -hashfile IsleCompanion.exe SHA256
```

**The signature.** The official `IsleCompanion.exe` is code-signed, from version 0.3.21 on. In Windows, right-click
the file > Properties > Digital Signatures shows who signed it and when; if Windows asks before starting a downloaded
file, it names the same publisher. A 0.3.21 or later file whose signature is missing or broken did not come from us
unchanged.

**That it was built from this source.** A build of your own never has the same fingerprint as the download as it is,
because the download carries a code signature and the time it was built. Both can be taken into account:

1. Remove the signature from the official file. This prints the build time stored in it:

   ```
   python3 tools/strip-signature.py IsleCompanion.exe official-unsigned.exe
   ```

2. Build the same version's source with that time:

   ```
   SOURCE_DATE_EPOCH=<the printed number> bash build.sh exe
   ```

3. Compare `sha256sum official-unsigned.exe out/IsleCompanion.exe`.

With the same compiler packages, the two files are byte for byte the same. Checked for version 0.3.22: the official
download (SHA-256 `fcf71fb3…0c2b`) without its signature, and a build of this source with its build time, are both
SHA-256 `178d6425e6a8106630b1f78d6217f076588ca34e6254dee79c9349eed391554a`. Two builds of the same source with the
same `SOURCE_DATE_EPOCH` were also identical. A different compiler version, thread model or set of build flags gives
different bytes, even from the same source.

## What you can and cannot check

You can check, from this repository: everything the Windows app does on your PC, what it reads, what it changes, what
it watches and where it connects; and that the official download was built from this source.

You cannot check from this repository: the website the app shows (https://theisle.app/app/) and our server, which
receives your position and runs groups, voice and the journal. Their code is not published, and the website can change
without a new version of the app. What the server keeps and for how long is described on the privacy page.

## Reporting a security problem

Please tell us privately first: in the app, through Help and feedback, or on the contact page,
https://theisle.app/contact/. Please do not post the details publicly before we have had a chance to fix it.

## License

MIT, see `LICENSE`. The parts in `vendor/` are by others, under their own licenses: see `THIRD_PARTY_NOTICES.md`.
