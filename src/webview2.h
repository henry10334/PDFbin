// PDFbin - an embedded Chromium view (Microsoft WebView2) for the in-app web/AI search.
//
// The Edge WebView2 runtime is used in Evergreen mode: WebView2Loader.dll is loaded dynamically
// from the installed runtime's folder (found via the EdgeUpdate registry key or by scanning the
// Application directory), so the app needs no import library and bundles nothing; when no
// runtime is present, available() is false and the caller falls back to the external browser.
// The COM interface declarations come from third_party/webview2/WebView2.h (the official SDK
// header). No WebView2 IIDs are needed: every interface is obtained through the completion
// handlers' Invoke parameters, and QueryInterface only ever answers IID_IUnknown.
#pragma once
#include <windows.h>
#include <string>

namespace pdfbin::wv {

// True when a WebView2 runtime is installed and its loader DLL loads.
bool available();

// Shows a popup window (screen coordinates x, y, w, h) with an embedded Chromium view navigating
// to `url`, owned by `owner`. Returns the popup's HWND, or nullptr when the runtime is missing or
// the view failed to start (the caller then falls back to opening `url` externally).
HWND showPopup(HINSTANCE inst, HWND owner, int x, int y, int w, int h, const std::wstring& url);

// Shows the Chromium view as a CHILD window inside `parent` (client coordinates x, y, w, h) - an
// in-app overlay that does not leave the app window. Returns the child HWND, or nullptr on failure.
HWND showEmbedded(HINSTANCE inst, HWND parent, int x, int y, int w, int h, const std::wstring& url);

// Moves/resizes a view window created by showPopup / showEmbedded.
void move(HWND view, int x, int y, int w, int h);   // popup: screen coords; child: parent client coords

// Closes and destroys a view window created by showPopup / showEmbedded (safe on nullptr).
void close(HWND view);

} // namespace pdfbin::wv
