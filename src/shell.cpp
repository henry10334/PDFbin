#include "shell_internal.h"
#include "messages.h"
#include "resource.h"
#include "ui/catalog.h"
#include "ui/icon.h"
#include "util.h"
#include "version.h"
#include <windowsx.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>

namespace pdfbin {

using namespace ui;

namespace {

constexpr wchar_t kWindowClass[] = L"PDFbinShell";
constexpr wchar_t kAppName[] = L"PDFbin";

} // namespace

// The tool palette in pdfcraft's All tools mode (state.rs QuickTool, canvas/bars.rs).
const QuickToolDef kQuickTools[9] = {
    { Tool::Select,    "square-dashed-mouse-pointer", L"Select",     "V" },
    { Tool::Hand,      "hand",                        L"Hand",       "H" },
    { Tool::Comment,   "message-square-text",         L"Comment",    nullptr },
    { Tool::DrawInk,   "pen-line",                    L"Freehand",   nullptr },
    { Tool::DrawRect,  "square",                      L"Rectangle",  nullptr },
    { Tool::DrawOval,  "circle",                      L"Oval",       nullptr },
    { Tool::DrawLine,  "minus",                       L"Line",       nullptr },
    { Tool::Highlight, "highlighter",                 L"Highlight",  nullptr },
    { Tool::EditText,  "pencil",                      L"Edit text",  nullptr },
};

const wchar_t* panelTitle(RightPanelKind kind) noexcept
{
    switch (kind) {
    case RightPanelKind::Comments:    return L"Comments";
    case RightPanelKind::Bookmarks:   return L"Bookmarks";
    case RightPanelKind::Pages:       return L"Page thumbnails";
    case RightPanelKind::Fields:      return L"Form fields";
    case RightPanelKind::Layers:      return L"Layers";
    case RightPanelKind::Attachments: return L"Attachments";
    case RightPanelKind::Signatures:  return L"Signatures";
    case RightPanelKind::None:        break;
    }
    return L"";
}

const char* panelIcon(RightPanelKind kind) noexcept
{
    switch (kind) {
    case RightPanelKind::Comments:    return "message-square-text";
    case RightPanelKind::Bookmarks:   return "book-open";
    case RightPanelKind::Pages:       return "file-text";
    case RightPanelKind::Fields:      return "text-cursor-input";
    case RightPanelKind::Layers:      return "layers";
    case RightPanelKind::Attachments: return "paperclip";
    case RightPanelKind::Signatures:  return "signature";
    case RightPanelKind::None:        break;
    }
    return "file-text";
}

const char* annotationIcon(AnnotationType type) noexcept
{
    switch (type) {
    case AnnotationType::Text:           return "sticky-note";
    case AnnotationType::Highlight:      return "highlighter";
    case AnnotationType::Underline:      return "text-underline";
    case AnnotationType::StrikeOut:      return "text-strikethrough";
    case AnnotationType::Squiggly:       return "spline";
    case AnnotationType::FreeText:       return "type";
    case AnnotationType::Ink:            return "pencil";
    case AnnotationType::Square:         return "square";
    case AnnotationType::Circle:         return "circle";
    case AnnotationType::Line:           return "move-right";
    case AnnotationType::Polygon:
    case AnnotationType::PolyLine:       return "spline";
    case AnnotationType::Stamp:          return "stamp";
    case AnnotationType::Caret:          return "text-cursor-input";
    case AnnotationType::FileAttachment: return "paperclip";
    case AnnotationType::Redact:         return "square";
    default:                                     return "message-square-text";
    }
}

const char* annotationKind(AnnotationType type) noexcept
{
    switch (type) {
    case AnnotationType::Text:           return "Note";
    case AnnotationType::Highlight:      return "Highlight";
    case AnnotationType::Underline:      return "Underline";
    case AnnotationType::StrikeOut:      return "Strikethrough";
    case AnnotationType::Squiggly:       return "Squiggly";
    case AnnotationType::FreeText:       return "Text box";
    case AnnotationType::Ink:            return "Freehand";
    case AnnotationType::Square:         return "Rectangle";
    case AnnotationType::Circle:         return "Oval";
    case AnnotationType::Line:           return "Line";
    case AnnotationType::Polygon:        return "Cloud";
    case AnnotationType::PolyLine:       return "Polyline";
    case AnnotationType::Stamp:          return "Stamp";
    case AnnotationType::Caret:          return "Caret";
    case AnnotationType::FileAttachment: return "Attachment";
    case AnnotationType::Redact:         return "Redaction";
    default:                                     return "Comment";
    }
}

const char* fieldIcon(const std::string& pdfType) noexcept
{
    if (pdfType == "Btn") return "check-circle-2";
    if (pdfType == "Ch")  return "list";
    if (pdfType == "Sig") return "signature";
    return "type";
}


Shell::Shell(HINSTANCE instance) : m_instance(instance)
{
    m_themeChoice = ThemeChoice::System;
}

Shell::~Shell()
{
    if (m_hwnd)
        SetWindowLongPtrW(m_hwnd, GWLP_USERDATA, 0);
}

// ---- lifecycle -------------------------------------------------------------------------

int Shell::run(int showCommand)
{
    loadSettings();
    applyEngineOptions(engineOptions());
    createWindow(showCommand);
    if (!m_hwnd)
        return 1;
    if (m_initialFile.empty() && m_settings.restoreSession)
        restoreSession();
    m_running = true;
    MSG msg{};
    while (m_running) {
        const BOOL got = GetMessageW(&msg, nullptr, 0, 0);
        if (got <= 0)
            break;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

void Shell::createWindow(int showCommand)
{
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = &Shell::wndProc;
    wc.hInstance = m_instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = static_cast<HICON>(LoadImageW(m_instance, MAKEINTRESOURCEW(IDI_PDFBIN), IMAGE_ICON, 0, 0,
                                             LR_DEFAULTSIZE | LR_SHARED));
    wc.hIconSm = wc.hIcon;
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kWindowClass;
    if (!RegisterClassExW(&wc))
        return;

    // Default: the work area of the primary monitor, like pdfcraft's default window. With
    // "Remember window size and position" on, the placement saved at the last exit wins - as
    // long as it is still on a connected monitor.
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int x = work.left, y = work.top;
    int width = static_cast<int>(std::max(640L, work.right - work.left));
    int height = static_cast<int>(std::max(420L, work.bottom - work.top));
    if (m_settings.rememberWindow && m_settings.windowWidth >= 640 && m_settings.windowHeight >= 420) {
        const RECT saved{ m_settings.windowX, m_settings.windowY,
                          m_settings.windowX + m_settings.windowWidth, m_settings.windowY + m_settings.windowHeight };
        if (MonitorFromRect(&saved, MONITOR_DEFAULTTONULL)) {
            x = saved.left;
            y = saved.top;
            width = saved.right - saved.left;
            height = saved.bottom - saved.top;
        }
    }
    // WS_CLIPCHILDREN/WS_CLIPSIBLINGS: required so an embedded WebView2 child window (the
    // web/AI search overlay) composites above our own D2D painting and stays visible.
    const DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
    m_hwnd = CreateWindowExW(0, kWindowClass, kAppName, style, x, y, width, height,
                             nullptr, nullptr, m_instance, this);
    if (!m_hwnd)
        return;
    SetWindowLongPtrW(m_hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));

    // Let the DWM draw the frame around our client-side title bar.
    const BOOL useDark = m_systemDark ? TRUE : FALSE;
    DwmSetWindowAttribute(m_hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &useDark, sizeof(useDark));
    MARGINS margins{ 0, 0, 1, 0 };      // extend the frame into the client area by 1 px so DWM
    DwmExtendFrameIntoClientArea(m_hwnd, &margins);   // draws the shadow / border
    m_scale = util::dipScale(m_hwnd);
    m_dpi = m_scale * 96.0f;
    applyTheme();
    m_graphics.createDevice(m_hwnd);
    m_ui = std::make_unique<Ui>(m_graphics, m_theme, m_input);
    m_ui->setWindow(m_hwnd);
    m_menus = buildMenus();
    RECT client{};
    GetClientRect(m_hwnd, &client);
    onSize();
    SetTimer(m_hwnd, 1, 500, nullptr);
    // Only when Windows asks for a normal showing (not when launched minimised, for instance).
    const bool normalShow = showCommand == SW_SHOWNORMAL || showCommand == SW_SHOW || showCommand == SW_SHOWDEFAULT;
    const bool restoreMaximized = m_settings.rememberWindow && m_settings.windowMaximized && normalShow;
    ShowWindow(m_hwnd, restoreMaximized ? SW_SHOWMAXIMIZED : showCommand);
    UpdateWindow(m_hwnd);
    if (!m_initialFile.empty())
        openPath(m_initialFile);
}

// ---- settings ----------------------------------------------------------------------------

namespace {

// Whether a window point lies in a rectangle.
bool pointIn(const D2D_RECT_F& r, float x, float y) noexcept
{
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

// The folder of the running PDFbin.exe.
std::wstring executableDirectory()
{
    wchar_t path[MAX_PATH]{};
    const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH)
        return std::wstring();
    return core::Settings::directoryOf(path);
}

// True when a file can be created in `directory` (Program Files is read-only for standard users
// unless the installer granted write access).
bool directoryWritable(const std::wstring& directory)
{
    const std::wstring probe = core::Settings::join(directory, L".pdfbin-write-test");
    const HANDLE file = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    CloseHandle(file);
    DeleteFileW(probe.c_str());
    return true;
}

std::wstring roamingDirectory()
{
    wchar_t appData[MAX_PATH]{};
    const DWORD n = GetEnvironmentVariableW(L"APPDATA", appData, MAX_PATH);
    if (n == 0 || n >= MAX_PATH)
        return std::wstring();
    return core::Settings::join(appData, L"PDFbin");
}

} // namespace

void Shell::loadSettings()
{
    // settings.ini and history.ini live next to PDFbin.exe (the install directory) when that
    // folder is writable; otherwise in %APPDATA%\PDFbin.
    std::wstring directory = executableDirectory();
    if (directory.empty() || !directoryWritable(directory)) {
        directory = roamingDirectory();
        if (!directory.empty())
            CreateDirectoryW(directory.c_str(), nullptr);         // already there: fine
    }
    if (!directory.empty()) {
        m_settingsPath = core::Settings::join(directory, L"settings.ini");
        m_historyPath = core::Settings::join(directory, L"history.ini");
        // Builds 1-17 kept everything in one %APPDATA%\PDFbin\settings.ini. When settings.ini does
        // not exist in the chosen folder yet, import that file once: the settings come along (and
        // are saved to settings.ini right away), the open documents and the recent files go to
        // history.ini. The old file is left in place.
        if (GetFileAttributesW(m_settingsPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
            const std::wstring legacyDirectory = roamingDirectory();
            const std::wstring legacyPath = legacyDirectory.empty() ? std::wstring() : core::Settings::join(legacyDirectory, L"settings.ini");
            core::Settings legacy;
            if (!legacyPath.empty() && legacyPath != m_settingsPath && legacy.loadFrom(legacyPath)) {
                m_settings.load(legacy);
                core::Settings history;
                const int sessionCount = std::clamp(legacy.integer("Session", "Count", 0), 0, 32);
                history.setInteger("Session", "Count", sessionCount);
                for (int i = 0; i < sessionCount; ++i) {
                    const std::string n = std::to_string(i);
                    history.setText("Session", ("Path" + n).c_str(), legacy.text("Session", ("Path" + n).c_str()));
                    history.setInteger("Session", ("Page" + n).c_str(), legacy.integer("Session", ("Page" + n).c_str(), 0));
                }
                history.setInteger("Session", "Active", legacy.integer("Session", "Active", 0));
                const int recentCount = std::clamp(legacy.integer("Recent", "Count", 0), 0, 10);
                history.setInteger("Recent", "Count", recentCount);
                for (int i = 0; i < recentCount; ++i)
                    history.setText("Recent", ("File" + std::to_string(i)).c_str(), legacy.text("Recent", ("File" + std::to_string(i)).c_str()));
                history.saveTo(m_historyPath);
                core::Settings fresh;
                m_settings.save(fresh);
                fresh.saveTo(m_settingsPath);
            }
        }
        core::Settings store;
        if (store.loadFrom(m_settingsPath))
            m_settings.load(store);
        core::Settings history;
        if (history.loadFrom(m_historyPath)) {
            const int recentCount = std::clamp(history.integer("Recent", "Count", 0), 0, 10);
            for (int i = 0; i < recentCount; ++i)
                m_recentFiles.push_back(history.text("Recent", ("File" + std::to_string(i)).c_str()));
        }
    }
    m_themeChoice = static_cast<ThemeChoice>(m_settings.theme);
    m_railOnRight = m_settings.railOnRight;
    m_toolsPaneOpen = m_settings.toolsPane;
    if (m_settings.defaultPdfHandler)
        setDefaultPdfHandler(true);   // re-apply at start-up: the registration self-heals
}

void Shell::persistSettings()
{
    m_settings.theme = static_cast<int>(m_themeChoice);
    m_settings.railOnRight = m_railOnRight;
    m_settings.toolsPane = m_toolsPaneOpen;
    if (m_hwnd && m_settings.rememberWindow) {
        WINDOWPLACEMENT pl{ sizeof(WINDOWPLACEMENT) };
        if (GetWindowPlacement(m_hwnd, &pl)) {
            m_settings.windowMaximized = pl.showCmd == SW_SHOWMAXIMIZED;
            if (pl.showCmd == SW_SHOWMAXIMIZED) {
                m_settings.windowX = pl.rcNormalPosition.left;
                m_settings.windowY = pl.rcNormalPosition.top;
                m_settings.windowWidth = pl.rcNormalPosition.right - pl.rcNormalPosition.left;
                m_settings.windowHeight = pl.rcNormalPosition.bottom - pl.rcNormalPosition.top;
            } else {
                RECT rc{};
                GetWindowRect(m_hwnd, &rc);
                m_settings.windowX = rc.left;
                m_settings.windowY = rc.top;
                m_settings.windowWidth = rc.right - rc.left;
                m_settings.windowHeight = rc.bottom - rc.top;
            }
        }
    }
    if (m_settingsPath.empty())
        return;
    core::Settings store;
    m_settings.save(store);
    store.saveTo(m_settingsPath);
    if (m_historyPath.empty())
        return;
    // history.ini: the open documents ("Restore open documents at startup") and the recent files
    // (Home view, File > Open recent), most recent first, up to 10.
    core::Settings history;
    history.setInteger("Session", "Count", static_cast<int>(m_tabs.size()));
    for (size_t i = 0; i < m_tabs.size(); ++i) {
        const std::string n = std::to_string(i);
        history.setText("Session", ("Path" + n).c_str(), m_tabs[i].path);
        history.setInteger("Session", ("Page" + n).c_str(), m_tabs[i].page);
    }
    history.setInteger("Session", "Active", m_active < m_tabs.size() ? static_cast<int>(m_active) : 0);
    history.setInteger("Recent", "Count", static_cast<int>(m_recentFiles.size()));
    for (size_t i = 0; i < m_recentFiles.size(); ++i)
        history.setText("Recent", ("File" + std::to_string(i)).c_str(), m_recentFiles[i]);
    history.saveTo(m_historyPath);
}

void Shell::resetSettings()
{
    const core::AppSettings placement = m_settings;                // keep the window placement
    m_settings = core::AppSettings{};
    m_settings.windowX = placement.windowX;
    m_settings.windowY = placement.windowY;
    m_settings.windowWidth = placement.windowWidth;
    m_settings.windowHeight = placement.windowHeight;
    m_settings.windowMaximized = placement.windowMaximized;
    m_railOnRight = m_settings.railOnRight;
    m_toolsPaneOpen = m_settings.toolsPane;
    setTheme(static_cast<ThemeChoice>(m_settings.theme));
    applyEngineSettings();
    for (DocumentTab& tab : m_tabs)
        if (tab.document)
            tab.document->setJavaScriptEnabled(m_settings.documentJavaScript);
    persistSettings();
}

void Shell::applyOpenDefaults(DocumentTab& tab) const
{
    // pdfcraft app/files.rs `apply_initial_view`: a new view opens with the Preferences' display,
    // continuous, gaps and zoom (ViewDefaults); a document that asks for its own page layout
    // (/PageLayout) gets that instead unless "Always use my default zoom and page layout" is on.
    tab.display = m_settings.defaultDisplay == 1 ? layout::Display::TwoUp : layout::Display::Single;
    tab.continuous = m_settings.continuousScrolling;
    tab.cover = false;
    tab.pageGaps = m_settings.showGaps;
    tab.fit = m_settings.defaultZoom == 1 ? layout::Fit::Page : m_settings.defaultZoom == 2 ? layout::Fit::None : layout::Fit::Width;
    tab.zoom = 1.0f;                 // the zoom of Fit::None (100 %)
    if (m_settings.alwaysDefaultView || !tab.document)
        return;
    using PL = Document::PageLayout;
    switch (tab.document->pageLayout()) {
    case PL::SinglePage:            tab.display = layout::Display::Single; tab.continuous = false; break;
    case PL::OneColumn:             tab.display = layout::Display::Single; tab.continuous = true; break;
    case PL::TwoPageLeft:           tab.display = layout::Display::TwoUp;  tab.continuous = false; break;
    case PL::TwoColumnLeft:         tab.display = layout::Display::TwoUp;  tab.continuous = true; break;
    case PL::TwoPageRight:          tab.display = layout::Display::TwoUp;  tab.continuous = false; tab.cover = true; break;
    case PL::TwoColumnRight:        tab.display = layout::Display::TwoUp;  tab.continuous = true; tab.cover = true; break;
    case PL::Default:               break;
    }
}

EngineOptions Shell::engineOptions() const
{
    EngineOptions o;
    o.graphicsAA = m_settings.graphicsAA;
    o.textAA = m_settings.textAA;
    o.colourManagement = m_settings.colourManagement;
    o.cacheMiB = static_cast<size_t>(m_settings.cacheMiB);
    return o;
}

void Shell::applyEngineSettings()
{
    applyEngineOptions(engineOptions());
    m_pages.clear(); m_thumbs.clear();                 // every page bitmap depends on the engine options
    invalidate();
}

void Shell::restoreSession()
{
    // Written by persistSettings() to history.ini as [Session] Count / Path<n> / Page<n>.
    core::Settings store;
    if (m_historyPath.empty() || !store.loadFrom(m_historyPath))
        return;
    const int count = std::clamp(store.integer("Session", "Count", 0), 0, 32);
    int opened = 0;
    for (int i = 0; i < count; ++i) {
        const std::string n = std::to_string(i);
        const std::wstring path = store.text("Session", ("Path" + n).c_str());
        if (path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES)
            continue;                                                // file moved or deleted since
        openPath(path);
        const int page = store.integer("Session", ("Page" + n).c_str(), 0);
        if (DocumentTab* tab = activeTab(); tab && page > 0 && page < tab->document->pageCount())
            goToPage(page);
        ++opened;
    }
    if (opened == 0)
        return;
    const int active = store.integer("Session", "Active", opened - 1);
    if (active >= 0 && active < static_cast<int>(m_tabs.size()))
        activateTab(static_cast<size_t>(active));
}

LRESULT CALLBACK Shell::wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) noexcept
{
    Shell* self = reinterpret_cast<Shell*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        const auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<Shell*>(create->lpCreateParams);
        self->m_hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (!self)
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    try {
        return self->handleMessage(msg, wParam, lParam);
    } catch (const std::exception& e) {
        const std::wstring what = util::fromUtf8(e.what());
        MessageBoxW(hwnd, what.c_str(), L"PDFbin", MB_OK | MB_ICONERROR);
        return 0;
    } catch (...) {
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

void Shell::onSize()
{
    RECT rc{};
    GetClientRect(m_hwnd, &rc);
    m_width = static_cast<float>(rc.right - rc.left) / m_scale;
    m_height = static_cast<float>(rc.bottom - rc.top) / m_scale;
    m_graphics.resize(static_cast<UINT>(rc.right), static_cast<UINT>(rc.bottom));
    layout();
    layoutWebEmbed();   // keep the in-app web/AI overlay docked at the page area's right edge
}

void Shell::applyTheme()
{
    m_systemDark = util::isSystemDarkTheme();
    const bool dark = m_themeChoice == ThemeChoice::Dark || (m_themeChoice == ThemeChoice::System && m_systemDark);
    m_theme = dark ? Theme::darkTheme() : Theme::lightTheme();
    if (m_hwnd) {
        const BOOL useDark = dark ? TRUE : FALSE;
        DwmSetWindowAttribute(m_hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &useDark, sizeof(useDark));
    }
    invalidate();
}

void Shell::setTheme(ThemeChoice choice)
{
    m_themeChoice = choice;
    applyTheme();
    persistSettings();
}

LRESULT Shell::handleMessage(UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg) {
    case WM_CREATE:
        return 0;
    case WM_NCCALCSIZE: {
        // A custom title bar (pdfcraft's AppShell draws its own): the client area covers the
        // caption; the frame stays for the resize borders, and Windows 11's rounded corners and
        // shadow keep working. When maximised, pull the client area inside the monitor's work
        // area so the frame that hangs off-screen does not clip our title bar.
        if (!wParam)
            return 0;
        NCCALCSIZE_PARAMS* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam);
        const WINDOWPLACEMENT placement{ sizeof(WINDOWPLACEMENT) };
        WINDOWPLACEMENT pl = placement;
        GetWindowPlacement(m_hwnd, &pl);
        if (pl.showCmd == SW_SHOWMAXIMIZED) {
            // Windows places a maximized window so that its standard frame hangs off-screen (the
            // top edge sits above the monitor by the caption height). Our client area is the whole
            // window, so its top rows were clipped and the title bar looked glued to the top edge.
            // Make the client area exactly the monitor's work area instead: fully visible and
            // centred title bar, flush sides, bottom clear of the taskbar. With an auto-hiding
            // taskbar (work area == monitor) leave 1 px so it can still be summoned.
            HMONITOR monitor = MonitorFromWindow(m_hwnd, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{ sizeof(MONITORINFO) };
            GetMonitorInfoW(monitor, &mi);
            params->rgrc[0] = mi.rcWork;
            if (mi.rcWork.bottom == mi.rcMonitor.bottom)
                params->rgrc[0].bottom -= 1;
        }
        // Normal: the client area is the whole window rect; the frame draws the border itself.
        return 0;
    }
    case WM_GETMINMAXINFO: {
        // Keep the shell usable when the window is shrunk: at least 760 x 480 DIP.
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
        const float s = m_scale > 0.0f ? m_scale : 1.0f;
        mmi->ptMinTrackSize.x = static_cast<LONG>(760.0f * s);
        mmi->ptMinTrackSize.y = static_cast<LONG>(480.0f * s);
        return 0;
    }
    case WM_NCHITTEST: {
        const POINT screen{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        POINT client = screen;
        ScreenToClient(m_hwnd, &client);
        const float x = static_cast<float>(client.x) / m_scale;
        const float y = static_cast<float>(client.y) / m_scale;
        // Resize borders (8 px) work through the standard non-client path.
        WINDOWPLACEMENT pl{ sizeof(WINDOWPLACEMENT) };
        GetWindowPlacement(m_hwnd, &pl);
        if (pl.showCmd != SW_SHOWMAXIMIZED && !m_fullScreen) {
            const float edge = 8.0f;
            bool left = x < edge, right = x >= m_width - edge, top = y < edge, bottom = y >= m_height - edge;
            // The caption buttons reach the window edge; keep their strip client area so the
            // close button gets its hover and click across its full width.
            if (y < kTitleBarHeight && x >= m_width - 46.0f * 3.0f)
                right = top = false;
            if (top && left)     return HTTOPLEFT;
            if (top && right)    return HTTOPRIGHT;
            if (bottom && left)  return HTBOTTOMLEFT;
            if (bottom && right) return HTBOTTOMRIGHT;
            if (left)            return HTLEFT;
            if (right)           return HTRIGHT;
            if (top)             return HTTOP;
            if (bottom)          return HTBOTTOM;
        }
        return HTCLIENT;
    }
    case WM_NCACTIVATE:
        return TRUE;           // no default frame to repaint
    case WM_SIZE:
        if (wParam != SIZE_MINIMIZED)
            onSize();
        return 0;
    case WM_PAINT:
        render();
        ValidateRect(m_hwnd, nullptr);
        return 0;
    case WM_DPICHANGED: {
        m_dpi = static_cast<float>(HIWORD(wParam));
        m_scale = m_dpi / 96.0f;
        m_graphics.setDpi(m_dpi);
        const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
        SetWindowPos(m_hwnd, nullptr, suggested->left, suggested->top,
                     suggested->right - suggested->left, suggested->bottom - suggested->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        m_pages.clear(); m_thumbs.clear();
        onSize();
        return 0;
    }
    case WM_ACTIVATE:
        if (LOWORD(wParam) != WA_INACTIVE)
            invalidate();
        return 0;
    case WM_SETTINGCHANGE:
        // Windows' "Choose your mode" (light / dark apps) broadcasts this; follow it when the
        // theme is "System".
        if (m_themeChoice == ThemeChoice::System && lParam &&
            std::wcscmp(reinterpret_cast<const wchar_t*>(lParam), L"ImmersiveColorSet") == 0)
            applyTheme();
        return 0;
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        // The momentary Hand (Space held) must not stick when the key-up goes to another window.
        if (m_spaceHeld) {
            m_spaceHeld = false;
            if (m_tool == Tool::Hand && m_toolBeforeHand != Tool::Hand)
                m_tool = m_toolBeforeHand;
        }
        invalidate();
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_TIMER:
        if (wParam == 1) {
            // Cursor blink / toast expiry.
            if (!m_toasts.empty() || m_ui->isFocused("page") || m_ui->isFocused("zoom"))
                invalidate();
            SetTimer(m_hwnd, 1, 500, nullptr);
        }
        return 0;
    case WM_MOUSEMOVE: {
        const float x = static_cast<float>(GET_X_LPARAM(lParam)) / m_scale;
        const float y = static_cast<float>(GET_Y_LPARAM(lParam)) / m_scale;
        m_input.dx = x - (m_input.x < -1e8f ? x : m_input.x);
        m_input.dy = y - (m_input.y < -1e8f ? y : m_input.y);
        m_input.x = x;
        m_input.y = y;
        if (m_captionDragging) {
            // Screen coordinates throughout (GetCursorPos / GetWindowRect / SetWindowPos).
            POINT cursor{};
            GetCursorPos(&cursor);
            if (m_captionDragMaximized) {
                // Wait for a real drag before restoring, so a plain click keeps it maximised.
                const int mx = cursor.x - m_captionDragStart.x, my = cursor.y - m_captionDragStart.y;
                if (mx * mx + my * my < 16)
                    return 0;
                ShowWindow(m_hwnd, SW_RESTORE);
                m_captionDragMaximized = false;
                RECT restored{};
                GetWindowRect(m_hwnd, &restored);
                // Windows convention: the restored window appears under the pointer, with the
                // pointer at the same relative spot of the title bar.
                const float rel = static_cast<float>(m_captionGrabClient.x) / std::max(1.0f, m_width);
                const int grabX = static_cast<int>(std::clamp(rel, 0.1f, 0.9f) * static_cast<float>(restored.right - restored.left));
                SetWindowPos(m_hwnd, nullptr, cursor.x - grabX, cursor.y - m_captionGrabClient.y, 0, 0,
                             SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                m_captionDragStart = cursor;
                GetWindowRect(m_hwnd, &m_captionWindowStart);
                return 0;
            }
            const int dx = cursor.x - m_captionDragStart.x;
            const int dy = cursor.y - m_captionDragStart.y;
            SetWindowPos(m_hwnd, nullptr, m_captionWindowStart.left + dx, m_captionWindowStart.top + dy, 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        if (m_paletteDragging) {
            m_paletteX = x - m_paletteDragStart.left;
            m_paletteY = y - m_paletteDragStart.top;
            m_paletteX = std::clamp(m_paletteX, 0.0f, std::max(0.0f, Ui::width(m_pageArea) - kPaletteWidth));
            m_paletteY = std::clamp(m_paletteY, 0.0f, std::max(0.0f, Ui::height(m_pageArea) - 60.0f));
        }
        invalidate();
        return 0;
    }
    case WM_LBUTTONDOWN: {
        const float x = static_cast<float>(GET_X_LPARAM(lParam)) / m_scale;
        const float y = static_cast<float>(GET_Y_LPARAM(lParam)) / m_scale;
        m_input.x = x;
        m_input.y = y;
        m_input.down = m_input.pressed = true;
        SetFocus(m_hwnd);
        SetCapture(m_hwnd);
        // Title bar drag: only the empty stretch right of the "+" button (ends at tabsEnd + 36) and
        // the trailing icon group (starts at m_width - 256); tabs, buttons and the caption
        // buttons are widgets. With a dialog, the palette or a popup up, the bar is not a drag
        // handle: the press closes the surface and reaches nothing below it.
        float tabsEnd = 44.0f;
        for (const DocumentTab& t : m_tabs)
            tabsEnd += tabWidth(t) + 2.0f;
        const bool modal = m_dialog.kind != DialogKind::None || m_paletteOpen || m_popup.has_value();
        if (y < kTitleBarHeight && x > tabsEnd + 44.0f && x < m_width - (m_chromeHidden ? 318.0f : 284.0f) && !m_fullScreen && !modal) {
            WINDOWPLACEMENT pl{ sizeof(WINDOWPLACEMENT) };
            GetWindowPlacement(m_hwnd, &pl);
            GetCursorPos(&m_captionDragStart);                 // screen coordinates
            GetWindowRect(m_hwnd, &m_captionWindowStart);
            m_captionGrabClient = POINT{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            m_captionDragMaximized = pl.showCmd == SW_SHOWMAXIMIZED;
            m_captionDragging = true;
        }
        invalidate();
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lParam) == HTCLIENT) {
            // lParam holds the hit-test code and the mouse message, not coordinates.
            POINT client{};
            GetCursorPos(&client);
            ScreenToClient(m_hwnd, &client);
            const float x = static_cast<float>(client.x) / m_scale, y = static_cast<float>(client.y) / m_scale;
            const bool overPage = x >= m_pageArea.left && x < m_pageArea.right && y >= m_pageArea.top && y < m_pageArea.bottom;
            // A popup, a dialog or the find bar covers the page: the arrow (pdfcraft: the pointer is
            // over another layer, the canvas tool does not see it).
            const bool covered = m_popup.has_value() || m_dialog.kind != DialogKind::None ||
                                 (m_findOpen && pointIn(findBarRect(), x, y)) ||
                                 (m_mode != Mode::Read && !m_fullScreen && pointIn(m_palette, x, y)) ||
                                 (m_selMenuVisible && pointIn(m_selMenu, x, y)) ||
                                 (m_aiPopup && pointIn(m_aiPopupRect, x, y)) || (m_webViewPopup && pointIn(m_webEmbedRect, x, y));
            const bool hand = !covered && (m_spaceHeld || m_tool == Tool::Hand || m_overLink) && overPage && hasDocument();
            // Splitter cursors on the pane edges (6 DIP band, like the drag area).
            const bool onSplit = (m_toolsPaneOpen && Ui::width(m_toolsPane) > 0 && std::fabs(x - m_toolsPane.right) < 5) ||
                                 (m_rightPanelOpen && Ui::width(m_rightPanelRect) > 0 && std::fabs(x - m_rightPanelRect.left) < 5);
            // Select tool (pdfcraft `TextSelectTool::cursor`): Alt = column select = crosshair; the
            // I-beam only over a glyph's box, the arrow everywhere else on the page.
            bool text = false, cross = false;
            if (!covered && !hand && !m_spaceHeld && m_tool == Tool::Select && overPage && hasDocument()) {
                if ((GetKeyState(VK_MENU) & 0x8000) != 0) {
                    cross = true;
                } else if (const DocumentTab* tab = activeTab()) {
                    D2D_RECT_F pageRect{};
                    const int page = pageUnder(*tab, x, y, pageRect);
                    if (page >= 0) {
                        if (const std::shared_ptr<const text::PageText> layer = tab->document->textLayer(page)) {
                            float vx = 0, vy = 0;
                            screenToView(pageMapFor(*tab, page, pageRect), x, y, vx, vy);
                            text = layer->glyphAt(vx, vy).has_value();
                        }
                    }
                }
            }
            const wchar_t* cursor = hand ? IDC_HAND : onSplit ? IDC_SIZEWE : cross ? IDC_CROSS : text ? IDC_IBEAM : IDC_ARROW;
            SetCursor(LoadCursorW(nullptr, cursor));
            return TRUE;
        }
        break;
    case WM_LBUTTONUP:
        m_input.released = m_input.down;
        m_input.down = false;
        m_captionDragging = false;
        m_paletteDragging = false;
        ReleaseCapture();
        invalidate();
        return 0;
    case WM_LBUTTONDBLCLK: {
        const float x = static_cast<float>(GET_X_LPARAM(lParam)) / m_scale;
        const float y = static_cast<float>(GET_Y_LPARAM(lParam)) / m_scale;
        // The second click of a double-click arrives here (CS_DBLCLKS), not as WM_LBUTTONDOWN:
        // feed it to the input as a press too, or the double-click never reaches the page
        // (selectPress counts it, and the selection's mini-menu would never appear).
        m_input.x = x;
        m_input.y = y;
        m_input.down = m_input.pressed = true;
        SetFocus(m_hwnd);
        SetCapture(m_hwnd);
        // Only the empty stretch of the title bar toggles maximise (not the tabs / buttons).
        float tabsEnd = 44.0f;
        for (const DocumentTab& t : m_tabs)
            tabsEnd += tabWidth(t) + 2.0f;
        if (y < kTitleBarHeight && x > tabsEnd + 44.0f && x < m_width - (m_chromeHidden ? 318.0f : 284.0f) && !m_fullScreen) {
            m_captionDragging = false;
            // pdfcraft: a double click on empty title bar space toggles maximise.
            WINDOWPLACEMENT placement{ sizeof(WINDOWPLACEMENT) };
            GetWindowPlacement(m_hwnd, &placement);
            if (placement.showCmd == SW_SHOWMAXIMIZED)
                ShowWindow(m_hwnd, SW_RESTORE);
            else
                ShowWindow(m_hwnd, SW_MAXIMIZE);
        }
        return 0;
    }
    case WM_RBUTTONUP: {
        const float x = static_cast<float>(GET_X_LPARAM(lParam)) / m_scale;
        const float y = static_cast<float>(GET_Y_LPARAM(lParam)) / m_scale;
        // Title bar appearance button: "Appearance settings…" context menu (chrome.rs).
        if (m_ui && m_ui->inside(m_appearanceRect)) {
            std::vector<MenuItem> items;
            const wchar_t* labels[] = { L"System", L"Light", L"Dark" };
            const CommandId cmds[] = { CommandId::ViewThemeSystem, CommandId::ViewThemeLight, CommandId::ViewThemeDark };
            for (int i = 0; i < 3; ++i) {
                MenuItem it;
                it.label = labels[i];
                it.command = cmds[i];
                it.checked = static_cast<int>(m_themeChoice) == i;
                items.push_back(it);
            }
            items.push_back(MenuItem{});
            MenuItem prefs;
            prefs.label = L"Appearance settings…";
            prefs.command = CommandId::EditPreferences;
            items.push_back(prefs);
            openItemsPopup(m_appearanceRect, std::move(items));
            invalidate();
            return 0;
        }
        // Tab context menu.
        float tabX = 44.0f;
        for (size_t i = 0; i < m_tabs.size(); ++i) {
            const float w = tabWidth(m_tabs[i]);
            if (y < kTitleBarHeight && x >= tabX && x < tabX + w) {
                openItemsPopup(Ui::rect(x, kTitleBarHeight - 4.0f, 1.0f, 1.0f), tabContextMenu(i));
                invalidate();
                return 0;
            }
            tabX += w;
        }
        return 0;
    }
    case WM_MOUSEWHEEL:
        // Wheel notches (a trackpad's fractions add up): the page area takes them as pdfcraft's
        // canvas does, the lists as 48 DIPs each.
        m_input.wheel += static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) / WHEEL_DELTA;
        invalidate();
        return 0;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN: {
        const WPARAM key = wParam;
        const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
        if (key == VK_ESCAPE) {
            m_input.escape = true;
            if (m_popup.has_value() || m_paletteOpen) {
                closePopup();
                m_paletteOpen = false;
                m_input.escape = false;
            } else if (m_dialog.kind != DialogKind::None) {
                closeDialog();
                m_input.escape = false;
            } else if (m_findOpen) {
                // Esc clears the field; a second Esc closes the bar (pdfcraft find/bar.rs).
                if (!m_findText.empty()) {
                    m_findText.clear();
                    m_findMatches.clear();
                    m_findPagesDone = 0;
                    m_find.clear();
                } else {
                    m_findOpen = false;
                    findReset();
                }
                m_input.escape = false;
            } else if (m_fullScreen) {
                runCommand(CommandId::ViewFullScreen);   // Escape leaves full screen
                m_input.escape = false;
            } else if (m_mode == Mode::Read) {
                // Escape leaves Read mode: it hides every toolbar (and the rail), so there is no
                // visible control to leave it - the shortcut is the mouse's substitute, and the
                // user asked for it.
                setMode(Mode::AllTools);
                m_input.escape = false;
            } else if (DocumentTab* t = activeTab(); t && (t->selection || t->selectAll || t->gesture.active)) {
                clearSelection(*t);                      // Escape clears the text selection
                m_input.escape = false;
            }
        } else if (key == VK_RETURN) {
            m_input.enter = true;
        } else if (key == VK_SPACE && !m_ui->hasFocus()) {
            // The tool host's momentary Hand (canvas/bars.rs): Space while held. (A space for a
            // text field comes as a character, WM_CHAR below.)
            m_spaceHeld = true;
            if (m_tool != Tool::Hand) {
                m_toolBeforeHand = m_tool;
                m_tool = Tool::Hand;
            }
        } else if (key == VK_DELETE && !m_ui->hasFocus() && m_selImagePage >= 0) {
            deleteSelectedImage();                     // Delete removes the picked image (Edit-text tool)
        }
        // A focused text field takes the editing keys (craft-libs `EditCommands` and the caret
        // moves, `behavior` `intent.rs`): while a field has the focus they are its keys, not the
        // document's - Ctrl+A selects the field's text, Ctrl+C copies it, and so on.
        if (m_ui->hasFocus()) {
            using text::FieldKey;
            FieldKey fieldKey = FieldKey::None;
            if (!alt) {
                switch (key) {
                case 'A': if (ctrl) fieldKey = FieldKey::SelectAll; break;
                case 'C': if (ctrl) fieldKey = FieldKey::Copy; break;
                case 'X': if (ctrl) fieldKey = FieldKey::Cut; break;
                case 'V': if (ctrl) fieldKey = FieldKey::Paste; break;
                case 'Z': if (ctrl) fieldKey = shift ? FieldKey::Redo : FieldKey::Undo; break;
                case 'Y': if (ctrl) fieldKey = FieldKey::Redo; break;
                case VK_LEFT: fieldKey = FieldKey::Back; break;
                case VK_RIGHT: fieldKey = FieldKey::Forward; break;
                case VK_HOME: fieldKey = FieldKey::Start; break;
                case VK_END: fieldKey = FieldKey::End; break;
                case VK_BACK: fieldKey = FieldKey::Backspace; break;
                case VK_DELETE: fieldKey = FieldKey::Delete; break;
                default: break;
                }
            }
            if (fieldKey != FieldKey::None) {
                m_input.fieldKey = fieldKey;
                m_input.word = ctrl;          // by a word (Ctrl + Left / Right / Backspace / Delete)
                m_input.extend = shift;       // Shift + a move extends the selection
                invalidate();
                return 0;
            }
        }
        if (handleAccelerators(static_cast<int>(key), ctrl, shift, alt))
            return 0;
        invalidate();
        return 0;
    }
    case WM_KEYUP:
    case WM_SYSKEYUP:
        if (wParam == VK_SPACE) {
            m_spaceHeld = false;
            if (m_tool == Tool::Hand && m_toolBeforeHand != Tool::Hand)
                m_tool = m_toolBeforeHand;
        }
        invalidate();
        return 0;
    case WM_CHAR: {
        const wchar_t c = static_cast<wchar_t>(wParam);
        if (c >= 0x20 && c != 0x7F)
            m_input.typed.push_back(c);
        invalidate();
        return 0;
    }
    case WM_CLOSE:
        // pdfcraft's close guard, quit scope: clean tabs close at once, every unsaved
        // document asks before the window goes away.
        beginClose(PendingClose::Quit);
        return 0;
    case WM_DESTROY:
        m_running = false;
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(m_hwnd, msg, wParam, lParam);
}

bool Shell::handleAccelerators(int key, bool ctrl, bool shift, bool alt)
{
    auto cmd = [&](CommandId c) { runCommand(c); return true; };
    if (alt && !ctrl) {
        // Alt alone opens the Menu dropdown (pdfcraft's Windows build reaches the menus through Menu).
        if (m_popup.has_value())
            closePopup();
        else if (Ui::width(m_menuButtonRect) > 0.0f)
            openMenuDropdown();
        return true;
    }
    // The chords of pdfcraft's registry (engine/commands.rs, Windows labels): Ctrl is the command
    // key; `mac_ctrl` reads Ctrl here too (Read mode, the tabs).
    if (ctrl && !alt) {
        switch (key) {
        case 'O': return cmd(CommandId::FileOpen);
        case 'S': return cmd(shift ? CommandId::FileSaveAs : CommandId::FileSave);
        case 'W': return cmd(shift ? CommandId::FileCloseAll : CommandId::FileClose);
        case 'P': return cmd(CommandId::FilePrint);
        case 'D': return cmd(CommandId::FileProperties);
        case 'Z': return cmd(shift ? CommandId::EditRedo : CommandId::EditUndo);   // Redo is Ctrl+Shift+Z
        case 'Y': return cmd(CommandId::EditRedo);
        case 'C': return cmd(CommandId::EditCopy);
        case 'A': selectAllText(); return true;         // Select All: the page, or the document in a continuous view
        case 'F': return cmd(shift ? CommandId::EditAdvancedSearch : CommandId::EditFind);
        case 'H': return cmd(shift ? CommandId::EditReplace : CommandId::ViewReadMode);
        case 'G': findStep(!shift); return true;         // Find next / previous (the find bar's Ctrl+G / Ctrl+Shift+G)
        case 'L': return cmd(CommandId::ViewFullScreen);
        case 'K': return cmd(CommandId::ViewPalette);
        case 'M': return cmd(CommandId::ViewCommentsList);
        case 'B': return cmd(CommandId::PagesBookmarkAdd);
        case 'N': return shift ? cmd(CommandId::ViewFocusPageInput) : false;   // Go to page…: Ctrl+Shift+N
        case VK_TAB: return cmd(shift ? CommandId::WindowPreviousTab : CommandId::WindowNextTab);
        case VK_OEM_PLUS:
        case VK_ADD: return cmd(shift ? CommandId::ViewRotateCw : CommandId::ViewZoomIn);
        case VK_OEM_MINUS:
        case VK_SUBTRACT: return cmd(shift ? CommandId::ViewRotateCcw : CommandId::ViewZoomOut);
        case '0': return cmd(CommandId::ViewZoomPageLevel);
        case '1': return cmd(CommandId::ViewZoomActualSize);
        case '2': return cmd(CommandId::ViewZoomFitWidth);
        case '3': return cmd(CommandId::ViewZoomFitVisible);
        case VK_OEM_COMMA: return cmd(CommandId::EditPreferences);
        case VK_OEM_4: return cmd(CommandId::ViewPreviousView);     // Ctrl+[ (Alt+Left is below)
        case VK_OEM_6: return cmd(CommandId::ViewNextView);         // Ctrl+]
        case VK_OEM_5: return cmd(CommandId::ViewSplit);             // Ctrl+backslash
        case VK_NEXT: stepPage(true); return true;                   // Ctrl+Page Down / Page Up: the next / previous page
        case VK_PRIOR: stepPage(false); return true;
        default: break;
        }
    } else if (!ctrl && !alt) {
        switch (key) {
        case 'V': return cmd(CommandId::ToolSelect);
        case 'H': return cmd(CommandId::ToolHand);
        case VK_F3: findStep(!shift); return true;                   // F3 / Shift+F3: the next / previous match
        case VK_F4: return cmd(shift ? CommandId::ViewToolsPane : CommandId::ViewRightPanel);
        case VK_NEXT:
        case VK_PRIOR: {
            // pdfcraft view.rs `KeyMoves`: Page Down / Page Up scroll a screen in a continuous
            // view, elsewhere (not continuous) they turn the page.
            DocumentTab* tab = activeTab();
            if (!tab || !tab->document || !tab->document->isOpen() || shift)
                return false;
            const bool forward = key == VK_NEXT;
            if (tab->continuous) {
                const float screen = std::max(Ui::height(m_pageArea) - keyLine(), keyLine());
                tab->scrollY += forward ? screen : -screen;
            } else {
                turnRow(*tab, forward, false);
            }
            return true;
        }
        case VK_HOME:
        case VK_END: {
            // Home: the first page's top. End: the bottom of the document in a continuous view,
            // the last page otherwise (pdfcraft `KeyMoves` `to_end`).
            DocumentTab* tab = activeTab();
            if (!tab || !tab->document || !tab->document->isOpen())
                return false;
            const bool forward = key == VK_END;
            if (forward && tab->continuous) {
                tab->scrollY = static_cast<float>(tab->range.y1);
            } else {
                const int last = std::max(0, tab->document->pageCount() - 1);
                scrollToPage(*tab, forward ? last : 0);
            }
            return true;
        }
        default: break;
        }
    }
    // The arrows, with whatever modifiers (pdfcraft: the tool host takes Shift + arrow for the
    // selection, the view's `KeyMoves` the rest; Alt + Left / Right and Ctrl + Left / Right are the
    // view's commands).
    switch (key) {
    case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN: {
        DocumentTab* tab = activeTab();
        if (!tab || !tab->document || !tab->document->isOpen())
            return false;
        if (alt && (key == VK_LEFT || key == VK_RIGHT)) {
            // Acrobat's and browsers' Alt+Left / Alt+Right: back and forward through the view history.
            m_ui->blur();
            viewHistory(key == VK_RIGHT);
            return true;
        }
        if (m_ui->isFocused("find") || m_ui->isFocused("replace") || m_ui->isFocused("page") || m_ui->isFocused("zoom"))
            return false;
        const bool forward = key == VK_RIGHT || key == VK_DOWN;
        const bool across = key == VK_LEFT || key == VK_RIGHT;
        if (shift && ctrl && !across) {
            // Ctrl+Shift+Down / Ctrl+Shift+Up: the end / the start of the document.
            if (forward && tab->continuous)
                tab->scrollY = static_cast<float>(tab->range.y1);
            else
                scrollToPage(*tab, forward ? std::max(0, tab->document->pageCount() - 1) : 0);
            return true;
        }
        if (shift) {
            // Shift + arrow: the selection's head moves (shell_select.cpp, pdfcraft text_selection.rs);
            // with nothing selected the view leaves the arrow be (craft-libs `KeyMoves::of`).
            nudgeSelection(forward, across);
            return true;
        }
        if (!across && ctrl)
            return false;                         // Ctrl+Up / Ctrl+Down: nothing
        const layout::Row row = tab->placed.empty() ? layout::Row{ 0, 0 } : layout::shownRow(tab->placed.count(), tab->page, layoutOptions(*tab));
        if (ctrl) {
            stepPage(forward);                   // Ctrl+Left / Ctrl+Right: Previous / Next page (a turn, remembered)
        } else if (!across) {
            // Up / Down: a key line, or not continuous with the row at its edge that way, a turn.
            const bool atEdge = forward ? tab->scrollY >= static_cast<float>(tab->range.y1) - static_cast<float>(layout::EDGE)
                                        : tab->scrollY <= static_cast<float>(tab->range.y0) + static_cast<float>(layout::EDGE);
            if (!tab->continuous && atEdge)
                turnRow(*tab, forward, false);
            else
                tab->scrollY += forward ? keyLine() : -keyLine();
        } else {
            // Left / Right: turn when the row shows whole to that way (or the content cannot scroll
            // farther), else scroll across (`side_edge`).
            const float vw = Ui::width(m_pageArea);
            const auto xs = layout::offsetRange(0.0, tab->placed.size.width, vw);
            const float x = tab->scrollX;
            const layout::Rect rr = tab->placed.rowRect(row);
            const bool sideEdge = forward ? (x >= static_cast<float>(xs.second) - static_cast<float>(layout::EDGE) || rr.x1 <= x + vw + static_cast<float>(layout::EDGE))
                                          : (x <= static_cast<float>(xs.first) + static_cast<float>(layout::EDGE) || rr.x0 >= x - static_cast<float>(layout::EDGE));
            if (sideEdge)
                turnRow(*tab, forward, true);
            else
                tab->scrollX += forward ? keyLine() : -keyLine();
        }
        return true;
    }
    case VK_ESCAPE:
        return false;    // processed by the frame (closes one thing at a time)
    }
    return false;
}

} // namespace pdfbin
