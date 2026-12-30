#include "core/app_settings.h"

#include <algorithm>

namespace pdfbin::core {

namespace {
int clampInt(int value, int low, int high, int fallback) noexcept
{
    return value >= low && value <= high ? value : fallback;
}
} // namespace

void AppSettings::load(const Settings& store)
{
    const AppSettings d;
    theme = clampInt(store.integer("Appearance", "Theme", d.theme), 0, 3, d.theme);
    accent = clampInt(store.integer("Appearance", "Accent", d.accent), 0, 5, d.accent);
    railOnRight = store.flag("Appearance", "RailOnRight", d.railOnRight);

    openInNewTab = store.flag("General", "OpenInNewTab", d.openInNewTab);
    crashRecovery = store.flag("General", "CrashRecovery", d.crashRecovery);
    diagnosticLogging = store.flag("General", "DiagnosticLogging", d.diagnosticLogging);
    rememberWindow = store.flag("General", "RememberWindow", d.rememberWindow);
    defaultPdfHandler = store.flag("General", "DefaultPdfHandler", d.defaultPdfHandler);

    defaultZoom = clampInt(store.integer("Documents", "DefaultZoom", d.defaultZoom), 0, 2, d.defaultZoom);
    // Builds before 20 stored one value for display and scrolling together (2 / 3 = continuous):
    // read as the display (0 single, 1 two-page) and the scrolling it meant, when the scrolling has
    // no key of its own yet.
    const int legacyDisplay = clampInt(store.integer("Documents", "DefaultDisplay", d.defaultDisplay), 0, 3, d.defaultDisplay);
    const bool legacyOnly = store.text("Documents", "ContinuousScrolling", L"").empty() && !store.text("Documents", "DefaultDisplay", L"").empty();
    continuousScrolling = legacyOnly ? legacyDisplay >= 2 : store.flag("Documents", "ContinuousScrolling", d.continuousScrolling);
    defaultDisplay = legacyDisplay >= 2 ? legacyDisplay - 2 : legacyDisplay;
    showGaps = store.flag("Documents", "ShowGaps", d.showGaps);
    alwaysDefaultView = store.flag("Documents", "AlwaysDefaultView", d.alwaysDefaultView);
    scrollSpeed = clampInt(store.integer("Documents", "ScrollSpeed", d.scrollSpeed), 0, 2, d.scrollSpeed);
    searchIgnoreDiacritics = store.flag("Documents", "SearchIgnoreDiacritics", d.searchIgnoreDiacritics);
    documentJavaScript = store.flag("Documents", "DocumentJavaScript", d.documentJavaScript);
    restoreSession = store.flag("Documents", "RestoreSession", d.restoreSession);

    graphicsAA = clampInt(store.integer("Rendering", "GraphicsAA", d.graphicsAA), 0, 8, d.graphicsAA);
    textAA = store.integer("Rendering", "TextAA", d.textAA) == 0 ? 0 : 8;
    colourManagement = store.flag("Rendering", "ColourManagement", d.colourManagement);
    renderScale = clampInt(store.integer("Rendering", "RenderScale", d.renderScale), 100, 200, d.renderScale);
    nightMode = store.flag("Rendering", "NightMode", d.nightMode);
    pageTransitions = store.flag("Rendering", "PageTransitions", d.pageTransitions);
    cacheMiB = clampInt(store.integer("Rendering", "CacheMiB", d.cacheMiB), 128, 1024, d.cacheMiB);

    toolsPane = store.flag("Workspace", "ToolsPane", d.toolsPane);

    ocrDictionary = store.text("Ocr", "Dictionary", d.ocrDictionary);

    windowX = store.integer("Window", "X", d.windowX);
    windowY = store.integer("Window", "Y", d.windowY);
    windowWidth = store.integer("Window", "Width", d.windowWidth);
    windowHeight = store.integer("Window", "Height", d.windowHeight);
    windowMaximized = store.flag("Window", "Maximized", d.windowMaximized);
}

void AppSettings::save(Settings& store) const
{
    store.setInteger("Appearance", "Theme", theme);
    store.setInteger("Appearance", "Accent", accent);
    store.setFlag("Appearance", "RailOnRight", railOnRight);

    store.setFlag("General", "OpenInNewTab", openInNewTab);
    store.setFlag("General", "CrashRecovery", crashRecovery);
    store.setFlag("General", "DiagnosticLogging", diagnosticLogging);
    store.setFlag("General", "RememberWindow", rememberWindow);
    store.setFlag("General", "DefaultPdfHandler", defaultPdfHandler);

    store.setInteger("Documents", "DefaultZoom", defaultZoom);
    store.setInteger("Documents", "DefaultDisplay", defaultDisplay);
    store.setFlag("Documents", "ContinuousScrolling", continuousScrolling);
    store.setFlag("Documents", "ShowGaps", showGaps);
    store.setFlag("Documents", "AlwaysDefaultView", alwaysDefaultView);
    store.setInteger("Documents", "ScrollSpeed", scrollSpeed);
    store.setFlag("Documents", "SearchIgnoreDiacritics", searchIgnoreDiacritics);
    store.setFlag("Documents", "DocumentJavaScript", documentJavaScript);
    store.setFlag("Documents", "RestoreSession", restoreSession);

    store.setInteger("Rendering", "GraphicsAA", graphicsAA);
    store.setInteger("Rendering", "TextAA", textAA);
    store.setFlag("Rendering", "ColourManagement", colourManagement);
    store.setInteger("Rendering", "RenderScale", renderScale);
    store.setFlag("Rendering", "NightMode", nightMode);
    store.setFlag("Rendering", "PageTransitions", pageTransitions);
    store.setInteger("Rendering", "CacheMiB", cacheMiB);

    store.setFlag("Workspace", "ToolsPane", toolsPane);

    store.setText("Ocr", "Dictionary", ocrDictionary);

    store.setInteger("Window", "X", windowX);
    store.setInteger("Window", "Y", windowY);
    store.setInteger("Window", "Width", windowWidth);
    store.setInteger("Window", "Height", windowHeight);
    store.setFlag("Window", "Maximized", windowMaximized);
}

} // namespace pdfbin::core
