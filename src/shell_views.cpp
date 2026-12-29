// Shell: Home view, All tools view, popups, command palette, dialogs, toasts, commands.
// Part 4 of shell.cpp.
#include "shell_internal.h"
#include "core/geom/place.h"
#include "resource.h"
#include "ui/catalog.h"
#include "util.h"
#include "version.h"
#include <shlobj.h>
#include <shellapi.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>

namespace pdfbin {

using namespace ui;

namespace {

struct RecommendedTool {
    const char* groupId;
    const wchar_t* detail;
};
// home.rs: the five tiles of the Home view.
const RecommendedTool kRecommended[] = {
    { "organize", L"Page grid \u00b7 Rotate \u00b7 Delete" },
    { "comment",  L"Sticky note \u00b7 Highlight text \u00b7 Underline" },
    { "form",     L"Field list" },
    { "edit",     L"Rotate pages \u00b7 Insert pages \u00b7 Delete pages" },
    { "protect",  L"Protect with password \u00b7 Remove hidden information" },
};

float textWidth(Graphics& g, const wchar_t* s, float size, bool semibold = false)
{
    return g.measureText(s, g.textFormat(size, semibold, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER));
}

// The window's client area in DIPs: what a popup stays inside (craft-libs ui-contract `screen_for`).
D2D_RECT_F windowBounds(float width, float height) noexcept
{
    return Ui::rect(0.0f, 0.0f, width, height);
}

geom::PageRect toPageRect(const D2D_RECT_F& r) noexcept
{
    return geom::PageRect::make(r.left, r.top, r.right, r.bottom);
}

D2D_RECT_F toD2D(const geom::PageRect& r) noexcept
{
    return Ui::rect(r.x0, r.y0, r.width(), r.height());
}

// The size of a popup's content: 32 a row, 9 a separator, 4 top and bottom margins, as drawPopup
// lays them out; at least `minWidth` wide.
void popupSize(const std::vector<MenuItem>& items, Graphics& g, float minWidth, float& w, float& h)
{
    w = minWidth;
    h = 6.0f;
    for (const MenuItem& it : items) {
        if (!it.label)
            h += 9.0f;
        else {
            h += 32.0f;
            w = std::max(w, textWidth(g, it.dynamicLabel.empty() ? it.label : it.dynamicLabel.c_str(), 13.0f) +
                               (it.shortcut ? 110.0f : 56.0f));
        }
    }
}

// Where a popup hangs from `anchor` (pdfcraft `Overlay::menu()`: below its anchor, aligned to the
// anchor's start, opening upward when the room below is too short and above is larger, then kept
// inside the window; the content's height is capped to the room). A point-sized anchor is where
// the pointer was, a context menu's (`Anchor::Point`, no gap); a larger one is the control the
// popup hangs from (`Anchor::Response`, a 4 px gap). A popup that fits on neither side keeps its
// height and slides over its anchor (pdfcraft's rule for a context menu; its control menus scroll
// instead, which these do not) rather than losing rows.
D2D_RECT_F placePopup(const D2D_RECT_F& anchor, float w, float h, float windowW, float windowH) noexcept
{
    const bool atPoint = Ui::width(anchor) <= 1.0f && Ui::height(anchor) <= 1.0f;
    geom::PlaceRequest request = geom::PlaceRequest::make(toPageRect(anchor), w, h, toPageRect(windowBounds(windowW, windowH)));
    request.gap = atPoint ? 0.0f : 4.0f;
    request.coversAnchor = true;
    return toD2D(geom::place(request).rect);
}

// A submenu: beside its row (to the right), aligned to the row's top, opening to the left when the
// room to the right is too short and the left is larger, upward from the row's bottom when it runs
// past the window bottom from the row's top and fits upward, then kept inside the window (pdfcraft
// `Overlay::submenu()`: `Side::End`, `Align::Start`, flipping across).
D2D_RECT_F placeSubmenu(const D2D_RECT_F& row, float w, float h, float windowW, float windowH) noexcept
{
    // Hung from 2 px past the row: the popup overlaps its parent's edge, so no seam shows between them.
    const D2D_RECT_F anchor = Ui::rect(row.left, row.top, Ui::width(row) + 2.0f, Ui::height(row));
    geom::PlaceRequest request = geom::PlaceRequest::make(toPageRect(anchor), w, h, toPageRect(windowBounds(windowW, windowH)));
    request.side = geom::Side::End;
    request.flipsAcross = true;
    return toD2D(geom::place(request).rect);
}

// Where the view rail's display menu hangs: beside the rail, away from it - left of its button
// when the rail is docked right, right of it when docked left - so the menu covers the canvas, not
// the rail's other controls (pdfcraft hangs it below the button, as any control's menu; the rail
// is one narrow column, so here it opens beside). The menu's top lines up with the button's; one
// that runs past the window bottom opens upward from the button's bottom (the beside-an-anchor
// rule of `Overlay::submenu()`); it flips back over the rail only when the canvas side has no
// room, and it stays inside the window.
D2D_RECT_F placeRailMenu(const D2D_RECT_F& button, bool railOnRight, float w, float h, float windowW, float windowH) noexcept
{
    geom::PlaceRequest request = geom::PlaceRequest::make(toPageRect(button), w, h, toPageRect(windowBounds(windowW, windowH)));
    request.side = railOnRight ? geom::Side::Start : geom::Side::End;
    request.align = geom::Align::Start;
    request.flipsAcross = true;
    request.gap = 4.0f;
    return toD2D(geom::place(request).rect);
}

} // namespace

// ---- Home view -----------------------------------------------------------------------------

void Shell::drawHomeView()
{
    Ui& ui = *m_ui;
    ui.fill(m_pageArea, m_theme.canvasBg);
    const float columnW = std::min(1064.0f, Ui::width(m_pageArea) - 64.0f);
    float x = m_pageArea.left + (Ui::width(m_pageArea) - columnW) * 0.5f;
    float y = m_pageArea.top + 20.0f;

    ui.text(L"Welcome to PDFbin", Ui::rect(x, y, columnW, 36), 24.0f, m_theme.text, true, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    y += 36.0f;
    ui.text(L"An open-source PDF workbench \u2014 local, private, and scriptable.", Ui::rect(x, y, columnW, 22), 13.5f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    y += 34.0f;

    // Recommended tools: five tools plus "Open file", spread evenly over the card's inner width
    // (the card is exactly as tall as its content).
    const size_t tileCount = std::size(kRecommended) + 1;
    const float innerW = columnW - 32.0f, gap = 8.0f;
    const float tileW = (innerW - gap * static_cast<float>(tileCount - 1)) / static_cast<float>(tileCount);
    const float tileH = 96.0f;
    const D2D_RECT_F rec = Ui::rect(x, y, columnW, 52.0f + tileH + 16.0f);
    ui.fill(rec, m_theme.panelBg, 12.0f);
    ui.stroke(rec, m_theme.border, 1.0f, 12.0f);
    ui.text(L"Recommended tools", Ui::rect(rec.left + 16, rec.top + 14, innerW, 24), 13.5f, m_theme.text, true, DWRITE_TEXT_ALIGNMENT_LEADING);
    float tx = rec.left + 16.0f, ty = rec.top + 52.0f;
    for (size_t i = 0; i < std::size(kRecommended); ++i) {
        const ToolGroup* g = toolGroup(kRecommended[i].groupId);
        if (!g)
            continue;
        const D2D_RECT_F tile = Ui::rect(tx, ty, tileW, tileH);
        const std::string id = std::string("rec:") + g->id;
        if (ui.listRow(id.c_str(), tile, false))
            m_selectedGroup = static_cast<int>(toolGroupIndex(g));
        ui.stroke(tile, m_theme.border, 1.0f, 8.0f);
        ui.icon(g->icon, Ui::rect(tile.left + 12, tile.top + 10, 20, 20), hueColor(g->hue), 18.0f);
        ui.text(util::fromUtf8(g->label).c_str(), Ui::rect(tile.left + 38, tile.top + 8, tileW - 46, 22), 13.0f, m_theme.text, true, DWRITE_TEXT_ALIGNMENT_LEADING);
        ui.text(kRecommended[i].detail, Ui::rect(tile.left + 12, tile.top + 34, tileW - 24, 34), 11.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);
        ui.text(L"Use now", Ui::rect(tile.left + 12, tile.bottom - 26, 80, 20), 12.0f, m_theme.link, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        tx += tileW + gap;
    }
    // "Open file" tile.
    const D2D_RECT_F openTile = Ui::rect(tx, ty, tileW, tileH);
    ui.fill(openTile, m_theme.fieldBg, 8.0f);
    ui.stroke(openTile, m_theme.border, 1.0f, 8.0f);
    ui.icon("file-input", Ui::rect(openTile.left + tileW * 0.5f - 14, openTile.top + 22, 28, 28), m_theme.textSecondary, 26.0f);
    ui.text(L"Open file", Ui::rect(openTile.left, openTile.bottom - 30, tileW, 22), 12.0f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_CENTER);
    if (ui.clicked("homeopen", openTile))
        openFile();
    y = rec.bottom + 20.0f;

    // Recent.
    ui.text(L"Recent", Ui::rect(x, y, columnW, 22), 15.0f, m_theme.text, true, DWRITE_TEXT_ALIGNMENT_LEADING);
    y += 30.0f;
    if (m_recentFiles.empty()) {
        ui.text(L"Files you open will be listed here.", Ui::rect(x, y, columnW, 22), 12.5f, m_theme.textTertiary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        y += 32.0f;
    } else {
        for (size_t i = 0; i < m_recentFiles.size() && i < 8; ++i) {
            const std::wstring& path = m_recentFiles[i];
            const D2D_RECT_F row = Ui::rect(x - 8, y, columnW + 16, 46);
            const std::string id = "recent:" + std::to_string(i);
            if (ui.listRow(id.c_str(), row, false)) {
                openPath(path);
                return;
            }
            ui.icon("file-text", Ui::rect(row.left + 16, row.top, 18, 46), rgb(0xE03E3E), 18.0f);
            // Roomy text boxes: a 13 pt line needs ~20 px for its descenders, an 11 pt line ~18.
            ui.text(util::fileNamePart(path).c_str(), Ui::rect(row.left + 44, row.top + 1, columnW - 200, 22), 13.0f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING);
            ui.text(path.c_str(), Ui::rect(row.left + 44, row.top + 24, columnW - 200, 18), 11.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
            y += 50.0f;
        }
    }
    // Pinned folders (File > Open > Pin folder\u2026): a click browses that folder.
    ui.text(L"Pinned folders", Ui::rect(x, y, columnW, 22), 15.0f, m_theme.text, true, DWRITE_TEXT_ALIGNMENT_LEADING);
    y += 30.0f;
    if (m_pinnedFolders.empty()) {
        ui.text(L"Pin a folder from File > Open > Pin folder\u2026 and it will be listed here.", Ui::rect(x, y, columnW, 22), 12.5f, m_theme.textTertiary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        y += 32.0f;
    } else {
        for (size_t i = 0; i < m_pinnedFolders.size(); ++i) {
            const std::wstring& folder = m_pinnedFolders[i];
            const D2D_RECT_F row = Ui::rect(x - 8, y, columnW + 16, 46);
            const std::string id = "pinned:" + std::to_string(i);
            if (ui.listRow(id.c_str(), row, false)) {
                openInFolder(folder);
                return;
            }
            ui.icon("files", Ui::rect(row.left + 16, row.top, 18, 46), m_theme.textSecondary, 18.0f);
            ui.text(util::fileNamePart(folder).c_str(), Ui::rect(row.left + 44, row.top + 1, columnW - 200, 22), 13.0f, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_LEADING);
            ui.text(folder.c_str(), Ui::rect(row.left + 44, row.top + 24, columnW - 200, 18), 11.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
            y += 50.0f;
        }
    }
    y += 12.0f;
    ui.text(L"PRIVACY", Ui::rect(x, y, columnW, 16), 10.0f, m_theme.textTertiary, true, DWRITE_TEXT_ALIGNMENT_LEADING);
    y += 18.0f;
    ui.text(L"PDFbin works offline. No telemetry, no account, and no cloud processing unless you add a provider.", Ui::rect(x, y, columnW, 22), 12.5f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
}

// ---- All tools view -----------------------------------------------------------------------

void Shell::drawAllToolsView()
{
    Ui& ui = *m_ui;
    ui.fill(m_pageArea, m_theme.canvasBg);
    const float pad = 32.0f;
    const float columnW = Ui::width(m_pageArea) - pad * 2;
    float y = m_pageArea.top + pad;
    ui.text(L"All tools", Ui::rect(m_pageArea.left + pad, y, columnW, 32), 22.0f, m_theme.text, true, DWRITE_TEXT_ALIGNMENT_LEADING);
    const D2D_RECT_F back = Ui::rect(m_pageArea.left + pad, y + 40, 110, 30);
    if (ui.textButton("alltoolsback", L"\u2039 Back", back, 12.5f, true))
        m_allToolsView = false;
    y += 90.0f;
    const float tileW = 184.0f, tileH = 96.0f, gap = 8.0f;
    const int columns = std::max(1, static_cast<int>(columnW / (tileW + gap)));
    for (size_t c = 0; c < kToolCategoryCount; ++c) {
        const ToolCategory& cat = kToolCategories[c];
        ui.text(util::fromUtf8(cat.label).c_str(), Ui::rect(m_pageArea.left + pad, y, columnW, 22), 14.0f, m_theme.text, true, DWRITE_TEXT_ALIGNMENT_LEADING);
        y += 32.0f;
        int col = 0;
        for (size_t k = 0; k < cat.count; ++k) {
            const ToolGroup* g = toolGroup(cat.groups[k]);
            if (!g)
                continue;
            const float tx = m_pageArea.left + pad + static_cast<float>(col) * (tileW + gap);
            const D2D_RECT_F tile = Ui::rect(tx, y, tileW, tileH);
            const std::string id = std::string("alltools:") + g->id;
            if (ui.listRow(id.c_str(), tile, false)) {
                m_allToolsView = false;
                m_selectedGroup = static_cast<int>(toolGroupIndex(g));
            }
            ui.stroke(tile, m_theme.border, 1.0f, 8.0f);
            const bool dimmed = g->availability == Availability::Planned;
            const Colour hue = hueColor(g->hue);
            ui.icon(g->icon, Ui::rect(tile.left + 12, tile.top + 10, 20, 20), dimmed ? m_theme.textTertiary : hue, 18.0f);
            ui.text(util::fromUtf8(g->label).c_str(), Ui::rect(tile.left + 38, tile.top + 8, tileW - 46, 22), 13.5f, dimmed ? m_theme.textTertiary : m_theme.text, true, DWRITE_TEXT_ALIGNMENT_LEADING);
            // Two item names as the detail, "Planned · M7" otherwise.
            std::wstring detail;
            if (dimmed) {
                detail = util::format(L"Planned \u00b7 %s", util::fromUtf8(g->note ? g->note : "").c_str());
            } else if (g->availability == Availability::Optional && g->note) {
                detail = util::fromUtf8(g->note);
            } else {
                size_t shown = 0;
                for (size_t s = 0; s < g->sectionCount && shown < 2; ++s)
                    for (size_t i = 0; i < g->sections[s].count && shown < 2; ++i) {
                        if (!detail.empty())
                            detail += L" \u00b7 ";
                        detail += util::fromUtf8(g->sections[s].items[i].label);
                        ++shown;
                    }
            }
            ui.text(detail.c_str(), Ui::rect(tile.left + 12, tile.top + 34, tileW - 24, 34), 11.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);
            if (g->availability == Availability::Optional) {
                const D2D_RECT_F badge = Ui::rect(tile.right - 64, tile.top + 8, 54, 18);
                ui.fill(badge, m_theme.accent.withAlpha(0.14f), 9.0f);
                ui.text(L"Optional", badge, 10.0f, m_theme.accent, true, DWRITE_TEXT_ALIGNMENT_CENTER);
            }
            if (++col >= columns) {
                col = 0;
                y += tileH + gap;
            }
        }
        if (col != 0)
            y += tileH + gap;
        y += 16.0f;
        if (y > m_pageArea.bottom - tileH)
            break;
    }
}

// ---- popups --------------------------------------------------------------------------------

void Shell::openDisplayMenu()
{
    // The view rail's Page display button (pdfcraft chrome/view_rail.rs): the rows' marks come
    // from the commands' checked state (decorateMenuItem), not from here.
    Popup p;
    p.menuIndex = 100;
    auto add = [&](const wchar_t* label, CommandId cmd) {
        MenuItem it;
        it.label = label;
        it.command = cmd;
        it.shortcut = ui::shortcutFor(cmd);
        decorateMenuItem(it);
        p.items.push_back(it);
    };
    add(L"Single page", CommandId::ViewDisplaySingle);
    add(L"Two-page view", CommandId::ViewDisplayTwoUp);
    add(L"Continuous scrolling", CommandId::ViewDisplayContinuous);
    add(L"Show gaps between pages", CommandId::ViewDisplayGaps);
    add(L"Show cover page in two-page view", CommandId::ViewDisplayCover);
    add(L"Fit to width scrolling", CommandId::ViewFitWidthScrolling);
    add(L"Fit one full page", CommandId::ViewFitOnePage);
    add(L"Actual size", CommandId::ViewZoomActualSize);
    add(L"Zoom to page level", CommandId::ViewZoomPageLevel);
    add(L"Fit visible", CommandId::ViewZoomFitVisible);
    add(L"Read mode", CommandId::ViewReadMode);
    add(L"Full screen mode", CommandId::ViewFullScreen);
    float w = 0.0f, h = 0.0f;
    popupSize(p.items, m_graphics, 300.0f, w, h);
    p.rect = placeRailMenu(m_displayButtonRect, m_railOnRight, w, h, m_width, m_height);
    m_popup = std::move(p);
}

void Shell::openMenuDropdown()
{
    // The Menu button's dropdown: the top-level menus as a vertical list (pdfcraft has no
    // horizontal menu bar). Each row expands its items in a submenu to the right; drawPopup
    // handles that level of nesting.
    std::vector<MenuItem> items;
    items.reserve(m_menus.size());
    for (const ui::Menu& m : m_menus) {
        MenuItem it{};
        it.label = m.title;
        it.submenu = m.items;
        decorateMenuItem(it);              // the rows' checked / disabled state, as the catalog has it now
        items.push_back(std::move(it));
    }
    openItemsPopup(m_menuButtonRect, std::move(items));
    if (m_popup.has_value())
        m_popup->fromMenuButton = true;
}

void Shell::openItemsPopup(const D2D_RECT_F& anchor, std::vector<MenuItem> items)
{
    Popup p;
    p.items = std::move(items);
    p.menuIndex = -1;
    float w = 0.0f, h = 0.0f;
    popupSize(p.items, m_graphics, 200.0f, w, h);
    p.rect = placePopup(anchor, w, h, m_width, m_height);
    m_popup = std::move(p);
}

void Shell::drawPopups()
{
    if (!m_popup.has_value())
        return;
    Popup& p = *m_popup;
    // A press anywhere outside the open popups closes them (the Menu button included); Escape is
    // handled in the key path.
    bool inside = m_ui->inside(p.rect);
    for (const D2D_RECT_F& r : p.openRects)
        inside = inside || m_ui->inside(r);
    if (m_input.pressed && !inside) {
        closePopup();
        return;
    }
    p.openRects.clear();
    drawPopup(p, p.openRects, true);
}

void Shell::drawPopup(Popup& popup, std::vector<D2D_RECT_F>& openRects, bool root)
{
    Ui& ui = *m_ui;
    const D2D_RECT_F& r = popup.rect;
    openRects.push_back(r);
    if (root)
        ui.shadow(r, 8.0f);
    ui.fill(r, m_theme.panelBg, 8.0f);
    ui.stroke(r, m_theme.border, 1.0f, 8.0f);

    // Row rectangles (separators have none).
    std::vector<D2D_RECT_F> rows(popup.items.size());
    float y = r.top + 4.0f;
    for (size_t i = 0; i < popup.items.size(); ++i) {
        if (!popup.items[i].label) {
            y += 9.0f;
        } else {
            rows[i] = Ui::rect(r.left + 4, y, Ui::width(r) - 8, 32);
            y += 32.0f;
        }
    }

    // The highlighted row. It sticks while the pointer is in this popup's open submenu (or on the
    // popup's margin), so moving right into the submenu never closes it, and moves only when the
    // pointer reaches another row of this popup. Every level keeps its own highlight because the
    // open popups persist across frames.
    int highlighted = popup.highlighted;
    if (highlighted < 0 || highlighted >= static_cast<int>(popup.items.size()) ||
        !popup.items[static_cast<size_t>(highlighted)].label)
        highlighted = -1;
    if (!(popup.child && ui.inside(popup.child->rect))) {
        for (size_t i = 0; i < popup.items.size(); ++i) {
            if (popup.items[i].label && ui.inside(rows[i])) {
                highlighted = static_cast<int>(i);
                break;
            }
        }
    }
    popup.highlighted = highlighted;

    // Rows. The highlighted row's submenu is drawn after the loop, so the rows below it stay
    // visible and the submenu paints on top of them.
    int openSub = -1;
    y = r.top + 4.0f;
    for (size_t i = 0; i < popup.items.size(); ++i) {
        const MenuItem& it = popup.items[i];
        if (!it.label) {
            ui.fill(Ui::rect(r.left + 8, y + 4, Ui::width(r) - 16, 1), m_theme.border);
            y += 9.0f;
            continue;
        }
        const D2D_RECT_F row = rows[i];
        y += 32.0f;
        const bool hl = highlighted == static_cast<int>(i) && !it.disabled;
        if (hl)
            ui.fill(row, m_theme.hover, 6.0f);
        const Colour fg = it.disabled ? m_theme.textTertiary : m_theme.text;
        if (it.checked)
            ui.icon("check", Ui::rect(row.left + 6, row.top, 20, 32), fg, 14.0f);
        ui.text(it.dynamicLabel.empty() ? it.label : it.dynamicLabel.c_str(),
                Ui::rect(row.left + 30, row.top, Ui::width(row) - 30 - (it.shortcut ? 100 : 30) - (it.submenu.empty() ? 0 : 20), 32), 13.0f, fg, it.bold);
        if (it.shortcut)
            ui.text(it.shortcut, Ui::rect(row.right - 106, row.top, 96, 32), 11.5f, it.disabled ? m_theme.textTertiary : m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_TRAILING);
        if (!it.submenu.empty())
            ui.icon("chevron-right", Ui::rect(row.right - 26, row.top, 20, 32), m_theme.textSecondary, 14.0f);
        if (it.disabled)
            continue;
        const bool pressedHere = m_input.pressed && ui.inside(row);
        if (pressedHere)
            m_input.pressed = false;                     // consumed; never an "outside" press
        if (!it.submenu.empty()) {
            if (hl)
                openSub = static_cast<int>(i);
            continue;
        }
        if (pressedHere && it.command != CommandId::None) {
            const CommandId cmd = it.command;
            closePopup();
            executeMenuCommand(cmd);
            return;                                       // the whole chain is gone
        }
    }
    if (openSub >= 0) {
        if (!popup.child || popup.childRow != openSub) {
            popup.child = std::make_unique<Popup>();
            popup.child->items = popup.items[static_cast<size_t>(openSub)].submenu;
            popup.child->menuIndex = popup.menuIndex;
            popup.childRow = openSub;
        }
        Popup& child = *popup.child;
        float w = 0.0f, h = 0.0f;
        popupSize(child.items, m_graphics, 200.0f, w, h);
        // Beside the row; the 2 px overlap with the parent's edge hides the seam (as before).
        child.rect = placeSubmenu(rows[static_cast<size_t>(openSub)], w, h, m_width, m_height);
        drawPopup(child, openRects, false);   // may run a command and close everything: `popup` is not touched afterwards
    } else {
        popup.child.reset();
        popup.childRow = -1;
    }
}

// ---- command palette -------------------------------------------------------------------------

void Shell::rebuildPaletteEntries()
{
    m_paletteEntries.clear();
    m_paletteCommands.clear();
    m_paletteGroups.clear();
    m_palettePaths.clear();
    // The menus' commands first (pdfcraft: menu_bar.help_entries), then the tool groups.
    for (const Menu& m : m_menus) {
        std::function<void(const std::vector<MenuItem>&, const std::wstring&)> walk =
            [&](const std::vector<MenuItem>& items, const std::wstring& path) {
                for (const MenuItem& it : items) {
                    if (!it.label || it.command == CommandId::None)
                        continue;
                    m_paletteEntries.push_back(it.label ? it.label : L"");
                    m_paletteCommands.push_back(it.command);
                    m_paletteGroups.push_back(path);
                    m_palettePaths.push_back(shortcutFor(it.command) ? std::wstring(shortcutFor(it.command)) : std::wstring());
                }
            };
        walk(m.items, m.title);
    }
    for (size_t i = 0; i < kToolGroupCount; ++i) {
        const ToolGroup& g = kToolGroups[i];
        if (g.availability == Availability::Planned)
            continue;
        m_paletteEntries.push_back(util::fromUtf8(g.label));
        m_paletteCommands.push_back(CommandId::ToolGroup);
        m_paletteGroups.push_back(L"Tool");
        m_palettePaths.push_back(util::fromUtf8(g.id));
    }
}

D2D_RECT_F Shell::paletteCardRect() const noexcept
{
    const float w = std::min(560.0f, m_width - 80.0f);
    return Ui::rect((m_width - w) * 0.5f, std::max(60.0f, m_height * 0.12f), w, 420.0f);
}

void Shell::openPalette(const std::wstring& query)
{
    // Every opener comes here (the command, the title bar's search box, the tools pane's search
    // field), so the palette always opens with its entries built and the query it was given.
    rebuildPaletteEntries();
    m_paletteQuery = query;
    m_paletteHighlighted = 0;
    m_paletteOpen = true;
}

void Shell::drawCommandPalette()
{
    if (!m_paletteOpen)
        return;
    Ui& ui = *m_ui;
    // Backdrop.
    Colour dim = rgb(0x000000, m_theme.dark ? 0.5f : 0.3f);
    ui.fill(Ui::rect(0, 0, m_width, m_height), dim);
    const D2D_RECT_F card = paletteCardRect();
    const float w = Ui::width(card);
    ui.shadow(card, 12.0f);
    ui.fill(card, m_theme.panelBg, 12.0f);
    ui.stroke(card, m_theme.border, 1.0f, 12.0f);
    const D2D_RECT_F field = Ui::rect(card.left + 12, card.top + 12, w - 24, 36);
    if (!m_ui->isFocused("palette"))
        m_ui->focus("palette");
    // The text starts after the search glyph's room, which stays the same once the glyph is gone.
    ui.textField("palette", field, m_paletteQuery, L"Find tools and commands", 32.0f);
    if (m_paletteQuery.empty())
        ui.icon("search", Ui::rect(field.left + 10, field.top, 18, 36), m_theme.textTertiary, 16.0f);

    // Filter: substring match on the label or its group, case-insensitive.
    struct Row { size_t index; };
    std::vector<Row> rows;
    const std::wstring q = util::lower(m_paletteQuery);
    for (size_t i = 0; i < m_paletteEntries.size(); ++i) {
        if (q.empty() || util::containsIgnoreCase(m_paletteEntries[i], q) || util::containsIgnoreCase(m_paletteGroups[i], q))
            rows.push_back({ i });
    }
    const size_t maxRows = 9;
    if (m_paletteHighlighted >= static_cast<int>(rows.size()))
        m_paletteHighlighted = static_cast<int>(rows.size()) - 1;
    if (m_paletteHighlighted < 0)
        m_paletteHighlighted = 0;
    const size_t first = static_cast<size_t>(std::max(0, m_paletteHighlighted - static_cast<int>(maxRows) + 1));
    float y = field.bottom + 8.0f;
    for (size_t k = first; k < rows.size() && k < first + maxRows; ++k) {
        const size_t i = rows[k].index;
        const D2D_RECT_F row = Ui::rect(card.left + 8, y, w - 16, 32);
        const bool hl = static_cast<int>(k) == m_paletteHighlighted || ui.inside(row);
        if (hl)
            ui.fill(row, m_theme.hover, 6.0f);
        ui.text(m_paletteGroups[i].c_str(), Ui::rect(row.left + 8, row.top, 110, 32), 11.0f, m_theme.textTertiary);
        ui.text(m_paletteEntries[i].c_str(), Ui::rect(row.left + 124, row.top, w - 124 - 90, 32), 13.0f, m_theme.text);
        if (!m_palettePaths[i].empty() && m_paletteCommands[i] != CommandId::ToolGroup)
            ui.text(m_palettePaths[i].c_str(), Ui::rect(row.right - 90, row.top, 82, 32), 11.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_TRAILING);
        const std::string id = "pal:" + std::to_string(i);
        if (ui.clicked(id.c_str(), row)) {
            const CommandId cmd = m_paletteCommands[i];
            const std::wstring param = m_palettePaths[i];
            m_paletteOpen = false;
            m_ui->blur();
            executeMenuCommand(cmd, param);
            return;
        }
        y += 32.0f;
    }
    // Keyboard: Up/Down/Enter. The frame's Input has no arrow flags; read async key state edges.
    static int prevUp = 0, prevDown = 0;
    const bool up = (GetAsyncKeyState(VK_UP) & 0x8000) != 0, down = (GetAsyncKeyState(VK_DOWN) & 0x8000) != 0;
    if (up && !prevUp)
        m_paletteHighlighted = std::max(0, m_paletteHighlighted - 1);
    if (down && !prevDown)
        m_paletteHighlighted = std::min(static_cast<int>(rows.size()) - 1, m_paletteHighlighted + 1);
    prevUp = up ? 1 : 0;
    prevDown = down ? 1 : 0;
    if (m_input.enter && m_ui->isFocused("palette") && !rows.empty()) {
        const size_t i = rows[static_cast<size_t>(m_paletteHighlighted)].index;
        const CommandId cmd = m_paletteCommands[i];
        const std::wstring param = m_palettePaths[i];
        m_paletteOpen = false;
        m_ui->blur();
        executeMenuCommand(cmd, param);
    }
    if (m_input.escape && m_ui->isFocused("palette")) {
        m_paletteOpen = false;
        m_ui->blur();
        m_input.escape = false;
    }
    // Clicking the backdrop closes.
    if (m_input.pressed && !ui.inside(card)) {
        m_paletteOpen = false;
        m_ui->blur();
        m_input.pressed = false;
    }
}

// ---- toasts ------------------------------------------------------------------------------------

void Shell::drawToasts()
{
    if (m_toasts.empty())
        return;
    const ULONGLONG now = GetTickCount64();
    Ui& ui = *m_ui;
    float y = m_height - 24.0f;      // CENTER_BOTTOM
    for (auto it = m_toasts.rbegin(); it != m_toasts.rend(); ++it) {
        if (now >= it->until)
            continue;
        const float w = textWidth(m_graphics, it->message.c_str(), 13.0f) + 40.0f;
        const D2D_RECT_F r = Ui::rect((m_width - w) * 0.5f, y - 40.0f, w, 36.0f);
        ui.shadow(r, 10.0f);
        ui.fill(r, m_theme.toastBg, 10.0f);
        ui.text(it->message.c_str(), r, 13.0f, m_theme.toastText, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        y -= 44.0f;
    }
    std::erase_if(m_toasts, [&](const Toast& t) { return now >= t.until; });
}

void Shell::toast(const std::wstring& message)
{
    m_toasts.push_back(Toast{ message, GetTickCount64() + kToastDurationMs });
    invalidate();
}

} // namespace pdfbin
