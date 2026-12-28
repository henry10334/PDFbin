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
#include <cctype>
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
    case DialogKind::Properties:  m_dialog.rect = Ui::rect((m_width - 520) * 0.5f, (m_height - 480) * 0.5f, 520, 480); break;
    case DialogKind::Shortcuts:   m_dialog.rect = Ui::rect((m_width - 640) * 0.5f, (m_height - 520) * 0.5f, 640, 520); break;
    case DialogKind::Password:    m_dialog.rect = Ui::rect((m_width - 400) * 0.5f, (m_height - 200) * 0.5f, 400, 200); break;
    case DialogKind::GoToPage:    m_dialog.rect = Ui::rect((m_width - 320) * 0.5f, (m_height - 160) * 0.5f, 320, 160); break;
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
    case DialogKind::BookmarkTitle:  m_dialog.rect = Ui::rect((m_width - 420) * 0.5f, (m_height - 190) * 0.5f, 420, 190); break;
    case DialogKind::AnnotNote:      m_dialog.rect = Ui::rect((m_width - 440) * 0.5f, (m_height - 240) * 0.5f, 440, 240); break;
    case DialogKind::Ocr:            m_dialog.rect = Ui::rect((m_width - 520) * 0.5f, (m_height - 340) * 0.5f, 520, 340); break;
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
    case DialogKind::GoToPage:     drawPromptDialog(); break;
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
        const PrefOption themes[] = { { L"System", "monitor" }, { L"Light", "sun" }, { L"Dark", "moon" } };
        const int theme = prefSegmented(ui, m_theme, "pref-theme", bx, y, bw, L"Display theme",
                                        L"System follows the Windows app colour mode.", themes, 3, static_cast<int>(m_themeChoice));
        if (theme != static_cast<int>(m_themeChoice))
            setTheme(static_cast<ThemeChoice>(theme));
        y += rowStep;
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
    dialogHeader(ui, m_theme, r, L"Properties", closed);
    if (closed) { closeDialog(); return; }
    const DocumentTab* tab = activeTab();
    float y = r.top + 64;
    auto row = [&](const wchar_t* label, const std::wstring& value) {
        ui.text(label, Ui::rect(r.left + 24, y, 140, 22), 12.5f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        ui.text(value.c_str(), Ui::rect(r.left + 170, y, Ui::width(r) - 194, 22), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        y += 26;
    };
    if (tab && tab->document) {
        row(L"File name", tab->title);
        row(L"Location", tab->path);
        row(L"Title", util::fromUtf8(tab->document->metadata(meta::kTitle)));
        row(L"Author", util::fromUtf8(tab->document->metadata(meta::kAuthor)));
        row(L"Subject", util::fromUtf8(tab->document->metadata(meta::kSubject)));
        row(L"Keywords", util::fromUtf8(tab->document->metadata(meta::kKeywords)));
        row(L"Creator", util::fromUtf8(tab->document->metadata(meta::kCreator)));
        row(L"Producer", util::fromUtf8(tab->document->metadata(meta::kProducer)));
        row(L"Created", util::fromUtf8(tab->document->metadata(meta::kCreationDate)));
        row(L"Modified", util::fromUtf8(tab->document->metadata(meta::kModificationDate)));
        row(L"PDF version", util::fromUtf8(tab->document->metadata(meta::kFormat)));
        row(L"Pages", std::to_wstring(tab->document->pageCount()));
        row(L"Encryption", util::fromUtf8(tab->document->metadata(meta::kEncryption)));
    } else {
        ui.text(L"No document is open.", Ui::rect(r.left + 24, y, Ui::width(r) - 48, 22), 12.5f, m_theme.textSecondary);
    }
    if (dialogButtons(ui, m_theme, r, L"OK", nullptr) == 1)
        closeDialog();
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
    const bool password = m_dialog.kind == DialogKind::Password;
    bool closed = false;
    const float y0 = dialogHeader(ui, m_theme, r, password ? L"Password" : L"Go to page", closed);
    if (closed) { closeDialog(); return; }
    if (password) {
        ui.text(m_dialog.passwordError.empty() ? L"This document is encrypted. Enter its password:" : m_dialog.passwordError.c_str(),
                Ui::rect(r.left + 24, y0, Ui::width(r) - 48, 22), 12.5f, m_dialog.passwordError.empty() ? m_theme.text : rgb(0xC42B1C), false, DWRITE_TEXT_ALIGNMENT_LEADING);
    } else {
        const int count = pageCount();
        ui.text(util::format(L"Page number (1\u2013%d):", count).c_str(), Ui::rect(r.left + 24, y0, Ui::width(r) - 48, 22), 12.5f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    }
    const D2D_RECT_F field = Ui::rect(r.left + 24, y0 + 34, Ui::width(r) - 48, 32);
    if (!m_ui->isFocused("prompt"))
        m_ui->focus("prompt");
    const bool enter = ui.textField("prompt", field, m_dialog.field1, password ? L"Password" : L"1");
    const int button = dialogButtons(ui, m_theme, r, password ? L"Unlock" : L"Go", L"Cancel");
    const bool submit = enter || button == 1;
    if (button == 2) {
        closeDialog();
        return;
    }
    if (submit) {
        if (password) {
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
        } else {
            int page = 0;
            if (swscanf_s(m_dialog.field1.c_str(), L"%d", &page) == 1)
                goToPage(page - 1);
            closeDialog();
        }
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
// tesseract-ocr tessdata_fast project, fetched by tools\fetch_tessdata.ps1 into
// build\tessdata and installed to {app}\tessdata) is resolved by findOcrDataDir. The result
// is a searchable copy - the original document is untouched - opened in a new tab.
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
        ui.text(L"Creates a searchable copy: every page is rendered and read with Tesseract (via MuPDF).",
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
                       L"or browse to a tessdata folder (github.com/tesseract-ocr/tessdata_fast).", language.c_str());
    ui.text(status.c_str(), Ui::rect(r.left + 24, y, Ui::width(r) - 48, 40), 12.0f,
            found ? m_theme.textSecondary : rgb(0xC42B1C), false, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);
    y += 46.0f;
    ui.text(L"Recognition runs on this computer and can take a while on large documents; PDFbin is busy until it finishes.",
            Ui::rect(r.left + 24, y, Ui::width(r) - 48, 40), 12.0f, m_theme.textSecondary, false,
            DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);
    const int button = dialogButtons(ui, m_theme, r, L"Recognize text", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (enter || button == 1)
        runOcr();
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

// Add / rename a bookmark (engine addBookmark / renameBookmark). Add mode (m_bmPath empty) adds
// at the top level, going to the current page; rename mode retitles the bookmark at m_bmPath.
void Shell::drawBookmarkTitleDialog()
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = m_dialog.rect;
    bool closed = false;
    const bool rename = !m_bmPath.empty();
    const float y0 = dialogHeader(ui, m_theme, r, rename ? L"Rename bookmark" : L"Add bookmark", closed);
    if (closed) { closeDialog(); return; }
    if (!rename)
        ui.text(util::format(L"New top-level bookmark, going to page %d:", activeTab() ? activeTab()->page + 1 : 1).c_str(),
                Ui::rect(r.left + 24, y0, Ui::width(r) - 48, 22), 12.5f, m_theme.textSecondary);
    const D2D_RECT_F field = Ui::rect(r.left + 24, y0 + (rename ? 4 : 28), Ui::width(r) - 48, 32);
    if (!m_ui->isFocused("prompt"))
        m_ui->focus("prompt");
    const bool enter = ui.textField("prompt", field, m_dialog.field1, L"Bookmark title");
    const int button = dialogButtons(ui, m_theme, r, rename ? L"Rename" : L"Add", L"Cancel");
    if (button == 2) { closeDialog(); return; }
    if (enter || button == 1) {
        DocumentTab* tab = activeTab();
        const std::string title = util::wideToUtf8(m_dialog.field1);
        if (tab && tab->document && !title.empty()) {
            if (rename) {
                const std::vector<int> path = m_bmPath;
                applyPageEdit(*tab, "Rename bookmark", Document::Right::Assemble,
                              [path, title](Document& doc) { doc.renameBookmark(path, title); });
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
            result = source.ocrDocument(options);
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
        if (!pickSaveAsDestination(tab, dest))
            return SaveResult::Cancelled;   // the dialog was dismissed: nothing happened
    }
    try {
        tab.document->saveTo(dest);          // incremental when it can be, a full rewrite otherwise
    } catch (const std::exception& e) {
        m_lastSaveError = util::fromUtf8(e.what());
        return SaveResult::Failed;
    }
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
    auto doc = std::make_unique<Document>();
    try {
        doc->open(path);
    } catch (const std::exception& e) {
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
    // System -> Light -> Dark -> System (app/settings.rs). applyTheme runs on the next frame.
    switch (m_themeChoice) {
    case ThemeChoice::System: m_themeChoice = ThemeChoice::Light; break;
    case ThemeChoice::Light:  m_themeChoice = ThemeChoice::Dark; break;
    case ThemeChoice::Dark:   m_themeChoice = ThemeChoice::System; break;
    }
    m_themeDirty = true;
}

// ---- menu rows: checked and enabled (pdfcraft commands/catalog.rs `checked` / `enabled`) ---------------

bool Shell::commandNeedsDocument(CommandId id) const noexcept
{
    // pdfcraft's `Needs`: Document (the view, the pages, finding, the tools over a page),
    // Copying, Modification, Assembly, Annotate and TwoPageView all need a document open.
    switch (id) {
    case CommandId::FileSave: case CommandId::FileSaveAs: case CommandId::FileRevert: case CommandId::FileClose:
    case CommandId::FileCloseAll: case CommandId::FileProperties: case CommandId::FileWordCount: case CommandId::FilePrint:
    case CommandId::EditUndo: case CommandId::EditRedo: case CommandId::EditCopy: case CommandId::EditCopyComment:
    case CommandId::EditPasteComment: case CommandId::EditFind: case CommandId::EditReplace: case CommandId::EditAdvancedSearch:
    case CommandId::EditColumnSelect: case CommandId::EditSnapshot: case CommandId::EditAttach: case CommandId::EditClearForm:
    case CommandId::ViewZoomFitVisible: case CommandId::ViewZoomMarquee: case CommandId::ViewRotateCw: case CommandId::ViewRotateCcw:
    case CommandId::ViewZoomActualSize: case CommandId::ViewZoomPageLevel: case CommandId::ViewZoomFitWidth: case CommandId::ViewZoomFitHeight:
    case CommandId::ViewFirstPage: case CommandId::ViewLastPage: case CommandId::ViewBookmarks: case CommandId::ViewFocusPageInput:
    case CommandId::ViewDisplaySingle: case CommandId::ViewDisplayTwoUp: case CommandId::ViewDisplayContinuous: case CommandId::ViewDisplayGaps:
    case CommandId::ViewDisplayCover: case CommandId::ViewFitWidthScrolling: case CommandId::ViewFitOnePage:
    case CommandId::ViewPageThumbnails: case CommandId::ViewSplit: case CommandId::ViewCommentsList: case CommandId::ViewFormFields:
    case CommandId::ViewDockReset: case CommandId::ViewNextPage: case CommandId::ViewPreviousPage: case CommandId::ViewZoomIn:
    case CommandId::ViewZoomOut: case CommandId::ViewFitToggle:
    case CommandId::PagesOrganize: case CommandId::PagesInsertBlank: case CommandId::PagesInsert: case CommandId::PagesReplace:
    case CommandId::PagesExtract: case CommandId::PagesSplit: case CommandId::PagesDuplicate: case CommandId::PagesDelete:
    case CommandId::PagesRotate: case CommandId::PagesRotateBack: case CommandId::PagesRotateDialog: case CommandId::PagesReverse:
    case CommandId::PagesCrop: case CommandId::PagesBoxes: case CommandId::PagesNumber: case CommandId::PagesProperties:
    case CommandId::PagesBookmarkAdd: case CommandId::PagesBookmarkFromStructure: case CommandId::PagesBookmarkFromTextStyles:
    case CommandId::SignChangeSignature: case CommandId::SignChangeInitials: case CommandId::SignRemoveSignature: case CommandId::SignRemoveInitials:
    case CommandId::SignDigital: case CommandId::SignCertify: case CommandId::SignCertifyInvisible: case CommandId::SignAddField:
    case CommandId::SignValidate: case CommandId::SignPanel:
    case CommandId::ToolSelect: case CommandId::ToolHand: case CommandId::ToolEditText:
    case CommandId::EditHeaderFooter: case CommandId::EditWatermark:
    case CommandId::EditBackground: case CommandId::EditBates:
    case CommandId::ViewAttachments: case CommandId::ViewLayers: case CommandId::ViewSignatures:
    case CommandId::EditCreateLinks: case CommandId::EditRemoveLinks:
    case CommandId::ToolComment: case CommandId::ToolHighlightMark: case CommandId::ToolDrawRect:
    case CommandId::ToolDrawOval: case CommandId::ToolDrawLine: case CommandId::ToolDrawArrow:
    case CommandId::ToolDrawInk: case CommandId::ToolFreeText:
    case CommandId::AnnotFlatten: case CommandId::AnnotExportXfdf: case CommandId::AnnotImportXfdf:
    case CommandId::AnnotSummary: case CommandId::RedactMarkText: case CommandId::RedactApply:
    case CommandId::RedactClear: case CommandId::RedactSanitize: case CommandId::RedactRemoveHidden:
    case CommandId::RedactAudit:
    case CommandId::ScanRecognize: case CommandId::ScanEnhanceScanned:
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
    case CommandId::ViewSplit:            it.checked = false; break;      // no split view yet
    case CommandId::ViewThemeSystem:      it.checked = m_themeChoice == ThemeChoice::System; break;
    case CommandId::ViewThemeLight:       it.checked = m_themeChoice == ThemeChoice::Light; break;
    case CommandId::ViewThemeDark:        it.checked = m_themeChoice == ThemeChoice::Dark; break;
    case CommandId::ViewBookmarks:        it.checked = m_rightPanelOpen && m_rightPanel == RightPanelKind::Bookmarks; break;
    case CommandId::ViewPageThumbnails:   it.checked = m_rightPanelOpen && m_rightPanel == RightPanelKind::Pages; break;
    case CommandId::ViewCommentsList:     it.checked = m_rightPanelOpen && m_rightPanel == RightPanelKind::Comments; break;
    case CommandId::ViewFormFields:       it.checked = m_rightPanelOpen && m_rightPanel == RightPanelKind::Fields; break;
    default: break;
    }
    if (commandNeedsDocument(it.command) && !doc)
        it.disabled = true;
    if (it.command == CommandId::EditUndo)
        it.disabled = !doc || !tab->document->canUndo();
    if (it.command == CommandId::EditRedo)
        it.disabled = !doc || !tab->document->canRedo();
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
    clearSelection(tab);
    findReset();
    if (tab.document->pageCount() > 0 && tab.page >= tab.document->pageCount())
        tab.page = tab.document->pageCount() - 1;
    syncModified(tab);
    markRecoveryPending(tab);   // the edit is crash-recoverable once the snapshot flushes
    updateTitle();
    return true;
}

void Shell::runCommand(CommandId command)
{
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
    case CommandId::FileProperties:
        openDialog(DialogKind::Properties);
        break;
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
    case CommandId::ViewSplit:
        m_toolsPaneOpen = true;
        break;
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
        } else {
            SetWindowPos(m_hwnd, nullptr, m_restoreRect.left, m_restoreRect.top, m_restoreRect.right - m_restoreRect.left,
                         m_restoreRect.bottom - m_restoreRect.top, SWP_FRAMECHANGED | SWP_NOZORDER);
            m_fullScreen = false;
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
        if (DocumentTab* tab = activeTab(); tab && tab->document) {
            int marks = 0;
            applyPageEdit(*tab, "Apply redactions", Document::Right::Modify,
                          [&](Document& doc) { marks = doc.applyRedactions(); });
            if (marks >= 0)
                toast(util::format(L"Applied %d redaction%s.", marks, marks == 1 ? L"" : L"s"));
            rebuildTabModel(*tab);
        }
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
    case CommandId::FilePrint:
        printDocument();
        break;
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

void Shell::printDocument()
{
    DocumentTab* tab = activeTab();
    if (!tab || !tab->document || !tab->document->isOpen() || tab->document->pageCount() == 0) {
        toast(L"Open a document to print it.");
        return;
    }
    const int pageCount = tab->document->pageCount();
    PRINTDLGW pd{};
    pd.lStructSize = sizeof(pd);
    pd.hwndOwner = m_hwnd;
    pd.Flags = PD_ALLPAGES | PD_PAGENUMS | PD_NOSELECTION | PD_USEDEVMODECOPIESANDCOLLATE | PD_RETURNDC;
    pd.nMinPage = 1;
    pd.nMaxPage = static_cast<WORD>(pageCount);
    pd.nFromPage = 1;
    pd.nToPage = static_cast<WORD>(pageCount);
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
    int first = 1, last = pageCount;
    if ((pd.Flags & PD_PAGENUMS) != 0) {
        first = std::clamp(static_cast<int>(pd.nFromPage), 1, pageCount);
        last = std::clamp(static_cast<int>(pd.nToPage), first, pageCount);
    }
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
    // Render each page at up to 240 dpi, flattened onto white, and centre it on the paper.
    const double ppp = std::min(dpi, 240) / 72.0;
    int printed = 0;
    for (int p = first - 1; p < last; ++p) {
        PageBitmap bmp;
        try {
            bmp = tab->document->renderPage(p, ppp, false);
        } catch (const std::exception&) {
            continue;
        }
        if (bmp.empty())
            continue;
        const double scale = std::min(static_cast<double>(paperW) / bmp.width, static_cast<double>(paperH) / bmp.height);
        const int w = std::max(1, static_cast<int>(bmp.width * scale)), h = std::max(1, static_cast<int>(bmp.height * scale));
        const int ox = (paperW - w) / 2, oy = (paperH - h) / 2;
        const int rowBytes = (bmp.width * 3 + 3) & ~3;
        std::vector<uint8_t> dib(static_cast<size_t>(rowBytes) * static_cast<size_t>(bmp.height), 0);
        for (int y = 0; y < bmp.height; ++y) {
            const uint8_t* src = bmp.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(bmp.stride);
            uint8_t* dst = dib.data() + static_cast<size_t>(y) * static_cast<size_t>(rowBytes);
            for (int x = 0; x < bmp.width; ++x, src += 4, dst += 3) {
                const uint8_t a = src[3];
                dst[0] = static_cast<uint8_t>(std::min<int>(255, src[0] + (255 - a)));   // B
                dst[1] = static_cast<uint8_t>(std::min<int>(255, src[1] + (255 - a)));   // G
                dst[2] = static_cast<uint8_t>(std::min<int>(255, src[2] + (255 - a)));   // R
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
        toast(util::format(L"Sent %d page%s to %s.", printed, printed == 1 ? L"" : L"s",
                           printerName.empty() ? L"the printer" : printerName.c_str()));
}

} // namespace pdfbin
