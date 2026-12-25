// Private window messages of the PDFbin shell (the single top-level canvas).
#pragma once
#include <windows.h>

namespace pdfbin {

// Posted after a page finishes rendering on a worker: wParam = tab index, lParam = page number.
// M1 renders synchronously; the message is reserved for the M2 background renderer.
inline constexpr UINT WM_PDFBIN_PAGE_READY = WM_APP + 1;

} // namespace pdfbin
