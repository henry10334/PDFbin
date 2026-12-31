// The application's settings, typed. The shell copies them into its live members at start-up
// (load) and back out when saving (save). The defaults here are those of a fresh installation.
#pragma once
#include "core/settings.h"

namespace pdfbin::core {

struct AppSettings {
    // Appearance
    int theme = 0;                // ThemeChoice: 0 = system, 1 = light, 2 = dark, 3 = black (OLED)
    int accent = 0;               // AccentChoice index (ui::kAccentCount values)
    bool railOnRight = true;      // side of the view rail (zoom / view buttons) next to the page

    // General
    bool openInNewTab = true;     // File > Open adds a tab; off: the file replaces the current tab
    bool crashRecovery = true;    // keep recovery snapshots of unsaved work in the temp folder
    bool diagnosticLogging = true;  // write %APPDATA%\PDFbin\logs\pdfbin.log + crash reports (build 61)
    bool rememberWindow = true;   // restore size, position and maximised state at start-up
    bool defaultPdfHandler = false;  // register PDFbin as this user's .pdf handler (registry)

    // Documents
    int defaultZoom = 0;          // 0 = fit width (scrolling), 1 = fit one page, 2 = 100 %
    int defaultDisplay = 0;       // 0 = single page, 1 = two-page view (pdfcraft "Default page display");
                                  // builds < 20 stored 2 / 3 for "continuous": read as 0 / 1 with scrolling on
    bool continuousScrolling = true;   // pages scroll past; off shows one page or spread at a time
    bool showGaps = true;         // gaps between pages
    bool alwaysDefaultView = false;    // ignore the layout and zoom a document asks to open with
    int scrollSpeed = 1;          // 0 = slow, 1 = normal (100 points a wheel notch), 2 = fast
    bool searchIgnoreDiacritics = false;   // "cafe" also finds "café"
    bool documentJavaScript = true;         // MuPDF runs document scripts (form calculations)
    bool restoreSession = false;            // reopen the documents that were open at the last exit

    // Rendering (MuPDF engine options; see engine/document.h EngineOptions)
    int graphicsAA = 8;           // 0 / 2 / 4 / 8 bits of anti-aliasing for vector graphics
    int textAA = 8;               // 8 = smooth text, 0 = aliased
    bool colourManagement = true; // ICC colour management
    int renderScale = 100;        // page bitmap resolution: 100 / 150 / 200 %
    bool nightMode = false;       // light text on dark pages
    bool pageTransitions = true;  // play /Trans + /Dur in full screen (the presenter)
    int cacheMiB = 256;           // MuPDF store: 128 / 256 / 512 / 1024

    // Workspace
    bool toolsPane = true;        // the All tools pane on the left

    // OCR
    std::wstring ocrDictionary;   // OCR verify custom dictionary (';' separated words)

    // Window placement, written by the shell when it closes (only used if rememberWindow)
    int windowX = -1, windowY = -1, windowWidth = 0, windowHeight = 0;
    bool windowMaximized = false;

    bool operator==(const AppSettings&) const = default;

    void load(const Settings& store);
    void save(Settings& store) const;
};

} // namespace pdfbin::core
