#include "ui/menus.h"

namespace pdfbin::ui {

namespace {

MenuItem item(const wchar_t* label, CommandId command, const wchar_t* shortcut = nullptr)
{
    MenuItem m;
    m.label = label;
    m.command = command;
    m.shortcut = shortcut;
    return m;
}

MenuItem sep()
{
    return MenuItem{};
}

MenuItem menu(const wchar_t* title, std::vector<MenuItem> items)
{
    MenuItem m;
    m.label = title;
    m.submenu = std::move(items);
    return m;
}

} // namespace

const wchar_t* shortcutFor(CommandId command) noexcept
{
    switch (command) {
    case CommandId::FileNewBlank:        return L"Ctrl+N";
    case CommandId::FileNewFromFile:     return L"Ctrl+Shift+N";
    case CommandId::FileOpen:            return L"Ctrl+O";
    case CommandId::FileSave:            return L"Ctrl+S";
    case CommandId::FileSaveAs:          return L"Ctrl+Shift+S";
    case CommandId::FileClose:           return L"Ctrl+W";
    case CommandId::FileCloseAll:        return L"Ctrl+Shift+W";
    case CommandId::FileExit:            return L"Alt+F4";
    case CommandId::FileProperties:      return L"Ctrl+D";
    case CommandId::FilePrint:           return L"Ctrl+P";
    case CommandId::EditUndo:            return L"Ctrl+Z";
    case CommandId::EditRedo:            return L"Ctrl+Shift+Z";
    case CommandId::EditFind:            return L"Ctrl+F";
    case CommandId::EditReplace:         return L"Ctrl+Shift+H";
    case CommandId::EditAdvancedSearch:  return L"Ctrl+Shift+F";
    case CommandId::EditPreferences:     return L"Ctrl+,";
    case CommandId::PagesBookmarkAdd:    return L"Ctrl+B";
    case CommandId::ViewRotateCw:        return L"Ctrl+Shift++";
    case CommandId::ViewRotateCcw:       return L"Ctrl+Shift+-";
    case CommandId::ViewZoomActualSize:  return L"Ctrl+1";
    case CommandId::ViewZoomPageLevel:   return L"Ctrl+0";
    case CommandId::ViewZoomFitWidth:    return L"Ctrl+2";
    case CommandId::ViewZoomFitVisible:  return L"Ctrl+3";
    case CommandId::ViewZoomIn:          return L"Ctrl++";
    case CommandId::ViewZoomOut:         return L"Ctrl+-";
    case CommandId::ViewFirstPage:       return L"Ctrl+Shift+Up";
    case CommandId::ViewLastPage:        return L"Ctrl+Shift+Down";
    case CommandId::ViewNextPage:        return L"Ctrl+Right";
    case CommandId::ViewPreviousPage:    return L"Ctrl+Left";
    case CommandId::ViewPreviousView:    return L"Ctrl+[";
    case CommandId::ViewNextView:        return L"Ctrl+]";
    case CommandId::ViewFocusPageInput:  return L"Ctrl+Shift+N";
    case CommandId::ViewFullScreen:      return L"Ctrl+L";
    case CommandId::ViewReadMode:        return L"Ctrl+H";
    case CommandId::ViewSplit:           return L"Ctrl+\\";
    case CommandId::ViewRightPanel:      return L"F4";
    case CommandId::ViewToolsPane:       return L"Shift+F4";
    case CommandId::ViewCommentsList:    return L"Ctrl+M";
    case CommandId::ViewPalette:         return L"Ctrl+K";
    case CommandId::ToolSelect:          return L"V";
    case CommandId::ToolHand:            return L"H";
    case CommandId::WindowNextTab:       return L"Ctrl+Tab";
    case CommandId::WindowPreviousTab:   return L"Ctrl+Shift+Tab";
    default:                             return nullptr;
    }
}

std::vector<Menu> buildMenus()
{
    std::vector<Menu> menus;

    Menu file;
    file.title = L"File";
    file.items = {
        menu(L"New", { item(L"Blank page", CommandId::FileNewBlank), item(L"From file\u2026", CommandId::FileNewFromFile),
                       item(L"From multiple files\u2026", CommandId::FileNewMultiple),
                       item(L"From images\u2026", CommandId::FileNewImages),
                       item(L"From clipboard", CommandId::FileNewClipboard) }),
        item(L"Open\u2026", CommandId::FileOpen, shortcutFor(CommandId::FileOpen)),
        menu(L"Open recent", { item(L"Clear recent files", CommandId::FileClearRecent) }),
        item(L"Pin folder\u2026", CommandId::FilePinFolder),
        sep(),
        menu(L"Combine", { item(L"File\u2026", CommandId::CombineFile), item(L"Multiple files\u2026", CommandId::CombineMultiple),
                          item(L"Separate PDFs\u2026", CommandId::CombineSeparate), item(L"Images\u2026", CommandId::CombineImages),
                          item(L"Clipboard", CommandId::CombineClipboard) }),
        sep(),
        item(L"Save", CommandId::FileSave, shortcutFor(CommandId::FileSave)),
        item(L"Save as\u2026", CommandId::FileSaveAs, shortcutFor(CommandId::FileSaveAs)),
        item(L"Revert", CommandId::FileRevert),
        item(L"Close", CommandId::FileClose, shortcutFor(CommandId::FileClose)),
        item(L"Close all", CommandId::FileCloseAll, shortcutFor(CommandId::FileCloseAll)),
        sep(),
        menu(L"Optimize", { item(L"Reduce file size\u2026", CommandId::OptimizeReduce),
                           item(L"Advanced optimization\u2026", CommandId::OptimizeAdvanced) }),
        menu(L"Export", { item(L"Page image (PNG)\u2026", CommandId::ExportPng), item(L"Page image (JPEG)\u2026", CommandId::ExportJpeg),
                         item(L"All images\u2026", CommandId::ExportAllImages), sep(),
                         item(L"Text\u2026", CommandId::ExportText), item(L"Markdown\u2026", CommandId::ExportMarkdown),
                         item(L"RTF\u2026", CommandId::ExportRtf), sep(),
                         item(L"Word (DOCX)\u2026", CommandId::ExportDocx), item(L"OpenDocument (ODT)\u2026", CommandId::ExportOdt),
                         item(L"HTML\u2026", CommandId::ExportHtml), item(L"XHTML\u2026", CommandId::ExportXhtml),
                         item(L"SVG\u2026", CommandId::ExportSvg), item(L"PostScript\u2026", CommandId::ExportPs),
                         item(L"PowerPoint (PPTX)\u2026", CommandId::ExportPptx) }),
        menu(L"Protect", { item(L"Password protection\u2026", CommandId::ProtectPassword),
                          item(L"Remove security", CommandId::ProtectRemove),
                          item(L"Unlock owner password\u2026", CommandId::ProtectUnlockOwner) }),
        item(L"Properties\u2026", CommandId::FileProperties, shortcutFor(CommandId::FileProperties)),
        item(L"Word count\u2026", CommandId::FileWordCount),
        sep(),
        item(L"Print\u2026", CommandId::FilePrint, shortcutFor(CommandId::FilePrint)),
        sep(),
        item(L"Exit", CommandId::FileExit, shortcutFor(CommandId::FileExit)),
    };
    menus.push_back(std::move(file));

    Menu edit;
    edit.title = L"Edit";
    edit.items = {
        item(L"Undo", CommandId::EditUndo, shortcutFor(CommandId::EditUndo)),
        item(L"Redo", CommandId::EditRedo, shortcutFor(CommandId::EditRedo)),
        sep(),
        item(L"Copy", CommandId::EditCopy, shortcutFor(CommandId::EditCopy)),
        item(L"Copy comment", CommandId::EditCopyComment),
        item(L"Paste comment", CommandId::EditPasteComment),
        sep(),
        item(L"Find\u2026", CommandId::EditFind, shortcutFor(CommandId::EditFind)),
        item(L"Replace\u2026", CommandId::EditReplace, shortcutFor(CommandId::EditReplace)),
        item(L"Advanced search\u2026", CommandId::EditAdvancedSearch, shortcutFor(CommandId::EditAdvancedSearch)),
        item(L"Column select", CommandId::EditColumnSelect),
        sep(),
        item(L"Snapshot", CommandId::EditSnapshot),
        item(L"Attach file\u2026", CommandId::EditAttach),
        item(L"Add image\u2026", CommandId::EditAddImage),
        item(L"Add link\u2026", CommandId::EditAddLink),
        item(L"Recolor selected text\u2026", CommandId::EditRecolorText),
        item(L"Copy all text", CommandId::EditCopyAllText),
        item(L"Save embedded image (PNG)\u2026", CommandId::EditSaveImage),
        item(L"Clear form", CommandId::EditClearForm),
        sep(),
        item(L"Create links from URLs", CommandId::EditCreateLinks),
        item(L"Remove all links", CommandId::EditRemoveLinks),
        sep(),
        item(L"Flatten annotations", CommandId::AnnotFlatten),
        item(L"Export annotations (XFDF\u2026", CommandId::AnnotExportXfdf),
        item(L"Import annotations (XFDF\u2026", CommandId::AnnotImportXfdf),
        item(L"Comment summary", CommandId::AnnotSummary),
        sep(),
        menu(L"Redact", { item(L"Mark find text for redaction", CommandId::RedactMarkText),
                          item(L"Apply redactions", CommandId::RedactApply),
                          item(L"Clear redaction marks", CommandId::RedactClear),
                          sep(),
                          item(L"Sanitize document", CommandId::RedactSanitize),
                          item(L"Remove hidden information", CommandId::RedactRemoveHidden),
                          item(L"Audit black boxes over text", CommandId::RedactAudit) }),
        sep(),
        item(L"Header & footer\u2026", CommandId::EditHeaderFooter),
        item(L"Watermark\u2026", CommandId::EditWatermark),
        item(L"Background\u2026", CommandId::EditBackground),
        item(L"Bates numbering\u2026", CommandId::EditBates),
        sep(),
        menu(L"Forms", { item(L"Field properties\u2026", CommandId::FormFieldProps),
                        item(L"Detect fields", CommandId::FormDetect),
                        item(L"Flatten form", CommandId::FormFlatten),
                        sep(),
                        item(L"Import form data\u2026", CommandId::FormImportData),
                        item(L"Export form data\u2026", CommandId::FormExportData),
                        sep(),
                        item(L"Tab order (row)", CommandId::FormTabRow),
                        item(L"Tab order (column)", CommandId::FormTabColumn),
                        item(L"Tab order (structure)", CommandId::FormTabStructure),
                        item(L"Calculation order\u2026", CommandId::FormCalcOrder),
                        item(L"XFA information", CommandId::FormXfaInfo) }),
        sep(),
        menu(L"Scan & OCR", { item(L"Recognize text in this file\u2026", CommandId::ScanRecognize),
                             item(L"Recognize text in multiple files\u2026", CommandId::ScanRecognizeMultiple),
                             sep(),
                             item(L"Enhance scanned document", CommandId::ScanEnhanceScanned),
                             item(L"Enhance camera image\u2026", CommandId::ScanEnhanceImage),
                             item(L"Verify recognized text\u2026", CommandId::ScanOcrVerify) }),
        sep(),
        item(L"Preferences\u2026", CommandId::EditPreferences, shortcutFor(CommandId::EditPreferences)),
    };
    menus.push_back(std::move(edit));

    Menu pages;
    pages.title = L"Pages";
    pages.items = {
        item(L"Organize pages", CommandId::PagesOrganize),
        sep(),
        item(L"Insert blank page", CommandId::PagesInsertBlank),
        item(L"Insert\u2026", CommandId::PagesInsert),
        item(L"Replace\u2026", CommandId::PagesReplace),
        item(L"Extract\u2026", CommandId::PagesExtract),
        item(L"Split\u2026", CommandId::PagesSplit),
        item(L"Duplicate", CommandId::PagesDuplicate),
        item(L"Delete", CommandId::PagesDelete),
        sep(),
        item(L"Rotate", CommandId::PagesRotate),
        item(L"Rotate back", CommandId::PagesRotateBack),
        item(L"Rotate\u2026", CommandId::PagesRotateDialog),
        item(L"Reverse", CommandId::PagesReverse),
        sep(),
        item(L"Crop", CommandId::PagesCrop),
        item(L"Page boxes\u2026", CommandId::PagesBoxes),
        item(L"Number\u2026", CommandId::PagesNumber),
        item(L"Page labels\u2026", CommandId::PagesLabels),
        item(L"Page properties\u2026", CommandId::PagesProperties),
        item(L"Move pages\u2026", CommandId::PagesMove),
        item(L"Impose booklet", CommandId::ImposeBooklet),
        item(L"Impose n-up (4-up)", CommandId::ImposeNUp),
        item(L"Initial view\u2026", CommandId::InitialViewEdit),
        sep(),
        item(L"Add bookmark", CommandId::PagesBookmarkAdd),
        item(L"Bookmarks from structure", CommandId::PagesBookmarkFromStructure),
        item(L"Bookmarks from text styles", CommandId::PagesBookmarkFromTextStyles),
    };
    menus.push_back(std::move(pages));

    // pdfcraft menus.rs: Zoom, Rotate view, Page navigation, Page display, ---, the panes, the
    // panels' commands, ---, Full screen mode, Read mode, Display theme, ---, Tools, the palette.
    Menu view;
    view.title = L"View";
    view.items = {
        menu(L"Zoom", { item(L"Actual size", CommandId::ViewZoomActualSize), item(L"Zoom to page level", CommandId::ViewZoomPageLevel),
                       item(L"Fit to width", CommandId::ViewZoomFitWidth), item(L"Fit to height", CommandId::ViewZoomFitHeight),
                       item(L"Fit visible", CommandId::ViewZoomFitVisible),
                       sep(),
                       item(L"Zoom in", CommandId::ViewZoomIn, shortcutFor(CommandId::ViewZoomIn)),
                       item(L"Zoom out", CommandId::ViewZoomOut, shortcutFor(CommandId::ViewZoomOut)),
                       sep(),
                       item(L"Marquee zoom", CommandId::ViewZoomMarquee) }),
        menu(L"Rotate view", { item(L"Rotate view clockwise", CommandId::ViewRotateCw, shortcutFor(CommandId::ViewRotateCw)),
                              item(L"Rotate view counterclockwise", CommandId::ViewRotateCcw, shortcutFor(CommandId::ViewRotateCcw)) }),
        menu(L"Page navigation", { item(L"Go to page\u2026", CommandId::ViewFocusPageInput, shortcutFor(CommandId::ViewFocusPageInput)),
                                  sep(),
                                  item(L"Previous view", CommandId::ViewPreviousView, L"Alt+Left"),
                                  item(L"Next view", CommandId::ViewNextView, L"Alt+Right"),
                                  sep(),
                                  item(L"First page", CommandId::ViewFirstPage),
                                  item(L"Previous page", CommandId::ViewPreviousPage, shortcutFor(CommandId::ViewPreviousPage)),
                                  item(L"Next page", CommandId::ViewNextPage, shortcutFor(CommandId::ViewNextPage)),
                                  item(L"Last page", CommandId::ViewLastPage) }),
        menu(L"Page display", { item(L"Single page", CommandId::ViewDisplaySingle), item(L"Two-page view", CommandId::ViewDisplayTwoUp),
                               sep(),
                               item(L"Continuous scrolling", CommandId::ViewDisplayContinuous),
                               item(L"Show gaps between pages", CommandId::ViewDisplayGaps),
                               item(L"Show cover page in two-page view", CommandId::ViewDisplayCover),
                               sep(),
                               item(L"Fit to width scrolling", CommandId::ViewFitWidthScrolling),
                               item(L"Fit one full page", CommandId::ViewFitOnePage) }),
        sep(),
        item(L"Side panel", CommandId::ViewRightPanel),
        item(L"Tools pane", CommandId::ViewToolsPane),
        item(L"Split", CommandId::ViewSplit),
        menu(L"Side panels", { item(L"Bookmarks", CommandId::ViewBookmarks), item(L"Pages", CommandId::ViewPageThumbnails),
                              item(L"Comments", CommandId::ViewCommentsList), item(L"Form fields", CommandId::ViewFormFields),
                              item(L"Layers", CommandId::ViewLayers), item(L"Attachments", CommandId::ViewAttachments), item(L"Tags", CommandId::ViewTags),
                              item(L"Signatures", CommandId::ViewSignatures) }),
        item(L"Comments panel", CommandId::ViewCommentsList),
        item(L"Form fields panel", CommandId::ViewFormFields),
        item(L"Reset side panels", CommandId::ViewDockReset),
        menu(L"Measurements", { item(L"Distance", CommandId::MeasureDistance), item(L"Perimeter", CommandId::MeasurePerimeter),
                                item(L"Area", CommandId::MeasureArea),
                                item(L"Angle", CommandId::MeasureAngle),
                                item(L"Radius", CommandId::MeasureRadius),
                                item(L"Diameter", CommandId::MeasureDiameter), sep(),
                                item(L"Drawing scale\u2026", CommandId::MeasureScale),
                                item(L"Snapping", CommandId::MeasureSnap),
                                item(L"Export measurements (CSV)\u2026", CommandId::MeasureExport),
                                item(L"Measurement info", CommandId::MeasureInfo) }),
        item(L"3D annotations\u2026", CommandId::Annots3d),
        sep(),
        item(L"Full screen mode", CommandId::ViewFullScreen, shortcutFor(CommandId::ViewFullScreen)),
        item(L"Read mode", CommandId::ViewReadMode),
        menu(L"Display theme", { item(L"System", CommandId::ViewThemeSystem), item(L"Light", CommandId::ViewThemeLight),
                                item(L"Dark", CommandId::ViewThemeDark), item(L"Black", CommandId::ViewThemeBlack) }),
        sep(),
        menu(L"Tools", { item(L"All tools", CommandId::ViewSidePanel) }),
        item(L"Find tools and commands\u2026", CommandId::ViewPalette, shortcutFor(CommandId::ViewPalette)),
    };
    menus.push_back(std::move(view));

    Menu sign;
    sign.title = L"Sign";
    sign.items = {
        item(L"Change signature\u2026", CommandId::SignChangeSignature),
        item(L"Change initials\u2026", CommandId::SignChangeInitials),
        item(L"Remove signature", CommandId::SignRemoveSignature),
        item(L"Remove initials", CommandId::SignRemoveInitials),
        sep(),
        item(L"Digitally sign\u2026", CommandId::SignDigital),
        item(L"Certify\u2026", CommandId::SignCertify),
        item(L"Certify invisibly", CommandId::SignCertifyInvisible),
        item(L"Add signature field", CommandId::SignAddField),
        item(L"Validate all signatures", CommandId::SignValidate),
        item(L"Panel", CommandId::SignPanel),
        sep(),
        menu(L"Fill & Sign", { item(L"Text\u2026", CommandId::FillSignText), item(L"Checkmark", CommandId::FillSignCheck),
                              item(L"Cross", CommandId::FillSignCross), item(L"Dot", CommandId::FillSignDot),
                              item(L"Line", CommandId::FillSignLine), item(L"Date", CommandId::FillSignDate),
                              item(L"Signature\u2026", CommandId::FillSignSignature), item(L"Initials\u2026", CommandId::FillSignInitials) }),
        item(L"Clear a signature\u2026", CommandId::SignClear),
    };
    menus.push_back(std::move(sign));

    Menu tools;
    tools.title = L"Tools";
    tools.items = {
        menu(L"Accessibility", { item(L"Check accessibility", CommandId::AccessibilityCheck),
                                 item(L"Autotag document", CommandId::Autotag),
                                 item(L"Tag form fields", CommandId::TagFields),
                                 item(L"Find untagged content", CommandId::UntaggedCount),
                                 item(L"Reading options\u2026", CommandId::ReadingOptions),
                                 item(L"Set image alt text\u2026", CommandId::SetAltText),
                                 item(L"Tags report", CommandId::TagsReport) }),
        menu(L"Standards & print", { item(L"Check PDF/A", CommandId::PdfACheck),
                                     item(L"Convert to PDF/A", CommandId::PdfAConvert),
                                     item(L"Remove PDF/A identification", CommandId::PdfARemoveId),
                                     item(L"Remove PDF/X identification", CommandId::PdfXRemoveId),
                                     sep(),
                                     item(L"Printer marks\u2026", CommandId::PrinterMarksAdd),
                                     item(L"Remove printer marks", CommandId::PrinterMarksRemove),
                                     item(L"Print readiness", CommandId::PrintReadiness),
                                     item(L"Convert colours to CMYK", CommandId::ConvertCmyk),
                                     item(L"Fix hairlines", CommandId::FixHairlines) }),
        menu(L"Automation", { item(L"Action Wizard\u2026", CommandId::WizardRun),
                              item(L"JavaScript console\u2026", CommandId::JavaScriptConsole),
                              item(L"Document scripts\u2026", CommandId::DocScripts) }),
        menu(L"Bookmarks file", { item(L"Export bookmarks\u2026", CommandId::BookmarksExport),
                                  item(L"Import bookmarks\u2026", CommandId::BookmarksImport) }),
        sep(),
        item(L"Compare two files\u2026", CommandId::CompareFiles),
        item(L"Space audit\u2026", CommandId::SpaceAudit),
    };
    menus.push_back(std::move(tools));

    Menu window;
    window.title = L"Window";
    window.items = {
        item(L"Next tab", CommandId::WindowNextTab, shortcutFor(CommandId::WindowNextTab)),
        item(L"Previous tab", CommandId::WindowPreviousTab, shortcutFor(CommandId::WindowPreviousTab)),
        sep(),
        item(L"Minimize", CommandId::WindowMinimize),
        item(L"Maximize", CommandId::WindowMaximize),
        item(L"Close window", CommandId::WindowClose, shortcutFor(CommandId::FileExit)),
    };
    menus.push_back(std::move(window));

    Menu help;
    help.title = L"Help";
    help.items = {
        item(L"Keyboard shortcuts", CommandId::HelpShortcuts, shortcutFor(CommandId::HelpShortcuts)),
        item(L"PDFbin page", CommandId::HelpAppPage),
        item(L"GitHub", CommandId::HelpGitHub),
        item(L"Website", CommandId::HelpWebsite),
        item(L"Discord", CommandId::HelpDiscord),
        item(L"Check for updates\u2026", CommandId::HelpCheckUpdates),
        sep(),
        item(L"About PDFbin", CommandId::HelpAbout),
    };
    menus.push_back(std::move(help));

    return menus;
}

} // namespace pdfbin::ui
