// PDFbin - an embedded Chromium view (Microsoft WebView2) for the in-app web/AI search.
//
// Build 56 rewrote this layer from scratch following the hosting mechanism of
// SumatraPDF (src/gui/win/WebView.cpp in sumatrapdfreader/sumatrapdf), which is
// battle-tested in production, instead of the previous home-grown variant
// (per-view environment creation, a LoadLibrary-searched loader DLL, dead-window
// guards everywhere). The pieces that matter:
//
//  * No loader DLL is shipped any more - exactly like SumatraPDF, the loader is
//    SOURCE compiled into PDFbin.exe (src/webview2_loader.cpp, the wry technique
//    SumatraPDF adopted: find the runtime via EdgeUpdate registry/MSIX, then call
//    CreateWebViewEnvironmentWithOptionsInternal in EmbeddedBrowserWebView.dll).
//    Build 56 linked Microsoft's static lib instead; build 57 removes even that
//    binary dependency, so the only vendored SDK pieces left are the headers.
//    There is no DLL search order to get wrong and nothing to place beside the exe.
//  * ONE shared ICoreWebView2Environment per process, created lazily on first use
//    and reused by every later view (the old code created a fresh environment per
//    popup, racing the same user-data folder). Creation failures retry on a timer
//    (Sumatra learned the folder can be transiently busy), then give up to the
//    caller's external-browser fallback; a later open may try again after a cooldown.
//  * The host child window is created HIDDEN and only shown once the controller is
//    ready, sized, and navigated - no white flash, no bounds storm while Chromium starts.
//  * COM handlers use real refcounting (delete at zero, initial reference released
//    after handing the handler to the runtime), and teardown calls
//    ICoreWebView2Controller::Close() (Sumatra: releasing alone leaves the browser
//    process bound to the dead window and hangs the app on exit).
//
// The Evergreen runtime itself is still not bundled: Windows 11 ships it and
// Microsoft updates it in place; the installer still runs Microsoft's small
// Evergreen bootstrapper on machines that have no runtime yet. Without any
// runtime, available() is false and the caller falls back to the external browser.
#pragma once
#include <windows.h>
#include <string>

namespace pdfbin::wv {

// True when a usable Evergreen WebView2 runtime is installed (checked once and
// cached; the answer does not change while the app runs). The compiled-in
// loader itself always exists - a loader proves nothing without a runtime.
bool available();

// Shows the Chromium view as a CHILD window inside `parent` (client coordinates
// x, y, w, h) - an in-app overlay that does not leave the app window. The window
// starts hidden and becomes visible when the view is ready. Returns the child
// HWND, or nullptr when the window could not be created / no environment can be
// started (the caller then falls back to opening `url` externally). Creation is
// async: later failures destroy the window (deferred), which the caller detects
// via IsWindow()/ready() and falls back the same way.
HWND showEmbedded(HINSTANCE inst, HWND parent, int x, int y, int w, int h, const std::wstring& url);

// Moves/resizes a view window created by showEmbedded (parent client coords).
void move(HWND view, int x, int y, int w, int h);

// Destroys a view window via a posted message instead of immediately - safe to
// call from paint code and from WebView2 callbacks, where a synchronous
// DestroyWindow can crash the app. Safe on nullptr.
void closeDeferred(HWND view);

// Points a live view at a new URL (reusing the shared environment/controller).
// If the controller is still being created, the URL is picked up when it arrives.
// No-op when the view is gone.
void navigate(HWND view, const std::wstring& url);

// True once the view completed a successful navigation: until then the shell
// shows "loading" and runs a startup watchdog instead of a blank panel.
bool ready(HWND view);

} // namespace pdfbin::wv
