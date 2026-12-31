// PDFbin - crash reporting (build 61). See crash_handler.h.
//
// Structure follows SumatraPDF's CrashHandler: the faulting thread only
// claims the crash, publishes the exception pointers and waits; a dedicated
// dump thread (created at install time) builds the text report and writes
// the minidump while the faulting thread is stopped inside the handler, so
// its stack is still walkable and the report can read the logger's ring
// buffer without racing the dying thread.
#include <windows.h>
#include <DbgHelp.h>
#include <TlHelp32.h>

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <exception>
#include <new.h>
#include <string>
#include <wctype.h>

#include "core/app_log.h"
#include "core/crash_handler.h"
#include "util.h"
#include "version.h"

namespace pdfbin::crash {
namespace {

volatile LONG g_enabled = 1;
volatile LONG g_started = 0;
volatile LONG g_claimed = 0;
volatile LONG g_crashed = 0;
HANDLE g_dumpEvent = nullptr;
HANDLE g_dumpThread = nullptr;
DWORD g_dumpThreadId = 0;
ULONGLONG g_startTick = 0;
MINIDUMP_EXCEPTION_INFORMATION g_mei{};
LPTOP_LEVEL_EXCEPTION_FILTER g_prevFilter = nullptr;
PVOID g_vectored = nullptr;
std::wstring g_txtPath;
std::wstring g_dumpPath;

// Synthesized exception for the CRT paths (terminate/abort/invalid
// parameter/out-of-memory) that never reach the SEH filters.
constexpr DWORD kSyntheticCrashCode = 0xE0444247;  // 'DBGR': customer-defined, cannot collide
constexpr DWORD kHeapCorruptionCode = 0xC0000374;  // STATUS_HEAP_CORRUPTION
EXCEPTION_RECORD g_synthRec{};
CONTEXT g_synthCtx{};
EXCEPTION_POINTERS g_synthPtrs{};
bool g_symReady = false;   // DbgHelp symbol engine initialized (dump thread only)
// Invalid-parameter details stashed by onInvalidParameter (build 64) so the report can
// name the exact CRT validation that failed. The pointers are to CRT-owned static
// strings and stay valid for the process lifetime.
const wchar_t* g_invExpr = nullptr;
const wchar_t* g_invFunc = nullptr;
const wchar_t* g_invFile = nullptr;
unsigned int g_invLine = 0;

bool reportingEnabled()
{
    return InterlockedCompareExchange(const_cast<LONG*>(&g_enabled), 1, 1) != 0;
}

std::wstring widenAscii(const char* s)
{
    std::wstring out;
    if (s)
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p)
            out += static_cast<wchar_t>(*p);
    return out;
}

std::wstring hex64(unsigned long long v)
{
    wchar_t buf[32] = {};
    swprintf(buf, 32, L"0x%I64X", v);
    return buf;
}

void appendLine(std::wstring& out, const std::wstring& line)
{
    out += line;
    out += L"\r\n";
}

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

const wchar_t* exceptionName(DWORD code)
{
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION:         return L"ACCESS_VIOLATION";
    case EXCEPTION_DATATYPE_MISALIGNMENT:    return L"DATATYPE_MISALIGNMENT";
    case EXCEPTION_BREAKPOINT:               return L"BREAKPOINT";
    case EXCEPTION_SINGLE_STEP:              return L"SINGLE_STEP";
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:    return L"ARRAY_BOUNDS_EXCEEDED";
    case EXCEPTION_FLT_DENORMAL_OPERAND:     return L"FLT_DENORMAL_OPERAND";
    case EXCEPTION_FLT_DIVIDE_BY_ZERO:       return L"FLT_DIVIDE_BY_ZERO";
    case EXCEPTION_FLT_INEXACT_RESULT:       return L"FLT_INEXACT_RESULT";
    case EXCEPTION_FLT_INVALID_OPERATION:    return L"FLT_INVALID_OPERATION";
    case EXCEPTION_FLT_OVERFLOW:             return L"FLT_OVERFLOW";
    case EXCEPTION_FLT_STACK_CHECK:          return L"FLT_STACK_CHECK";
    case EXCEPTION_FLT_UNDERFLOW:            return L"FLT_UNDERFLOW";
    case EXCEPTION_INT_DIVIDE_BY_ZERO:       return L"INT_DIVIDE_BY_ZERO";
    case EXCEPTION_INT_OVERFLOW:             return L"INT_OVERFLOW";
    case EXCEPTION_PRIV_INSTRUCTION:         return L"PRIV_INSTRUCTION";
    case EXCEPTION_IN_PAGE_ERROR:            return L"IN_PAGE_ERROR";
    case EXCEPTION_ILLEGAL_INSTRUCTION:      return L"ILLEGAL_INSTRUCTION";
    case EXCEPTION_NONCONTINUABLE_EXCEPTION: return L"NONCONTINUABLE_EXCEPTION";
    case EXCEPTION_STACK_OVERFLOW:           return L"STACK_OVERFLOW";
    case EXCEPTION_INVALID_DISPOSITION:      return L"INVALID_DISPOSITION";
    case EXCEPTION_GUARD_PAGE:               return L"GUARD_PAGE";
    case EXCEPTION_INVALID_HANDLE:           return L"INVALID_HANDLE";
    case STATUS_HEAP_CORRUPTION:             return L"HEAP_CORRUPTION";
    case STATUS_INVALID_PARAMETER:           return L"INVALID_PARAMETER";
    case STATUS_NO_MEMORY:                   return L"NO_MEMORY";
    case STATUS_STACK_BUFFER_OVERRUN:        return L"STACK_BUFFER_OVERRUN";
    case kSyntheticCrashCode:                return L"PDFBIN_SYNTHETIC (terminate/abort/invalid-parameter/new)";
    default:                                 return L"(unknown)";
    }
}

bool moduleForAddress(const void* addr, std::wstring& modulePath, ULONGLONG& offset)
{
    HMODULE mod = nullptr;
    const DWORD flags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;
    if (!addr || !GetModuleHandleExW(flags, static_cast<LPCWSTR>(addr), &mod) || !mod)
        return false;
    wchar_t buf[4096] = {};
    const DWORD n = GetModuleFileNameW(mod, buf, 4096);
    modulePath = n ? std::wstring(buf, n) : L"(unknown module)";
    offset = static_cast<unsigned long long>(reinterpret_cast<ULONGLONG>(addr) - reinterpret_cast<ULONGLONG>(mod));
    return true;
}

std::wstring fileNameOf(const std::wstring& path)
{
    const size_t pos = path.find_last_of(L"\\/");
    return pos == std::wstring::npos ? path : path.substr(pos + 1);
}

// Walks the crashed thread's stack from its exception context. POD-only
// frame (fixed buffers, no C++ objects) so the __try guard is legal - there
// is nothing here that needs unwinding.
int walkStack(const CONTEXT* ctx, wchar_t* out, size_t outChars)
{
    int frames = 0;
    size_t used = 0;
    if (outChars)
        out[0] = L'\0';
    __try {
        const HANDLE proc = GetCurrentProcess();
        const HANDLE thr = GetCurrentThread();
        if (!g_symReady) {
            SymSetOptions(SYMOPT_UNDNAME | SYMOPT_LOAD_LINES | SYMOPT_DEFERRED_LOADS | SYMOPT_FAIL_CRITICAL_ERRORS);
            g_symReady = SymInitializeW(proc, nullptr, TRUE) != FALSE;
        }
        STACKFRAME64 frame{};
#if defined(_M_X64)
        frame.AddrPC.Offset = ctx->Rip;
        frame.AddrPC.Mode = AddrModeFlat;
        frame.AddrStack.Offset = ctx->Rsp;
        frame.AddrStack.Mode = AddrModeFlat;
        frame.AddrFrame.Offset = ctx->Rbp;
        frame.AddrFrame.Mode = AddrModeFlat;
        const DWORD machine = IMAGE_FILE_MACHINE_AMD64;
#elif defined(_M_IX86)
        frame.AddrPC.Offset = ctx->Eip;
        frame.AddrPC.Mode = AddrModeFlat;
        frame.AddrStack.Offset = ctx->Esp;
        frame.AddrStack.Mode = AddrModeFlat;
        frame.AddrFrame.Offset = ctx->Ebp;
        frame.AddrFrame.Mode = AddrModeFlat;
        const DWORD machine = IMAGE_FILE_MACHINE_I386;
#else
        (void)ctx;
        return -3;
#endif
        for (int i = 0; i < 64; ++i) {
            if (!StackWalk64(machine, proc, thr, &frame, const_cast<CONTEXT*>(ctx), nullptr,
                             SymFunctionTableAccess64, SymGetModuleBase64, nullptr))
                break;
            if (frame.AddrPC.Offset == 0)
                break;
            ++frames;

            wchar_t modPath[1024] = {};
            const wchar_t* modName = L"(unknown)";
            ULONGLONG modOffset = frame.AddrPC.Offset;
            HMODULE mod = nullptr;
            if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   reinterpret_cast<LPCWSTR>(static_cast<ULONG_PTR>(frame.AddrPC.Offset)), &mod) && mod) {
                const DWORD n = GetModuleFileNameW(mod, modPath, 1024);
                if (n) {
                    const wchar_t* slash = wcsrchr(modPath, L'\\');
                    modName = slash ? slash + 1 : modPath;
                    modOffset = frame.AddrPC.Offset - static_cast<DWORD64>(reinterpret_cast<ULONG_PTR>(mod));
                }
            }

            wchar_t symName[512] = {};
            DWORD64 symDisp = 0;
            bool haveSym = false;
            if (g_symReady) {
                alignas(SYMBOL_INFOW) char symBuf[sizeof(SYMBOL_INFOW) + 512 * sizeof(wchar_t)] = {};
                SYMBOL_INFOW* sym = reinterpret_cast<SYMBOL_INFOW*>(symBuf);
                sym->SizeOfStruct = sizeof(SYMBOL_INFOW);
                sym->MaxNameLen = 512;
                if (SymFromAddrW(proc, frame.AddrPC.Offset, &symDisp, sym) && sym->NameLen > 0) {
                    haveSym = true;
                    DWORD len = sym->NameLen < 511 ? sym->NameLen : 511;
                    for (DWORD k = 0; k < len; ++k)
                        symName[k] = sym->Name[k];
                    symName[len] = L'\0';
                }
            }

            wchar_t line[2048] = {};
            if (haveSym)
                swprintf(line, 2048, L"  #%02d %s!%s+0x%I64X\r\n", frames, modName, symName,
                         static_cast<unsigned long long>(symDisp));
            else
                swprintf(line, 2048, L"  #%02d %s+0x%I64X\r\n", frames, modName,
                         static_cast<unsigned long long>(modOffset));
            const size_t len = wcslen(line);
            if (used + len + 1 >= outChars)
                break;
            for (size_t k = 0; k < len; ++k)
                out[used + k] = line[k];
            used += len;
            out[used] = L'\0';
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        const wchar_t* note = L"  (stack walk faulted)\r\n";
        const size_t len = wcslen(note);
        if (used + len + 1 < outChars) {
            for (size_t k = 0; k < len; ++k)
                out[used + k] = note[k];
            used += len;
            out[used] = L'\0';
        }
    }
    return frames;
}

std::wstring regString(HKEY root, const wchar_t* subKey, const wchar_t* valueName)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subKey, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
        return std::wstring();
    DWORD type = 0;
    DWORD bytes = 0;
    if (RegQueryValueExW(key, valueName, nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS || bytes == 0) {
        RegCloseKey(key);
        return std::wstring();
    }
    std::wstring buf(bytes / sizeof(wchar_t) + 1, L'\0');
    DWORD got = static_cast<DWORD>(buf.size() * sizeof(wchar_t));
    if (RegQueryValueExW(key, valueName, nullptr, &type, reinterpret_cast<LPBYTE>(buf.data()), &got) != ERROR_SUCCESS) {
        RegCloseKey(key);
        return std::wstring();
    }
    RegCloseKey(key);
    buf.resize(got / sizeof(wchar_t));
    const size_t nul = buf.find(L'\0');   // REG_MULTI_SZ: first string is the useful one
    if (nul != std::wstring::npos)
        buf.resize(nul);
    return buf;
}

std::wstring lowerCopy(const std::wstring& s)
{
    std::wstring out = s;
    for (wchar_t& c : out)
        c = static_cast<wchar_t>(towlower(c));
    return out;
}

void appendSystemInfo(std::wstring& r)
{
    // OS version (RtlGetVersion: undocumented but stable, and unmolested by the
    // compatibility lies GetVersionEx tells modern apps).
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOEXW*);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    auto rtlGetVersion = ntdll ? reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion")) : nullptr;
    OSVERSIONINFOEXW os{};
    os.dwOSVersionInfoSize = sizeof(os);
    if (rtlGetVersion && rtlGetVersion(&os) == 0) {
        wchar_t buf[256] = {};
        swprintf(buf, 256, L"OS: Windows %lu.%lu build %lu.%lu",
                 static_cast<unsigned long>(os.dwMajorVersion), static_cast<unsigned long>(os.dwMinorVersion),
                 static_cast<unsigned long>(os.dwBuildNumber & 0xFFFF), static_cast<unsigned long>(os.dwPlatformId));
        appendLine(r, buf);
    }

    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    appendLine(r, L"Number Of Processors: " + std::to_wstring(si.dwNumberOfProcessors));

    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        wchar_t buf[256] = {};
        swprintf(buf, 256, L"Physical Memory: %.2f GB  Commit Charge Limit: %.2f GB  Memory Used: %lu%%",
                 static_cast<double>(ms.ullTotalPhys) / (1024.0 * 1024.0 * 1024.0),
                 static_cast<double>(ms.ullTotalPageFile) / (1024.0 * 1024.0 * 1024.0),
                 static_cast<unsigned long>(ms.dwMemoryLoad));
        appendLine(r, buf);
    }

    const std::wstring cpu = regString(HKEY_LOCAL_MACHINE,
                                       L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString");
    if (!cpu.empty())
        appendLine(r, L"Processor: " + cpu);

    // Graphics drivers (Sumatra reads the same keys): WebView2/GPU trouble
    // often starts here, so name the driver that is actually loaded.
    for (int i = 0; i < 4; ++i) {
        wchar_t sub[128] = {};
        swprintf(sub, 128, L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}\\0%d", i);
        const std::wstring desc = regString(HKEY_LOCAL_MACHINE, sub, L"DriverDesc");
        if (desc.empty())
            break;
        std::wstring line = L"Graphics driver " + std::to_wstring(i) + L": " + desc;
        const std::wstring ver = regString(HKEY_LOCAL_MACHINE, sub, L"DriverVersion");
        if (!ver.empty())
            line += L" (driver " + ver + L")";
        const std::wstring umd = regString(HKEY_LOCAL_MACHINE, sub, L"UserModeDriverName");
        if (!umd.empty())
            line += L"  UserModeDriverName: " + umd;
        appendLine(r, line);
    }
}

void appendModules(std::wstring& r)
{
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, GetCurrentProcessId());
    if (!snap || snap == INVALID_HANDLE_VALUE)
        return;
    std::wstring body;
    int count = 0;
    MODULEENTRY32W me{};
    me.dwSize = sizeof(me);
    if (Module32FirstW(snap, &me)) {
        do {
            if (count >= 512)
                break;
            ++count;
            wchar_t head[96] = {};
            swprintf(head, 96, L"  0x%I64X 0x%08lX  ", static_cast<unsigned long long>(reinterpret_cast<ULONGLONG>(me.modBaseAddr)),
                     static_cast<unsigned long>(me.modBaseSize));
            appendLine(body, std::wstring(head) + me.szExePath);
        } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);
    appendLine(r, L"Loaded modules (" + std::to_wstring(count) + L"):");
    r += body;
}

void appendRelatedProcesses(std::wstring& r)
{
    wchar_t exeBuf[4096] = {};
    const DWORD n = GetModuleFileNameW(nullptr, exeBuf, 4096);
    const std::wstring selfName = n ? fileNameOf(std::wstring(exeBuf, n)) : L"PDFbin.exe";

    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (!snap || snap == INVALID_HANDLE_VALUE)
        return;
    std::wstring body;
    int total = 0;
    int related = 0;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            ++total;
            const std::wstring name = pe.szExeFile;
            const std::wstring low = lowerCopy(name);
            const bool interesting = low.find(L"webview2") != std::wstring::npos ||
                                     low.find(L"msedge") != std::wstring::npos ||
                                     _wcsicmp(name.c_str(), selfName.c_str()) == 0;
            if (!interesting)
                continue;
            ++related;
            std::wstring path = name;
            if (HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID)) {
                wchar_t buf[4096] = {};
                DWORD sz = 4096;
                if (QueryFullProcessImageNameW(proc, 0, buf, &sz) && sz > 0)
                    path = std::wstring(buf, sz);
                CloseHandle(proc);
            }
            appendLine(body, L"  pid " + std::to_wstring(pe.th32ProcessID) + L" ppid " +
                                 std::to_wstring(pe.th32ParentProcessID) + L"  " + path);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    appendLine(r, L"Processes: " + std::to_wstring(total) + L" total; related (PDFbin / WebView2 / Edge) instances: " +
                      std::to_wstring(related));
    r += body;
}

void buildReport(std::wstring& r)
{
    appendLine(r, L"PDFbin crash report");
    appendLine(r, L"==================");
    appendLine(r, L"Version: " + widenAscii(PDFBIN_VERSION_FULL_STRING));

    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t when[64] = {};
    swprintf(when, 64, L"Time: %04d-%02d-%02d %02d:%02d:%02d.%03d", st.wYear, st.wMonth, st.wDay,
             st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    appendLine(r, when);

    wchar_t exeBuf[4096] = {};
    const DWORD en = GetModuleFileNameW(nullptr, exeBuf, 4096);
    appendLine(r, L"Exe: " + std::wstring(en ? exeBuf : L"(unknown)"));
    appendLine(r, L"Command line: " + std::wstring(GetCommandLineW()));
    appendLine(r, L"Process: pid " + std::to_wstring(GetCurrentProcessId()) + L", uptime " +
                      std::to_wstring((GetTickCount64() - g_startTick) / 1000) + L" s");
    appendLine(r, L"Dump file: " + g_dumpPath);
    appendLine(r, L"Log file: " + log::logFilePath());
    appendLine(r, L"");

    appendSystemInfo(r);
    appendLine(r, L"");

    const EXCEPTION_POINTERS* ep = g_mei.ExceptionPointers;
    if (ep && ep->ExceptionRecord) {
        const EXCEPTION_RECORD* rec = ep->ExceptionRecord;
        appendLine(r, L"Exception: " + hex64(rec->ExceptionCode) + L" " + std::wstring(exceptionName(rec->ExceptionCode)));
        appendLine(r, L"Thread: " + std::to_wstring(g_mei.ThreadId));

        std::wstring modPath;
        ULONGLONG off = 0;
        if (moduleForAddress(rec->ExceptionAddress, modPath, off))
            appendLine(r, L"Faulting IP: " + hex64(reinterpret_cast<ULONGLONG>(rec->ExceptionAddress)) + L"  " +
                              fileNameOf(modPath) + L"+" + hex64(off) + L"  (" + modPath + L")");
        else
            appendLine(r, L"Faulting IP: " + hex64(reinterpret_cast<ULONGLONG>(rec->ExceptionAddress)) + L"  (no module)");

        if (rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && rec->NumberParameters >= 2) {
            const ULONG_PTR kind = rec->ExceptionInformation[0];
            const wchar_t* what = kind == 0 ? L"reading" : (kind == 1 ? L"writing" : (kind == 8 ? L"executing" : L"accessing"));
            appendLine(r, L"Fault: " + std::wstring(what) + L" address " +
                              hex64(static_cast<unsigned long long>(rec->ExceptionInformation[1])));
        }
        if (rec->ExceptionCode == kSyntheticCrashCode && g_invExpr) {
            appendLine(r, util::format(L"Invalid parameter: expression=%s function=%s file=%s line=%u",
                                       g_invExpr, g_invFunc ? g_invFunc : L"?",
                                       g_invFile ? g_invFile : L"?", g_invLine));
        }
        appendLine(r, L"");

        appendLine(r, L"Stack (crashed thread):");
        if (ep->ContextRecord) {
            // Walk a COPY: StackWalk64 advances the context in place, and the
            // minidump written afterwards must see the original fault context.
            CONTEXT copy = *ep->ContextRecord;
            wchar_t stackBuf[64 * 1024] = {};
            const int frames = walkStack(&copy, stackBuf, 64 * 1024);
            if (frames > 0)
                r += stackBuf;
            else
                appendLine(r, L"  (stack unavailable)");
        } else {
            appendLine(r, L"  (no context on record)");
        }
        appendLine(r, L"");
    }

    appendModules(r);
    appendLine(r, L"");
    appendRelatedProcesses(r);
}

// Sumatra's callback: don't drag every module's full image into the dump,
// only the ones the captured memory actually references.
BOOL CALLBACK dumpCallback(PVOID, PMINIDUMP_CALLBACK_INPUT in, PMINIDUMP_CALLBACK_OUTPUT out)
{
    if (!in || !out)
        return FALSE;
    if (in->CallbackType == ModuleCallback && !(out->ModuleWriteFlags & ModuleReferencedByMemory))
        out->ModuleWriteFlags &= ~ModuleWriteModule;
    return TRUE;
}

void writeTextReport(const std::wstring& report)
{
    log::ensureDirectory(log::crashDirectory());
    HANDLE file = CreateFileW(g_txtPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (!file || file == INVALID_HANDLE_VALUE)
        return;
    auto writeWide = [&](const std::wstring& text) {
        std::string bytes;
        if (wideToUtf8(text, bytes)) {
            DWORD written = 0;
            WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
        }
    };
    writeWide(report);
    writeWide(L"\r\n-------- Recent log lines (newest last) --------\r\n");
    if (!log::appendRecentLines(file))
        writeWide(L"(unavailable: the logger lock was held by the crashing thread)\r\n");
    writeWide(L"\r\n-------- End of crash report --------\r\n");
    FlushFileBuffers(file);
    CloseHandle(file);
}

void writeMinidump(const std::wstring& report)
{
    log::ensureDirectory(log::crashDirectory());
    HANDLE file = CreateFileW(g_dumpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
    if (!file || file == INVALID_HANDLE_VALUE)
        return;

    const MINIDUMP_TYPE type = static_cast<MINIDUMP_TYPE>(
        MiniDumpNormal | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules |
        MiniDumpWithIndirectlyReferencedMemory | MiniDumpScanMemory);

    std::string comment;
    MINIDUMP_USER_STREAM userStream{};
    MINIDUMP_USER_STREAM_INFORMATION userInfo{};
    PMINIDUMP_USER_STREAM_INFORMATION userParam = nullptr;
    if (wideToUtf8(report, comment) && !comment.empty()) {
        userStream.Type = CommentStreamA;
        userStream.BufferSize = static_cast<ULONG>(comment.size() + 1);
        userStream.Buffer = comment.data();
        userInfo.UserStreamCount = 1;
        userInfo.UserStreamArray = &userStream;
        userParam = &userInfo;
    }

    MINIDUMP_CALLBACK_INFORMATION mci{};
    mci.CallbackRoutine = &dumpCallback;
    mci.CallbackParam = nullptr;

    MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file, type, &g_mei, userParam, &mci);
    CloseHandle(file);
}

void writeCrashReport()
{
    log::setReducedLogging(true);
    std::wstring report;
    buildReport(report);
    writeTextReport(report);
    writeMinidump(report);
    OutputDebugStringW((L"[PDFbin] crash report: " + g_txtPath + L"  dump: " + g_dumpPath + L"\r\n").c_str());
}

void writeMinimalCrashReport()
{
    // Last resort if the full builder threw: still leave a named file behind.
    HANDLE file = CreateFileW(g_txtPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (!file || file == INVALID_HANDLE_VALUE)
        return;
    const char* text = "PDFbin crash report (minimal - the full report failed to build)\r\n";
    DWORD written = 0;
    WriteFile(file, text, static_cast<DWORD>(lstrlenA(text)), &written, nullptr);
    log::appendRecentLines(file);
    CloseHandle(file);
}

DWORD WINAPI dumpThreadProc(void*)
{
    WaitForSingleObject(g_dumpEvent, INFINITE);
    if (InterlockedCompareExchange(const_cast<LONG*>(&g_crashed), 1, 1) == 0)
        return 0;  // clean shutdown signal
    try {
        writeCrashReport();
    } catch (...) {
        try {
            writeMinimalCrashReport();
        } catch (...) {
        }
    }
    return 0;
}

LONG handleCrash(EXCEPTION_POINTERS* ep, const wchar_t* who)
{
    if (!ep || !ep->ExceptionRecord)
        return EXCEPTION_CONTINUE_SEARCH;
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_BREAKPOINT)
        return EXCEPTION_CONTINUE_SEARCH;
    if (!reportingEnabled())
        return EXCEPTION_CONTINUE_SEARCH;  // user turned diagnostics off: stock path

    if (InterlockedCompareExchange(&g_claimed, 1, 0) != 0) {
        // Another thread is already handling this crash.
        if (IsDebuggerPresent())
            return EXCEPTION_CONTINUE_SEARCH;
        if (GetCurrentThreadId() == g_dumpThreadId)
            TerminateProcess(GetCurrentProcess(), 1);
        if (g_dumpThread) {
            WaitForSingleObject(g_dumpThread, INFINITE);
            Sleep(INFINITE);   // the first handler terminates the process
        }
        return EXCEPTION_CONTINUE_SEARCH;
    }

    g_mei.ThreadId = GetCurrentThreadId();
    g_mei.ExceptionPointers = ep;
    g_mei.ClientPointers = FALSE;
    InterlockedExchange(&g_crashed, 1);
    OutputDebugStringW((std::wstring(L"[PDFbin] crash: ") + who + L"\r\n").c_str());

    if (g_dumpEvent)
        SetEvent(g_dumpEvent);
    if (g_dumpThread) {
        WaitForSingleObject(g_dumpThread, INFINITE);
    } else {
        // No dump thread (creation failed at install): best effort, here.
        try {
            writeCrashReport();
        } catch (...) {
        }
    }

    if (IsDebuggerPresent())
        return EXCEPTION_CONTINUE_SEARCH;
    TerminateProcess(GetCurrentProcess(), 1);
    return EXCEPTION_CONTINUE_SEARCH;
}

LONG WINAPI unhandledHandler(EXCEPTION_POINTERS* ep)
{
    return handleCrash(ep, L"unhandled exception");
}

LONG WINAPI vectoredHandler(EXCEPTION_POINTERS* ep)
{
    // Heap-manager fail-fasts (corruption detected by the heap itself) never
    // reach the top-level filter; catch exactly those here, first chance.
    if (!ep || !ep->ExceptionRecord || ep->ExceptionRecord->ExceptionCode != kHeapCorruptionCode)
        return EXCEPTION_CONTINUE_SEARCH;
    return handleCrash(ep, L"heap corruption (vectored handler)");
}

void crashMe()
{
    RtlCaptureContext(&g_synthCtx);
    g_synthRec.ExceptionCode = kSyntheticCrashCode;
    g_synthRec.ExceptionFlags = 0;
    g_synthRec.ExceptionRecord = nullptr;
    g_synthRec.ExceptionAddress = reinterpret_cast<PVOID>(&crashMe);
    g_synthRec.NumberParameters = 0;
    g_synthPtrs.ExceptionRecord = &g_synthRec;
    g_synthPtrs.ContextRecord = &g_synthCtx;
    handleCrash(&g_synthPtrs, L"CRT path (terminate/abort/invalid parameter/out of memory)");
}

void onSignalAbort(int)
{
    std::signal(SIGABRT, onSignalAbort);   // raise() reset it; put it back
    if (!reportingEnabled()) {
        std::signal(SIGABRT, SIG_DFL);
        std::raise(SIGABRT);
        return;
    }
    crashMe();
    _Exit(1);
}

void onTerminate()
{
    crashMe();        // no-ops (quickly) when reporting is disabled
    std::abort();
}

void onInvalidParameter(const wchar_t* expr, const wchar_t* func, const wchar_t* file, unsigned int line, uintptr_t)
{
    g_invExpr = expr;   // for the report (build 64): name the failed validation
    g_invFunc = func;
    g_invFile = file;
    g_invLine = line;
    crashMe();        // when disabled, returns and the CRT's own handler takes over
}

int onNewFailed(size_t)
{
    crashMe();        // keeps the allocation site on the stack; never returns when enabled
    return 0;
}

} // namespace

void install()
{
    if (InterlockedCompareExchange(&g_started, 1, 0) != 0)
        return;
    g_startTick = GetTickCount64();

    const std::wstring dir = log::crashDirectory();
    g_txtPath = dir.empty() ? L"pdfbincrash.txt" : dir + L"\\pdfbincrash.txt";
    g_dumpPath = dir.empty() ? L"pdfbincrash.dmp" : dir + L"\\pdfbincrash.dmp";

    g_dumpEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (g_dumpEvent)
        g_dumpThread = CreateThread(nullptr, 0, &dumpThreadProc, nullptr, 0, &g_dumpThreadId);

    g_prevFilter = SetUnhandledExceptionFilter(&unhandledHandler);
    g_vectored = AddVectoredExceptionHandler(1, &vectoredHandler);

    std::signal(SIGABRT, onSignalAbort);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    _set_invalid_parameter_handler(onInvalidParameter);
    _set_new_handler(onNewFailed);
    std::set_terminate(onTerminate);
}

void uninstall()
{
    InterlockedExchange(&g_enabled, 0);   // late crashes on the way out take the stock path
    // Restore the previous filter only if ours is still the installed one (build 62): another
    // component may have chained its own filter after us, and clobbering it here would silently
    // eat their crash reports. There is no filter getter, so swap ours out, inspect what was
    // replaced, and put theirs straight back if it was not ours.
    LPTOP_LEVEL_EXCEPTION_FILTER replaced = SetUnhandledExceptionFilter(g_prevFilter);
    if (replaced && replaced != &unhandledHandler)
        SetUnhandledExceptionFilter(replaced);
    g_prevFilter = nullptr;
    if (g_vectored) {
        RemoveVectoredExceptionHandler(g_vectored);
        g_vectored = nullptr;
    }
    std::signal(SIGABRT, SIG_DFL);
    if (g_dumpEvent)
        SetEvent(g_dumpEvent);
    if (g_dumpThread) {
        WaitForSingleObject(g_dumpThread, 1000);
        CloseHandle(g_dumpThread);
        g_dumpThread = nullptr;
    }
    if (g_dumpEvent) {
        CloseHandle(g_dumpEvent);
        g_dumpEvent = nullptr;
    }
}

void setEnabled(bool enabled)
{
    InterlockedExchange(&g_enabled, enabled ? 1 : 0);
}

bool enabled() noexcept
{
    return reportingEnabled();
}

} // namespace pdfbin::crash
