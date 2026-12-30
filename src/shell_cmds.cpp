// Shell: dialogs and commands. Part 5 of shell.cpp.
#include "shell_internal.h"
#include "resource.h"
#include "ui/catalog.h"
#include "util.h"
#include "version.h"
#include <shlobj.h>
#include <shellapi.h>
#include <commdlg.h>
#include <shobjidl.h>
#include <wininet.h>
#include <cctype>
#include <cwctype>
#include <cstring>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <fstream>

namespace pdfbin {

using namespace ui;

namespace {

float textWidth(Graphics& g, const wchar_t* s, float size, bool semibold = false)
{
    return g.measureText(s, g.textFormat(size, semibold, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER));
}


// ---- build 33 helpers: page lists, clipboard images, centred rects ------------------------------

// "1-3, 5, 8" -> sorted unique 0-based page indices within [1, count]; empty when nothing parses.
std::vector<int> parsePageList(const std::wstring& text, int count)
{
    std::vector<int> pages;
    const std::wstring s = text;
    size_t i = 0;
    auto number = [&]() -> int {
        while (i < s.size() && (s[i] == L' ' || s[i] == L'\t')) ++i;
        int n = 0;
        bool any = false;
        while (i < s.size() && s[i] >= L'0' && s[i] <= L'9') { n = n * 10 + (s[i] - L'0'); ++i; any = true; }
        return any ? n : -1;
    };
    while (i < s.size()) {
        const int a = number();
        if (a < 0) { ++i; continue; }
        int b = a;
        size_t j = i;
        while (j < s.size() && s[j] == L' ') ++j;
        if (j < s.size() && s[j] == L'-') {
            i = j + 1;
            const int c = number();
            if (c >= a) b = c;
        }
        for (int p = a; p <= b; ++p)
            if (p >= 1 && p <= count)
                pages.push_back(p - 1);
        ++i;
    }
    std::sort(pages.begin(), pages.end());
    pages.erase(std::unique(pages.begin(), pages.end()), pages.end());
    return pages;
}

// "a, b ,c" -> trimmed UTF-8 items (field options, calculation order).
std::vector<std::string> splitCommaList(const std::wstring& text)
{
    std::vector<std::string> out;
    std::wstring cur;
    auto flush = [&]() {
        size_t b = 0, e = cur.size();
        while (b < e && (cur[b] == L' ' || cur[b] == L'\t')) ++b;
        while (e > b && (cur[e - 1] == L' ' || cur[e - 1] == L'\t')) --e;
        if (e > b)
            out.push_back(util::wideToUtf8(cur.substr(b, e - b)));
        cur.clear();
    };
    for (const wchar_t c : text) {
        if (c == L',')
            flush();
        else
            cur += c;
    }
    flush();
    return out;
}

// The clipboard image (CF_DIBV5/CF_DIB) as BMP file bytes for Document::fromImageBytes; empty = none.
std::vector<uint8_t> clipboardImageBmp()
{
    std::vector<uint8_t> out;
    if (!OpenClipboard(nullptr))
        return out;
    HGLOBAL h = nullptr;
    if (IsClipboardFormatAvailable(CF_DIBV5))
        h = GetClipboardData(CF_DIBV5);
    else if (IsClipboardFormatAvailable(CF_DIB))
        h = GetClipboardData(CF_DIB);
    if (h) {
        const void* mem = GlobalLock(h);
        if (mem) {
            const auto* hdr = static_cast<const BITMAPINFOHEADER*>(mem);
            const SIZE_T dibBytes = GlobalSize(h);
            BITMAPFILEHEADER fh{};
            fh.bfType = 0x4D42;   // "BM"
            fh.bfSize = static_cast<DWORD>(sizeof(fh) + dibBytes);
            fh.bfOffBits = static_cast<DWORD>(sizeof(fh) + hdr->biSize);
            out.resize(sizeof(fh) + dibBytes);
            std::memcpy(out.data(), &fh, sizeof(fh));
            std::memcpy(out.data() + sizeof(fh), static_cast<const uint8_t*>(mem), dibBytes);
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return out;
}

// A PageBitmap (premultiplied BGRA) onto the clipboard as CF_DIB (Edit > Snapshot).
bool clipboardSetBitmap(const PageBitmap& bmp)
{
    if (bmp.empty() || bmp.pixels.empty())
        return false;
    const int w = bmp.width, h = bmp.height;
    const SIZE_T dibBytes = sizeof(BITMAPINFOHEADER) + static_cast<SIZE_T>(w) * static_cast<size_t>(h) * 4;
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, dibBytes);
    if (!hg)
        return false;
    auto* info = static_cast<BITMAPINFOHEADER*>(GlobalLock(hg));
    if (!info) {
        GlobalFree(hg);
        return false;
    }
    std::memset(info, 0, sizeof(BITMAPINFOHEADER));
    info->biSize = sizeof(BITMAPINFOHEADER);
    info->biWidth = w;
    info->biHeight = -h;   // top-down rows
    info->biPlanes = 1;
    info->biBitCount = 32;
    info->biCompression = BI_RGB;
    info->biSizeImage = static_cast<DWORD>(static_cast<SIZE_T>(w) * static_cast<size_t>(h) * 4);
    uint8_t* dst = reinterpret_cast<uint8_t*>(info + 1);
    for (int y = 0; y < h; ++y) {
        const uint8_t* src = bmp.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(bmp.stride);
        uint8_t* row = dst + static_cast<size_t>(y) * static_cast<size_t>(w) * 4;
        for (int x = 0; x < w; ++x)
            std::memcpy(row + static_cast<size_t>(x) * 4, src + static_cast<size_t>(x) * 4, 3);
        for (int x = 0; x < w; ++x)
            row[static_cast<size_t>(x) * 4 + 3] = 255;
    }
    GlobalUnlock(hg);
    if (!OpenClipboard(nullptr)) {
        GlobalFree(hg);
        return false;
    }
    EmptyClipboard();
    const bool ok = SetClipboardData(CF_DIB, hg) != nullptr;
    if (!ok)
        GlobalFree(hg);
    CloseClipboard();
    return ok;
}

// A w-by-h rect centred on the tab's current page (displayed points) - where one-shot stamps,
// links and pasted images land.
std::array<float, 4> centeredRect(const DocumentTab& tab, float w, float h)
{
    const auto b = tab.document->pageBounds(std::clamp(tab.page, 0, std::max(0, tab.document->pageCount() - 1)));
    const float cx = (static_cast<float>(b.x0) + static_cast<float>(b.x1)) * 0.5f;
    const float cy = (static_cast<float>(b.y0) + static_cast<float>(b.y1)) * 0.5f;
    return { cx - w * 0.5f, cy - h * 0.5f, cx + w * 0.5f, cy + h * 0.5f };
}

// The dialogs show the document's name: pdfcraft `shorten_middle(name, 80)` cuts an overlong one in
// the middle so the question keeps its shape (the ellipsis in the middle).
std::wstring shortenMiddle(const std::wstring& s, size_t maxChars)
{
    if (s.size() <= maxChars)
        return s;
    const size_t keep = (maxChars - 1) / 2;
    return s.substr(0, keep) + L"\u2026" + s.substr(s.size() - (maxChars - 1 - keep));
}

} // namespace

// ---- dialogs ------------------------------------------------------------------------------------

void Shell::openDialog(DialogKind kind)
{
    m_dialog.kind = kind;
    m_dialog.field1.clear();
    m_dialog.field2.clear();
    m_dialog.passwordError.clear();
    switch (kind) {
    case DialogKind::About:     m_dialog.rect = Ui::rect((m_width - 420) * 0.5f, (m_height - 360) * 0.5f, 420, 360); break;
    case DialogKind::Preferences: {
        const float w = std::min(800.0f, m_width - 40.0f), h = std::min(560.0f, m_height - 40.0f);
        m_dialog.rect = Ui::rect((m_width - w) * 0.5f, (m_height - h) * 0.5f, w, h);
        break;
    }
    case DialogKind::Properties: {
        const float h = std::min(720.0f, m_height - 32.0f);   // editable fields + custom list (build 44)
        m_dialog.rect = Ui::rect((m_width - 560) * 0.5f, (m_height - h) * 0.5f, 560, h);
        break;
    }
    case DialogKind::Shortcuts:   m_dialog.rect = Ui::rect((m_width - 640) * 0.5f, (m_height - 520) * 0.5f, 640, 520); break;
    case DialogKind::Password:    m_dialog.rect = Ui::rect((m_width - 400) * 0.5f, (m_height - 200) * 0.5f, 400, 200); break;
    case DialogKind::UnsavedChanges: m_dialog.rect = Ui::rect((m_width - 440) * 0.5f, (m_height - 214) * 0.5f, 440, 214); break;
    case DialogKind::RevertConfirm:  m_dialog.rect = Ui::rect((m_width - 440) * 0.5f, (m_height - 190) * 0.5f, 440, 190); break;
    case DialogKind::EditTextLine:   m_dialog.rect = Ui::rect((m_width - 460) * 0.5f, (m_height - 180) * 0.5f, 460, 180); break;
    case DialogKind::AddText:        m_dialog.rect = Ui::rect((m_width - 420) * 0.5f, (m_height - 210) * 0.5f, 420, 210); break;
    case DialogKind::HeaderFooter:   m_dialog.rect = Ui::rect((m_width - 480) * 0.5f, (m_height - 380) * 0.5f, 480, 380); break;
    case DialogKind::Watermark:      m_dialog.rect = Ui::rect((m_width - 440) * 0.5f, (m_height - 300) * 0.5f, 440, 300); break;
    case DialogKind::Background:     m_dialog.rect = Ui::rect((m_width - 420) * 0.5f, (m_height - 240) * 0.5f, 420, 240); break;
    case DialogKind::Bates:          m_dialog.rect = Ui::rect((m_width - 460) * 0.5f, (m_height - 330) * 0.5f, 460, 330); break;
    case DialogKind::WordCount:      m_dialog.rect = Ui::rect((m_width - 380) * 0.5f, (m_height - 260) * 0.5f, 380, 260); break;
    case DialogKind::PageNumber:     m_dialog.rect = Ui::rect((m_width - 460) * 0.5f, (m_height - 300) * 0.5f, 460, 300); break;
    case DialogKind::BookmarkTitle: {
        const float h = m_bmPath.empty() ? 210.0f : 470.0f;   // rename mode also carries properties (build 44)
        m_dialog.rect = Ui::rect((m_width - 420) * 0.5f, (m_height - h) * 0.5f, 420, h);
        break;
    }
    case DialogKind::AnnotNote:      m_dialog.rect = Ui::rect((m_width - 440) * 0.5f, (m_height - 240) * 0.5f, 440, 240); break;
    case DialogKind::Ocr:            m_dialog.rect = Ui::rect((m_width - 520) * 0.5f, (m_height - 460) * 0.5f, 520, 460); break;
    case DialogKind::OcrVerify:      m_dialog.rect = Ui::rect((m_width - 1020) * 0.5f, (m_height - 660) * 0.5f, 1020, 660); break;
    case DialogKind::Print:          m_dialog.rect = Ui::rect((m_width - 520) * 0.5f, (m_height - 500) * 0.5f, 520, 500); break;
    case DialogKind::LayerEdit:      m_dialog.rect = Ui::rect((m_width - 440) * 0.5f, (m_height - 250) * 0.5f, 440, 250); break;
    case DialogKind::PageLabels:     m_dialog.rect = Ui::rect((m_width - 520) * 0.5f, (m_height - 540) * 0.5f, 520, 540); break;
    case DialogKind::TagEdit:        m_dialog.rect = Ui::rect((m_width - 440) * 0.5f, (m_height - 250) * 0.5f, 440, 250); break;
    case DialogKind::HairlinesD:     m_dialog.rect = Ui::rect((m_width - 440) * 0.5f, (m_height - 380) * 0.5f, 440, 380); break;
    case DialogKind::ConvertColoursD: m_dialog.rect = Ui::rect((m_width - 440) * 0.5f, (m_height - 240) * 0.5f, 440, 240); break;
    case DialogKind::XfaInfoD:        m_dialog.rect = Ui::rect((m_width - 440) * 0.5f, (m_height - 420) * 0.5f, 440, 420); break;
    case DialogKind::Optimize:       m_dialog.rect = Ui::rect((m_width - 420) * 0.5f, (m_height - 240) * 0.5f, 420, 240); break;
    case DialogKind::Protect: {
        const float w = std::min(560.0f, m_width - 40.0f), h = std::min(540.0f, m_height - 40.0f);
        m_dialog.rect = Ui::rect((m_width - w) * 0.5f, (m_height - h) * 0.5f, w, h);
        break;
    }
    case DialogKind::UnlockOwner:    m_dialog.rect = Ui::rect((m_width - 400) * 0.5f, (m_height - 200) * 0.5f, 400, 200); break;
    case DialogKind::RecentFiles:    m_dialog.rect = Ui::rect((m_width - 520) * 0.5f, (m_height - 520) * 0.5f, 520, 520); break;
    case DialogKind::ExtractPages:   m_dialog.rect = Ui::rect((m_width - 440) * 0.5f, (m_height - 220) * 0.5f, 440, 220); break;
    case DialogKind::SplitPages:     m_dialog.rect = Ui::rect((m_width - 440) * 0.5f, (m_height - 280) * 0.5f, 440, 280); break;
    case DialogKind::PagesMove:      m_dialog.rect = Ui::rect((m_width - 440) * 0.5f, (m_height - 240) * 0.5f, 440, 240); break;
    case DialogKind::RotatePages:    m_dialog.rect = Ui::rect((m_width - 400) * 0.5f, (m_height - 220) * 0.5f, 400, 220); break;
    case DialogKind::PageBoxes:      m_dialog.rect = Ui::rect((m_width - 480) * 0.5f, (m_height - 400) * 0.5f, 480, 400); break;
    case DialogKind::PageProperties: m_dialog.rect = Ui::rect((m_width - 480) * 0.5f, (m_height - 380) * 0.5f, 480, 380); break;
    case DialogKind::FieldAdd:       m_dialog.rect = Ui::rect((m_width - 440) * 0.5f, (m_height - 280) * 0.5f, 440, 280); break;
    case DialogKind::FieldProps:     m_dialog.rect = Ui::rect((m_width - 480) * 0.5f, (m_height - 460) * 0.5f, 480, 460); break;
    case DialogKind::CalcOrder:      m_dialog.rect = Ui::rect((m_width - 480) * 0.5f, (m_height - 220) * 0.5f, 480, 220); break;
    case DialogKind::FormData:       m_dialog.rect = Ui::rect((m_width - 420) * 0.5f, (m_height - 200) * 0.5f, 420, 200); break;
    case DialogKind::Sign:           m_dialog.rect = Ui::rect((m_width - 480) * 0.5f, (m_height - 430) * 0.5f, 480, 430); break;
    case DialogKind::SignStamp:      m_dialog.rect = Ui::rect((m_width - 420) * 0.5f, (m_height - 260) * 0.5f, 420, 260); break;
    case DialogKind::SignClear:      m_dialog.rect = Ui::rect((m_width - 400) * 0.5f, (m_height - 200) * 0.5f, 400, 200); break;
    case DialogKind::JavaScript:     m_dialog.rect = Ui::rect((m_width - 560) * 0.5f, (m_height - 380) * 0.5f, 560, 380); break;
    case DialogKind::DocScripts:     m_dialog.rect = Ui::rect((m_width - 520) * 0.5f, (m_height - 420) * 0.5f, 520, 420); break;
    case DialogKind::ActionWizard:   m_dialog.rect = Ui::rect((m_width - 560) * 0.5f, (m_height - 480) * 0.5f, 560, 480); break;
    case DialogKind::FromImagesOpt:  m_dialog.rect = Ui::rect((m_width - 480) * 0.5f, (m_height - 380) * 0.5f, 480, 380); break;
    case DialogKind::InitialView: {
        const float w = std::min(560.0f, m_width - 40.0f), h = std::min(690.0f, m_height - 40.0f);
        m_dialog.rect = Ui::rect((m_width - w) * 0.5f, (m_height - h) * 0.5f, w, h);
        break;
    }
    case DialogKind::Report: {
        const float w = std::min(600.0f, m_width - 40.0f), h = std::min(440.0f, m_height - 40.0f);
        m_dialog.rect = Ui::rect((m_width - w) * 0.5f, (m_height - h) * 0.5f, w, h);
        break;
    }
    case DialogKind::MeasureScale:   m_dialog.rect = Ui::rect((m_width - 420) * 0.5f, (m_height - 390) * 0.5f, 420, 390); break;
    case DialogKind::ReadingOptions: m_dialog.rect = Ui::rect((m_width - 420) * 0.5f, (m_height - 240) * 0.5f, 420, 240); break;
    case DialogKind::SetAltText:     m_dialog.rect = Ui::rect((m_width - 440) * 0.5f, (m_height - 300) * 0.5f, 440, 300); break;
    case DialogKind::AddLink:        m_dialog.rect = Ui::rect((m_width - 440) * 0.5f, (m_height - 240) * 0.5f, 440, 240); break;
    case DialogKind::StampName:      m_dialog.rect = Ui::rect((m_width - 440) * 0.5f, (m_height - 470) * 0.5f, 440, 470); break;
    case DialogKind::AnnotProps:     m_dialog.rect = Ui::rect((m_width - 440) * 0.5f, (m_height - 400) * 0.5f, 440, 400); break;
    case DialogKind::AttachmentDesc: m_dialog.rect = Ui::rect((m_width - 440) * 0.5f, (m_height - 220) * 0.5f, 440, 220); break;
    case DialogKind::NewTextDoc:     m_dialog.rect = Ui::rect((m_width - 480) * 0.5f, (m_height - 280) * 0.5f, 480, 280); break;
    case DialogKind::FillText:       m_dialog.rect = Ui::rect((m_width - 420) * 0.5f, (m_height - 200) * 0.5f, 420, 200); break;
    case DialogKind::PrinterMarksD:  m_dialog.rect = Ui::rect((m_width - 440) * 0.5f, (m_height - 320) * 0.5f, 440, 320); break;
    case DialogKind::RedactOptionsD: m_dialog.rect = Ui::rect((m_width - 460) * 0.5f, (m_height - 395) * 0.5f, 460, 395); break;
    case DialogKind::RecolorText:    m_dialog.rect = Ui::rect((m_width - 400) * 0.5f, (m_height - 200) * 0.5f, 400, 200); break;
    case DialogKind::None:        break;
    }
    m_ui->blur();
    invalidate();
}

void Shell::drawDialogs()
{
    if (m_dialog.kind == DialogKind::None)
        return;
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    // A press on the scrim (anywhere outside the panel) closes the dialog, like the ✕ and Escape.
    if (m_input.pressed && !ui.inside(r)) {
        m_input.pressed = false;
        // The unsaved-changes question treats a dismiss as Cancel: the pending operation is
        // abandoned and every document stays open.
        if (m_dialog.kind == DialogKind::UnsavedChanges)
            answerUnsavedChanges(2);
        else
            closeDialog();
        return;
    }
    ui.fill(Ui::rect(0, 0, m_width, m_height), rgb(0x000000, m_theme.dark ? 0.55f : 0.35f));
    ui.shadow(r, 12.0f);
    ui.fill(r, m_theme.panelBg, 12.0f);
    ui.stroke(r, m_theme.border, 1.0f, 12.0f);
    switch (m_dialog.kind) {
    case DialogKind::About:        drawAboutDialog(); break;
    case DialogKind::Preferences:  drawPreferencesDialog(); break;
    case DialogKind::Properties:   drawPropertiesDialog(); break;
    case DialogKind::Shortcuts:    drawShortcutsDialog(); break;
    case DialogKind::Password:
    case DialogKind::UnsavedChanges: drawUnsavedChangesDialog(); break;
    case DialogKind::RevertConfirm:  drawRevertConfirmDialog(); break;
    case DialogKind::EditTextLine:   drawEditTextLineDialog(); break;
    case DialogKind::AddText:        drawAddTextDialog(); break;
    case DialogKind::HeaderFooter:   drawHeaderFooterDialog(); break;
    case DialogKind::Watermark:      drawWatermarkDialog(); break;
    case DialogKind::Background:     drawBackgroundDialog(); break;
    case DialogKind::Bates:          drawBatesDialog(); break;
    case DialogKind::WordCount:      drawWordCountDialog(); break;
    case DialogKind::PageNumber:     drawPageNumberDialog(); break;
    case DialogKind::BookmarkTitle:  drawBookmarkTitleDialog(); break;
    case DialogKind::AnnotNote:      drawAnnotNoteDialog(); break;
    case DialogKind::Ocr:            drawOcrDialog(); break;
    case DialogKind::OcrVerify:      drawOcrVerifyDialog(); break;
    case DialogKind::Print:          drawPrintDialog(); break;
    case DialogKind::LayerEdit:      drawLayerEditDialog(); break;
    case DialogKind::PageLabels:     drawPageLabelsDialog(); break;
    case DialogKind::TagEdit:        drawTagEditDialog(); break;
    case DialogKind::HairlinesD:     drawHairlinesDialog(); break;
    case DialogKind::ConvertColoursD: drawConvertColoursDialog(); break;
    case DialogKind::XfaInfoD:        drawXfaInfoDialog(); break;
    case DialogKind::Optimize:       drawOptimizeDialog(); break;
    case DialogKind::Protect:        drawProtectDialog(); break;
    case DialogKind::UnlockOwner:    drawUnlockOwnerDialog(); break;
    case DialogKind::RecentFiles:    drawRecentFilesDialog(); break;
    case DialogKind::ExtractPages:   drawExtractPagesDialog(); break;
    case DialogKind::SplitPages:     drawSplitPagesDialog(); break;
    case DialogKind::PagesMove:      drawPagesMoveDialog(); break;
    case DialogKind::RotatePages:    drawRotatePagesDialog(); break;
    case DialogKind::PageBoxes:      drawPageBoxesDialog(); break;
    case DialogKind::PageProperties: drawPagePropertiesDialog(); break;
    case DialogKind::FieldAdd:       drawFieldAddDialog(); break;
    case DialogKind::FieldProps:     drawFieldPropsDialog(); break;
    case DialogKind::CalcOrder:      drawCalcOrderDialog(); break;
    case DialogKind::FormData:       drawFormDataDialog(); break;
    case DialogKind::Sign:           drawSignDialog(); break;
    case DialogKind::SignStamp:      drawSignStampDialog(); break;
    case DialogKind::SignClear:      drawSignClearDialog(); break;
    case DialogKind::JavaScript:     drawJavaScriptDialog(); break;
    case DialogKind::DocScripts:     drawDocScriptsDialog(); break;
    case DialogKind::ActionWizard:   drawActionWizardDialog(); break;
    case DialogKind::InitialView:    drawInitialViewDialog(); break;
    case DialogKind::FromImagesOpt:  drawFromImagesOptionsDialog(); break;
    case DialogKind::Report:         drawReportDialog(); break;
    case DialogKind::MeasureScale:   drawMeasureScaleDialog(); break;
    case DialogKind::ReadingOptions: drawReadingOptionsDialog(); break;
    case DialogKind::SetAltText:     drawSetAltTextDialog(); break;
    case DialogKind::AddLink:        drawAddLinkDialog(); break;
    case DialogKind::StampName:      drawStampNameDialog(); break;
    case DialogKind::AnnotProps:     drawAnnotPropsDialog(); break;
    case DialogKind::AttachmentDesc: drawAttachmentDescDialog(); break;
    case DialogKind::NewTextDoc:     drawNewTextDocDialog(); break;
    case DialogKind::FillText:       drawFillTextDialog(); break;
    case DialogKind::PrinterMarksD:  drawPrinterMarksDialog(); break;
    case DialogKind::RedactOptionsD: drawRedactOptionsDialog(); break;
    case DialogKind::RecolorText:    drawRecolorTextDialog(); break;
    case DialogKind::None:         break;
    }
    if (m_input.escape) {
        if (m_dialog.kind == DialogKind::UnsavedChanges)
            answerUnsavedChanges(2);
        else
            closeDialog();
        m_input.escape = false;
    }
}

namespace {

// Dialog title row + close button; returns the body top. `closed` is set when ✕ is clicked.
float dialogHeader(Ui& ui, const Theme& theme, const D2D_RECT_F& r, const wchar_t* title, bool& closed)
{
    ui.text(title, Ui::rect(r.left + 24, r.top + 18, Ui::width(r) - 80, 28), 16.0f, theme.text, true, DWRITE_TEXT_ALIGNMENT_LEADING);
    const D2D_RECT_F close = Ui::rect(r.right - 44, r.top + 14, 28, 28);
    closed = ui.iconButton("dlgclose", "x", close, theme.textSecondary, false, 16.0f, 6.0f);
    return r.top + 60.0f;
}

// Bottom-right button pair. Returns 1 for the primary, 2 for the secondary.
int dialogButtons(Ui& ui, const Theme& theme, const D2D_RECT_F& r, const wchar_t* primary, const wchar_t* secondary)
{
    float x = r.right - 24;
    int result = 0;
    if (secondary) {
        const float w = textWidth(ui.graphics(), secondary, 13.0f) + 32;
        x -= w;
        const D2D_RECT_F b = Ui::rect(x, r.bottom - 52, w, 32);
        if (ui.textButton("dlgsecondary", secondary, b, 13.0f, true))
            result = 2;
        x -= 8;
    }
    const float pw = textWidth(ui.graphics(), primary, 13.0f, true) + 32;
    x -= pw;
    const D2D_RECT_F p = Ui::rect(x, r.bottom - 52, pw, 32);
    ui.fill(p, theme.accent, 6.0f);
    ui.text(primary, p, 13.0f, rgb(0xFFFFFF), true, DWRITE_TEXT_ALIGNMENT_CENTER);
    if (ui.clicked("dlgprimary", p))
        result = 1;
    return result;
}

} // namespace

void Shell::drawAboutDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"About PDFbin", closed);
    if (closed) { closeDialog(); return; }
    ui.icon("home", Ui::rect(r.left + 24, y0 + 8, 48, 48), m_theme.accent, 44.0f);
    const std::wstring title = util::format(L"PDFbin %d.%d.%d (build %d)", PDFBIN_VERSION_MAJOR, PDFBIN_VERSION_MINOR,
                                            PDFBIN_VERSION_PATCH, PDFBIN_VERSION_BUILD);
    ui.text(title.c_str(), Ui::rect(r.left + 88, y0 + 12, Ui::width(r) - 112, 26), 18.0f, m_theme.text, true, DWRITE_TEXT_ALIGNMENT_LEADING);
    ui.text(L"An open-source PDF workbench \u2014 local, private, and scriptable.", Ui::rect(r.left + 88, y0 + 40, Ui::width(r) - 112, 22), 12.5f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    ui.fill(Ui::rect(r.left + 24, y0 + 76, Ui::width(r) - 48, 1), m_theme.border);
    const wchar_t* lines[] = {
        L"Licensed under the GNU Affero General Public License v3.0.",
        L"PDF rendering by MuPDF (Artifex Software, AGPL-3.0).",
        L"Interface after PdfCraft (storytold). Icons by Lucide (ISC).",
        L"Windows 11 \u00b7 Visual Studio 2026 \u00b7 C++20",
    };
    float y = y0 + 88;
    for (const wchar_t* line : lines) {
        ui.text(line, Ui::rect(r.left + 24, y, Ui::width(r) - 48, 20), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        y += 22;
    }
    if (dialogButtons(ui, m_theme, r, L"OK", nullptr) == 1)
        closeDialog();
    if (ui.clicked("dlgclose", Ui::rect(r.right - 44, r.top + 14, 28, 28)))
        closeDialog();
}

namespace {

struct PrefOption { const wchar_t* label; const char* icon; };

// Small section heading inside a preferences page. Returns the y for the first row.
float prefHeading(Ui& ui, const Theme& theme, float x, float y, float w, const wchar_t* title)
{
    ui.text(title, Ui::rect(x, y, w, 20), 11.0f, theme.textTertiary, true, DWRITE_TEXT_ALIGNMENT_LEADING);
    return y + 26.0f;
}

// A row: label + description on the left, a toggle switch on the right. Returns the (possibly
// toggled) value. Settings apply immediately, as in pdfcraft.
bool prefSwitch(Ui& ui, const Theme& theme, const char* id, float x, float y, float w,
                const wchar_t* label, const wchar_t* description, bool value)
{
    const D2D_RECT_F row = Ui::rect(x, y, w, 50.0f);
    const float textW = w - 56.0f;
    ui.text(label, Ui::rect(row.left, row.top + 3, textW, 20), 13.0f, theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    ui.text(description, Ui::rect(row.left, row.top + 23, textW, 20), 11.5f, theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    const bool hot = ui.hover(row);
    const D2D_RECT_F track = Ui::rect(row.right - 40.0f, row.top + 14.0f, 40.0f, 22.0f);
    ui.fill(track, value ? theme.accent : (hot ? theme.pressed : theme.border), 11.0f);
    const float knobR = hot ? 9.0f : 8.0f;
    const float knobX = value ? track.right - 11.0f - knobR : track.left + 11.0f - knobR;
    ui.fill(Ui::rect(knobX, track.top + 11.0f - knobR, knobR * 2.0f, knobR * 2.0f), rgb(0xFFFFFF), knobR);
    if (ui.clicked(id, row))
        value = !value;
    return value;
}

// A row: label + description on the left, a segmented control (mutually exclusive options) on
// the right. Returns the new index.
int prefSegmented(Ui& ui, const Theme& theme, const char* id, float x, float y, float w,
                  const wchar_t* label, const wchar_t* description, const PrefOption* options, int count, int value)
{
    const D2D_RECT_F row = Ui::rect(x, y, w, 50.0f);
    const int n = std::min(count, 8);
    float widths[8] = {};
    float total = 4.0f * static_cast<float>(n - 1);
    for (int i = 0; i < n; ++i) {
        widths[i] = ui.graphics().measureText(options[i].label,
                     ui.graphics().textFormat(12.0f, false, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER)) +
                     (options[i].icon ? 42.0f : 22.0f);
        total += widths[i];
    }
    const float textW = std::max(120.0f, w - total - 24.0f);
    ui.text(label, Ui::rect(row.left, row.top + 3, textW, 20), 13.0f, theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    ui.text(description, Ui::rect(row.left, row.top + 23, textW, 20), 11.5f, theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    float sx = row.right - total;
    for (int i = 0; i < n; ++i) {
        const D2D_RECT_F seg = Ui::rect(sx, row.top + 9.0f, widths[i], 32.0f);
        const bool on = i == value;
        if (on)
            ui.fill(seg, theme.selectedBg, 6.0f);
        else if (ui.hover(seg))
            ui.fill(seg, theme.hover, 6.0f);
        ui.stroke(seg, on ? theme.accent : theme.border, 1.0f, 6.0f);
        float tx = seg.left + 11.0f;
        if (options[i].icon) {
            ui.icon(options[i].icon, Ui::rect(seg.left + 7.0f, seg.top, 16.0f, 32.0f), theme.text, 14.0f);
            tx += 18.0f;
        }
        ui.text(options[i].label, Ui::rect(tx, seg.top, seg.right - tx - 6.0f, 32.0f), 12.0f, theme.text, on, DWRITE_TEXT_ALIGNMENT_LEADING);
        const std::string sid = std::string(id) + ":" + std::to_string(i);
        if (ui.clicked(sid.c_str(), seg))
            value = i;
        sx += widths[i] + 4.0f;
    }
    return value;
}

} // namespace

void Shell::drawPreferencesDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    dialogHeader(ui, m_theme, r, L"Preferences", closed);
    if (closed) { closeDialog(); return; }
    const core::AppSettings before = m_settings;

    // Pages.
    const wchar_t* tabs[] = { L"General", L"Appearance", L"Documents", L"Rendering", L"Tools", L"Shortcuts", L"Advanced" };
    const float tabW = 150.0f;
    float ty = r.top + 60.0f;
    for (size_t i = 0; i < std::size(tabs); ++i) {
        const bool on = m_dialog.prefTab == static_cast<int>(i);
        const D2D_RECT_F t = Ui::rect(r.left + 12, ty, tabW, 32);
        if (on)
            ui.fill(t, m_theme.selectedBg, 6.0f);
        else if (ui.hover(t))
            ui.fill(t, m_theme.hover, 6.0f);
        ui.text(tabs[i], Ui::rect(t.left + 12, t.top, tabW - 12, 32), 13.0f, on ? m_theme.text : m_theme.textSecondary,
                on, DWRITE_TEXT_ALIGNMENT_LEADING);
        const std::string id = "preftab:" + std::to_string(i);
        if (ui.clicked(id.c_str(), t))
            m_dialog.prefTab = static_cast<int>(i);
        ty += 34.0f;
    }
    ui.fill(Ui::rect(r.left + 12 + tabW + 8, r.top + 60, 1, Ui::height(r) - 120), m_theme.border);

    const float bx = r.left + tabW + 36.0f;
    const float bw = r.right - bx - 24.0f;
    float y = r.top + 72.0f;
    const float rowStep = 58.0f;

    switch (m_dialog.prefTab) {
    case 0: {   // General
        y = prefHeading(ui, m_theme, bx, y, bw, L"STARTUP");
        m_settings.openInNewTab = prefSwitch(ui, m_theme, "pref-newtab", bx, y, bw, L"Open files in a new tab",
                                             L"Off: a file you open replaces the current tab.", m_settings.openInNewTab);
        y += rowStep;
        m_settings.rememberWindow = prefSwitch(ui, m_theme, "pref-rememberwin", bx, y, bw, L"Remember window size and position",
                                               L"PDFbin starts the way it was closed, maximised included.", m_settings.rememberWindow);
        y += rowStep;
        m_settings.restoreSession = prefSwitch(ui, m_theme, "pref-session", bx, y, bw, L"Reopen documents from the last session",
                                               L"Files that were open when PDFbin closed open again.", m_settings.restoreSession);
        y += rowStep;
        m_settings.crashRecovery = prefSwitch(ui, m_theme, "pref-crashrecovery", bx, y, bw, L"Recover documents after a crash",
                                              L"Unsaved changes are kept in a temporary recovery folder and reopened on the next start.",
                                              m_settings.crashRecovery);
        y += rowStep;
        if (m_settings.crashRecovery != before.crashRecovery) {
            if (!m_settings.crashRecovery) {
                clearRecoverySnapshots();          // off: no snapshots kept
            } else {
                for (DocumentTab& tab : m_tabs)
                    markRecoveryPending(tab);
                writeRecoveryManifest();
            }
        }
        m_settings.diagnosticLogging = prefSwitch(ui, m_theme, "pref-diaglogging", bx, y, bw, L"Diagnostic logging and crash reports",
                                                  L"Writes %APPDATA%\\PDFbin\\logs\\pdfbin.log and crash reports to %APPDATA%\\PDFbin\\crashinfo. Send those files when reporting a problem.",
                                                  m_settings.diagnosticLogging);
        y += rowStep;
        if (m_settings.diagnosticLogging != before.diagnosticLogging) {
            log::setEnabled(m_settings.diagnosticLogging);
            crash::setEnabled(m_settings.diagnosticLogging);
        }
        m_settings.defaultPdfHandler = prefSwitch(ui, m_theme, "pref-defaultpdf", bx, y, bw, L"Open PDF files with PDFbin by default",
                                                   L"Registers PDFbin for .pdf files for this user only. Off removes that registration.",
                                                   m_settings.defaultPdfHandler);
        y += rowStep;
        if (m_settings.defaultPdfHandler != before.defaultPdfHandler)
            setDefaultPdfHandler(m_settings.defaultPdfHandler);
        break;
    }
    case 1: {   // Appearance
        y = prefHeading(ui, m_theme, bx, y, bw, L"THEME");
        const PrefOption themes[] = { { L"System", "monitor" }, { L"Light", "sun" }, { L"Dark", "moon" }, { L"Black", "circle" } };
        const int theme = prefSegmented(ui, m_theme, "pref-theme", bx, y, bw, L"Display theme",
                                        L"Black is pure black, for OLED screens. System follows the Windows app colour mode.",
                                        themes, 4, static_cast<int>(m_themeChoice));
        if (theme != static_cast<int>(m_themeChoice))
            setTheme(static_cast<ThemeChoice>(theme));
        y += rowStep;
        y = prefHeading(ui, m_theme, bx, y, bw, L"ACCENT COLOUR");
        ui.text(L"Accent colour", Ui::rect(bx, y + 3, bw, 20), 13.0f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        ui.text(L"Primary buttons, selection and highlights, in every theme.", Ui::rect(bx, y + 23, bw, 20), 11.5f,
                m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        {
            const wchar_t* const accentNames[kAccentCount] = { L"Orange", L"Blue", L"Violet", L"Teal", L"Green", L"Rose" };
            const float sw = 36.0f, gap = 10.0f;
            for (int i = 0; i < kAccentCount; ++i) {
                const D2D_RECT_F swatch = Ui::rect(bx + i * (sw + gap), y + 50, sw, sw);
                ui.fill(swatch, accentColor(static_cast<AccentChoice>(i), m_theme.dark), sw * 0.28f);
                if (i == static_cast<int>(m_accentChoice))
                    ui.stroke(Ui::rect(swatch.left - 3, swatch.top - 3, sw + 6, sw + 6), m_theme.text, 2.0f, sw * 0.28f + 3.0f);
                if (ui.clicked(("pref-accent" + std::to_string(i)).c_str(), swatch))
                    setAccent(static_cast<AccentChoice>(i));
            }
            ui.text(accentNames[static_cast<int>(m_accentChoice)],
                    Ui::rect(bx + kAccentCount * (sw + gap) + 4, y + 50, 140, sw), 13.0f, m_theme.textSecondary, false,
                    DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
        y += 50.0f + 36.0f + 10.0f;
        y = prefHeading(ui, m_theme, bx, y, bw, L"PAGE VIEW");
        const PrefOption sides[] = { { L"Left", "panel-left" }, { L"Right", "panel-right" } };
        const int side = prefSegmented(ui, m_theme, "pref-rail", bx, y, bw, L"View rail side",
                                       L"Where the zoom and view buttons sit next to the page.", sides, 2, m_railOnRight ? 1 : 0);
        m_railOnRight = side == 1;
        y += rowStep;
        break;
    }
    case 2: {   // Documents
        y = prefHeading(ui, m_theme, bx, y, bw, L"PAGE DISPLAY");
        const PrefOption displays[] = { { L"Single page", nullptr }, { L"Two-page view", nullptr } };
        const int display = prefSegmented(ui, m_theme, "pref-display", bx, y, bw, L"Default page display",
                                          L"How a newly opened document shows its pages, unless it asks for its own layout.", displays, 2,
                                          m_settings.defaultDisplay == 1 ? 1 : 0);
        m_settings.defaultDisplay = display;
        y += rowStep;
        m_settings.continuousScrolling = prefSwitch(ui, m_theme, "pref-continuous", bx, y, bw, L"Continuous scrolling",
                                                    L"Pages scroll past one after another; off shows one page or spread at a time.", m_settings.continuousScrolling);
        y += rowStep;
        m_settings.showGaps = prefSwitch(ui, m_theme, "pref-gaps", bx, y, bw, L"Show gaps between pages",
                                         L"Separate pages with a gap and a shadow; off joins their edges.", m_settings.showGaps);
        y += rowStep;
        m_settings.alwaysDefaultView = prefSwitch(ui, m_theme, "pref-always", bx, y, bw, L"Always use my default zoom and page layout",
                                                  L"Ignore the layout and zoom a document asks to open with.", m_settings.alwaysDefaultView);
        y += rowStep;
        const PrefOption speeds[] = { { L"Slow", nullptr }, { L"Normal", nullptr }, { L"Fast", nullptr } };
        m_settings.scrollSpeed = prefSegmented(ui, m_theme, "pref-speed", bx, y, bw, L"Scroll speed (mouse wheel and arrow keys)",
                                               L"Slow scrolls half as far, Fast twice as far.", speeds, 3, m_settings.scrollSpeed);
        y += rowStep;
        y = prefHeading(ui, m_theme, bx, y, bw, L"ZOOM");
        const PrefOption zooms[] = { { L"Fit width", nullptr }, { L"Fit page", nullptr }, { L"100 %", nullptr } };
        m_settings.defaultZoom = prefSegmented(ui, m_theme, "pref-zoom", bx, y, bw, L"Default zoom",
                                               L"Used when a document is opened.", zooms, 3, m_settings.defaultZoom);
        y += rowStep;
        y = prefHeading(ui, m_theme, bx, y, bw, L"TEXT AND FORMS");
        m_settings.searchIgnoreDiacritics = prefSwitch(ui, m_theme, "pref-diacritics", bx, y, bw, L"Ignore accents when searching",
                                                       L"\"cafe\" also finds \"caf\u00e9\".", m_settings.searchIgnoreDiacritics);
        y += rowStep;
        m_settings.documentJavaScript = prefSwitch(ui, m_theme, "pref-js", bx, y, bw, L"Run document JavaScript",
                                                   L"Form calculations and format scripts inside the PDF.", m_settings.documentJavaScript);
        if (m_settings.documentJavaScript != before.documentJavaScript)
            for (DocumentTab& tab : m_tabs)
                if (tab.document)
                    tab.document->setJavaScriptEnabled(m_settings.documentJavaScript);
        y += rowStep;
        break;
    }
    case 3: {   // Rendering (MuPDF engine options)
        y = prefHeading(ui, m_theme, bx, y, bw, L"QUALITY");
        const int aaIndex = m_settings.graphicsAA <= 0 ? 0 : m_settings.graphicsAA <= 2 ? 1 : m_settings.graphicsAA <= 4 ? 2 : 3;
        const PrefOption aaLevels[] = { { L"Off", nullptr }, { L"Low", nullptr }, { L"Medium", nullptr }, { L"High", nullptr } };
        const int aa = prefSegmented(ui, m_theme, "pref-gaa", bx, y, bw, L"Anti-aliasing",
                                     L"Smoothes vector graphics and line art.", aaLevels, 4, aaIndex);
        m_settings.graphicsAA = aa == 0 ? 0 : aa == 1 ? 2 : aa == 2 ? 4 : 8;
        y += rowStep;
        const bool smooth = prefSwitch(ui, m_theme, "pref-textaa", bx, y, bw, L"Smooth text",
                                       L"Anti-aliased text (off: harder, jagged edges).", m_settings.textAA != 0);
        m_settings.textAA = smooth ? 8 : 0;
        y += rowStep;
        m_settings.colourManagement = prefSwitch(ui, m_theme, "pref-icc", bx, y, bw, L"Colour management",
                                                 L"ICC profiles: device-accurate colours.", m_settings.colourManagement);
        y += rowStep;
        y = prefHeading(ui, m_theme, bx, y, bw, L"PAGES");
        const int rsIndex = m_settings.renderScale <= 100 ? 0 : m_settings.renderScale <= 150 ? 1 : 2;
        const PrefOption rscales[] = { { L"100 %", nullptr }, { L"150 %", nullptr }, { L"200 %", nullptr } };
        const int rs = prefSegmented(ui, m_theme, "pref-rscale", bx, y, bw, L"Page resolution",
                                     L"Bitmap resolution of pages; higher is sharper and needs more memory.", rscales, 3, rsIndex);
        m_settings.renderScale = rs == 0 ? 100 : rs == 1 ? 150 : 200;
        y += rowStep;
        m_settings.nightMode = prefSwitch(ui, m_theme, "pref-night", bx, y, bw, L"Night mode",
                                          L"Light text on dark pages.", m_settings.nightMode);
        y += rowStep;
        m_settings.pageTransitions = prefSwitch(ui, m_theme, "pref-transitions", bx, y, bw, L"Page transitions",
                                                L"Play each page's /Trans effect and honour /Dur auto-advance in full screen.", m_settings.pageTransitions);
        y += rowStep;
        y = prefHeading(ui, m_theme, bx, y, bw, L"MEMORY");
        const int cacheIndex = m_settings.cacheMiB <= 128 ? 0 : m_settings.cacheMiB <= 256 ? 1 : m_settings.cacheMiB <= 512 ? 2 : 3;
        const PrefOption caches[] = { { L"128 MB", nullptr }, { L"256 MB", nullptr }, { L"512 MB", nullptr }, { L"1 GB", nullptr } };
        const int cache = prefSegmented(ui, m_theme, "pref-cache", bx, y, bw, L"Cache size",
                                        L"Fonts, images and decoded objects kept in memory.", caches, 4, cacheIndex);
        m_settings.cacheMiB = cache == 0 ? 128 : cache == 1 ? 256 : cache == 2 ? 512 : 1024;
        y += rowStep;
        if (m_settings.graphicsAA != before.graphicsAA || m_settings.textAA != before.textAA ||
            m_settings.colourManagement != before.colourManagement || m_settings.cacheMiB != before.cacheMiB ||
            m_settings.renderScale != before.renderScale || m_settings.nightMode != before.nightMode)
            applyEngineSettings();
        break;
    }
    case 4: {   // Tools
        y = prefHeading(ui, m_theme, bx, y, bw, L"WORKSPACE");
        m_toolsPaneOpen = prefSwitch(ui, m_theme, "pref-toolspane", bx, y, bw, L"Show the tools pane",
                                     L"The All tools list on the left of the page.", m_toolsPaneOpen);
        y += rowStep;
        break;
    }
    case 5: {   // Shortcuts (reference)
        struct Row { const wchar_t* label; CommandId command; } rows[] = {
            { L"Open file\u2026", CommandId::FileOpen },           { L"Save", CommandId::FileSave },
            { L"Close document", CommandId::FileClose },           { L"Print\u2026", CommandId::FilePrint },
            { L"Find\u2026", CommandId::EditFind },                 { L"Replace\u2026", CommandId::EditReplace },
            { L"Zoom in", CommandId::ViewZoomIn },                 { L"Zoom out", CommandId::ViewZoomOut },
            { L"Fit width / 100 %", CommandId::ViewFitToggle },    { L"Go to page", CommandId::ViewFocusPageInput },
            { L"Next page", CommandId::ViewNextPage },             { L"Previous page", CommandId::ViewPreviousPage },
            { L"Rotate clockwise", CommandId::ViewRotateCw },      { L"Full screen", CommandId::ViewFullScreen },
            { L"Command palette", CommandId::ViewPalette },        { L"Preferences\u2026", CommandId::EditPreferences },
            { L"Next tab", CommandId::WindowNextTab },             { L"Previous tab", CommandId::WindowPreviousTab },
            { L"Select tool", CommandId::ToolSelect },             { L"Hand tool", CommandId::ToolHand },
            { L"Keyboard shortcuts", CommandId::HelpShortcuts },   { L"Read mode", CommandId::ViewReadMode },
        };
        y = prefHeading(ui, m_theme, bx, y, bw, L"KEYBOARD");
        const float colW = bw * 0.5f;
        for (size_t i = 0; i < std::size(rows); ++i) {
            const float cx = bx + static_cast<float>(i % 2) * colW;
            const float cy = y + static_cast<float>(i / 2) * 25.0f;
            ui.text(rows[i].label, Ui::rect(cx, cy, colW - 110.0f, 24), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING);
            const wchar_t* keys = shortcutFor(rows[i].command);
            if (keys && keys[0])
                ui.text(keys, Ui::rect(cx + colW - 104.0f, cy, 96.0f, 24), 11.5f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_TRAILING);
        }
        break;
    }
    default: {  // Advanced
        y = prefHeading(ui, m_theme, bx, y, bw, L"SETTINGS FILE");
        ui.text(m_settingsPath.empty() ? L"%APPDATA% is unavailable, so settings are not saved." : m_settingsPath.c_str(),
                Ui::rect(bx, y, bw, 20), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        y += 30.0f;
        if (ui.textButton("pref-openfolder", L"Open settings folder", Ui::rect(bx, y, 190, 32), 12.5f, true) && !m_settingsPath.empty())
            ShellExecuteW(m_hwnd, L"open", core::Settings::directoryOf(m_settingsPath).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        y += 52.0f;
        y = prefHeading(ui, m_theme, bx, y, bw, L"DIAGNOSTICS");
        ui.text(log::logFilePath().c_str(), Ui::rect(bx, y, bw, 20), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        y += 30.0f;
        if (ui.textButton("pref-openlogfolder", L"Open log folder", Ui::rect(bx, y, 170, 32), 12.5f, true))
            ShellExecuteW(m_hwnd, L"open", log::logDirectory().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        y += 52.0f;
        y = prefHeading(ui, m_theme, bx, y, bw, L"RESET");
        ui.text(L"Restores every setting on these pages to its default value.", Ui::rect(bx, y, bw, 20), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        y += 28.0f;
        if (ui.textButton("pref-reset", L"Reset all settings", Ui::rect(bx, y, 170, 32), 12.5f, true)) {
            resetSettings();
            toast(L"Settings were reset to their defaults.");
        }
        break;
    }
    }

    // Settings apply live; OK and Cancel both just close the dialog. Persist right away.
    const int button = dialogButtons(ui, m_theme, r, L"OK", L"Cancel");
    if (!(m_settings == before))
        persistSettings();
    if (button != 0)
        closeDialog();
}

void Shell::drawPropertiesDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Properties", closed);
    if (closed) { closeDialog(); return; }
    DocumentTab* tab = activeTab();
    if (!tab || !tab->document) {
        ui.text(L"No document is open.", Ui::rect(r.left + 24, y0 + 8, Ui::width(r) - 48, 22),
                12.5f, m_theme.textSecondary);
        if (dialogButtons(ui, m_theme, r, L"OK", nullptr) == 1)
            closeDialog();
        return;
    }
    Document& doc = *tab->document;
    const float contentW = Ui::width(r) - 48;
    // Editable layout: content scrolls inside the dialog body (File info stays pinned).
    const D2D_RECT_F body = Ui::rect(r.left + 24, y0 + 8, contentW, Ui::height(r) - (y0 + 8 - r.top) - 64);
    const float labelW = 110.0f;
    const float fieldX = body.left + labelW + 8;
    const float fieldW = contentW - labelW - 8;
    const auto custom = doc.customInfo();   // vector of (key, value) pairs
    // Total content height (mirrors the row increments below), so the wheel is applied
    // before drawing.
    const float contentH = 7 * 38.0f + 8.0f + 6 * 38.0f + 4.0f + 26.0f
        + (custom.empty() ? 26.0f : 36.0f * static_cast<float>(custom.size())) + 40.0f;
    m_propScroll = std::clamp(m_propScroll, 0.0f, std::max(0.0f, contentH - Ui::height(body)));
    m_propScroll -= ui.wheelOver(body);
    m_propScroll = std::clamp(m_propScroll, 0.0f, std::max(0.0f, contentH - Ui::height(body)));
    ui.pushClip(body);
    float y = body.top - m_propScroll;
    auto infoRow = [&](const wchar_t* label, std::wstring& value, const char* id, const wchar_t* hint) {
        ui.text(label, Ui::rect(body.left, y, labelW, 30), 12.5f, m_theme.textSecondary,
                false, DWRITE_TEXT_ALIGNMENT_LEADING);
        ui.textField(id, Ui::rect(fieldX, y, fieldW, 30), value, hint);
        y += 38.0f;
    };
    auto infoText = [&](const wchar_t* label, const std::string& value) {
        ui.text(label, Ui::rect(body.left, y, labelW, 30), 12.5f, m_theme.textSecondary,
                false, DWRITE_TEXT_ALIGNMENT_LEADING);
        ui.text(util::fromUtf8(value).c_str(), Ui::rect(fieldX, y, fieldW, 30), 12.5f, m_theme.text,
                false, DWRITE_TEXT_ALIGNMENT_LEADING);
        y += 38.0f;
    };
    // File facts (read-only).
    infoText(L"File name", util::wideToUtf8(tab->title));
    infoText(L"Location", util::wideToUtf8(tab->path));
    infoText(L"Created", doc.metadata(meta::kCreationDate));
    infoText(L"Modified", doc.metadata(meta::kModificationDate));
    infoText(L"PDF version", doc.metadata(meta::kFormat));
    infoText(L"Pages", std::to_string(doc.pageCount()));
    infoText(L"Encryption", doc.metadata(meta::kEncryption));
    y += 8.0f;
    // Editable Info fields (engine setInfo, one call per field; empty clears the key).
    infoRow(L"Title", m_propTitle, "ptitle", L"Document title");
    infoRow(L"Author", m_propAuthor, "pauthor", L"Author");
    infoRow(L"Subject", m_propSubject, "psubject", L"Subject");
    infoRow(L"Keywords", m_propKeywords, "pkeywords", L"Keywords");
    infoRow(L"Creator", m_propCreator, "pcreator", L"Creator application");
    infoRow(L"Producer", m_propProducer, "pproducer", L"Producer");
    y += 4.0f;
    // Custom properties (engine customInfo + setInfo under a custom key).
    ui.text(L"Custom properties", Ui::rect(body.left, y, contentW, 22), 13.0f, m_theme.text, true);
    y += 26.0f;
    for (const auto& [key, value] : custom) {
        ui.text(util::fromUtf8(key).c_str(), Ui::rect(body.left, y, 200, 30), 12.5f, m_theme.text,
                false, DWRITE_TEXT_ALIGNMENT_LEADING);
        ui.text(util::fromUtf8(value).c_str(), Ui::rect(body.left + 208, y, fieldW - 120, 30), 12.5f,
                m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        const D2D_RECT_F del = Ui::rect(body.right - 92, y, 92, 30);
        ui.fill(del, m_theme.fieldBg, 6.0f);
        ui.stroke(del, m_theme.border, 1.0f, 6.0f);
        ui.text(L"Remove", del, 12.0f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        if (ui.clicked(("pdel" + key).c_str(), del)) {
            const std::string k = key;
            applyPageEdit(*tab, "Remove property", Document::Right::Modify,
                          [k](Document& d) { d.setInfo(k, ""); });
        }
        y += 36.0f;
    }
    if (custom.empty()) {
        ui.text(L"No custom properties.", Ui::rect(body.left, y, contentW, 22), 12.5f, m_theme.textTertiary);
        y += 26.0f;
    }
    // Add/edit a custom property: key + value fields with an Add button.
    ui.textField("pckey", Ui::rect(body.left, y, 200, 30), m_propCustomKey, L"Custom key");
    ui.textField("pcval", Ui::rect(body.left + 208, y, fieldW - 120, 30), m_propCustomVal, L"Value");
    const D2D_RECT_F add = Ui::rect(body.right - 92, y, 92, 30);
    ui.fill(add, m_theme.fieldBg, 6.0f);
    ui.stroke(add, m_theme.border, 1.0f, 6.0f);
    ui.text(L"Add", add, 12.0f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_CENTER);
    if (ui.clicked("pcadd", add)) {
        const std::string k = util::wideToUtf8(m_propCustomKey);
        const std::string v = util::wideToUtf8(m_propCustomVal);
        if (k.empty()) {
            toast(L"Type a property name first.");
        } else if (auto problem = Document::customKeyProblem(k)) {
            toast(util::fromUtf8(*problem));
        } else {
            applyPageEdit(*tab, "Set property", Document::Right::Modify,
                          [k, v](Document& d) { d.setInfo(k, v); });
            m_propCustomKey.clear();
            m_propCustomVal.clear();
        }
    }
    y += 40.0f;
    (void)y;
    ui.popClip();
    ui.endScroll(body, contentH, m_propScroll);
    const int button = dialogButtons(ui, m_theme, r, L"Apply", L"Close");
    if (button == 2) { closeDialog(); return; }
    if (button == 1) {
        struct Field { const char* key; const std::wstring* value; };
        const Field fields[] = {
            { "Title", &m_propTitle }, { "Author", &m_propAuthor }, { "Subject", &m_propSubject },
            { "Keywords", &m_propKeywords }, { "Creator", &m_propCreator }, { "Producer", &m_propProducer },
        };
        for (const Field& f : fields) {
            const std::string want = util::wideToUtf8(*f.value);
            if (want != doc.info(f.key)) {
                const std::string k = f.key;
                applyPageEdit(*tab, "Change document information", Document::Right::Modify,
                              [k, want](Document& d) { d.setInfo(k, want); });
            }
        }
        closeDialog();
    }
}

void Shell::drawShortcutsDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Keyboard shortcuts", closed);
    if (closed) { closeDialog(); return; }
    struct Row { const wchar_t* action; const wchar_t* keys; };
    // The rows pdfcraft's Keyboard shortcuts dialog lists (ui-egui dialogs/shortcuts.rs
    // `fixed_rows`, "Document view") over its registry's chords, then the rest of the registry's.
    const Row rows[] = {
        { L"Next / previous match", L"Ctrl+G / Ctrl+Shift+G" },
        { L"Copy selected text", L"Ctrl+C" },
        { L"Double-click", L"Select a word" },
        { L"Esc", L"Clear selection / close find" },
        { L"Actual size", L"Ctrl+1" },
        { L"Zoom to page level", L"Ctrl+0" },
        { L"Fit to width", L"Ctrl+2" },
        { L"Zoom in / out (also pinch or Ctrl-scroll)", L"Ctrl++ / Ctrl+-" },
        { L"Rotate view", L"Ctrl+Shift++ / Ctrl+Shift+-" },
        { L"Home / End, Ctrl+Shift+Up / Ctrl+Shift+Down", L"First / last page" },
        { L"Left / Right, Ctrl+Left / Ctrl+Right", L"Previous / next page" },
        { L"V", L"Select (V)" },
        { L"H / Space (hold)", L"Hand (H)" },
        { L"Delete", L"Delete selected pages (Organize)" },
        { L"Ctrl+A", L"Select all pages (Organize)" },
        { L"Open\u2026", L"Ctrl+O" }, { L"Save", L"Ctrl+S" }, { L"Save as\u2026", L"Ctrl+Shift+S" }, { L"Close", L"Ctrl+W" },
        { L"Close all", L"Ctrl+Shift+W" }, { L"Print\u2026", L"Ctrl+P" }, { L"Properties\u2026", L"Ctrl+D" }, { L"Preferences\u2026", L"Ctrl+," },
        { L"Undo", L"Ctrl+Z" }, { L"Redo", L"Ctrl+Shift+Z" }, { L"Find\u2026", L"Ctrl+F" }, { L"Advanced search\u2026", L"Ctrl+Shift+F" },
        { L"Replace\u2026", L"Ctrl+Shift+H" }, { L"Find tools and commands\u2026", L"Ctrl+K" }, { L"Go to page\u2026", L"Ctrl+Shift+N" },
        { L"Full screen mode", L"Ctrl+L" }, { L"Read mode", L"Ctrl+H" }, { L"Split", L"Ctrl+\\" }, { L"Fit visible", L"Ctrl+3" },
        { L"Previous / next view", L"Ctrl+[ / Ctrl+]  (Alt+Left / Alt+Right)" }, { L"Next / previous tab", L"Ctrl+Tab / Ctrl+Shift+Tab" },
        { L"Show or hide the side panel", L"F4" }, { L"Show or hide the Tools panel", L"Shift+F4" }, { L"Comments panel", L"Ctrl+M" },
        { L"New bookmark", L"Ctrl+B" }, { L"Page Down / Page Up", L"A screen at a time" },
    };
    float y = y0;
    for (const Row& row : rows) {
        ui.text(row.action, Ui::rect(r.left + 24, y, 360, 26), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        const float kw = textWidth(m_graphics, row.keys, 11.5f) + 20;
        const D2D_RECT_F k = Ui::rect(r.right - 24 - kw, y + 1, kw, 22);
        ui.fill(k, m_theme.fieldBg, 5.0f);
        ui.stroke(k, m_theme.border, 1.0f, 5.0f);
        ui.text(row.keys, k, 11.5f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        y += 30;
        if (y > r.bottom - 70)
            break;
    }
    if (dialogButtons(ui, m_theme, r, L"Close", nullptr) == 1)
        closeDialog();
}

void Shell::drawPromptDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Password", closed);
    if (closed) { closeDialog(); return; }
    ui.text(m_dialog.passwordError.empty() ? L"This document is encrypted. Enter its password:" : m_dialog.passwordError.c_str(),
            Ui::rect(r.left + 24, y0, Ui::width(r) - 48, 22), 12.5f, m_dialog.passwordError.empty() ? m_theme.text : rgb(0xC42B1C), false, DWRITE_TEXT_ALIGNMENT_LEADING);
    const D2D_RECT_F field = Ui::rect(r.left + 24, y0 + 34, Ui::width(r) - 48, 32);
    if (!m_ui->isFocused("prompt"))
        m_ui->focus("prompt");
    const bool enter = ui.textField("prompt", field, m_dialog.field1, L"Password");
    const int button = dialogButtons(ui, m_theme, r, L"Unlock", L"Cancel");
    const bool submit = enter || button == 1;
    if (button == 2) {
        closeDialog();
        return;
    }
    if (submit) {
        DocumentTab* tab = activeTab();
        if (tab && tab->document) {
            const PasswordResult res = tab->document->unlock(util::wideToUtf8(m_dialog.field1));
            if (res == PasswordResult::Ok || res == PasswordResult::NotNeeded) {
                rebuildTabModel(*tab);
                m_pages.clear(); m_thumbs.clear();
                closeDialog();
                goToPage(0);
            } else {
                m_dialog.passwordError = L"The password is not correct.";
                m_dialog.field1.clear();
            }
        } else
            closeDialog();
    }
}

// Edit text (pdfcraft `edit` lib.rs: the line is re-typeset at its own size and font after the
// old glyphs are redacted - Document::replaceTextLine). The selected line's text is pre-filled.
void Shell::drawEditTextLineDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Edit text", closed);
    if (closed) { closeDialog(); return; }
    ui.text(m_editLines.size() > 1
                ? L"Replace the selected lines (re-set wrapped in the same box):"
                : L"Replace this line's text (it is re-set in the line's own font and size):",
            Ui::rect(r.left + 24, y0, Ui::width(r) - 48, 22), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    const D2D_RECT_F field = Ui::rect(r.left + 24, y0 + 30, Ui::width(r) - 48, 32);
    if (!m_ui->isFocused("prompt"))
        m_ui->focus("prompt");
    const bool enter = ui.textField("prompt", field, m_dialog.field1, L"Text");
    const int button = dialogButtons(ui, m_theme, r, L"Replace", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (enter || button == 1) {
        DocumentTab* tab = activeTab();
        if (tab && tab->document && m_editLinePage >= 0 && !m_editLines.empty()) {
            const int page = m_editLinePage;
            const std::vector<int> lines = m_editLines;
            const std::array<float, 4> rect = m_editRect;
            const std::string newText = util::wideToUtf8(m_dialog.field1);
            applyPageEdit(*tab, "Edit text", Document::Right::Modify, [page, lines, rect, newText](Document& doc) {
                if (lines.size() == 1) {
                    // One line: re-typeset in the line's own font and size (replaceTextLine).
                    doc.replaceTextLine(page, lines.front(), newText);
                } else {
                    // A paragraph: redact every selected line, then set the new text wrapped
                    // into the lines' union box (pdfcraft `rewrite_block`).
                    for (const int li : lines)
                        doc.replaceTextLine(page, li, "");
                    Document::TextSpec spec;
                    spec.size = std::max(6.0, (rect[3] - rect[1]) / static_cast<double>(lines.size()) * 0.8);
                    doc.addTextBox(page, rect, newText, spec);
                }
            });
        }
        closeDialog();
    }
}

// Add text (pdfcraft edit `added.rs`): a click with the Edit-text tool places the text at the
// clicked point; the dialog takes the string and the size (Base-14 Helvetica, black).
void Shell::drawAddTextDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Add text", closed);
    if (closed) { closeDialog(); return; }
    ui.text(L"Text:", Ui::rect(r.left + 24, y0, 60, 22), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    const D2D_RECT_F f1 = Ui::rect(r.left + 84, y0 - 4, Ui::width(r) - 108, 32);
    if (!m_ui->isFocused("prompt"))
        m_ui->focus("prompt");
    const bool enter = ui.textField("prompt", f1, m_dialog.field1, L"Text");
    ui.text(L"Size:", Ui::rect(r.left + 24, y0 + 36, 60, 22), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    const D2D_RECT_F f2 = Ui::rect(r.left + 84, y0 + 32, 90, 32);
    ui.textField("prompt2", f2, m_dialog.field2, L"12");
    const int button = dialogButtons(ui, m_theme, r, L"Add", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (enter || button == 1) {
        DocumentTab* tab = activeTab();
        if (tab && tab->document && m_addTextPage >= 0) {
            const int page = m_addTextPage;
            const float x = m_addTextX, y = m_addTextY;
            const std::string text = util::wideToUtf8(m_dialog.field1);
            double size = 12.0;
            swscanf_s(m_dialog.field2.c_str(), L"%lf", &size);
            if (size < 4.0) size = 4.0;
            if (size > 288.0) size = 288.0;
            applyPageEdit(*tab, "Add text", Document::Right::Modify, [page, x, y, text, size](Document& doc) {
                Document::TextSpec spec;               // Helvetica (Base-14), black
                spec.size = size;
                doc.addText(page, x, y + static_cast<float>(size) * 0.8f, text, spec);  // y is the baseline
            });
        }
        closeDialog();
    }
}

namespace {

// A number field's value, clamped to [lo, hi]; empty or unparsable keeps `dflt`.
double parseNum(const std::wstring& s, double dflt, double lo, double hi)
{
    double v = dflt;
    if (!s.empty())
        swscanf_s(s.c_str(), L"%lf", &v);
    if (!(v >= lo)) v = lo;               // also catches NaN
    if (v > hi) v = hi;
    return v;
}

// A hex RGB field ("RRGGBB") into `rgb`, falling back to `dflt`.
void parseColor(const std::wstring& s, float rgb[3], const float dflt[3])
{
    for (int i = 0; i < 3; ++i)
        rgb[i] = dflt[i];
    if (s.size() >= 6) {
        const unsigned long v = wcstoul(s.c_str(), nullptr, 16);
        rgb[0] = ((v >> 16) & 0xFF) / 255.0f;
        rgb[1] = ((v >> 8) & 0xFF) / 255.0f;
        rgb[2] = (v & 0xFF) / 255.0f;
    }
}

// A "Remove" button at the dialog's bottom-left (dialogButtons owns the bottom-right).
bool removeButton(Ui& ui, const D2D_RECT_F& r, const wchar_t* label)
{
    const float w = textWidth(ui.graphics(), label, 13.0f) + 32;
    const D2D_RECT_F b = Ui::rect(r.left + 24, r.bottom - 52, w, 32);
    return ui.textButton("dlgremove", label, b, 13.0f, true);
}

} // namespace

// Header & footer (pdfcraft edit marks.rs HeaderFooter; engine applyHeaderFooter): six slots
// (header L/C/R, footer L/C/R) with {page} {pages} {date} {time} {title} {filename} tokens.
void Shell::drawHeaderFooterDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Header & footer", closed);
    if (closed) { closeDialog(); return; }
    ui.text(L"Tokens: {page} {pages} {date} {time} {title} {filename} — applied on every page.",
            Ui::rect(r.left + 24, y0, Ui::width(r) - 48, 20), 11.5f, m_theme.textSecondary);
    const float fw = (Ui::width(r) - 48 - 16) / 3.0f;
    static const wchar_t* kLabels[6] = { L"Header left", L"Header centre", L"Header right",
                                         L"Footer left", L"Footer centre", L"Footer right" };
    bool enter = false;
    for (int row = 0; row < 2; ++row) {
        const float ly = y0 + 26 + row * 66.0f;
        ui.text(row == 0 ? L"Header" : L"Footer", Ui::rect(r.left + 24, ly, 80, 20), 12.5f, m_theme.text, true);
        for (int c = 0; c < 3; ++c) {
            const int i = row * 3 + c;
            const D2D_RECT_F f = Ui::rect(r.left + 24 + c * (fw + 8), ly + 22, fw, 32);
            char id[8];
            std::snprintf(id, sizeof id, "hf%d", i);
            if (i == 0 && !m_ui->isFocused(id))
                m_ui->focus(id);
            enter = ui.textField(id, f, m_hf[i], kLabels[i]) || enter;
        }
    }
    const float ny = y0 + 26 + 2 * 66.0f;
    ui.text(L"Size (pt):", Ui::rect(r.left + 24, ny, 80, 22), 12.5f, m_theme.text);
    const D2D_RECT_F f1 = Ui::rect(r.left + 104, ny - 4, 90, 32);
    enter = ui.textField("hfsize", f1, m_hfSize, L"8") || enter;
    ui.text(L"Margin (pt):", Ui::rect(r.left + 210, ny, 90, 22), 12.5f, m_theme.text);
    const D2D_RECT_F f2 = Ui::rect(r.left + 300, ny - 4, 90, 32);
    enter = ui.textField("hfmargin", f2, m_hfMargin, L"36") || enter;
    const int button = dialogButtons(ui, m_theme, r, L"Apply", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (removeButton(ui, r, L"Remove")) {
        DocumentTab* tab = activeTab();
        if (tab && tab->document)
            applyPageEdit(*tab, "Remove header & footer", Document::Right::Modify,
                          [](Document& doc) { doc.removeHeaderFooter(); });
        closeDialog();
        return;
    }
    if (enter || button == 1) {
        DocumentTab* tab = activeTab();
        if (tab && tab->document) {
            Document::HeaderFooterSpec spec;
            spec.headerLeft = util::wideToUtf8(m_hf[0]);
            spec.headerCenter = util::wideToUtf8(m_hf[1]);
            spec.headerRight = util::wideToUtf8(m_hf[2]);
            spec.footerLeft = util::wideToUtf8(m_hf[3]);
            spec.footerCenter = util::wideToUtf8(m_hf[4]);
            spec.footerRight = util::wideToUtf8(m_hf[5]);
            spec.text.size = parseNum(m_hfSize, 8.0, 4.0, 72.0);
            spec.margin = static_cast<float>(parseNum(m_hfMargin, 36.0, 0.0, 288.0));
            applyPageEdit(*tab, "Header & footer", Document::Right::Modify,
                          [spec](Document& doc) { doc.applyHeaderFooter(spec); });
        }
        closeDialog();
    }
}

// Watermark (pdfcraft marks.rs Watermark; engine applyWatermark): diagonal text across each page.
void Shell::drawWatermarkDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Watermark", closed);
    if (closed) { closeDialog(); return; }
    ui.text(L"Text drawn diagonally across the centre of every page:", Ui::rect(r.left + 24, y0, Ui::width(r) - 48, 20), 12.5f, m_theme.text);
    const D2D_RECT_F f0 = Ui::rect(r.left + 24, y0 + 26, Ui::width(r) - 48, 32);
    if (!m_ui->isFocused("wmtext"))
        m_ui->focus("wmtext");
    bool enter = ui.textField("wmtext", f0, m_wmText, L"DRAFT");
    const float ny = y0 + 70;
    ui.text(L"Size (pt):", Ui::rect(r.left + 24, ny, 80, 22), 12.5f, m_theme.text);
    enter = ui.textField("wmsize", Ui::rect(r.left + 104, ny - 4, 80, 32), m_wmSize, L"48") || enter;
    ui.text(L"Opacity:", Ui::rect(r.left + 200, ny, 60, 22), 12.5f, m_theme.text);
    enter = ui.textField("wmop", Ui::rect(r.left + 260, ny - 4, 60, 32), m_wmOpacity, L"0.30") || enter;
    ui.text(L"Colour:", Ui::rect(r.left + 332, ny, 50, 22), 12.5f, m_theme.text);
    enter = ui.textField("wmcol", Ui::rect(r.left + 382, ny - 4, 34, 32), m_wmColor, L"RRGGBB") || enter;
    const int button = dialogButtons(ui, m_theme, r, L"Apply", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (removeButton(ui, r, L"Remove")) {
        DocumentTab* tab = activeTab();
        if (tab && tab->document)
            applyPageEdit(*tab, "Remove watermark", Document::Right::Modify,
                          [](Document& doc) { doc.removeWatermark(); });
        closeDialog();
        return;
    }
    if (enter || button == 1) {
        DocumentTab* tab = activeTab();
        if (tab && tab->document) {
            Document::WatermarkSpec spec;
            spec.text = util::wideToUtf8(m_wmText);
            spec.size = parseNum(m_wmSize, 48.0, 6.0, 400.0);
            spec.opacity = static_cast<float>(parseNum(m_wmOpacity, 0.3, 0.0, 1.0));
            const float dflt[3] = { 0.75f, 0.75f, 0.75f };
            parseColor(m_wmColor, spec.color, dflt);
            applyPageEdit(*tab, "Watermark", Document::Right::Modify,
                          [spec](Document& doc) { doc.applyWatermark(spec); });
        }
        closeDialog();
    }
}

// Background (pdfcraft marks.rs Background; engine applyBackground): a solid colour behind every page.
void Shell::drawBackgroundDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Background", closed);
    if (closed) { closeDialog(); return; }
    ui.text(L"A solid colour painted behind the content of every page:", Ui::rect(r.left + 24, y0, Ui::width(r) - 48, 20), 12.5f, m_theme.text);
    const float ny = y0 + 34;
    ui.text(L"Colour:", Ui::rect(r.left + 24, ny, 60, 22), 12.5f, m_theme.text);
    if (!m_ui->isFocused("bgcol"))
        m_ui->focus("bgcol");
    bool enter = ui.textField("bgcol", Ui::rect(r.left + 84, ny - 4, 90, 32), m_bgColor, L"FFF3B0");
    ui.text(L"Opacity:", Ui::rect(r.left + 190, ny, 60, 22), 12.5f, m_theme.text);
    enter = ui.textField("bgop", Ui::rect(r.left + 250, ny - 4, 60, 32), m_bgOpacity, L"1.0") || enter;
    const int button = dialogButtons(ui, m_theme, r, L"Apply", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (removeButton(ui, r, L"Remove")) {
        DocumentTab* tab = activeTab();
        if (tab && tab->document)
            applyPageEdit(*tab, "Remove background", Document::Right::Modify,
                          [](Document& doc) { doc.removeBackground(); });
        closeDialog();
        return;
    }
    if (enter || button == 1) {
        DocumentTab* tab = activeTab();
        if (tab && tab->document) {
            Document::BackgroundSpec spec;
            const float dflt[3] = { 1.0f, 0.95f, 0.69f };
            parseColor(m_bgColor, spec.color, dflt);
            spec.opacity = static_cast<float>(parseNum(m_bgOpacity, 1.0, 0.0, 1.0));
            applyPageEdit(*tab, "Background", Document::Right::Modify,
                          [spec](Document& doc) { doc.applyBackground(spec); });
        }
        closeDialog();
    }
}

// Bates numbering (pdfcraft marks.rs expand "Bates Number#digits#start#pre#suf"; engine
// applyBates): prefix + zero-padded number + suffix at the bottom-right of every page.
void Shell::drawBatesDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Bates numbering", closed);
    if (closed) { closeDialog(); return; }
    ui.text(L"Stamped at the bottom-right of every page:", Ui::rect(r.left + 24, y0, Ui::width(r) - 48, 20), 12.5f, m_theme.text);
    const float w2 = (Ui::width(r) - 48 - 8) * 0.5f;
    bool enter = false;
    ui.text(L"Prefix:", Ui::rect(r.left + 24, y0 + 28, 80, 22), 12.5f, m_theme.text);
    if (!m_ui->isFocused("btpre"))
        m_ui->focus("btpre");
    enter = ui.textField("btpre", Ui::rect(r.left + 24, y0 + 50, w2, 32), m_batesPrefix, L"") || enter;
    ui.text(L"Suffix:", Ui::rect(r.left + 32 + w2, y0 + 28, 80, 22), 12.5f, m_theme.text);
    enter = ui.textField("btsuf", Ui::rect(r.left + 32 + w2, y0 + 50, w2, 32), m_batesSuffix, L"") || enter;
    const float ny = y0 + 94;
    ui.text(L"Start:", Ui::rect(r.left + 24, ny, 60, 22), 12.5f, m_theme.text);
    enter = ui.textField("btstart", Ui::rect(r.left + 84, ny - 4, 70, 32), m_batesStart, L"1") || enter;
    ui.text(L"Digits:", Ui::rect(r.left + 166, ny, 50, 22), 12.5f, m_theme.text);
    enter = ui.textField("btdigits", Ui::rect(r.left + 216, ny - 4, 60, 32), m_batesDigits, L"6") || enter;
    ui.text(L"Size (pt):", Ui::rect(r.left + 288, ny, 70, 22), 12.5f, m_theme.text);
    enter = ui.textField("btsize", Ui::rect(r.left + 358, ny - 4, 58, 32), m_batesSize, L"10") || enter;
    const int button = dialogButtons(ui, m_theme, r, L"Apply", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (removeButton(ui, r, L"Remove")) {
        DocumentTab* tab = activeTab();
        if (tab && tab->document)
            applyPageEdit(*tab, "Remove Bates numbering", Document::Right::Modify,
                          [](Document& doc) { doc.removeBates(); });
        closeDialog();
        return;
    }
    if (enter || button == 1) {
        DocumentTab* tab = activeTab();
        if (tab && tab->document) {
            Document::BatesSpec spec;
            spec.prefix = util::wideToUtf8(m_batesPrefix);
            spec.suffix = util::wideToUtf8(m_batesSuffix);
            spec.start = static_cast<int>(parseNum(m_batesStart, 1.0, 0.0, 1e9));
            spec.digits = static_cast<int>(parseNum(m_batesDigits, 6.0, 1.0, 15.0));
            spec.text.size = parseNum(m_batesSize, 10.0, 4.0, 72.0);
            applyPageEdit(*tab, "Bates numbering", Document::Right::Modify,
                          [spec](Document& doc) { doc.applyBates(spec); });
        }
        closeDialog();
    }
}

// Recognize text / OCR (pdfcraft ocr): MuPDF's pdfocr writer drives the Tesseract engine
// compiled into libmupdf (HAVE_TESSERACT); the language data (<code>.traineddata from the
// tesseract-ocr tessdata_best project, fetched by tools\fetch_tessdata.ps1 into
// build\tessdata and installed to {app}\tessdata) is resolved by findOcrDataDir. The result
// is a searchable copy - the original document is untouched - opened in a new tab.
namespace {

// Segmentation-mode choices shared by the OCR and OCR Verify dialogs (Tesseract PSM values:
// 3 auto, 1 auto + orientation detection, 6 single uniform block, 11 sparse text, 4 single column).
int ocrPsmValue(int choice)
{
    static const int kPsm[] = { 3, 1, 6, 11, 4 };
    return kPsm[std::clamp(choice, 0, 4)];
}

} // namespace

void Shell::drawOcrDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, m_ocrMultiple ? L"Recognize text in multiple files" : L"Recognize text (OCR)", closed);
    if (closed) { closeDialog(); return; }
    if (m_ocrMultiple) {
        ui.text(util::format(L"%d files selected. Each one is recognized and saved where you choose.",
                             static_cast<int>(m_ocrFiles.size())).c_str(),
                Ui::rect(r.left + 24, y0, Ui::width(r) - 48, 20), 12.5f, m_theme.text);
    } else {
        ui.text(m_ocrEngine == 1
                    ? L"Creates a searchable copy: every page is rendered and read with Tesseract directly."
                    : L"Creates a searchable copy: every page is rendered and read with Tesseract (via MuPDF).",
                Ui::rect(r.left + 24, y0, Ui::width(r) - 48, 20), 12.5f, m_theme.text);
        ui.text(L"The original document is unchanged; the copy opens in a new tab.",
                Ui::rect(r.left + 24, y0 + 20, Ui::width(r) - 48, 20), 12.5f, m_theme.text);
    }
    bool enter = false;
    float y = y0 + (m_ocrMultiple ? 30.0f : 50.0f);
    ui.text(L"Language (Tesseract code):", Ui::rect(r.left + 24, y, 190, 22), 12.5f, m_theme.text);
    if (!m_ui->isFocused("ocrLang"))
        m_ui->focus("ocrLang");
    enter = ui.textField("ocrLang", Ui::rect(r.left + 220, y - 4, 120, 32), m_dialog.field1, L"eng") || enter;
    ui.text(L"e.g. eng, deu, fra, hin", Ui::rect(r.left + 348, y, 150, 22), 12.5f, m_theme.textSecondary);
    y += 42.0f;
    ui.text(L"Resolution (DPI):", Ui::rect(r.left + 24, y, 190, 22), 12.5f, m_theme.text);
    enter = ui.textField("ocrDpi", Ui::rect(r.left + 220, y - 4, 120, 32), m_dialog.field2, L"300") || enter;
    ui.text(L"300 suits most scans", Ui::rect(r.left + 348, y, 150, 22), 12.5f, m_theme.textSecondary);
    y += 42.0f;
    ui.text(L"Tessdata folder:", Ui::rect(r.left + 24, y, 190, 22), 12.5f, m_theme.text);
    const D2D_RECT_F dataField = Ui::rect(r.left + 220, y - 4, Ui::width(r) - 220 - 118, 32);
    enter = ui.textField("ocrData", dataField, m_ocrDataDir, L"Auto (next to PDFbin.exe)") || enter;
    if (ui.textButton("ocrBrowse", L"Browse\u2026", Ui::rect(r.right - 24 - 110, y - 4, 110, 32), 12.5f, true)) {
        std::wstring folder;
        if (pickFolder(folder))
            m_ocrDataDir = folder;
    }
    y += 42.0f;
    const std::wstring language = m_dialog.field1.empty() ? std::wstring(L"eng") : m_dialog.field1;
    std::wstring folder;
    const bool found = findOcrDataDir(language, folder);
    const std::wstring status = found
        ? util::format(L"%s.traineddata found in %s", language.c_str(), folder.c_str())
        : util::format(L"No %s.traineddata found. Run tools\\fetch_tessdata.ps1, "
                       L"or browse to a tessdata folder (github.com/tesseract-ocr/tessdata_best).", language.c_str());
    ui.text(status.c_str(), Ui::rect(r.left + 24, y, Ui::width(r) - 48, 40), 12.0f,
            found ? m_theme.textSecondary : rgb(0xC42B1C), false, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);
    y += 46.0f;
    const PrefOption engines[] = { { L"MuPDF", nullptr }, { L"Tesseract direct", nullptr } };
    m_ocrEngine = prefSegmented(ui, m_theme, "ocrengine", r.left + 24, y, Ui::width(r) - 48, L"Engine",
                                L"MuPDF is the one-click default; Tesseract direct adds segmentation control", engines, 2, m_ocrEngine);
    y += 54.0f;
    if (m_ocrEngine == 1) {
        const PrefOption psms[] = { { L"Auto", nullptr }, { L"Auto + orientation", nullptr }, { L"Single block", nullptr },
                                    { L"Sparse text", nullptr }, { L"Single column", nullptr } };
        m_ocrPsm = prefSegmented(ui, m_theme, "ocrpsm", r.left + 24, y, Ui::width(r) - 48, L"Segmentation",
                                 L"How Tesseract groups the page into blocks of text", psms, 5, m_ocrPsm);
        y += 54.0f;
    }
    ui.text(L"Recognition runs on this computer and can take a while on large documents; PDFbin is busy until it finishes.",
            Ui::rect(r.left + 24, y, Ui::width(r) - 48, 40), 12.0f, m_theme.textSecondary, false,
            DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);
    const int button = dialogButtons(ui, m_theme, r, L"Recognize text", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (enter || button == 1)
        runOcr();
}

// OCR verify (build 35): review direct-Tesseract words page by page before applying.
// Recognition is lazy per page and cached (words + editable texts); accepted corrections
// are handed to ocrDocumentDirect as the reviewed-words map, unvisited pages are
// recognized there with the same settings. Runs only on the active document.
void Shell::drawOcrVerifyDialog()
{
    // OCR verify (full): the page image with per-word boxes colour-coded by confidence
    // (click a box to edit that word; drag a region to re-recognize just it), a word list
    // grouped by line, and a custom dictionary that trusts its words regardless of raw
    // confidence. Corrections are written as the searchable text layer on submit.
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"OCR verify", closed);
    if (closed) { closeDialog(); return; }
    DocumentTab* tab = activeTab();
    if (!tab || !tab->document) { closeDialog(); return; }
    const int pageCount = tab->document->pageCount();
    if (m_ocrVerifyPage < 0 || m_ocrVerifyPage >= pageCount)
        m_ocrVerifyPage = std::clamp(tab->page, 0, std::max(0, pageCount - 1));
    const int page = m_ocrVerifyPage;

    auto directOptions = [&]() {
        Document::DirectOcrOptions opts;
        opts.language = m_dialog.field1.empty() ? std::string("eng") : util::wideToUtf8(m_dialog.field1);
        int dpi = 300;
        swscanf_s(m_dialog.field2.c_str(), L"%d", &dpi);
        opts.dpi = std::clamp(dpi, 72, 1200);
        opts.pageSegMode = ocrPsmValue(m_ocrPsm);
        std::wstring folder;
        if (findOcrDataDir(util::fromUtf8(opts.language), folder))
            opts.dataDir = util::wideToUtf8(folder);
        else if (!m_ocrDataDir.empty())
            opts.dataDir = util::wideToUtf8(m_ocrDataDir);
        return opts;
    };
    auto ensurePage = [&](int pg) {
        if (m_ocrVerifyTried.count(pg))
            return;
        m_ocrVerifyTried.insert(pg);
        const HCURSOR arrow = LoadCursorW(nullptr, IDC_ARROW);
        SetCursor(LoadCursorW(nullptr, IDC_WAIT));
        try {
            auto found = tab->document->ocrPageDirect(pg, directOptions());
            std::vector<std::wstring> texts;
            texts.reserve(found.size());
            for (const auto& w : found)
                texts.push_back(util::fromUtf8(w.text));
            m_ocrReviewWords[pg] = std::move(found);
            m_ocrReviewText[pg] = std::move(texts);
        } catch (const std::exception& e) {
            toast(util::fromUtf8(e.what()));
            m_ocrReviewWords[pg] = {};
            m_ocrReviewText[pg] = {};
        }
        SetCursor(arrow);
    };
    ensurePage(page);

    // The dictionary: ';'-separated words, case-insensitive (pdfcraft's UI dictionary
    // format). Reparsed only when the text changes.
    if (m_ocrDictText != m_ocrDictCache) {
        m_ocrDictCache = m_ocrDictText;
        m_ocrDictSet.clear();
        const std::wstring& text = m_ocrDictText;
        size_t pos = 0;
        while (m_ocrDictSet.size() < 65536) {
            const size_t semi = text.find(L';', pos);
            std::wstring word = text.substr(pos, semi == std::wstring::npos ? std::wstring::npos : semi - pos);
            const size_t b = word.find_first_not_of(L" \t\r\n");
            const size_t e = word.find_last_not_of(L" \t\r\n");
            word = b == std::wstring::npos ? L"" : word.substr(b, e - b + 1);
            if (!word.empty() && word.size() <= 1024) {
                for (wchar_t& ch : word)
                    ch = static_cast<wchar_t>(towlower(ch));
                m_ocrDictSet.insert(word);
            }
            if (semi == std::wstring::npos)
                break;
            pos = semi + 1;
        }
    }
    auto inDict = [&](const std::wstring& w) {
        if (m_ocrDictSet.empty() || w.empty())
            return false;
        std::wstring lw = w;
        for (wchar_t& ch : lw)
            ch = static_cast<wchar_t>(towlower(ch));
        return m_ocrDictSet.count(lw) != 0;
    };

    auto& words = m_ocrReviewWords[page];
    auto& texts = m_ocrReviewText[page];
    if (texts.size() != words.size())
        texts.assign(words.size(), L"");

    int lowCount = 0, trusted = 0;
    for (size_t i = 0; i < words.size(); ++i) {
        if (inDict(texts[i]))
            ++trusted;
        else if (words[i].confidence < 60.0f)
            ++lowCount;
    }

    const float x = r.left + 24, w = Ui::width(r) - 48;
    float y = y0;
    ui.text(util::format(L"Page %d of %d \u00B7 %d word(s) \u00B7 %d below 60%% confidence (%d trusted by the dictionary). "
                         L"Edit any word or click its box on the image; drag on the image to re-recognize a region.",
                         page + 1, pageCount, static_cast<int>(words.size()), lowCount, trusted).c_str(),
            Ui::rect(x, y, w, 36), 12.0f, m_theme.textSecondary, false,
            DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);
    y += 40.0f;
    ui.text(L"Language:", Ui::rect(x, y + 5, 74, 22), 12.5f, m_theme.text);
    ui.textField("ocrvlang", Ui::rect(x + 78, y, 92, 30), m_dialog.field1, L"eng");
    ui.text(L"DPI:", Ui::rect(x + 182, y + 5, 36, 22), 12.5f, m_theme.text);
    ui.textField("ocrvdpi", Ui::rect(x + 220, y, 66, 30), m_dialog.field2, L"300");
    if (ui.textButton("ocrvre", L"Re-recognize page", Ui::rect(x + 298, y, 150, 30), 12.5f, true)) {
        m_ocrReviewWords.erase(page);
        m_ocrReviewText.erase(page);
        m_ocrVerifyTried.erase(page);
        m_ocrVerifyScroll = 0.0f;
        ensurePage(page);
    }
    y += 38.0f;
    const PrefOption psms[] = { { L"Auto", nullptr }, { L"Auto + orientation", nullptr }, { L"Single block", nullptr },
                                { L"Sparse text", nullptr }, { L"Single column", nullptr } };
    m_ocrPsm = prefSegmented(ui, m_theme, "ocrvpsm", x, y, w, L"Segmentation",
                             L"Applies when a page (or region) is (re-)recognized", psms, 5, m_ocrPsm);
    y += 54.0f;
    ui.text(L"Dictionary:", Ui::rect(x, y + 5, 86, 22), 12.5f, m_theme.text);
    ui.textField("ocrvdictt", Ui::rect(x + 90, y, w - 90 - 150, 30), m_ocrDictText, L"Trusted words, separated by ;");
    ui.text(util::format(L"%d word(s)", static_cast<int>(m_ocrDictSet.size())).c_str(),
            Ui::rect(r.right - 24 - 140, y + 5, 140, 22), 12.0f, m_theme.textSecondary, false,
            DWRITE_TEXT_ALIGNMENT_TRAILING);
    y += 38.0f;
    if (ui.textButton("ocrvprev", L"\u25C0 Prev page", Ui::rect(x, y, 120, 30), 12.5f, true) && page > 0) {
        m_ocrVerifyPage = page - 1;
        m_ocrVerifyScroll = 0.0f;
        ensurePage(m_ocrVerifyPage);
        closeDialog(); openDialog(DialogKind::OcrVerify);   // redraw next frame on the new page
        return;
    }
    if (ui.textButton("ocrvnext", L"Next page \u25B6", Ui::rect(x + 128, y, 120, 30), 12.5f, true) && page + 1 < pageCount) {
        m_ocrVerifyPage = page + 1;
        m_ocrVerifyScroll = 0.0f;
        ensurePage(m_ocrVerifyPage);
        closeDialog(); openDialog(DialogKind::OcrVerify);
        return;
    }
    ui.text(util::format(L"Page %d / %d", page + 1, pageCount).c_str(),
            Ui::rect(x + 260, y + 5, 160, 22), 12.5f, m_theme.textSecondary);
    y += 40.0f;

    const D2D_RECT_F body = Ui::rect(x, y, w, r.bottom - y - 64.0f);
    const float imgW = w * 0.52f;
    const D2D_RECT_F imgArea = Ui::rect(body.left, body.top, imgW - 8, Ui::height(body));
    const D2D_RECT_F listArea = Ui::rect(body.left + imgW + 8, body.top, w - imgW - 16, Ui::height(body));

    // --- page image with confidence boxes ---
    const PageRect pb = tab->document->pageBounds(page);
    const float pw = std::max(1.0f, pb.width()), ph = std::max(1.0f, pb.height());
    const float fit = std::min(Ui::width(imgArea) / pw, Ui::height(imgArea) / ph);
    const D2D_RECT_F disp = Ui::rect(imgArea.left + (Ui::width(imgArea) - pw * fit) * 0.5f,
                                     imgArea.top + (Ui::height(imgArea) - ph * fit) * 0.5f, pw * fit, ph * fit);
    ui.fill(disp, m_theme.paper);
    {
        const float ppp = tab->zoom * 96.0f / 72.0f * m_scale * (static_cast<float>(m_settings.renderScale) / 100.0f);
        if (ID2D1Bitmap1* bmp = m_pages.get(m_graphics.dc(), *tab->document, page, ppp))
            m_graphics.dc()->DrawBitmap(bmp, &disp, 1.0f, D2D1_INTERPOLATION_MODE_LINEAR, nullptr, nullptr);
    }
    ui.stroke(disp, m_theme.border, 1.0f, 0.0f);
    auto wordScreen = [&](size_t i) {
        const auto& wd = words[i];
        return Ui::rect(disp.left + (wd.x0 - pb.x0) * fit, disp.top + (wd.y0 - pb.y0) * fit,
                        (wd.x1 - wd.x0) * fit, (wd.y1 - wd.y0) * fit);
    };
    int focusWord = -1;
    for (size_t i = 0; i < words.size(); ++i) {
        if (ui.isFocused(("ocrvw" + std::to_string(i)).c_str())) {
            focusWord = static_cast<int>(i);
            break;
        }
    }
    ui.pushClip(disp);
    for (size_t i = 0; i < words.size(); ++i) {
        const D2D_RECT_F wr = wordScreen(i);
        if (static_cast<int>(i) == focusWord) {
            ui.stroke(wr, m_theme.accent, 2.0f, 0.0f);
        } else {
            const float conf = words[i].confidence;
            const Colour box = inDict(texts[i]) ? rgb(0x2B8A3E)
                               : conf < 60.0f    ? rgb(0xC42B1C)
                               : conf < 85.0f    ? rgb(0xB7791F)
                                                 : m_theme.border;
            ui.stroke(wr, box, 1.0f, 0.0f);
        }
    }
    ui.popClip();
    ui.text(L"Drag to re-recognize a region \u00B7 click a box to edit its word",
            Ui::rect(imgArea.left, imgArea.bottom - 20, Ui::width(imgArea), 18), 11.0f, m_theme.textSecondary);

    // Region drag / box click on the image.
    if (ui.pressedOn("ocrvimg", disp)) {
        m_ocrRegionDrag = true;
        m_ocrRegionSX = m_ocrRegionEX = m_input.x;
        m_ocrRegionSY = m_ocrRegionEY = m_input.y;
    }
    if (m_ocrRegionDrag && m_input.down) {
        m_ocrRegionEX = m_input.x;
        m_ocrRegionEY = m_input.y;
        const D2D_RECT_F rr = Ui::rect(std::min(m_ocrRegionSX, m_ocrRegionEX), std::min(m_ocrRegionSY, m_ocrRegionEY),
                                       std::fabs(m_ocrRegionEX - m_ocrRegionSX), std::fabs(m_ocrRegionEY - m_ocrRegionSY));
        ui.stroke(rr, m_theme.accent, 1.5f, 0.0f);
    }
    if (m_ocrRegionDrag && !m_input.down) {
        m_ocrRegionDrag = false;
        const float dw = std::fabs(m_ocrRegionEX - m_ocrRegionSX), dh = std::fabs(m_ocrRegionEY - m_ocrRegionSY);
        if (std::max(dw, dh) < 5.0f) {
            for (size_t i = words.size(); i-- > 0;) {
                const D2D_RECT_F wr = wordScreen(i);
                if (m_ocrRegionSX >= wr.left && m_ocrRegionSX <= wr.right &&
                    m_ocrRegionSY >= wr.top && m_ocrRegionSY <= wr.bottom) {
                    ui.focus(("ocrvw" + std::to_string(i)).c_str());
                    m_ocrPendingWord = static_cast<int>(i);
                    break;
                }
            }
        } else {
            const float lx0 = pb.x0 + (std::min(m_ocrRegionSX, m_ocrRegionEX) - disp.left) / fit;
            const float ly0 = pb.y0 + (std::min(m_ocrRegionSY, m_ocrRegionEY) - disp.top) / fit;
            const float lx1 = pb.x0 + (std::max(m_ocrRegionSX, m_ocrRegionEX) - disp.left) / fit;
            const float ly1 = pb.y0 + (std::max(m_ocrRegionSY, m_ocrRegionEY) - disp.top) / fit;
            const HCURSOR arrow = LoadCursorW(nullptr, IDC_ARROW);
            SetCursor(LoadCursorW(nullptr, IDC_WAIT));
            try {
                std::vector<Document::OcrWord> fresh = tab->document->ocrRegionDirect(page, lx0, ly0, lx1, ly1, directOptions());
                const int freshCount = static_cast<int>(fresh.size());
                SetCursor(arrow);
                // Splice: words intersecting the region make room for the fresh recognition.
                std::vector<Document::OcrWord> merged;
                std::vector<std::wstring> mtexts;
                bool inserted = false;
                for (size_t i = 0; i < words.size(); ++i) {
                    const Document::OcrWord& wd = words[i];
                    if (wd.x1 > lx0 && wd.x0 < lx1 && wd.y1 > ly0 && wd.y0 < ly1) {
                        if (!inserted) {
                            for (auto& fw : fresh) {
                                mtexts.push_back(util::fromUtf8(fw.text));
                                merged.push_back(std::move(fw));
                            }
                            inserted = true;
                        }
                        continue;
                    }
                    merged.push_back(wd);
                    mtexts.push_back(texts[i]);
                }
                if (!inserted) {
                    for (auto& fw : fresh) {
                        mtexts.push_back(util::fromUtf8(fw.text));
                        merged.push_back(std::move(fw));
                    }
                }
                m_ocrReviewWords[page] = std::move(merged);
                m_ocrReviewText[page] = std::move(mtexts);
                toast(util::format(L"Region re-recognized: %d word(s).", freshCount).c_str());
            } catch (const std::exception& e) {
                SetCursor(arrow);
                toast(util::fromUtf8(e.what()));
            }
        }
    }

    // --- word list, grouped by line ---
    std::vector<std::pair<size_t, size_t>> groups;
    for (size_t i = 0; i < words.size();) {
        size_t j = i + 1;
        float bandMin = words[i].y0, bandMax = words[i].y1;
        while (j < words.size()) {
            const float cy = (words[j].y0 + words[j].y1) * 0.5f;
            if (cy < bandMin - 2.0f || cy > bandMax + 2.0f)
                break;
            bandMin = std::min(bandMin, words[j].y0);
            bandMax = std::max(bandMax, words[j].y1);
            ++j;
        }
        groups.push_back({ i, j });
        i = j;
    }
    const float rowH = 26.0f, headH = 20.0f;
    float contentH = 0.0f;
    std::vector<float> rowTop(words.size(), 0.0f);
    for (const auto& g : groups) {
        for (size_t i = g.first; i < g.second; ++i)
            rowTop[i] = contentH + headH + static_cast<float>(i - g.first) * rowH;
        contentH += headH + static_cast<float>(g.second - g.first) * rowH;
    }
    if (m_ocrPendingWord >= 0 && m_ocrPendingWord < static_cast<int>(words.size())) {
        m_ocrVerifyScroll = std::clamp(rowTop[static_cast<size_t>(m_ocrPendingWord)] - Ui::height(listArea) * 0.4f,
                                       0.0f, std::max(0.0f, contentH - Ui::height(listArea)));
        m_ocrPendingWord = -1;
    }
    m_ocrVerifyScroll = std::clamp(m_ocrVerifyScroll, 0.0f, std::max(0.0f, contentH - Ui::height(listArea)));
    m_ocrVerifyScroll -= ui.wheelOver(listArea);
    m_ocrVerifyScroll = std::clamp(m_ocrVerifyScroll, 0.0f, std::max(0.0f, contentH - Ui::height(listArea)));
    ui.pushClip(listArea);
    float ly = listArea.top - m_ocrVerifyScroll;
    int lineNo = 0;
    for (const auto& g : groups) {
        ++lineNo;
        std::wstring preview;
        for (size_t i = g.first; i < g.second && preview.size() < 90; ++i) {
            if (!preview.empty())
                preview += L" ";
            preview += texts[i];
        }
        ui.text((L"Line " + std::to_wstring(lineNo) + L": " + preview).c_str(),
                Ui::rect(listArea.left + 2, ly + 2, Ui::width(listArea) - 4, 18), 11.0f, m_theme.textSecondary);
        ly += headH;
        for (size_t i = g.first; i < g.second; ++i) {
            const float conf = words[i].confidence;
            const bool dict = inDict(texts[i]);
            const Colour confColor = dict ? rgb(0x2B8A3E)
                                 : conf < 60.0f ? rgb(0xC42B1C)
                                 : conf < 85.0f ? rgb(0xB7791F)
                                                : m_theme.textSecondary;
            ui.text(util::format(L"%d%%", static_cast<int>(conf + 0.5f)).c_str(),
                    Ui::rect(listArea.left + 6, ly + 4, 44, 20), 12.0f, confColor);
            const bool showDict = !dict && conf < 85.0f && !texts[i].empty();
            const float nameW = Ui::width(listArea) - 64.0f - (showDict ? 34.0f : 4.0f);
            ui.textField(("ocrvw" + std::to_string(i)).c_str(),
                         Ui::rect(listArea.left + 54, ly + 1, nameW, rowH - 2), texts[i], L"");
            if (showDict && ui.textButton(("ocrvdict" + std::to_string(i)).c_str(), L"+dict",
                                          Ui::rect(listArea.left + 54 + nameW + 4, ly + 3, 30, rowH - 6), 10.5f, true)) {
                if (!m_ocrDictText.empty())
                    m_ocrDictText += L"; ";
                m_ocrDictText += texts[i];
            }
            ly += rowH;
        }
    }
    if (words.empty())
        ui.text(L"No words recognized on this page.", Ui::rect(listArea.left, listArea.top + 4, Ui::width(listArea), 22),
                12.5f, m_theme.textSecondary);
    ui.popClip();
    ui.endScroll(listArea, contentH, m_ocrVerifyScroll);

    const int button = dialogButtons(ui, m_theme, r, L"Create searchable PDF", L"Close");
    if (button == 2) { closeDialog(); return; }
    if (button == 1) {
        // Sync the current page's edits into its word list, then hand every reviewed page
        // (empty-text words dropped) to the direct engine; unvisited pages are recognized
        // there with the same settings.
        auto& curWords = m_ocrReviewWords[m_ocrVerifyPage];
        auto& curTexts = m_ocrReviewText[m_ocrVerifyPage];
        for (size_t i = 0; i < curWords.size() && i < curTexts.size(); ++i)
            curWords[i].text = util::wideToUtf8(curTexts[i]);
        std::map<int, std::vector<Document::OcrWord>> reviewed;
        for (const auto& kv : m_ocrReviewWords) {
            std::vector<Document::OcrWord> kept;
            for (const auto& wd : kv.second)
                if (!wd.text.empty())
                    kept.push_back(wd);
            reviewed[kv.first] = std::move(kept);
        }
        const HCURSOR arrow = LoadCursorW(nullptr, IDC_ARROW);
        SetCursor(LoadCursorW(nullptr, IDC_WAIT));
        std::unique_ptr<Document> result;
        try {
            result = tab->document->ocrDocumentDirect(directOptions(), &reviewed);
        } catch (const std::exception& e) {
            SetCursor(arrow);
            toast(util::fromUtf8(e.what()));
            return;                                   // the dialog stays open for correction
        }
        SetCursor(arrow);
        const std::wstring title = tab->title + L" (OCR)";
        closeDialog();
        openDocumentTab(std::move(result), title, L"", 0);
    }
}

// Word count (File > Word count; engine Document::wordCount).
void Shell::drawWordCountDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Word count", closed);
    if (closed) { closeDialog(); return; }
    const DocumentTab* tab = activeTab();
    const Document::WordCount wc = tab && tab->document ? tab->document->wordCount() : Document::WordCount{};
    const std::pair<const wchar_t*, long long> rows[] = {
        { L"Pages", wc.pages }, { L"Words", wc.words }, { L"Characters", wc.characters }, { L"Lines", wc.lines },
    };
    float y = y0 + 6.0f;
    for (const auto& [label, value] : rows) {
        ui.text(label, Ui::rect(r.left + 24, y, Ui::width(r) - 120, 24), 12.5f, m_theme.text);
        ui.text(std::to_wstring(value).c_str(), Ui::rect(r.right - 24 - 80, y, 80, 24), 12.5f, m_theme.text, true,
                DWRITE_TEXT_ALIGNMENT_TRAILING);
        y += 26.0f;
    }
    if (dialogButtons(ui, m_theme, r, L"OK", nullptr) == 1)
        closeDialog();
}

// Page numbering (Pages > Number; engine Document::numberPages): style, prefix, first number,
// over a page range (1-based fields, default = all pages).
void Shell::drawPageNumberDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Number pages", closed);
    if (closed) { closeDialog(); return; }
    static const wchar_t* kStyles[] = { L"1, 2, 3", L"I, II, III", L"i, ii, iii", L"A, B, C", L"a, b, c", L"none" };
    if (m_pnFrom.empty()) {
        m_pnFrom = L"1";
        m_pnTo = std::to_wstring(pageCount());
    }
    ui.text(L"Pages:", Ui::rect(r.left + 24, y0, 60, 22), 12.5f, m_theme.text);
    bool enter = ui.textField("pnfrom", Ui::rect(r.left + 84, y0 - 4, 70, 32), m_pnFrom, L"1");
    ui.text(L"to", Ui::rect(r.left + 162, y0, 24, 22), 12.5f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_CENTER);
    enter = ui.textField("pnto", Ui::rect(r.left + 186, y0 - 4, 70, 32), m_pnTo, L"all") || enter;
    ui.text(L"Style:", Ui::rect(r.left + 268, y0, 50, 22), 12.5f, m_theme.text);
    float sx = r.left + 24;
    const float sy = y0 + 30;
    for (int i = 0; i < 6; ++i) {
        const float bw = (Ui::width(r) - 48 - 5 * 6) / 6.0f;
        const D2D_RECT_F b = Ui::rect(sx, sy, bw, 28);
        if (m_pnStyle == i)
            ui.fill(b, m_theme.selectedBg, 6.0f);
        ui.text(kStyles[i], b, 10.5f, m_pnStyle == i ? m_theme.text : m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        if (ui.clicked((std::string("pnst") + std::to_string(i)).c_str(), b))
            m_pnStyle = i;
        sx += bw + 6;
    }
    const float ny = sy + 40;
    ui.text(L"Prefix:", Ui::rect(r.left + 24, ny, 60, 22), 12.5f, m_theme.text);
    enter = ui.textField("pnpre", Ui::rect(r.left + 84, ny - 4, 120, 32), m_pnPrefix, L"") || enter;
    ui.text(L"First number:", Ui::rect(r.left + 216, ny, 90, 22), 12.5f, m_theme.text);
    enter = ui.textField("pnfirst", Ui::rect(r.left + 306, ny - 4, 70, 32), m_pnFirst, L"1") || enter;
    const int button = dialogButtons(ui, m_theme, r, L"Apply", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (enter || button == 1) {
        DocumentTab* tab = activeTab();
        if (tab && tab->document) {
            const int count = tab->document->pageCount();
            int from = static_cast<int>(parseNum(m_pnFrom, 1.0, 1.0, 1e9)) - 1;
            int to = static_cast<int>(parseNum(m_pnTo, count, 1.0, 1e9)) - 1;
            from = std::clamp(from, 0, count - 1);
            to = std::clamp(to, from, count - 1);
            const std::string prefix = util::wideToUtf8(m_pnPrefix);
            const uint32_t first = static_cast<uint32_t>(parseNum(m_pnFirst, 1.0, 0.0, 4e9));
            const auto style = static_cast<Document::LabelStyle>(m_pnStyle);
            applyPageEdit(*tab, "Number pages", Document::Right::Assemble,
                          [from, to, style, prefix, first](Document& doc) { doc.numberPages(from, to, style, prefix, first); });
            rebuildTabModel(*tab);
        }
        closeDialog();
    }
}

// The 3D models panel's save button (build 50): extract annots3d()[index]'s
// U3D/PRC stream to a chosen file.
void Shell::extractModel3dRow(DocumentTab& tab, int index)
{
    if (index < 0 || index >= static_cast<int>(tab.models3d.size()) || !tab.document)
        return;
    std::string bytes;
    if (!tab.document->extractModel3d(index, bytes)) {
        toast(L"That model could not be extracted (unknown or unreadable stream).");
        return;
    }
    const Document::Annot3dInfo& m = tab.models3d[static_cast<size_t>(index)];
    const std::wstring ext = m.kind == "PRC" ? L"prc" : L"u3d";
    const std::wstring filter = m.kind == "PRC" ? L"*.prc" : L"*.u3d";
    std::wstring dest;
    if (!pickSavePath(dest, L"Save 3D model", filter.c_str(), ext.c_str()))
        return;
    if (writeAllBytes(dest, std::vector<uint8_t>(bytes.begin(), bytes.end())))
        toast(util::format(L"Saved %s (%lld KB).", util::fileNamePart(dest).c_str(), static_cast<long long>(bytes.size()) / 1024));
    else
        toast(L"Could not write that file.");
}

// XFA information (build 50; build 28's report becomes a dialog): the XFA
// packets with their sizes, the fields the datasets packet names, and Extract
// for the selected packet's XML. PDFbin cannot render an XFA layout - MuPDF
// has no XFA engine either - so this is inspection and data rescue, not editing.
void Shell::drawXfaInfoDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"XFA information", closed);
    if (closed) { closeDialog(); return; }
    const float w = Ui::width(r);
    if (m_xfaPacketSel < 0 || m_xfaPacketSel >= static_cast<int>(m_xfaInfo.packets.size()))
        m_xfaPacketSel = 0;
    float y = y0 + 6;
    if (!m_xfaInfo.present) {
        ui.text(L"This document has no XFA form. Its fields are ordinary AcroForm fields.", Ui::rect(r.left + 24, y, w - 48, 44), 12.5f, m_theme.textSecondary);
    } else {
        ui.text(L"Packets in the XFA form:", Ui::rect(r.left + 24, y, w - 48, 20), 12.5f, m_theme.textSecondary);
        y += 24.0f;
        const int shown = std::min<int>(static_cast<int>(m_xfaInfo.packets.size()), 8);
        for (int i = 0; i < shown; ++i) {
            const auto& pkt = m_xfaInfo.packets[static_cast<size_t>(i)];
            const D2D_RECT_F row = Ui::rect(r.left + 24, y, w - 48, 26);
            const std::wstring label = util::fromUtf8(pkt.first)
                                       + util::format(L" \u00B7 %lld KB", static_cast<long long>(pkt.second / 1024));
            if (ui.textButton(("xfapkt" + std::to_string(i)).c_str(), label.c_str(), row, 12.5f, m_xfaPacketSel == i))
                m_xfaPacketSel = i;
            y += 28.0f;
        }
        if (static_cast<int>(m_xfaInfo.packets.size()) > shown)
            ui.text(util::format(L"\u2026and %d more packet(s).", static_cast<int>(m_xfaInfo.packets.size()) - shown).c_str(),
                    Ui::rect(r.left + 24, y, w - 48, 18), 11.5f, m_theme.textSecondary);
        y += 6.0f;
        if (!m_xfaInfo.fieldNames.empty()) {
            ui.text(util::format(L"%d field(s) named in the datasets packet:", static_cast<int>(m_xfaInfo.fieldNames.size())).c_str(),
                    Ui::rect(r.left + 24, y, w - 48, 20), 12.5f, m_theme.textSecondary);
            y += 22.0f;
            std::wstring names;
            for (size_t i = 0; i < m_xfaInfo.fieldNames.size() && i < 6; ++i)
                names += (i ? L", " : L"") + util::fromUtf8(m_xfaInfo.fieldNames[i]);
            if (m_xfaInfo.fieldNames.size() > 6)
                names += L", \u2026";
            ui.text(names.c_str(), Ui::rect(r.left + 24, y, w - 48, 20), 12.5f, m_theme.text);
            y += 24.0f;
        }
        ui.text(L"The layout itself is not rendered or edited; the packets are the raw XML.", Ui::rect(r.left + 24, y, w - 48, 20), 12.0f, m_theme.textSecondary);
    }
    const D2D_RECT_F closeBtn = Ui::rect(r.right - 24 - 110 - 8, r.bottom - 52, 110, 34);
    const D2D_RECT_F extractBtn = Ui::rect(r.right - 24 - 110, r.bottom - 52, 110, 34);
    const bool go = ui.textButton("xffextract", L"Extract packet", extractBtn, 13.0f, true);
    if (ui.textButton("xffclose", L"Close", closeBtn, 13.0f, false))
        closeDialog();
    if (go) {
        DocumentTab* tab = activeTab();
        if (!m_xfaInfo.present || m_xfaInfo.packets.empty()
            || m_xfaPacketSel < 0 || m_xfaPacketSel >= static_cast<int>(m_xfaInfo.packets.size())) {
            toast(L"There is no XFA packet to extract.");
            return;
        }
        std::string bytes;
        if (!tab || !tab->document || !tab->document->xfaPacketData(m_xfaPacketSel, bytes)) {
            toast(L"That packet could not be read.");
            return;
        }
        const std::wstring suggest = util::fromUtf8(m_xfaInfo.packets[static_cast<size_t>(m_xfaPacketSel)].first) + L".xml";
        std::wstring dest;
        if (!pickSavePath(dest, L"Save XFA packet", L"*.xml", L"xml", suggest))
            return;
        if (writeAllBytes(dest, std::vector<uint8_t>(bytes.begin(), bytes.end())))
            toast(util::format(L"Saved %s.", util::fileNamePart(dest).c_str()));
        else
            toast(L"Could not write that file.");
    }
}

// Fix hairlines (build 49; pdfcraft's Print production dialog): strokes narrower
// than the threshold (zero-width always) become the chosen width, with a live
// count of what Fix will change. Type 3 glyphs and tiling patterns on request.
void Shell::drawHairlinesDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Fix hairlines", closed);
    if (closed) { closeDialog(); return; }
    DocumentTab* tab = activeTab();
    auto fieldRow = [&](const wchar_t* label, const char* id, std::wstring& value, float y, const wchar_t* hint) {
        ui.text(label, Ui::rect(r.left + 24, y, Ui::width(r) - 48, 20), 12.5f, m_theme.textSecondary);
        return ui.textField(id, Ui::rect(r.left + 24, y + 22, Ui::width(r) - 48, 32), value, hint);
    };
    if (!m_ui->isFocused("prompt"))
        m_ui->focus("prompt");
    fieldRow(L"Narrower than (points)", "prompt", m_dialog.field1, y0 + 2, L"0.216");
    fieldRow(L"Replacement width (points)", "hlwidth", m_dialog.field2, y0 + 68, L"0.72");
    float y = y0 + 138;
    m_hlType3 = prefSwitch(ui, m_theme, "hl-type3", r.left + 24, y, Ui::width(r) - 48, L"Type 3 glyphs",
                           L"Strokes inside Type 3 font glyphs.", m_hlType3);
    y += 54.0f;
    m_hlPatterns = prefSwitch(ui, m_theme, "hl-patterns", r.left + 24, y, Ui::width(r) - 48, L"Pattern strokes",
                              L"Strokes inside tiling patterns.", m_hlPatterns);
    y += 58.0f;
    const D2D_RECT_F countRect = Ui::rect(r.left + 24, y, Ui::width(r) - 48, 22);
    Document::HairlinesSpec spec;
    spec.type3 = m_hlType3;
    spec.patterns = m_hlPatterns;
    auto parsePt = [](const std::wstring& s, double& v) {
        const std::string narrow = util::toUtf8(s);
        if (narrow.empty())
            return false;
        char* end = nullptr;
        v = std::strtod(narrow.c_str(), &end);
        return end != narrow.c_str() && *end == '\0';
    };
    const bool valid = parsePt(m_dialog.field1, spec.narrowerThan) && parsePt(m_dialog.field2, spec.width)
                       && spec.narrowerThan >= 0.0 && spec.width > 0.0 && spec.narrowerThan <= 72.0 && spec.width <= 72.0;
    if (!valid) {
        ui.text(L"Enter a threshold of 0 or more and a width above 0 (at most 72 pt).", countRect, 12.5f, m_theme.textSecondary);
    } else if (tab && tab->document) {
        const std::string key = util::toUtf8(m_dialog.field1) + "|" + util::toUtf8(m_dialog.field2)
                                + (m_hlType3 ? "|t" : "") + (m_hlPatterns ? "|p" : "");
        if (key != m_hlCountKey) {
            m_hlCountKey = key;
            int pagesHit = 0;
            const int lines = tab->document->countHairlines(spec, {}, &pagesHit);
            m_hlCountText = lines < 0 ? L""
                : util::format(L"%d stroke%s on %d page%s.", lines, lines == 1 ? L"" : L"s", pagesHit, pagesHit == 1 ? L"" : L"s");
        }
        ui.text(m_hlCountText.c_str(), countRect, 12.5f, m_theme.textSecondary);
    }
    const D2D_RECT_F cancelBtn = Ui::rect(r.right - 24 - 110 - 8, r.bottom - 52, 110, 34);
    const D2D_RECT_F fixBtn = Ui::rect(r.right - 24 - 110, r.bottom - 52, 110, 34);
    const bool save = ui.textButton("hlfix", L"Fix hairlines", fixBtn, 13.0f, true);
    if (ui.textButton("hlcancel", L"Cancel", cancelBtn, 13.0f, false))
        closeDialog();
    if (save && tab && tab->document) {
        if (!valid) {
            toast(L"Check the hairline widths first.");
            return;
        }
        int fixed = 0;
        if (applyPageEdit(*tab, "Fix hairlines", Document::Right::Modify,
                          [&fixed, spec](Document& doc) { fixed = doc.fixHairlines(spec); }))
            toast(util::format(L"Fixed %d hairline%s.", fixed, fixed == 1 ? L"" : L"s"));
        closeDialog();
    }
}

// Convert colours (build 49; pdfcraft's Print production dialog): every page's
// colours become the target space through MuPDF's recolor pass (device formulas,
// no ICC profiles). Preserve-black is pdfcraft's own engine option; MuPDF's
// recolor pass has no such knob, so blacks convert with everything else.
void Shell::drawConvertColoursDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Convert colours", closed);
    if (closed) { closeDialog(); return; }
    DocumentTab* tab = activeTab();
    ui.text(L"Convert to", Ui::rect(r.left + 24, y0 + 2, Ui::width(r) - 48, 20), 12.5f, m_theme.textSecondary);
    const float bw = (Ui::width(r) - 48 - 16) / 3.0f;
    const char* ids[] = { "cvgray", "cvrgb", "cvcmyk" };
    const wchar_t* labels[] = { L"Gray", L"RGB", L"CMYK" };
    for (int i = 0; i < 3; ++i) {
        const D2D_RECT_F b = Ui::rect(r.left + 24 + i * (bw + 8), y0 + 26, bw, 34);
        if (ui.textButton(ids[i], labels[i], b, 13.0f, m_convTarget == i))
            m_convTarget = i;
    }
    ui.text(L"By the standard device formulas; ICC profiles are not applied.", Ui::rect(r.left + 24, y0 + 74, Ui::width(r) - 48, 20), 12.0f, m_theme.textSecondary);
    ui.text(L"Spot colours become process values of the target space.", Ui::rect(r.left + 24, y0 + 96, Ui::width(r) - 48, 20), 12.0f, m_theme.textSecondary);
    const D2D_RECT_F cancelBtn = Ui::rect(r.right - 24 - 110 - 8, r.bottom - 52, 110, 34);
    const D2D_RECT_F convBtn = Ui::rect(r.right - 24 - 110, r.bottom - 52, 110, 34);
    const bool go = ui.textButton("cvgo", L"Convert", convBtn, 13.0f, true);
    if (ui.textButton("cvcancel", L"Cancel", cancelBtn, 13.0f, false))
        closeDialog();
    if (go && tab && tab->document) {
        const int numComp = m_convTarget == 0 ? 1 : m_convTarget == 1 ? 3 : 4;
        const wchar_t* name = m_convTarget == 0 ? L"Gray" : m_convTarget == 1 ? L"RGB" : L"CMYK";
        int converted = 0;
        if (applyPageEdit(*tab, "Convert colours", Document::Right::Modify,
                          [&converted, numComp](Document& doc) { converted = doc.convertColours(numComp); }))
            toast(util::format(L"Converted %d page%s to %s.", converted, converted == 1 ? L"" : L"s", name));
        closeDialog();
    }
}

// A tag's type (/S) and title (/T): the Tags panel's edit (build 48; pdfcraft's
// draft). m_tagEditIndex is the row's index in structureTree()'s walk.
void Shell::drawTagEditDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Edit tag", closed);
    if (closed) { closeDialog(); return; }
    DocumentTab* tab = activeTab();
    ui.text(L"Type", Ui::rect(r.left + 24, y0 + 2, Ui::width(r) - 48, 20), 12.5f, m_theme.textSecondary);
    const D2D_RECT_F typeField = Ui::rect(r.left + 24, y0 + 24, Ui::width(r) - 48, 32);
    if (!m_ui->isFocused("prompt"))
        m_ui->focus("prompt");
    const bool enter = ui.textField("prompt", typeField, m_dialog.field1, L"e.g. P, H1, Figure");
    ui.text(L"Title", Ui::rect(r.left + 24, typeField.bottom + 14, Ui::width(r) - 48, 20), 12.5f, m_theme.textSecondary);
    const D2D_RECT_F titleField = Ui::rect(r.left + 24, typeField.bottom + 36, Ui::width(r) - 48, 32);
    const bool enter2 = ui.textField("tagtitle", titleField, m_dialog.field2, L"Optional");
    const D2D_RECT_F cancelBtn = Ui::rect(r.right - 24 - 110 - 8, r.bottom - 52, 110, 34);
    const D2D_RECT_F saveBtn = Ui::rect(r.right - 24 - 110, r.bottom - 52, 110, 34);
    const bool save = enter || enter2 || ui.textButton("tagsave", L"Save", saveBtn, 13.0f, true);
    if (ui.textButton("tagcancel", L"Cancel", cancelBtn, 13.0f, false))
        closeDialog();
    if (save && tab && tab->document) {
        const int idx = m_tagEditIndex;
        const std::string type = util::toUtf8(m_dialog.field1);
        const std::string title = util::toUtf8(m_dialog.field2);
        applyPageEdit(*tab, "Edit tag", Document::Right::Assemble, [idx, type, title](Document& doc) {
            doc.setTagType(idx, type);
            doc.setTagTitle(idx, title);
        });
        closeDialog();
        rebuildTabModel(*tab);
    }
}

// Add / rename a bookmark (engine addBookmark / renameBookmark). Add mode (m_bmPath empty) adds
// at the top level, going to the current page; rename mode retitles the bookmark at m_bmPath.
void Shell::drawBookmarkTitleDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const bool rename = !m_bmPath.empty();
    const float y0 = dialogHeader(ui, m_theme, r, rename ? L"Bookmark properties" : L"Add bookmark", closed);
    if (closed) { closeDialog(); return; }
    if (!rename)
        ui.text(util::format(L"New top-level bookmark, going to page %d:",
                activeTab() ? activeTab()->page + 1 : 1).c_str(),
                Ui::rect(r.left + 24, y0, Ui::width(r) - 48, 22), 12.5f, m_theme.textSecondary);
    const D2D_RECT_F field = Ui::rect(r.left + 24, y0 + (rename ? 4 : 28), Ui::width(r) - 48, 32);
    if (!m_ui->isFocused("prompt"))
        m_ui->focus("prompt");
    const bool enter = ui.textField("prompt", field, m_dialog.field1, L"Bookmark title");
    DocumentTab* tab = activeTab();
    bool propsOk = true;      // rename mode: validate the property fields before applying
    if (rename) {
        float y = field.bottom + 12.0f;
        // Move this bookmark among its siblings (engine moveBookmark within the same parent).
        const D2D_RECT_F upBtn = Ui::rect(r.left + 24, y, 110, 30);
        const D2D_RECT_F downBtn = Ui::rect(upBtn.right + 8, y, 110, 30);
        bool canUp = false, canDown = false;
        if (tab && tab->document && !m_bmPath.empty()) {
            const Document::OutlineTree tree = tab->document->outlineTree();
            const std::vector<Document::PortableOutline>* level = &tree.nodes;
            bool ok = true;
            for (size_t d = 0; d + 1 < m_bmPath.size(); ++d) {
                const int idx = m_bmPath[d];
                if (idx < 0 || idx >= static_cast<int>(level->size())) { ok = false; break; }
                level = &(*level)[static_cast<size_t>(idx)].children;
            }
            if (ok) {
                canUp = m_bmPath.back() > 0;
                canDown = m_bmPath.back() + 1 < static_cast<int>(level->size());
            }
        }
        const bool upHit = canUp && ui.clicked("bmup", upBtn);
        const bool downHit = canDown && ui.clicked("bmdown", downBtn);
        ui.fill(upBtn, m_theme.fieldBg, 6.0f);
        ui.stroke(upBtn, m_theme.border, 1.0f, 6.0f);
        ui.text(L"Move up", upBtn, 12.5f, canUp ? m_theme.text : m_theme.textTertiary, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        ui.fill(downBtn, m_theme.fieldBg, 6.0f);
        ui.stroke(downBtn, m_theme.border, 1.0f, 6.0f);
        ui.text(L"Move down", downBtn, 12.5f, canDown ? m_theme.text : m_theme.textTertiary, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        if ((upHit || downHit) && tab && tab->document) {
            const std::vector<int> path = m_bmPath;
            const std::vector<int> parent(path.begin(), path.end() - 1);
            const int ni = path.back() + (downHit ? 1 : -1);
            std::vector<int> moved;
            if (applyPageEdit(*tab, "Move bookmark", Document::Right::Assemble,
                              [&moved, path, parent, ni](Document& doc) { moved = doc.moveBookmark(path, parent, ni); }))
                m_bmPath = moved;
        }
        y += 42.0f;
        // Properties (build 44, engine setBookmarkPage/Open/Style/Color).
        ui.text(L"Destination page", Ui::rect(r.left + 24, y, 150, 30), 12.5f, m_theme.textSecondary);
        ui.textField("bmpage", Ui::rect(r.left + 180, y, 120, 30), m_bmPage, L"Page no.");
        ui.text(L"(1-based; blank = unchanged)", Ui::rect(r.left + 308, y, 180, 30), 11.5f, m_theme.textTertiary);
        y += 38.0f;
        m_bmBold = prefSwitch(ui, m_theme, "bmbold", r.left + 24, y, Ui::width(r) - 48, L"Bold",
                              L"Title shown in bold", m_bmBold);
        y += 52.0f;
        m_bmItalic = prefSwitch(ui, m_theme, "bmitalic", r.left + 24, y, Ui::width(r) - 48, L"Italic",
                                L"Title shown in italic", m_bmItalic);
        y += 52.0f;
        m_bmOpen = prefSwitch(ui, m_theme, "bmopen", r.left + 24, y, Ui::width(r) - 48, L"Expanded",
                              L"Children visible when opened", m_bmOpen);
        y += 52.0f;
        ui.text(L"Title colour", Ui::rect(r.left + 24, y, 150, 30), 12.5f, m_theme.textSecondary);
        ui.textField("bmcolor", Ui::rect(r.left + 180, y, 120, 30), m_bmColor, L"RRGGBB or blank");
        ui.text(L"(hex; blank = default)", Ui::rect(r.left + 308, y, 180, 30), 11.5f, m_theme.textTertiary);
        // Validate: destination page must be a number in range; colour must be 6 hex digits.
        if (!m_bmPage.empty()) {   // blank = leave the destination unchanged
            int pg = -1;
            try { pg = std::stoi(util::wideToUtf8(m_bmPage)); } catch (...) { pg = -1; }
            const int count = tab && tab->document ? tab->document->pageCount() : 0;
            if (pg < 1 || pg > count)
                propsOk = false;
        }
        if (!m_bmColor.empty()) {
            bool hex = m_bmColor.size() == 6;
            for (wchar_t c : m_bmColor)
                hex = hex && ((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F'));
            if (!hex)
                propsOk = false;
        }
        if (!propsOk)
            ui.text(L"Use a page number in range and a 6-digit hex colour (or leave the colour blank).",
                    Ui::rect(r.left + 24, y + 36, Ui::width(r) - 48, 22), 11.5f, m_theme.accent);
    }
    const int button = dialogButtons(ui, m_theme, r, rename ? L"Apply" : L"Add", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (enter || button == 1) {
        if (rename && !propsOk) {
            toast(L"Check the bookmark properties first.");
            return;
        }
        const std::string title = util::wideToUtf8(m_dialog.field1);
        if (tab && tab->document && !title.empty()) {
            if (rename) {
                const std::vector<int> path = m_bmPath;
                int page = -1;
                float rgb[3] = {0.0f, 0.0f, 0.0f};
                bool hasColor = false;
                if (!m_bmPage.empty()) {
                    try { page = std::stoi(util::wideToUtf8(m_bmPage)) - 1; } catch (...) { page = -1; }
                }
                if (m_bmColor.size() == 6) {
                    auto byte = [](const std::string& s, size_t at) {
                        auto val = [](char c) {
                            return (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : c - 'A' + 10;
                        };
                        return static_cast<float>(val(s[at]) * 16 + val(s[at + 1])) / 255.0f;
                    };
                    const std::string hex = util::wideToUtf8(m_bmColor);
                    rgb[0] = byte(hex, 0);
                    rgb[1] = byte(hex, 2);
                    rgb[2] = byte(hex, 4);
                    hasColor = true;
                }
                const bool bold = m_bmBold, italic = m_bmItalic, open = m_bmOpen;
                const std::vector<int> finalPath = path;
                const bool titleChanged = [&] {
                    const auto bms = tab->document->bookmarks();
                    for (const auto& b : bms)
                        if (b.path == path)
                            return b.title != title;
                    return false;
                }();
                if (!titleChanged) {
                    // Properties only: one undo entry, all the property setters.
                    applyPageEdit(*tab, "Bookmark properties", Document::Right::Assemble,
                                  [finalPath, page, hasColor, rgb, bold, italic, open](Document& doc) {
                                      if (page >= 0)
                                          doc.setBookmarkPage(finalPath, page);
                                      doc.setBookmarkOpen(finalPath, open);
                                      doc.setBookmarkStyle(finalPath, bold, italic);
                                      doc.setBookmarkColor(finalPath, hasColor, rgb);
                                  });
                } else {
                    // Title changed too: rename, then properties (two undo entries).
                    const std::vector<int> p2 = path;
                    applyPageEdit(*tab, "Rename bookmark", Document::Right::Assemble,
                                  [p2, title](Document& doc) { doc.renameBookmark(p2, title); });
                    applyPageEdit(*tab, "Bookmark properties", Document::Right::Assemble,
                                  [finalPath, page, hasColor, rgb, bold, italic, open](Document& doc) {
                                      if (page >= 0)
                                          doc.setBookmarkPage(finalPath, page);
                                      doc.setBookmarkOpen(finalPath, open);
                                      doc.setBookmarkStyle(finalPath, bold, italic);
                                      doc.setBookmarkColor(finalPath, hasColor, rgb);
                                  });
                }
            } else {
                const int page = tab->page;
                const int count = static_cast<int>(tab->document->bookmarks().size());
                applyPageEdit(*tab, "Add bookmark", Document::Right::Assemble,
                              [page, count, title](Document& doc) { doc.addBookmark({}, count, title, page); });
            }
            rebuildTabModel(*tab);
        }
        closeDialog();
    }
}

// The Page labels editor fields <- the currently selected row (build 44).
void Shell::loadLabelEditorFields()
{
    if (m_labelSel >= 0 && m_labelSel < static_cast<int>(m_labelRows.size())) {
        const PageLabelRow& row = m_labelRows[static_cast<size_t>(m_labelSel)];
        m_labelStart = std::to_wstring(row.start + 1);
        m_labelPrefix = row.prefix;
        m_labelFirst = std::to_wstring(row.first);
        m_labelStyle = std::clamp(row.style, 0, 5);
    } else {
        m_labelStart.clear();
        m_labelPrefix.clear();
        m_labelFirst = L"1";
        m_labelStyle = 0;
    }
}

// Pages menu > Page labels... (build 44): edit / add / remove the logical page-label ranges
// that Acrobat's "Numbering" shows (engine pageLabelRanges / setPageLabelRanges; print page
// ranges understand the labels). The list is a working copy until Apply.
void Shell::drawPageLabelsDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Page labels", closed);
    if (closed) { closeDialog(); return; }
    DocumentTab* tab = activeTab();
    const int pageCount = tab && tab->document ? tab->document->pageCount() : 0;
    float y = y0 + 8.0f;
    ui.text(util::format(L"Logical numbering for %d pages. Print ranges accept labels like \"iii-6\" "
                         L"as well as positions.", pageCount).c_str(),
            Ui::rect(r.left + 24, y, Ui::width(r) - 48, 36), 12.5f, m_theme.textSecondary);
    y += 44.0f;
    // Style cycle (Decimal / Roman / letters / none) for the selected row.
    static const wchar_t* const kLabelStyleNames[] = { L"1, 2, 3", L"I, II, III", L"i, ii, iii",
                                                       L"A, B, C", L"a, b, c", L"(none: prefix only)" };
    const int selStyle = m_labelStyle;   // editor state; committed by Add range
    ui.text(L"Style:", Ui::rect(r.left + 24, y, 60, 30), 12.5f, m_theme.textSecondary);
    for (int s = 0; s < 6; ++s) {
        const D2D_RECT_F chip = Ui::rect(r.left + 90 + static_cast<float>(s) * 68.0f, y, 62, 30);
        const bool on = s == selStyle;
        ui.fill(chip, on ? m_theme.accent : m_theme.fieldBg, 6.0f);
        ui.stroke(chip, m_theme.border, 1.0f, 6.0f);
        ui.text(kLabelStyleNames[s], chip, 11.5f, on ? Colour{1, 1, 1} : m_theme.text, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        if (ui.clicked(("lbstyle" + std::to_string(s)).c_str(), chip))
            m_labelStyle = s;
    }
    y += 38.0f;
    ui.text(L"Starts at page", Ui::rect(r.left + 24, y, 120, 30), 12.5f, m_theme.textSecondary);
    ui.textField("lbstart", Ui::rect(r.left + 150, y, 90, 30), m_labelStart, L"1");
    ui.text(L"Prefix", Ui::rect(r.left + 252, y, 60, 30), 12.5f, m_theme.textSecondary);
    ui.textField("lbprefix", Ui::rect(r.left + 318, y, 150, 30), m_labelPrefix, L"e.g. A-");
    y += 38.0f;
    ui.text(L"First number", Ui::rect(r.left + 24, y, 120, 30), 12.5f, m_theme.textSecondary);
    ui.textField("lbfirst", Ui::rect(r.left + 150, y, 90, 30), m_labelFirst, L"1");
    // Add / update / remove.
    const D2D_RECT_F addBtn = Ui::rect(r.left + 252, y, 120, 30);
    const D2D_RECT_F delBtn = Ui::rect(r.left + 380, y, 88, 30);
    ui.fill(addBtn, m_theme.fieldBg, 6.0f);
    ui.stroke(addBtn, m_theme.border, 1.0f, 6.0f);
    ui.text(L"Add range", addBtn, 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_CENTER);
    ui.fill(delBtn, m_theme.fieldBg, 6.0f);
    ui.stroke(delBtn, m_theme.border, 1.0f, 6.0f);
    ui.text(L"Remove", delBtn, 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_CENTER);
    const bool addHit = ui.clicked("lbadd", addBtn);
    const bool delHit = ui.clicked("lbdel", delBtn);
    auto parsePos = [](const std::wstring& s, bool allowEmpty, int fallback) {
        if (s.empty())
            return allowEmpty ? fallback : -999;
        int v = -1;
        try { v = std::stoi(util::wideToUtf8(s)); } catch (...) { v = -1; }
        return v;
    };
    if (addHit) {
        const int start1 = parsePos(m_labelStart, false, 0);
        const int first = parsePos(m_labelFirst, true, 1);
        if (start1 < 1 || start1 > pageCount || first < 0) {
            toast(L"Starts-at page out of range, or a bad first number.");
        } else {
            PageLabelRow row;
            row.start = start1 - 1;
            row.style = selStyle;
            row.prefix = m_labelPrefix;
            row.first = first;
            // Replace an existing row at the same start, else append; then sort by start.
            bool replaced = false;
            for (PageLabelRow& existing : m_labelRows) {
                if (existing.start == row.start) {
                    existing = row;
                    replaced = true;
                    break;
                }
            }
            if (!replaced)
                m_labelRows.push_back(row);
            std::sort(m_labelRows.begin(), m_labelRows.end(),
                      [](const PageLabelRow& a, const PageLabelRow& b) { return a.start < b.start; });
            for (size_t i = 0; i < m_labelRows.size(); ++i)
                if (m_labelRows[i].start == row.start)
                    m_labelSel = static_cast<int>(i);
            loadLabelEditorFields();
        }
    }
    if (delHit && m_labelSel >= 0 && m_labelSel < static_cast<int>(m_labelRows.size())) {
        m_labelRows.erase(m_labelRows.begin() + m_labelSel);
        m_labelSel = m_labelRows.empty() ? -1 : std::min(m_labelSel, static_cast<int>(m_labelRows.size()) - 1);
        if (m_labelSel < 0 && !m_labelRows.empty())
            m_labelSel = 0;
        loadLabelEditorFields();
    }
    y += 40.0f;
    // The ranges list (working copy). Row: "p. 1: 1, 2, 3 — prefix \"A-\" starts at 1".
    const D2D_RECT_F listBody = Ui::rect(r.left + 24, y, Ui::width(r) - 48, 150);
    ui.fill(listBody, m_theme.fieldBg, 6.0f);
    ui.stroke(listBody, m_theme.border, 1.0f, 6.0f);
    float contentH = 34.0f * static_cast<float>(m_labelRows.size());
    m_labelScroll = std::clamp(m_labelScroll, 0.0f, std::max(0.0f, contentH - Ui::height(listBody)));
    m_labelScroll -= ui.wheelOver(listBody);
    m_labelScroll = std::clamp(m_labelScroll, 0.0f, std::max(0.0f, contentH - Ui::height(listBody)));
    ui.pushClip(listBody);
    float ly = listBody.top - m_labelScroll;
    if (m_labelRows.empty())
        ui.text(L"No custom labels: pages are numbered 1, 2, 3 \u2026", Ui::rect(listBody.left + 12, ly + 8, Ui::width(listBody) - 24, 34),
                12.5f, m_theme.textTertiary);
    for (size_t i = 0; i < m_labelRows.size(); ++i) {
        const PageLabelRow& row = m_labelRows[i];
        const D2D_RECT_F rr = Ui::rect(listBody.left + 4, ly, Ui::width(listBody) - 8, 34);
        if (static_cast<int>(i) == m_labelSel)
            ui.fill(rr, m_theme.hover, 6.0f);
        std::wstring text = util::format(L"p. %d: %s", row.start + 1, kLabelStyleNames[row.style]).c_str();
        if (!row.prefix.empty())
            text += L" \u2014 prefix \u201c" + row.prefix + L"\u201d";
        if (row.first != 1)
            text += util::format(L" \u2014 first number %d", row.first).c_str();
        ui.text(text.c_str(), Ui::rect(rr.left + 10, rr.top, Ui::width(rr) - 20, 34), 12.5f, m_theme.text);
        if (ui.listRow(("lbrow" + std::to_string(i)).c_str(), rr, false)) {
            m_labelSel = static_cast<int>(i);
            loadLabelEditorFields();
        }
        ly += 34.0f;
    }
    ui.popClip();
    ui.endScroll(listBody, contentH, m_labelScroll);
    const int button = dialogButtons(ui, m_theme, r, L"Apply", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (button == 1) {
        if (tab && tab->document) {
            std::vector<Document::LabelRange> ranges;
            for (const PageLabelRow& row : m_labelRows)
                ranges.push_back({ row.start, static_cast<Document::LabelStyle>(row.style),
                                   util::wideToUtf8(row.prefix), static_cast<uint32_t>(row.first) });
            applyPageEdit(*tab, "Set page labels", Document::Right::Assemble,
                          [ranges](Document& doc) { doc.setPageLabelRanges(ranges); });
            rebuildTabModel(*tab);
        }
        closeDialog();
    }
}

// Comment note dialog: add a sticky note at a point, edit an existing comment's text, or reply
// (engine addAnnotation / setAnnotationContents / addAnnotationReply).
void Shell::openAnnotNoteDialog(int page, float vx, float vy)
{
    m_annotRef = Document::AnnotRef{};
    m_annotReply = false;
    m_annotPage = page;
    m_annotX = vx;
    m_annotY = vy;
    m_dialog.field1.clear();
    openDialog(DialogKind::AnnotNote);
}

void Shell::openAnnotNoteDialog(Document::AnnotRef ref, bool reply)
{
    m_annotRef = ref;
    m_annotReply = reply;
    m_dialog.field1.clear();
    if (!reply && ref.page >= 0) {
        if (DocumentTab* tab = activeTab(); tab && tab->document) {
            const auto ds = tab->document->annotationDetails();
            for (const auto& d : ds)
                if (d.ref.page == ref.page && d.ref.index == ref.index)
                    m_dialog.field1 = util::fromUtf8(d.contents);
        }
    }
    openDialog(DialogKind::AnnotNote);
}


// Comment note dialog: add a sticky note at a point, edit an existing comment's text, or reply
// (engine addAnnotation / setAnnotationContents / addAnnotationReply).


void Shell::drawAnnotNoteDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const wchar_t* title = m_annotReply ? L"Reply to comment" : (m_annotRef.page >= 0 ? L"Edit comment" : L"Add comment");
    const float y0 = dialogHeader(ui, m_theme, r, title, closed);
    if (closed) { closeDialog(); return; }
    const D2D_RECT_F field = Ui::rect(r.left + 24, y0 + 4, Ui::width(r) - 48, 60);
    if (!m_ui->isFocused("prompt"))
        m_ui->focus("prompt");
    const bool enter = ui.textField("prompt", field, m_dialog.field1, L"Comment text");
    const int button = dialogButtons(ui, m_theme, r, m_annotReply ? L"Reply" : (m_annotRef.page >= 0 ? L"Save" : L"Add"), L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (enter || button == 1) {
        DocumentTab* tab = activeTab();
        const std::string text = util::wideToUtf8(m_dialog.field1);
        if (tab && tab->document) {
            if (m_annotReply && m_annotRef.page >= 0) {
                const Document::AnnotRef parent = m_annotRef;
                applyPageEdit(*tab, "Reply to comment", Document::Right::Annotate,
                              [parent, text](Document& doc) { doc.addAnnotationReply(parent, text, {}); });
            } else if (m_annotRef.page >= 0) {
                const Document::AnnotRef ref = m_annotRef;
                applyPageEdit(*tab, "Edit comment", Document::Right::Annotate,
                              [ref, text](Document& doc) { doc.setAnnotationContents(ref, text); });
            } else if (m_annotPage >= 0) {
                const int page = m_annotPage;
                const float x = m_annotX, y = m_annotY;
                applyPageEdit(*tab, "Add comment", Document::Right::Annotate, [page, x, y, text](Document& doc) {
                    Document::AnnotSpec spec;
                    spec.kind = Document::AnnotKind::Text;
                    spec.x0 = x; spec.y0 = y; spec.x1 = x + 24.0f; spec.y1 = y + 24.0f;
                    spec.contents = text;
                    spec.name = "Comment";
                    doc.addAnnotation(page, spec);
                });
            }
            rebuildTabModel(*tab);
        }
        closeDialog();
    }
}

// ---- file pickers (attachments) ------------------------------------------------------------------

bool Shell::pickFileAny(std::wstring& out, const wchar_t* title)
{
    IFileOpenDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
        return false;
    DWORD flags = 0;
    dialog->GetOptions(&flags);
    dialog->SetOptions(flags | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST);
    COMDLG_FILTERSPEC spec[] = { { L"All files", L"*.*" } };
    dialog->SetFileTypes(1, spec);
    dialog->SetTitle(title);
    bool ok = false;
    if (SUCCEEDED(dialog->Show(m_hwnd))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item)) && item) {
            PWSTR name = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &name)) && name) {
                out = name;
                ok = true;
                CoTaskMemFree(name);
            }
            item->Release();
        }
    }
    dialog->Release();
    return ok;
}

bool Shell::pickSavePath(std::wstring& out, const wchar_t* title, const wchar_t* filter, const wchar_t* defExt,
                         const std::wstring& initialName)
{
    IFileSaveDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
        return false;
    DWORD flags = 0;
    dialog->GetOptions(&flags);
    dialog->SetOptions(flags | FOS_OVERWRITEPROMPT);
    COMDLG_FILTERSPEC spec[] = { { title, filter } };
    dialog->SetFileTypes(1, spec);
    dialog->SetTitle(title);
    if (defExt)
        dialog->SetDefaultExtension(defExt);
    if (!initialName.empty())
        dialog->SetFileName(initialName.c_str());
    bool ok = false;
    if (SUCCEEDED(dialog->Show(m_hwnd))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item)) && item) {
            PWSTR name = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &name)) && name) {
                out = name;
                ok = true;
                CoTaskMemFree(name);
            }
            item->Release();
        }
    }
    dialog->Release();
    return ok;
}

// Scan & OCR > Recognize in multiple files: a multi-select PDF picker (IFileOpenDialog with
// FOS_ALLOWMULTISELECT, results through IShellItemArray).
bool Shell::pickPdfFiles(std::vector<std::wstring>& out)
{
    out.clear();
    IFileOpenDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
        return false;
    DWORD flags = 0;
    dialog->GetOptions(&flags);
    dialog->SetOptions(flags | FOS_ALLOWMULTISELECT | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST);
    COMDLG_FILTERSPEC spec[] = { { L"PDF documents", L"*.pdf" } };
    dialog->SetFileTypes(1, spec);
    dialog->SetTitle(L"Recognize text in multiple files");
    bool ok = false;
    if (SUCCEEDED(dialog->Show(m_hwnd))) {
        IShellItemArray* items = nullptr;
        if (SUCCEEDED(dialog->GetResults(&items)) && items) {
            DWORD count = 0;
            if (SUCCEEDED(items->GetCount(&count))) {
                for (DWORD i = 0; i < count; ++i) {
                    IShellItem* item = nullptr;
                    if (FAILED(items->GetItemAt(i, &item)) || !item)
                        continue;
                    PWSTR name = nullptr;
                    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &name)) && name) {
                        out.push_back(name);
                        CoTaskMemFree(name);
                    }
                    item->Release();
                }
            }
            items->Release();
            ok = !out.empty();
        }
    }
    dialog->Release();
    return ok;
}

// The OCR dialog's Browse button: pick the tessdata folder itself (FOS_PICKFOLDERS).
bool Shell::pickFolder(std::wstring& out)
{
    IFileOpenDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
        return false;
    DWORD flags = 0;
    dialog->GetOptions(&flags);
    dialog->SetOptions(flags | FOS_PICKFOLDERS | FOS_PATHMUSTEXIST);
    dialog->SetTitle(L"Tessdata folder (contains eng.traineddata)");
    bool ok = false;
    if (SUCCEEDED(dialog->Show(m_hwnd))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item)) && item) {
            PWSTR name = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &name)) && name) {
                out = name;
                ok = true;
                CoTaskMemFree(name);
            }
            item->Release();
        }
    }
    dialog->Release();
    return ok;
}

// Where the Tesseract data for `language` lives: the folder chosen in the dialog, then
// tessdata\ next to PDFbin.exe (where fetch_tessdata.ps1 and the installer put it), then the
// exe folder itself, then $TESSDATA_PREFIX (itself, or its tessdata\ child). `folder` always
// receives the best candidate; the return says whether <language>.traineddata is really there.
bool Shell::findOcrDataDir(const std::wstring& language, std::wstring& folder) const
{
    const std::wstring file = (language.empty() ? std::wstring(L"eng") : language) + L".traineddata";
    auto has = [&file](const std::wstring& dir) {
        return !dir.empty() &&
               GetFileAttributesW(core::Settings::join(dir, file).c_str()) != INVALID_FILE_ATTRIBUTES;
    };
    if (!m_ocrDataDir.empty()) {
        folder = m_ocrDataDir;
        return has(folder);
    }
    const std::wstring exeDir = executableDirectory();
    const std::wstring bundled = exeDir.empty() ? std::wstring() : core::Settings::join(exeDir, L"tessdata");
    if (has(bundled)) {
        folder = bundled;
        return true;
    }
    if (has(exeDir)) {
        folder = exeDir;
        return true;
    }
    wchar_t prefix[MAX_PATH]{};
    const DWORD n = GetEnvironmentVariableW(L"TESSDATA_PREFIX", prefix, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        const std::wstring dir(prefix, n);
        const std::wstring nested = core::Settings::join(dir, L"tessdata");
        if (has(nested)) {
            folder = nested;
            return true;
        }
        if (has(dir)) {
            folder = dir;
            return true;
        }
    }
    folder = bundled;               // the expected place: the dialog's guidance points here
    return false;
}

// The OCR dialog's submit. Recognition is synchronous (the engine's MuPDF context is the
// shell's, shared with rendering), so the wait cursor covers it and the dialog closes first;
// the engine turns a missing tessdata into its own clear error.

// ---- build 33 dialogs --------------------------------------------------------------------------------

void Shell::drawOptimizeDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Advanced optimization", closed);
    if (closed) { closeDialog(); return; }
    const float x = r.left + 24, w = Ui::width(r) - 48;
    ui.text(L"Images are downsampled to this resolution (dpi) and recompressed; unused objects are removed.", Ui::rect(x, y0, w, 36), 12.5f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);
    float y = y0 + 42;
    ui.text(L"Image resolution (dpi)", Ui::rect(x, y, w, 18), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    if (!m_ui->isFocused("optdpi")) m_ui->focus("optdpi");
    ui.textField("optdpi", Ui::rect(x, y + 20, w, 30), m_optDpi, L"150");
    y += 58;
    m_optDownsample = prefSwitch(ui, m_theme, "optdown", x, y, w, L"Downsample images", L"Off keeps the resolution and only recompresses", m_optDownsample);
    const int button = dialogButtons(ui, m_theme, r, L"Optimize\u2026", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (button == 1) {
        int dpi = 150;
        swscanf_s(m_optDpi.c_str(), L"%d", &dpi);
        dpi = std::clamp(dpi, 36, 600);
        DocumentTab* tab = activeTab();
        closeDialog();
        if (tab && tab->document)
            saveOptimizedCopy(*tab, dpi, m_optDownsample);
    }
}

void Shell::drawProtectDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Password protection", closed);
    if (closed) { closeDialog(); return; }
    const float x = r.left + 24, w = Ui::width(r) - 48;
    float y = y0;
    auto field = [&](const char* id, const wchar_t* label, std::wstring& value, const wchar_t* hint) {
        ui.text(label, Ui::rect(x, y, w, 18), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        ui.textField(id, Ui::rect(x, y + 20, w, 30), value, hint);
        y += 56;
    };
    if (!m_ui->isFocused("prot1")) m_ui->focus("prot1");
    field("prot1", L"Open password (blank = opens freely)", m_dialog.field1, L"Document open password");
    field("prot2", L"Permissions password (blank = same as open)", m_dialog.field2, L"Permissions password");
    const PrefOption printing[] = { { L"None", nullptr }, { L"Low (150 dpi)", nullptr }, { L"High", nullptr } };
    m_protPrinting = prefSegmented(ui, m_theme, "protprint", x, y, w, L"Printing allowed", L"", printing, 3, m_protPrinting); y += 50;
    const PrefOption changes[] = { { L"None", nullptr }, { L"Pages", nullptr }, { L"Fill forms", nullptr }, { L"Fill & comment", nullptr }, { L"Any but extract", nullptr } };
    m_protChanges = prefSegmented(ui, m_theme, "protchg", x, y, w, L"Changes allowed", L"", changes, 5, m_protChanges); y += 50;
    const PrefOption alg[] = { { L"AES-256", nullptr }, { L"AES-128", nullptr }, { L"RC4-128", nullptr }, { L"RC4-40", nullptr } };
    m_protAlg = prefSegmented(ui, m_theme, "protalg", x, y, w, L"Compatibility", L"", alg, 4, m_protAlg); y += 50;
    m_protCopy = prefSwitch(ui, m_theme, "protcopy", x, y, w, L"Copying of content allowed", L"", m_protCopy); y += 50;
    m_protAccess = prefSwitch(ui, m_theme, "protacc", x, y, w, L"Text access for screen readers", L"", m_protAccess); y += 50;
    Document::ProtectionSettings settings;
    settings.openPassword = m_dialog.field1.empty() ? std::nullopt : std::optional<std::string>(util::wideToUtf8(m_dialog.field1));
    settings.permissionsPassword = m_dialog.field2.empty() ? std::nullopt : std::optional<std::string>(util::wideToUtf8(m_dialog.field2));
    settings.printing = static_cast<Document::ProtectionSettings::Printing>(m_protPrinting);
    settings.changes = static_cast<Document::ProtectionSettings::Changes>(m_protChanges);
    settings.copy = m_protCopy;
    settings.accessibility = m_protAccess;
    settings.algorithm = m_protAlg == 0 ? Document::SaveOptions::Encryption::Aes_256
                       : m_protAlg == 1 ? Document::SaveOptions::Encryption::Aes_128
                       : m_protAlg == 2 ? Document::SaveOptions::Encryption::Rc4_128
                                        : Document::SaveOptions::Encryption::Rc4_40;
    const auto problem = Document::ProtectionSettings::problem(settings);
    ui.text(util::format(L"Permission bits (/P): %d", settings.permissionBits()).c_str(), Ui::rect(x, y, w, 20), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    if (problem)
        ui.text(util::fromUtf8(*problem).c_str(), Ui::rect(x, y + 20, w, 20), 12.0f, rgb(0xC42B1C), false, DWRITE_TEXT_ALIGNMENT_LEADING);
    const int button = dialogButtons(ui, m_theme, r, L"Protect", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (button == 1) {
        if (problem) { toast(util::fromUtf8(*problem)); return; }
        DocumentTab* tab = activeTab();
        if (tab && tab->document) {
            try {
                tab->document->protect(settings);
                syncModified(*tab);
                markRecoveryPending(*tab);
                toast(L"Protection set. It applies the next time the document is saved.");
            } catch (const std::exception& e) {
                toast(util::fromUtf8(e.what()));
                return;
            }
        }
        closeDialog();
    }
}

void Shell::drawUnlockOwnerDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Unlock owner password", closed);
    if (closed) { closeDialog(); return; }
    ui.text(L"Enter the permissions (owner) password to lift this document's restrictions for this session:", Ui::rect(r.left + 24, y0, Ui::width(r) - 48, 36), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);
    if (!m_ui->isFocused("unlockpw")) m_ui->focus("unlockpw");
    const bool enter = ui.textField("unlockpw", Ui::rect(r.left + 24, y0 + 42, Ui::width(r) - 48, 32), m_dialog.field1, L"Owner password");
    const int button = dialogButtons(ui, m_theme, r, L"Unlock", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (enter || button == 1) {
        DocumentTab* tab = activeTab();
        if (tab && tab->document) {
            try {
                tab->document->unlockOwner(util::wideToUtf8(m_dialog.field1));
                toast(L"Owner restrictions lifted for this session.");
                closeDialog();
            } catch (const std::exception& e) {
                toast(util::fromUtf8(e.what()));
            }
        } else
            closeDialog();
    }
}

void Shell::drawRecentFilesDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Open recent", closed);
    if (closed) { closeDialog(); return; }
    float y = y0 + 4;
    if (m_recentFiles.empty())
        ui.text(L"No recent files yet. Files you open will be listed here.", Ui::rect(r.left + 24, y, Ui::width(r) - 48, 22), 12.5f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    for (size_t i = 0; i < m_recentFiles.size(); ++i) {
        const std::wstring& path = m_recentFiles[i];
        const D2D_RECT_F row = Ui::rect(r.left + 16, y, Ui::width(r) - 32, 40);
        if (ui.listRow(("recentfile:" + std::to_string(i)).c_str(), row, false)) {
            closeDialog();
            openPath(path);
            return;
        }
        ui.icon("file-text", Ui::rect(row.left + 8, row.top, 18, 40), rgb(0xE03E3E), 18.0f);
        ui.text(util::fileNamePart(path).c_str(), Ui::rect(row.left + 36, row.top + 1, Ui::width(row) - 48, 20), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        ui.text(path.c_str(), Ui::rect(row.left + 36, row.top + 21, Ui::width(row) - 48, 18), 11.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        y += 44;
    }
    if (dialogButtons(ui, m_theme, r, L"Close", nullptr) == 1)
        closeDialog();
}

void Shell::drawExtractPagesDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Extract pages", closed);
    if (closed) { closeDialog(); return; }
    ui.text(L"Pages to extract (for example 1-3, 5, 8). The extracted pages open in a new tab.", Ui::rect(r.left + 24, y0, Ui::width(r) - 48, 36), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);
    if (!m_ui->isFocused("extpages")) m_ui->focus("extpages");
    const bool enter = ui.textField("extpages", Ui::rect(r.left + 24, y0 + 42, Ui::width(r) - 48, 32), m_dialog.field1, L"1-3, 5");
    const int button = dialogButtons(ui, m_theme, r, L"Extract", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (enter || button == 1) {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document) { closeDialog(); return; }
        const std::vector<int> pages = parsePageList(m_dialog.field1, tab->document->pageCount());
        if (pages.empty()) { toast(L"Enter at least one page number."); return; }
        const std::wstring title = tab->title + L" (extract)";
        try {
            auto doc = tab->document->extractPages(pages);
            closeDialog();
            openDocumentTab(std::move(doc), title, L"", 0);
        } catch (const std::exception& e) {
            toast(util::fromUtf8(e.what()));
        }
    }
}

void Shell::drawSplitPagesDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Split document", closed);
    if (closed) { closeDialog(); return; }
    const float x = r.left + 24, w = Ui::width(r) - 48;
    float y = y0;
    const PrefOption modes[] = { { L"Every N pages", nullptr }, { L"Before pages", nullptr } };
    m_splitMode = prefSegmented(ui, m_theme, "splitmode", x, y, w, L"Split by", L"", modes, 2, m_splitMode); y += 52;
    auto field = [&](const char* id, const wchar_t* label, std::wstring& value, const wchar_t* hint) {
        ui.text(label, Ui::rect(x, y, w, 18), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        ui.textField(id, Ui::rect(x, y + 20, w, 30), value, hint);
        y += 56;
    };
    if (!m_ui->isFocused("splitn")) m_ui->focus("splitn");
    field("splitn", L"Pages in each part (every N pages)", m_dialog.field1, L"1");
    field("splitbefore", L"New part starts before these pages (1-3, 5)", m_dialog.field2, L"");
    const int button = dialogButtons(ui, m_theme, r, L"Split\u2026", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (button == 1) {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document) { closeDialog(); return; }
        Document::SplitBy by;
        if (m_splitMode == 0) {
            by.kind = Document::SplitKind::PageCount;
            int n = 1;
            swscanf_s(m_dialog.field1.c_str(), L"%d", &n);
            by.count = std::max(1, n);
        } else {
            by.kind = Document::SplitKind::Before;
            by.before = parsePageList(m_dialog.field2, tab->document->pageCount());
            if (by.before.empty()) { toast(L"Enter at least one page to split before."); return; }
        }
        std::vector<std::unique_ptr<Document>> parts;
        try {
            parts = tab->document->split(by);
        } catch (const std::exception& e) {
            toast(util::fromUtf8(e.what()));
            return;
        }
        if (parts.empty()) { toast(L"Nothing to split."); return; }
        std::wstring folder;
        if (!pickFolder(folder)) return;
        std::wstring base = util::fileNamePart(tab->path.empty() ? tab->title : tab->path);
        if (base.size() > 4 && util::wideToUtf8(base.substr(base.size() - 4)) == ".pdf")
            base.resize(base.size() - 4);
        const std::wstring sep = (!folder.empty() && (folder.back() == L'\\' || folder.back() == L'/')) ? L"" : L"\\";
        int written = 0;
        for (size_t i = 0; i < parts.size(); ++i) {
            const std::wstring name = util::format(L"%s (part %d).pdf", base.c_str(), static_cast<int>(i + 1));
            if (writeAllBytes(folder + sep + name, parts[i]->saveBytes()))
                ++written;
        }
        closeDialog();
        toast(util::format(L"Wrote %d part file%s to %s.", written, written == 1 ? L"" : L"s", folder.c_str()));
    }
}

void Shell::drawPagesMoveDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Move pages", closed);
    if (closed) { closeDialog(); return; }
    const float x = r.left + 24, w = Ui::width(r) - 48;
    float y = y0;
    auto field = [&](const char* id, const wchar_t* label, std::wstring& value, const wchar_t* hint) {
        ui.text(label, Ui::rect(x, y, w, 18), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        ui.textField(id, Ui::rect(x, y + 20, w, 30), value, hint);
        y += 56;
    };
    if (!m_ui->isFocused("movepages")) m_ui->focus("movepages");
    field("movepages", L"Pages to move (for example 2, 4)", m_dialog.field1, L"");
    field("movedest", L"First moved page becomes page", m_dialog.field2, L"1");
    const int button = dialogButtons(ui, m_theme, r, L"Move", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (button == 1) {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document) { closeDialog(); return; }
        const int count = tab->document->pageCount();
        const std::vector<int> pages = parsePageList(m_dialog.field1, count);
        if (pages.empty()) { toast(L"Enter at least one page number."); return; }
        int dest = 1;
        swscanf_s(m_dialog.field2.c_str(), L"%d", &dest);
        dest = std::clamp(dest, 1, count) - 1;
        if (applyPageEdit(*tab, "Move pages", Document::Right::Assemble,
                          [pages, dest](Document& doc) { doc.movePages(pages, dest); }))
            toast(L"Pages moved.");
        closeDialog();
    }
}

void Shell::drawRotatePagesDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Rotate page", closed);
    if (closed) { closeDialog(); return; }
    const float x = r.left + 24, w = Ui::width(r) - 48;
    ui.text(L"Rotate the current page:", Ui::rect(x, y0, w, 22), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    const PrefOption degs[] = { { L"90\u00B0 clockwise", nullptr }, { L"180\u00B0", nullptr }, { L"90\u00B0 counterclockwise", nullptr } };
    m_rotateChoice = prefSegmented(ui, m_theme, "rotdeg", x, y0 + 28, w, L"", L"", degs, 3, m_rotateChoice);
    const int button = dialogButtons(ui, m_theme, r, L"Rotate", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (button == 1) {
        DocumentTab* tab = activeTab();
        if (tab && tab->document) {
            const int page = tab->page;
            const int degrees = m_rotateChoice == 0 ? 90 : m_rotateChoice == 1 ? 180 : 270;
            applyPageEdit(*tab, "Rotate page", Document::Right::Assemble,
                          [page, degrees](Document& doc) { doc.rotatePages({ page }, degrees); });
        }
        closeDialog();
    }
}

void Shell::drawPageBoxesDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Page boxes", closed);
    if (closed) { closeDialog(); return; }
    const float x = r.left + 24, w = Ui::width(r) - 48;
    float y = y0;
    if (DocumentTab* tab = activeTab(); tab && tab->document && tab->page >= 0 && tab->page < tab->document->pageCount()) {
        const auto boxes = tab->document->pageBoxes();
        if (tab->page < static_cast<int>(boxes.size())) {
            const auto& b = boxes[static_cast<size_t>(tab->page)];
            auto wh = [](const std::array<double, 4>& a) { return util::format(L"%.0f\u00D7%.0f", a[2] - a[0], a[3] - a[1]); };
            ui.text(util::format(L"Current page: Media %s \u00B7 Crop %s \u00B7 Bleed %s \u00B7 Trim %s \u00B7 Art %s (pt)",
                                 wh(b.media).c_str(), wh(b.crop).c_str(), wh(b.bleed).c_str(), wh(b.trim).c_str(), wh(b.art).c_str()).c_str(),
                    Ui::rect(x, y, w, 22), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
            const auto defined = tab->document->pageBoxesDefined();
            if (tab->page < static_cast<int>(defined.size())) {
                const auto& d = defined[static_cast<size_t>(tab->page)];
                auto tag = [](bool on, const wchar_t* name) {
                    return std::wstring(name) + (on ? L"" : L" (inherited)");
                };
                ui.text(util::format(L"Defined here: %s \u00B7 %s \u00B7 %s \u00B7 %s \u00B7 %s",
                                     tag(d.media, L"Media").c_str(), tag(d.crop, L"Crop").c_str(),
                                     tag(d.bleed, L"Bleed").c_str(), tag(d.trim, L"Trim").c_str(),
                                     tag(d.art, L"Art").c_str()).c_str(),
                        Ui::rect(x, y + 24, w, 22), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
            }
        }
    }
    y += 52;
    const PrefOption which[] = { { L"Media", nullptr }, { L"Crop", nullptr }, { L"Bleed", nullptr }, { L"Trim", nullptr }, { L"Art", nullptr } };
    m_boxWhich = prefSegmented(ui, m_theme, "boxwhich", x, y, w, L"Box", L"", which, 5, m_boxWhich); y += 52;
    const PrefOption modes[] = { { L"Remove", nullptr }, { L"Set rectangle", nullptr }, { L"Set margins", nullptr } };
    m_boxMode = prefSegmented(ui, m_theme, "boxmode", x, y, w, L"Change", L"", modes, 3, m_boxMode); y += 52;
    const wchar_t* rectLabels[] = { L"X0 (pt)", L"Y0 (pt)", L"X1 (pt)", L"Y1 (pt)" };
    const wchar_t* marginLabels[] = { L"Left (pt)", L"Bottom (pt)", L"Right (pt)", L"Top (pt)" };
    const wchar_t* const* labels = m_boxMode == 2 ? marginLabels : rectLabels;
    const float half = (w - 12) * 0.5f;
    for (int i = 0; i < 4; ++i) {
        const float fx = x + (i % 2) * (half + 12), fy = y + (i / 2) * 54;
        ui.text(labels[i], Ui::rect(fx, fy, half, 18), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        ui.textField(("boxv" + std::to_string(i)).c_str(), Ui::rect(fx, fy + 20, half, 30), m_boxV[i], L"0");
    }
    y += 112;
    m_boxAllPages = prefSwitch(ui, m_theme, "boxall", x, y, w, L"Apply to all pages", L"Off applies to the current page only", m_boxAllPages);
    const int button = dialogButtons(ui, m_theme, r, L"Apply", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (button == 1) {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document) { closeDialog(); return; }
        double v[4] = { 0, 0, 0, 0 };
        for (int i = 0; i < 4; ++i)
            swscanf_s(m_boxV[i].c_str(), L"%lf", &v[i]);
        const Document::PageBox whichBox = static_cast<Document::PageBox>(m_boxWhich);
        const Document::BoxSpec spec = m_boxMode == 0 ? Document::BoxSpec::remove()
                                   : m_boxMode == 1 ? Document::BoxSpec::rect(v[0], v[1], v[2], v[3])
                                                    : Document::BoxSpec::margins(v[0], v[1], v[2], v[3]);
        std::vector<int> pages;
        if (m_boxAllPages) {
            for (int p = 0; p < tab->document->pageCount(); ++p)
                pages.push_back(p);
        } else
            pages.push_back(tab->page);
        if (applyPageEdit(*tab, "Set page box", Document::Right::Modify,
                          [pages, whichBox, spec](Document& doc) { doc.setPageBox(pages, whichBox, spec); }))
            toast(L"Page box updated.");
        closeDialog();
    }
}

void Shell::drawPagePropertiesDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Page properties", closed);
    if (closed) { closeDialog(); return; }
    const float x = r.left + 24, w = Ui::width(r) - 48;
    float y = y0;
    if (DocumentTab* tab = activeTab(); tab && tab->document && tab->page >= 0 && tab->page < tab->document->pageCount()) {
        const auto b = tab->document->pageBounds(tab->page);
        const std::string label = tab->document->pageLabel(tab->page);
        ui.text(util::format(L"Page %d \u00B7 %.0f\u00D7%.0f pt \u00B7 rotation %d\u00B0 \u00B7 label %s",
                             tab->page + 1, static_cast<double>(b.width()), static_cast<double>(b.height()),
                             tab->document->pageRotation(tab->page),
                             label.empty() ? L"(none)" : util::fromUtf8(label).c_str()).c_str(),
                Ui::rect(x, y, w, 22), 12.5f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    }
    y += 28;
    const PrefOption rots[] = { { L"0\u00B0", nullptr }, { L"90\u00B0", nullptr }, { L"180\u00B0", nullptr }, { L"270\u00B0", nullptr } };
    m_ppRotation = prefSegmented(ui, m_theme, "pprot", x, y, w, L"Rotation", L"", rots, 4, m_ppRotation); y += 52;
    auto field = [&](const char* id, const wchar_t* label, std::wstring& value, const wchar_t* hint) {
        ui.text(label, Ui::rect(x, y, w, 18), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        ui.textField(id, Ui::rect(x, y + 20, w, 30), value, hint);
        y += 56;
    };
    if (!m_ui->isFocused("ppstyle")) m_ui->focus("ppstyle");
    field("ppstyle", L"Transition style (blank = none)", m_ppStyle, L"Split, Dissolve, Fade\u2026");
    field("ppdur", L"Transition duration (seconds)", m_ppDuration, L"1");
    const float half = (w - 12) * 0.5f;
    m_ppHorizontal = prefSwitch(ui, m_theme, "pphoriz", x, y, half, L"Horizontal", L"", m_ppHorizontal);
    m_ppInward = prefSwitch(ui, m_theme, "ppinward", x + half + 12, y, half, L"Inward", L"", m_ppInward);
    const int button = dialogButtons(ui, m_theme, r, L"Apply", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (button == 1) {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document) { closeDialog(); return; }
        const int page = tab->page;
        const int wanted = m_ppRotation * 90;
        const int current = tab->document->pageRotation(page);
        const int delta = ((wanted - current) % 360 + 360) % 360;
        Document::Transition tr;
        tr.style = util::wideToUtf8(m_ppStyle);
        float dur = 1.0f;
        swscanf_s(m_ppDuration.c_str(), L"%f", &dur);
        tr.duration = std::max(0.0f, dur);
        tr.horizontal = m_ppHorizontal;
        tr.inward = m_ppInward;
        Document::PageTransition spec;
        spec.transition = tr;
        if (applyPageEdit(*tab, "Page properties", Document::Right::Modify,
                          [page, delta, spec](Document& doc) {
                              if (delta != 0)
                                  doc.rotatePages({ page }, delta);
                              doc.setTransition({ page }, spec);
                          }))
            toast(L"Page properties updated.");
        closeDialog();
    }
}

void Shell::drawFieldAddDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Add form field", closed);
    if (closed) { closeDialog(); return; }
    const wchar_t* kindName = L"Text field";
    switch (m_pendingFieldKind) {
    case Document::FieldKind::CheckBox: kindName = L"Check box"; break;
    case Document::FieldKind::Radio: kindName = L"Radio button"; break;
    case Document::FieldKind::Combo: kindName = L"Drop-down list"; break;
    case Document::FieldKind::ListBox: kindName = L"List box"; break;
    case Document::FieldKind::PushButton: kindName = L"Button"; break;
    case Document::FieldKind::Image: kindName = L"Image field"; break;
    case Document::FieldKind::Date: kindName = L"Date field"; break;
    case Document::FieldKind::Signature: kindName = L"Signature field"; break;
    default: break;
    }
    const float x = r.left + 24, w = Ui::width(r) - 48;
    float y = y0;
    ui.text(util::format(L"Placing a %s. After OK, drag a rectangle on the page.", kindName).c_str(), Ui::rect(x, y, w, 22), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    y += 28;
    auto field = [&](const char* id, const wchar_t* label, std::wstring& value, const wchar_t* hint) {
        ui.text(label, Ui::rect(x, y, w, 18), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        ui.textField(id, Ui::rect(x, y + 20, w, 30), value, hint);
        y += 56;
    };
    if (!m_ui->isFocused("fldname")) m_ui->focus("fldname");
    field("fldname", L"Field name (blank = generated)", m_pendingFieldName, L"");
    field("fldopts", L"Options, comma separated (choice fields)", m_pendingFieldOptions, L"Yes, No");
    const int button = dialogButtons(ui, m_theme, r, L"Place field", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (button == 1) {
        closeDialog();
        m_tool = Tool::AddField;
        toast(L"Drag a rectangle on the page to place the field.");
    }
}

void Shell::drawFieldPropsDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Field properties", closed);
    if (closed) { closeDialog(); return; }
    const float x = r.left + 24, w = Ui::width(r) - 48;
    float y = y0;
    auto field = [&](const char* id, const wchar_t* label, std::wstring& value, const wchar_t* hint) {
        ui.text(label, Ui::rect(x, y, w, 18), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        ui.textField(id, Ui::rect(x, y + 20, w, 30), value, hint);
        y += 54;
    };
    if (!m_ui->isFocused("fpname")) m_ui->focus("fpname");
    field("fpname", L"Field name", m_dialog.field1, L"");
    field("fpnew", L"Rename to (blank = keep)", m_fpNewName, L"");
    field("fplabel", L"Label (tooltip)", m_fpLabel, L"");
    field("fpvalue", L"Value", m_fpValue, L"");
    const float half = (w - 12) * 0.5f;
    m_fpReadOnly = prefSwitch(ui, m_theme, "fpro", x, y, half, L"Read-only", L"", m_fpReadOnly);
    m_fpRequired = prefSwitch(ui, m_theme, "fpreq", x + half + 12, y, half, L"Required", L"", m_fpRequired);
    y += 54;
    if (ui.textButton("fpreset", L"Reset field to its default", Ui::rect(x, y, 210, 30), 12.0f, true)) {
        if (DocumentTab* tab = activeTab(); tab && tab->document && !m_dialog.field1.empty()) {
            const std::string name = util::wideToUtf8(m_dialog.field1);
            if (applyPageEdit(*tab, "Reset field", Document::Right::Modify,
                              [name](Document& doc) { doc.resetField(name); }))
                toast(L"Field reset to its default value.");
        }
    }
    const int button = dialogButtons(ui, m_theme, r, L"Apply", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (button == 1) {
        if (m_dialog.field1.empty()) { toast(L"Enter the field name."); return; }
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document) { closeDialog(); return; }
        std::string name = util::wideToUtf8(m_dialog.field1);
        const std::string newName = util::wideToUtf8(m_fpNewName);
        const std::string label = util::wideToUtf8(m_fpLabel);
        const std::string value = util::wideToUtf8(m_fpValue);
        const bool ro = m_fpReadOnly, req = m_fpRequired;
        const bool ok = applyPageEdit(*tab, "Field properties", Document::Right::Modify,
                                      [&name, newName, label, value, ro, req](Document& doc) {
                                          if (!newName.empty() && newName != name) {
                                              doc.renameField(name, newName);
                                              name = newName;
                                          }
                                          doc.setFieldLabel(name, label);
                                          doc.setFieldValue(name, value);
                                          doc.setFieldReadOnly(name, ro);
                                          doc.setFieldRequired(name, req);
                                      });
        if (ok) {
            m_selectedField = util::fromUtf8(name);
            toast(L"Field updated.");
        }
        closeDialog();
    }
}

void Shell::drawCalcOrderDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Calculation order", closed);
    if (closed) { closeDialog(); return; }
    ui.text(L"Field names in calculation order, comma separated. Blank clears the order.", Ui::rect(r.left + 24, y0, Ui::width(r) - 48, 36), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);
    if (!m_ui->isFocused("calcorder")) m_ui->focus("calcorder");
    const bool enter = ui.textField("calcorder", Ui::rect(r.left + 24, y0 + 42, Ui::width(r) - 48, 32), m_calcOrderText, L"field1, field2");
    const int button = dialogButtons(ui, m_theme, r, L"Apply", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (enter || button == 1) {
        DocumentTab* tab = activeTab();
        if (tab && tab->document) {
            const std::vector<std::string> names = splitCommaList(m_calcOrderText);
            if (applyPageEdit(*tab, "Calculation order", Document::Right::Modify,
                              [names](Document& doc) { doc.setCalculationOrder(names); }))
                toast(L"Calculation order updated.");
        }
        closeDialog();
    }
}

void Shell::drawFormDataDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Export form data", closed);
    if (closed) { closeDialog(); return; }
    const float x = r.left + 24, w = Ui::width(r) - 48;
    ui.text(L"Export the form field values in this format:", Ui::rect(x, y0, w, 22), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    const PrefOption fmts[] = { { L"XFDF", nullptr }, { L"FDF", nullptr }, { L"XML", nullptr }, { L"CSV", nullptr }, { L"TSV", nullptr } };
    m_formFmt = prefSegmented(ui, m_theme, "formfmt", x, y0 + 28, w, L"", L"", fmts, 5, m_formFmt);
    const int button = dialogButtons(ui, m_theme, r, L"Export\u2026", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (button == 1) {
        static const char* const formats[] = { "xfdf", "fdf", "xml", "csv", "tsv" };
        static const wchar_t* const exts[] = { L"xfdf", L"fdf", L"xml", L"csv", L"tsv" };
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document) { closeDialog(); return; }
        try {
            const std::string data = tab->document->exportFormData(formats[m_formFmt]);
            closeDialog();
            const std::wstring filter = std::wstring(L"*.") + exts[m_formFmt];
            saveExport(std::vector<uint8_t>(data.begin(), data.end()), L"Export form data", filter.c_str(), exts[m_formFmt]);
        } catch (const std::exception& e) {
            toast(util::fromUtf8(e.what()));
        }
    }
}

void Shell::drawReportDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, m_reportTitle.c_str(), closed);
    if (closed) { closeDialog(); return; }
    const D2D_RECT_F body = Ui::rect(r.left + 24, y0 + 4, Ui::width(r) - 48, r.bottom - y0 - 68);
    const float contentH = static_cast<float>(m_reportLines.size()) * 22.0f;
    m_reportScroll = std::clamp(m_reportScroll, 0.0f, std::max(0.0f, contentH - Ui::height(body)));
    m_reportScroll -= ui.wheelOver(body);
    m_reportScroll = std::clamp(m_reportScroll, 0.0f, std::max(0.0f, contentH - Ui::height(body)));
    ui.pushClip(body);
    float y = body.top - m_reportScroll;
    for (const std::wstring& line : m_reportLines) {
        ui.text(line.c_str(), Ui::rect(body.left, y, Ui::width(body) - 14, 22), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        y += 22.0f;
    }
    if (m_reportLines.empty())
        ui.text(L"Nothing to report.", Ui::rect(body.left, y, Ui::width(body), 22), 12.5f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    ui.popClip();
    ui.endScroll(body, contentH, m_reportScroll);
    if (dialogButtons(ui, m_theme, r, L"Close", nullptr) == 1)
        closeDialog();
}


void Shell::drawSignDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, m_signCertify ? L"Certify document" : L"Digitally sign", closed);
    if (closed) { closeDialog(); return; }
    const float x = r.left + 24, w = Ui::width(r) - 48;
    float y = y0;
    auto field = [&](const char* id, const wchar_t* label, std::wstring& value, const wchar_t* hint) {
        ui.text(label, Ui::rect(x, y, w, 18), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        ui.textField(id, Ui::rect(x, y + 20, w, 30), value, hint);
        y += 56;
    };
    if (!m_ui->isFocused("signfield")) m_ui->focus("signfield");
    field("signfield", L"Signature field", m_signFieldName, L"");
    ui.text(L"Certificate (.pfx)", Ui::rect(x, y, w, 18), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    ui.textField("signpfx", Ui::rect(x, y + 20, w - 98, 30), m_signPfx, L"certificate.pfx");
    if (ui.textButton("signbrowse", L"Browse\u2026", Ui::rect(r.right - 24 - 90, y + 20, 90, 30), 12.0f, true)) {
        std::wstring path;
        if (pickFileAny(path, L"Certificate (.pfx)"))
            m_signPfx = path;
    }
    y += 56;
    field("signpw", L"Certificate password", m_dialog.field2, L"");
    field("signreason", L"Reason (optional)", m_signReason, L"");
    field("signloc", L"Location (optional)", m_signLocation, L"");
    const int button = dialogButtons(ui, m_theme, r, m_signCertify ? L"Certify" : L"Sign", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (button == 1) {
        if (m_signFieldName.empty() || m_signPfx.empty()) { toast(L"Enter the signature field and choose a certificate."); return; }
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document) { closeDialog(); return; }
        try {
            tab->document->signField(util::wideToUtf8(m_signFieldName), util::wideToUtf8(m_signPfx),
                                     util::wideToUtf8(m_dialog.field2), util::wideToUtf8(m_signReason),
                                     util::wideToUtf8(m_signLocation));
            rebuildTabModel(*tab);
            toast(L"Document signed.");
            closeDialog();
        } catch (const std::exception& e) {
            toast(util::fromUtf8(e.what()));
        }
    }
}

void Shell::drawSignStampDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Change signature / initials", closed);
    if (closed) { closeDialog(); return; }
    const float x = r.left + 24, w = Ui::width(r) - 48;
    float y = y0;
    auto field = [&](const char* id, const wchar_t* label, std::wstring& value) {
        ui.text(label, Ui::rect(x, y, w, 18), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        ui.textField(id, Ui::rect(x, y + 20, w, 30), value, L"");
        y += 56;
    };
    if (!m_ui->isFocused("signtext")) m_ui->focus("signtext");
    field("signtext", L"Signature text", m_signText);
    field("inittext", L"Initials text", m_initialsText);
    ui.text(L"Placed with Sign > Fill & Sign > Signature / Initials.", Ui::rect(x, y, w, 20), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    const int button = dialogButtons(ui, m_theme, r, L"Save", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (button == 1) {
        closeDialog();
        toast(L"Signature appearance updated.");
    }
}

void Shell::drawSignClearDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Clear a signature", closed);
    if (closed) { closeDialog(); return; }
    ui.text(L"Signature field to clear:", Ui::rect(r.left + 24, y0, Ui::width(r) - 48, 22), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    if (!m_ui->isFocused("signclear")) m_ui->focus("signclear");
    const bool enter = ui.textField("signclear", Ui::rect(r.left + 24, y0 + 28, Ui::width(r) - 48, 32), m_dialog.field1, L"Signature field name");
    const int button = dialogButtons(ui, m_theme, r, L"Clear", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (enter || button == 1) {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document) { closeDialog(); return; }
        const std::string name = util::wideToUtf8(m_dialog.field1);
        if (applyPageEdit(*tab, "Clear signature", Document::Right::FillForms,
                          [name](Document& doc) { doc.clearSignature(name); }))
            toast(L"Signature cleared.");
        closeDialog();
    }
}

void Shell::drawJavaScriptDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"JavaScript console", closed);
    if (closed) { closeDialog(); return; }
    const float x = r.left + 24, w = Ui::width(r) - 48;
    ui.text(L"Run JavaScript in this document's context. The result appears below.", Ui::rect(x, y0, w, 22), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    if (!m_ui->isFocused("jscode")) m_ui->focus("jscode");
    const bool enter = ui.textField("jscode", Ui::rect(x, y0 + 28, w, 34), m_dialog.field1, L"app.alert('hello')");
    ui.text(L"Output:", Ui::rect(x, y0 + 74, w, 20), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    const D2D_RECT_F out = Ui::rect(x, y0 + 96, w, r.bottom - y0 - 168);
    ui.fill(out, m_theme.fieldBg, 6.0f);
    ui.pushClip(out);
    ui.text(m_jsOut.empty() ? L"(no output yet)" : m_jsOut.c_str(), Ui::rect(out.left + 10, out.top + 8, Ui::width(out) - 20, Ui::height(out) - 16), 12.5f,
            m_jsOut.empty() ? m_theme.textTertiary : m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);
    ui.popClip();
    const int button = dialogButtons(ui, m_theme, r, L"Run", L"Close");
    if (button == 2) { closeDialog(); return; }
    if (enter || button == 1) {
        DocumentTab* tab = activeTab();
        if (tab && tab->document) {
            try {
                m_jsOut = util::fromUtf8(tab->document->executeJavaScript(util::wideToUtf8(m_dialog.field1)));
                if (m_jsOut.empty())
                    m_jsOut = L"(ran, no result)";
            } catch (const std::exception& e) {
                m_jsOut = util::format(L"Error: %s", util::fromUtf8(e.what()).c_str());
            }
        }
    }
}

void Shell::drawDocScriptsDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Document scripts", closed);
    if (closed) { closeDialog(); return; }
    const float x = r.left + 24, w = Ui::width(r) - 48;
    DocumentTab* tab = activeTab();
    std::vector<Document::DocumentScript> scripts;
    if (tab && tab->document) {
        try { scripts = tab->document->documentScripts(); } catch (const std::exception&) {}
    }
    const D2D_RECT_F body = Ui::rect(x, y0, w, 118);
    const float contentH = static_cast<float>(scripts.size()) * 30.0f;
    m_reportScroll = std::clamp(m_reportScroll, 0.0f, std::max(0.0f, contentH - Ui::height(body)));
    m_reportScroll -= ui.wheelOver(body);
    m_reportScroll = std::clamp(m_reportScroll, 0.0f, std::max(0.0f, contentH - Ui::height(body)));
    ui.pushClip(body);
    float y = body.top - m_reportScroll;
    for (size_t i = 0; i < scripts.size(); ++i) {
        const D2D_RECT_F row = Ui::rect(body.left, y, Ui::width(body) - 14, 30);
        const bool selected = util::wideToUtf8(m_dialog.field1) == scripts[i].name;
        if (ui.listRow(("script:" + std::to_string(i)).c_str(), row, selected)) {
            m_scriptName = util::fromUtf8(scripts[i].name);
            m_dialog.field1 = m_scriptName;
            m_dialog.field2 = util::fromUtf8(scripts[i].code);
        }
        ui.text(util::fromUtf8(scripts[i].name).c_str(), Ui::rect(row.left + 8, row.top, Ui::width(row) - 16, 30), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        y += 30.0f;
    }
    if (scripts.empty())
        ui.text(L"No document scripts. Add one below.", Ui::rect(body.left, y, Ui::width(body), 24), 12.5f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    ui.popClip();
    ui.endScroll(body, contentH, m_reportScroll);
    y = body.bottom + 10;
    auto field = [&](const char* id, const wchar_t* label, std::wstring& value, const wchar_t* hint) {
        ui.text(label, Ui::rect(x, y, w, 18), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        ui.textField(id, Ui::rect(x, y + 20, w, 30), value, hint);
        y += 56;
    };
    field("scriptname", L"Name", m_dialog.field1, L"");
    field("scriptcode", L"JavaScript", m_dialog.field2, L"");
    auto run = [&](const char* what) {
        if (!tab || !tab->document)
            return;
        const std::string name = util::wideToUtf8(m_dialog.field1);
        try {
            if (std::string(what) == "add") {
                if (name.empty()) { toast(L"Enter a script name."); return; }
                tab->document->addDocumentScript(name, util::wideToUtf8(m_dialog.field2));
                toast(L"Script saved.");
            } else if (std::string(what) == "run") {
                const std::string out = tab->document->executeDocumentScript(name);
                std::vector<std::wstring> lines;
                std::wstring cur;
                for (char c : out) {
                    if (c == '\n') { lines.push_back(cur); cur.clear(); }
                    else cur += static_cast<wchar_t>(static_cast<unsigned char>(c));
                }
                if (!cur.empty() || lines.empty())
                    lines.push_back(cur);
                // ASCII-safe split above; re-decode properly when the output is UTF-8 text.
                lines.clear();
                std::string part;
                for (char c : out) {
                    if (c == '\n') { lines.push_back(util::fromUtf8(part)); part.clear(); }
                    else part += c;
                }
                if (!part.empty() || lines.empty())
                    lines.push_back(util::fromUtf8(part));
                showReport(L"Script output", std::move(lines));
                return;
            } else {
                tab->document->deleteDocumentScript(name);
                m_dialog.field1.clear();
                m_dialog.field2.clear();
                toast(L"Script deleted.");
            }
        } catch (const std::exception& e) {
            toast(util::fromUtf8(e.what()));
        }
    };
    if (ui.textButton("scriptadd", L"Add / update", Ui::rect(x, y, 150, 30), 12.0f, true))
        run("add");
    if (ui.textButton("scriptrun", L"Run", Ui::rect(x + 158, y, 90, 30), 12.0f, true))
        run("run");
    if (ui.textButton("scriptdel", L"Delete", Ui::rect(x + 256, y, 90, 30), 12.0f, true))
        run("delete");
    if (dialogButtons(ui, m_theme, r, L"Close", nullptr) == 1)
        closeDialog();
}

void Shell::drawActionWizardDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Action Wizard", closed);
    if (closed) { closeDialog(); return; }
    const float x = r.left + 24, w = Ui::width(r) - 48;
    float y = y0;
    ui.text(L"Steps separated by semicolons, each as tool:argument (for example: optimize:150; cover:1). The wizard's log is shown when it finishes.", Ui::rect(x, y, w, 40), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);
    y += 46;
    auto field = [&](const char* id, const wchar_t* label, std::wstring& value, const wchar_t* hint) {
        ui.text(label, Ui::rect(x, y, w, 18), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        ui.textField(id, Ui::rect(x, y + 20, w, 30), value, hint);
        y += 56;
    };
    if (!m_ui->isFocused("wizsteps")) m_ui->focus("wizsteps");
    field("wizsteps", L"Steps", m_dialog.field1, L"optimize:150");
    field("wizdir", L"Working folder (blank = this document's folder)", m_dialog.field2, L"");
    // Saved actions: name the current steps and keep them, or pick a saved set to load it.
    ui.text(L"Save these steps under a name (remembered between sessions)", Ui::rect(x, y, w, 18), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    ui.textField("wizname", Ui::rect(x, y + 20, w - 120, 30), m_wizName, L"My action");
    if (ui.textButton("wizsave", L"Save action", Ui::rect(x + w - 110, y + 20, 110, 30), 12.5f, true)) {
        if (m_wizName.empty() || m_dialog.field1.empty())
            toast(L"Give the action a name and enter its steps first.");
        else {
            bool replaced = false;
            for (auto& a : m_wizardActions)
                if (a.first == m_wizName) {
                    a.second = m_dialog.field1;
                    replaced = true;
                    break;
                }
            if (!replaced)
                m_wizardActions.push_back({ m_wizName, m_dialog.field1 });
            persistSettings();
            toast(util::format(L"Action \u201C%s\u201D saved.", m_wizName.c_str()));
        }
    }
    y += 56;
    if (!m_wizardActions.empty()) {
        ui.text(L"Saved actions (click to load)", Ui::rect(x, y, w, 18), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        y += 22;
        const float rowH = 24.0f;
        const float contentH = static_cast<float>(m_wizardActions.size()) * rowH;
        const float listH = std::min(contentH, 120.0f);
        const D2D_RECT_F body = Ui::rect(x, y, w, listH);
        m_wizScroll = std::clamp(m_wizScroll, 0.0f, std::max(0.0f, contentH - listH));
        m_wizScroll -= ui.wheelOver(body);
        m_wizScroll = std::clamp(m_wizScroll, 0.0f, std::max(0.0f, contentH - listH));
        ui.pushClip(body);
        float ly = y - m_wizScroll;
        for (size_t i = 0; i < m_wizardActions.size(); ++i) {
            const D2D_RECT_F row = Ui::rect(x, ly, w, rowH);
            if (ui.listRow(("wizact" + std::to_string(i)).c_str(), row, false)) {
                m_dialog.field1 = m_wizardActions[i].second;
                m_wizName = m_wizardActions[i].first;
            }
            ui.text(m_wizardActions[i].first.c_str(), Ui::rect(x + 8, ly + 2, w - 16, rowH - 4), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING);
            ly += rowH;
        }
        ui.popClip();
        ui.endScroll(body, contentH, m_wizScroll);
        y += listH + 8;
    }
    const int button = dialogButtons(ui, m_theme, r, L"Run wizard", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (button == 1) {
        std::vector<Document::WizardStep> steps;
        for (const std::string& part : [&]() {
                 std::vector<std::string> out;
                 std::string cur;
                 const std::string text = util::wideToUtf8(m_dialog.field1);
                 for (char c : text) {
                     if (c == ';') { out.push_back(cur); cur.clear(); }
                     else cur += c;
                 }
                 out.push_back(cur);
                 return out;
             }()) {
            const size_t colon = part.find(':');
            if (colon == std::string::npos || colon == 0)
                continue;
            auto trim = [](std::string s) {
                const size_t b = s.find_first_not_of(" \t");
                const size_t e = s.find_last_not_of(" \t");
                return b == std::string::npos ? std::string() : s.substr(b, e - b + 1);
            };
            steps.push_back({ trim(part.substr(0, colon)), trim(part.substr(colon + 1)) });
        }
        if (steps.empty()) { toast(L"Enter at least one step as tool:argument."); return; }
        std::wstring workDir = m_dialog.field2;
        if (workDir.empty()) {
            if (DocumentTab* tab = activeTab(); tab && !tab->path.empty()) {
                const size_t slash = tab->path.find_last_of(L"\\/");
                workDir = slash == std::wstring::npos ? L"." : tab->path.substr(0, slash);
            } else
                workDir = L".";
        }
        std::vector<std::string> lines;
        try {
            if (DocumentTab* tab = activeTab(); tab && tab->document)
                lines = tab->document->runWizardSteps(steps, util::wideToUtf8(workDir));
            else {
                Document scratch;
                lines = scratch.runWizardSteps(steps, util::wideToUtf8(workDir));
            }
        } catch (const std::exception& e) {
            toast(util::fromUtf8(e.what()));
            return;
        }
        closeDialog();
        std::vector<std::wstring> wide;
        for (const std::string& l : lines)
            wide.push_back(util::fromUtf8(l));
        showReport(L"Action Wizard log", std::move(wide));
    }
}

void Shell::drawInitialViewDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Initial view", closed);
    if (closed) { closeDialog(); return; }
    const float x = r.left + 24, w = Ui::width(r) - 48;
    float y = y0;
    const PrefOption navs[] = { { L"Page only", nullptr }, { L"Bookmarks", nullptr }, { L"Pages", nullptr }, { L"Attachments", nullptr }, { L"Layers", nullptr } };
    m_ivNav = prefSegmented(ui, m_theme, "ivnav", x, y, w, L"Navigation tab", L"", navs, 5, m_ivNav); y += 50;
    const PrefOption layouts[] = { { L"Default", nullptr }, { L"Single", nullptr }, { L"Continuous", nullptr }, { L"Two-up", nullptr }, { L"Two-up cont.", nullptr }, { L"Cover", nullptr }, { L"Cont. cover", nullptr } };
    m_ivLayout = prefSegmented(ui, m_theme, "ivlayout", x, y, w, L"Page layout", L"", layouts, 7, m_ivLayout); y += 50;
    const PrefOption mags[] = { { L"Default", nullptr }, { L"Actual size", nullptr }, { L"Fit page", nullptr }, { L"Fit width", nullptr }, { L"Fit height", nullptr }, { L"Fit visible", nullptr }, { L"Percent", nullptr } };
    m_ivMag = prefSegmented(ui, m_theme, "ivmag", x, y, w, L"Magnification", L"", mags, 7, m_ivMag); y += 50;
    m_ivNonFull = prefSegmented(ui, m_theme, "ivnonfull", x, y, w, L"After full screen exits", L"Saved as NonFullScreenPageMode", navs, 5, m_ivNonFull); y += 50;
    auto field = [&](const char* id, const wchar_t* label, std::wstring& value) {
        ui.text(label, Ui::rect(x, y, w, 18), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        ui.textField(id, Ui::rect(x, y + 20, w, 28), value, L"");
        y += 52;
    };
    field("ivpct", L"Percent (when Magnification is Percent)", m_ivPercent);
    field("ivpage", L"Open on page (1 = first)", m_ivPage);
    field("ivlang", L"Language (/Lang, blank = none)", m_ivLanguage);
    const float half = (w - 12) * 0.5f;
    m_ivFitWin = prefSwitch(ui, m_theme, "ivfitwin", x, y, half, L"Resize window to page", L"", m_ivFitWin);
    m_ivCenter = prefSwitch(ui, m_theme, "ivcenter", x + half + 12, y, half, L"Center window", L"", m_ivCenter); y += 46;
    m_ivFull = prefSwitch(ui, m_theme, "ivfull", x, y, half, L"Full screen", L"", m_ivFull);
    m_ivTitle = prefSwitch(ui, m_theme, "ivtitle", x + half + 12, y, half, L"Show document title", L"", m_ivTitle); y += 46;
    m_ivHideMenu = prefSwitch(ui, m_theme, "ivhidemenu", x, y, half, L"Hide menu bar", L"", m_ivHideMenu);
    m_ivHideToolbar = prefSwitch(ui, m_theme, "ivhidetoolbar", x + half + 12, y, half, L"Hide toolbar", L"", m_ivHideToolbar); y += 46;
    m_ivHideUI = prefSwitch(ui, m_theme, "ivhideui", x, y, half, L"Hide window UI", L"", m_ivHideUI);
    m_ivRtl = prefSwitch(ui, m_theme, "ivrtl", x + half + 12, y, half, L"Right-to-left", L"", m_ivRtl);
    const int button = dialogButtons(ui, m_theme, r, L"Apply", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (button == 1) {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document) { closeDialog(); return; }
        Document::InitialView v;
        v.navigation = static_cast<Document::Navigation>(m_ivNav);
        v.layout = static_cast<Document::Layout>(m_ivLayout);
        v.magnification.kind = static_cast<Document::MagnificationKind>(m_ivMag);
        double pct = 100.0;
        swscanf_s(m_ivPercent.c_str(), L"%lf", &pct);
        v.magnification.percent = pct;
        int page = 1;
        swscanf_s(m_ivPage.c_str(), L"%d", &page);
        v.page = std::clamp(page - 1, 0, std::max(0, tab->document->pageCount() - 1));
        v.fitWindow = m_ivFitWin;
        v.centerWindow = m_ivCenter;
        v.fullScreen = m_ivFull;
        v.displayTitle = m_ivTitle;
        v.hideMenubar = m_ivHideMenu;
        v.hideToolbar = m_ivHideToolbar;
        v.hideWindowUI = m_ivHideUI;
        v.language = util::wideToUtf8(m_ivLanguage);
        v.rightToLeft = m_ivRtl;
        v.nonFullScreen = static_cast<Document::Navigation>(m_ivNonFull);
        if (applyPageEdit(*tab, "Initial view", Document::Right::Modify,
                          [v](Document& doc) { doc.setInitialView(v); }))
            toast(L"Initial view updated.");
        closeDialog();
    }
}

void Shell::drawMeasureScaleDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Drawing scale", closed);
    if (closed) { closeDialog(); return; }
    const float x = r.left + 24, w = Ui::width(r) - 48;
    float y = y0;
    ui.text(L"One measurement unit = numerator / denominator page units (for example 1 inch = 72 pt).", Ui::rect(x, y, w, 36), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);
    y += 42;
    auto field = [&](const char* id, const wchar_t* label, std::wstring& value) {
        ui.text(label, Ui::rect(x, y, w, 18), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        ui.textField(id, Ui::rect(x, y + 20, w, 28), value, L"");
        y += 52;
    };
    if (!m_ui->isFocused("msnum")) m_ui->focus("msnum");
    field("msnum", L"Numerator (page units)", m_measureScaleNum);
    field("msden", L"Denominator", m_measureScaleDen);
    field("msunit", L"Unit name", m_measureScaleUnit);
    field("msy", L"Y numerator (blank = same as X)", m_measureScaleY);
    field("msarea", L"Area factor (blank = 1)", m_measureScaleArea);
    const int button = dialogButtons(ui, m_theme, r, L"Apply", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (button == 1) {
        double num = 1.0, den = 1.0;
        swscanf_s(m_measureScaleNum.c_str(), L"%lf", &num);
        swscanf_s(m_measureScaleDen.c_str(), L"%lf", &den);
        if (num <= 0 || den <= 0 || m_measureScaleUnit.empty()) { toast(L"Enter a positive scale and a unit name."); return; }
        m_measureNum = num;
        m_measureDen = den;
        m_measureUnit = m_measureScaleUnit;
        m_measureY = 0.0;
        if (!m_measureScaleY.empty()) {
            double yv = 0.0;
            swscanf_s(m_measureScaleY.c_str(), L"%lf", &yv);
            if (yv > 0.0)
                m_measureY = yv;
        }
        m_measureAreaFactor = 1.0;
        if (!m_measureScaleArea.empty()) {
            double av = 1.0;
            swscanf_s(m_measureScaleArea.c_str(), L"%lf", &av);
            if (av > 0.0)
                m_measureAreaFactor = av;
        }
        closeDialog();
        toast(util::format(L"Drawing scale: %s %s = %.4g pt.", m_measureScaleNum.c_str(), m_measureUnit.c_str(), num / den));
    }
}

void Shell::drawReadingOptionsDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Reading options", closed);
    if (closed) { closeDialog(); return; }
    const float x = r.left + 24, w = Ui::width(r) - 48;
    ui.text(L"Language", Ui::rect(x, y0, w, 18), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    if (!m_ui->isFocused("rolang")) m_ui->focus("rolang");
    ui.textField("rolang", Ui::rect(x, y0 + 20, w, 30), m_roLanguage, L"en");
    m_roTitle = prefSwitch(ui, m_theme, "rotitle", x, y0 + 58, w, L"Show the document title", L"Screen readers announce the title first", m_roTitle);
    const int button = dialogButtons(ui, m_theme, r, L"Apply", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (button == 1) {
        DocumentTab* tab = activeTab();
        if (tab && tab->document) {
            const std::string lang = util::wideToUtf8(m_roLanguage);
            const bool title = m_roTitle;
            if (applyPageEdit(*tab, "Reading options", Document::Right::Modify,
                              [lang, title](Document& doc) { doc.setReadingOptions(lang, title); }))
                toast(L"Reading options updated.");
        }
        closeDialog();
    }
}

void Shell::drawSetAltTextDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Set image alt text", closed);
    if (closed) { closeDialog(); return; }
    const float x = r.left + 24, w = Ui::width(r) - 48;
    float y = y0;
    auto field = [&](const char* id, const wchar_t* label, std::wstring& value, const wchar_t* hint) {
        ui.text(label, Ui::rect(x, y, w, 18), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        ui.textField(id, Ui::rect(x, y + 20, w, 30), value, hint);
        y += 56;
    };
    if (!m_ui->isFocused("altpage")) m_ui->focus("altpage");
    field("altpage", L"Page (1 = first)", m_dialog.field1, L"1");
    field("altidx", L"Image index on the page (0 = first drawn)", m_altIndex, L"0");
    field("alttext", L"Alt text", m_altText, L"Describe the image for screen readers");
    const int button = dialogButtons(ui, m_theme, r, L"Apply", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (button == 1) {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document) { closeDialog(); return; }
        int page = 1, index = 0;
        swscanf_s(m_dialog.field1.c_str(), L"%d", &page);
        swscanf_s(m_altIndex.c_str(), L"%d", &index);
        const int p = std::clamp(page - 1, 0, std::max(0, tab->document->pageCount() - 1));
        const std::string text = util::wideToUtf8(m_altText);
        if (applyPageEdit(*tab, "Set alt text", Document::Right::Modify,
                          [p, index, text](Document& doc) { doc.setImageAltText(p, index, text); }))
            toast(L"Alt text saved.");
        closeDialog();
    }
}

void Shell::drawAddLinkDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Add link", closed);
    if (closed) { closeDialog(); return; }
    const float x = r.left + 24, w = Ui::width(r) - 48;
    float y = y0;
    auto field = [&](const char* id, const wchar_t* label, std::wstring& value, const wchar_t* hint) {
        ui.text(label, Ui::rect(x, y, w, 18), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        ui.textField(id, Ui::rect(x, y + 20, w, 30), value, hint);
        y += 56;
    };
    if (!m_ui->isFocused("linkuri")) m_ui->focus("linkuri");
    field("linkuri", L"Web address (https://\u2026) - blank for an internal link", m_dialog.field1, L"https://example.org");
    field("linkdest", L"Destination page (1 = first; blank = external)", m_dialog.field2, L"");
    const int button = dialogButtons(ui, m_theme, r, L"Add link", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (button == 1) {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document) { closeDialog(); return; }
        const std::string uri = util::wideToUtf8(m_dialog.field1);
        int dest = -1;
        if (m_dialog.field2.empty()) {
            if (uri.empty()) { toast(L"Enter a web address or a destination page."); return; }
        } else {
            int p = 1;
            swscanf_s(m_dialog.field2.c_str(), L"%d", &p);
            dest = std::clamp(p - 1, 0, std::max(0, tab->document->pageCount() - 1));
        }
        const int page = tab->page;
        const auto rect = centeredRect(*tab, 180.0f, 24.0f);
        if (applyPageEdit(*tab, "Add link", Document::Right::Modify,
                          [page, rect, uri, dest](Document& doc) { doc.addLink(page, rect, uri, dest); }))
            toast(L"Link added at the centre of the page. Drag it with the Edit tool to place it.");
        closeDialog();
    }
}

void Shell::drawStampNameDialog()
{
    // The stamp palette (pdfcraft's stamp palette): the standard names of ISO 32000-2
    // Table 184 as pickable chips, plus a free-text field for a custom stamp. Choosing
    // either arms the Stamp tool; the placement click/drag drops the stamp, drawn with
    // its own appearance (see makeStampAppearance in the engine).
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Stamp", closed);
    if (closed) { closeDialog(); return; }
    const float x = r.left + 24, w = Ui::width(r) - 48;
    ui.text(L"Choose a stamp, then click the page to place it:", Ui::rect(x, y0, w, 20), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    int count = 0;
    const Document::StampStyle* stamps = Document::standardStamps(&count);
    const float colW = (w - 10.0f) * 0.5f, rowH = 32.0f;
    const float y = y0 + 28;
    for (int i = 0; i < count; ++i) {
        const D2D_RECT_F chip = Ui::rect(x + (i % 2) * (colW + 10.0f), y + (i / 2) * (rowH + 8.0f), colW, rowH);
        ui.fill(chip, m_theme.fieldBg, 6.0f);
        ui.stroke(chip, m_theme.accent, 1.25f, 6.0f);
        ui.text(util::fromUtf8(stamps[i].label).c_str(), chip, 11.5f, m_theme.text, true, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        const std::string id = std::string("stamp") + stamps[i].name;
        if (ui.clicked(id.c_str(), chip)) {
            m_stampName = util::fromUtf8(stamps[i].name);
            closeDialog();
            m_tool = Tool::Stamp;
            toast(L"Click the page to place the stamp.");
            return;
        }
    }
    const float yField = y + ((count + 1) / 2) * (rowH + 8.0f) + 8;
    ui.text(L"Or type custom stamp text:", Ui::rect(x, yField, w, 20), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    const bool enter = ui.textField("stampname", Ui::rect(x, yField + 24, w, 32), m_stampName, L"Approved");
    const int button = dialogButtons(ui, m_theme, r, L"Place stamp", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (enter || button == 1) {
        closeDialog();
        m_tool = Tool::Stamp;
        toast(L"Click the page to place the stamp.");
    }
}

void Shell::drawAnnotPropsDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Comment properties", closed);
    if (closed) { closeDialog(); return; }
    const float x = r.left + 24, w = Ui::width(r) - 48;
    float y = y0;
    auto field = [&](const char* id, const wchar_t* label, std::wstring& value, const wchar_t* hint) {
        ui.text(label, Ui::rect(x, y, w, 18), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        ui.textField(id, Ui::rect(x, y + 20, w, 30), value, hint);
        y += 56;
    };
    if (!m_ui->isFocused("apauthor")) m_ui->focus("apauthor");
    field("apauthor", L"Author", m_apAuthor, L"");
    field("apsubject", L"Subject", m_apSubject, L"");
    field("apopacity", L"Opacity (0\u20131)", m_apOpacity, L"1");
    field("apcolor", L"Colour as RRGGBB (blank = none)", m_apColor, L"FFD23F");
    m_apHidden = prefSwitch(ui, m_theme, "aphid", x, y, w, L"Hidden", L"Hidden comments do not print", m_apHidden);
    const int button = dialogButtons(ui, m_theme, r, L"Apply", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (button == 1) {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document) { closeDialog(); return; }
        const Document::AnnotRef ref = m_propAnnot;
        const std::string author = util::wideToUtf8(m_apAuthor);
        const std::string subject = util::wideToUtf8(m_apSubject);
        float opacity = 1.0f;
        swscanf_s(m_apOpacity.c_str(), L"%f", &opacity);
        opacity = std::clamp(opacity, 0.0f, 1.0f);
        unsigned int hex = 0;
        const bool hasColor = !m_apColor.empty() && swscanf_s(m_apColor.c_str(), L"%x", &hex) == 1;
        const float rgb[3] = { static_cast<float>((hex >> 16) & 0xFF) / 255.0f,
                               static_cast<float>((hex >> 8) & 0xFF) / 255.0f,
                               static_cast<float>(hex & 0xFF) / 255.0f };
        const bool hidden = m_apHidden;
        if (applyPageEdit(*tab, "Comment properties", Document::Right::Annotate,
                          [ref, author, subject, opacity, hasColor, rgb, hidden](Document& doc) {
                              doc.setAnnotationAuthor(ref, author);
                              doc.setAnnotationSubject(ref, subject);
                              doc.setAnnotationOpacity(ref, opacity);
                              doc.setAnnotationColor(ref, hasColor, rgb);
                              doc.setAnnotationHidden(ref, hidden);
                          })) {
            if (hasColor) {   // the same colour the draw tools use next (build 51)
                m_markupColor[0] = rgb[0]; m_markupColor[1] = rgb[1]; m_markupColor[2] = rgb[2];
            }
            toast(L"Comment properties updated.");
        }
        closeDialog();
    }
}

void Shell::drawAttachmentDescDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Attachment description", closed);
    if (closed) { closeDialog(); return; }
    ui.text(L"Description shown for this attachment:", Ui::rect(r.left + 24, y0, Ui::width(r) - 48, 22), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    if (!m_ui->isFocused("attdesc")) m_ui->focus("attdesc");
    const bool enter = ui.textField("attdesc", Ui::rect(r.left + 24, y0 + 28, Ui::width(r) - 48, 32), m_dialog.field1, L"Description");
    const int button = dialogButtons(ui, m_theme, r, L"Save", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (enter || button == 1) {
        DocumentTab* tab = activeTab();
        if (tab && tab->document) {
            const std::string key = util::wideToUtf8(m_attKey);
            const std::string desc = util::wideToUtf8(m_dialog.field1);
            if (applyPageEdit(*tab, "Attachment description", Document::Right::Modify,
                              [key, desc](Document& doc) { doc.setAttachmentDescription(key, desc); }))
                toast(L"Description saved.");
        }
        closeDialog();
    }
}

void Shell::drawNewTextDocDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"New PDF from text", closed);
    if (closed) { closeDialog(); return; }
    ui.text(L"Text to typeset on the first page (wrapped at the margins):", Ui::rect(r.left + 24, y0, Ui::width(r) - 48, 22), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    if (!m_ui->isFocused("newtext")) m_ui->focus("newtext");
    const bool enter = ui.textField("newtext", Ui::rect(r.left + 24, y0 + 28, Ui::width(r) - 48, 120), m_dialog.field1, L"Type or paste text here");
    const int button = dialogButtons(ui, m_theme, r, L"Create", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (enter || button == 1) {
        if (m_dialog.field1.empty()) { toast(L"Enter some text first."); return; }
        try {
            auto doc = Document::fromText(util::wideToUtf8(m_dialog.field1));
            closeDialog();
            openDocumentTab(std::move(doc), L"Untitled text", L"", 0);
        } catch (const std::exception& e) {
            toast(util::fromUtf8(e.what()));
        }
    }
}

void Shell::drawFillTextDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Fill & Sign text", closed);
    if (closed) { closeDialog(); return; }
    ui.text(L"Text to place at the centre of the current page:", Ui::rect(r.left + 24, y0, Ui::width(r) - 48, 22), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    if (!m_ui->isFocused("filltext")) m_ui->focus("filltext");
    const bool enter = ui.textField("filltext", Ui::rect(r.left + 24, y0 + 28, Ui::width(r) - 48, 32), m_fillText, L"Text");
    const int button = dialogButtons(ui, m_theme, r, L"Place text", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (enter || button == 1) {
        if (m_fillText.empty()) { toast(L"Enter the text to place."); return; }
        closeDialog();
        placeFillSign("text", m_fillText);
    }
}

void Shell::drawPrinterMarksDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Printer marks", closed);
    if (closed) { closeDialog(); return; }
    const float x = r.left + 24, w = Ui::width(r) - 48;
    float y = y0;
    ui.text(L"Margin (pt) grown around every page:", Ui::rect(x, y, w, 18), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    if (!m_ui->isFocused("pmmargin")) m_ui->focus("pmmargin");
    ui.textField("pmmargin", Ui::rect(x, y + 20, w, 30), m_pmMargin, L"36");
    y += 58;
    const float half = (w - 12) * 0.5f;
    m_pmCrop = prefSwitch(ui, m_theme, "pmcrop", x, y, half, L"Crop marks", L"", m_pmCrop);
    m_pmReg = prefSwitch(ui, m_theme, "pmreg", x + half + 12, y, half, L"Registration", L"", m_pmReg); y += 50;
    m_pmBars = prefSwitch(ui, m_theme, "pmbars", x, y, half, L"Colour bars", L"", m_pmBars);
    m_pmInfo = prefSwitch(ui, m_theme, "pminfo", x + half + 12, y, half, L"Info text", L"", m_pmInfo); y += 50;
    const int button = dialogButtons(ui, m_theme, r, L"Add marks", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (button == 1) {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document) { closeDialog(); return; }
        Document::PrinterMarksSpec spec;
        float margin = 36.0f;
        swscanf_s(m_pmMargin.c_str(), L"%f", &margin);
        spec.margin = std::max(0.0f, margin);
        spec.cropMarks = m_pmCrop;
        spec.registration = m_pmReg;
        spec.colourBars = m_pmBars;
        spec.infoText = m_pmInfo;
        if (applyPageEdit(*tab, "Add printer marks", Document::Right::Modify,
                          [spec](Document& doc) { doc.addPrinterMarks(spec); }))
            toast(L"Printer marks added. Save to keep them.");
        closeDialog();
    }
}

void Shell::drawRedactOptionsDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Redaction options", closed);
    if (closed) { closeDialog(); return; }
    const float x = r.left + 24, w = Ui::width(r) - 48;
    float y = y0;
    const PrefOption images[] = { { L"None", nullptr }, { L"Pixelize", nullptr }, { L"Remove", nullptr } };
    m_redactImage = prefSegmented(ui, m_theme, "redimage", x, y, w, L"Images touched by a redaction", L"", images, 3, m_redactImage); y += 50;
    const PrefOption lines[] = { { L"None", nullptr }, { L"Remove if touched", nullptr } };
    m_redactLine = prefSegmented(ui, m_theme, "redline", x, y, w, L"Line art touched", L"", lines, 2, m_redactLine); y += 50;
    m_redactBlack = prefSwitch(ui, m_theme, "redblack", x, y, w, L"Paint black boxes", L"Off keeps the mark's interior colour", m_redactBlack); y += 50;
    m_redactText = prefSwitch(ui, m_theme, "redtext", x, y, w, L"Remove the text under the marks", L"", m_redactText); y += 50;
    if (ui.textButton("redaudit", L"Audit marks before applying", Ui::rect(x, y, 230, 32), 12.5f, true)) {
        if (DocumentTab* tab = activeTab(); tab && tab->document) {
            try {
                const auto findings = tab->document->auditRedactions();
                std::vector<std::wstring> lines;
                if (findings.empty())
                    lines.push_back(L"Nothing to flag: no unapplied marks and no text under a mark.");
                int marks = 0;
                for (const auto& f : findings) {
                    if (f.kind == "unapplied-mark") {
                        ++marks;
                        lines.push_back(util::format(L"Page %d: redaction mark not yet applied (the content under it is still in the file).", f.page + 1));
                    } else if (f.kind == "covered-text") {
                        std::wstring text = util::fromUtf8(f.text);
                        if (text.size() > 60)
                            text = text.substr(0, 60) + L"\u2026";
                        lines.push_back(util::format(L"Page %d: text under a mark: \u201C%s\u201D", f.page + 1, text.c_str()));
                    }
                }
                if (marks > 0)
                    lines.push_back(util::format(L"%d unapplied mark%s in total. Apply redactions (or clear the marks) to make them safe.", marks, marks == 1 ? L"" : L"s"));
                showReport(L"Redaction audit", std::move(lines));
            } catch (const std::exception& e) {
                toast(util::fromUtf8(e.what()));
            }
        }
    }
    y += 44;
    const int button = dialogButtons(ui, m_theme, r, L"Apply redactions", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (button == 1) {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document) { closeDialog(); return; }
        Document::RedactOptions opts;
        opts.blackBoxes = m_redactBlack;
        opts.imageMethod = m_redactImage;
        opts.lineArt = m_redactLine;
        opts.removeText = m_redactText;
        int marks = -1;
        if (applyPageEdit(*tab, "Apply redactions", Document::Right::Modify,
                          [&marks, opts](Document& doc) { marks = doc.applyRedactions(opts); }) && marks >= 0)
            toast(util::format(L"Applied %d redaction%s.", marks, marks == 1 ? L"" : L"s"));
        closeDialog();
    }
}

// ---- build 33 shared actions --------------------------------------------------------------------------------

void Shell::showReport(const std::wstring& title, std::vector<std::wstring> lines)
{
    m_reportTitle = title;
    m_reportLines = std::move(lines);
    m_reportScroll = 0.0f;
    openDialog(DialogKind::Report);
}

bool Shell::saveExport(const std::vector<uint8_t>& bytes, const wchar_t* title, const wchar_t* filter, const wchar_t* defExt)
{
    std::wstring dest;
    std::wstring suggest;
    if (const DocumentTab* tab = activeTab())
        suggest = tab->title;
    if (!pickSavePath(dest, title, filter, defExt, suggest))
        return false;
    if (!writeAllBytes(dest, bytes)) {
        toast(L"Could not write that file.");
        return false;
    }
    toast(util::format(L"Saved %s", util::fileNamePart(dest).c_str()));
    return true;
}

bool Shell::saveOptimizedCopy(DocumentTab& tab, int imageDpi, bool downsample)
{
    Document::OptimizeResult res;
    try {
        res = tab.document->optimizePdf(imageDpi, downsample);
    } catch (const std::exception& e) {
        toast(util::fromUtf8(e.what()));
        return false;
    }
    if (res.bytes.empty()) {
        toast(L"Optimization produced no output.");
        return false;
    }
    const bool signedDoc = tab.document->isSigned();
    if (!saveExport(res.bytes, L"Save optimized PDF", L"*.pdf", L"pdf"))
        return false;
    toast(util::format(L"Optimized: %s KB \u2192 %s KB (%d image%s rewritten).%s",
                       std::to_wstring(res.before / 1024).c_str(), std::to_wstring(res.after / 1024).c_str(),
                       res.imagesRewritten, res.imagesRewritten == 1 ? L"" : L"s",
                       signedDoc ? L" Note: a rewritten copy does not carry the signature." : L""));
    return true;
}

void Shell::placeFillSign(const char* kind, const std::wstring& text)
{
    DocumentTab* tab = activeTab();
    if (!tab || !tab->document)
        return;
    const int page = tab->page;
    const auto rect = centeredRect(*tab, 220.0f, 28.0f);
    const std::string body = util::wideToUtf8(text);
    const std::string k = kind;
    if (applyPageEdit(*tab, "Fill & Sign", Document::Right::Annotate,
                      [page, rect, k, body](Document& doc) { doc.addFillSignMark(page, rect, k, body); }))
        toast(L"Mark placed on the page.");
}

void Shell::checkForUpdates()
{
    toast(L"Checking for updates\u2026");
    std::string json;
    HINTERNET net = InternetOpenW(L"PDFbin", INTERNET_OPEN_TYPE_PRECONFIG, nullptr, nullptr, 0);
    if (net) {
        HINTERNET conn = InternetConnectW(net, L"api.github.com", INTERNET_DEFAULT_HTTPS_PORT, nullptr, nullptr, INTERNET_SERVICE_HTTP, 0, 0);
        if (conn) {
            const wchar_t* accept[] = { L"application/vnd.github+json", nullptr };
            HINTERNET req = HttpOpenRequestW(conn, L"GET", L"/repos/henry10334/PDFbin/releases/latest", nullptr, nullptr, accept,
                                             INTERNET_FLAG_SECURE | INTERNET_FLAG_RELOAD, 0);
            if (req) {
                if (HttpSendRequestW(req, nullptr, 0, nullptr, 0)) {
                    char buf[4096];
                    DWORD got = 0;
                    while (InternetReadFile(req, buf, sizeof buf, &got) && got > 0)
                        json.append(buf, got);
                }
                InternetCloseHandle(req);
            }
            InternetCloseHandle(conn);
        }
        InternetCloseHandle(net);
    }
    if (json.empty()) {
        toast(L"Could not check for updates (no network connection).");
        return;
    }
    const std::string latest = Document::latestVersionFromReleaseJson(json);
    if (latest.empty()) {
        toast(L"Could not check for updates right now.");
        return;
    }
    if (Document::versionIsNewer(latest, PDFBIN_VERSION_FULL_STRING)) {
        toast(util::format(L"PDFbin %s is available.", util::fromUtf8(latest).c_str()));
        ShellExecuteW(m_hwnd, L"open", L"https://github.com/henry10334/PDFbin/releases/latest", nullptr, nullptr, SW_SHOWNORMAL);
    } else {
        toast(util::format(L"You're up to date (PDFbin %s).", util::fromUtf8(PDFBIN_VERSION_FULL_STRING).c_str()));
    }
}

void Shell::openInFolder(const std::wstring& folder)
{
    // The Home view's pinned folders: browse that folder in the standard open dialog.
    IFileOpenDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
        return;
    dialog->SetTitle(L"Open file");
    DWORD options = 0;
    if (SUCCEEDED(dialog->GetOptions(&options)))
        dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST);
    IShellItem* folderItem = nullptr;
    if (SUCCEEDED(SHCreateItemFromParsingName(folder.c_str(), nullptr, IID_PPV_ARGS(&folderItem)))) {
        dialog->SetFolder(folderItem);
        folderItem->Release();
    }
    if (SUCCEEDED(dialog->Show(m_hwnd))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item)) && item) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                openPath(path);
                CoTaskMemFree(path);
            }
            item->Release();
        }
    }
    dialog->Release();
}

bool Shell::pickFilesFiltered(std::vector<std::wstring>& out, const wchar_t* title, const wchar_t* filter)
{
    out.clear();
    IFileOpenDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
        return false;
    DWORD flags = 0;
    dialog->GetOptions(&flags);
    dialog->SetOptions(flags | FOS_ALLOWMULTISELECT | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST);
    COMDLG_FILTERSPEC spec[] = { { title, filter } };
    dialog->SetFileTypes(1, spec);
    dialog->SetTitle(title);
    bool ok = false;
    if (SUCCEEDED(dialog->Show(m_hwnd))) {
        IShellItemArray* items = nullptr;
        if (SUCCEEDED(dialog->GetResults(&items)) && items) {
            DWORD count = 0;
            if (SUCCEEDED(items->GetCount(&count))) {
                for (DWORD i = 0; i < count; ++i) {
                    IShellItem* item = nullptr;
                    if (FAILED(items->GetItemAt(i, &item)) || !item)
                        continue;
                    PWSTR name = nullptr;
                    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &name)) && name) {
                        out.push_back(name);
                        CoTaskMemFree(name);
                    }
                    item->Release();
                }
            }
            items->Release();
            ok = !out.empty();
        }
    }
    dialog->Release();
    return ok;
}


void Shell::drawRecolorTextDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Recolor selected text", closed);
    if (closed) { closeDialog(); return; }
    ui.text(L"New colour as RRGGBB (for example FF0000 is red):", Ui::rect(r.left + 24, y0, Ui::width(r) - 48, 22), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    if (!m_ui->isFocused("recolor")) m_ui->focus("recolor");
    const bool enter = ui.textField("recolor", Ui::rect(r.left + 24, y0 + 28, Ui::width(r) - 48, 32), m_dialog.field1, L"FF0000");
    const int button = dialogButtons(ui, m_theme, r, L"Recolor", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (enter || button == 1) {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document || !tab->selection) { closeDialog(); return; }
        unsigned int hex = 0;
        if (swscanf_s(m_dialog.field1.c_str(), L"%x", &hex) != 1) { toast(L"Enter a colour as six hex digits (RRGGBB)."); return; }
        const float rgb[3] = { static_cast<float>((hex >> 16) & 0xFF) / 255.0f,
                               static_cast<float>((hex >> 8) & 0xFF) / 255.0f,
                               static_cast<float>(hex & 0xFF) / 255.0f };
        // The union of the selected glyphs' boxes, per page (the engine recolours a rect).
        const TextSelection& sel = *tab->selection;
        std::vector<std::pair<int, std::array<float, 4>>> rects;
        auto addGlyph = [&](int page, const text::TextGlyph& g) {
            for (auto& pr : rects) {
                if (pr.first == page) {
                    pr.second[0] = std::min(pr.second[0], g.x0);
                    pr.second[1] = std::min(pr.second[1], g.y0);
                    pr.second[2] = std::max(pr.second[2], g.x1);
                    pr.second[3] = std::max(pr.second[3], g.y1);
                    return;
                }
            }
            rects.push_back({ page, { g.x0, g.y0, g.x1, g.y1 } });
        };
        if (sel.column) {
            const float x0 = std::min(sel.fromX, sel.toX), x1 = std::max(sel.fromX, sel.toX);
            if (const auto layer = tab->document->textLayer(sel.page))
                for (const text::TextGlyph& g : layer->glyphs) {
                    const float cx = (g.x0 + g.x1) * 0.5f;
                    if (cx >= x0 && cx <= x1)
                        addGlyph(sel.page, g);
                }
        } else {
            const int firstPage = std::min(sel.page, sel.headPage), lastPage = std::max(sel.page, sel.headPage);
            for (int p = firstPage; p <= lastPage; ++p) {
                const auto layer = tab->document->textLayer(p);
                if (!layer)
                    continue;
                const auto& glyphs = layer->glyphs;
                size_t a = 0, b = glyphs.size();
                if (p == sel.page)
                    a = static_cast<size_t>(std::clamp(sel.anchor, 0, static_cast<int>(glyphs.size())));
                if (p == sel.headPage)
                    b = static_cast<size_t>(std::clamp(sel.head + 1, 0, static_cast<int>(glyphs.size())));
                for (size_t i = a; i < b && i < glyphs.size(); ++i)
                    addGlyph(p, glyphs[i]);
            }
        }
        if (rects.empty()) {
            toast(L"The selection has no text to recolor.");
            return;
        }
        int total = 0;
        applyPageEdit(*tab, "Recolor text", Document::Right::Modify,
                      [&total, rects, rgb](Document& doc) {
                          for (const auto& pr : rects)
                              total += doc.recolorText(pr.first, pr.second, rgb);
                      });
        if (total > 0)
            toast(util::format(L"Recolored %d glyph%s.", total, total == 1 ? L"" : L"s"));
        closeDialog();
    }
}

void Shell::combinePathsIntoTab(const std::vector<std::wstring>& paths, const wchar_t* title)
{
    std::vector<std::unique_ptr<Document>> docs;
    std::vector<Document::CombineSource> sources;
    try {
        for (const std::wstring& p : paths) {
            docs.push_back(Document::fromFile(p));
            sources.push_back({ util::wideToUtf8(util::fileNamePart(p)), docs.back().get(), {} });
        }
        auto combined = Document::combine(sources);
        openDocumentTab(std::move(combined), title, L"", 0);
    } catch (const std::exception& e) {
        toast(util::fromUtf8(e.what()));
    }
}

void Shell::insertDocumentIntoActive(std::unique_ptr<Document> src, const std::wstring& title)
{
    if (!src)
        return;
    if (DocumentTab* tab = activeTab(); tab && tab->document) {
        const int at = tab->document->pageCount();
        const std::string t = util::wideToUtf8(title);
        applyPageEdit(*tab, "Insert pages", Document::Right::Assemble,
                      [&src, at, t](Document& doc) {
                          doc.insertPagesFrom(*src, {}, at, Document::FieldConflicts::Rename, t);
                      });
    } else {
        openDocumentTab(std::move(src), title, L"", 0);
    }
}

void Shell::insertImagesIntoActive(const std::vector<std::wstring>& paths)
{
    m_pendingImages = paths;
    m_pendingImagesInsert = true;
    openDialog(DialogKind::FromImagesOpt);
}

void Shell::drawFromImagesOptionsDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Images to PDF", closed);
    if (closed) { closeDialog(); return; }
    const float x = r.left + 24, w = Ui::width(r) - 48;
    float y = y0;
    ui.text(util::format(L"%d image%s will become pages. Choose the resolution each page is sized by and whether the page hugs the image or is a fixed size.",
                         static_cast<int>(m_pendingImages.size()), m_pendingImages.size() == 1 ? L"" : L"s").c_str(),
            Ui::rect(x, y, w, 40), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);
    y += 46;
    const PrefOption res[] = { { L"Embedded", nullptr }, { L"DPI", nullptr } };
    m_imgResMode = prefSegmented(ui, m_theme, "imgres", x, y, w, L"Resolution", L"Embedded uses each image's own DPI (72 when unknown)", res, 2, m_imgResMode); y += 56;
    if (m_imgResMode == 1) {
        ui.text(L"DPI (1-1200)", Ui::rect(x, y, w, 18), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        ui.textField("imgdpi", Ui::rect(x, y + 20, w, 30), m_imgDpi, L"150");
        y += 56;
    }
    const PrefOption pages[] = { { L"Image size", nullptr }, { L"Fixed page", nullptr } };
    m_imgPageMode = prefSegmented(ui, m_theme, "imgpage", x, y, w, L"Page", L"", pages, 2, m_imgPageMode); y += 56;
    if (m_imgPageMode == 1) {
        const float half = (w - 12) * 0.5f;
        ui.text(L"Width (pt)", Ui::rect(x, y, half, 18), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        ui.textField("imgfw", Ui::rect(x, y + 20, half, 30), m_imgFixedW, L"595");
        ui.text(L"Height (pt)", Ui::rect(x + half + 12, y, half, 18), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        ui.textField("imgfh", Ui::rect(x + half + 12, y + 20, half, 30), m_imgFixedH, L"842");
        y += 56;
    }
    const int button = dialogButtons(ui, m_theme, r, m_pendingImagesInsert ? L"Insert pages" : L"Create PDF", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (button == 1) {
        Document::ImageOptions opts;
        opts.dpi = 0.0;
        if (m_imgResMode == 1) {
            double dpi = 150.0;
            swscanf_s(m_imgDpi.c_str(), L"%lf", &dpi);
            opts.dpi = std::clamp(dpi, 1.0, 1200.0);
        }
        if (m_imgPageMode == 1) {
            double fw = 595.0, fh = 842.0;
            swscanf_s(m_imgFixedW.c_str(), L"%lf", &fw);
            swscanf_s(m_imgFixedH.c_str(), L"%lf", &fh);
            opts.pageMode = Document::ImagePageMode::Fixed;
            opts.fixedWidth = static_cast<float>(std::clamp(fw, 1.0, 14400.0));
            opts.fixedHeight = static_cast<float>(std::clamp(fh, 1.0, 14400.0));
        }
        std::vector<std::wstring> paths = m_pendingImages;
        const bool insert = m_pendingImagesInsert;
        closeDialog();
        try {
            auto doc = Document::fromImages(paths, opts);
            const std::wstring title = paths.size() == 1 ? util::fileNamePart(paths.front()) : L"Images";
            if (insert)
                insertDocumentIntoActive(std::move(doc), title);
            else
                openDocumentTab(std::move(doc), title, L"", 0);
        } catch (const std::exception& e) {
            toast(util::fromUtf8(e.what()));
        }
    }
}

void Shell::runOcr()
{
    const std::string language = m_dialog.field1.empty() ? std::string("eng") : util::wideToUtf8(m_dialog.field1);
    for (const char c : language) {
        if (!(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') && !(c >= '0' && c <= '9') && c != '_' && c != '-') {
            toast(util::format(L"\u201C%s\u201D is not a Tesseract language code (letters, digits, '_' and '-' only).",
                               m_dialog.field1.c_str()));
            return;                                   // the dialog stays open for correction
        }
    }
    Document::OcrOptions options;
    options.language = language;
    int dpi = 300;
    if (swscanf_s(m_dialog.field2.c_str(), L"%d", &dpi) == 1)
        options.dpi = std::clamp(dpi, 72, 1200);
    std::wstring folder;
    if (findOcrDataDir(util::fromUtf8(language), folder) || !m_ocrDataDir.empty())
        options.dataDir = util::wideToUtf8(folder);
    closeDialog();

    const HCURSOR arrow = LoadCursorW(nullptr, IDC_ARROW);
    auto recognize = [&](Document& source) {
        SetCursor(LoadCursorW(nullptr, IDC_WAIT));
        std::unique_ptr<Document> result;
        try {
            if (m_ocrEngine == 1) {
                Document::DirectOcrOptions direct;
                direct.language = language;
                direct.dpi = options.dpi;
                direct.dataDir = options.dataDir;
                direct.pageSegMode = ocrPsmValue(m_ocrPsm);
                result = source.ocrDocumentDirect(direct);
            } else {
                result = source.ocrDocument(options);
            }
        } catch (const std::exception&) {
            SetCursor(arrow);
            throw;
        }
        SetCursor(arrow);
        return result;
    };

    if (m_ocrMultiple) {
        int done = 0, failed = 0;
        for (const std::wstring& file : m_ocrFiles) {
            std::unique_ptr<Document> result;
            try {
                Document source;
                source.open(file);
                if (source.needsPassword()) {
                    ++failed;                        // encrypted files cannot be prompted for mid-batch
                    continue;
                }
                result = recognize(source);
            } catch (const std::exception&) {
                ++failed;
                continue;
            }
            std::wstring name = util::fileNamePart(file);
            if (util::lower(name).ends_with(L".pdf"))
                name.resize(name.size() - 4);
            std::wstring dest;
            if (!pickSavePath(dest, L"Save recognized PDF", L"*.pdf", L"pdf", name + L" (OCR).pdf"))
                continue;                            // skipped this file
            try {
                result->saveTo(dest);
                ++done;
            } catch (const std::exception&) {
                ++failed;
            }
        }
        toast(util::format(L"Recognized %d file%s.%s", done, done == 1 ? L"" : L"s",
                           failed > 0 ? util::format(L" %d could not be recognized.", failed).c_str() : L""));
        invalidate();
        return;
    }

    DocumentTab* tab = activeTab();
    if (!tab || !tab->document)
        return;
    const std::wstring title = tab->title + L" (OCR)";
    const int page = tab->page;
    std::unique_ptr<Document> result;
    try {
        result = recognize(*tab->document);
    } catch (const std::exception& e) {
        toast(util::fromUtf8(e.what()));
        return;
    }
    openDocumentTab(std::move(result), title, L"", page);
    if (DocumentTab* opened = activeTab()) {
        opened->recoveryPending = true;
        opened->recoveryDirtyTick = GetTickCount64();
    }
    toast(L"Text recognized: the searchable copy opened in a new tab. "
          L"Save it with File > Save As to keep it.");
    invalidate();
}

// Edit > Attach file (engine Document::addAttachment): pick any file, read it, attach under its name.
bool Shell::attachFileFromDisk()
{
    DocumentTab* tab = activeTab();
    if (!tab || !tab->document)
        return false;
    std::wstring path;
    if (!pickFileAny(path, L"Attach file"))
        return false;
    std::vector<uint8_t> bytes;
    if (!readAllBytes(path, bytes)) {
        toast(L"Could not read that file.");
        return false;
    }
    const std::string name = util::wideToUtf8(util::fileNamePart(path));
    const std::string mime = Document::mimeTypeForName(name);
    const bool ok = applyPageEdit(*tab, "Attach file", Document::Right::Assemble,
                                  [&](Document& doc) { doc.addAttachment(name, bytes, {}, mime); });
    if (ok)
        toast(util::format(L"Attached %s", util::fromUtf8(name).c_str()));
    return ok;
}

// ---- commands ------------------------------------------------------------------------------------

std::vector<std::wstring> Shell::pageLabels() const
{
    std::vector<std::wstring> out;
    const DocumentTab* tab = activeTab();
    if (!tab)
        return out;
    for (const std::string& l : tab->labels)
        out.push_back(util::fromUtf8(l));
    return out;
}

float Shell::tabWidth(const DocumentTab& tab)
{
    ui::Graphics& g = m_graphics;
    const float text = g.measureText(tab.title.c_str(), g.textFormat(12.5f, true, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER));
    return std::clamp(text + (tab.modified ? 68.0f : 60.0f), 120.0f, 260.0f);
}

std::vector<MenuItem> Shell::tabContextMenu(size_t index) const
{
    // menus/tab_context.rs: Close, Close other tabs, Close all, Copy path, Show in folder, Revert, Duplicate tab.
    std::vector<MenuItem> items;
    auto add = [&](const wchar_t* label, CommandId cmd, bool disabled) {
        MenuItem it;
        it.label = label;
        it.command = cmd;
        it.disabled = disabled;
        items.push_back(it);
    };
    add(L"Close", CommandId::WindowCloseTab, false);
    add(L"Close other tabs", CommandId::WindowCloseOtherTabs, m_tabs.size() < 2);
    add(L"Close all", CommandId::WindowCloseAllTabs, m_tabs.empty());
    items.push_back(MenuItem{});
    add(L"Copy path", CommandId::WindowCopyPath, m_tabs[index].path.empty());
    add(L"Show in folder", CommandId::WindowShowInFolder, m_tabs[index].path.empty());
    items.push_back(MenuItem{});
    add(L"Revert", CommandId::FileRevert, m_tabs[index].path.empty());
    add(L"Duplicate tab", CommandId::WindowDuplicateTab, m_tabs[index].path.empty());
    return items;
}

void Shell::updateTitle()
{
    if (!m_hwnd)
        return;
    std::wstring title = L"PDFbin";
    if (const DocumentTab* tab = activeTab()) {
        title = tab->title;
        if (tab->modified)
            title += L" *";
        title += L" - PDFbin";
    }
    SetWindowTextW(m_hwnd, title.c_str());
}

void Shell::activateTab(size_t index)
{
    if (index >= m_tabs.size())
        return;
    m_active = index;
    m_allToolsView = false;
    m_pages.clear(); m_thumbs.clear();
    findReset();                          // the matches belong to the document left
    updateTitle();
}

// pdfcraft `sync_dirty`: the tab's modified marker follows the document's journal against the
// last saved position. Every command that can change the document calls this afterwards.
// A tab whose base is not a file (recovery snapshot, OCR copy) counts as modified until it is
// saved, its journal notwithstanding: tabUnsaved is what the close guard asks.
bool Shell::tabUnsaved(const DocumentTab& tab) const noexcept
{
    return tab.modified || tab.unsavedBase || (tab.document && tab.document->isDirty());
}

void Shell::syncModified(DocumentTab& tab)
{
    tab.modified = tab.unsavedBase || (tab.document && tab.document->isDirty());
}

void Shell::eraseTab(size_t index)
{
    if (index >= m_tabs.size())
        return;
    const std::wstring recoveryId = m_tabs[index].recoveryId;
    m_tabs.erase(m_tabs.begin() + static_cast<std::ptrdiff_t>(index));
    // The active tab moves with the shift (a tab before it closed), or is lost at the end.
    if (m_active > index)
        --m_active;
    else if (m_active >= m_tabs.size())
        m_active = m_tabs.size();         // no active tab; hasDocument() is false
    m_pages.clear(); m_thumbs.clear();    // the caches key pages by document pointer
    // A closed tab must not be recovered: its snapshot goes, and the manifest follows suit.
    deleteRecoverySnapshot(recoveryId);
    writeRecoveryManifest();
}



// pdfcraft `sync_dirty`: the tab's modified marker follows the document's journal against the
// last saved position. Every command that can change the document calls this afterwards.
// A tab whose base is not a file (recovery snapshot, OCR copy) counts as modified until it is
// saved, its journal notwithstanding: tabUnsaved is what the close guard asks.



void Shell::closeTab(size_t index)
{
    if (index >= m_tabs.size())
        return;
    const DocumentTab& tab = m_tabs[index];
    // pdfcraft `request_close_tab`: a document with unsaved changes asks first.
    if (tabUnsaved(tab)) {
        m_pendingClose = PendingClose::CloseTab;
        m_closeTarget = index;
        m_unsavedError.clear();
        askNextUnsaved();
        return;
    }
    eraseTab(index);
    updateTitle();
    invalidate();
}

void Shell::noteTabSaved(DocumentTab& tab, const std::wstring& path)
{
    if (tab.path != path) {
        tab.path = path;                  // the engine's mark_saved made it the document's file
        tab.title = util::fileNamePart(path);
    }
    tab.modified = false;
    tab.unsavedBase = false;              // the document's file is its base now
    tab.recoveryPending = false;
    if (tab.recoverySnapshot) {           // the saved file supersedes the recovery snapshot
        deleteRecoverySnapshot(tab.recoveryId);
        tab.recoverySnapshot = false;
    }
    writeRecoveryManifest();              // the manifest's path for this tab is the saved file
    updateTitle();
}

bool Shell::pickSaveAsDestination(const DocumentTab& tab, std::wstring& choice)
{
    // IFileSaveDialog, the same OS dialog pdfcraft uses through rfd.
    IFileSaveDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
        return false;
    dialog->SetTitle(L"Save as\u2026");
    COMDLG_FILTERSPEC spec[] = { { L"PDF documents", L"*.pdf" }, { L"All files", L"*.*" } };
    dialog->SetFileTypes(static_cast<UINT>(std::size(spec)), spec);
    dialog->SetDefaultExtension(L"pdf");
    DWORD flags = 0;
    dialog->GetOptions(&flags);
    dialog->SetOptions(flags | FOS_OVERWRITEPROMPT | FOS_PATHMUSTEXIST);
    if (!tab.title.empty())
        dialog->SetFileName(tab.title.c_str());
    const size_t slash = tab.path.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {   // default to the document's own folder
        const std::wstring folder = tab.path.substr(0, slash);
        IShellItem* item = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(folder.c_str(), nullptr, IID_PPV_ARGS(&item))) && item) {
            dialog->SetFolder(item);
            item->Release();
        }
    }
    bool ok = false;
    if (SUCCEEDED(dialog->Show(m_hwnd))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item)) && item) {
            PWSTR name = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &name)) && name) {
                choice = name;
                ok = true;
                CoTaskMemFree(name);
            }
            item->Release();
        }
    }
    dialog->Release();
    return ok;
}

// pdfcraft `save_then` with the in-place target: the document goes to its own file (or the Save
// As dialog's destination when it has none); the engine writes it and keeps the undo history.
Shell::SaveResult Shell::saveTabCommit(DocumentTab& tab, bool ask)
{
    std::wstring dest = tab.path;
    if (ask || dest.empty()) {
        if (!pickSaveAsDestination(tab, dest)) {
            log::info(L"document", L"save cancelled (no destination chosen)");
            return SaveResult::Cancelled;   // the dialog was dismissed: nothing happened
        }
    }
    try {
        tab.document->saveTo(dest);          // incremental when it can be, a full rewrite otherwise
    } catch (const std::exception& e) {
        m_lastSaveError = util::fromUtf8(e.what());
        log::error(L"document", util::format(L"save failed for %s: %s", dest.c_str(), m_lastSaveError.c_str()));
        return SaveResult::Failed;
    }
    log::info(L"document", L"saved " + dest);
    noteTabSaved(tab, dest);
    return SaveResult::Saved;
}

// pdfcraft `request_revert`: the question asks, and the document goes back to the last saved
// version unless the user cancels.
void Shell::revertDocument(DocumentTab& tab)
{
    if (tab.path.empty())
        return;
    try {
        tab.document->revert();              // reopens from the file; the undo history is cleared
    } catch (const std::exception& e) {
        toast(util::fromUtf8(e.what()));
        return;
    }
    rebuildTabModel(tab);                    // annotations, bookmarks, labels, fields, layers
    tab.linksPage = -1;                      // the links load on demand again
    tab.links.clear();
    m_pages.clear(); m_thumbs.clear();
    clearSelection(tab);
    findReset();
    tab.page = 0;
    tab.modified = false;
    tab.unsavedBase = false;              // back to the file's state, snapshot and all
    tab.recoveryPending = false;
    if (tab.recoverySnapshot) {
        deleteRecoverySnapshot(tab.recoveryId);
        tab.recoverySnapshot = false;
    }
    writeRecoveryManifest();
    goToPage(0);
    updateTitle();
    invalidate();
}

void Shell::beginClose(PendingClose action, size_t target)
{
    m_pendingClose = action;
    m_closeTarget = target;
    m_unsavedError.clear();
    // Clean documents go without a word (pdfcraft `close_all`: clean ones close at once);
    // unsaved ones are asked about one at a time below.
    if (action == PendingClose::CloseAllTabs || action == PendingClose::CloseOtherTabs || action == PendingClose::Quit) {
        size_t keep = action == PendingClose::CloseOtherTabs ? m_active : SIZE_MAX;
        for (size_t i = m_tabs.size(); i-- > 0;) {
            if (i == keep)
                continue;
            const DocumentTab& tab = m_tabs[i];
            if (tabUnsaved(tab))
                continue;                    // asked about below
            eraseTab(i);
            if (keep != SIZE_MAX && i < keep)
                --keep;
        }
    }
    askNextUnsaved();
}

void Shell::askNextUnsaved()
{
    const size_t keep = m_pendingClose == PendingClose::CloseOtherTabs ? m_active : SIZE_MAX;
    for (size_t i = 0; i < m_tabs.size(); ++i) {
        if (i == keep)
            continue;
        if (m_pendingClose == PendingClose::CloseTab && i != m_closeTarget)
            continue;
        const DocumentTab& tab = m_tabs[i];
        if (!tab.document || !tabUnsaved(tab))
            continue;
        m_unsavedTab = i;
        activateTab(i);                      // the question brings the document forward
        openDialog(DialogKind::UnsavedChanges);
        return;
    }
    finishPendingClose();
}

void Shell::finishPendingClose()
{
    const PendingClose action = m_pendingClose;
    m_pendingClose = PendingClose::None;
    m_unsavedError.clear();
    updateTitle();
    if (action == PendingClose::Quit) {
        // The window was asked to close with every unsaved document dealt with: quit.
        persistSettings();
        clearRecoverySnapshots();   // a clean quit leaves nothing to recover (after persist:
                                    // it rewrites the manifest this is about to delete)
        m_running = false;
        DestroyWindow(m_hwnd);
        m_hwnd = nullptr;
        return;
    }
    invalidate();
}

void Shell::answerUnsavedChanges(int answer)
{
    // Cancel: the pending operation is abandoned, every document stays open (pdfcraft: Cancel).
    if (answer == 2) {
        m_pendingClose = PendingClose::None;
        m_unsavedError.clear();
        closeDialog();
        return;
    }
    if (m_unsavedTab >= m_tabs.size()) {     // nothing to ask about any more
        closeDialog();
        m_pendingClose = PendingClose::None;
        finishPendingClose();
        return;
    }
    DocumentTab& tab = m_tabs[m_unsavedTab];
    if (answer == 1) {                       // Save
        const SaveResult result = saveTabCommit(tab, false);
        if (result == SaveResult::Failed) {
            m_unsavedError = m_lastSaveError;   // the reason shows under the message
            invalidate();
            return;
        }
        if (result == SaveResult::Cancelled)
            return;                          // the Save As dialog was dismissed: stay in the question
    }
    // Don't Save (or Save done): the document closes as the pending operation asked.
    const size_t index = m_unsavedTab;
    closeDialog();
    eraseTab(index);
    updateTitle();
    askNextUnsaved();
}

void Shell::drawUnsavedChangesDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const bool quitting = m_pendingClose == PendingClose::Quit;
    std::wstring name;
    if (m_unsavedTab < m_tabs.size())
        name = m_tabs[m_unsavedTab].title;
    // pdfcraft `ask_close` (production): the name in the title, the consequence as the message.
    const std::wstring title = util::format(L"Save changes to \u201C%s\u201D before %s?", shortenMiddle(name, 48).c_str(),
                                            quitting ? L"quitting" : L"closing");
    const float y0 = dialogHeader(ui, m_theme, r, title.c_str(), closed);
    if (closed) {
        answerUnsavedChanges(2);   // the ✕ is Cancel
        return;
    }
    ui.text(L"Your changes will be lost if you don't save them.",
            Ui::rect(r.left + 24, y0, Ui::width(r) - 48, 24), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    float y = y0 + 34;
    if (!m_unsavedError.empty()) {           // why the last save failed (pdfcraft `reason`)
        ui.text(m_unsavedError.c_str(), Ui::rect(r.left + 24, y, Ui::width(r) - 48, 24), 12.5f, rgb(0xC42B1C), false, DWRITE_TEXT_ALIGNMENT_LEADING);
        y += 26;
    }
    // pdfcraft document_wording order: Don't Save, Cancel, Save (Save accepting, at the end).
    const float bh = 32.0f, gap = 8.0f, by = r.bottom - 52;
    const float wSave = textWidth(ui.graphics(), L"Save", 13.0f, true) + 32;
    const float wCancel = textWidth(ui.graphics(), L"Cancel", 13.0f) + 32;
    const float wDont = textWidth(ui.graphics(), L"Don't Save", 13.0f) + 32;
    float x = r.right - 24 - wSave;
    const D2D_RECT_F saveB = Ui::rect(x, by, wSave, bh);
    ui.fill(saveB, m_theme.accent, 6.0f);
    ui.text(L"Save", saveB, 13.0f, rgb(0xFFFFFF), true, DWRITE_TEXT_ALIGNMENT_CENTER);
    if (ui.clicked("dlgprimary", saveB) || m_input.enter) {
        m_input.enter = false;
        answerUnsavedChanges(1);
        return;
    }
    x -= gap + wCancel;
    const D2D_RECT_F cancelB = Ui::rect(x, by, wCancel, bh);
    if (ui.textButton("dlgcancel", L"Cancel", cancelB, 13.0f, true)) {
        answerUnsavedChanges(2);
        return;
    }
    x -= gap + wDont;
    const D2D_RECT_F dontB = Ui::rect(x, by, wDont, bh);
    if (ui.textButton("dlgdontsave", L"Don't Save", dontB, 13.0f, true))
        answerUnsavedChanges(0);
}

void Shell::drawRevertConfirmDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    std::wstring name;
    if (m_revertTab < m_tabs.size())
        name = m_tabs[m_revertTab].title;
    // pdfcraft `unsaved_reverting`: Revert (accepting) and Cancel; the title stays unsaved_title.
    const float y0 = dialogHeader(ui, m_theme, r, L"Unsaved changes", closed);
    if (closed) {
        closeDialog();
        return;
    }
    const std::wstring message = util::format(L"Revert \u201C%s\u201D to the last saved version? Your changes will be lost.", shortenMiddle(name, 48).c_str());
    ui.text(message.c_str(), Ui::rect(r.left + 24, y0, Ui::width(r) - 48, 54), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    const int button = dialogButtons(ui, m_theme, r, L"Revert", L"Cancel");
    if (button == 1 || m_input.enter) {
        m_input.enter = false;
        if (m_revertTab < m_tabs.size())
            revertDocument(m_tabs[m_revertTab]);
        closeDialog();
        return;
    }
    if (button == 2)
        closeDialog();
}

// A ready-made document as a new tab (an OCR copy, a recovered snapshot): openPath's tail
// without the file, the recents, or the history write - callers that restore several tabs at
// start-up write the recovery manifest (and history) once, after the last one.
void Shell::openDocumentTab(std::unique_ptr<Document> doc, const std::wstring& title, const std::wstring& path, int page)
{
    if (!doc)
        return;
    log::info(L"document", util::format(L"opened document tab '%s' (%s, %d pages)", title.c_str(),
                                        path.empty() ? L"no file" : path.c_str(), doc->pageCount()));
    DocumentTab tab;
    tab.path = path;
    tab.title = title;
    tab.document = std::move(doc);
    tab.unsavedBase = path.empty();        // a copy with no file counts as modified until saved
    tab.modified = tab.unsavedBase;
    const bool needsPassword = tab.document->needsPassword();
    assignRecoveryId(tab);
    rebuildTabModel(tab);
    m_tabs.push_back(std::move(tab));
    m_active = m_tabs.size() - 1;
    m_allToolsView = false;
    if (DocumentTab* opened = activeTab()) {
        applyOpenDefaults(*opened);
        if (opened->document)
            opened->document->setJavaScriptEnabled(m_settings.documentJavaScript);
        if (m_settings.defaultZoom == 1)
            runCommand(CommandId::ViewFitOnePage);
    }
    updateTitle();
    goToPage(page);
    if (needsPassword) {
        m_dialog.pendingPath = path;
        openDialog(DialogKind::Password);
    }
    invalidate();
}

void Shell::openPath(const std::wstring& path)
{
    log::info(L"document", L"opening " + path);
    auto doc = std::make_unique<Document>();
    try {
        doc->open(path);
    } catch (const std::exception& e) {
        log::error(L"document", util::format(L"open failed for %s: %s", path.c_str(),
                                             util::fromUtf8(e.what()).c_str()));
        MessageBoxW(m_hwnd, util::fromUtf8(e.what()).c_str(), L"PDFbin could not open the file", MB_OK | MB_ICONERROR);
        return;
    }
    DocumentTab tab;
    tab.path = path;
    tab.title = util::fileNamePart(path);
    tab.document = std::move(doc);
    const bool needsPassword = tab.document->needsPassword();
    assignRecoveryId(tab);
    rebuildTabModel(tab);
    // Preferences > General: "Open files in a new tab" - off replaces the current tab.
    const bool replace = !m_settings.openInNewTab && m_active < m_tabs.size() && m_tabs[m_active].document;
    if (replace) {
        const std::wstring replacedId = m_tabs[m_active].recoveryId;
        m_pages.clear(); m_thumbs.clear();                       // the cache keys pages by document pointer
        m_tabs[m_active] = std::move(tab);
        deleteRecoverySnapshot(replacedId);                      // the replaced tab is gone, snapshot too
    } else {
        m_tabs.push_back(std::move(tab));
        m_active = m_tabs.size() - 1;
    }
    m_allToolsView = false;
    if (DocumentTab* opened = activeTab()) {
        applyOpenDefaults(*opened);
        if (opened->document)
            opened->document->setJavaScriptEnabled(m_settings.documentJavaScript);
        if (m_settings.defaultZoom == 1)
            runCommand(CommandId::ViewFitOnePage);
    }
    // Recent files: most recent first, unique, capped at 10.
    auto& recent = m_recentFiles;
    recent.erase(std::remove(recent.begin(), recent.end(), path), recent.end());
    recent.insert(recent.begin(), path);
    if (recent.size() > 10)
        recent.resize(10);
    persistSettings();                              // the history survives a crash or a kill
    if (const DocumentTab* opened = activeTab(); opened && opened->document)
        log::info(L"document", util::format(L"opened %s (%d pages, password=%s)", path.c_str(),
                                            opened->document->pageCount(), needsPassword ? L"yes" : L"no"));
    updateTitle();
    goToPage(0);
    if (needsPassword) {
        m_dialog.pendingPath = path;
        openDialog(DialogKind::Password);
    }
    // pdfcraft opens the Comments panel beside the first document (showcase screenshot).
    if (!m_tabs.empty() && !activeTab()->annotations.empty())
        showPanel(RightPanelKind::Comments);
    invalidate();
}

// Register (or remove) PDFbin as this user's handler for .pdf files (per-user registry keys;
// Windows 10/11 then offers PDFbin in "Open with" and honours the .pdf association).
void Shell::setDefaultPdfHandler(bool on)
{
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const std::wstring cmd = L"\"" + std::wstring(exe) + L"\" \"%1\"";
    const HKEY hkcu = HKEY_CURRENT_USER;
    auto setStr = [&](const wchar_t* sub, const wchar_t* value, const std::wstring& data) {
        HKEY k = nullptr;
        if (RegCreateKeyExW(hkcu, sub, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
            RegSetValueExW(k, value, 0, REG_SZ, reinterpret_cast<const BYTE*>(data.c_str()),
                           static_cast<DWORD>((data.size() + 1) * sizeof(wchar_t)));
            RegCloseKey(k);
        }
    };
    if (on) {
        setStr(L"Software\\Classes\\.pdf", nullptr, L"PDFbin");
        setStr(L"Software\\Classes\\PDFbin\\shell\\open\\command", nullptr, cmd);
        setStr(L"Software\\Classes\\PDFbin\\DefaultIcon", nullptr, std::wstring(exe) + L",0");
        setStr(L"Software\\Classes\\Applications\\PDFbin.exe\\shell\\open\\command", nullptr, cmd);
        setStr(L"Software\\PDFbin\\Capabilities\\FileAssociations", L".pdf", L"PDFbin");
        setStr(L"Software\\RegisteredApplications", L"PDFbin", L"Software\\PDFbin\\Capabilities");
    } else {
        RegDeleteTreeW(hkcu, L"Software\\Classes\\PDFbin");
        RegDeleteTreeW(hkcu, L"Software\\Classes\\Applications\\PDFbin.exe");
        RegDeleteTreeW(hkcu, L"Software\\PDFbin");
        HKEY ra = nullptr;
        if (RegOpenKeyExW(hkcu, L"Software\\RegisteredApplications", 0, KEY_SET_VALUE, &ra) == ERROR_SUCCESS) {
            RegDeleteValueW(ra, L"PDFbin");
            RegCloseKey(ra);
        }
        HKEY k = nullptr;
        if (RegOpenKeyExW(hkcu, L"Software\\Classes\\.pdf", 0, KEY_SET_VALUE, &k) == ERROR_SUCCESS) {
            RegDeleteValueW(k, nullptr);   // drop our "PDFbin" default; Windows falls back to its own
            RegCloseKey(k);
        }
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    toast(on ? L"PDFbin is registered as a PDF handler for this user."
             : L"PDFbin's PDF handler registration was removed.");
}

void Shell::openFile()
{
    // The same OS dialog pdfcraft uses through rfd: IFileOpenDialog.
    IFileOpenDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
        return;
    DWORD flags = 0;
    dialog->GetOptions(&flags);
    dialog->SetOptions(flags | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST);
    COMDLG_FILTERSPEC spec[] = { { L"PDF documents", L"*.pdf" }, { L"All files", L"*.*" } };
    dialog->SetFileTypes(static_cast<UINT>(std::size(spec)), spec);
    dialog->SetTitle(L"Open");
    const wchar_t* last = m_recentFiles.empty() ? nullptr : m_recentFiles.front().c_str();
    if (last) {
        const size_t slash = m_recentFiles.front().find_last_of(L"\\/");
        if (slash != std::wstring::npos) {
            const std::wstring folder = m_recentFiles.front().substr(0, slash);
            IShellItem* item = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName(folder.c_str(), nullptr, IID_PPV_ARGS(&item))) && item) {
                dialog->SetFolder(item);
                item->Release();
            }
        }
    }
    const HRESULT hr = dialog->Show(m_hwnd);
    if (SUCCEEDED(hr)) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item)) && item) {
            PWSTR name = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &name)) && name) {
                openPath(name);
                CoTaskMemFree(name);
            }
            item->Release();
        }
    }
    dialog->Release();
}

void Shell::showPanel(RightPanelKind kind)
{
    if (m_rightPanel == kind && m_rightPanelOpen) {
        m_rightPanelOpen = false;        // toggling the same panel closes it
        return;
    }
    m_rightPanel = kind;
    m_rightPanelOpen = true;
    m_rightPanelScroll = 0.0f;
    invalidate();
}

void Shell::setMode(Mode mode)
{
    m_mode = mode;
    if (mode == Mode::Read) {
        m_findOpen = false;
    }
    m_allToolsView = false;
    invalidate();
}

void Shell::cycleTheme() noexcept
{
    // System -> Light -> Dark -> Black -> System (app/settings.rs, + Black). applyTheme runs on the next frame.
    switch (m_themeChoice) {
    case ThemeChoice::System: m_themeChoice = ThemeChoice::Light; break;
    case ThemeChoice::Light:  m_themeChoice = ThemeChoice::Dark; break;
    case ThemeChoice::Dark:   m_themeChoice = ThemeChoice::Black; break;
    case ThemeChoice::Black:  m_themeChoice = ThemeChoice::System; break;
    }
    m_themeDirty = true;
}

// ---- menu rows: checked and enabled (pdfcraft commands/catalog.rs `checked` / `enabled`) ---------------

bool Shell::commandNeedsDocument(CommandId id) const noexcept
{
    // pdfcraft's `Needs`: Document (the view, the pages, finding, the tools over a page),
    // Copying, Modification, Assembly, Annotate and TwoPageView all need a document open.
    switch (id) {
        case CommandId::FileSave: case CommandId::FileSaveAs: case CommandId::FileRevert:
    case CommandId::FileClose: case CommandId::FileCloseAll: case CommandId::FileProperties:
    case CommandId::FileWordCount: case CommandId::FilePrint: case CommandId::EditUndo:
    case CommandId::EditRedo: case CommandId::EditCopy: case CommandId::EditCopyComment:
    case CommandId::EditPasteComment: case CommandId::EditFind: case CommandId::EditReplace:
    case CommandId::EditAdvancedSearch: case CommandId::EditColumnSelect: case CommandId::EditSnapshot:
    case CommandId::EditAttach: case CommandId::EditClearForm: case CommandId::ViewZoomFitVisible:
    case CommandId::ViewZoomMarquee: case CommandId::ViewRotateCw: case CommandId::ViewRotateCcw:
    case CommandId::ViewZoomActualSize: case CommandId::ViewZoomPageLevel: case CommandId::ViewZoomFitWidth:
    case CommandId::ViewZoomFitHeight: case CommandId::ViewFirstPage: case CommandId::ViewLastPage:
    case CommandId::ViewBookmarks: case CommandId::ViewFocusPageInput: case CommandId::ViewDisplaySingle:
    case CommandId::ViewDisplayTwoUp: case CommandId::ViewDisplayContinuous: case CommandId::ViewDisplayGaps:
    case CommandId::ViewDisplayCover: case CommandId::ViewFitWidthScrolling: case CommandId::ViewFitOnePage:
    case CommandId::ViewPageThumbnails: case CommandId::ViewSplit: case CommandId::ViewCommentsList:
    case CommandId::ViewFormFields: case CommandId::ViewDockReset: case CommandId::ViewNextPage:
    case CommandId::ViewPreviousPage: case CommandId::ViewZoomIn: case CommandId::ViewZoomOut:
    case CommandId::ViewFitToggle: case CommandId::PagesOrganize: case CommandId::PagesInsertBlank:
    case CommandId::PagesInsert: case CommandId::PagesReplace: case CommandId::PagesExtract:
    case CommandId::PagesSplit: case CommandId::PagesDuplicate: case CommandId::PagesDelete:
    case CommandId::PagesRotate: case CommandId::PagesRotateBack: case CommandId::PagesRotateDialog:
    case CommandId::PagesReverse: case CommandId::PagesCrop: case CommandId::PagesBoxes:
    case CommandId::PagesNumber: case CommandId::PagesLabels: case CommandId::PagesProperties: case CommandId::PagesBookmarkAdd:
    case CommandId::PagesBookmarkFromStructure: case CommandId::PagesBookmarkFromTextStyles: case CommandId::SignChangeSignature:
    case CommandId::SignChangeInitials: case CommandId::SignRemoveSignature: case CommandId::SignRemoveInitials:
    case CommandId::SignDigital: case CommandId::SignCertify: case CommandId::SignCertifyInvisible:
    case CommandId::SignAddField: case CommandId::SignValidate: case CommandId::SignPanel:
    case CommandId::ToolSelect: case CommandId::ToolHand: case CommandId::ToolEditText:
    case CommandId::EditHeaderFooter: case CommandId::EditWatermark: case CommandId::EditBackground:
    case CommandId::EditBates: case CommandId::ViewAttachments: case CommandId::ViewLayers:
    case CommandId::ViewSignatures: case CommandId::ViewTags: case CommandId::EditCreateLinks: case CommandId::EditRemoveLinks:
    case CommandId::ToolComment: case CommandId::ToolHighlightMark: case CommandId::ToolDrawRect:
    case CommandId::ToolDrawOval: case CommandId::ToolDrawLine: case CommandId::ToolDrawArrow:
    case CommandId::ToolDrawInk: case CommandId::ToolFreeText: case CommandId::AnnotFlatten:
    case CommandId::AnnotExportXfdf: case CommandId::AnnotImportXfdf: case CommandId::AnnotSummary:
    case CommandId::RedactMarkText: case CommandId::RedactApply: case CommandId::RedactClear:
    case CommandId::RedactSanitize: case CommandId::RedactRemoveHidden: case CommandId::RedactAudit:
    case CommandId::ScanRecognize: case CommandId::ScanEnhanceScanned: case CommandId::ScanOcrVerify: case CommandId::ExportPng:
    case CommandId::ExportJpeg: case CommandId::ExportAllImages: case CommandId::ExportText:
    case CommandId::ExportMarkdown: case CommandId::ExportRtf: case CommandId::ExportDocx:
    case CommandId::ExportOdt: case CommandId::ExportXhtml: case CommandId::ExportHtml:
    case CommandId::ExportSvg: case CommandId::ExportPs: case CommandId::ExportPptx:
    case CommandId::ProtectPassword: case CommandId::ProtectRemove: case CommandId::ProtectUnlockOwner:
    case CommandId::OptimizeReduce: case CommandId::OptimizeAdvanced: case CommandId::EditAddImage:
    case CommandId::EditAddLink: case CommandId::EditRecolorText: case CommandId::EditCopyAllText:
    case CommandId::EditSaveImage: case CommandId::FillSignText: case CommandId::FillSignCheck:
    case CommandId::FillSignCross: case CommandId::FillSignDot: case CommandId::FillSignLine:
    case CommandId::FillSignDate: case CommandId::FillSignSignature: case CommandId::FillSignInitials:
    case CommandId::ToolDrawCloud: case CommandId::ToolStamp: case CommandId::ToolRedactMark:
    case CommandId::FormAddText: case CommandId::FormAddCheck: case CommandId::FormAddRadio:
    case CommandId::FormAddCombo: case CommandId::FormAddList: case CommandId::FormAddButton:
    case CommandId::FormAddImage: case CommandId::FormAddDate: case CommandId::FormImportData:
    case CommandId::FormExportData: case CommandId::FormFlatten: case CommandId::FormDetect:
    case CommandId::FormTabRow: case CommandId::FormTabColumn: case CommandId::FormTabStructure:
    case CommandId::FormCalcOrder: case CommandId::FormFieldProps: case CommandId::FormXfaInfo:
    case CommandId::MeasureDistance: case CommandId::MeasurePerimeter: case CommandId::MeasureArea:
    case CommandId::MeasureAngle: case CommandId::MeasureRadius: case CommandId::MeasureDiameter:
    case CommandId::MeasureScale: case CommandId::MeasureExport: case CommandId::MeasureInfo:
    case CommandId::PdfACheck: case CommandId::PdfAConvert: case CommandId::PdfARemoveId:
    case CommandId::PdfXRemoveId: case CommandId::PrinterMarksAdd: case CommandId::PrinterMarksRemove:
    case CommandId::PrintReadiness: case CommandId::ConvertCmyk: case CommandId::FixHairlines:
    case CommandId::ImposeBooklet: case CommandId::ImposeNUp: case CommandId::CompareFiles:
    case CommandId::SpaceAudit: case CommandId::JavaScriptConsole: case CommandId::DocScripts:
    case CommandId::Autotag: case CommandId::TagFields: case CommandId::AccessibilityCheck:
    case CommandId::UntaggedCount: case CommandId::ReadingOptions: case CommandId::SetAltText:
    case CommandId::TagsReport: case CommandId::Annots3d: case CommandId::SignClear:
    case CommandId::PagesMove: case CommandId::InitialViewEdit: case CommandId::BookmarksExport:
    case CommandId::BookmarksImport: case CommandId::RedactProperties: case CommandId::CombineFile:
    case CommandId::PagesToggle: case CommandId::BookmarksToggle:
        return true;
    default:
        return false;
    }
}
void Shell::decorateMenuItem(ui::MenuItem& it)
{
    // pdfcraft catalog.rs: a toggle or radio row shows its state; a row that needs a document is
    // off without one, and Previous / Next view are off with nothing to go back or forward to.
    if (!it.label || it.command == CommandId::None) {
        for (ui::MenuItem& child : it.submenu)
            decorateMenuItem(child);
        return;
    }
    const DocumentTab* tab = hasDocument() ? &m_tabs[m_active] : nullptr;
    const bool doc = tab && tab->document && tab->document->isOpen();
    switch (it.command) {
    case CommandId::ViewDisplaySingle:    it.checked = doc && tab->display == layout::Display::Single; break;
    case CommandId::ViewDisplayTwoUp:     it.checked = doc && tab->display == layout::Display::TwoUp; break;
    case CommandId::ViewDisplayContinuous: it.checked = doc && tab->continuous; break;
    case CommandId::ViewDisplayGaps:      it.checked = doc && tab->pageGaps; break;
    case CommandId::ViewDisplayCover:     it.checked = doc && tab->cover; break;
    case CommandId::ViewFullScreen:       it.checked = m_fullScreen; break;
    case CommandId::ViewReadMode:         it.checked = m_mode == Mode::Read; break;
    case CommandId::ViewRightPanel:       it.checked = m_rightPanelOpen; break;
    case CommandId::ViewToolsPane:        it.checked = m_toolsPaneOpen; break;
    case CommandId::ViewSplit:            it.checked = m_splitView; break;
    case CommandId::ViewThemeSystem:      it.checked = m_themeChoice == ThemeChoice::System; break;
    case CommandId::ViewThemeLight:       it.checked = m_themeChoice == ThemeChoice::Light; break;
    case CommandId::ViewThemeDark:        it.checked = m_themeChoice == ThemeChoice::Dark; break;
    case CommandId::ViewThemeBlack:       it.checked = m_themeChoice == ThemeChoice::Black; break;
    case CommandId::ViewBookmarks:        it.checked = m_rightPanelOpen && m_rightPanel == RightPanelKind::Bookmarks; break;
    case CommandId::ViewPageThumbnails:   it.checked = m_rightPanelOpen && m_rightPanel == RightPanelKind::Pages; break;
    case CommandId::ViewCommentsList:     it.checked = m_rightPanelOpen && m_rightPanel == RightPanelKind::Comments; break;
    case CommandId::ViewFormFields:       it.checked = m_rightPanelOpen && m_rightPanel == RightPanelKind::Fields; break;
    case CommandId::ViewTags:             it.checked = m_rightPanelOpen && m_rightPanel == RightPanelKind::Tags; break;
    case CommandId::Annots3d:           it.checked = m_rightPanelOpen && m_rightPanel == RightPanelKind::Models3d; break;
    case CommandId::MeasureSnap:          it.checked = m_measureSnapOn; break;
    default: break;
    }
    if (commandNeedsDocument(it.command) && !doc)
        it.disabled = true;
    if (doc && (it.command == CommandId::ProtectRemove || it.command == CommandId::ProtectUnlockOwner)) {
        const auto sec = tab->document->security();   // nothing to remove/unlock when unprotected
        if (sec.method.empty() && !sec.pending)
            it.disabled = true;
    }
    if (it.command == CommandId::EditUndo) {
        it.disabled = !doc || !tab->document->canUndo();
        if (doc && tab->document->canUndo()) {
            const std::string step = tab->document->undoLabel();
            if (!step.empty())
                it.dynamicLabel = L"Undo " + util::fromUtf8(step);
        }
    }
    if (it.command == CommandId::EditRedo) {
        it.disabled = !doc || !tab->document->canRedo();
        if (doc && tab->document->canRedo()) {
            const std::string step = tab->document->redoLabel();
            if (!step.empty())
                it.dynamicLabel = L"Redo " + util::fromUtf8(step);
        }
    }
    if (it.command == CommandId::FileRevert)
        it.disabled = !doc || tab->path.empty();
    if (it.command == CommandId::ViewPreviousView)
        it.disabled = !doc || tab->back.empty();
    if (it.command == CommandId::ViewNextView)
        it.disabled = !doc || tab->forward.empty();
    for (ui::MenuItem& child : it.submenu)
        decorateMenuItem(child);
}

// Runs one pdfcraft `organize` page edit (rotate / delete / duplicate / insert blank / reverse)
// as a single undo step, then refreshes every cached view of the document the way Undo / Redo
// does. Returns false when the engine refused (the error is toasted).
bool Shell::applyPageEdit(DocumentTab& tab, const char* label, Document::Right right, const std::function<void(Document&)>& fn)
{
    if (!tab.document)
        return false;
    try {
        tab.document->runEdit(label, right, [&] { fn(*tab.document); });
    } catch (const std::exception& e) {
        toast(util::fromUtf8(e.what()));
        return false;
    }
    m_pages.clear(); m_thumbs.clear();   // the pages changed
    rebuildTabModel(tab);                // annotations, bookmarks, labels, fields, layers
    tab.linksPage = -1;
    tab.links.clear();
    tab.annotsPage = -1;
    tab.annots.clear();
    clearSelection(tab);
    findReset();
    if (tab.document->pageCount() > 0 && tab.page >= tab.document->pageCount())
        tab.page = tab.document->pageCount() - 1;
    syncModified(tab);
    markRecoveryPending(tab);   // the edit is crash-recoverable once the snapshot flushes
    updateTitle();
    if (!m_keepAnnotSel)
        clearAnnotSelection();
    return true;
}

void Shell::runCommand(CommandId command)
{
    log::info(L"command", L"id=" + std::to_wstring(static_cast<uint32_t>(command)));
    switch (command) {
    case CommandId::FileOpen:
        openFile();
        break;
    case CommandId::FileClose:
        if (hasDocument())
            closeTab(m_active);
        break;
    case CommandId::FileSave:
    case CommandId::FileSaveAs: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        // pdfcraft commands.rs file.save / file.save_as: Save goes to the document's file
        // (Save As when it has none, or when asked); the result toast names the file.
        switch (saveTabCommit(*tab, command == CommandId::FileSaveAs)) {
        case SaveResult::Saved:
            toast(util::format(L"Saved %s", tab->title.c_str()));
            break;
        case SaveResult::Failed:
            toast(util::format(L"Couldn't save %s: %s", tab->title.c_str(), m_lastSaveError.c_str()));
            break;
        case SaveResult::Cancelled:
            break;                          // the Save As dialog was dismissed
        }
        break;
    }
    case CommandId::FileCloseAll:
        // pdfcraft File > Close all: clean documents close at once, unsaved ones ask.
        beginClose(PendingClose::CloseAllTabs);
        break;
    case CommandId::FileProperties: {
        if (DocumentTab* tab = activeTab(); tab && tab->document) {
            Document& d = *tab->document;
            m_propTitle = util::fromUtf8(d.info("Title"));
            m_propAuthor = util::fromUtf8(d.info("Author"));
            m_propSubject = util::fromUtf8(d.info("Subject"));
            m_propKeywords = util::fromUtf8(d.info("Keywords"));
            m_propCreator = util::fromUtf8(d.info("Creator"));
            m_propProducer = util::fromUtf8(d.info("Producer"));
            m_propCustomKey.clear();
            m_propCustomVal.clear();
            m_propScroll = 0.0f;
        }
        openDialog(DialogKind::Properties);
        break;
    }
    case CommandId::EditPreferences:
        openDialog(DialogKind::Preferences);
        break;
    case CommandId::EditUndo:
    case CommandId::EditRedo:
        if (DocumentTab* tab = activeTab(); tab && tab->document) {
            const bool redo = command == CommandId::EditRedo;
            if (redo ? tab->document->canRedo() : tab->document->canUndo()) {
                redo ? tab->document->redo() : tab->document->undo();
                m_pages.clear(); m_thumbs.clear();   // the pages changed
                rebuildTabModel(*tab);               // annotations, bookmarks, labels, fields, layers
                tab->linksPage = -1;
                tab->links.clear();
                tab->annotsPage = -1;
                tab->annots.clear();
                clearAnnotSelection();
                clearSelection(*tab);
                findReset();
                syncModified(*tab);
                markRecoveryPending(*tab);
                updateTitle();
            }
        }
        break;
    case CommandId::EditFind:
        m_findOpen = true;
        m_findReplaceExpanded = false;
        m_ui->blur();
        m_ui->focus("find");
        break;
    case CommandId::EditReplace:
        m_findOpen = true;
        m_findReplaceExpanded = true;
        m_ui->blur();
        m_ui->focus("find");
        break;
    case CommandId::ViewPalette:
        openPalette(std::wstring());
        break;
    case CommandId::ViewNextPage:
        stepPage(true);
        break;
    case CommandId::ViewPreviousPage:
        stepPage(false);
        break;
    case CommandId::ViewFirstPage:
        goToPage(0);
        break;
    case CommandId::ViewLastPage:
        // pdfcraft `go_to_end`: the last page, scrolled to its bottom as far as the view goes.
        if (DocumentTab* tab = activeTab()) {
            const int last = std::max(0, tab->document->pageCount() - 1);
            goToPage(last);
            tab->goToBottom = true;
        }
        break;
    case CommandId::ViewPreviousView:
        viewHistory(false);
        break;
    case CommandId::ViewNextView:
        viewHistory(true);
        break;
    case CommandId::ViewZoomIn:
        zoomStep(true);
        break;
    case CommandId::ViewZoomOut:
        zoomStep(false);
        break;
    case CommandId::ViewZoomActualSize:
        setZoomPercent(100.0f);
        break;
    case CommandId::ViewZoomPageLevel:
        if (DocumentTab* tab = activeTab())
            tab->fit = layout::Fit::Page;
        break;
    case CommandId::ViewZoomFitWidth:
        if (DocumentTab* tab = activeTab())
            tab->fit = layout::Fit::Width;
        break;
    case CommandId::ViewZoomFitHeight:
        if (DocumentTab* tab = activeTab())
            tab->fit = layout::Fit::Height;
        break;
    case CommandId::ViewZoomFitVisible:
        fitVisible();
        break;
    case CommandId::ViewFitToggle:
        // pdfcraft `view.fit_toggle`: Fit to width and Zoom to page level alternate.
        if (DocumentTab* tab = activeTab())
            tab->fit = tab->fit == layout::Fit::Page ? layout::Fit::Width : layout::Fit::Page;
        break;
    case CommandId::ViewFitWidthScrolling:
    case CommandId::ViewFitOnePage:
        // "Fit one full page shows a single page on its own; fit width scrolls it" (pdfcraft commands.rs).
        if (DocumentTab* tab = activeTab()) {
            const bool onePage = command == CommandId::ViewFitOnePage;
            tab->display = layout::Display::Single;
            tab->continuous = !onePage;
            tab->fit = onePage ? layout::Fit::Page : layout::Fit::Width;
            scrollToPage(*tab, tab->page);
        }
        break;
    case CommandId::ViewRotateCw:
        if (DocumentTab* tab = activeTab())
            tab->rotation = (tab->rotation + 90) % 360;
        m_pages.clear(); m_thumbs.clear();
        break;
    case CommandId::ViewRotateCcw:
        if (DocumentTab* tab = activeTab())
            tab->rotation = (tab->rotation + 270) % 360;
        m_pages.clear(); m_thumbs.clear();
        break;
    case CommandId::ViewFocusPageInput:
        m_ui->focus("page");
        break;
    case CommandId::ViewDisplaySingle:
    case CommandId::ViewDisplayTwoUp:
        // "Single page" / "Two-page view" set the display; continuous scrolling is its own toggle.
        if (DocumentTab* tab = activeTab()) {
            tab->display = command == CommandId::ViewDisplaySingle ? layout::Display::Single : layout::Display::TwoUp;
            scrollToPage(*tab, tab->page);
        }
        break;
    case CommandId::ViewDisplayContinuous:
        if (DocumentTab* tab = activeTab()) {
            tab->continuous = !tab->continuous;
            scrollToPage(*tab, tab->page);
        }
        break;
    case CommandId::ViewDisplayCover:
        if (DocumentTab* tab = activeTab()) {
            tab->cover = !tab->cover;
            scrollToPage(*tab, tab->page);
        }
        break;
    case CommandId::ViewDisplayGaps:
        if (DocumentTab* tab = activeTab())
            tab->pageGaps = !tab->pageGaps;
        break;
    case CommandId::ViewThemeSystem: setTheme(ThemeChoice::System); settingsChanged(); break;
    case CommandId::ViewThemeLight: setTheme(ThemeChoice::Light); settingsChanged(); break;
    case CommandId::ViewThemeDark: setTheme(ThemeChoice::Dark); settingsChanged(); break;
    case CommandId::ViewThemeBlack: setTheme(ThemeChoice::Black); settingsChanged(); break;
    case CommandId::WindowMinimize:
        ReleaseCapture();
        PostMessageW(m_hwnd, WM_SYSCOMMAND, SC_MINIMIZE, 0);
        break;
    case CommandId::WindowMaximize: {
        WINDOWPLACEMENT pl{ sizeof(WINDOWPLACEMENT) };
        GetWindowPlacement(m_hwnd, &pl);
        ReleaseCapture();
        PostMessageW(m_hwnd, WM_SYSCOMMAND, pl.showCmd == SW_SHOWMAXIMIZED ? SC_RESTORE : SC_MAXIMIZE, 0);
        break;
    }
    case CommandId::WindowClose:
    case CommandId::FileExit:
        PostMessageW(m_hwnd, WM_CLOSE, 0, 0);
        break;
    case CommandId::ViewSidePanel:
        m_allToolsView = false;
        m_toolsPaneOpen = true;
        m_selectedGroup = -1;
        break;
    case CommandId::ViewToolsPane:
        m_toolsPaneOpen = !m_toolsPaneOpen;
        break;
    case CommandId::ViewSplit: {
        if (m_splitView) {
            m_splitView = false;
            m_splitDoc = nullptr;
        } else if (m_tabs.size() < 2) {
            toast(L"Open a second document to split the view.");
        } else {
            m_splitView = true;
            m_splitDoc = nullptr;    // ensureSplitTab picks the next tab
            ensureSplitTab();
            if (!m_splitView)
                toast(L"Open a second document to split the view.");
        }
        invalidate();
        break;
    }
    case CommandId::ViewCommentsList:
        showPanel(RightPanelKind::Comments);
        break;
    case CommandId::ViewBookmarks:
        showPanel(RightPanelKind::Bookmarks);
        break;
    case CommandId::ViewRightPanel:
        // pdfcraft `view.side_panel`: the right panel's toggle (Comments when none was chosen).
        if (m_rightPanelOpen)
            m_rightPanelOpen = false;
        else
            showPanel(m_rightPanel == RightPanelKind::None ? RightPanelKind::Comments : m_rightPanel);
        break;
    case CommandId::ViewPageThumbnails:
        showPanel(RightPanelKind::Pages);           // the Pages panel: page thumbnails
        break;
    case CommandId::ViewFormFields:
        showPanel(RightPanelKind::Fields);
        break;
    case CommandId::ViewDockReset:
        m_toolsPaneOpen = true;
        m_toolsPaneWidth = kToolsPaneWidth;
        m_rightPanelOpen = false;
        m_rightPanelWidth = kRightPanelWidth;
        m_railOnRight = true;
        break;
    case CommandId::ViewFullScreen: {
        if (!m_fullScreen) {
            m_wasMaximizedBeforeFullScreen = false;
            GetWindowRect(m_hwnd, &m_restoreRect);
            HMONITOR monitor = MonitorFromWindow(m_hwnd, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{ sizeof(MONITORINFO) };
            GetMonitorInfoW(monitor, &mi);
            SetWindowPos(m_hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                         mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
            m_fullScreen = true;
            m_presentPage = -1;              // the presenter settles on the shown page
            m_presentShownAtMs = 0;
            m_presentAdvancedAtMs = 0;
            m_turnFromPage = -1;
            m_turnFrame = {};
            m_turnBitmap.Reset();
            m_turnBitmapPage = -1;
            m_presentPendingAtMs = 0;
            if (m_pointerHidden) {
                m_pointerHidden = false;
                ShowCursor(TRUE);
            }
        } else {
            SetWindowPos(m_hwnd, nullptr, m_restoreRect.left, m_restoreRect.top, m_restoreRect.right - m_restoreRect.left,
                         m_restoreRect.bottom - m_restoreRect.top, SWP_FRAMECHANGED | SWP_NOZORDER);
            m_fullScreen = false;
            m_presentPage = -1;              // leaving full screen stops the presenter
            m_presentShownAtMs = 0;
            m_presentAdvancedAtMs = 0;
            m_turnFromPage = -1;
            m_turnFrame = {};
            m_turnBitmap.Reset();
            m_turnBitmapPage = -1;
            m_presentPendingAtMs = 0;
            if (m_pointerHidden) {
                m_pointerHidden = false;
                ShowCursor(TRUE);
            }
        }
        break;
    }
    case CommandId::ViewReadMode:
        setMode(m_mode == Mode::Read ? Mode::AllTools : Mode::Read);
        break;
    case CommandId::WindowNextTab:
        if (m_tabs.size() > 1)
            activateTab((m_active + 1) % m_tabs.size());
        break;
    case CommandId::WindowPreviousTab:
        if (m_tabs.size() > 1)
            activateTab((m_active + m_tabs.size() - 1) % m_tabs.size());
        break;
    case CommandId::ToolSelect:
        m_tool = Tool::Select;
        break;
    case CommandId::ToolEditText:
        m_tool = Tool::EditText;   // pdfcraft's Edit-text mode: click places text, images select/move/delete
        break;
    case CommandId::ToolComment:        m_tool = Tool::Comment; break;       // sticky note at a click
    case CommandId::ToolHighlightMark:  m_tool = Tool::Highlight; break;     // drag over text highlights it
    case CommandId::ToolDrawRect:       m_tool = Tool::DrawRect; break;
    case CommandId::ToolDrawOval:       m_tool = Tool::DrawOval; break;
    case CommandId::ToolDrawLine:       m_tool = Tool::DrawLine; break;
    case CommandId::ToolDrawArrow:      m_tool = Tool::DrawArrow; break;
    case CommandId::ToolDrawInk:        m_tool = Tool::DrawInk; break;       // freehand
    case CommandId::ToolFreeText:       m_tool = Tool::FreeText; break;      // text box at a click
    case CommandId::RedactMarkText:
        // Mark every occurrence of the find-bar text as a redaction (pdfcraft redact find).
        if (DocumentTab* tab = activeTab(); tab && tab->document && !m_findText.empty()) {
            const std::string needle = util::wideToUtf8(m_findText);
            const bool cs = m_findCaseSensitive;
            int n = 0;
            applyPageEdit(*tab, "Mark for redaction", Document::Right::Annotate,
                          [&](Document& doc) { n = doc.markRedactionsForText(needle, cs); });
            toast(util::format(L"Marked %d match%s for redaction.", n, n == 1 ? L"" : L"es"));
            rebuildTabModel(*tab);
        }
        break;
    case CommandId::RedactApply:
    case CommandId::RedactProperties:
        // Both open the options dialog (images / line art / black boxes / remove text);
        // the redactions are applied from there, with the chosen options.
        if (hasDocument())
            openDialog(DialogKind::RedactOptionsD);
        break;
    case CommandId::RedactClear:
        if (DocumentTab* tab = activeTab(); tab && tab->document)
            if (applyPageEdit(*tab, "Clear redaction marks", Document::Right::Annotate,
                              [](Document& doc) { doc.clearRedactionMarks(); }))
                rebuildTabModel(*tab);
        break;
    case CommandId::RedactSanitize:
        if (DocumentTab* tab = activeTab(); tab && tab->document)
            if (applyPageEdit(*tab, "Sanitize document", Document::Right::Modify,
                              [](Document& doc) { doc.sanitizeDocument(); }))
                toast(L"JavaScript, actions and embedded files removed.");
        break;
    case CommandId::RedactRemoveHidden:
        if (DocumentTab* tab = activeTab(); tab && tab->document)
            if (applyPageEdit(*tab, "Remove hidden information", Document::Right::Modify,
                              [](Document& doc) { doc.removeHiddenInformation(); }))
                toast(L"Metadata, thumbnails and hidden annotations removed.");
        break;
    case CommandId::RedactAudit:
        if (DocumentTab* tab = activeTab(); tab && tab->document) {
            const auto faux = tab->document->auditFauxRedactions();
            toast(faux.empty() ? L"No black boxes over text found."
                              : util::format(L"%d black box%s over text (not real redactions).", static_cast<int>(faux.size()),
                                             faux.size() == 1 ? L"" : L"es"));
        }
        break;
    case CommandId::AnnotFlatten:
        if (DocumentTab* tab = activeTab(); tab && tab->document)
            if (applyPageEdit(*tab, "Flatten annotations", Document::Right::Modify,
                              [](Document& doc) { doc.flattenAnnotations(); }))
                rebuildTabModel(*tab);
        break;
    case CommandId::AnnotExportXfdf: {
        DocumentTab* tab = activeTab();
        if (tab && tab->document) {
            std::wstring dest;
            if (pickSavePath(dest, L"Export annotations", L"*.xfdf", L"xfdf")) {
                const std::string xfdf = tab->document->exportAnnotationsXfdf();
                if (writeAllBytes(dest, std::vector<uint8_t>(xfdf.begin(), xfdf.end())))
                    toast(util::format(L"Exported annotations to %s", util::fileNamePart(dest).c_str()));
                else
                    toast(L"Could not write that file.");
            }
        }
        break;
    }
    case CommandId::AnnotImportXfdf: {
        DocumentTab* tab = activeTab();
        if (tab && tab->document) {
            std::wstring path;
            if (pickFileAny(path, L"Import annotations (XFDF)")) {
                std::vector<uint8_t> bytes;
                if (!readAllBytes(path, bytes)) {
                    toast(L"Could not read that file.");
                    break;
                }
                const std::string xfdf(bytes.begin(), bytes.end());
                int added = 0;
                applyPageEdit(*tab, "Import annotations", Document::Right::Annotate,
                              [&](Document& doc) { added = doc.importAnnotationsXfdf(xfdf); });
                toast(util::format(L"Imported %d annotation%s.", added, added == 1 ? L"" : L"s"));
                rebuildTabModel(*tab);
            }
        }
        break;
    }
    case CommandId::AnnotSummary:
        if (DocumentTab* tab = activeTab(); tab && tab->document)
            toast(util::fromUtf8(tab->document->annotationsSummaryText()));
        break;
    case CommandId::EditHeaderFooter:
        if (m_hf[0].empty() && m_hf[1].empty() && m_hf[2].empty() && m_hf[3].empty() && m_hf[4].empty() && m_hf[5].empty())
            m_hf[5] = L"{page} / {pages}";   // a sensible first footer
        openDialog(DialogKind::HeaderFooter);
        break;
    case CommandId::EditWatermark:
        if (m_wmText.empty())
            m_wmText = L"DRAFT";
        openDialog(DialogKind::Watermark);
        break;
    case CommandId::EditBackground:
        openDialog(DialogKind::Background);
        break;
    case CommandId::EditBates:
        openDialog(DialogKind::Bates);
        break;
    // Scan & OCR: recognize (the dialog, runOcr) and the two enhancements. The recognized
    // and enhanced copies open in new tabs; the files picked here are already on disk.
    case CommandId::ScanRecognize:
        if (hasDocument()) {
            m_ocrMultiple = false;
            m_ocrFiles.clear();
            openDialog(DialogKind::Ocr);
            m_dialog.field1 = L"eng";
            m_dialog.field2 = L"300";
        }
        break;
    case CommandId::ScanRecognizeMultiple:
        if (pickPdfFiles(m_ocrFiles)) {
            m_ocrMultiple = true;
            openDialog(DialogKind::Ocr);
            m_dialog.field1 = L"eng";
            m_dialog.field2 = L"300";
        }
        break;
    case CommandId::ScanOcrVerify: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        m_ocrReviewWords.clear();
        m_ocrReviewText.clear();
        m_ocrVerifyTried.clear();
        m_ocrVerifyPage = tab->page;
        m_ocrVerifyScroll = 0.0f;
        if (m_dialog.field1.empty())
            m_dialog.field1 = L"eng";
        if (m_dialog.field2.empty())
            m_dialog.field2 = L"300";
        openDialog(DialogKind::OcrVerify);
        break;
    }
    case CommandId::ScanEnhanceScanned: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        const std::wstring title = tab->title + L" (enhanced)";
        const int page = tab->page;
        const HCURSOR arrow = LoadCursorW(nullptr, IDC_ARROW);
        SetCursor(LoadCursorW(nullptr, IDC_WAIT));
        std::unique_ptr<Document> result;
        try {
            result = tab->document->enhanceScannedDocument(300);
        } catch (const std::exception& e) {
            SetCursor(arrow);
            toast(util::fromUtf8(e.what()));
            break;
        }
        SetCursor(arrow);
        openDocumentTab(std::move(result), title, L"", page);
        if (DocumentTab* opened = activeTab()) {
            opened->recoveryPending = true;
            opened->recoveryDirtyTick = GetTickCount64();
        }
        toast(L"Enhanced copy opened in a new tab. Save it with File > Save As to keep it.");
        break;
    }
    case CommandId::ScanEnhanceImage: {
        std::wstring path;
        if (!pickFileAny(path, L"Enhance camera image"))
            break;
        std::vector<uint8_t> bytes;
        if (!readAllBytes(path, bytes)) {
            toast(L"Could not read that image.");
            break;
        }
        std::vector<uint8_t> png;
        try {
            png = Document::enhanceImageBytes(bytes);   // grayscale, deskew, contrast (engine)
        } catch (const std::exception& e) {
            toast(util::fromUtf8(e.what()));
            break;
        }
        std::wstring dest;
        if (pickSavePath(dest, L"Save enhanced image", L"*.png", L"png") && writeAllBytes(dest, png))
            toast(util::format(L"Enhanced image saved to %s", util::fileNamePart(dest).c_str()));
        else if (!dest.empty())
            toast(L"Could not write that file.");
        break;
    }
    case CommandId::EditCopy:
        copySelection();
        break;
    case CommandId::FilePrint: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document || !tab->document->isOpen() || tab->document->pageCount() == 0) {
            toast(L"Open a document to print it.");
            break;
        }
        openDialog(DialogKind::Print);
        m_dialog.field1 = util::format(L"1-%d", tab->document->pageCount());
        m_dialog.field2 = L"100";
        break;
    }
    case CommandId::ToolHand:
        m_tool = Tool::Hand;
        break;
    case CommandId::HelpAbout:
        openDialog(DialogKind::About);
        break;
    case CommandId::HelpShortcuts:
        openDialog(DialogKind::Shortcuts);
        break;
    case CommandId::HelpDiscord:
        ShellExecuteW(m_hwnd, L"open", L"https://discord.gg/pdfbin", nullptr, nullptr, SW_SHOWNORMAL);
        break;
    case CommandId::HelpGitHub:
        ShellExecuteW(m_hwnd, L"open", L"https://github.com/pdfbin/pdfbin", nullptr, nullptr, SW_SHOWNORMAL);
        break;
    case CommandId::HelpWebsite:
    case CommandId::HelpAppPage:
        ShellExecuteW(m_hwnd, L"open", L"https://pdfbin.org", nullptr, nullptr, SW_SHOWNORMAL);
        break;
    case CommandId::HelpCheckUpdates:
        toast(L"You're on the latest version.");
        break;
    case CommandId::WindowCloseTab:
        closeTab(m_active);
        break;
    case CommandId::WindowCloseOtherTabs:
        // Clean other tabs close at once; unsaved ones ask, and the current tab is kept.
        if (hasDocument())
            beginClose(PendingClose::CloseOtherTabs);
        break;
    case CommandId::WindowCloseAllTabs:
        beginClose(PendingClose::CloseAllTabs);
        break;
    case CommandId::WindowCopyPath:
        if (const DocumentTab* tab = activeTab(); tab && !tab->path.empty()) {
            const size_t bytes = (tab->path.size() + 1) * sizeof(wchar_t);
            if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
                void* dst = GlobalLock(h);
                if (dst) {
                    std::memcpy(dst, tab->path.c_str(), bytes);
                    GlobalUnlock(h);
                    if (OpenClipboard(m_hwnd)) {
                        EmptyClipboard();
                        SetClipboardData(CF_UNICODETEXT, h);
                        CloseClipboard();
                        toast(L"Path copied.");
                    } else {
                        GlobalFree(h);
                    }
                }
            }
        }
        break;
    case CommandId::WindowShowInFolder:
        if (const DocumentTab* tab = activeTab(); tab && !tab->path.empty()) {
            const std::wstring args = L"/select,\"" + tab->path + L"\"";
            ShellExecuteW(m_hwnd, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
        }
        break;
    case CommandId::WindowDuplicateTab:
        if (const DocumentTab* tab = activeTab(); tab && !tab->path.empty())
            openPath(tab->path);
        break;
    case CommandId::FileRevert:
        // pdfcraft file.revert: the question asks first, unless there is nothing to lose.
        if (DocumentTab* tab = activeTab(); tab && tab->document && !tab->path.empty()) {
            m_revertTab = m_active;
            openDialog(DialogKind::RevertConfirm);
        }
        break;
    case CommandId::PagesBookmarkAdd:
        m_bmPath.clear();                       // add mode: new top-level bookmark at the current page
        m_dialog.field1.clear();
        openDialog(DialogKind::BookmarkTitle);
        break;
    case CommandId::PagesBookmarkFromStructure:
        if (DocumentTab* tab = activeTab(); tab && tab->document)
            if (applyPageEdit(*tab, "Bookmarks from structure", Document::Right::Assemble,
                              [](Document& doc) { doc.bookmarksFromStructure(); }))
                rebuildTabModel(*tab);
        break;
    case CommandId::PagesBookmarkFromTextStyles:
        if (DocumentTab* tab = activeTab(); tab && tab->document) {
            // The three largest text styles as heading levels (pdfcraft text_style_bookmarks).
            std::vector<Document::TextStyle> levels;
            for (const Document::TextStyleUse& u : tab->document->textStyles()) {
                levels.push_back(u.style);
                if (levels.size() == 3)
                    break;
            }
            if (levels.empty()) {
                toast(L"This document has no text to make bookmarks from.");
            } else {
                applyPageEdit(*tab, "Bookmarks from text styles", Document::Right::Assemble,
                              [levels](Document& doc) { doc.bookmarksFromTextStyles(levels); });
                rebuildTabModel(*tab);
            }
        }
        break;
    case CommandId::CommentsToggle:
        showPanel(RightPanelKind::Bookmarks);
        break;
    case CommandId::ViewAttachments:
        showPanel(RightPanelKind::Attachments);
        break;
    case CommandId::ViewLayers:
        showPanel(RightPanelKind::Layers);
        break;
    case CommandId::ViewSignatures:
        showPanel(RightPanelKind::Signatures);
        break;
    case CommandId::ViewTags:
        showPanel(RightPanelKind::Tags);
        break;
    case CommandId::EditAttach:
        attachFileFromDisk();
        break;
    case CommandId::EditClearForm:
        if (DocumentTab* tab = activeTab(); tab && tab->document)
            if (applyPageEdit(*tab, "Clear form", Document::Right::Modify, [](Document& doc) { doc.clearForm(); }))
                rebuildTabModel(*tab);
        break;
    case CommandId::EditCreateLinks:
        if (DocumentTab* tab = activeTab(); tab && tab->document)
            if (applyPageEdit(*tab, "Create links from URLs", Document::Right::Modify, [](Document& doc) { doc.createLinksFromUrls(); }))
                toast(L"Links created for the URLs found in the text.");
        break;
    case CommandId::EditRemoveLinks:
        if (DocumentTab* tab = activeTab(); tab && tab->document)
            if (applyPageEdit(*tab, "Remove links", Document::Right::Modify, [](Document& doc) { doc.removeLinks(); }))
                toast(L"All links removed.");
        break;
    case CommandId::FileWordCount:
        openDialog(DialogKind::WordCount);
        break;
    case CommandId::PagesNumber:
        m_pnFrom.clear(); m_pnTo.clear(); m_pnPrefix.clear(); m_pnFirst = L"1"; m_pnStyle = 0;
        openDialog(DialogKind::PageNumber);
        break;
    case CommandId::PagesLabels: {
        if (DocumentTab* tab = activeTab(); tab && tab->document) {
            m_labelRows.clear();
            for (const Document::LabelRange& r : tab->document->pageLabelRanges())
                m_labelRows.push_back({ r.start, std::clamp(static_cast<int>(r.style), 0, 5),
                                        util::fromUtf8(r.prefix), static_cast<int>(r.first) });
            m_labelSel = m_labelRows.empty() ? -1 : 0;
            m_labelScroll = 0.0f;
            loadLabelEditorFields();
            openDialog(DialogKind::PageLabels);
        }
        break;
    }
    // pdfcraft `organize` over the current page (the engine write half is in, build 25).
    case CommandId::PagesRotate:
    case CommandId::PagesRotateBack:
        if (DocumentTab* tab = activeTab(); tab && tab->document) {
            const int page = tab->page;
            const bool cw = command == CommandId::PagesRotate;
            applyPageEdit(*tab, cw ? "Rotate page" : "Rotate page back", Document::Right::Assemble,
                          [page, cw](Document& doc) { doc.rotatePages({ page }, cw ? 90 : 270); });
        }
        break;
    case CommandId::PagesDelete:
        if (DocumentTab* tab = activeTab(); tab && tab->document) {
            const int page = tab->page;
            applyPageEdit(*tab, "Delete page", Document::Right::Assemble, [page](Document& doc) { doc.deletePages({ page }); });
        }
        break;
    case CommandId::PagesDuplicate:
        if (DocumentTab* tab = activeTab(); tab && tab->document) {
            const int page = tab->page;
            // at = -1: right after the last of the duplicated pages.
            applyPageEdit(*tab, "Duplicate page", Document::Right::Assemble, [page](Document& doc) { doc.duplicatePages({ page }, -1); });
        }
        break;
    case CommandId::PagesInsertBlank:
        if (DocumentTab* tab = activeTab(); tab && tab->document) {
            const int at = tab->page + 1;
            const auto b = tab->document->pageBounds(tab->page);
            const double w = b.width(), h = b.height();   // same size as the current page
            if (applyPageEdit(*tab, "Insert blank page", Document::Right::Assemble, [at, w, h](Document& doc) { doc.insertBlankPage(at, w, h); }))
                tab->goTo = at;                          // show the new page from its top
        }
        break;
    case CommandId::PagesReverse:
        if (DocumentTab* tab = activeTab(); tab && tab->document) {
            const int n = tab->document->pageCount();
            std::vector<int> all(static_cast<size_t>(n));
            for (int i = 0; i < n; ++i)
                all[static_cast<size_t>(i)] = i;
            applyPageEdit(*tab, "Reverse pages", Document::Right::Assemble, [all = std::move(all)](Document& doc) { doc.reversePages(all); });
        }
        break;
    case CommandId::TabOpen:
        openFile();
        break;
    case CommandId::TabClose:
        if (hasDocument())
            closeTab(m_active);
        break;
    case CommandId::TabSelect:
        if (m_tabSelectIndex < m_tabs.size())
            activateTab(m_tabSelectIndex);
        break;
    case CommandId::ToolGroup:
        break;   // handled by executeMenuCommand, which carries the group id as its parameter
    case CommandId::HomeOpen:
        m_homeView = true;
        break;
    case CommandId::AppearanceCycle:
        cycleTheme();
        settingsChanged();
        break;
    case CommandId::SettingsOpen:
        openDialog(DialogKind::Preferences);
        break;
    case CommandId::FileNewBlank: {
        auto doc = Document::blank(612.0, 792.0, 1);
        openDocumentTab(std::move(doc), L"Untitled", L"", 0);
        break;
    }
    case CommandId::FileNewText:
        m_dialog.field1.clear();
        openDialog(DialogKind::NewTextDoc);
        break;
    case CommandId::FileNewFromFile: {
        std::wstring path;
        if (!pickFileAny(path, L"Create PDF from file"))
            break;
        try {
            auto doc = Document::fromFile(path);
            openDocumentTab(std::move(doc), util::fileNamePart(path), L"", 0);
        } catch (const std::exception& e) {
            toast(util::fromUtf8(e.what()));
        }
        break;
    }
    case CommandId::FileNewMultiple: {
        std::vector<std::wstring> paths;
        if (!pickPdfFiles(paths))
            break;
        if (paths.size() == 1)
            openPath(paths.front());
        else
            combinePathsIntoTab(paths, L"Combined");
        break;
    }
    case CommandId::FileNewImages: {
        std::vector<std::wstring> paths;
        if (!pickFilesFiltered(paths, L"Create PDF from images", L"*.png;*.jpg;*.jpeg;*.gif;*.bmp;*.tif;*.tiff;*.webp;*.jp2"))
            break;
        m_pendingImages = paths;
        m_pendingImagesInsert = false;
        openDialog(DialogKind::FromImagesOpt);
        break;
    }
    case CommandId::FileNewClipboard: {
        const std::vector<uint8_t> bmp = clipboardImageBmp();
        if (bmp.empty()) {
            toast(L"There is no image on the clipboard.");
            break;
        }
        try {
            auto doc = Document::fromImageBytes(bmp, "Clipboard image");
            openDocumentTab(std::move(doc), L"Clipboard image", L"", 0);
        } catch (const std::exception& e) {
            toast(util::fromUtf8(e.what()));
        }
        break;
    }
    case CommandId::FileOpenRecent:
        if (m_recentFiles.empty())
            toast(L"No recent files yet.");
        else
            openDialog(DialogKind::RecentFiles);
        break;
    case CommandId::FileClearRecent:
        m_recentFiles.clear();
        persistSettings();
        toast(L"Recent files cleared.");
        break;
    case CommandId::FilePinFolder: {
        std::wstring folder;
        if (!pickFolder(folder))
            break;
        if (std::find(m_pinnedFolders.begin(), m_pinnedFolders.end(), folder) == m_pinnedFolders.end()) {
            m_pinnedFolders.push_back(folder);
            persistSettings();   // history.ini keeps the pinned folders across runs
            toast(util::format(L"Pinned folder %s", folder.c_str()));
        } else {
            toast(L"That folder is already pinned.");
        }
        break;
    }
    case CommandId::CombineFile: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        std::wstring path;
        if (!pickFileAny(path, L"Combine file"))
            break;
        try {
            auto src = Document::fromFile(path);
            const int at = tab->document->pageCount();
            const std::string title = util::wideToUtf8(util::fileNamePart(path));
            applyPageEdit(*tab, "Combine file", Document::Right::Assemble,
                          [&src, at, title](Document& doc) {
                              doc.insertPagesFrom(*src, {}, at, Document::FieldConflicts::Rename, title);
                          });
        } catch (const std::exception& e) {
            toast(util::fromUtf8(e.what()));
        }
        break;
    }
    case CommandId::CombineMultiple: {
        std::vector<std::wstring> paths;
        if (pickPdfFiles(paths))
            combinePathsIntoTab(paths, L"Combined files");
        break;
    }
    case CommandId::CombineSeparate: {
        std::vector<std::wstring> paths;
        if (!pickPdfFiles(paths))
            break;
        for (const std::wstring& path : paths) {
            try {
                auto doc = Document::fromFile(path);
                openDocumentTab(std::move(doc), util::fileNamePart(path), L"", 0);
            } catch (const std::exception& e) {
                toast(util::fromUtf8(e.what()));
            }
        }
        break;
    }
    case CommandId::CombineImages: {
        std::vector<std::wstring> paths;
        if (!pickFilesFiltered(paths, L"Combine images", L"*.png;*.jpg;*.jpeg;*.gif;*.bmp;*.tif;*.tiff;*.webp;*.jp2"))
            break;
        insertImagesIntoActive(paths);
        break;
    }
    case CommandId::CombineClipboard: {
        const std::vector<uint8_t> bmp = clipboardImageBmp();
        if (bmp.empty()) {
            toast(L"There is no image on the clipboard.");
            break;
        }
        try {
            auto src = Document::fromImageBytes(bmp, "Clipboard image");
            insertDocumentIntoActive(std::move(src), L"Clipboard image");
        } catch (const std::exception& e) {
            toast(util::fromUtf8(e.what()));
        }
        break;
    }
    case CommandId::OptimizeReduce: {
        if (DocumentTab* tab = activeTab(); tab && tab->document)
            saveOptimizedCopy(*tab, 150, true);
        break;
    }
    case CommandId::OptimizeAdvanced:
        if (hasDocument())
            openDialog(DialogKind::Optimize);
        break;
    case CommandId::EditAdvancedSearch:
        m_findOpen = true;
        m_findReplaceExpanded = false;
        m_ui->blur();
        m_ui->focus("find");
        break;
    case CommandId::EditColumnSelect:
        m_columnSelect = !m_columnSelect;
        toast(util::format(L"Column selection %s. Drag over the text to select a column.", m_columnSelect ? L"on" : L"off"));
        break;
    case CommandId::EditCopyComment: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        const auto details = tab->document->annotationDetails();
        const Document::AnnotDetail* pick = nullptr;
        // Prefer the annotation the user has selected (properties target, then the one
        // being edited); fall back to the last comment on the current page.
        for (const Document::AnnotRef want : { m_propAnnot, m_annotRef }) {
            if (want.page < 0 || want.index < 0)
                continue;
            for (const auto& d : details)
                if (d.ref.page == want.page && d.ref.index == want.index) {
                    pick = &d;
                    break;
                }
            if (pick)
                break;
        }
        if (!pick)
            for (const auto& d : details)
                if (d.ref.page == tab->page)
                    pick = &d;
        if (!pick && !details.empty())
            pick = &details.back();
        if (!pick) {
            toast(L"There is no comment to copy in this document.");
            break;
        }
        Document::AnnotSpec spec;
        spec.kind = Document::AnnotKind::Text;
        spec.x0 = pick->x0; spec.y0 = pick->y0; spec.x1 = pick->x1; spec.y1 = pick->y1;
        spec.contents = pick->contents;
        spec.author = pick->author;
        spec.subject = pick->subject;
        spec.name = pick->name;
        if (pick->hasColor) {
            spec.hasColor = true;
            spec.color[0] = pick->color[0]; spec.color[1] = pick->color[1]; spec.color[2] = pick->color[2];
        }
        spec.opacity = pick->opacity;
        m_clipAnnot = spec;
        toast(L"Comment copied. Edit > Paste comment places it on the current page.");
        break;
    }
    case CommandId::EditPasteComment: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document || !m_clipAnnot)
            break;
        Document::AnnotSpec spec = *m_clipAnnot;
        const int page = tab->page;
        const auto b = tab->document->pageBounds(page);
        const float w = std::max(10.0f, spec.x1 - spec.x0), h = std::max(10.0f, spec.y1 - spec.y0);
        spec.x0 = std::clamp(spec.x0 + 18.0f, static_cast<float>(b.x0), std::max(static_cast<float>(b.x0), static_cast<float>(b.x1) - w));
        spec.y0 = std::clamp(spec.y0 + 18.0f, static_cast<float>(b.y0), std::max(static_cast<float>(b.y0), static_cast<float>(b.y1) - h));
        spec.x1 = spec.x0 + w;
        spec.y1 = spec.y0 + h;
        applyPageEdit(*tab, "Paste comment", Document::Right::Annotate,
                      [page, spec](Document& doc) { doc.addAnnotation(page, spec); });
        break;
    }
    case CommandId::EditSnapshot: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        try {
            const int page = tab->page;
            const PageBitmap bmp = tab->document->renderPage(page, 2.0);
            if (clipboardSetBitmap(bmp))
                toast(L"Snapshot copied as an image.");
            else
                toast(L"Could not copy the snapshot.");
        } catch (const std::exception& e) {
            toast(util::fromUtf8(e.what()));
        }
        break;
    }
    case CommandId::EditAddImage: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        std::wstring path;
        if (!pickFileAny(path, L"Add image"))
            break;
        std::vector<uint8_t> bytes;
        if (!readAllBytes(path, bytes)) {
            toast(L"Could not read that image.");
            break;
        }
        const int page = tab->page;
        const auto rect = centeredRect(*tab, 240.0f, 180.0f);
        if (applyPageEdit(*tab, "Add image", Document::Right::Modify,
                          [page, rect, bytes](Document& doc) { doc.addImage(page, rect, bytes, 1.0f); }))
            toast(L"Image added at the centre of the page.");
        break;
    }
    case CommandId::EditAddLink:
        m_dialog.field1.clear();
        m_dialog.field2.clear();
        openDialog(DialogKind::AddLink);
        break;
    case CommandId::EditRecolorText:
        if (hasDocument()) {
            m_dialog.field1 = L"FF0000";
            openDialog(DialogKind::RecolorText);
        }
        break;
    case CommandId::EditCopyAllText: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        const std::wstring text = util::fromUtf8(tab->document->documentText());
        const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
        if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
            void* dst = GlobalLock(h);
            if (dst) {
                std::memcpy(dst, text.c_str(), bytes);
                GlobalUnlock(h);
                if (OpenClipboard(m_hwnd)) {
                    EmptyClipboard();
                    SetClipboardData(CF_UNICODETEXT, h);
                    CloseClipboard();
                    toast(L"All text copied.");
                } else {
                    GlobalFree(h);
                }
            }
        }
        break;
    }
    case CommandId::EditSaveImage: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        try {
            // The engine's implemented route: export every embedded image, save the largest.
            const auto images = tab->document->exportAllImages();
            if (images.empty()) {
                toast(L"No embedded images in this document.");
                break;
            }
            size_t best = 0;
            for (size_t i = 1; i < images.size(); ++i)
                if (images[i].bytes.size() > images[best].bytes.size())
                    best = i;
            std::wstring ext = L"png";
            const size_t dot = images[best].name.rfind('.');
            if (dot != std::string::npos && dot + 1 < images[best].name.size())
                ext = util::fromUtf8(images[best].name.substr(dot + 1));
            const std::wstring filter = std::wstring(L"*.") + ext;
            saveExport(images[best].bytes, L"Save embedded image", filter.c_str(), ext.c_str());
        } catch (const std::exception& e) {
            toast(util::fromUtf8(e.what()));
        }
        break;
    }
    case CommandId::ViewRailLeft:
        m_railOnRight = false;
        break;
    case CommandId::ViewRailRight:
        m_railOnRight = true;
        break;
    case CommandId::PagesToggle:
        showPanel(RightPanelKind::Pages);
        break;
    case CommandId::BookmarksToggle:
        showPanel(RightPanelKind::Bookmarks);
        break;
    case CommandId::CommentsClose:
        if (m_rightPanel == RightPanelKind::Comments)
            m_rightPanelOpen = false;
        break;
    case CommandId::ViewZoomMarquee:
        m_tool = Tool::Marquee;
        toast(L"Drag a rectangle on the page to zoom into it.");
        break;
    case CommandId::PagesOrganize:
        m_toolsPaneOpen = true;
        if (const ToolGroup* g = toolGroup("organize")) {
            m_selectedGroup = static_cast<int>(toolGroupIndex(g));
            m_allToolsView = false;
        }
        showPanel(RightPanelKind::Pages);
        break;
    case CommandId::PagesInsert: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        std::wstring path;
        if (!pickFileAny(path, L"Insert pages from file"))
            break;
        try {
            auto src = Document::fromFile(path);
            const int at = tab->page + 1;
            const std::string title = util::wideToUtf8(util::fileNamePart(path));
            applyPageEdit(*tab, "Insert pages", Document::Right::Assemble,
                          [&src, at, title](Document& doc) {
                              doc.insertPagesFrom(*src, {}, at, Document::FieldConflicts::Rename, title);
                          });
        } catch (const std::exception& e) {
            toast(util::fromUtf8(e.what()));
        }
        break;
    }
    case CommandId::PagesReplace: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        std::wstring path;
        if (!pickFileAny(path, L"Replace page from file"))
            break;
        try {
            auto src = Document::fromFile(path);
            const int page = tab->page;
            const int srcPage = src->pageCount() > 0 ? std::min(page, src->pageCount() - 1) : 0;
            if (applyPageEdit(*tab, "Replace page", Document::Right::Assemble,
                              [&src, page, srcPage](Document& doc) { doc.replacePages({ page }, *src, { srcPage }); }))
                toast(L"Page replaced (its links, comments and bookmarks stay).");
        } catch (const std::exception& e) {
            toast(util::fromUtf8(e.what()));
        }
        break;
    }
    case CommandId::PagesExtract:
        m_dialog.field1.clear();
        openDialog(DialogKind::ExtractPages);
        break;
    case CommandId::PagesSplit:
        m_dialog.field1.clear();
        m_dialog.field2.clear();
        openDialog(DialogKind::SplitPages);
        break;
    case CommandId::PagesMove:
        m_dialog.field1.clear();
        m_dialog.field2.clear();
        openDialog(DialogKind::PagesMove);
        break;
    case CommandId::PagesRotateDialog:
        openDialog(DialogKind::RotatePages);
        break;
    case CommandId::PagesCrop:
    case CommandId::PagesBoxes: {
        if (command == CommandId::PagesCrop)
            m_boxWhich = 1;   // Crop
        if (DocumentTab* tab = activeTab(); tab && tab->document && tab->page >= 0 && tab->page < tab->document->pageCount()) {
            const auto boxes = tab->document->pageBoxes();
            if (tab->page < static_cast<int>(boxes.size())) {
                const auto& b = boxes[static_cast<size_t>(tab->page)];
                const std::array<double, 4>& box = m_boxWhich == 0 ? b.media : m_boxWhich == 1 ? b.crop
                    : m_boxWhich == 2 ? b.bleed : m_boxWhich == 3 ? b.trim : b.art;
                for (int i = 0; i < 4; ++i)
                    m_boxV[i] = util::format(L"%.1f", box[static_cast<size_t>(i)]);
                m_boxMode = 1;
            }
        }
        openDialog(DialogKind::PageBoxes);
        break;
    }
    case CommandId::PagesProperties: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        const int rot = tab->document->pageRotation(tab->page);
        m_ppRotation = ((rot % 360) + 360) % 360 / 90;
        const auto tr = tab->document->pageTransition(tab->page);
        m_ppStyle = tr.transition ? util::fromUtf8(tr.transition->style) : std::wstring();
        m_ppDuration = tr.transition ? util::format(L"%.1f", static_cast<double>(tr.transition->duration)) : L"1";
        m_ppHorizontal = tr.transition ? tr.transition->horizontal : true;
        m_ppInward = tr.transition ? tr.transition->inward : true;
        openDialog(DialogKind::PageProperties);
        break;
    }
    case CommandId::InitialViewEdit: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        const Document::InitialView v = tab->document->initialView();
        m_ivNav = static_cast<int>(v.navigation);
        m_ivNonFull = static_cast<int>(v.nonFullScreen);
        m_ivLayout = static_cast<int>(v.layout);
        m_ivMag = static_cast<int>(v.magnification.kind);
        m_ivPercent = util::format(L"%.0f", v.magnification.percent);
        m_ivPage = std::to_wstring(v.page + 1);
        m_ivLanguage = util::fromUtf8(v.language);
        m_ivFitWin = v.fitWindow;
        m_ivCenter = v.centerWindow;
        m_ivFull = v.fullScreen;
        m_ivTitle = v.displayTitle;
        m_ivHideMenu = v.hideMenubar;
        m_ivHideToolbar = v.hideToolbar;
        m_ivHideUI = v.hideWindowUI;
        m_ivRtl = v.rightToLeft;
        openDialog(DialogKind::InitialView);
        break;
    }
    case CommandId::SignPanel:
    case CommandId::SignValidate:
        showPanel(RightPanelKind::Signatures);
        break;
    case CommandId::SignChangeSignature:
    case CommandId::SignChangeInitials:
        openDialog(DialogKind::SignStamp);
        break;
    case CommandId::SignRemoveSignature:
    case CommandId::SignRemoveInitials: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        // Matched by the private /PBFillSign key stamped at placement — never by the
        // visible text, so a comment quoting the signature text is never removed.
        const std::string kind = command == CommandId::SignRemoveSignature ? "signature" : "initials";
        int removed = 0;
        applyPageEdit(*tab, "Remove signature stamps", Document::Right::Annotate,
                      [kind, &removed](Document& doc) { removed = doc.removeFillSignMarks(kind); });
        if (removed == 0)
            toast(L"No placed signature stamps found.");
        else
            toast(util::format(L"Removed %d signature stamp%s.", removed, removed == 1 ? L"" : L"s"));
        break;
    }
    case CommandId::SignDigital:
    case CommandId::SignCertify:
    case CommandId::SignCertifyInvisible: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        if (!tab->document->signingSupported()) {
            toast(L"Digital signing is not available in this build: the OpenSSL PKCS#7 helper was not compiled in. See docs/MUPDF_INTEGRATION.md (thirdparty\\openssl).");
            break;
        }
        m_signCertify = command != CommandId::SignDigital;
        m_dialog.field2.clear();
        if (m_signFieldName.empty()) {
            for (const auto& s : tab->document->signatures())
                if (!s.isSigned) {
                    m_signFieldName = util::fromUtf8(s.name);
                    break;
                }
        }
        openDialog(DialogKind::Sign);
        break;
    }
    case CommandId::SignAddField:
        m_pendingFieldKind = Document::FieldKind::Signature;
        m_pendingFieldName.clear();
        m_pendingFieldOptions.clear();
        openDialog(DialogKind::FieldAdd);
        break;
    case CommandId::SignClear: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        m_dialog.field1.clear();
        for (const auto& s : tab->document->signatures())
            if (s.isSigned) {
                m_dialog.field1 = util::fromUtf8(s.name);
                break;
            }
        openDialog(DialogKind::SignClear);
        break;
    }
    case CommandId::FillSignText:
        m_fillText.clear();
        openDialog(DialogKind::FillText);
        break;
    case CommandId::FillSignCheck:
        placeFillSign("check", L"");
        break;
    case CommandId::FillSignCross:
        placeFillSign("cross", L"");
        break;
    case CommandId::FillSignDot:
        placeFillSign("dot", L"");
        break;
    case CommandId::FillSignLine:
        placeFillSign("line", L"");
        break;
    case CommandId::FillSignDate:
        placeFillSign("date", L"");
        break;
    case CommandId::FillSignSignature:
    case CommandId::FillSignInitials: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        const std::wstring& text = command == CommandId::FillSignSignature ? m_signText : m_initialsText;
        if (text.empty()) {
            openDialog(DialogKind::SignStamp);
            toast(L"Enter your signature or initials first.");
            break;
        }
        const int page = tab->page;
        const auto rect = centeredRect(*tab, 220.0f, 36.0f);
        const std::string body = util::wideToUtf8(text);
        const std::string kind = command == CommandId::FillSignSignature ? "signature" : "initials";
        applyPageEdit(*tab, "Place signature", Document::Right::Annotate,
                      [page, rect, kind, body](Document& doc) { doc.addFillSignMark(page, rect, kind, body); });
        break;
    }
    case CommandId::ToolDrawCloud:
        m_tool = Tool::Cloud;
        break;
    case CommandId::ToolStamp:
        openDialog(DialogKind::StampName);
        break;
    case CommandId::ToolRedactMark:
        m_tool = Tool::RedactMark;
        break;
    case CommandId::ProtectPassword:
        if (hasDocument())
            openDialog(DialogKind::Protect);
        break;
    case CommandId::ProtectRemove:
        if (DocumentTab* tab = activeTab(); tab && tab->document)
            if (applyPageEdit(*tab, "Remove security", Document::Right::Security,
                              [](Document& doc) { doc.removeSecurity(); }))
                toast(L"Password security removed. Save to write the change.");
        break;
    case CommandId::ProtectUnlockOwner:
        m_dialog.field1.clear();
        if (hasDocument())
            openDialog(DialogKind::UnlockOwner);
        break;
    case CommandId::ExportPng: {
        if (DocumentTab* tab = activeTab(); tab && tab->document) {
            try {
                saveExport(tab->document->exportPageImage(tab->page, "png", 200), L"Export page image", L"*.png", L"png");
            } catch (const std::exception& e) { toast(util::fromUtf8(e.what())); }
        }
        break;
    }
    case CommandId::ExportJpeg: {
        if (DocumentTab* tab = activeTab(); tab && tab->document) {
            try {
                saveExport(tab->document->exportPageImage(tab->page, "jpeg", 200), L"Export page image", L"*.jpg", L"jpg");
            } catch (const std::exception& e) { toast(util::fromUtf8(e.what())); }
        }
        break;
    }
    case CommandId::ExportAllImages: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        std::wstring folder;
        if (!pickFolder(folder))
            break;
        try {
            const auto images = tab->document->exportAllImages();
            const std::wstring sep = (!folder.empty() && (folder.back() == L'\\' || folder.back() == L'/')) ? L"" : L"\\";
            int written = 0;
            for (const auto& img : images) {
                if (writeAllBytes(folder + sep + util::fromUtf8(img.name), img.bytes))
                    ++written;
            }
            toast(util::format(L"Exported %d image%s to %s.", written, written == 1 ? L"" : L"s", folder.c_str()));
        } catch (const std::exception& e) {
            toast(util::fromUtf8(e.what()));
        }
        break;
    }
    case CommandId::ExportText:
    case CommandId::ExportMarkdown:
    case CommandId::ExportRtf: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        try {
            const std::string text = command == CommandId::ExportText ? tab->document->exportText()
                                   : command == CommandId::ExportMarkdown ? tab->document->exportMarkdown()
                                                                          : tab->document->exportRtf();
            const wchar_t* ext = command == CommandId::ExportText ? L"txt" : command == CommandId::ExportMarkdown ? L"md" : L"rtf";
            const std::wstring filter = std::wstring(L"*.") + ext;
            saveExport(std::vector<uint8_t>(text.begin(), text.end()), L"Export", filter.c_str(), ext);
        } catch (const std::exception& e) {
            toast(util::fromUtf8(e.what()));
        }
        break;
    }
    case CommandId::ExportDocx:
    case CommandId::ExportOdt:
    case CommandId::ExportXhtml:
    case CommandId::ExportHtml:
    case CommandId::ExportSvg:
    case CommandId::ExportPs: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        const char* fmt = command == CommandId::ExportDocx ? "docx" : command == CommandId::ExportOdt ? "odt"
                        : command == CommandId::ExportXhtml ? "xhtml" : command == CommandId::ExportHtml ? "html"
                        : command == CommandId::ExportSvg ? "svg" : "ps";
        const wchar_t* ext = command == CommandId::ExportDocx ? L"docx" : command == CommandId::ExportOdt ? L"odt"
                           : command == CommandId::ExportXhtml ? L"xhtml" : command == CommandId::ExportHtml ? L"html"
                           : command == CommandId::ExportSvg ? L"svg" : L"ps";
        try {
            const std::wstring filter = std::wstring(L"*.") + ext;
            saveExport(tab->document->exportViaWriter(fmt), L"Export", filter.c_str(), ext);
        } catch (const std::exception& e) {
            toast(util::fromUtf8(e.what()));
        }
        break;
    }
    case CommandId::ExportPptx: {
        if (DocumentTab* tab = activeTab(); tab && tab->document) {
            try {
                saveExport(tab->document->exportPptx(), L"Export PowerPoint", L"*.pptx", L"pptx");
            } catch (const std::exception& e) { toast(util::fromUtf8(e.what())); }
        }
        break;
    }
    case CommandId::FormAddText:
    case CommandId::FormAddCheck:
    case CommandId::FormAddRadio:
    case CommandId::FormAddCombo:
    case CommandId::FormAddList:
    case CommandId::FormAddButton:
    case CommandId::FormAddImage:
    case CommandId::FormAddDate: {
        if (!hasDocument())
            break;
        m_pendingFieldKind = command == CommandId::FormAddCheck ? Document::FieldKind::CheckBox
                           : command == CommandId::FormAddRadio ? Document::FieldKind::Radio
                           : command == CommandId::FormAddCombo ? Document::FieldKind::Combo
                           : command == CommandId::FormAddList ? Document::FieldKind::ListBox
                           : command == CommandId::FormAddButton ? Document::FieldKind::PushButton
                           : command == CommandId::FormAddImage ? Document::FieldKind::Image
                           : command == CommandId::FormAddDate ? Document::FieldKind::Date
                                                                : Document::FieldKind::Text;
        m_pendingFieldName.clear();
        m_pendingFieldOptions.clear();
        openDialog(DialogKind::FieldAdd);
        break;
    }
    case CommandId::FormDetect: {
        if (DocumentTab* tab = activeTab(); tab && tab->document) {
            int created = 0;
            if (applyPageEdit(*tab, "Detect form fields", Document::Right::Modify,
                              [&created](Document& doc) { created = doc.detectFormFields(); }))
                toast(util::format(L"Detected %d field%s.", created, created == 1 ? L"" : L"s"));
        }
        break;
    }
    case CommandId::FormFlatten:
        if (DocumentTab* tab = activeTab(); tab && tab->document)
            if (applyPageEdit(*tab, "Flatten form", Document::Right::Modify,
                              [](Document& doc) { doc.flattenForms(); }))
                toast(L"Form flattened into the pages.");
        break;
    case CommandId::FormImportData: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        std::wstring path;
        if (!pickFileAny(path, L"Import form data"))
            break;
        std::vector<uint8_t> bytes;
        if (!readAllBytes(path, bytes)) {
            toast(L"Could not read that file.");
            break;
        }
        int set = 0;
        applyPageEdit(*tab, "Import form data", Document::Right::Modify,
                      [&set, bytes](Document& doc) { set = doc.importFormData(bytes); });
        toast(util::format(L"Imported data into %d field%s.", set, set == 1 ? L"" : L"s"));
        break;
    }
    case CommandId::FormExportData:
        if (hasDocument())
            openDialog(DialogKind::FormData);
        break;
    case CommandId::FormTabRow:
    case CommandId::FormTabColumn:
    case CommandId::FormTabStructure: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        const Document::TabOrderMode mode = command == CommandId::FormTabRow ? Document::TabOrderMode::Row
                                          : command == CommandId::FormTabColumn ? Document::TabOrderMode::Column
                                                                                : Document::TabOrderMode::Structure;
        const int page = tab->page;
        if (applyPageEdit(*tab, "Set tab order", Document::Right::Modify,
                          [page, mode](Document& doc) { doc.setTabOrderFromMode(page, mode); }))
            toast(L"Tab order set from the page layout.");
        break;
    }
    case CommandId::FormCalcOrder: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        m_calcOrderText.clear();
        for (const std::string& name : tab->document->calculationOrder()) {
            if (!m_calcOrderText.empty())
                m_calcOrderText += L", ";
            m_calcOrderText += util::fromUtf8(name);
        }
        openDialog(DialogKind::CalcOrder);
        break;
    }
    case CommandId::FormFieldProps: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        const auto details = tab->document->fieldDetails();
        if (details.empty()) {
            toast(L"This document has no form fields.");
            break;
        }
        const Document::FieldDetail* sel = nullptr;
        for (const auto& d : details)
            if (d.name == util::wideToUtf8(m_selectedField)) {
                sel = &d;
                break;
            }
        if (!sel)
            sel = &details.front();
        m_dialog.field1 = util::fromUtf8(sel->name);
        m_fpNewName.clear();
        m_fpLabel = util::fromUtf8(sel->label);
        m_fpValue = util::fromUtf8(sel->value);
        m_fpReadOnly = sel->readOnly;
        m_fpRequired = sel->required;
        openDialog(DialogKind::FieldProps);
        break;
    }
    case CommandId::FormXfaInfo: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        m_xfaInfo = tab->document->xfaInfo();
        m_xfaPacketSel = 0;
        openDialog(DialogKind::XfaInfoD);
        break;
    }
    case CommandId::MeasureDistance:
    case CommandId::MeasurePerimeter:
    case CommandId::MeasureArea:
    case CommandId::MeasureAngle:
    case CommandId::MeasureRadius:
    case CommandId::MeasureDiameter: {
        m_measureKind = command == CommandId::MeasureDistance ? Document::MeasureKind::Distance
                      : command == CommandId::MeasurePerimeter ? Document::MeasureKind::Perimeter
                      : command == CommandId::MeasureAngle ? Document::MeasureKind::Angle
                      : command == CommandId::MeasureRadius ? Document::MeasureKind::Radius
                      : command == CommandId::MeasureDiameter ? Document::MeasureKind::Diameter
                                                               : Document::MeasureKind::Area;
        m_tool = Tool::Measure;
        m_measurePts.clear();
        m_measurePtsPage = -1;
        if (command == CommandId::MeasureDistance)
            toast(L"Drag between two points to measure the distance.");
        else if (command == CommandId::MeasureAngle)
            toast(L"Click three points: one end of an arm, the vertex, then the other arm end.");
        else if (command == CommandId::MeasureRadius || command == CommandId::MeasureDiameter)
            toast(L"Click at least three points on the circle, then double-click to finish.");
        else
            toast(L"Drag a rectangle to measure its perimeter or area.");
        break;
    }
    case CommandId::MeasureScale:
        openDialog(DialogKind::MeasureScale);
        break;
    case CommandId::MeasureSnap:
        m_measureSnapOn = !m_measureSnapOn;
        toast(util::format(L"Measure snapping %s.", m_measureSnapOn ? L"on" : L"off"));
        break;
    case CommandId::MeasureExport: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        const std::string csv = tab->document->measurementsCsv();
        saveExport(std::vector<uint8_t>(csv.begin(), csv.end()), L"Export measurements", L"*.csv", L"csv");
        break;
    }
    case CommandId::MeasureInfo: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        const auto ms = tab->document->measurements();
        if (ms.empty()) {
            toast(L"No measurements in this document yet. Use View > Measurements to add one.");
            break;
        }
        std::vector<std::wstring> lines;
        for (const auto& m : ms) {
            const wchar_t* kind = m.kind == Document::MeasureKind::Distance ? L"Distance"
                                : m.kind == Document::MeasureKind::Perimeter ? L"Perimeter"
                                : m.kind == Document::MeasureKind::Angle ? L"Angle"
                                : m.kind == Document::MeasureKind::Radius ? L"Radius"
                                : m.kind == Document::MeasureKind::Diameter ? L"Diameter" : L"Area";
            lines.push_back(util::format(L"Page %d \u00B7 %s \u00B7 %s", m.page + 1, kind, util::fromUtf8(m.label).c_str()));
        }
        showReport(L"Measurements", std::move(lines));
        break;
    }
    case CommandId::PdfACheck: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        try {
            const Document::PdfaReport report = tab->document->verifyPdfA();
            if (report.passes()) {
                toast(L"PDF/A check passed.");
                break;
            }
            std::vector<std::wstring> lines;
            lines.push_back(util::format(L"Declared: %s (part %d, conformance %s). %d error(s), %d warning(s).",
                                         report.declared ? L"yes" : L"no", report.declaredPart,
                                         util::fromUtf8(report.declaredConformance).c_str(),
                                         report.errors(), static_cast<int>(report.issues.size()) - report.errors()));
            for (const auto& issue : report.issues) {
                std::wstring line = util::format(L"%s \u00B7 %s: %s",
                                                 util::fromUtf8(issue.severity).c_str(), util::fromUtf8(issue.rule).c_str(),
                                                 util::fromUtf8(issue.detail).c_str());
                if (issue.page >= 0)
                    line += util::format(L" (page %d)", issue.page + 1);
                lines.push_back(line);
            }
            showReport(L"PDF/A check", std::move(lines));
        } catch (const std::exception& e) {
            toast(util::fromUtf8(e.what()));
        }
        break;
    }
    case CommandId::PdfAConvert:
        if (DocumentTab* tab = activeTab(); tab && tab->document)
            if (applyPageEdit(*tab, "Convert to PDF/A", Document::Right::Modify,
                              [](Document& doc) { doc.convertToPdfA(2, "B"); }))
                toast(L"PDF/A identification stamped. Save As writes the PDF/A file.");
        break;
    case CommandId::PdfARemoveId:
    case CommandId::PdfXRemoveId:
        if (DocumentTab* tab = activeTab(); tab && tab->document) {
            const Document::Standard standard = command == CommandId::PdfARemoveId ? Document::Standard::PdfA : Document::Standard::PdfX;
            applyPageEdit(*tab, "Remove standard identification", Document::Right::Modify,
                          [standard](Document& doc) { doc.removeStandardId(standard); });
        }
        break;
    case CommandId::PrinterMarksAdd:
        if (hasDocument())
            openDialog(DialogKind::PrinterMarksD);
        break;
    case CommandId::PrinterMarksRemove: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        int annots = 0;
        applyPageEdit(*tab, "Remove printer marks", Document::Right::Modify,
                      [&annots](Document& doc) {
                          doc.removePrinterMarks();
                          annots = doc.removePrinterMarkAnnots();
                      });
        toast(util::format(L"Printer marks removed (%d mark annotation%s).", annots, annots == 1 ? L"" : L"s"));
        break;
    }
    case CommandId::PrintReadiness: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        const auto issues = tab->document->printReadiness();
        if (issues.empty()) {
            toast(L"No print issues found.");
            break;
        }
        std::vector<std::wstring> lines;
        for (const auto& issue : issues)
            lines.push_back(util::fromUtf8(issue.detail));
        showReport(L"Print readiness", std::move(lines));
        break;
    }
    case CommandId::ConvertCmyk: {
        DocumentTab* tab = activeTab();
        if (tab && tab->document) {
            m_convTarget = 2;   // CMYK, the old one-click target
            openDialog(DialogKind::ConvertColoursD);
        }
        break;
    }
    case CommandId::FixHairlines: {
        DocumentTab* tab = activeTab();
        if (tab && tab->document) {
            m_dialog.field1 = L"0.216";   // pdfcraft's defaults (0.003in / 0.01in)
            m_dialog.field2 = L"0.72";
            m_hlType3 = false;
            m_hlPatterns = false;
            m_hlCountKey.clear();
            m_hlCountText.clear();
            openDialog(DialogKind::HairlinesD);
        }
        break;
    }
    case CommandId::ImposeBooklet:
    case CommandId::ImposeNUp: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        const bool booklet = command == CommandId::ImposeBooklet;
        try {
            auto doc = tab->document->impose(booklet ? 2 : 4, booklet);
            openDocumentTab(std::move(doc), tab->title + (booklet ? L" (booklet)" : L" (n-up)"), L"", 0);
        } catch (const std::exception& e) {
            toast(util::fromUtf8(e.what()));
        }
        break;
    }
    case CommandId::CompareFiles: {
        std::wstring path;
        if (!pickFileAny(path, L"Compare with file"))
            break;
        DocumentTab* tab = activeTab();
        try {
            auto other = Document::fromFile(path);
            if (!tab || !tab->document) {
                openDocumentTab(std::move(other), util::fileNamePart(path), L"", 0);
                break;
            }
            const Document::CompareResult res = tab->document->compareTo(*other);
            std::vector<std::wstring> lines;
            lines.push_back(util::format(L"%s: %d pages. %s: %d pages. %d differing page(s).",
                                         tab->title.c_str(), res.pagesA,
                                         util::fileNamePart(path).c_str(), res.pagesB, static_cast<int>(res.differing.size())));
            for (size_t i = 0; i < res.differing.size() && i < 60; ++i) {
                std::wstring line = util::format(L"Page %d differs", res.differing[i] + 1);
                if (i < res.pixelDifference.size())
                    line += util::format(L" (%.1f%% of pixels unlike)", static_cast<double>(res.pixelDifference[i]));
                lines.push_back(line);
            }
            for (const std::string& s : res.removedLines) {
                if (lines.size() >= 100) break;
                lines.push_back(L"- " + util::fromUtf8(s));
            }
            for (const std::string& s : res.addedLines) {
                if (lines.size() >= 120) break;
                lines.push_back(L"+ " + util::fromUtf8(s));
            }
            showReport(L"Compare files", std::move(lines));
        } catch (const std::exception& e) {
            toast(util::fromUtf8(e.what()));
        }
        break;
    }
    case CommandId::SpaceAudit: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        const auto entries = tab->document->auditSpaceUsage();
        if (entries.empty()) {
            toast(L"No large objects found.");
            break;
        }
        std::vector<std::wstring> lines;
        for (size_t i = 0; i < entries.size() && i < 40; ++i) {
            const auto& e = entries[i];
            lines.push_back(util::format(L"Object %d \u00B7 %s KB \u00B7 %s", e.object,
                                         std::to_wstring(e.bytes / 1024).c_str(), util::fromUtf8(e.kind).c_str()));
        }
        showReport(L"Space audit (largest first)", std::move(lines));
        break;
    }
    case CommandId::JavaScriptConsole: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        if (!tab->document->javaScriptSupported()) {
            toast(L"JavaScript is not available in this build (MuJS was not compiled in).");
            break;
        }
        m_jsOut.clear();
        m_dialog.field1.clear();
        openDialog(DialogKind::JavaScript);
        break;
    }
    case CommandId::DocScripts: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        if (!tab->document->javaScriptSupported()) {
            toast(L"JavaScript is not available in this build (MuJS was not compiled in).");
            break;
        }
        m_dialog.field1.clear();
        m_dialog.field2.clear();
        m_reportScroll = 0.0f;
        openDialog(DialogKind::DocScripts);
        break;
    }
    case CommandId::WizardRun:
        m_dialog.field1.clear();
        m_dialog.field2.clear();
        openDialog(DialogKind::ActionWizard);
        break;
    case CommandId::Autotag:
        if (DocumentTab* tab = activeTab(); tab && tab->document)
            if (applyPageEdit(*tab, "Autotag document", Document::Right::Modify,
                              [](Document& doc) { doc.autotagDocument(); }))
                toast(L"Document tagged (MarkInfo, language, title, image and field tags).");
        break;
    case CommandId::TagFields:
        if (DocumentTab* tab = activeTab(); tab && tab->document)
            if (applyPageEdit(*tab, "Tag form fields", Document::Right::Modify,
                              [](Document& doc) { doc.tagFormFields(); }))
                toast(L"Form fields tagged.");
        break;
    case CommandId::AccessibilityCheck: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        const Document::A11yReport report = tab->document->checkAccessibility();
        if (report.issues.empty()) {
            toast(L"No accessibility issues found.");
            break;
        }
        std::vector<std::wstring> lines;
        for (const auto& issue : report.issues) {
            std::wstring line = util::format(L"%s \u00B7 %s: %s",
                                             util::fromUtf8(issue.severity).c_str(), util::fromUtf8(issue.rule).c_str(),
                                             util::fromUtf8(issue.detail).c_str());
            if (issue.page >= 0)
                line += util::format(L" (page %d)", issue.page + 1);
            lines.push_back(line);
        }
        showReport(L"Accessibility check", std::move(lines));
        break;
    }
    case CommandId::UntaggedCount: {
        DocumentTab* tab = activeTab();
        if (tab && tab->document) {
            const int n = tab->document->untaggedContentCount();
            toast(util::format(L"%d untagged item%s (images and text lines outside the structure).", n, n == 1 ? L"" : L"s"));
        }
        break;
    }
    case CommandId::ReadingOptions: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        m_roLanguage = util::fromUtf8(tab->document->info("Lang"));
        m_roTitle = true;
        openDialog(DialogKind::ReadingOptions);
        break;
    }
    case CommandId::SetAltText: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        m_dialog.field1 = std::to_wstring(tab->page + 1);
        m_altIndex = L"0";
        m_altText.clear();
        try {
            m_altText = util::fromUtf8(tab->document->imageAltText(tab->page, 0));
        } catch (const std::exception&) {
        }
        openDialog(DialogKind::SetAltText);
        break;
    }
    case CommandId::TagsReport: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        const auto tags = tab->document->structureTree();
        if (tags.empty()) {
            toast(L"This document has no tag structure. Tools > Accessibility > Autotag document adds one.");
            break;
        }
        std::vector<std::wstring> lines;
        for (const auto& t : tags) {
            std::wstring line(static_cast<size_t>(std::max(0, t.depth)) * 2, L' ');
            line += util::fromUtf8(t.type);
            if (!t.title.empty())
                line += L" \u00B7 " + util::fromUtf8(t.title);
            if (t.page >= 0)
                line += util::format(L" (page %d)", t.page + 1);
            lines.push_back(line);
        }
        showReport(L"Tags", std::move(lines));
        break;
    }
    case CommandId::Annots3d:
        showPanel(RightPanelKind::Models3d);
        break;
    case CommandId::BookmarksExport: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        const Document::OutlineTree tree = tab->document->outlineTree();
        std::vector<std::wstring> lines;
        std::function<void(const std::vector<Document::PortableOutline>&, int)> walk =
            [&](const std::vector<Document::PortableOutline>& nodes, int depth) {
                for (const auto& n : nodes) {
                    std::wstring line(static_cast<size_t>(depth) * 2, L' ');
                    line += util::fromUtf8(n.title);
                    if (n.page >= 0)
                        line += util::format(L"\t@%d", n.page + 1);
                    lines.push_back(line);
                    walk(n.children, depth + 1);
                }
            };
        walk(tree.nodes, 0);
        std::wstring text;
        for (const std::wstring& l : lines)
            text += l + L"\r\n";
        saveExport(std::vector<uint8_t>(text.begin(), text.end()), L"Export bookmarks", L"*.txt", L"txt");
        break;
    }
    case CommandId::BookmarksImport: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document)
            break;
        std::wstring path;
        if (!pickFileAny(path, L"Import bookmarks"))
            break;
        std::vector<uint8_t> bytes;
        if (!readAllBytes(path, bytes)) {
            toast(L"Could not read that file.");
            break;
        }
        const std::wstring text = util::fromUtf8(std::string(bytes.begin(), bytes.end()));
        // Indented text: two spaces per level, "Title\t@page" (1-based) per line.
        std::vector<Document::PortableOutline> roots;
        std::vector<int> idxPath;
        size_t start = 0;
        while (start < text.size()) {
            const size_t nl = text.find(L'\n', start);
            std::wstring line = text.substr(start, nl == std::wstring::npos ? std::wstring::npos : nl - start);
            while (!line.empty() && (line.back() == L'\r' || line.back() == L' '))
                line.pop_back();
            if (!line.empty()) {
                int depth = 0;
                while (static_cast<size_t>(depth) * 2 + 1 < line.size()
                       && line[static_cast<size_t>(depth) * 2] == L' ' && line[static_cast<size_t>(depth) * 2 + 1] == L' ')
                    ++depth;
                std::wstring body = line.substr(static_cast<size_t>(depth) * 2);
                Document::PortableOutline node;
                const size_t tabPos = body.find(L'\t');
                if (tabPos != std::wstring::npos && tabPos + 1 < body.size() && body[tabPos + 1] == L'@') {
                    node.title = util::wideToUtf8(body.substr(0, tabPos));
                    int p = 1;
                    swscanf_s(body.c_str() + tabPos + 2, L"%d", &p);
                    node.page = p - 1;
                } else {
                    node.title = util::wideToUtf8(body);
                    node.page = -1;
                }
                node.open = true;
                if (depth < static_cast<int>(idxPath.size()))
                    idxPath.resize(static_cast<size_t>(depth));
                std::vector<Document::PortableOutline>* level = &roots;
                for (const int idx : idxPath)
                    level = &(*level)[static_cast<size_t>(idx)].children;
                level->push_back(std::move(node));
                idxPath.push_back(static_cast<int>(level->size()) - 1);
            }
            if (nl == std::wstring::npos)
                break;
            start = nl + 1;
        }
        if (roots.empty()) {
            toast(L"No bookmarks found in that file.");
            break;
        }
        if (applyPageEdit(*tab, "Import bookmarks", Document::Right::Assemble,
                          [roots](Document& doc) { doc.importBookmarks({}, 0, roots, true); }))
            toast(L"Bookmarks imported (replaced the outline).");
        break;
    }
    default:
        // The command exists in pdfcraft's menus; its tool arrives in a later milestone.
        toast(L"That command is not available in this build yet.");
        break;
    }
    invalidate();
}

void Shell::executeMenuCommand(CommandId command, const std::wstring& parameter)
{
    if (command == CommandId::ToolGroup && !parameter.empty()) {
        const std::string id = util::wideToUtf8(parameter);
        const ToolGroup* g = toolGroup(id.c_str());
        if (g) {
            m_selectedGroup = static_cast<int>(toolGroupIndex(g));
            m_toolsPaneOpen = true;
            m_allToolsView = false;
        }
        return;
    }
    if (command == CommandId::ViewZoomIn && parameter == L"Actual size") {
        setZoomPercent(100.0f);
        return;
    }
    if (command == CommandId::TabSelect && !parameter.empty()) {
        int index = -1;
        if (swscanf_s(parameter.c_str(), L"%d", &index) == 1 && index >= 0 && static_cast<size_t>(index) < m_tabs.size())
            activateTab(static_cast<size_t>(index));
        return;
    }
    runCommand(command);
}

// ---- links, printing ------------------------------------------------------------------------

void Shell::openLink(const LinkInfo& link)
{
    DocumentTab* tab = activeTab();
    if (!tab || !tab->document)
        return;
    if (link.page >= 0) {                           // internal destination
        if (link.page < tab->document->pageCount())
            goToPage(link.page);
        return;
    }
    if (link.uri.empty())
        return;
    // External targets: only web, mail and file addresses go to the system.
    std::string scheme = link.uri.substr(0, link.uri.find(':'));
    std::transform(scheme.begin(), scheme.end(), scheme.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (scheme != "http" && scheme != "https" && scheme != "mailto" && scheme != "file")
        return;
    const std::wstring target = util::fromUtf8(link.uri);
    const HINSTANCE rc = ShellExecuteW(m_hwnd, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(rc) <= 32)
        toast(L"That link could not be opened.");
}

namespace {

std::wstring trimPrintWide(const std::wstring& s)
{
    const size_t b = s.find_first_not_of(L" \t\r\n");
    if (b == std::wstring::npos)
        return {};
    const size_t e = s.find_last_not_of(L" \t\r\n");
    return s.substr(b, e - b + 1);
}

// One range token -> 0-based page, or -1 with `error` set. Labels win (first page carrying
// the label); "(n)" names the page at position n; otherwise a 1-based number. Port of
// pdfcraft print/src/range.rs page_of().
int printPageOf(const std::wstring& tokRaw, int count, const std::map<std::wstring, int>& labelIndex,
                size_t longestLabel, std::wstring& error)
{
    const std::wstring t = trimPrintWide(tokRaw);
    if (t.size() <= longestLabel) {
        const auto it = labelIndex.find(t);
        if (it != labelIndex.end())
            return it->second;
    }
    std::wstring number = t;
    if (number.size() >= 2 && number.front() == L'(' && number.back() == L')')
        number = trimPrintWide(number.substr(1, number.size() - 2));
    bool digits = !number.empty();
    for (wchar_t c : number)
        digits = digits && c >= L'0' && c <= L'9';
    if (!digits) {
        error = util::format(L"\u201C%s\u201D is not a page number or label.", t.c_str());
        return -1;
    }
    long long n = 0;
    for (wchar_t c : number) {
        n = n * 10 + (c - L'0');
        if (n > 1000000000LL)
            break;
    }
    if (n < 1 || n > count) {
        error = util::format(L"Page %lld is out of range (1\u2013%d).", n, count);
        return -1;
    }
    return static_cast<int>(n - 1);
}

struct PrintPageSelection {
    std::vector<int> pages;
    std::wstring error;                  // non-empty: selection failed, pages unusable
};

// pdfcraft print select_pages, ported: comma/semicolon tokens, labels and "(n)" positions,
// "a-b" spans (reversed spans run backwards), open ends ("5-", "-3", "-"), hyphenated-label
// ranges ("A-1-A-3"), a 100k-page selection cap, then the odd/even subset by page number
// (first page = 1 = odd) and optional reversal. Empty range text selects all pages.
PrintPageSelection selectPrintPages(int count, const std::wstring& rangeText,
                                    const std::map<std::wstring, int>& labelIndex, size_t longestLabel,
                                    int subset, bool reverse)
{
    PrintPageSelection out;
    if (count <= 0) {
        out.error = L"The document has no pages.";
        return out;
    }
    auto hasLabel = [&](const std::wstring& t) {
        return t.size() <= longestLabel && labelIndex.count(t) != 0;
    };
    const long long limit = std::max<long long>(count, 100000);
    long long selected = 0;
    auto take = [&](int from, int to) {
        const long long span = from > to ? static_cast<long long>(from) - to : static_cast<long long>(to) - from;
        selected += span + 1;
        return selected <= limit;
    };
    auto tooMany = [&]() {
        out.pages.clear();
        out.error = util::format(L"More than %lld pages selected \u2014 shorten the range.", limit);
    };
    auto extendSpan = [&](int from, int to) {
        if (from <= to) {
            for (int p = from; p <= to; ++p)
                out.pages.push_back(p);
        } else {
            for (int p = from; p >= to; --p)
                out.pages.push_back(p);
        }
    };
    const std::wstring trimmed = trimPrintWide(rangeText);
    if (trimmed.empty()) {
        for (int p = 0; p < count; ++p)
            out.pages.push_back(p);
    } else {
        size_t start = 0;
        while (start <= trimmed.size()) {
            const size_t sep = trimmed.find_first_of(L",;", start);
            const std::wstring part = trimPrintWide(
                trimmed.substr(start, sep == std::wstring::npos ? std::wstring::npos : sep - start));
            if (!part.empty()) {
                std::wstring error;
                bool done = false;
                // Hyphenated-label ranges ("A-1-A-3"): try every '-' split where a side is a
                // hyphenated label (pdfcraft hyphenated_label_range).
                if (!hasLabel(part)) {
                    for (size_t dash = part.find(L'-'); dash != std::wstring::npos; dash = part.find(L'-', dash + 1)) {
                        const std::wstring first = trimPrintWide(part.substr(0, dash));
                        const std::wstring last = trimPrintWide(part.substr(dash + 1));
                        auto hyphenLabel = [&](const std::wstring& t) {
                            return t.find(L'-') != std::wstring::npos && hasLabel(t);
                        };
                        if (!hyphenLabel(first) && !hyphenLabel(last))
                            continue;
                        std::wstring e1, e2;
                        const int from = first.empty() ? 0 : printPageOf(first, count, labelIndex, longestLabel, e1);
                        const int to = last.empty() ? count - 1 : printPageOf(last, count, labelIndex, longestLabel, e2);
                        if (from >= 0 && to >= 0) {
                            if (!take(from, to)) {
                                tooMany();
                                return out;
                            }
                            extendSpan(from, to);
                            done = true;
                            break;
                        }
                    }
                }
                if (!done) {
                    if (hasLabel(part)) {
                        if (!take(0, 0)) {
                            tooMany();
                            return out;
                        }
                        const int p = printPageOf(part, count, labelIndex, longestLabel, error);
                        if (p < 0) {
                            out.error = error;
                            out.pages.clear();
                            return out;
                        }
                        out.pages.push_back(p);
                    } else {
                        const size_t dash = part.find(L'-');
                        if (dash == std::wstring::npos) {
                            if (!take(0, 0)) {
                                tooMany();
                                return out;
                            }
                            const int p = printPageOf(part, count, labelIndex, longestLabel, error);
                            if (p < 0) {
                                out.error = error;
                                out.pages.clear();
                                return out;
                            }
                            out.pages.push_back(p);
                        } else {
                            const std::wstring a = trimPrintWide(part.substr(0, dash));
                            const std::wstring b = trimPrintWide(part.substr(dash + 1));
                            const int from = a.empty() ? 0 : printPageOf(a, count, labelIndex, longestLabel, error);
                            if (from < 0) {
                                out.error = error;
                                out.pages.clear();
                                return out;
                            }
                            const int to = b.empty() ? count - 1 : printPageOf(b, count, labelIndex, longestLabel, error);
                            if (to < 0) {
                                out.error = error;
                                out.pages.clear();
                                return out;
                            }
                            if (!take(from, to)) {
                                tooMany();
                                return out;
                            }
                            extendSpan(from, to);
                        }
                    }
                }
            }
            if (sep == std::wstring::npos)
                break;
            start = sep + 1;
        }
    }
    // narrow(): subset by page number, then reverse.
    std::vector<int> narrowed;
    narrowed.reserve(out.pages.size());
    for (int p : out.pages) {
        if (subset == 1 && p % 2 != 0)
            continue;
        if (subset == 2 && p % 2 == 0)
            continue;
        narrowed.push_back(p);
    }
    if (reverse)
        std::reverse(narrowed.begin(), narrowed.end());
    out.pages = std::move(narrowed);
    if (out.pages.empty())
        out.error = L"No pages selected.";
    return out;
}

} // namespace

void Shell::drawPrintDialog()
{
    // Print dialog v2 (build 42): pdfcraft's print model adapted to the Windows driver
    // dialog - we own the page selection (range text with labels/positions, odd/even
    // subset, reverse) and the layout (Fit / Actual / Shrink / Custom %, or imposed
    // 2-up / 4-up / booklet sheets via Document::impose); the system dialog that follows
    // picks the printer, paper, copies and duplex.
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, L"Print", closed);
    if (closed) { closeDialog(); return; }
    DocumentTab* tab = activeTab();
    if (!tab || !tab->document || !tab->document->isOpen()) { closeDialog(); return; }
    const int count = tab->document->pageCount();
    if (count == 0) { closeDialog(); return; }

    // Page labels, cached per document (rebuilt when the document or its length changes).
    if (m_printLabelsDoc != tab->document.get() || m_printLabelsCount != count) {
        m_printLabelsDoc = tab->document.get();
        m_printLabelsCount = count;
        m_printLabelIndex.clear();
        m_printLabelLongest = 0;
        for (int i = 0; i < count; ++i) {
            std::wstring label = util::fromUtf8(tab->document->pageLabel(i));
            m_printLabelIndex.emplace(label, i);          // first page with a label wins
            m_printLabelLongest = std::max(m_printLabelLongest, label.size());
        }
    }

    const float x = r.left + 24, w = Ui::width(r) - 48;
    float y = y0 + 4.0f;
    ui.text(L"Pages to print:", Ui::rect(x, y, w, 20), 12.5f, m_theme.text);
    y += 22.0f;
    ui.textField("printrange", Ui::rect(x, y, w, 30), m_dialog.field1, L"All pages");
    y += 34.0f;
    ui.text(L"E.g. 1-3, 5, 8- \u2014 page labels (A-1) and positions in (n) work too; empty = all pages.",
            Ui::rect(x, y, w, 18), 11.0f, m_theme.textSecondary);
    y += 22.0f;
    const PrintPageSelection sel = selectPrintPages(count, m_dialog.field1, m_printLabelIndex,
                                                    m_printLabelLongest, m_printSubset, m_printReverse);
    int scalePct = 100;
    swscanf_s(m_dialog.field2.c_str(), L"%d", &scalePct);
    scalePct = std::clamp(scalePct, 1, 1600);
    std::wstring summary;
    if (!sel.error.empty()) {
        summary = sel.error;
    } else {
        const int n = static_cast<int>(sel.pages.size());
        if (m_printLayout == 4)
            summary = util::format(L"%d page(s) \u2192 %d sheet(s) at 2-up", n, (n + 1) / 2);
        else if (m_printLayout == 5)
            summary = util::format(L"%d page(s) \u2192 %d sheet(s) at 4-up", n, (n + 3) / 4);
        else if (m_printLayout == 6) {
            const int padded = ((n + 3) / 4) * 4;
            summary = util::format(L"%d page(s) \u2192 %d sheet(s) booklet (%d with blanks)", n, padded / 2, padded);
        } else {
            summary = util::format(L"%d page(s), one per sheet", n);
        }
    }
    ui.text(summary.c_str(), Ui::rect(x, y, w, 20), 12.0f,
            sel.error.empty() ? m_theme.textSecondary : rgb(0xC42B1C));
    y += 26.0f;
    const PrefOption subsets[] = { { L"All pages", nullptr }, { L"Odd only", nullptr }, { L"Even only", nullptr } };
    m_printSubset = prefSegmented(ui, m_theme, "printsubset", x, y, w, L"Subset",
                                  L"Page-number parity of the pages above", subsets, 3, m_printSubset);
    y += 54.0f;
    ui.text(L"Print last page first", Ui::rect(x, y + 5, 240, 20), 12.5f, m_theme.text);
    if (ui.textButton("printrev", m_printReverse ? L"Reverse order: On" : L"Reverse order: Off",
                      Ui::rect(r.right - 24 - 170, y, 170, 28), 12.0f, true))
        m_printReverse = !m_printReverse;
    y += 36.0f;
    const PrefOption single[] = { { L"Fit", nullptr }, { L"Actual size", nullptr }, { L"Shrink", nullptr }, { L"Custom", nullptr } };
    const int singleVal = m_printLayout < 4 ? m_printLayout : -1;
    const int singlePick = prefSegmented(ui, m_theme, "printsingle", x, y, w, L"Single page",
                                         L"One page per sheet", single, 4, singleVal);
    if (singlePick >= 0)
        m_printLayout = singlePick;
    y += 54.0f;
    const PrefOption multi[] = { { L"2-up", nullptr }, { L"4-up", nullptr }, { L"Booklet", nullptr } };
    const int multiVal = m_printLayout >= 4 ? m_printLayout - 4 : -1;
    const int multiPick = prefSegmented(ui, m_theme, "printmulti", x, y, w, L"Multiple per sheet",
                                        L"Imposed sheets \u2014 booklet: duplex, flip on short edge", multi, 3, multiVal);
    if (multiPick >= 0)
        m_printLayout = multiPick + 4;
    y += 54.0f;
    ui.text(L"Custom scale:", Ui::rect(x, y + 5, 110, 22), 12.5f, m_theme.text);
    ui.textField("printscale", Ui::rect(x + 114, y, 80, 30), m_dialog.field2, L"100");
    ui.text(L"% of actual size (Custom layout)", Ui::rect(x + 202, y + 5, 280, 22), 11.5f, m_theme.textSecondary);
    y += 38.0f;
    ui.text(L"Printer, paper, copies and duplex come from the system dialog that follows.",
            Ui::rect(x, y, w, 18), 11.0f, m_theme.textSecondary);

    const int button = dialogButtons(ui, m_theme, r, L"Print\u2026", L"Close");
    if (button == 2) { closeDialog(); return; }
    if (button == 1) {
        if (!sel.error.empty()) {
            toast(sel.error.c_str());
            return;
        }
        const std::vector<int> pages = sel.pages;
        const int layout = m_printLayout;
        closeDialog();
        printPages(pages, layout, scalePct);
    }
}

void Shell::drawLayerEditDialog()
{
    // New layer / rename layer (build 43): structural authoring of /OCProperties. The
    // name goes on the OCG dict; visibility-at-creation only applies to a new layer.
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, m_layerEditIsNew ? L"New layer" : L"Rename layer", closed);
    if (closed) { closeDialog(); return; }
    const float x = r.left + 24, w = Ui::width(r) - 48;
    float y = y0 + 4.0f;
    ui.text(L"Layer name:", Ui::rect(x, y, w, 20), 12.5f, m_theme.text);
    y += 22.0f;
    if (!m_ui->isFocused("layername"))
        m_ui->focus("layername");
    const bool enter = ui.textField("layername", Ui::rect(x, y, w, 30), m_dialog.field1, L"Layer name");
    y += 38.0f;
    if (m_layerEditIsNew) {
        m_layerEditVisible = prefSwitch(ui, m_theme, "layervis", x, y, w, L"Visible by default",
                                        L"Written to the /ON or /OFF list of the default configuration", m_layerEditVisible);
        y += 54.0f;
    }
    ui.text(m_layerEditIsNew
                ? L"Content is put on a layer by marking it: select a comment, then use its row in the Layers panel."
                : L"Every viewer shows the new name immediately; content keeps its layer.",
            Ui::rect(x, y, w, 36), 11.0f, m_theme.textSecondary, false,
            DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);

    const int button = dialogButtons(ui, m_theme, r, m_layerEditIsNew ? L"Add layer" : L"Rename", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (enter || button == 1) {
        const std::wstring nameW = [&] {
            const std::wstring& t = m_dialog.field1;
            const size_t b = t.find_first_not_of(L" \t\r\n");
            if (b == std::wstring::npos)
                return std::wstring();
            const size_t e = t.find_last_not_of(L" \t\r\n");
            return t.substr(b, e - b + 1);
        }();
        if (nameW.empty()) {
            toast(L"Give the layer a name first.");
            return;
        }
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document) { closeDialog(); return; }
        const std::string name = util::wideToUtf8(nameW);
        bool ok = false;
        if (m_layerEditIsNew) {
            const bool visible = m_layerEditVisible;
            ok = applyPageEdit(*tab, "Add layer", Document::Right::Modify,
                               [name, visible](Document& doc) { doc.createLayer(name, visible); });
        } else {
            const int num = m_layerEditNum, gen = m_layerEditGen;
            ok = applyPageEdit(*tab, "Rename layer", Document::Right::Modify,
                               [num, gen, name](Document& doc) { doc.renameLayer(num, gen, name); });
        }
        if (ok)
            toast(util::format(L"Layer \u201C%s\u201D %s.", nameW.c_str(),
                               m_layerEditIsNew ? L"created" : L"renamed").c_str());
        closeDialog();
    }
}

void Shell::printPages(const std::vector<int>& pages, int layout, int scalePct)
{
    log::info(L"print", util::format(L"print requested (%d pages, layout %d, scale %d%%)",
                                     static_cast<int>(pages.size()), layout, scalePct));
    DocumentTab* tab = activeTab();
    if (!tab || !tab->document || !tab->document->isOpen() || pages.empty()) {
        toast(L"Open a document to print it.");
        return;
    }
    // Imposed layouts (2-up, 4-up, booklet) print generated sheets: extract the selected
    // pages in print order, then impose (the print-production route).
    std::unique_ptr<Document> imposed;
    const Document* source = tab->document.get();
    std::vector<int> order = pages;
    const wchar_t* sheetWord = L"page";
    try {
        if (layout == 4 || layout == 5 || layout == 6) {
            auto sub = tab->document->extractPages(pages);
            imposed = layout == 6 ? sub->impose(2, true) : sub->impose(layout == 4 ? 2 : 4, false);
            order.clear();
            for (int i = 0; i < imposed->pageCount(); ++i)
                order.push_back(i);
            sheetWord = L"sheet";
        }
    } catch (const std::exception& e) {
        toast(util::fromUtf8(e.what()));
        return;
    }
    if (imposed)
        source = imposed.get();

    PRINTDLGW pd{};
    pd.lStructSize = sizeof(pd);
    pd.hwndOwner = m_hwnd;
    pd.Flags = PD_RETURNDC | PD_NOSELECTION | PD_NOPAGENUMS | PD_USEDEVMODECOPIESANDCOLLATE;
    if (!PrintDlgW(&pd))
        return;                                     // cancelled
    std::wstring printerName;
    if (pd.hDevNames) {
        if (const auto* names = static_cast<const DEVNAMES*>(GlobalLock(pd.hDevNames))) {
            printerName = std::wstring(reinterpret_cast<const wchar_t*>(names) + names->wDeviceOffset);
            GlobalUnlock(pd.hDevNames);
        }
    }
    HDC dc = pd.hDC;
    const int dpi = std::max(GetDeviceCaps(dc, LOGPIXELSX), GetDeviceCaps(dc, LOGPIXELSY));
    const int paperW = GetDeviceCaps(dc, HORZRES), paperH = GetDeviceCaps(dc, VERTRES);   // printable pixels
    DOCINFOW info{};
    info.cbSize = sizeof(info);
    info.lpszDocName = tab->title.c_str();
    if (StartDocW(dc, &info) <= 0) {
        DeleteDC(dc);
        GlobalFree(pd.hDevMode);
        GlobalFree(pd.hDevNames);
        toast(L"The print job could not be started.");
        return;
    }
    // Render each page at up to 300 dpi, flattened onto white. Placement per layout:
    // Fit into the printable area, Actual size (100% = page points at printer dpi),
    // Shrink = fit but never enlarge, Custom = a percentage of actual. Imposed sheets
    // always fit. Oversized placements centre-crop off the paper edge.
    const double ppp = std::min(dpi, 300) / 72.0;
    const double actualScale = static_cast<double>(dpi) / 72.0 / ppp;   // dest px per bitmap px at 100%
    int printed = 0;
    for (int p : order) {
        PageBitmap bmp;
        try {
            bmp = source->renderPage(p, ppp, false);
        } catch (const std::exception&) {
            continue;
        }
        if (bmp.empty())
            continue;
        const double fitScale = std::min(static_cast<double>(paperW) / bmp.width,
                                         static_cast<double>(paperH) / bmp.height);
        double scale = fitScale;
        if (layout == 1)
            scale = actualScale;
        else if (layout == 2)
            scale = std::min(fitScale, actualScale);
        else if (layout == 3)
            scale = actualScale * static_cast<double>(std::clamp(scalePct, 1, 1600)) / 100.0;
        const int w = std::max(1, static_cast<int>(bmp.width * scale)), h = std::max(1, static_cast<int>(bmp.height * scale));
        const int ox = (paperW - w) / 2, oy = (paperH - h) / 2;
        const int rowBytes = (bmp.width * 3 + 3) & ~3;
        std::vector<uint8_t> dib(static_cast<size_t>(rowBytes) * static_cast<size_t>(bmp.height), 0);
        for (int yy = 0; yy < bmp.height; ++yy) {
            const uint8_t* srcRow = bmp.pixels.data() + static_cast<size_t>(yy) * static_cast<size_t>(bmp.stride);
            uint8_t* dst = dib.data() + static_cast<size_t>(yy) * static_cast<size_t>(rowBytes);
            for (int px = 0; px < bmp.width; ++px, srcRow += 4, dst += 3) {
                const uint8_t a = srcRow[3];
                dst[0] = static_cast<uint8_t>(std::min<int>(255, srcRow[0] + (255 - a)));   // B
                dst[1] = static_cast<uint8_t>(std::min<int>(255, srcRow[1] + (255 - a)));   // G
                dst[2] = static_cast<uint8_t>(std::min<int>(255, srcRow[2] + (255 - a)));   // R
            }
        }
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = bmp.width;
        bmi.bmiHeader.biHeight = -bmp.height;         // top-down
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 24;
        bmi.bmiHeader.biCompression = BI_RGB;
        StartPage(dc);
        StretchDIBits(dc, ox, oy, w, h, 0, 0, bmp.width, bmp.height, dib.data(), &bmi, DIB_RGB_COLORS, SRCCOPY);
        EndPage(dc);
        ++printed;
    }
    EndDoc(dc);
    DeleteDC(dc);
    GlobalFree(pd.hDevMode);
    GlobalFree(pd.hDevNames);
    if (printed > 0)
        toast(util::format(L"Sent %d %s%s to %s.", printed, sheetWord, printed == 1 ? L"" : L"s",
                           printerName.empty() ? L"the printer" : printerName.c_str()));
}

} // namespace pdfbin
