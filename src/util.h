// Small Win32/C++ helpers shared by the application layer.
#pragma once
#include <windows.h>
#include <optional>
#include <stdexcept>
#include <string>

namespace pdfbin::util {

// Thrown for failed HRESULTs and failing Win32 calls; what() carries the site and the error.
class WinError : public std::runtime_error {
public:
    WinError(const char* what, HRESULT hr);
    HRESULT hr() const noexcept { return m_hr; }
private:
    HRESULT m_hr;
};

void check(HRESULT hr, const char* what);   // throws WinError when FAILED(hr)
void check(BOOL ok, const char* what);      // throws WinError(GetLastError()) when !ok

std::wstring utf8ToWide(const std::string& utf8);
std::string  wideToUtf8(const std::wstring& wide);
inline std::wstring fromUtf8(const std::string& utf8) { return utf8ToWide(utf8); }
inline std::string  toUtf8(const std::wstring& wide) { return wideToUtf8(wide); }

// printf-style wide formatting into a std::wstring.
std::wstring format(const wchar_t* fmt, ...);

// DPI of the window (96 = 100 %). Requires Windows 10 1607+.
float dpiForWindow(HWND hwnd);
inline float dipScale(HWND hwnd) { return dpiForWindow(hwnd) / 96.0f; }

// Final path component ("C:\dir\file.pdf" -> "file.pdf").
std::wstring fileNamePart(const std::wstring& path);

// The first non-option argument of the command line, if any.
std::optional<std::wstring> fileFromCommandLine();

// Windows' "Choose your mode" app theme (true = dark apps).
bool isSystemDarkTheme();

// Case helpers for the command palette and tool search.
std::wstring lower(std::wstring s);
bool containsIgnoreCase(const std::wstring& haystack, const std::wstring& needle);

} // namespace pdfbin::util
