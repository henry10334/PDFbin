// Shell: PDFbin's main window, laid out as pdfcraft's AppShell (docs/UI_SPEC.md).
#pragma once
#include <windows.h>
#include <d2d1_1.h>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <map>
#include <set>
#include <vector>
#include "core/app_settings.h"
#include "core/find/find_matches.h"
#include "core/layout/page_layout.h"
#include "engine/document.h"
#include "ui/menus.h"
#include "ui/theme.h"
#include "ui/ui.h"
#include "page_cache.h"
#include "shell_select.h"
#include "core/find/find_matches.h"

namespace pdfbin {

enum class Mode { AllTools, Read, Edit, Convert, Sign };
enum class ThemeChoice : uint8_t { System, Light, Dark, Black };
enum class RightPanelKind : uint8_t { None, Comments, Bookmarks, Pages, Fields, Layers, Attachments, Signatures, Tags, Models3d };
enum class Tool : uint8_t { Select, Hand, Comment, Draw, Highlight, EditText,
                             DrawRect, DrawOval, DrawLine, DrawArrow, DrawInk, FreeText, RedactMark,
                             Cloud, Stamp, Measure, AddField, Marquee };
// The Preferences default for a newly opened document (Documents > Default page display), as
// settings.ini stores it: 0 single page (one page at a time), 1 two-page view (a spread at a
// time), 2 continuous (single pages scrolling), 3 two-up (spreads scrolling). A document's own
// view (display, continuous, cover, gaps) lives in its DocumentTab, as pdfcraft keeps a View per
// document.

struct QuickToolDef {
    Tool tool;
    const char* icon;
    const wchar_t* label;
    const char* key;        // nullptr = no single-key chord
};

// A comment in the Comments panel (pdfcraft's comments_panel entries).
struct CommentEntry {
    int page = 0;                  // 1-based
    std::wstring typeLabel;        // "Note", "Highlight" …
    const char* typeIcon;          // Lucide name
    uint32_t tint = 0xE88A1A;      // icon tint
    std::wstring author;
    std::wstring body;
    std::wstring timestamp;        // "2026-09-30 15:32"
    std::wstring status;           // "", "Open", "Resolved", "Accepted"
    std::vector<CommentEntry> replies;
};

struct DocumentTab {
    std::wstring path;             // empty = untitled
    std::wstring title;            // file name for the tab
    std::unique_ptr<Document> document;
    bool modified = false;
    bool passwordPrompted = false;
    // The document's base is not its file (a recovery snapshot or an OCR copy opened in a new
    // tab): it counts as modified until it is saved to a file, so the close guard asks.
    bool unsavedBase = false;
    // Notice banner for this tab (empty = none): form fields / encrypted / tagged PDF.
    std::wstring bannerText;
    bool bannerDismissed = false;
    // Crash recovery (shell.cpp): the snapshot file recovery\<recoveryId>.pdf holds the
    // working state of an unsaved document; recoveryPending marks edits not yet flushed to
    // it, recoveryPage the page last written to the recovery manifest (recovery.ini).
    std::wstring recoveryId;
    bool recoveryPending = false;
    bool recoverySnapshot = false;      // a snapshot file for this tab currently exists
    ULONGLONG recoveryDirtyTick = 0;    // GetTickCount64 of the last edit that set the pending flag
    int recoveryPage = -1;
    // View state (per tab, as pdfcraft keeps a View per document).
    int page = 0;                  // 0-based current page
    // The view (pdfcraft `PageViewState` / `DocView`): the scroll offset in content points, the zoom
    // (1.0 = 100 %, 96/72 screen points per page point) or the fit that gives it, the quarter turn,
    // the layout and what shows.
    float scrollX = 0.0f;          // content points scrolled sideways (a row wider than the view)
    float scrollY = 0.0f;          // content points scrolled down
    float zoom = 1.0f;             // 1.0 = 100 %
    layout::Fit fit = layout::Fit::Width;   // Width / Page refit as the view resizes; None keeps `zoom`
    int rotation = 0;              // view rotation, 0/90/180/270
    layout::Display display = layout::Display::Single;   // single pages or two-page spreads
    bool continuous = true;        // every page scrolls past; off shows one row (a page or spread) at a time
    bool cover = false;            // two-page view: the first page stands alone
    bool pageGaps = true;          // separate pages with a gap and a shadow
    std::vector<int> back, forward;            // view history: pages left for Previous / Next view
    // The layout of the last frame (content points; shell_page.cpp rebuildLayout).
    std::vector<layout::Size> sizes;           // page sizes as the view shows them, points
    int sizesRotation = -1;                    // the rotation `sizes` were built for
    layout::PlacedLayout placed;               // placePages() of `sizes` at `layoutScale`
    layout::Row row{ 0, 0 };                   // the pages that show: all when continuous, else the current row
    double layoutScale = layout::SCREEN_POINTS_PER_POINT;   // screen points per page point of `placed`
    layout::ScrollRange range;                 // where the view can scroll over `placed`
    // What the next frame does first (pdfcraft `state.go_to`, a turn's edge, a key's `across`).
    int goTo = -1;                             // show this page's row from its top (-1 = nothing pending)
    bool goToBottom = false;                   // ... or, turned back into, from its end
    bool across = false;                       // a key turn at a side edge: start at the edge come from
    // A rectangle to centre on (pdfcraft `GoTo::Rect`, Fit visible): page points as shown, on `rectPage`.
    int rectPage = -1;
    double rectX0 = 0.0, rectY0 = 0.0, rectX1 = 0.0, rectY1 = 0.0;
    // The viewport the last frame laid the pages out for, and the part of a wheel notch not yet a turn / step.
    int viewW = 0, viewH = 0;
    float wheelCarry = 0.0f;
    // A zoom's anchor (pdfcraft `zoom_about`): the point `anchorI` of the view keeps the page point
    // (`anchorR` of page `anchorPage`) under it.
    int anchorPage = -1;
    double anchorRX = 0.0, anchorRY = 0.0, anchorIX = 0.0, anchorIY = 0.0;
    std::vector<AnnotationInfo> annotations;
    std::vector<OutlineEntry> outline;
    std::vector<FieldInfo> fields;
    // Links of `linksPage` (loaded on demand) and the Select tool's text selection (shell_select.h).
    int linksPage = -1;
    std::vector<LinkInfo> links;
    // Annotation details of `annotsPage` (loaded on demand, for move/resize hit-testing).
    int annotsPage = -1;
    std::vector<Document::AnnotDetail> annots;
    std::optional<TextSelection> selection;        // the selected glyphs, if any
    bool selectAll = false;                        // Select All over the whole document (no highlight)
    TextSelectGesture gesture;                     // the drag in progress
    std::vector<LayerInfo> layers;
    int selLayerUi = -1;                                 // Layers panel: selected row (index into layers)
    std::vector<std::string> labels;
    // /Trans + /Dur per page (the presenter, build 46), loaded on demand.
    std::vector<PageTransitionInfo> transitions;
    const void* transitionsDoc = nullptr;          // the document `transitions` was loaded for
    // The Tags panel (build 48): structure-tree rows and the filter/selection.
    std::vector<Document::TagEntry> tags;
    int tagSel = -1;
    std::wstring tagFilter;
    // The 3D models panel (build 50): the document's 3D annotations.
    std::vector<Document::Annot3dInfo> models3d;
};

class Shell {
public:
    Shell(HINSTANCE instance);
    ~Shell();
    Shell(const Shell&) = delete;
    Shell& operator=(const Shell&) = delete;

    int run(int showCommand);
    void setInitialFile(const std::wstring& path) { m_initialFile = path; }

private:
    // ---- window ------------------------------------------------------------------
    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) noexcept;
    LRESULT handleMessage(UINT msg, WPARAM wParam, LPARAM lParam);
    void createWindow(int showCommand);
    void onSize();
    void invalidate() noexcept { if (m_hwnd) InvalidateRect(m_hwnd, nullptr, FALSE); }
    void render();
    void renderError(const std::wstring& message);

    // ---- frame pieces (docs/UI_SPEC.md §2) -------------------------------------------
    void layout();                                   // computes the frame geometry
    // Settings (%APPDATA%\PDFbin\settings.ini).
    void loadSettings();                             // start-up: read the file, apply it to the live members
    void persistSettings();                          // copy the live members into the file
    void resetSettings();                            // Preferences > Advanced: back to the defaults
    void settingsChanged() { persistSettings(); invalidate(); }
    void applyOpenDefaults(DocumentTab& tab) const;  // default zoom of the Preferences for a new document
    EngineOptions engineOptions() const;              // the Rendering settings as MuPDF options
    void applyEngineSettings();                       // push them to the engine, drop cached pages
    void restoreSession();                           // reopen the documents of the last session
    // Crash recovery: unsaved work is snapshotted into %TEMP%\PDFbin\recovery (workingFileBytes
    // per dirty/untitled tab, plus recovery.ini listing every open tab) so a crash - unlike a
    // clean quit, which clears it - can be recovered on the next launch.
    std::wstring recoveryDirectory();                // %TEMP%\PDFbin\recovery, created; "" on failure
    void assignRecoveryId(DocumentTab& tab);
    void markRecoveryPending(DocumentTab& tab);       // an edit happened: snapshot it when due
    void flushRecoverySnapshots(bool force = false);  // timer: write due snapshots, refresh the manifest
    bool writeRecoverySnapshot(DocumentTab& tab);     // one tab's workingFileBytes -> recovery\<id>.pdf
    void writeRecoveryManifest();                     // recovery.ini from the open tabs
    void deleteRecoverySnapshot(const std::wstring& id);
    void clearRecoverySnapshots();                    // clean quit (or recovery switched off)
    bool restoreRecoveredDocuments();                 // start-up: reopen a crashed session's tabs
    bool tabUnsaved(const DocumentTab& tab) const noexcept;  // modified flag, unsaved base, or dirty journal
    void drawFrame();
    void drawTitleBar();
    void drawModeBar();
    void drawToolsPane();
    void drawToolsPaneList();
    void drawToolOptions();
    void drawPageArea();
    void drawRightPanel();
    void drawViewRail();
    void drawToolPalette();
    void drawHomeView();
    void drawAllToolsView();
    void drawFindBar();
    void drawPopups();                               // menus, page display menu, context menus
    void drawDialogs();
    void drawToasts();
    void drawCommandPalette();
    D2D_RECT_F paletteCardRect() const noexcept;   // the palette's card, centred at the top of the window
    void openPalette(const std::wstring& query);    // opens the palette on `query`: every opener goes through here
    void openDisplayMenu();
    D2D_RECT_F findBarRect() const noexcept;
    D2D_RECT_F bannerRect() const noexcept;          // the active tab's notice banner ({} = none showing)
    bool bannerVisible() const noexcept;             // active tab has a banner that was not dismissed
    void rebuildPaletteEntries();

    // ---- popups -------------------------------------------------------------------
    // An open popup and its open submenu(s), a chain that persists across frames so every level
    // keeps its own highlighted row while the pointer is inside its submenu.
    struct Popup {
        D2D_RECT_F rect{};
        int menuIndex = -1;          // top-level menu index for menu popups (100 = display menu)
        std::vector<ui::MenuItem> items;
        int highlighted = -1;        // highlighted row; sticks while the pointer is in the submenu
        std::unique_ptr<Popup> child;      // the open submenu
        int childRow = -1;                 // the row of `items` whose submenu `child` shows
        bool fromMenuButton = false;       // the Menu button's dropdown (shows the button pressed)
        std::vector<D2D_RECT_F> openRects; // root only: every open popup rect, root first (per frame)
    };
    void openMenuDropdown();              // the Menu button's vertical list of File, Edit, Pages, ...
    void openItemsPopup(const D2D_RECT_F& anchor, std::vector<ui::MenuItem> items);
    void closePopup() noexcept { m_popup.reset(); }
    void drawPopup(Popup& popup, std::vector<D2D_RECT_F>& openRects, bool root);
    bool popupHasFocus() const noexcept { return m_popup.has_value(); }

    // ---- commands -----------------------------------------------------------------
    bool handleAccelerators(int key, bool ctrl, bool shift, bool alt);
    float tabWidth(const DocumentTab& tab);
    std::vector<ui::MenuItem> tabContextMenu(size_t index) const;
    std::vector<std::wstring> pageLabels() const;
    void runCommand(ui::CommandId command);
    void executeMenuCommand(ui::CommandId command, const std::wstring& parameter = {});
    void openFile();
    bool pickFileAny(std::wstring& out, const wchar_t* title);                    // any file, for attachments
    bool pickSavePath(std::wstring& out, const wchar_t* title, const wchar_t* filter, const wchar_t* defExt,
                      const std::wstring& initialName = {});
    bool attachFileFromDisk();                                                     // Edit > Attach file: pick + addAttachment
    void openPath(const std::wstring& path);
    void closeTab(size_t index);
    void activateTab(size_t index);
    void updateTitle();
    void toast(const std::wstring& message);
    bool hasDocument() const noexcept { return m_active < m_tabs.size(); }
    DocumentTab* activeTab() noexcept { return hasDocument() ? &m_tabs[m_active] : nullptr; }
    const DocumentTab* activeTab() const noexcept { return hasDocument() ? &m_tabs[m_active] : nullptr; }
    ui::Graphics& graphics() noexcept { return m_graphics; }
    int currentPage() const noexcept { const DocumentTab* t = activeTab(); return t ? t->page : 0; }
    int pageCount() const noexcept { const DocumentTab* t = activeTab(); return t && t->document ? t->document->pageCount() : 0; }
    void goToPage(int page);
    // The Select tool (shell_select.cpp): pdfcraft's TextSelectTool.
    void noteClick();
    // Presenter (build 46): load the tab's /Trans+/Dur cache when its document changed.
    void ensureTransitions(DocumentTab& tab);
    // /Dur auto-advance + a click's deferred turn; called from the 500 ms timer.
    void presenterStep();
    // Draw-time turn detection: when the shown page changed and its /Trans should
    // play, returns the info and progress (progress < 0 = no turn this frame).
    bool presenterTurnInfo(PageTransitionInfo& info, float& progress);
    // Paints a turn in progress over pageRect: outgoing snapshot + incoming cache
    // bitmap, piece by piece. False = nothing drawn (caller uses the normal path).
    bool drawTurnPage(DocumentTab& tab, int pageIndex, const D2D_RECT_F& pageRect,
                      const PageTransitionInfo& info, float progress, float ppp);
    // Split view (build 47): the second pane's tab by its Document identity, and
    // keeping it filled (the next tab after the main one) while split lasts.
    DocumentTab* splitTab();
    void ensureSplitTab();
    // The pages draw (one tab into one area): interactive adds the find and
    // selection overlays and the presenter turn; the second pane draws plain.
    void drawPagesFor(DocumentTab& tab, const D2D_RECT_F& area, bool interactive);
    void clearSelection(DocumentTab& tab) noexcept;
    void selectPress(DocumentTab& tab, int page, const PageMap& map, bool column, bool shift, int clicks);
    std::optional<TextSelection> unitRun(const DocumentTab& tab, const TextSelectGesture& g, int headPage, int hit,
                                         std::optional<float> endX) const;
    bool nudgeSelection(bool forward, bool horizontal);   // Shift + arrow: the selection's head moves
    void selectDrag(DocumentTab& tab, int page, const PageMap& map);
    void selectRelease(DocumentTab& tab);
    void paintSelection(ui::Ui& ui, const DocumentTab& tab, int page, const PageMap& map);
    std::string selectionText(const DocumentTab& tab, const TextSelection& selection) const;
    std::string documentText(const DocumentTab& tab) const;
    void copySelection();
    void selectAllText();
    // Print dialog v2 (build 42): our dialog collects range/layout/subset, then the OS
    // dialog picks printer/paper/copies/duplex; execution honours Fit/Actual/Shrink/Custom
    // or imposed sheets (2-up, 4-up, booklet via the engine's impose()).
    void printPages(const std::vector<int>& pages, int layout, int scalePct);
    void drawPrintDialog();                              // File > Print (range + layout)
    void drawLayerEditDialog();                          // Layers panel: new/rename layer
    void drawTagEditDialog();                            // Tags panel: a tag's type/title
    void drawHairlinesDialog();                          // Print production: fix hairlines
    void drawConvertColoursDialog();                     // Print production: convert colours
    void drawXfaInfoDialog();                          // Forms: XFA packets + extract
    void extractModel3dRow(DocumentTab& tab, int index);   // 3D models panel: save one model
    void drawPageLabelsDialog();                         // Pages menu: logical page labels (build 44)
    void loadLabelEditorFields();                        // Page labels: editor fields <- selected row
    void openLink(const LinkInfo& link);
    // The floating mini-menu over a text selection (highlight / underline / strikethrough /
    // copy / web+AI search / dictionary / edit text) and its actions.
    void drawSelectionMenu();                          // called at the end of drawPageArea
    void drawTextBoxEditor();                          // the inline add-text box, while typing
    void beginTextBox(int page, float vx, float vy);   // start an inline text box at a view point
    void commitTextBox(bool handToSelect = false);   // commit the typed box as a FreeText annotation (build 51)
    void setDefaultPdfHandler(bool on);                // register/unregister PDFbin for .pdf (per user)
    void drawAiPopup();                                // the "search the web / AI" popup
    void markupSelection(Document::AnnotKind kind);    // highlight / underline / strikethrough
    void webSearchSelection();                         // sets m_aiPopup + m_aiQuery + m_aiUrl
    void openEditTextLineDialog();                     // Edit text on the selected line(s)
    void drawEditTextLineDialog();
    void openAddTextDialog(int page, float vx, float vy);   // Add text at the clicked point
    void drawAddTextDialog();
    // Stamp dialogs (pdfcraft edit marks.rs; engine applyHeaderFooter/applyWatermark/
    // applyBackground/applyBates + remove* in edit_content.cpp).
    void drawHeaderFooterDialog();
    void drawWatermarkDialog();
    void drawBackgroundDialog();
    void drawBatesDialog();
    void drawWordCountDialog();                            // File > Word count (engine wordCount)
    void drawPageNumberDialog();                           // Pages > Number (engine numberPages)
    void drawOcrDialog();                                  // Scan & OCR: recognize text (MuPDF pdfocr + Tesseract)
    void drawOcrVerifyDialog();                            // Scan & OCR: correct recognized text (direct Tesseract)
    void drawOptimizeDialog();                             // File > Optimize > Advanced optimization
    void drawProtectDialog();                              // File > Protect > Password protection
    void drawUnlockOwnerDialog();                          // File > Protect > Unlock owner password
    void drawRecentFilesDialog();                          // File > Open recent
    void drawExtractPagesDialog();                         // Pages > Extract
    void drawSplitPagesDialog();                           // Pages > Split
    void drawPagesMoveDialog();                            // Pages > Move pages
    void drawRotatePagesDialog();                          // Pages > Rotate
    void drawPageBoxesDialog();                            // Pages > Crop / Page boxes
    void drawPagePropertiesDialog();                       // Pages > Page properties (rotation, transitions)
    void drawFieldAddDialog();                             // form field placement (name + options, then drag)
    void drawFieldPropsDialog();                           // Edit > Forms > Field properties
    void drawCalcOrderDialog();                            // Edit > Forms > Calculation order
    void drawFormDataDialog();                             // Edit > Forms > Export form data
    void drawSignDialog();                                 // Sign > Digitally sign / Certify
    void drawSignStampDialog();                            // Sign > Change signature / initials
    void drawSignClearDialog();                            // Sign > Clear a signature
    void drawJavaScriptDialog();                           // Tools > Automation > JavaScript console
    void drawDocScriptsDialog();                           // Tools > Automation > Document scripts
    void drawActionWizardDialog();                         // Tools > Automation > Action Wizard
    void drawInitialViewDialog();                          // Pages > Initial view
    void drawReportDialog();                               // generic read-only report (audits, checks, logs)
    void drawMeasureScaleDialog();                         // View > Measurements > Drawing scale
    void drawReadingOptionsDialog();                       // Tools > Accessibility > Reading options
    void drawSetAltTextDialog();                           // Tools > Accessibility > Set image alt text
    void drawAddLinkDialog();                              // Edit > Add link
    void drawStampNameDialog();                            // stamp placement name prompt
    void drawAnnotPropsDialog();                           // comment properties (Comments panel)
    void drawAttachmentDescDialog();                       // attachment description prompt
    void drawNewTextDocDialog();                           // File > New > From text
    void drawFillTextDialog();                             // Sign > Fill & Sign > Text
    void drawPrinterMarksDialog();                         // Tools > Standards & print > Printer marks
    void drawRedactOptionsDialog();                        // Edit > Redact > Apply / Properties
    void drawFromImagesOptionsDialog();                    // File > New from images (resolution / page size)
    void drawRecolorTextDialog();                          // Edit > Recolor selected text
    void showReport(const std::wstring& title, std::vector<std::wstring> lines);  // opens the generic report
    bool pickFilesFiltered(std::vector<std::wstring>& out, const wchar_t* title, const wchar_t* filter);  // multi-select picker
    bool saveExport(const std::vector<uint8_t>& bytes, const wchar_t* title, const wchar_t* filter, const wchar_t* defExt);  // save-export helper
    void combinePathsIntoTab(const std::vector<std::wstring>& paths, const wchar_t* title);  // File > New/Combine multiple
    void insertDocumentIntoActive(std::unique_ptr<Document> src, const std::wstring& title);  // combine into the active tab (or a new one)
    void openInFolder(const std::wstring& folder);  // Home pinned folders: the file picker, starting in that folder
    void insertImagesIntoActive(const std::vector<std::wstring>& paths);          // Combine > Images
    bool saveOptimizedCopy(DocumentTab& tab, int imageDpi, bool downsample);    // File > Optimize
    void placeFillSign(const char* kind, const std::wstring& text);             // Fill & Sign marks at the page centre
    void checkForUpdates();                              // Help > Check for updates (WinINet + GitHub)
    DocumentTab* tabAt(size_t index) noexcept { return index < m_tabs.size() ? &m_tabs[index] : nullptr; }
    void runOcr();                                         // the OCR dialog's submit: current file or m_ocrFiles
    bool pickPdfFiles(std::vector<std::wstring>& out);     // multi-select PDF picker (Recognize in multiple files)
    bool pickFolder(std::wstring& out);                    // tessdata folder chooser for the OCR dialog
    bool findOcrDataDir(const std::wstring& language, std::wstring& folder) const;  // folder holding <language>.traineddata
    void openDocumentTab(std::unique_ptr<Document> doc, const std::wstring& title,
                         const std::wstring& path, int page);  // a ready-made document as a new tab (OCR copy, recovery)
    void drawBookmarkTitleDialog();                        // add / rename a bookmark (engine addBookmark/renameBookmark)
    void drawAnnotNoteDialog();                            // add / edit / reply to a comment (engine addAnnotation / setAnnotationContents / addAnnotationReply)
    void openAnnotNoteDialog(int page, float vx, float vy);          // new sticky note at a point
    void openAnnotNoteDialog(Document::AnnotRef ref, bool reply);    // edit / reply to an existing comment
    // Drawing tools (engine addAnnotation): press-drag-release on the page area.
    void drawToolPress(DocumentTab& tab, int page, float vx, float vy);
    void drawToolDrag(DocumentTab& tab, int page, float vx, float vy);
    void drawToolRelease(DocumentTab& tab, int page, float vx, float vy);
    bool pickImageAt(DocumentTab& tab, int page, float vx, float vy);  // select the image under the point
    void commitImageMove(DocumentTab& tab);            // finish a dragged image (one undo step)
    void deleteSelectedImage();                        // Delete key with an image selected
    void drawSelectedImage(ui::Ui& ui, const DocumentTab& tab, int page, const PageMap& map);
    // Annotation move/resize (Select/Hand tools): cache, hit-test, drag, commit, overlay.
    void drawSelectedAnnot(ui::Ui& ui, const DocumentTab& tab, int page, const PageMap& map);
    void ensureAnnotCache(DocumentTab& tab, int page);
    bool annotHitTest(const DocumentTab& tab, int page, const PageMap& map, float sx, float sy,
                      Document::AnnotRef& ref, int& handle) const;
    void annotPress(DocumentTab& tab, int page, const D2D_RECT_F& pageRect, float sx, float sy);
    void annotDragTo(float vx, float vy);
    void drawLiveDrawing(ui::Ui& ui, const DocumentTab& tab, int page, const PageMap& map);  // drag preview (build 51)
    void openAnnotProps(const Document::AnnotRef& ref);   // prefill + open comment properties (build 51)
    void commitAnnotDrag(DocumentTab& tab);
    void clearAnnotSelection();
    bool annotSelectionValid(const DocumentTab& tab) const;
    D2D_RECT_F m_selMenu{};                            // the mini-menu's rect (hit-tested as a floater)
    bool m_selMenuVisible = false;
    bool m_aiPopup = false;                            // the web/AI search popup is showing
    D2D_RECT_F m_aiPopupRect{};
    HWND m_webViewPopup = nullptr;                     // the in-app WebView2 (Chromium) overlay, if shown
    ULONGLONG m_webOpenedAt = 0;                       // when that view was created (build 52 watchdog)
    D2D_RECT_F m_webEmbedRect{};                       // its rect in client coords (close button, re-dock)
    void layoutWebEmbed();                             // re-dock the overlay at the page area's right edge
    std::wstring m_aiQuery;                            // the selected text, as searched
    std::wstring m_aiUrl;                              // google.com/ai?q=... or google.com/search?q=... encoded
    std::string m_aiText;                              // selected text (UTF-8) the URL is built from
    bool m_aiMode = true;                              // title-bar toggle: true = Google AI, false = Google Search
    int m_editLinePage = -1;                           // the Edit text dialog's target page
    std::vector<int> m_editLines;                      // the target line indices on that page (1 = line edit)
    std::array<float, 4> m_editRect{};                 // their union rect (view points), for a multi-line rewrite
    int m_addTextPage = -1;                            // the Add text dialog's placement
    float m_addTextX = 0, m_addTextY = 0;              // view points (the click), y at the text top
    // Stamp dialog fields (header/footer, watermark, background, Bates numbering).
    std::wstring m_hf[6];                              // header L/C/R, then footer L/C/R
    std::wstring m_hfSize = L"8", m_hfMargin = L"36";  // font size (pt), margin (pt)
    std::wstring m_wmText, m_wmSize = L"48", m_wmOpacity = L"0.30", m_wmColor = L"BFBFBF";
    std::wstring m_bgColor = L"FFF3B0", m_bgOpacity = L"1.0";
    std::wstring m_batesPrefix, m_batesSuffix, m_batesStart = L"1", m_batesDigits = L"6", m_batesSize = L"10";
    // Page-number dialog (Pages > Number) and bookmark add/rename.
    std::wstring m_pnFrom, m_pnTo, m_pnPrefix, m_pnFirst = L"1";
    int m_pnStyle = 0;                                     // Document::LabelStyle
    std::vector<int> m_bmPath;                             // bookmark being renamed (empty = add at top level)
    // Annotation note dialog + drawing-tool drag state.
    Document::AnnotRef m_annotRef{};                       // comment being edited / replied to
    bool m_annotReply = false;
    int m_annotPage = -1; float m_annotX = 0, m_annotY = 0;   // new note's placement (view points)
    // Build 33: engine features surfaced in the UI (dialog state and one-shot tool settings).
    bool m_homeView = false;                               // HomeOpen: the start view over open tabs
    bool m_columnSelect = false;                           // Edit > Column select (Alt does the same per drag)
    std::vector<std::wstring> m_pinnedFolders;             // File > Pin folder (history.ini)
    std::vector<std::wstring> m_reportLines;               // the generic report dialog's body
    std::wstring m_reportTitle;
    float m_reportScroll = 0.0f;
    int m_protPrinting = 2, m_protChanges = 0, m_protAlg = 0;   // Protect dialog choices
    bool m_protCopy = false, m_protAccess = true;
    std::wstring m_optDpi = L"150";                        // Optimize dialog
    bool m_optDownsample = true;
    std::wstring m_signFieldName, m_signPfx, m_signReason, m_signLocation;  // Sign dialog
    bool m_signCertify = false;
    std::wstring m_signText, m_initialsText;               // Fill & Sign signature appearances
    std::wstring m_fillText;                               // Fill & Sign > Text prompt
    std::wstring m_stampName = L"Approved";                // stamp tool prompt
    Document::MeasureKind m_measureKind = Document::MeasureKind::Distance;  // measure tool
    double m_measureNum = 1.0, m_measureDen = 1.0;
    double m_measureY = 0.0, m_measureAreaFactor = 1.0;     // 0 Y = same as X; area multiplier
    std::wstring m_measureScaleY, m_measureScaleArea;      // Drawing scale dialog fields
    std::vector<std::array<float, 2>> m_measurePts;          // accumulated Angle/Radius/Diameter clicks
    int m_measurePtsPage = -1;
    std::wstring m_measureUnit = L"pt";
    bool m_measureSnapOn = false;
    std::wstring m_measureScaleNum = L"1", m_measureScaleDen = L"1", m_measureScaleUnit = L"pt";
    Document::FieldKind m_pendingFieldKind = Document::FieldKind::Text;     // field placement tool
    std::wstring m_pendingFieldName, m_pendingFieldOptions;
    std::wstring m_selectedField;                          // Fields panel selection
    std::optional<Document::AnnotSpec> m_clipAnnot;        // Edit > Copy comment
    Document::AnnotRef m_propAnnot{};                      // comment properties dialog target
    std::wstring m_apAuthor, m_apSubject, m_apOpacity = L"1", m_apColor;
    bool m_apHidden = false;
    std::wstring m_attKey;                                 // attachment description dialog target
    int m_boxWhich = 1, m_boxMode = 1;                     // Page boxes dialog (PageBox / Remove-Rect-Margins)
    std::wstring m_boxV[4];
    bool m_boxAllPages = false;
    std::wstring m_ppStyle, m_ppDuration = L"1";           // Page properties dialog
    bool m_ppHorizontal = true, m_ppInward = true;
    int m_ppRotation = 0;
    int m_ivNav = 0, m_ivLayout = 0, m_ivMag = 0;          // Initial view dialog
    int m_ivNonFull = 0;                                   // navigation shown after full screen exits
    std::vector<std::pair<std::wstring, std::wstring>> m_wizardActions;  // named saved wizard actions
    std::wstring m_wizName;                                // wizard dialog: name for saving steps
    float m_wizScroll = 0.0f;                              // wizard dialog: saved-actions list scroll
    std::vector<std::wstring> m_pendingImages;             // from-images options dialog
    bool m_pendingImagesInsert = false;                    // true = insert into active, false = new doc
    int m_imgResMode = 0;                                  // 0 embedded, 1 = explicit dpi
    std::wstring m_imgDpi = L"150";
    int m_imgPageMode = 0;                                 // 0 image sized, 1 = fixed page
    std::wstring m_imgFixedW = L"595", m_imgFixedH = L"842";
    std::wstring m_ivPercent = L"100", m_ivPage = L"1", m_ivLanguage;
    bool m_ivFitWin = false, m_ivCenter = false, m_ivFull = false, m_ivTitle = false,
         m_ivHideMenu = false, m_ivHideToolbar = false, m_ivHideUI = false, m_ivRtl = false;
    std::wstring m_jsOut;                                  // JavaScript console output
    std::wstring m_scriptName;                             // Document scripts selection
    std::wstring m_altIndex = L"0", m_altText;             // Set image alt text dialog
    std::wstring m_roLanguage;                             // Reading options dialog
    bool m_roTitle = true;
    std::wstring m_fpNewName, m_fpLabel, m_fpValue;        // Field properties dialog
    bool m_fpReadOnly = false, m_fpRequired = false;
    std::wstring m_calcOrderText;                          // Calculation order dialog
    int m_formFmt = 0;                                     // Form data export format index
    int m_rotateChoice = 0;                                // Rotate pages dialog
    int m_splitMode = 0;                                   // Split dialog: 0 = every N pages, 1 = before pages
    std::wstring m_pmMargin = L"36";                       // Printer marks dialog
    bool m_pmCrop = true, m_pmReg = true, m_pmBars = true, m_pmInfo = true;
    bool m_redactBlack = true, m_redactText = true;        // Redact options dialog
    int m_redactImage = 1, m_redactLine = 1;
    size_t m_tabSelectIndex = 0;                           // TabSelect (palette parameter channel)
    bool m_drawing = false;
    int m_drawPage = -1;
    float m_drawSX = 0, m_drawSY = 0, m_drawCX = 0, m_drawCY = 0;
    std::vector<std::array<float, 2>> m_inkPts;            // freehand stroke points (view)
    // Colour for markup annotations and drawn shapes (AnnotSpec.color), chosen in the
    // selection mini-menu's palette.
    float m_markupColor[3] = { 1.0f, 0.84f, 0.0f };
    bool m_colorPalette = false;                          // the mini-menu's palette row is open
    Document::AnnotKind m_lastMarkupKind = Document::AnnotKind::Highlight;
    // Inline add-text box (EditText tool on empty page): a thin-bordered box on the page while
    // typing; committed into the page content (Document::addTextBox) on Enter / click-away.
    bool m_tbActive = false;
    int m_tbPage = -1;
    float m_tbAX = 0, m_tbAY = 0;                         // box anchor in view points
    float m_tbW = 160.0f, m_tbH = 24.0f;                   // box size in view points
    std::wstring m_tbText;
    D2D_RECT_F m_tbRect{};                                // last drawn screen rect (hit-testing / moving)
    bool m_tbMoving = false;
    float m_tbSX = 0, m_tbSY = 0, m_tbStartVX = 0, m_tbStartVY = 0;
    int m_selImagePage = -1, m_selImageIndex = -1;     // the selected image (Edit text tool), -1 = none
    bool m_imgDragging = false;
    float m_imgDragX = 0, m_imgDragY = 0;              // view point where the image drag started
    float m_imgCurX = 0, m_imgCurY = 0;                // view point the drag has reached
    std::array<float, 4> m_imgOrigRect{};              // the image's rect in view points when picked
    // The selected annotation (Select/Hand tools): tab index + AnnotRef + rect snapshot in
    // view points. Dragging it (body) or its handles moves/resizes it on release.
    Document::AnnotRef m_selAnnot{};
    int m_selAnnotTab = -1;
    float m_selAnnotX0 = 0, m_selAnnotY0 = 0, m_selAnnotX1 = 0, m_selAnnotY1 = 0;
    bool m_annotDrag = false;
    int m_annotHandle = 0;                             // 0 = body, 1..8 = NW,N,NE,E,SE,S,SW,W
    float m_annotPressX = 0, m_annotPressY = 0;        // view point where the drag started
    float m_annotLiveX0 = 0, m_annotLiveY0 = 0, m_annotLiveX1 = 0, m_annotLiveY1 = 0;
    int m_overAnnotHandle = -1;                        // hover hit (cursor), -1 = none
    bool m_keepAnnotSel = false;                       // applyPageEdit keeps the selection (our own move)
    void drawThumbnailsPanel(DocumentTab& tab, const D2D_RECT_F& body, float w);
    // ---- page view (pdfcraft canvas/PageView port; shell_page.cpp) ------------------------------
    layout::LayoutOptions layoutOptions(const DocumentTab& tab) const noexcept;
    layout::PageSpacing pageSpacing() const noexcept;
    float wheelLine() const noexcept;             // pdfcraft: 100 points a wheel notch x the scroll speed
    float keyLine() const noexcept;               // pdfcraft: 40 points an arrow key x the scroll speed
    void ensureSizes(DocumentTab& tab) const;     // the pages' sizes as the view shows them (points)
    void rebuildLayout(DocumentTab& tab);         // sizes, the fit or zoom's scale, placePages, the scroll range
    bool applyPending(DocumentTab& tab);          // a pending go-to / turn / zoom anchor sets the offset; true when placed
    void setZoomPercent(float percent);           // a typed zoom: Fit::None, anchored on the view's centre
    void zoomStep(bool larger, bool atPointer = false);   // Zoom In / Out: the ladder's next rung, anchored on the centre (the pointer for a wheel)
    void fitVisible();                            // View > Zoom > Fit visible: the page's ink bounds (pdfcraft `fit_visible`)
    void revealPageRect(DocumentTab& tab, int page, float x0, float y0, float x1, float y1);   // pdfcraft `reveal_rect`
    void findEnsure(DocumentTab& tab);            // searches on over the frames; follows the first match
    void findReveal(const DocumentTab& tab);      // the current match comes to the view
    void findStep(bool forward);                  // Find Next / Find Previous across the document
    void findReset();                             // the bar closed: no matches, nothing searched
    void zoomAbout(float factor, bool atPointer); // Ctrl / Alt + wheel about the pointer
    void scrollToPage(DocumentTab& tab, int page);// pdfcraft `view.go_to`: the page's row from its top
    void turnRow(DocumentTab& tab, bool forward, bool fromSide);// pdfcraft `view.step`: the next / previous row
    void stepPage(bool forward);                  // View > Next / Previous page: a turn, remembered
    bool viewHistory(bool forward);               // View > Previous / Next view (Alt+Left / Alt+Right)
    void decorateMenuItem(ui::MenuItem& it);      // checked / disabled from the active view's state
    bool commandNeedsDocument(ui::CommandId id) const noexcept;
    D2D_RECT_F pageRectOf(const DocumentTab& tab, int page) const;   // screen rect of a laid-out page
    // The shown part of the page under a window point (-1 off every page), with its screen rect.
    int pageUnder(const DocumentTab& tab, float x, float y, D2D_RECT_F& rect) const;
    // The mapping between a laid-out page's text layer and its screen rect (view rotation applied).
    PageMap pageMapFor(const DocumentTab& tab, int page, const D2D_RECT_F& screen) const;
    void rebuildTabModel(DocumentTab& tab);
    // Pages-menu / tool-pane commands whose engine half is done (pdfcraft `organize`): runs `fn`
    // as one undo step titled `label` and refreshes everything an edit can touch. False (with a
    // toast) when the engine refused the edit.
    bool applyPageEdit(DocumentTab& tab, const char* label, Document::Right right, const std::function<void(Document&)>& fn);
    void applyTheme();
    void setTheme(ThemeChoice choice);
    void setAccent(ui::AccentChoice choice);
    void cycleTheme() noexcept;
    void setMode(Mode mode);
    void showPanel(RightPanelKind kind);

    // ---- dialogs ------------------------------------------------------------------
    enum class DialogKind : uint8_t { None, About, Preferences, Properties, Password, Shortcuts, UnsavedChanges, RevertConfirm, EditTextLine, AddText, HeaderFooter, Watermark, Background, Bates, WordCount, PageNumber, BookmarkTitle, AnnotNote, Ocr,
                                      Optimize, Protect, UnlockOwner, RecentFiles, ExtractPages, SplitPages, PagesMove, RotatePages, PageBoxes, PageProperties, FieldAdd, FieldProps, CalcOrder, FormData, Sign, SignStamp, SignClear, JavaScript, DocScripts, ActionWizard, InitialView, Report, MeasureScale, ReadingOptions, SetAltText, AddLink, StampName, AnnotProps, AttachmentDesc, NewTextDoc, FillText, PrinterMarksD, RedactOptionsD, RecolorText, FromImagesOpt, OcrVerify, Print, LayerEdit, PageLabels, TagEdit, HairlinesD, ConvertColoursD, XfaInfoD };
    struct Dialog {
        DialogKind kind = DialogKind::None;
        D2D_RECT_F rect{};
        std::wstring field1, field2;      // password / page input
        bool field2Selected = false;
        int prefTab = 0;
        std::wstring passwordError;
        std::wstring pendingPath;
    };
    void openDialog(DialogKind kind);
    void closeDialog() noexcept { m_dialog.kind = DialogKind::None; }
    void drawAboutDialog();
    void drawPreferencesDialog();
    void drawPropertiesDialog();
    void drawShortcutsDialog();
    void drawPromptDialog();
    void drawUnsavedChangesDialog();
    void drawRevertConfirmDialog();
    // The save flow behind File > Save / Save as / the close guard (pdfcraft `save_then`): the
    // document goes to its own file (or, when it has none, the destination from the Save As
    // dialog); `markSaved` in the engine keeps the undo history. `m_lastSaveError` carries the
    // reason when it returns Failed.
    enum class SaveResult { Saved, Failed, Cancelled };
    std::wstring m_lastSaveError;
    bool pickSaveAsDestination(const DocumentTab& tab, std::wstring& choice);
    SaveResult saveTabCommit(DocumentTab& tab, bool ask);
    void noteTabSaved(DocumentTab& tab, const std::wstring& path);
    void syncModified(DocumentTab& tab);
    void revertDocument(DocumentTab& tab);
    // The unsaved-changes question (pdfcraft `UnsavedChangesDialog`, unsaved.rs wording): asked
    // per document, one at a time, before the pending operation closes it; each answer re-scans
    // for the next document that still has unsaved changes.
    enum class PendingClose : uint8_t { None, CloseTab, CloseOtherTabs, CloseAllTabs, Quit };
    PendingClose m_pendingClose = PendingClose::None;
    size_t m_closeTarget = 0;           // CloseTab: the tab to ask about
    size_t m_unsavedTab = 0;            // the tab the open question is about
    size_t m_revertTab = 0;             // the tab the revert question is about
    std::wstring m_unsavedError;        // why the last save failed, shown under the message
    void eraseTab(size_t index);        // erase a tab without asking
    void beginClose(PendingClose action, size_t target = 0);
    void askNextUnsaved();              // opens the question for the next dirty tab, or finishes
    void finishPendingClose();
    void answerUnsavedChanges(int answer);   // 0 Don't Save, 1 Save, 2 Cancel

    // ---- model --------------------------------------------------------------------
    HINSTANCE m_instance = nullptr;
    std::wstring m_initialFile;
    HWND m_hwnd = nullptr;
    bool m_running = false;
    bool m_rendering = false;              // render() re-entrancy guard (build 51)
    float m_dpi = 96.0f;
    float m_scale = 1.0f;              // DIP per pixel
    float m_width = 1280.0f, m_height = 800.0f;   // window size in DIPs

    ui::Graphics m_graphics;
    ui::Theme m_theme = ui::Theme::lightTheme();
    ThemeChoice m_themeChoice = ThemeChoice::System;
    ui::AccentChoice m_accentChoice = ui::AccentChoice::Orange;
    core::AppSettings m_settings;                    // persisted settings (typed)
    std::wstring m_settingsPath;                     // settings.ini: next to PDFbin.exe, else %APPDATA%\PDFbin (empty = none)
    std::wstring m_historyPath;                      // history.ini (open documents, recent files), same folder
    ui::Input m_input;
    std::unique_ptr<ui::Ui> m_ui;
    bool m_systemDark = false;
    bool m_themeDirty = false;

    // Layout (DIPs), recomputed every frame.
    static constexpr float kTitleBarHeight = 42.0f;
    static constexpr float kModeBarHeight = 50.0f;
    static constexpr float kToolsPaneWidth = 272.0f;
    static constexpr float kRailWidth = 52.0f;
    static constexpr float kRightPanelWidth = 320.0f;
    static constexpr float kPaletteWidth = 48.0f;
    D2D_RECT_F m_titleBar{}, m_modeBar{}, m_body{}, m_toolsPane{}, m_pageArea{},
               m_rightPanelRect{}, m_rail{}, m_palette{};
    bool m_chromeHidden = false;                    // mode bar folded away by the ^ button (session only)
    bool m_toolsPaneOpen = true;                    // restored from the settings at start-up
    float m_toolsPaneWidth = kToolsPaneWidth;
    bool m_rightPanelOpen = false;
    RightPanelKind m_rightPanel = RightPanelKind::None;
    float m_rightPanelWidth = kRightPanelWidth;
    bool m_railOnRight = true;
    bool m_fullScreen = false;
    bool m_wasMaximizedBeforeFullScreen = false;
    // Presenter (full screen, build 46; pdfcraft's canvas/presenter.rs): /Trans
    // transitions + /Dur auto-advance + pointer hiding. m_presentPage is the page
    // the engine last settled on (-1 = unsettled); m_turnFrame/m_turnBitmap hold
    // the outgoing page's pixels/D2D form while a turn plays.
    int m_presentPage = -1;
    ULONGLONG m_presentShownAtMs = 0;
    ULONGLONG m_presentAdvancedAtMs = 0;
    int m_turnFromPage = -1;
    PageBitmap m_turnFrame;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> m_turnBitmap;
    int m_turnBitmapPage = -1;
    ULONGLONG m_turnStartMs = 0;
    float m_turnDuration = 0.0f;
    PageTransitionInfo m_turnInfo;
    ULONGLONG m_presentPendingAtMs = 0;
    bool m_presentPendingForward = true;
    ULONGLONG m_lastPointerMoveMs = 0;
    bool m_pointerHidden = false;
    // Split view (build 47): the page area's right half shows a second tab
    // (m_splitDoc identifies it across tab-vector moves). View-only there:
    // wheel scrolls/zooms it, a click swaps it into the main pane.
    bool m_splitView = false;
    const Document* m_splitDoc = nullptr;
    D2D_RECT_F m_splitArea{};
    int m_tagEditIndex = -1;               // Tags panel: the row TagEdit edits
    // Print production dialogs (build 49): convert-colours target (0 gray,
    // 1 RGB, 2 CMYK) and the hairlines draft's cached preview count.
    int m_convTarget = 2;
    bool m_hlType3 = false, m_hlPatterns = false;
    std::string m_hlCountKey;
    std::wstring m_hlCountText;
    // XFA information dialog (build 50): the cached xfaInfo() and packet pick.
    Document::XfaInfo m_xfaInfo;
    int m_xfaPacketSel = 0;
    RECT m_restoreRect{};

    // Tabs and modes.
    std::vector<DocumentTab> m_tabs;
    size_t m_active = 0;
    Mode m_mode = Mode::AllTools;
    Tool m_tool = Tool::Select;
    Tool m_toolBeforeHand = Tool::Select;
    bool m_spaceHeld = false;
    bool m_allToolsView = false;            // the "View more" tile grid
    int m_selectedGroup = -1;               // index into kToolGroups, -1 = quick list
    std::vector<std::wstring> m_recentFiles;

    // View state mirrored for the rail.
    float m_zoomPercent = 100.0f;
    std::wstring m_pageInput;
    bool m_pageInputDirty = false;
    std::wstring m_zoomInput;

    // Page rendering.
    PageCache m_pages;
    PageCache m_thumbs{ size_t{64} << 20 };   // page thumbnails (Pages panel), 64 MiB of bitmaps
    int m_clickCount = 0;            // presses in quick succession at one spot (double/triple click)
    ULONGLONG m_lastClickTick = 0;
    float m_lastClickX = -1.0e9f, m_lastClickY = -1.0e9f;
    bool m_overLink = false;         // the pointer is over a link: hand cursor
    int m_overLinkIndex = -1;        // ... its index in the tab's links
    D2D_RECT_F m_pageRect{};                // the current page's rect in window DIPs (for the banner / hit tests)
    // The notice banner itself lives on its tab (DocumentTab::bannerText/bannerDismissed):
    // a shell-global banner showed the previous document's notice over the next one.
    int m_highlightFields = 0;              // count of fields to outline when the banner's button was used
    // Crash recovery (shell.cpp): the snapshot folder and manifest, created lazily.
    std::wstring m_recoveryDir;
    std::wstring m_recoveryManifest;
    int m_recoveryCounter = 0;
    // OCR dialog (shell_cmds.cpp): the chosen tessdata folder ("" = auto: exe\tessdata,
    // the exe folder, then TESSDATA_PREFIX) and, for a multiple-files run, the picked files.
    std::wstring m_ocrDataDir;
    int m_ocrEngine = 0;                                   // OCR dialog: 0 = MuPDF pdfocr, 1 = direct Tesseract
    int m_ocrPsm = 0;                                      // OCR dialog/verify: segmentation choice index
    std::map<int, std::vector<Document::OcrWord>> m_ocrReviewWords;   // OCR verify: recognized words per page
    std::map<int, std::vector<std::wstring>> m_ocrReviewText;         // OCR verify: editable word texts per page
    std::set<int> m_ocrVerifyTried;                        // OCR verify: pages already attempted
    int m_ocrVerifyPage = -1;                              // OCR verify: page being reviewed
    float m_ocrVerifyScroll = 0.0f;
    std::wstring m_ocrDictText;                          // OCR verify dictionary (';' separated, persisted)
    std::wstring m_ocrDictCache;                         // last parsed text of m_ocrDictText
    std::set<std::wstring> m_ocrDictSet;                 // parsed dictionary (lower-cased words)
    bool m_ocrRegionDrag = false;                        // dragging a region on the verify page image
    float m_ocrRegionSX = 0, m_ocrRegionSY = 0, m_ocrRegionEX = 0, m_ocrRegionEY = 0;   // screen points
    int m_ocrPendingWord = -1;                           // word to scroll into view (image box click)
    int m_printLayout = 0;                               // Print: 0 fit, 1 actual, 2 shrink, 3 custom %, 4 = 2-up, 5 = 4-up, 6 booklet
    int m_printSubset = 0;                               // Print: 0 all, 1 odd, 2 even (by page number)
    bool m_printReverse = false;                         // Print: reverse page order
    int m_layerEditNum = -1, m_layerEditGen = 0;         // Layer dialog: OCG being renamed
    bool m_layerEditIsNew = false;                       // Layer dialog: creating vs renaming
    bool m_layerEditVisible = true;                      // Layer dialog (new): default visibility
    // Properties dialog (build 44): editable information fields and custom-property drafts.
    std::wstring m_propTitle, m_propAuthor, m_propSubject, m_propKeywords, m_propCreator, m_propProducer;
    std::wstring m_propCustomKey, m_propCustomVal;
    float m_propScroll = 0.0f;
    // Bookmark properties (BookmarkTitle rename mode, build 44).
    std::wstring m_bmPage, m_bmColor;
    bool m_bmBold = false, m_bmItalic = false, m_bmOpen = false;
    // Page labels editor (build 44): the working copy, edited until Apply.
    struct PageLabelRow { int start = 0; int style = 0; std::wstring prefix; int first = 1; };
    std::vector<PageLabelRow> m_labelRows;
    int m_labelSel = -1;
    int m_labelStyle = 0;                   // editor style chips (all six LabelStyle values)
    std::wstring m_labelStart, m_labelPrefix, m_labelFirst;
    float m_labelScroll = 0.0f;
    std::map<std::wstring, int> m_printLabelIndex;       // Print: page label -> first page index (cached)
    size_t m_printLabelLongest = 0;                      // Print: longest label (lookup guard)
    const Document* m_printLabelsDoc = nullptr;          // Print: labels cached for this document...
    int m_printLabelsCount = -1;                         // ...at this page count
    bool m_ocrMultiple = false;
    std::vector<std::wstring> m_ocrFiles;

    // Palette / find / popups.
    D2D_RECT_F m_paletteDragStart{};
    bool m_paletteDragging = false;
    float m_paletteX = 0.0f, m_paletteY = 14.0f;
    bool m_findOpen = false;
    std::wstring m_findText, m_replaceText;
    bool m_findCaseSensitive = false, m_findWholeWords = false;
    // The search (pdfcraft `FindMatches` over the pages' matches, craft-libs text/find/matches.rs):
    // every page's matches for the query searched so far, searched on over the frames from the
    // page shown when it started, the current match in document order while it follows the view.
    find::FindMatches m_find;
    std::vector<std::vector<SearchHit>> m_findMatches;
    int m_findPagesDone = 0;
    std::wstring m_findSearched;                      // the query m_findMatches are for ("" = none)
    bool m_findSearchedCase = false, m_findSearchedWords = false, m_findSearchedDiacritics = true;
    bool m_findReplaceExpanded = false;
    std::optional<Popup> m_popup;
    D2D_RECT_F m_menuButtonRect{}, m_displayButtonRect{}, m_searchButtonRect{}, m_appearanceRect{}, m_tabCloseRect{}, m_paletteButtonRect{};
    std::vector<ui::Menu> m_menus;
    D2D_RECT_F m_searchFieldRect{}, m_pageFieldRect{}, m_zoomFieldRect{}, m_toolsSearchRect{},
               m_toolSearchFieldRect{};
    bool m_paletteOpen = false;             // command palette (Ctrl K)
    std::wstring m_paletteQuery;
    std::wstring m_toolsQuery;
    int m_paletteHighlighted = 0;
    float m_toolsScroll = 0.0f;
    float m_rightPanelScroll = 0.0f;
    std::vector<std::wstring> m_paletteEntries;
    std::vector<ui::CommandId> m_paletteCommands;
    std::vector<std::wstring> m_paletteGroups;
    std::vector<std::wstring> m_palettePaths;

    Dialog m_dialog;
    struct Toast { std::wstring message; ULONGLONG until; };
    std::vector<Toast> m_toasts;

    bool m_dropVeil = false;
    bool m_draggingToolsSplit = false, m_draggingPanelSplit = false;
    bool m_toolDragging = false;
    RECT m_lastCaptionHover{};
    bool m_captionDragging = false;
    bool m_captionDragMaximized = false;   // the drag began on a maximised window
    POINT m_captionDragStart{};            // screen coordinates (GetCursorPos)
    POINT m_captionGrabClient{};           // where in the title bar the grab happened (px)
    RECT m_captionWindowStart{};
    bool m_tabsDragging = false;
    size_t m_tabDragIndex = 0;
    float m_tabDragX = 0.0f;

};

} // namespace pdfbin
