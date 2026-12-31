// PDFbin - app-wide diagnostic logging (build 61). See app_log.h.
#include "core/app_log.h"

#include <array>
#include <atomic>
#include <cwchar>
#include <mutex>

namespace pdfbin::log {
namespace {

constexpr ULONGLONG kMaxLogFileBytes = 16ull * 1024 * 1024;  // PdfCraft's cap
constexpr size_t kRecentLineCount = 512;                     // ring buffer for crash reports

std::mutex g_mutex;
HANDLE g_file = INVALID_HANDLE_VALUE;
bool g_rotated = false;
bool g_capped = false;
ULONGLONG g_fileBytes = 0;
ULONGLONG g_lastFlushTick = 0;   // GetTickCount64 of the last FlushFileBuffers
size_t g_sinceFlush = 0;         // bytes written since that flush
std::atomic<bool> g_initialized{false};
std::atomic<bool> g_fileEnabled{false};
std::atomic<bool> g_reduced{false};
std::array<std::wstring, kRecentLineCount> g_recent;
size_t g_recentHead = 0;    // next slot to overwrite
size_t g_recentCount = 0;   // valid entries (<= kRecentLineCount)

bool wideToUtf8(const std::wstring& wide, std::string& out)
{
    out.clear();
    if (wide.empty())
        return true;
    const int need = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (need <= 0)
        return false;
    out.assign(static_cast<size_t>(need), '\0');
    const int got = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), out.data(), need, nullptr, nullptr);
    if (got <= 0) {
        out.clear();
        return false;
    }
    out.resize(static_cast<size_t>(got));
    return true;
}

std::wstring joinPath(const std::wstring& directory, const wchar_t* name)
{
    if (directory.empty())
        return name;
    const wchar_t last = directory.back();
    if (last == L'\\' || last == L'/')
        return directory + name;
    return directory + L"\\" + name;
}

// %APPDATA%\PDFbin (the roaming app-data folder the WebView2 profile and the
// build-58+ diagnostics already use), with %TEMP%\PDFbin as the fallback when
// APPDATA is unavailable.
std::wstring roamingPdfbinDirectory()
{
    const DWORD need = GetEnvironmentVariableW(L"APPDATA", nullptr, 0);
    if (need > 0) {
        std::wstring buf(static_cast<size_t>(need), L'\0');
        const DWORD got = GetEnvironmentVariableW(L"APPDATA", buf.data(), need);
        if (got > 0 && got < need) {
            buf.resize(got);
            return joinPath(buf, L"PDFbin");
        }
    }
    wchar_t temp[MAX_PATH] = {};
    if (GetTempPathW(MAX_PATH, temp) > 0 && temp[0])
        return joinPath(temp, L"PDFbin");
    return std::wstring();
}

const wchar_t* levelName(Level level)
{
    switch (level) {
    case Level::Error:   return L"ERROR";
    case Level::Warning: return L"WARN";
    case Level::Info:    return L"INFO";
    case Level::Debug:   return L"DBG";
    }
    return L"INFO";
}

std::wstring formatLine(Level level, const wchar_t* category, const std::wstring& message)
{
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t stamp[128] = {};   // build 63: 48 truncated long categories/tids mid-prefix (field logs)
    swprintf(stamp, 128, L"[%04d-%02d-%02d %02d:%02d:%02d.%03d] [%-5s] [%s] [tid=%lu] ",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
             levelName(level), category && category[0] ? category : L"app",
             static_cast<unsigned long>(GetCurrentThreadId()));
    return std::wstring(stamp) + message;
}

void ringPushLocked(const std::wstring& line)
{
    g_recent[g_recentHead] = line;
    g_recentHead = (g_recentHead + 1) % kRecentLineCount;
    if (g_recentCount < kRecentLineCount)
        ++g_recentCount;
}

void flushLocked()
{
    if (g_file == INVALID_HANDLE_VALUE)
        return;
    FlushFileBuffers(g_file);
    g_sinceFlush = 0;
    g_lastFlushTick = GetTickCount64();
}

// Build 62 flush policy: writes sit in the OS cache and are flushed on Error
// lines, at most once a second, every 256 KiB, and at close/shutdown. (Build 61
// flushed per line, putting a synchronous write on every UI-thread log call;
// crash fidelity does not need it - the ring buffer feeds crash reports.)
void rawWriteLocked(const std::string& bytes, bool forceFlush)
{
    if (g_file == INVALID_HANDLE_VALUE || bytes.empty())
        return;
    DWORD written = 0;
    if (WriteFile(g_file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) && written > 0) {
        g_fileBytes += written;
        g_sinceFlush += written;
    }
    if (forceFlush || g_sinceFlush >= 256 * 1024 ||
        (g_sinceFlush > 0 && GetTickCount64() - g_lastFlushTick >= 1000))
        flushLocked();
}

void writeLineToFileLocked(const std::wstring& line, bool forceFlush)
{
    if (!g_fileEnabled.load(std::memory_order_relaxed) || g_file == INVALID_HANDLE_VALUE || g_capped)
        return;
    std::string bytes;
    if (!wideToUtf8(line + L"\r\n", bytes))
        return;
    if (g_fileBytes + bytes.size() > kMaxLogFileBytes) {
        // One explanatory note, then silence on disk (the ring buffer and the
        // debugger keep recording, so a crash report still shows the tail).
        std::string note;
        if (wideToUtf8(L"--- log size cap (16 MiB) reached; further lines are kept in memory only ---\r\n", note))
            rawWriteLocked(note, true);
        g_capped = true;
        return;
    }
    rawWriteLocked(bytes, forceFlush);
}

void flushRingLocked()
{
    const size_t oldest = g_recentCount < kRecentLineCount ? 0 : g_recentHead;
    for (size_t i = 0; i < g_recentCount; ++i)
        writeLineToFileLocked(g_recent[(oldest + i) % kRecentLineCount], false);
}

bool openLocked()
{
    const std::wstring directory = logDirectory();
    if (directory.empty() || !ensureDirectory(directory))
        return false;
    const std::wstring path = joinPath(directory, L"pdfbin.log");
    if (!g_rotated) {
        // Keep the crashed run's log: current -> .1, previous .1 -> .2 (the
        // old .2 is discarded). Best-effort: failures just mean we append.
        const std::wstring one = joinPath(directory, L"pdfbin.1.log");
        const std::wstring two = joinPath(directory, L"pdfbin.2.log");
        DeleteFileW(two.c_str());
        MoveFileExW(one.c_str(), two.c_str(), MOVEFILE_REPLACE_EXISTING);
        MoveFileExW(path.c_str(), one.c_str(), MOVEFILE_REPLACE_EXISTING);
        g_rotated = true;
    }
    g_file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                         OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (g_file == INVALID_HANDLE_VALUE)
        return false;
    LARGE_INTEGER size{};
    g_fileBytes = (GetFileSizeEx(g_file, &size) && size.QuadPart > 0) ? static_cast<ULONGLONG>(size.QuadPart) : 0;
    g_capped = g_fileBytes >= kMaxLogFileBytes;
    g_sinceFlush = 0;
    g_lastFlushTick = GetTickCount64();
    return true;
}

void closeLocked()
{
    if (g_file != INVALID_HANDLE_VALUE) {
        FlushFileBuffers(g_file);
        CloseHandle(g_file);
        g_file = INVALID_HANDLE_VALUE;
    }
    g_fileBytes = 0;
    g_sinceFlush = 0;
}

void setEnabledLocked(bool enabled)
{
    if (enabled == g_fileEnabled.load(std::memory_order_relaxed) && (!enabled || g_file != INVALID_HANDLE_VALUE))
        return;
    if (!enabled) {
        if (g_file != INVALID_HANDLE_VALUE) {
            std::string note;
            if (wideToUtf8(formatLine(Level::Info, L"app", L"diagnostic logging disabled by user") + L"\r\n", note))
                rawWriteLocked(note, false);   // closeLocked() flushes right below
        }
        closeLocked();
        g_fileEnabled.store(false, std::memory_order_relaxed);
        return;
    }
    g_fileEnabled.store(true, std::memory_order_relaxed);
    if (g_file == INVALID_HANDLE_VALUE)
        openLocked();
}

} // namespace

bool ensureDirectory(const std::wstring& path)
{
    if (path.empty())
        return false;
    for (size_t i = 1; i < path.size(); ++i) {
        if (path[i] == L'\\' || path[i] == L'/') {
            const std::wstring prefix = path.substr(0, i);
            if (!prefix.empty())
                CreateDirectoryW(prefix.c_str(), nullptr);  // already-there is fine
        }
    }
    CreateDirectoryW(path.c_str(), nullptr);
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

std::wstring logDirectory()
{
    const std::wstring root = roamingPdfbinDirectory();
    return root.empty() ? std::wstring() : joinPath(root, L"logs");
}

std::wstring logFilePath()
{
    const std::wstring dir = logDirectory();
    return dir.empty() ? std::wstring() : joinPath(dir, L"pdfbin.log");
}

std::wstring crashDirectory()
{
    const std::wstring root = roamingPdfbinDirectory();
    return root.empty() ? std::wstring() : joinPath(root, L"crashinfo");
}

void initialize(bool enabled)
{
    try {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_initialized.load(std::memory_order_relaxed)) {
            setEnabledLocked(enabled);
            return;
        }
        g_initialized.store(true, std::memory_order_relaxed);
        if (enabled) {
            g_fileEnabled.store(true, std::memory_order_relaxed);
            if (openLocked()) {
                flushRingLocked();   // everything buffered during early start-up
                flushLocked();       // ...and onto disk right away
            }
        } else {
            // The user turned logging off in a previous run: this run's early
            // lines must not materialise later, so the buffer is discarded.
            g_fileEnabled.store(false, std::memory_order_relaxed);
            g_recentHead = 0;
            g_recentCount = 0;
        }
    } catch (...) {
        // Logging must never break the app.
    }
}

void shutdown()
{
    try {
        std::lock_guard<std::mutex> lock(g_mutex);
        closeLocked();
        g_fileEnabled.store(false, std::memory_order_relaxed);
        g_initialized.store(false, std::memory_order_relaxed);
    } catch (...) {
    }
}

void setEnabled(bool enabled)
{
    try {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (!g_initialized.load(std::memory_order_relaxed)) {
            g_fileEnabled.store(enabled, std::memory_order_relaxed);
            return;
        }
        setEnabledLocked(enabled);
    } catch (...) {
    }
}

bool enabled() noexcept
{
    return g_fileEnabled.load(std::memory_order_relaxed);
}

bool initialized() noexcept
{
    return g_initialized.load(std::memory_order_relaxed);
}

void write(Level level, const wchar_t* category, const std::wstring& message)
{
    try {
        if (g_reduced.load(std::memory_order_relaxed)) {
            OutputDebugStringW(message.c_str());   // crash in progress: no locks/files
            return;
        }
        const std::wstring line = formatLine(level, category, message);
        OutputDebugStringW((line + L"\r\n").c_str());
        std::lock_guard<std::mutex> lock(g_mutex);
        ringPushLocked(line);
        if (g_initialized.load(std::memory_order_relaxed))
            writeLineToFileLocked(line, level == Level::Error);
    } catch (...) {
        // Logging must never break the app.
    }
}

void setReducedLogging(bool reduced) noexcept
{
    g_reduced.store(reduced, std::memory_order_relaxed);
}

bool reducedLogging() noexcept
{
    return g_reduced.load(std::memory_order_relaxed);
}

bool appendRecentLines(HANDLE file)
{
    if (!file || file == INVALID_HANDLE_VALUE)
        return false;
    std::unique_lock<std::mutex> lock(g_mutex, std::try_to_lock);
    if (!lock.owns_lock())
        return false;
    try {
        const size_t oldest = g_recentCount < kRecentLineCount ? 0 : g_recentHead;
        for (size_t i = 0; i < g_recentCount; ++i) {
            std::string bytes;
            if (wideToUtf8(g_recent[(oldest + i) % kRecentLineCount] + L"\r\n", bytes)) {
                DWORD written = 0;
                WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
            }
        }
    } catch (...) {
        return false;
    }
    return true;
}

} // namespace pdfbin::log
