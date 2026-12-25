// PDFbin entry point: COM + OLE initialisation, then the pdfcraft-style shell (docs/UI_SPEC.md).
#include <windows.h>
#include <objbase.h>
#include <ole2.h>
#include <shellscalingapi.h>
#include "shell.h"
#include "util.h"

int APIENTRY wWinMain(_In_ HINSTANCE instance, _In_opt_ HINSTANCE, _In_ PWSTR, _In_ int showCommand)
{
    // Per-monitor DPI awareness v2: every WM_DPICHANGED gives the new scale, which the shell
    // uses for its Direct2D context and the page cache.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(hr))
        return 1;
    OleInitialize(nullptr);
    int exitCode = 0;
    try {
        pdfbin::Shell shell(instance);
        // pdfcraft accepts a file on the command line and opens it in the first tab.
        if (std::optional<std::wstring> file = pdfbin::util::fileFromCommandLine()) {
            // Shell::run opens the window; the file is opened through a pending-path member.
            shell.setInitialFile(*file);
        }
        exitCode = shell.run(showCommand);
    } catch (const std::exception& e) {
        MessageBoxW(nullptr, pdfbin::util::fromUtf8(e.what()).c_str(), L"PDFbin", MB_OK | MB_ICONERROR);
        exitCode = 1;
    }
    OleUninitialize();
    CoUninitialize();
    return exitCode;
}
