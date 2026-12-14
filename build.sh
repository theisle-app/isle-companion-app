#!/bin/bash
# Builds and tests the Isle Companion helper.
#   ./build.sh test   compile the core with g++ and run the tests on this host
#   ./build.sh exe    cross-compile IsleCompanion.exe for Windows with MinGW-w64 (out/IsleCompanion.exe)
#   ./build.sh        both
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p out
CORE="src/core/json.cpp src/core/platform.cpp src/core/log_parser.cpp src/core/log_tailer.cpp src/core/session.cpp src/core/ini.cpp src/core/settings.cpp src/core/placement.cpp src/core/update_check.cpp"
what=${1:-all}

if [[ $what == test || $what == all ]]; then
  # TweetNaCl (vendored, public domain) as it is: C, without the extra warnings our own code is held to.
  gcc -std=c99 -O2 -c vendor/tweetnacl/tweetnacl.c -o out/tweetnacl-host.o
  g++ -std=c++17 -O2 -Wall -Wextra -o out/core-tests tests/test_main.cpp $CORE out/tweetnacl-host.o
  ./out/core-tests
fi

if [[ $what == exe || $what == all ]]; then
  x86_64-w64-mingw32-windres -O coff -I res res/app.rc -o out/app.res.o
  x86_64-w64-mingw32-gcc -std=c99 -Os -Wall -c vendor/tweetnacl/tweetnacl.c -o out/tweetnacl.o
  # version, winhttp, dwmapi and bcrypt are deliberately not linked: main.cpp loads them from System32 after
  # SetDefaultDllDirectories (security audit 2026-12-12, finding 2: DLL planting from the exe's folder).
  x86_64-w64-mingw32-g++ -std=c++17 -Os -s -static -mwindows -municode -Wall \
    -DUNICODE -D_UNICODE -DNOMINMAX \
    -Ivendor -Ivendor/webview2 -Ivendor/shim \
    -o out/IsleCompanion.exe src/win/main.cpp $CORE out/tweetnacl.o out/app.res.o \
    -ladvapi32 -lole32 -loleaut32 -lshell32 -lshlwapi -luser32 -lgdi32 -luuid -lcomctl32
  # The import table may name only DLLs Windows always takes from System32 (KnownDLLs). A new import of anything else
  # stops the build here.
  imports=$(x86_64-w64-mingw32-objdump -p out/IsleCompanion.exe | sed -n 's/^\tDLL Name: //p' | tr 'A-Z' 'a-z' | sort | tr '\n' ' ')
  echo "imports: $imports"
  for dll in $imports; do
    case $dll in
      advapi32.dll|gdi32.dll|kernel32.dll|msvcrt.dll|ole32.dll|oleaut32.dll|shell32.dll|shlwapi.dll|user32.dll) ;;
      *) echo "build: $dll is imported, but it is not a KnownDLL: load it from System32 at run time instead" >&2; exit 1 ;;
    esac
  done
  # This script never signs. The official download is code-signed afterwards, as a separate release step; see the
  # README ("Check a download") for how to compare it with a build of your own.
  ls -l out/IsleCompanion.exe
  sha256sum out/IsleCompanion.exe
fi
