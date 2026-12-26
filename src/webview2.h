// PDFbin - an embedded Chromium view (Microsoft WebView2) for the in-app web/AI search.
//
// WebView2Loader.dll is loaded dynamically (no import library). A complete fixed-version
// runtime (loader DLL + msedgewebview2.exe) is looked for first in the app folder
// (<exe>\WebView2\<version>\, the installer layout) and BESIDE the main folder (the portable
// layout, e.g. a WebView2 folder next to the PDFbin folder), then in the installed Evergreen
// runtime (EdgeUpdate registry version, else the newest Application folder); when none is
// present, available() is false and the caller falls back to the external browser.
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
