// Menu bar and dropdown menus (menus.rs). A Menu is a list of items; items may carry a
// shortcut, a checked flag, a submenu, or be separators. Popups are drawn by Shell.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace pdfbin::ui {

enum class CommandId : uint32_t {
    None = 0,
    // File
    FileNewBlank, FileNewFromFile, FileNewMultiple, FileNewImages, FileNewClipboard,
    FileOpen, FileOpenRecent, FileClearRecent, FilePinFolder,
    CombineFile, CombineMultiple, CombineSeparate, CombineImages, CombineClipboard,
    FileSave, FileSaveAs, FileRevert, FileClose, FileCloseAll, FileExit,
    OptimizeReduce, OptimizeAdvanced, FileProperties, FileWordCount, FilePrint,
    // Edit
    EditUndo, EditRedo, EditCopy, EditCopyComment, EditPasteComment, EditFind, EditReplace, EditAdvancedSearch,
    EditColumnSelect, EditSnapshot, EditAttach, EditClearForm, EditPreferences,
    EditCreateLinks, EditRemoveLinks,
    // View
    ViewZoomFitVisible, ViewZoomMarquee, ViewRotateCw, ViewRotateCcw,
    ViewZoomActualSize, ViewZoomPageLevel, ViewZoomFitWidth, ViewZoomFitHeight,
    ViewFirstPage, ViewLastPage, ViewRightPanel, ViewBookmarks,
    ViewFocusPageInput, ViewPreviousView, ViewNextView,
    ViewDisplaySingle, ViewDisplayTwoUp, ViewDisplayContinuous, ViewDisplayGaps, ViewDisplayCover,
    ViewFitWidthScrolling, ViewFitOnePage,
    ViewThemeSystem, ViewThemeLight, ViewThemeDark,
    ViewSidePanel, ViewPageThumbnails, ViewToolsPane, ViewSplit, ViewCommentsList, ViewFormFields, ViewDockReset,
    ViewAttachments, ViewLayers, ViewSignatures,
    ViewFullScreen, ViewReadMode,
    ViewNextPage, ViewPreviousPage, ViewZoomIn, ViewZoomOut, ViewFitToggle, ViewRailLeft, ViewRailRight,
    ViewPalette,
    // Pages
    PagesOrganize, PagesInsertBlank, PagesInsert, PagesReplace, PagesExtract, PagesSplit, PagesDuplicate, PagesDelete,
    PagesRotate, PagesRotateBack, PagesRotateDialog, PagesReverse, PagesCrop, PagesBoxes, PagesNumber, PagesProperties,
    PagesBookmarkAdd, PagesBookmarkFromStructure, PagesBookmarkFromTextStyles,
    // Sign
    SignChangeSignature, SignChangeInitials, SignRemoveSignature, SignRemoveInitials, SignDigital, SignCertify,
    SignCertifyInvisible, SignAddField, SignValidate, SignPanel,
    // Window
    WindowNextTab, WindowPreviousTab, WindowCloseTab, WindowCloseOtherTabs, WindowCloseAllTabs, WindowCopyPath,
    WindowShowInFolder, WindowDuplicateTab, WindowMinimize, WindowMaximize, WindowClose,
    // Help
    HelpShortcuts, HelpAppPage, HelpGitHub, HelpWebsite, HelpDiscord, HelpCheckUpdates, HelpAbout,
    // Tools
    ToolGroup, ToolSelect, ToolHand, ToolEditText,
    ToolComment, ToolHighlightMark, ToolDrawRect, ToolDrawOval, ToolDrawLine, ToolDrawArrow, ToolDrawInk, ToolFreeText,
    // Annotations & redaction (pdfcraft annot / redact)
    AnnotFlatten, AnnotExportXfdf, AnnotImportXfdf, AnnotSummary,
    RedactMarkText, RedactApply, RedactClear, RedactSanitize, RedactRemoveHidden, RedactAudit,
    // Stamps (pdfcraft edit marks.rs): header/footer, watermark, background, Bates numbering
    EditHeaderFooter, EditWatermark, EditBackground, EditBates,
    // Scan & OCR (pdfcraft ocr): Tesseract recognition through MuPDF's pdfocr writer
    ScanRecognize, ScanRecognizeMultiple, ScanEnhanceScanned, ScanEnhanceImage,
    // Title bar / tab strip
    TabOpen, TabClose, TabSelect, HomeOpen, AppearanceCycle, SettingsOpen, CommentsToggle, PagesToggle,
    CommentsClose, BookmarksToggle,
};

struct MenuItem {
    const wchar_t* label = nullptr;   // nullptr = separator; L"…" suffix marks dialogs
    CommandId command = CommandId::None;
    const wchar_t* shortcut = nullptr; // L"Ctrl+O"
    bool checked = false;
    bool disabled = false;
    bool bold = false;                 // default action
    const wchar_t* recentPath = nullptr; // for File ▸ Open recent entries
    std::vector<MenuItem> submenu;
};

struct Menu {
    const wchar_t* title;
    std::vector<MenuItem> items;
};

// The full menu bar in pdfcraft's order: File, Edit, View, Sign, Window, Help. Edit ▸ Pages is
// a submenu of Edit in pdfcraft's menu bar; PDFbin shows it as its own top-level "Pages" entry
// between Edit and View so the Organize tools are one click away, exactly as pdfcraft's
// "Edit ▸ Pages" submenu lists them.
std::vector<Menu> buildMenus();

// Human-readable accelerator text for the Windows conventions PDFbin binds.
const wchar_t* shortcutFor(CommandId command) noexcept;

} // namespace pdfbin::ui
