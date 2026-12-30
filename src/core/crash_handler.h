// PDFbin - crash reporting (build 61), modelled on SumatraPDF's CrashHandler.
//
// install() (called first thing in wWinMain) registers:
//   - a top-level unhandled-exception filter,
//   - a vectored handler for STATUS_HEAP_CORRUPTION (heap-manager fail-fasts
//     never reach the top-level filter),
//   - CRT paths that would otherwise die silently (std::terminate, abort()
//     via SIGABRT, invalid-parameter calls, failed operator new).
// On a crash, the faulting thread hands off to a dedicated dump thread - a
// thread cannot dump itself usefully, its own stack comes out truncated -
// which writes crashinfo\pdfbincrash.txt (exception, faulting module + stack,
// loaded modules, related processes, system/GPU info, recent log lines) and
// a minidump (pdfbincrash.dmp) carrying the same text as its comment stream.
// The faulting thread then terminates the process (or, under a debugger,
// returns EXCEPTION_CONTINUE_SEARCH and leaves the exception to it).
//
// setEnabled() mirrors the Preferences diagnostic-logging toggle: when off,
// nothing is written and crashes take the stock Windows/WER path. The handler
// starts enabled (a crash before settings load still gets a report) and the
// shell applies the saved toggle right after loading settings.
#pragma once

namespace pdfbin::crash {

void install();
void uninstall();                // normal shutdown: restore the previous filter, stop the dump thread
void setEnabled(bool enabled);
bool enabled() noexcept;

} // namespace pdfbin::crash
