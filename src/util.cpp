#include "util.h"
#include <shellapi.h>
#include <winreg.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace pdfbin::util {

WinError::WinError(const char* what, HRESULT hr)
    : std::runtime_error([&] {
          char text[512] = {};
          FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                         static_cast<DWORD>(hr), 0, text, sizeof text, nullptr);
          char buf[1024];
          snprintf(buf, sizeof buf, "%s failed: %s (0x%08lX)", what, text,
                   static_cast<unsigned long>(static_cast<uint32_t>(hr)));
          return std::string(buf);
      }()),
      m_hr(hr)
{
}

void check(HRESULT hr, const char* what)
{
    if (FAILED(hr))
        throw WinError(what, hr);
}

void check(BOOL ok, const char* what)
{
    if (!ok)
        throw WinError(what, HRESULT_FROM_WIN32(GetLastError()));
}

std::wstring utf8ToWide(const std::string& utf8)
{
    if (utf8.empty())
        return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    std::wstring wide(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(), n);
    return wide;
}

std::string wideToUtf8(const std::wstring& wide)
{
    if (wide.empty())
        return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    std::string utf8(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), utf8.data(), n, nullptr, nullptr);
    return utf8;
}

std::wstring format(const wchar_t* fmt, ...)
{
    // Grow on truncation instead of silently clipping long messages at a fixed buffer size.
    std::vector<wchar_t> buf(1024);
    for (;;) {
        va_list args;
        va_start(args, fmt);
        const int n = _vsnwprintf_s(buf.data(), static_cast<unsigned int>(buf.size()), _TRUNCATE, fmt, args);
        va_end(args);
        if (n >= 0)
            return std::wstring(buf.data(), static_cast<size_t>(n));
        if (buf.size() >= (1u << 16))
            return std::wstring(buf.data());   // give up: truncated, still NUL-terminated
        buf.resize(buf.size() * 2);
    }
}

float dpiForWindow(HWND hwnd)
{
    const UINT dpi = GetDpiForWindow(hwnd);
    return dpi == 0 ? 96.0f : static_cast<float>(dpi);
}

std::wstring fileNamePart(const std::wstring& path)
{
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

std::optional<std::wstring> fileFromCommandLine()
{
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv)
        return std::nullopt;
    std::optional<std::wstring> file;
    for (int i = 1; i < argc; ++i) {
        if (argv[i][0] != L'-') {
            file = argv[i];
            break;
        }
    }
    LocalFree(argv);
    return file;
}

bool isSystemDarkTheme()
{
    DWORD value = 0, size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS)
        return value == 0;
    return false;
}

std::wstring lower(std::wstring s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) {
        return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c - L'A' + L'a') : c;
    });
    return s;
}

bool containsIgnoreCase(const std::wstring& haystack, const std::wstring& needle)
{
    return lower(haystack).find(lower(needle)) != std::wstring::npos;
}

} // namespace pdfbin::util

