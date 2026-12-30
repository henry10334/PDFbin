// PDFbin - an embedded Chromium view (Microsoft WebView2) for the in-app web/AI search.
//
// The Edge WebView2 runtime is used in Evergreen mode: the installer ships only the ~160 KB
// WebView2Loader.dll beside the exe, and the loader finds the machine's Evergreen runtime
// through the EdgeUpdate registry key (Windows 11 ships it; Microsoft updates it in place).
// webview2.cpp loads the loader dynamically (no import library); a fixed-version runtime
// folder under <exe>\WebView2\ (pre-Evergreen installs) and the installed runtime's own
// folder remain fallbacks. When no runtime is present at all, available() is false and the
// caller falls back to the external browser.
// The COM interface declarations come from third_party/webview2/WebView2.h (the official SDK
// header). No WebView2 IIDs are needed: every interface is obtained through the completion
// handlers' Invoke parameters (QueryInterface answers IUnknown and the handler's own IID,
// hardcoded from the SDK header's MIDL_INTERFACE uuids, since no import lib is linked).
#pragma once
#include <windows.h>
#include <string>

namespace pdfbin::wv {

// True when the loader DLL loads AND a usable browser runtime is detected
// (build 55: a present loader alone proves nothing - see available()).
bool available();

// Shows a popup window (screen coordinates x, y, w, h) with an embedded Chromium view navigating
// to `url`, owned by `owner`. Returns the popup's HWND, or nullptr when the runtime is missing or
// the view failed to start (the caller then falls back to opening `url` externally).

// Shows the Chromium view as a CHILD window inside `parent` (client coordinates x, y, w, h) - an
// in-app overlay that does not leave the app window. Returns the child HWND, or nullptr on failure.
HWND showEmbedded(HINSTANCE inst, HWND parent, int x, int y, int w, int h, const std::wstring& url);

// Moves/resizes a view window created by showEmbedded.
void move(HWND view, int x, int y, int w, int h);   // popup: screen coords; child: parent client coords

// Closes and destroys a view window created by showEmbedded (safe on nullptr).

// Destroys a view window via a posted message instead of immediately - safe to call from paint
// code and from WebView2 callbacks, where a synchronous DestroyWindow can crash the app.
void closeDeferred(HWND view);

// Points a live view at a new URL (reusing its environment/controller). If the controller is
// still being created, the URL is picked up when it arrives. No-op when the view is gone.
void navigate(HWND view, const std::wstring& url);

// True once the view completed a successful navigation (build 52): until then
// the shell shows "loading" and runs a startup watchdog instead of a blank panel.
bool ready(HWND view);

} // namespace pdfbin::wv
