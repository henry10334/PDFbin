// Hostcheck stub for <wininet.h> (Linux syntax checking only; never built on Windows).
#pragma once
#include <windows.h>

extern "C" {

typedef void* HINTERNET;

constexpr DWORD INTERNET_OPEN_TYPE_PRECONFIG = 0;
constexpr DWORD INTERNET_SERVICE_HTTP = 1;
constexpr DWORD INTERNET_DEFAULT_HTTPS_PORT = 443;
constexpr DWORD INTERNET_FLAG_SECURE = 0x00800000;
constexpr DWORD INTERNET_FLAG_RELOAD = 0x80000000;

HINTERNET InternetOpenW(const wchar_t* agent, DWORD accessType, const wchar_t* proxy, const wchar_t* proxyBypass, DWORD flags);
HINTERNET InternetConnectW(HINTERNET session, const wchar_t* serverName, DWORD serverPort, const wchar_t* username, const wchar_t* password, DWORD service, DWORD flags, DWORD context);
HINTERNET HttpOpenRequestW(HINTERNET connect, const wchar_t* verb, const wchar_t* objectName, const wchar_t* version, const wchar_t* referer, const wchar_t** acceptTypes, DWORD flags, DWORD context);
BOOL HttpSendRequestW(HINTERNET request, const wchar_t* headers, DWORD headersLength, void* optional, DWORD optionalLength);
BOOL InternetReadFile(HINTERNET file, void* buffer, DWORD bytesToRead, DWORD* bytesRead);
BOOL InternetCloseHandle(HINTERNET handle);

} // extern "C"
