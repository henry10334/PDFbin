// PDFbin - app-wide diagnostic logging (build 61).
//
// Modelled on SumatraPDF's SumatraLog (in-memory buffer kept for crash
// reports + a file kept open and flushed per line + debugger output) and on
// PdfCraft's rotating desktop log (the previous run's log is preserved as
// .1/.2, a hard size cap, and logging must never crash the app).
//
// The log file is %APPDATA%\PDFbin\logs\pdfbin.log regardless of edition
// (settings.ini may live beside the exe; diagnostics always go to roaming
// app-data, where the WebView2 profile and crash reports already are).
// Every line is timestamped and carries level, category and thread id:
//
//   [2026-12-30 05:26:45.701] [INFO] [webview2] [tid=1234] ...
//
// Lines are also mirrored to OutputDebugString (DebugView), and the last 512
// lines are kept in a ring buffer so the crash handler can embed them in a
// crash report even when the crash itself prevented a flush.
//
// The shell calls initialize() once settings are loaded (the Preferences
// toggle stored in settings.ini), and setEnabled() when the toggle changes.
// Before initialize(), lines are buffered/debug-only; when disabled, nothing
// is written to disk at all. All entry points swallow every failure.
#pragma once
#include <windows.h>
#include <string>

namespace pdfbin::log {

enum class Level { Error, Warning, Info, Debug };

// Rotation happens on the first successful open of the process: pdfbin.log
// becomes pdfbin.1.log (the old .1 becomes .2), so the log of a crashed run
// survives the next start. When enabled, any lines buffered before the call
// are flushed to the new file. Safe to call more than once (= setEnabled).
void initialize(bool enabled);
void shutdown();                 // flush + close; later lines are debug-only
void setEnabled(bool enabled);   // the Preferences toggle, applied live
bool enabled() noexcept;
bool initialized() noexcept;

void write(Level level, const wchar_t* category, const std::wstring& message);
inline void error(const wchar_t* category, const std::wstring& message) { write(Level::Error, category, message); }
inline void warning(const wchar_t* category, const std::wstring& message) { write(Level::Warning, category, message); }
inline void info(const wchar_t* category, const std::wstring& message) { write(Level::Info, category, message); }
inline void debug(const wchar_t* category, const std::wstring& message) { write(Level::Debug, category, message); }

// Resolved locations (pure path computation; nothing is created here).
std::wstring logDirectory();     // %APPDATA%\PDFbin\logs
std::wstring logFilePath();      // ...\logs\pdfbin.log
std::wstring crashDirectory();   // %APPDATA%\PDFbin\crashinfo

// Creates the directory and any missing parents. False when it cannot.
bool ensureDirectory(const std::wstring& path);

// Crash support: in reduced mode write() goes to the debugger only - no
// locks, no allocation-heavy formatting, no file I/O - so the dump thread
// can safely copy the ring buffer while other threads are crashing.
void setReducedLogging(bool reduced) noexcept;
bool reducedLogging() noexcept;
// Appends the recent-lines ring buffer (oldest first) to an open file.
// Returns false without touching the file when the logger lock is held
// (the crashing thread was inside logging); the caller notes that instead.
bool appendRecentLines(HANDLE file);

} // namespace pdfbin::log
