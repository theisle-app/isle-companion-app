# Third-party notices

Isle Companion's own code is under the MIT license (`LICENSE`). The parts below were written by others and are
included in `vendor/`, each under its own license. Where they came from, and the changes made to them, are listed in
`vendor/SOURCES.txt`.

## webview 0.12.0

- Files: `vendor/webview/webview.h`
- From: https://github.com/webview/webview, tag 0.12.0, `core/include/webview/webview.h`
- License: MIT, full text in `vendor/webview/LICENSE`
- Copyright (c) 2017 Serge Zaitsev, Copyright (c) 2022 Steffen André Langnes
- Changed: yes. Every change is marked "Isle Companion patch" in the file and listed in `vendor/SOURCES.txt` (where DLLs
  are loaded from, the profile folder, which pages may call the app, clipboard reading refused, the bridge in the top
  document only).

## Microsoft WebView2 SDK headers 1.0.4370.26

- Files: `vendor/webview2/WebView2.h`, `vendor/webview2/WebView2EnvironmentOptions.h`
- From: the NuGet package Microsoft.Web.WebView2 1.0.4370.26, `build/native/include`
- License: BSD-style (3-clause), full text in `vendor/webview2/LICENSE.txt`. It allows redistribution in source and
  binary form as long as the copyright notice, the conditions and the disclaimer are kept, and Microsoft's name is not
  used to endorse this project.
- Copyright (C) Microsoft Corporation
- Changed: no.
- Only these two headers are included. `WebView2Loader.dll` and the WebView2 Runtime are not part of this repository and
  are not shipped with the app: the app uses the loader built into `webview.h`, and the Microsoft Edge WebView2 Runtime
  is a part of Windows 10 and 11.

## TweetNaCl 20140427

- Files: `vendor/tweetnacl/tweetnacl.c`, `vendor/tweetnacl/tweetnacl.h`
- From: https://tweetnacl.cr.yp.to/20140427/
- License: public domain (`vendor/tweetnacl/LICENSE.txt`)
- By Daniel J. Bernstein, Bernard van Gastel, Wesley Janssen, Tanja Lange, Peter Schwabe and Sjaak Smetsers
- Changed: no. Used only to check the Ed25519 signature of the update information.

## EventToken.h stand-in

- Files: `vendor/shim/EventToken.h`
- Written for this project (five lines): MinGW-w64 does not ship the Windows SDK's `EventToken.h`, which the WebView2
  headers include, so this file declares the same one-field structure. Not copied from the Windows SDK. MIT, as the
  rest of this project.

## Used to build, not included

- MinGW-w64 (GCC, binutils and the MinGW-w64 runtime and headers) builds the program. With `-static`, parts of the GCC
  and MinGW-w64 runtime libraries are linked into `IsleCompanion.exe`; those are under licenses that allow this (the
  GCC Runtime Library Exception, and the MinGW-w64 runtime's permissive licenses and public-domain parts).
