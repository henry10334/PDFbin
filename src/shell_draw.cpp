// Shell: layout and drawing (docs/UI_SPEC.md §2). Part 2 of shell.cpp.
#include "shell_internal.h"
#include "resource.h"
#include "ui/catalog.h"
#include "ui/icon.h"
#include "util.h"
#include "version.h"
#include <windowsx.h>
#include <algorithm>
#include <cmath>

namespace pdfbin {

using namespace ui;

namespace {

constexpr float kTabHeight = 32.0f;
constexpr float kTabPaddingX = 10.0f;

const wchar_t* const kModeStrip[] = { L"All tools", L"Read", L"Edit", L"Convert", L"E-Sign" };

const char* appearanceIconFor(ThemeChoice choice) noexcept
{
    switch (choice) {
    case ThemeChoice::System: return "monitor";
    case ThemeChoice::Light:  return "sun";
    case ThemeChoice::Dark:   return "moon";
    case ThemeChoice::Black:  return "circle";
    }
    return "monitor";
}

} // namespace

// ---- geometry ---------------------------------------------------------------------------

void Shell::layout()
{
    const float w = m_width, h = m_height;
    // Read mode and full screen hide all chrome. The fold button (m_chromeHidden) hides the mode
    // bar only: the title bar (tabs, window buttons) stays, as do the tools pane, rail and panels.
    const bool hiddenChrome = m_mode == Mode::Read || m_fullScreen;
    const bool noModeBar = hiddenChrome || m_chromeHidden;
    m_titleBar = hiddenChrome ? D2D_RECT_F{} : Ui::rect(0, 0, w, kTitleBarHeight);
    float y = hiddenChrome ? 0.0f : kTitleBarHeight;
    m_modeBar = noModeBar ? D2D_RECT_F{} : Ui::rect(0, y, w, kModeBarHeight);
    y += noModeBar ? 0.0f : kModeBarHeight;
    m_body = Ui::rect(0, y, w, h - y);

    const bool showTools = m_toolsPaneOpen && !hiddenChrome && !(m_mode == Mode::Read);
    const bool showPanel = m_rightPanelOpen && m_rightPanel != RightPanelKind::None && !hiddenChrome && hasDocument();
    const bool showRail = !hiddenChrome && hasDocument() && !m_allToolsView;

    float left = 0.0f, right = w;
    m_toolsPane = D2D_RECT_F{};
    m_rightPanelRect = D2D_RECT_F{};
    m_rail = D2D_RECT_F{};

    if (showTools) {
        m_toolsPane = Ui::rect(0, y, m_toolsPaneWidth, h - y);
        left = m_toolsPaneWidth + 1.0f;
    }
    if (showRail && !m_railOnRight) {
        m_rail = Ui::rect(left, y, kRailWidth, h - y);
        left += kRailWidth + 1.0f;
    }
    if (showPanel) {
        m_rightPanelRect = Ui::rect(w - m_rightPanelWidth, y, m_rightPanelWidth, h - y);
        right = w - m_rightPanelWidth - 1.0f;
    }
    if (showRail && m_railOnRight) {
        m_rail = Ui::rect(right - kRailWidth, y, kRailWidth, h - y);
        right = right - kRailWidth - 1.0f;
    }
    m_pageArea = Ui::rect(left, y, std::max(1.0f, right - left), h - y);
    ensureSplitTab();
    m_splitArea = D2D_RECT_F{};
    if (m_splitView) {
        // Split view (build 47): the page area's right half is the second pane;
        // the main pane (m_pageArea) keeps every input path unchanged.
        const float fullW = Ui::width(m_pageArea);
        const float halfW = std::max(1.0f, fullW * 0.5f);
        m_splitArea = Ui::rect(m_pageArea.left + halfW, m_pageArea.top, std::max(1.0f, fullW - halfW), Ui::height(m_pageArea));
        m_pageArea = Ui::rect(m_pageArea.left, m_pageArea.top, halfW, Ui::height(m_pageArea));
    }

    // The floating palette sits 10 pt into the page area's left margin, 14 pt below the bar.
    const float pw = std::min(kPaletteWidth, Ui::width(m_pageArea) - 8.0f);
    const size_t toolCount = std::size(kQuickTools);
    const float ph = 8.0f + static_cast<float>(toolCount) * 40.0f + 91.0f + 8.0f;   // + colour swatches (build 51)
    m_palette = Ui::rect(m_pageArea.left + std::min(m_paletteX, std::max(0.0f, Ui::width(m_pageArea) - pw - 4.0f)),
                         m_pageArea.top + m_paletteY, pw, ph);
}

// ---- frame --------------------------------------------------------------------------------

void Shell::render()
{
    if (m_rendering)
        return;   // nested WM_PAINT (a WebView2 COM call pumped messages mid-frame): skip; BeginPaint/EndPaint keeps the region queued (build 53)
    struct RenderingGuard {
        bool& flag;
        ~RenderingGuard() { flag = false; }
    } guard{ m_rendering };   // RAII: reset even if drawing throws (build 53)
    m_rendering = true;
    if (m_themeDirty) {
        m_themeDirty = false;
        applyTheme();
    }
    if (!m_ui)
        m_ui = std::make_unique<Ui>(m_graphics, m_theme, m_input);
    layout();
    m_graphics.begin();
    try {
        drawFrame();
    } catch (const std::exception&) {
        m_graphics.end();
        m_ui->endFrame();
        m_input.endFrame();
        return;   // the RAII guard clears m_rendering
    }
    const HRESULT hr = m_graphics.end();
    if (hr == D2DERR_RECREATE_TARGET) {
        m_graphics.discardTarget();
        m_pages.clear();
        m_thumbs.clear();
        const UINT w = static_cast<UINT>(m_width * m_scale), h = static_cast<UINT>(m_height * m_scale);
        m_graphics.resize(w, h);
    }
    m_graphics.present();
    m_ui->endFrame();
    m_input.endFrame();
    // m_rendering cleared by the RAII guard (build 53)
}

void Shell::renderError(const std::wstring& message)
{
    log::error(L"render", message);
    m_graphics.begin();
    const D2D_RECT_F full = Ui::rect(0, 0, m_width, m_height);
    m_ui->fill(full, m_theme.canvasBg);
    m_ui->text(message.c_str(), Ui::rect(40, 40, m_width - 80, m_height - 80), 14.0f, m_theme.text, false,
               DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);
    m_graphics.end();
    m_graphics.present();
}

void Shell::drawFrame()
{
    Ui& ui = *m_ui;
    // Input gate: a modal dialog, or an open popup (with its submenu). Everything outside is
    // drawn but inert (see Ui::setGate).
    if (m_dialog.kind != DialogKind::None) {
        ui.setGate(m_dialog.rect);
    } else if (m_paletteOpen) {
        // The palette is a modal layer: a press outside its card closes it and reaches nothing
        // below (the page area under the backdrop would otherwise take it and start a selection).
        ui.setGate(paletteCardRect());
    } else if (m_popup.has_value()) {
        // Every open popup (root, submenu, sub-submenu) stays interactive; the rest is inert.
        const Popup& p = *m_popup;
        D2D_RECT_F a = p.rect, b{}, c{};
        if (!p.openRects.empty()) {
            a = p.openRects[0];
            if (p.openRects.size() > 1) b = p.openRects[1];
            if (p.openRects.size() > 2) c = p.openRects[2];
        }
        ui.setGate(a, b, c);
    } else {
        ui.clearGate();
    }
    const D2D_RECT_F full = Ui::rect(0, 0, m_width, m_height);
    ui.fill(full, m_theme.canvasBg);

    if (m_mode != Mode::Read && !m_fullScreen) {
        drawTitleBar();
        if (!m_chromeHidden)
            drawModeBar();
    }
    if (hasDocument() && !m_allToolsView) {
        drawToolsPane();
        drawPageArea();
        if (m_rightPanelOpen)
            drawRightPanel();
        if (!m_fullScreen && m_mode != Mode::Read)
            drawViewRail();
        if (m_mode != Mode::Read && !m_fullScreen)
            drawToolPalette();
        if (m_findOpen)
            drawFindBar();
    } else if (m_allToolsView) {
        drawToolsPane();
        drawAllToolsView();
    } else {
        drawToolsPane();
        drawHomeView();
    }
    drawCommandPalette();
    drawPopups();
    drawDialogs();
    drawToasts();
}

void Shell::drawTitleBar()
{
    Ui& ui = *m_ui;
    ui.fill(m_titleBar, m_theme.titleBg);

    // Leading: Home.
    const D2D_RECT_F home = Ui::rect(8, (kTitleBarHeight - kTabHeight) * 0.5f, kTabHeight, kTabHeight);
    const bool onHome = !hasDocument();
    if (ui.iconButton("home", "home", home, m_theme.captionIcon, onHome, kIconBar, 6.0f)) {
        // Home: show the home view (closes nothing; pdfcraft selects the home tab).
        m_allToolsView = false;
        m_active = m_tabs.size();
        m_mode = Mode::AllTools;
        updateTitle();
    }

    // Document tabs, clipped to the room left of the trailing icon group: a tab that does not
    // fit is cut off there instead of being drawn over the settings / caption buttons.
    float x = 44.0f;
    const float tabY = (kTitleBarHeight - kTabHeight) * 0.5f;
    const float tabsMax = m_width - 46.0f * 3.0f - 38.0f - 34.0f * 3.0f - (m_chromeHidden ? 34.0f : 0.0f) - 8.0f;
    {
    // The clip covers the tabs and "+" only: the trailing icon group and the caption buttons
    // are drawn after this block and must not be clipped.
    Ui::ClipGuard tabsClip(ui, Ui::rect(0, 0, std::max(60.0f, tabsMax), kTitleBarHeight));
    for (size_t i = 0; i < m_tabs.size(); ++i) {
        DocumentTab& tab = m_tabs[i];
        const float w = tabWidth(tab);
        const D2D_RECT_F r = Ui::rect(x, tabY, w, kTabHeight);
        const bool active = i == m_active;
        if (active)
            ui.fill(r, m_theme.tabActiveBg, 6.0f);
        else if (ui.hover(r))
            ui.fill(r, m_theme.hover, 6.0f);
        const D2D_RECT_F iconRect = Ui::rect(r.left + 10, r.top, 16, kTabHeight);
        ui.icon("file-text", iconRect, active ? m_theme.text : m_theme.textSecondary, 16.0f);
        if (tab.modified) {
            ui.fill(Ui::rect(r.left + 28, r.top + (kTabHeight - 5.0f) * 0.5f, 5, 5), m_theme.textSecondary, 2.5f);
        }
        const float textLeft = r.left + (tab.modified ? 38.0f : 30.0f);
        const float closeW = active || ui.hover(r) ? 26.0f : 6.0f;
        const D2D_RECT_F textRect = Ui::rect(textLeft, r.top, std::max(10.0f, w - (textLeft - r.left) - closeW - 4.0f), kTabHeight);
        ui.text(tab.title.c_str(), textRect, 12.5f, active ? m_theme.text : m_theme.textSecondary, active);
        // Close button.
        if (active || ui.hover(r)) {
            const D2D_RECT_F close = Ui::rect(r.right - closeW - 2, r.top + 4, 24, kTabHeight - 8);
            // ids are per tab so each tab owns its press / hover state
            const std::string closeId = "tabclose:" + std::to_string(i);
            m_tabCloseRect = close;
            if (ui.iconButton(closeId.c_str(), "x", close, m_theme.textSecondary, false, 14.0f, 4.0f)) {
                closeTab(i);
                return;
            }
        }
        const std::string selectId = "tabsel:" + std::to_string(i);
        const D2D_RECT_F selectRect = Ui::rect(r.left, r.top, w - closeW - 2, kTabHeight);
        if (ui.clicked(selectId.c_str(), selectRect))
            activateTab(i);
        x += w + 2.0f;
    }
    // "+" opens another document (in a new tab).
    const D2D_RECT_F open = Ui::rect(x + 4, tabY, 32, kTabHeight);
    if (ui.iconButton("openplus", "plus", open, m_theme.textSecondary, false, 16.0f, 6.0f)) {
        openFile();
        return;
    }
    }   // end of the tab strip clip

    // Trailing: Discord, help, appearance, settings, then the system caption buttons. The group
    // must end left of the first caption button (m_width - 3 * 46) with a 6 px gap.
    float rx = m_width - 46.0f * 3.0f - 38.0f;
    if (m_chromeHidden) {
        // Mode bar folded: the unfold button sits at the right of the group (where the window's
        // top-right corner was the fold button's home), so the mode bar stays one click away.
        const D2D_RECT_F unfold = Ui::rect(rx, (kTitleBarHeight - 32) * 0.5f, 32, 32);
        if (ui.iconButton("chromeunfold", "chevron-down", unfold, m_theme.captionIcon, false, kIconBar, 6.0f))
            m_chromeHidden = false;
        rx -= 34;
    }
    const D2D_RECT_F settings = Ui::rect(rx, (kTitleBarHeight - 32) * 0.5f, 32, 32);
    if (ui.iconButton("settings", "settings", settings, m_theme.captionIcon, false, kIconBar, 6.0f))
        openDialog(DialogKind::Preferences);
    rx -= 34;
    const D2D_RECT_F appearance = Ui::rect(rx, (kTitleBarHeight - 32) * 0.5f, 32, 32);
    m_appearanceRect = appearance;
    const char* appIcon = appearanceIconFor(m_themeChoice);
    if (ui.iconButton("appearance", appIcon, appearance, m_theme.captionIcon, false, kIconBar, 6.0f))
        cycleTheme();
    rx -= 34;
    const D2D_RECT_F help = Ui::rect(rx, (kTitleBarHeight - 32) * 0.5f, 32, 32);
    if (ui.iconButton("help", "circle-help", help, m_theme.captionIcon, false, kIconBar, 6.0f))
        openDialog(DialogKind::Shortcuts);
    rx -= 34;
    const D2D_RECT_F discord = Ui::rect(rx, (kTitleBarHeight - 32) * 0.5f, 32, 32);
    if (ui.iconButton("discord", "messages-square", discord, m_theme.captionIcon, false, kIconBar, 6.0f))
        runCommand(CommandId::HelpDiscord);

    // Caption buttons (minimise / maximise-restore / close) at the right edge, drawn by us: the
    // custom title bar (WM_NCCALCSIZE) removes Windows' own. Windows 11 look: 46 px wide, full
    // title-bar height, thin glyph (minus / square / overlapping squares / x); hover tints the
    // button, and the close button tints red (#C42B1C) with a white glyph.
    const float cw = 46.0f;
    float cx = m_width - cw * 3;
    WINDOWPLACEMENT pl{ sizeof(WINDOWPLACEMENT) };
    GetWindowPlacement(m_hwnd, &pl);
    const bool maximised = pl.showCmd == SW_SHOWMAXIMIZED;
    struct Cap { const char* id; const char* icon; UINT msg; bool close; } caps[] = {
        { "capmin", "minus", SC_MINIMIZE, false },
        { "capmax", maximised ? "copy" : "square", static_cast<UINT>(maximised ? SC_RESTORE : SC_MAXIMIZE), false },
        { "capclose", "x", SC_CLOSE, true },
    };
    for (const Cap& c : caps) {
        const D2D_RECT_F r = Ui::rect(cx, 0, cw, kTitleBarHeight);
        const bool hover = ui.inside(r);
        if (hover)
            ui.fill(r, c.close ? m_theme.windowCloseHover : m_theme.windowButtonHover);
        ui.icon(c.icon, r, hover && c.close ? m_theme.windowCloseText : m_theme.captionIcon, 16.0f);
        if (ui.clicked(c.id, r)) {
            ReleaseCapture();
            PostMessageW(m_hwnd, WM_SYSCOMMAND, c.msg, 0);
        }
        cx += cw;
    }
}

void Shell::drawModeBar()
{
    Ui& ui = *m_ui;
    ui.fill(m_modeBar, m_theme.barBg);
    ui.fill(Ui::rect(m_modeBar.left, m_modeBar.bottom - 1, Ui::width(m_modeBar), 1), m_theme.border);

    // Every y below is a window coordinate: start from this bar's own top edge (the title
    // bar sits above it). Widgets positioned from 0 would land inside the title bar.
    const float top = m_modeBar.top;
    const float rowY = top + (kModeBarHeight - 32.0f) * 0.5f;
    float x = 8.0f;
    const float h = kModeBarHeight;
    // "Menu" button: opens the vertical list of menus (File, Edit, Pages, View, Sign, Window,
    // Help); each entry expands its items to the right. pdfcraft has no horizontal menu bar.
    {
        const D2D_RECT_F r = Ui::rect(x, rowY, 80, 32);
        m_menuButtonRect = r;
        const bool open = m_popup.has_value() && m_popup->fromMenuButton;
        if (open)
            ui.fill(r, m_theme.pressed, 6.0f);
        else if (ui.hover(r))
            ui.fill(r, m_theme.hover, 6.0f);
        ui.icon("menu", Ui::rect(r.left + 8, r.top, 18, 32), m_theme.text, kIconBar);
        ui.text(L"Menu", Ui::rect(r.left + 32, r.top, r.right - r.left - 32, 32), 13.0f, m_theme.text);
        if (ui.clicked("menu", r)) {
            if (open)
                closePopup();
            else
                openMenuDropdown();
        }
        x += 88.0f;
    }

    // Tools pane toggle (pdfcraft: panel_left reopens the collapsed All tools pane).
    if (!m_fullScreen && m_mode != Mode::Read) {
        const D2D_RECT_F r = Ui::rect(x, rowY, 36, 32);
        if (ui.iconButton("toolspanetoggle", "panel-left", r, m_theme.text, m_toolsPaneOpen, kIconBar, 6.0f))
            m_toolsPaneOpen = !m_toolsPaneOpen;
        x += 42.0f;
    }

    // Mode strip (text tabs).
    float stripX = x;
    const float stripY = rowY;
    for (size_t i = 0; i < std::size(kModeStrip); ++i) {
        const float tw = m_graphics.measureText(kModeStrip[i], m_graphics.textFormat(13.0f, true, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER)) + 24.0f;
        const D2D_RECT_F r = Ui::rect(stripX, stripY, tw, 32);
        const bool active = (i == 0 && m_mode == Mode::AllTools) || (i == 1 && m_mode == Mode::Read) ||
                            (i == 2 && m_mode == Mode::Edit) || (i == 3 && m_mode == Mode::Convert) || (i == 4 && m_mode == Mode::Sign);
        ui.text(kModeStrip[i], r, 13.0f, active ? m_theme.text : m_theme.textSecondary, active, DWRITE_TEXT_ALIGNMENT_CENTER);
        if (active)
            ui.fill(Ui::rect(r.left + 6, top + h - 3, tw - 12, 2), m_theme.accent, 1.0f);
        const std::string id = "mode:" + std::to_string(i);
        if (ui.clicked(id.c_str(), r)) {
            if (i == 1)
                runCommand(CommandId::ViewReadMode);
            else
                setMode(i == 0 ? Mode::AllTools : (i == 2 ? Mode::Edit : (i == 3 ? Mode::Convert : Mode::Sign)));
        }
        stripX += tw;
    }

    // Trailing: the fold button (right of Print; hides the mode bar), the document buttons, then
    // the search field.
    const float room = m_width;
    const bool documentButtons = room >= 200.0f;
    float rx = m_width - 8.0f;
    if (documentButtons) {
        {
            rx -= 32.0f;
            const D2D_RECT_F r = Ui::rect(rx, rowY, 32, 32);
            if (ui.iconButton("chromefold", "chevron-up", r, m_theme.textSecondary, false, kIconBar, 6.0f))
                m_chromeHidden = true;       // the mode bar folds; a chevron-down in the title bar unfolds it
            rx -= 4.0f;
        }
        struct B { const char* id; const char* icon; CommandId cmd; } buttons[] = {
            { "mbprint", "printer", CommandId::FilePrint },
            { "mbsave", "save", CommandId::FileSave },
            { "mbinfo", "info", CommandId::FileProperties },
        };
        for (const B& b : buttons) {
            rx -= 32.0f;
            const D2D_RECT_F r = Ui::rect(rx, rowY, 32, 32);
            if (ui.iconButton(b.id, b.icon, r, m_theme.text, false, kIconBar, 6.0f))
                runCommand(b.cmd);
            rx -= 4.0f;
        }
        rx -= 4.0f;
    }
    const bool compactSearch = room < 256.0f + 116.0f;
    if (compactSearch) {
        rx -= 32.0f;
        const D2D_RECT_F r = Ui::rect(rx, rowY, 32, 32);
        m_searchButtonRect = r;
        if (ui.iconButton("mbsearchicon", "search", r, m_theme.text, false, kIconBar, 6.0f))
            openPalette(std::wstring());
    } else {
        const float fieldW = 256.0f;
        rx -= fieldW;
        const D2D_RECT_F r = Ui::rect(rx, rowY, fieldW, 32);
        m_searchFieldRect = r;
        ui.fill(r, m_theme.barBg, 16.0f);
        ui.stroke(r, m_theme.border, 1.0f, 16.0f);
        ui.icon("search", Ui::rect(r.left + 10, r.top, 16, 32), m_theme.textTertiary, 16.0f);
        ui.text(L"Find tools and commands", Ui::rect(r.left + 32, r.top, fieldW - 32 - 40, 32), 12.5f, m_theme.textTertiary);
        ui.text(L"Ctrl K", Ui::rect(r.right - 54, r.top, 46, 32), 11.0f, m_theme.textTertiary, false, DWRITE_TEXT_ALIGNMENT_TRAILING);
        if (ui.clicked("mbsearch", r))
            openPalette(std::wstring());
    }
}

void Shell::drawToolsPane()
{
    if (Ui::width(m_toolsPane) <= 0)
        return;
    Ui& ui = *m_ui;
    ui.fill(m_toolsPane, m_theme.panelBg);
    ui.fill(Ui::rect(m_toolsPane.right, m_toolsPane.top, 1, Ui::height(m_toolsPane)), m_theme.border);

    // Splitter drag.
    const D2D_RECT_F splitter = Ui::rect(m_toolsPane.right - 3, m_toolsPane.top, 7, Ui::height(m_toolsPane));
    if (m_input.pressed && ui.interactive(splitter)) {     // interactive: not under a dialog's or the palette's gate
        m_draggingToolsSplit = true;
        m_input.pressed = false;
    }
    if (m_input.released)
        m_draggingToolsSplit = false;
    if (m_draggingToolsSplit) {
        m_toolsPaneWidth = std::clamp(m_input.x, 200.0f, 480.0f);
        if (m_input.x < 160.0f)
            m_toolsPaneOpen = false;
    }

    if (m_selectedGroup < 0)
        drawToolsPaneList();
    else
        drawToolOptions();
}

void Shell::drawToolsPaneList()
{
    Ui& ui = *m_ui;
    const float pad = 12.0f;
    const float w = Ui::width(m_toolsPane) - pad * 2;

    // Header: "All tools" + collapse.
    const D2D_RECT_F title = Ui::rect(m_toolsPane.left + pad, m_toolsPane.top + 10, w - 32, 28);
    ui.text(L"All tools", title, 13.0f, m_theme.text, true);
    const D2D_RECT_F collapse = Ui::rect(m_toolsPane.right - 36, m_toolsPane.top + 8, 28, 28);
    if (ui.iconButton("toolscollapse", "minimize-2", collapse, m_theme.textSecondary, false, 16.0f, 6.0f))
        m_toolsPaneOpen = false;

    // Search field.
    const D2D_RECT_F search = Ui::rect(m_toolsPane.left + pad, title.bottom + 6, w, 32);
    m_toolSearchFieldRect = search;
    if (ui.textField("toolssearch", search, m_toolsQuery, L"Search tools and commands\u2026"))
        openPalette(m_toolsQuery);

    // Rows.
    float y = search.bottom + 8.0f;
    float contentH = 0.0f;
    for (size_t i = 0; i < kToolGroupCount; ++i) {
        const ToolGroup& g = kToolGroups[i];
        if (g.availability != Availability::Ready && g.availability != Availability::Optional)
            continue;
        contentH += kRowHeight;
    }
    const D2D_RECT_F listRect = Ui::rect(m_toolsPane.left, y, Ui::width(m_toolsPane), m_toolsPane.bottom - y - 40.0f);
    m_toolsScroll = std::clamp(m_toolsScroll, 0.0f, std::max(0.0f, contentH - Ui::height(listRect)));
    m_toolsScroll -= ui.wheelOver(listRect);
    m_toolsScroll = std::clamp(m_toolsScroll, 0.0f, std::max(0.0f, contentH - Ui::height(listRect)));
    ui.pushClip(listRect);
    float ry = y - m_toolsScroll;
    for (size_t i = 0; i < kToolGroupCount; ++i) {
        const ToolGroup& g = kToolGroups[i];
        if (g.availability == Availability::Planned)
            continue;
        const D2D_RECT_F row = Ui::rect(m_toolsPane.left + pad - 6, ry, Ui::width(m_toolsPane) - (pad - 6) * 2, kRowHeight);
        const bool selected = m_selectedGroup == static_cast<int>(i);
        const bool dimmed = g.availability == Availability::Optional;
        const std::string id = std::string("group:") + g.id;
        if (ui.listRow(id.c_str(), row, selected)) {
            m_selectedGroup = static_cast<int>(i);
        }
        const Colour hue = hueColor(g.hue);
        const D2D_RECT_F iconRect = Ui::rect(row.left + 8, row.top, 28, kRowHeight);
        if (selected)
            ui.fill(iconRect, Colour{ hue.r, hue.g, hue.b, 0.14f }, 6.0f);
        ui.icon(g.icon, iconRect, dimmed ? m_theme.textTertiary : hue, kIconList);
        const D2D_RECT_F label = Ui::rect(iconRect.right + 6, row.top, Ui::width(row) - 44, kRowHeight);
        if (g.availability == Availability::Optional) {
            ui.text(util::fromUtf8(g.label).c_str(), label, 13.0f, m_theme.textSecondary);
            const float lw = m_graphics.measureText(util::fromUtf8(g.label).c_str(), m_graphics.textFormat(13.0f, false, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER));
            const D2D_RECT_F badge = Ui::rect(label.left + lw + 8, row.top + 9, 54, 16);
            ui.fill(badge, m_theme.badgeBg, 8.0f);
            ui.text(L"Optional", badge, 10.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        } else {
            ui.text(util::fromUtf8(g.label).c_str(), label, 13.0f, m_theme.text);
        }
        ry += kRowHeight;
    }
    // "View more" link after the last group (the dark screenshot shows it under the list).
    const D2D_RECT_F more = Ui::rect(m_toolsPane.left + pad, ry + 4, w, 24);
    ui.text(L"View more", more, 13.0f, m_theme.link);
    if (ui.clicked("viewmore", more))
        m_allToolsView = true;
    contentH += 32.0f;
    ui.popClip();
    ui.endScroll(listRect, contentH, m_toolsScroll);
}

// The menu command a tool-pane item runs, for the tools whose engine half is already in
// (pdfcraft `organize`: rotate / delete / duplicate / insert blank / reverse). None = the
// item still toasts "not available in this build yet".
// Routes a Tools-pane catalog item to its command. Order matters:
//   1. per-group exact routes (the same label means different things in different groups:
//      "Text" exports plain text, adds a text box, or adds a form text field),
//   2. exact labels with one unambiguous target,
//   3. the scan group's labels (wired separately, before the generic fallbacks existed),
//   4. case-insensitive substring fallbacks for everything else.
// Every non-planned catalog item must resolve here; planned items never reach this function.
static CommandId commandForToolItem(const char* groupId, const char* label)
{
    const std::string l = label ? label : "";
    const std::string g = groupId ? groupId : "";
    // Per-group disambiguation.
    if (g == "export" && l == "Text")
        return CommandId::ExportText;
    if (g == "edit" && l == "Text")
        return CommandId::ToolFreeText;   // Edit > Add content: place a text box
    if (g == "form" && l == "Text")
        return CommandId::FormAddText;
    if (g == "form" && l == "Date")
        return CommandId::FormAddDate;
    if (g == "form" && l == "Digital signature")
        return CommandId::SignAddField;
    if (g == "form" && l == "Flatten")
        return CommandId::FormFlatten;
    if (g == "edit" && l == "Image")
        return CommandId::EditAddImage;
    if (g == "form" && l == "Image")
        return CommandId::FormAddImage;
    if (g == "fill_sign" && l == "Line")
        return CommandId::FillSignLine;
    if (g == "protect" && l == "Properties")
        return CommandId::FileProperties;
    if (g == "redact" && l == "Properties")
        return CommandId::RedactProperties;
    // Exact labels.
    if (l == "Rotate")
        return CommandId::PagesRotate;
    if (l == "Delete")
        return CommandId::PagesDelete;
    if (l == "Insert")
        return CommandId::PagesInsertBlank;
    if (l == "Duplicate")
        return CommandId::PagesDuplicate;
    if (l == "Reverse")
        return CommandId::PagesReverse;
    if (l == "Edit text & images")
        return CommandId::ToolEditText;
    if (l == "Header and footer")
        return CommandId::EditHeaderFooter;
    if (l == "Watermark")
        return CommandId::EditWatermark;
    if (l == "Background")
        return CommandId::EditBackground;
    if (l == "Bates numbering")
        return CommandId::EditBates;
    if (l == "Sticky note")
        return CommandId::ToolComment;
    if (l == "Highlight")
        return CommandId::ToolHighlightMark;
    if (l == "Underline" || l == "Strikethrough" || l == "Squiggly")
        return CommandId::ToolHighlightMark;   // selection menu applies the exact kind
    if (l == "Freehand")
        return CommandId::ToolDrawInk;
    if (l == "Rectangle")
        return CommandId::ToolDrawRect;
    if (l == "Oval")
        return CommandId::ToolDrawOval;
    if (l == "Line")
        return CommandId::ToolDrawLine;
    if (l == "Arrow")
        return CommandId::ToolDrawArrow;
    if (l == "Text box")
        return CommandId::ToolFreeText;
    if (l == "Flatten")
        return CommandId::AnnotFlatten;
    // Exact labels the substring fallbacks used to miss or misroute.
    if (l == "Tab order (column)")
        return CommandId::FormTabColumn;
    if (l == "Validate all signatures")
        return CommandId::SignValidate;
    if (l == "Certify invisible")
        return CommandId::SignCertifyInvisible;
    if (l == "Optimize scanned documents")
        return CommandId::ScanEnhanceScanned;
    if (l == "Change signature / initials")
        return CommandId::SignChangeSignature;
    if (l == "Link")
        return CommandId::EditAddLink;
    if (l == "Attach file")
        return CommandId::EditAttach;
    if (l == "Extract")
        return CommandId::PagesExtract;
    if (l == "Organize")
        return CommandId::PagesOrganize;
    if (l == "Replace")
        return CommandId::PagesReplace;
    if (l == "Page grid")
        return CommandId::PagesOrganize;
    if (l == "Page labels")
        return CommandId::PagesLabels;
    if (l == "Comment list")
        return CommandId::ViewCommentsList;
    if (l == "Remove hidden info")
        return CommandId::RedactRemoveHidden;
    if (l == "Remove security")
        return CommandId::ProtectRemove;
    if (l == "Mark text / images")
        return CommandId::ToolRedactMark;
    if (l == "Redact pages")
        return CommandId::RedactApply;
    if (l == "Find & redact")
        return CommandId::RedactMarkText;
    if (l == "Field list")
        return CommandId::ViewFormFields;
    if (l == "Clear fields")
        return CommandId::EditClearForm;
    if (l == "Button")
        return CommandId::FormAddButton;
    if (l == "Digitally sign")
        return CommandId::SignDigital;
    if (l == "Colour conversion")
        return CommandId::ConvertCmyk;
    if (l == "Info")
        return CommandId::MeasureInfo;
    if (l == "Export")
        return CommandId::MeasureExport;
    if (l == "Archive")
        return CommandId::PdfAConvert;
    if (l == "Check")
        return CommandId::AccessibilityCheck;
    if (l == "Report")
        return CommandId::TagsReport;
    if (l == "Tags panel")
        return CommandId::TagsReport;
    if (l == "PDF/A")
        return CommandId::PdfACheck;
    if (l == "Preflight")
        return CommandId::PdfACheck;
    if (l == "Standards")
        return CommandId::PdfACheck;
    if (l == "Single file")
        return CommandId::FileNewFromFile;
    if (l == "Separate PDFs")
        return CommandId::CombineSeparate;
    if (l == "Images")
        return CommandId::FileNewImages;
    if (l == "Alt text")
        return CommandId::SetAltText;
    if (l == "Sanitize")
        return CommandId::RedactSanitize;
    // Scan & OCR (the scan group): the items were placeholders until the OCR wiring landed.
    if (g == "scan") {
        if (l == "Recognize in this file")
            return CommandId::ScanRecognize;
        if (l == "Recognize in multiple files")
            return CommandId::ScanRecognizeMultiple;
        if (l == "Enhance scanned file")
            return CommandId::ScanEnhanceScanned;
        if (l == "Correct recognized text")
            return CommandId::ScanOcrVerify;
        if (l == "Enhance camera image")
            return CommandId::ScanEnhanceImage;
    }
    // Case-insensitive substring fallbacks (needles lowercase, label lowered once): a catalog
    // label's first word is capitalized but continuations are not, so case-sensitive needles
    // silently missed ("…all images", "…scale", "…untagged").
    {
        std::string lt = l;
        for (char& c : lt)
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char>(c - 'A' + 'a');
        const auto has = [&lt](const char* needle) { return lt.find(needle) != std::string::npos; };
        if (has("booklet")) return CommandId::ImposeBooklet;
        if (has("n-up") || has("nup")) return CommandId::ImposeNUp;
        if (has("printer marks") && has("emove")) return CommandId::PrinterMarksRemove;
        if (has("printer marks")) return CommandId::PrinterMarksAdd;
        if (has("print readiness")) return CommandId::PrintReadiness;
        if (has("cmyk")) return CommandId::ConvertCmyk;
        if (has("hairline")) return CommandId::FixHairlines;
        if (has("pdf/a") && has("heck")) return CommandId::PdfACheck;
        if (has("pdf/a") && has("onvert")) return CommandId::PdfAConvert;
        if (has("pdf/a") && has("emove")) return CommandId::PdfARemoveId;
        if (has("pdf/x") && has("emove")) return CommandId::PdfXRemoveId;
        if (has("export measurements")) return CommandId::MeasureExport;
        if (has("distance")) return CommandId::MeasureDistance;
        if (has("perimeter")) return CommandId::MeasurePerimeter;
        if (has("area")) return CommandId::MeasureArea;
        if (has("angle")) return CommandId::MeasureAngle;
        if (has("radius")) return CommandId::MeasureRadius;
        if (has("diameter")) return CommandId::MeasureDiameter;
        if (has("snap")) return CommandId::MeasureSnap;
        if (has("scale")) return CommandId::MeasureScale;
        if (has("measurements") || has("measurement info") || has("measure info")) return CommandId::MeasureInfo;
        if (has("extract pages")) return CommandId::PagesExtract;
        if (has("split")) return CommandId::PagesSplit;
        if (has("insert pages")) return CommandId::PagesInsert;
        if (has("replace pages") || has("replace page")) return CommandId::PagesReplace;
        if (has("move pages")) return CommandId::PagesMove;
        if (has("rotate pages")) return CommandId::PagesRotateDialog;
        if (has("page boxes")) return CommandId::PagesBoxes;
        if (has("crop")) return CommandId::PagesCrop;
        if (has("page properties") || has("page transitions")) return CommandId::PagesProperties;
        if (has("initial view")) return CommandId::InitialViewEdit;
        if (has("combine")) return CommandId::CombineMultiple;
        if (has("blank")) return CommandId::FileNewBlank;
        if (has("from text") || has("text document")) return CommandId::FileNewText;
        if (has("from images")) return CommandId::FileNewImages;
        if (has("clipboard")) return CommandId::FileNewClipboard;
        if (has("multiple files")) return CommandId::FileNewMultiple;
        if (has("from file")) return CommandId::FileNewFromFile;
        if (has("text field")) return CommandId::FormAddText;
        if (has("check box")) return CommandId::FormAddCheck;
        if (has("radio")) return CommandId::FormAddRadio;
        if (has("combo") || has("drop-down")) return CommandId::FormAddCombo;
        if (has("list box")) return CommandId::FormAddList;
        if (has("push button") || has("button field")) return CommandId::FormAddButton;
        if (has("image field") || has("image button")) return CommandId::FormAddImage;
        if (has("date field")) return CommandId::FormAddDate;
        if (has("signature field")) return CommandId::SignAddField;
        if (has("import") && has("data")) return CommandId::FormImportData;
        if (has("export") && has("data")) return CommandId::FormExportData;
        if (has("flatten")) return CommandId::FormFlatten;
        if (has("detect")) return CommandId::FormDetect;
        if (has("tab order")) return CommandId::FormTabRow;
        if (has("calculation order")) return CommandId::FormCalcOrder;
        if (has("field properties")) return CommandId::FormFieldProps;
        if (has("xfa")) return CommandId::FormXfaInfo;
        if (has("add image")) return CommandId::EditAddImage;
        if (has("add link") || has("create link") || has("add hyperlink")) return CommandId::EditAddLink;
        if (has("recolor")) return CommandId::EditRecolorText;
        if (has("copy all text")) return CommandId::EditCopyAllText;
        if (has("save embedded image") || has("save image")) return CommandId::EditSaveImage;
        if (has("snapshot")) return CommandId::EditSnapshot;
        if (has("column select")) return CommandId::EditColumnSelect;
        if (has("advanced search")) return CommandId::EditAdvancedSearch;
        if (has("cloud")) return CommandId::ToolDrawCloud;
        if (has("stamp")) return CommandId::ToolStamp;
        if (has("redact mark")) return CommandId::ToolRedactMark;
        if (has("checkmark")) return CommandId::FillSignCheck;
        if (has("cross")) return CommandId::FillSignCross;
        if (has("initials")) return CommandId::FillSignInitials;
        if (has("signature") && !has("clear")) return CommandId::FillSignSignature;
        if (has("dot")) return CommandId::FillSignDot;
        if (has("line")) return CommandId::FillSignLine;
        if (has("date")) return CommandId::FillSignDate;
        if (has("text")) return CommandId::FillSignText;
        if (has("password") && has("emove")) return CommandId::ProtectRemove;
        if (has("owner password") || has("unlock")) return CommandId::ProtectUnlockOwner;
        if (has("clear signature")) return CommandId::SignClear;
        if (has("certificate")) return CommandId::SignDigital;
        if (has("certify")) return CommandId::SignCertify;
        if (has("validate")) return CommandId::SignValidate;
        if (has("digital signature") || has("sign document")) return CommandId::SignDigital;
        if (has("password")) return CommandId::ProtectPassword;
        if (has("console")) return CommandId::JavaScriptConsole;
        if (has("document scripts") || has("scripts")) return CommandId::DocScripts;
        if (has("wizard") || has("actions")) return CommandId::WizardRun;
        if (has("compare")) return CommandId::CompareFiles;
        if (has("audit space") || has("space audit")) return CommandId::SpaceAudit;
        if (has("autotag") || has("make accessible")) return CommandId::Autotag;
        if (has("tag form fields") || has("tag fields")) return CommandId::TagFields;
        if (has("accessibility check")) return CommandId::AccessibilityCheck;
        if (has("untagged")) return CommandId::UntaggedCount;
        if (has("reading order") || has("reading options")) return CommandId::ReadingOptions;
        if (has("alt text")) return CommandId::SetAltText;
        if (has("tags report") || has("tag structure")) return CommandId::TagsReport;
        if (has("optimi") && has("advanced")) return CommandId::OptimizeAdvanced;
        if (has("optimi") || has("reduce file")) return CommandId::OptimizeReduce;
        if (has("png")) return CommandId::ExportPng;
        if (has("export") && (has("jpeg") || has("jpg"))) return CommandId::ExportJpeg;
        if (has("all images")) return CommandId::ExportAllImages;
        if (has("markdown")) return CommandId::ExportMarkdown;
        if (has("rich text") || has("rtf")) return CommandId::ExportRtf;
        if (has("powerpoint") || has("pptx")) return CommandId::ExportPptx;
        if (has("word") || has("docx")) return CommandId::ExportDocx;
        if (has("opendocument") || has("odt")) return CommandId::ExportOdt;
        if (has("xhtml")) return CommandId::ExportXhtml;
        if (has("html")) return CommandId::ExportHtml;
        if (has("svg")) return CommandId::ExportSvg;
        if (has("postscript") || has("eps")) return CommandId::ExportPs;
        if (has("export") && has("text")) return CommandId::ExportText;
        if (has("export bookmarks")) return CommandId::BookmarksExport;
        if (has("import bookmarks")) return CommandId::BookmarksImport;
        if (has("3d")) return CommandId::Annots3d;
    }
    return CommandId::None;
}

void Shell::drawToolOptions()
{
    Ui& ui = *m_ui;
    const ToolGroup* g = toolGroupAt(static_cast<size_t>(m_selectedGroup));
    if (!g) {
        m_selectedGroup = -1;
        return;
    }
    const float pad = 12.0f;
    const float w = Ui::width(m_toolsPane) - pad * 2;
    const D2D_RECT_F back = Ui::rect(m_toolsPane.left + 4, m_toolsPane.top + 8, 28, 28);
    if (ui.iconButton("toolsback", "chevron-left", back, m_theme.textSecondary, false, 18.0f, 6.0f))
        m_selectedGroup = -1;
    const D2D_RECT_F title = Ui::rect(back.right + 2, m_toolsPane.top + 10, w - 40, 28);
    ui.text(util::fromUtf8(g->label).c_str(), title, 13.0f, m_theme.text, true);
    const D2D_RECT_F collapse = Ui::rect(m_toolsPane.right - 36, m_toolsPane.top + 8, 28, 28);
    if (ui.iconButton("toolscollapse2", "minimize-2", collapse, m_theme.textSecondary, false, 16.0f, 6.0f))
        m_toolsPaneOpen = false;
    ui.fill(Ui::rect(m_toolsPane.left + pad, title.bottom + 6, w, 1), m_theme.border);

    float y = title.bottom + 18.0f;
    float contentH = 0.0f;
    for (size_t s = 0; s < g->sectionCount; ++s) {
        if (g->sections[s].title)
            contentH += 28.0f;
        contentH += static_cast<float>(g->sections[s].count) * 32.0f + 8.0f;
    }
    const D2D_RECT_F body = Ui::rect(m_toolsPane.left, y, Ui::width(m_toolsPane), m_toolsPane.bottom - y);
    ui.pushClip(body);
    float ry = y - m_toolsScroll;
    for (size_t s = 0; s < g->sectionCount; ++s) {
        const CatalogSection& sec = g->sections[s];
        if (sec.title) {
            ui.text(util::fromUtf8(sec.title).c_str(), Ui::rect(m_toolsPane.left + pad, ry, w, 24), 11.0f, m_theme.textSecondary, true);
            ry += 28.0f;
        }
        for (size_t k = 0; k < sec.count; ++k) {
            const CatalogItem& it = sec.items[k];
            const D2D_RECT_F row = Ui::rect(m_toolsPane.left + pad - 6, ry, Ui::width(m_toolsPane) - (pad - 6) * 2, 32);
            const std::string id = std::string("item:") + g->id + ":" + it.label;
            if (ui.listRow(id.c_str(), row, false) && !it.planned) {
                if (const CommandId cmd = commandForToolItem(g->id, it.label); cmd != CommandId::None)
                    runCommand(cmd);   // implemented organize tool: run it on the current page
                else
                    toast(util::format(L"%s is not available in this build yet.", util::fromUtf8(it.label).c_str()));
            }
            ui.text(util::fromUtf8(it.label).c_str(), Ui::rect(row.left + 12, row.top, Ui::width(row) - 24, 32), 13.0f,
                    it.planned ? m_theme.textTertiary : m_theme.text);
            ry += 32.0f;
        }
        ry += 8.0f;
        ui.fill(Ui::rect(m_toolsPane.left + pad, ry - 4, w, 1), m_theme.border);
    }
    ui.popClip();
    ui.endScroll(body, contentH, m_toolsScroll);
}

} // namespace pdfbin
