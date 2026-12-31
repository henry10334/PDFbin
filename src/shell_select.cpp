// PDFbin - the Select tool's text selection: Shell side (see shell_select.h for the port's
// sources). The gesture follows craft-libs `TextSelectTool::{press, drag, release}`; the
// mapping of the text layer to the screen follows pdfcraft's `AppText`.
#include "shell_select.h"
#include "shell.h"
#include "util.h"
#include "webview2.h"
#include <shellapi.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <iterator>
#include <utility>

namespace pdfbin {

using ui::Ui;

namespace {

// craft-libs `click_unit`: the glyphs `clicks` quick clicks select around `glyph` - 2 the word,
// 3 the line, 4 or more the page.
std::optional<text::GlyphRange> clickUnit(const text::PageText& t, int clicks, size_t glyph)
{
    if (clicks == 2)
        return t.wordAt(glyph);
    if (clicks == 3)
        return t.lineAt(glyph);
    if (clicks >= 4 && !t.empty())
        return text::GlyphRange{ 0, t.size() };
    return std::nullopt;
}

TextSelection makeRun(int page, int anchor, int headPage, int head) noexcept
{
    TextSelection s;
    s.page = page;
    s.anchor = anchor;
    s.head = head;
    s.headPage = headPage;
    return s;
}

// A run's ends in reading order, first then last: (page, glyph) pairs compare in reading order
// (craft-libs `reading_order`).
std::pair<std::pair<int, int>, std::pair<int, int>> readingOrder(const TextSelection& s) noexcept
{
    const std::pair<int, int> anchor(s.page, s.anchor), head(s.headPage, s.head);
    return anchor <= head ? std::pair{ anchor, head } : std::pair{ head, anchor };
}

// The glyphs of `rows` as the selection's rectangles and copy when the rows, not reading order,
// give the run (craft-libs `rows_on` over pdfcraft `AppText::rows_between`): only a run on one
// page whose drag ended past the end of its row has them. `endX` is in the text layer's view
// space already (the page unturned), so no turn is undone here.
std::optional<std::vector<size_t>> rowsOn(const text::PageText& layer, const TextSelection& s, int page)
{
    if (s.column || !s.hasEndX || s.page != page || s.headPage != page)
        return std::nullopt;
    return layer.visualBetween(static_cast<size_t>(s.anchor), static_cast<size_t>(s.head), s.endX);
}

} // namespace

// ---- PageMap: the text layer's view space and the page as shown ---------------------------------

void screenToView(const PageMap& m, float sx, float sy, float& vx, float& vy) noexcept
{
    // Screen DIPs -> shown points, then shown -> view (pdfcraft `AppText::to_view`; (w, h) is the
    // view size, so for a quarter turn the shown page is h points wide).
    const float px = (sx - m.screen.left) / m.scale;
    const float py = (sy - m.screen.top) / m.scale;
    const float w = m.viewW, h = m.viewH;
    switch (m.rotation) {
    case 90:
        vx = py;
        vy = h - px;
        break;
    case 180:
        vx = w - px;
        vy = h - py;
        break;
    case 270:
        vx = w - py;
        vy = px;
        break;
    default:
        vx = px;
        vy = py;
        break;
    }
}

void viewToScreen(const PageMap& m, float vx, float vy, float& sx, float& sy) noexcept
{
    // View -> shown points (pdfcraft `AppText::to_shown`: 90 turns the top-left to the top-right,
    // i.e. clockwise, as the page bitmap is drawn), then -> screen DIPs.
    const float w = m.viewW, h = m.viewH;
    float px, py;
    switch (m.rotation) {
    case 90:
        px = h - vy;
        py = vx;
        break;
    case 180:
        px = w - vx;
        py = h - vy;
        break;
    case 270:
        px = vy;
        py = w - vx;
        break;
    default:
        px = vx;
        py = vy;
        break;
    }
    sx = m.screen.left + px * m.scale;
    sy = m.screen.top + py * m.scale;
}

D2D_RECT_F viewRectToScreen(const PageMap& m, float x0, float y0, float x1, float y1) noexcept
{
    float sx0 = 0, sy0 = 0, sx1 = 0, sy1 = 0;
    viewToScreen(m, x0, y0, sx0, sy0);
    viewToScreen(m, x1, y1, sx1, sy1);
    return Ui::rect(std::min(sx0, sx1), std::min(sy0, sy1), std::fabs(sx1 - sx0), std::fabs(sy1 - sy0));
}

// ---- Shell: the gesture ------------------------------------------------------------------------------

void Shell::clearSelection(DocumentTab& tab) noexcept
{
    tab.selection.reset();
    tab.selectAll = false;
    tab.gesture = TextSelectGesture{};
}

void Shell::noteClick()
{
    // Presses in quick succession at one spot count up (egui: 300 ms, 6 points): the second
    // press selects the word, the third the line, the fourth the page.
    const ULONGLONG now = GetTickCount64();
    const bool quick = m_clickCount > 0 && (now - m_lastClickTick) <= 300 &&
                       std::fabs(m_input.x - m_lastClickX) <= 6.0f && std::fabs(m_input.y - m_lastClickY) <= 6.0f;
    m_clickCount = quick ? m_clickCount + 1 : 1;
    m_lastClickTick = now;
    m_lastClickX = m_input.x;
    m_lastClickY = m_input.y;
}

DocumentTab* Shell::splitTab()
{
    if (!m_splitView || !m_splitDoc) return nullptr;
    for (DocumentTab& t : m_tabs)
        if (t.document.get() == m_splitDoc) return &t;
    return nullptr;
}

void Shell::ensureSplitTab()
{
    if (!m_splitView) return;
    DocumentTab* main = activeTab();
    if (!main) {
        m_splitView = false;
        m_splitDoc = nullptr;
        return;
    }
    if (DocumentTab* other = splitTab())
        if (other != main) return;
    // The next document tab after the main one, cyclically: while split lasts,
    // the second pane stays filled whenever another document is open.
    for (size_t k = 1; k <= m_tabs.size(); ++k) {
        DocumentTab& cand = m_tabs[(static_cast<size_t>(m_active) + k) % m_tabs.size()];
        if (&cand != main && cand.document && cand.document->isOpen()) {
            m_splitDoc = cand.document.get();
            return;
        }
    }
    m_splitView = false;              // nothing second to show
    m_splitDoc = nullptr;
}

void Shell::ensureTransitions(DocumentTab& tab)
{
    if (tab.transitionsDoc == tab.document.get()) return;
    tab.transitionsDoc = tab.document.get();
    tab.transitions.clear();
    if (tab.document) {
        try {
            tab.transitions = tab.document->transitions();
        } catch (...) {
            tab.transitions.clear();
        }
    }
}

void Shell::presenterStep()
{
    if (!m_fullScreen || !m_settings.pageTransitions || m_splitView) return;
    DocumentTab* tab = activeTab();
    if (!tab || !tab->document || !tab->document->isOpen()) return;
    const ULONGLONG now = GetTickCount64();
    // A click's deferred turn (300 ms, the double-click time), fired by the timer.
    if (m_presentPendingAtMs) {
        if (now < m_presentPendingAtMs) return;
        const bool forward = m_presentPendingForward;
        m_presentPendingAtMs = 0;
        if (m_presentPage >= 0) {
            const int target = m_presentPage + (forward ? 1 : -1);
            if (target >= 0 && target < tab->document->pageCount()) {
                turnRow(*tab, forward, false);
                invalidate();
            }
        }
        return;
    }
    // /Dur auto-advance, counted from the end of the transition (or settling):
    // single page, unrotated, not continuous, like the transitions themselves.
    if (m_presentPage < 0 || m_turnFromPage >= 0) return;
    if (tab->continuous || tab->rotation != 0 || tab->display != layout::Display::Single) return;
    ensureTransitions(*tab);
    for (const auto& e : tab->transitions) {
        if (e.page == m_presentPage && e.hasDisplay && e.display > 0.0f) {
            if (m_presentPage + 1 < tab->document->pageCount()
                && now - m_presentAdvancedAtMs >= static_cast<ULONGLONG>(e.display * 1000.0f)) {
                turnRow(*tab, true, false);
                invalidate();
            }
            break;
        }
    }
}

bool Shell::presenterTurnInfo(PageTransitionInfo& info, float& progress)
{
    progress = -1.0f;
    if (!m_fullScreen || !m_settings.pageTransitions || m_splitView) return false;
    DocumentTab* tab = activeTab();
    if (!tab || !tab->document || !tab->document->isOpen()) return false;
    ensureTransitions(*tab);
    const int shown = tab->page;
    const ULONGLONG now = GetTickCount64();
    if (m_presentPage < 0) {
        m_presentPage = shown;
        m_presentShownAtMs = now;
        m_presentAdvancedAtMs = now;
        return false;
    }
    if (shown == m_presentPage) {
        if (m_turnFromPage < 0) return false;
        const ULONGLONG total = static_cast<ULONGLONG>(m_turnDuration * 1000.0f);
        const ULONGLONG elapsed = now - m_turnStartMs;
        if (total == 0 || elapsed >= total) {
            m_turnFromPage = -1;
            m_turnFrame = {};
            m_turnBitmap.Reset();
            m_turnBitmapPage = -1;
            m_presentAdvancedAtMs = m_turnStartMs + total;   // /Dur counts from here
            return false;
        }
        progress = static_cast<float>(elapsed) / static_cast<float>(total);
        info = m_turnInfo;
        invalidate();   // keep the turn animating frame to frame
        return true;
    }
    // The shown page changed (by any turn source): settle on it, and start a
    // turn when its /Trans names one - single page, unrotated, not continuous
    // (pdfcraft's gate). Rasters past the 4096px tile threshold hard-cut.
    const int prev = m_presentPage;
    m_presentPage = shown;
    m_presentShownAtMs = now;
    m_presentAdvancedAtMs = now;
    m_presentPendingAtMs = 0;
    m_turnFromPage = -1;
    m_turnFrame = {};
    m_turnBitmap.Reset();
    m_turnBitmapPage = -1;
    if (tab->continuous || tab->rotation != 0 || tab->display != layout::Display::Single) return false;
    const PageTransitionInfo* entry = nullptr;
    for (const auto& e : tab->transitions)
        if (e.page == shown) { entry = &e; break; }
    if (!entry || entry->style.empty()) return false;
    const float dur = std::min(entry->duration, 10.0f);   // pdfcraft bounds: MAX_TRANSITION
    if (!(dur > 0.0f)) return false;
    const float ppp = tab->zoom * 96.0f / 72.0f * m_scale * (static_cast<float>(m_settings.renderScale) / 100.0f);
    const geom::PageRect inB = tab->document->pageBounds(shown);
    const geom::PageRect outB = tab->document->pageBounds(prev);
    const double rasterMax = std::max(std::max(inB.width() * ppp, inB.height() * ppp),
                                      std::max(outB.width() * ppp, outB.height() * ppp));
    if (rasterMax > 4096.0) return false;
    try {
        m_turnFrame = tab->document->renderPage(prev, ppp);
    } catch (...) {
        m_turnFrame = {};
    }
    if (m_turnFrame.empty()) return false;
    m_turnFromPage = prev;
    m_turnInfo = *entry;
    m_turnDuration = dur;
    m_turnStartMs = now;
    progress = 0.0f;
    info = m_turnInfo;
    invalidate();
    return true;
}

void Shell::selectPress(DocumentTab& tab, int page, const PageMap& map, bool column, bool shift, int clicks)
{
    clearAnnotSelection();   // a text-selection press deselects any annotation
    // craft-libs `TextSelectTool::press`. Off every page, or a page without text: nothing selected.
    if (page < 0) {
        clearSelection(tab);
        return;
    }
    const std::shared_ptr<const text::PageText> layer = tab.document->textLayer(page);
    if (!layer || layer->empty()) {
        clearSelection(tab);
        return;
    }
    float vx = 0, vy = 0;
    screenToView(map, m_input.x, m_input.y, vx, vy);
    const std::optional<TextSelection> before = tab.selection;
    const int count = std::max(clicks, 1);
    tab.selectAll = false;

    TextSelectGesture gesture;
    gesture.before = before;
    gesture.clicks = count;
    if (column) {
        // The column is drawn from the pressed corner.
        TextSelection s;
        s.page = page;
        s.column = true;
        s.fromX = s.toX = vx;
        s.fromY = s.toY = vy;
        gesture.active = true;
        gesture.page = page;
        tab.gesture = gesture;
        tab.selection = s;
        return;
    }
    const std::optional<size_t> glyph = layer->glyphAt(vx, vy);
    if (!glyph) {
        clearSelection(tab);
        return;
    }
    const int g = static_cast<int>(*glyph);
    TextSelection start = makeRun(page, g, page, g);        // the run from the pressed glyph to itself
    TextSelection selection = start;
    if (count >= 2) {
        // Two, three, four clicks: the word, the line, the page around the pressed glyph.
        const std::optional<text::GlyphRange> unit = clickUnit(*layer, count, *glyph);
        if (!unit || unit->empty()) {
            clearSelection(tab);
            return;
        }
        selection = makeRun(page, static_cast<int>(unit->first), page, static_cast<int>(unit->end) - 1);
    } else if (shift && before && !before->column) {
        // Shift-click extends the previous run from its anchor onto this page.
        start = makeRun(before->page, before->anchor, page, g);
        selection = start;
    }
    gesture.active = true;
    gesture.page = start.page;
    gesture.origin = start.anchor;
    tab.gesture = gesture;
    tab.selection = selection;
}

std::optional<TextSelection> Shell::unitRun(const DocumentTab& tab, const TextSelectGesture& g, int headPage, int hit, std::optional<float> endX) const
{
    // craft-libs `unit_run`: the run a 2-, 3- or 4-click drag selects from the unit pressed to
    // the unit reached, whole units both ways in (page, glyph) order; the page unit stays on its page.
    if (g.clicks < 2)
        return std::nullopt;
    const int page = g.page;
    const std::shared_ptr<const text::PageText> startText = tab.document->textLayer(page);
    if (!startText)
        return std::nullopt;
    const text::PageText& text = *startText;
    const std::optional<text::GlyphRange> unit = clickUnit(text, g.clicks, static_cast<size_t>(g.origin));
    if (!unit || unit->empty())
        return std::nullopt;
    if (g.clicks >= 4)
        return makeRun(page, static_cast<int>(unit->first), page, static_cast<int>(unit->end) - 1);
    text::GlyphRange reached{ static_cast<size_t>(hit), static_cast<size_t>(hit) + 1 };
    if (const std::shared_ptr<const text::PageText> headText = tab.document->textLayer(headPage)) {
        if (const std::optional<text::GlyphRange> r = clickUnit(*headText, g.clicks, static_cast<size_t>(hit)); r && !r->empty())
            reached = *r;
    }
    // Both units on one page and the pointer's place on its row known: when the drag went along
    // the rows (a table read row by row, `rows_between`), the run is from the left unit's start to
    // the right one's end - or back - by where the pointer ended, and the rows give its text.
    if (headPage == page && endX && std::isfinite(*endX)) {
        // A unit's outer glyphs with their line rectangles, left one first.
        const auto outer = [&](const text::GlyphRange& range) -> std::optional<std::pair<std::pair<size_t, geom::PageRect>, std::pair<size_t, geom::PageRect>>> {
            const size_t first = range.first, last = range.end >= 1 ? range.end - 1 : 0;
            const std::vector<geom::PageRect> a = text.lineRects(first, first + 1);
            const std::vector<geom::PageRect> b = text.lineRects(last, last + 1);
            if (a.empty() || b.empty())
                return std::nullopt;
            const geom::PageRect& ra = a[0];
            const geom::PageRect& rb = b[0];
            if ((ra.x0 + ra.x1) <= (rb.x0 + rb.x1))
                return std::pair{ std::pair{ first, ra }, std::pair{ last, rb } };
            return std::pair{ std::pair{ last, rb }, std::pair{ first, ra } };
        };
        const auto u = outer(*unit);
        const auto r = outer(reached);
        if (u && r) {
            const auto& [left, right] = *u;
            const auto& [toLeft, toRight] = *r;
            const float dy = (toLeft.second.y0 + toLeft.second.y1) - (left.second.y0 + left.second.y1);
            const float later = std::fabs(dy) > std::min(left.second.y1 - left.second.y0, toLeft.second.y1 - toLeft.second.y0)
                                    ? dy > 0.0f
                                    : (toLeft.second.x0 + toLeft.second.x1) >= (left.second.x0 + left.second.x1);
            const size_t anchor = later ? left.first : right.first;
            const size_t head = later ? toRight.first : toLeft.first;
            if (text.visualBetween(anchor, head, endX)) {
                TextSelection span = makeRun(page, static_cast<int>(anchor), headPage, static_cast<int>(head));
                span.hasEndX = true;
                span.endX = *endX;
                return span;
            }
        }
    }
    if (std::pair(headPage, static_cast<int>(reached.first)) < std::pair(page, static_cast<int>(unit->first)))
        return makeRun(page, static_cast<int>(unit->end) - 1, headPage, static_cast<int>(reached.first));     // dragged backward
    if (headPage == page)
        return makeRun(page, static_cast<int>(unit->first), page, std::max(static_cast<int>(reached.end) - 1, static_cast<int>(unit->end) - 1));
    return makeRun(page, static_cast<int>(unit->first), headPage, static_cast<int>(reached.end) - 1);
}

void Shell::selectDrag(DocumentTab& tab, int page, const PageMap& map)
{
    // craft-libs `TextSelectTool::drag`: `page` / `map` are the page the pointer maps on - the
    // gesture's own page for a column, the page under the pointer for a run.
    TextSelectGesture& g = tab.gesture;
    if (!g.active || !tab.selection)
        return;
    g.dragged = true;
    float vx = 0, vy = 0;
    screenToView(map, m_input.x, m_input.y, vx, vy);
    if (tab.selection->column) {
        tab.selection->toX = vx;
        tab.selection->toY = vy;
        return;
    }
    if (tab.selection->page != g.page)
        return;
    // Off every page, or over a page whose text cannot be read: the selection keeps its last value.
    const std::shared_ptr<const text::PageText> layer = tab.document->textLayer(page);
    if (!layer)
        return;
    const std::optional<size_t> hit = layer->glyphAt(vx, vy);
    if (!hit)
        return;
    const int h = static_cast<int>(*hit);
    std::optional<TextSelection> span = unitRun(tab, g, page, h, vx);
    if (!span)
        span = makeRun(tab.selection->page, tab.selection->anchor, page, h);   // `TextSpan::run(anchor, placed.page, hit)`
    tab.selection = *span;
}

void Shell::selectRelease(DocumentTab& tab)
{
    if (!tab.gesture.active)
        return;
    TextSelectGesture& g = tab.gesture;
    // craft-libs `release`: a drag ends where the pointer let go, so the last position counts.
    if (g.dragged) {
        D2D_RECT_F overRect{};
        if (tab.selection && tab.selection->column)
            selectDrag(tab, g.page, pageMapFor(tab, g.page, pageRectOf(tab, g.page)));
        else if (const int over = pageUnder(tab, m_input.x, m_input.y, overRect); over >= 0)
            selectDrag(tab, over, pageMapFor(tab, over, overRect));
    }
    // A Shift-click that did not drag, after a column, clears it (`column_click`).
    if (!g.dragged && g.clicks == 1 && g.before && g.before->column && (GetKeyState(VK_SHIFT) & 0x8000) != 0) {
        tab.selection.reset();
        tab.gesture = TextSelectGesture{};
        return;
    }
    if (tab.selection && tab.selection->column) {
        // A column that selected nothing (a click on empty space with Alt) clears.
        const std::shared_ptr<const text::PageText> layer = tab.document->textLayer(tab.selection->page);
        if (!layer || layer->glyphsIn(tab.selection->fromX, tab.selection->fromY, tab.selection->toX, tab.selection->toY).empty())
            tab.selection.reset();
    } else if (tab.selection && tab.gesture.clicks == 1 && tab.gesture.page == tab.selection->page &&
               tab.selection->headPage == tab.gesture.page && tab.selection->head != tab.gesture.origin) {
        // craft-libs `released_past_row`: a plain drag that moved on its page keeps where on its
        // row the pointer let go, for the rows it went along (`rows_between`).
        D2D_RECT_F rect{};
        const int under = pageUnder(tab, m_input.x, m_input.y, rect);
        if (under == tab.gesture.page) {
            float vx = 0, vy = 0;
            screenToView(pageMapFor(tab, under, rect), m_input.x, m_input.y, vx, vy);
            if (std::isfinite(vx)) {
                tab.selection->hasEndX = true;
                tab.selection->endX = vx;
            }
        }
    }
    // A plain single click (no drag, no Shift, not a column) selects nothing: only a
    // double-click's word, a Shift-click or a drag keeps a selection and raises the mini-menu.
    if (!g.dragged && g.clicks == 1 && tab.selection && !tab.selection->column &&
        (GetKeyState(VK_SHIFT) & 0x8000) == 0)
        tab.selection.reset();
    tab.gesture = TextSelectGesture{};
}

// ---- Shell: painting and text ----------------------------------------------------------------------

void Shell::paintSelection(Ui& ui, const DocumentTab& tab, int page, const PageMap& map)
{
    // craft-libs `paint_marks`: the selection's rectangles on this page, one fill per line piece;
    // the column's rectangle outlined while it is dragged.
    if (!tab.document || !tab.selection)
        return;
    const TextSelection& s = *tab.selection;
    std::vector<geom::PageRect> rects;
    if (s.column) {
        if (page != s.page)
            return;
        const std::shared_ptr<const text::PageText> layer = tab.document->textLayer(page);
        if (!layer)
            return;
        rects = layer->glyphRects(layer->glyphsIn(s.fromX, s.fromY, s.toX, s.toY));
    } else {
        const auto [first, last] = readingOrder(s);
        // The ends may be stale (a document with fewer pages since): every page is clamped to the
        // document, as every glyph index below is clamped to its page.
        const int pageCount = tab.document->pageCount();
        if (page < 0 || page >= pageCount || page < first.first || page > last.first)
            return;
        const std::shared_ptr<const text::PageText> layer = tab.document->textLayer(page);
        if (!layer)
            return;
        // The indices may be stale: every one is clamped to the page.
        const int count = static_cast<int>(layer->size());
        if (const std::optional<std::vector<size_t>> rows = rowsOn(*layer, s, page)) {
            rects = layer->glyphRects(*rows);
            for (const geom::PageRect& r : rects)
                ui.fill(viewRectToScreen(map, r.x0, r.y0, r.x1, r.y1), m_theme.selection, 1.0f);
            return;
        }
        const int from = page == first.first ? std::min(first.second, count) : 0;
        const int to = page == last.first ? std::min(last.second + 1, count) : count;
        if (from >= to)
            return;
        rects = layer->lineRects(static_cast<size_t>(from), static_cast<size_t>(to));
    }
    for (const geom::PageRect& r : rects)
        ui.fill(viewRectToScreen(map, r.x0, r.y0, r.x1, r.y1), m_theme.selection, 1.0f);
    if (tab.gesture.active && s.column && tab.gesture.page == page)
        ui.stroke(viewRectToScreen(map, s.fromX, s.fromY, s.toX, s.toY), m_theme.accent, 1.0f, 1.0f);
}

std::string Shell::selectionText(const DocumentTab& tab, const TextSelection& s) const
{
    // craft-libs `TextSelection::text`: the covered pages' parts joined with newlines. A page
    // whose text cannot be read does not hold the copy back.
    std::string out;
    const auto append = [&out](const std::string& part) {
        if (part.empty())
            return;
        if (!out.empty())
            out += '\n';
        out += part;
    };
    if (s.column) {
        const std::shared_ptr<const text::PageText> layer = tab.document->textLayer(s.page);
        if (layer)
            append(layer->columnText(layer->glyphsIn(s.fromX, s.fromY, s.toX, s.toY)));
        return out;
    }
    const auto [first, last] = readingOrder(s);
    const int pageCount = tab.document->pageCount();
    for (int page = std::max(first.first, 0), end = std::min(last.first, pageCount - 1); page <= end; ++page) {
        const std::shared_ptr<const text::PageText> layer = tab.document->textLayer(page);
        if (!layer)
            continue;
        if (const std::optional<std::vector<size_t>> rows = rowsOn(*layer, s, page)) {
            append(layer->columnText(*rows));       // a table's rows: tab-separated cells, as a column's
            continue;
        }
        const int count = static_cast<int>(layer->size());
        const int from = page == first.first ? std::min(first.second, count) : 0;
        const int to = page == last.first ? std::min(last.second + 1, count) : count;
        if (from >= to)
            continue;
        append(layer->textOf(static_cast<size_t>(from), static_cast<size_t>(to)));
    }
    return out;
}

bool Shell::nudgeSelection(bool forward, bool horizontal)
{
    // craft-libs `TextSelectTool::key` (`ToolKey::Nudge` with Shift): the head moves on its own
    // page and stops at that page's first and last glyph - a line up or down at the same distance
    // from the line's start, a glyph sideways (a word with Alt). The new run has no `endX`.
    DocumentTab* tab = activeTab();
    if (!tab || !tab->document || !tab->selection || tab->selection->column || m_tool != Tool::Select)
        return false;
    const std::shared_ptr<const text::PageText> layer = tab->document->textLayer(tab->selection->headPage);
    if (!layer || layer->empty())
        return false;
    const size_t count = layer->size();
    const size_t head = static_cast<size_t>(std::clamp(tab->selection->head, 0, static_cast<int>(count) - 1));
    const size_t moved = horizontal ? ((GetKeyState(VK_MENU) & 0x8000) ? layer->wordStep(head, forward) : forward ? head + 1 : head - 1)
                                   : layer->lineStep(head, forward);
    tab->selection = makeRun(tab->selection->page, tab->selection->anchor, tab->selection->headPage, static_cast<int>(std::min(moved, count - 1)));
    return true;
}

std::string Shell::documentText(const DocumentTab& tab) const
{
    // pdfcraft `whole_text`: the document's text in page order, one page after another on new lines.
    std::string out;
    const int count = tab.document->pageCount();
    for (int p = 0; p < count; ++p) {
        const std::shared_ptr<const text::PageText> layer = tab.document->textLayer(p);
        if (!layer)
            continue;
        const std::string part = layer->plainText();
        if (part.empty())
            continue;
        if (!out.empty())
            out += '\n';
        out += part;
    }
    return out;
}

void Shell::selectAllText()
{
    // pdfcraft `select_all`: a continuous view of several pages selects the whole document (read
    // when copied, nothing painted); otherwise the current page, every glyph of it.
    DocumentTab* tab = activeTab();
    if (!tab || !tab->document || !tab->document->isOpen() || tab->document->pageCount() == 0)
        return;
    const bool continuous = tab->continuous;
    tab->gesture = TextSelectGesture{};
    if (continuous && tab->document->pageCount() > 1) {
        tab->selection.reset();
        tab->selectAll = true;
        return;
    }
    tab->selectAll = false;
    const std::shared_ptr<const text::PageText> layer = tab->document->textLayer(tab->page);
    if (!layer || layer->empty()) {
        tab->selection.reset();
        return;
    }
    tab->selection = makeRun(tab->page, 0, tab->page, static_cast<int>(layer->size()) - 1);
}

void Shell::copySelection()
{
    // pdfcraft `DocumentCopyJob::of_selection`: the selection's text, or the document's after Select All.
    DocumentTab* tab = activeTab();
    if (!tab)
        return;
    std::string utf8;
    if (tab->selectAll)
        utf8 = documentText(*tab);
    else if (tab->selection)
        utf8 = selectionText(*tab, *tab->selection);
    if (utf8.empty())
        return;
    const std::wstring text = util::fromUtf8(utf8);
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!memory)
        return;
    if (void* p = GlobalLock(memory)) {
        std::memcpy(p, text.c_str(), bytes);
        GlobalUnlock(memory);
    }
    if (OpenClipboard(m_hwnd)) {
        EmptyClipboard();
        SetClipboardData(CF_UNICODETEXT, memory);       // the clipboard owns the memory now
        CloseClipboard();
        toast(util::format(L"Copied %d characters to the clipboard.", static_cast<int>(text.size())));
    } else {
        GlobalFree(memory);
    }
}

// ---- the selection's floating mini-menu --------------------------------------------------------
// A horizontal bar of small colourful icon buttons that appears over a text selection:
// highlight, underline, strikethrough, copy, web/AI search, dictionary, edit text.

void Shell::drawSelectionMenu()
{
    Ui& ui = *m_ui;
    m_selMenuVisible = false;
    DocumentTab* tab = activeTab();
    if (!tab || !tab->document || !tab->selection || tab->gesture.active) {
        m_colorPalette = false;
        return;
    }
    const TextSelection& s = *tab->selection;
    if (selectionText(*tab, s).empty()) {
        m_colorPalette = false;
        return;
    }
    const std::shared_ptr<const text::PageText> layer = tab->document->textLayer(s.page);
    if (!layer || layer->empty()) {
        m_colorPalette = false;
        return;
    }
    geom::PageRect vr;
    if (s.column) {
        vr = geom::PageRect::make(std::min(s.fromX, s.toX), std::min(s.fromY, s.toY),
                                  std::max(s.fromX, s.toX), std::max(s.fromY, s.toY));
    } else {
        const size_t g = std::min(static_cast<size_t>(std::max(0, s.anchor)), layer->size() - 1);
        const std::vector<geom::PageRect> gr = layer->glyphRects({ g });
        if (gr.empty())
            return;
        vr = gr.front();
    }
    const PageMap map = pageMapFor(*tab, s.page, pageRectOf(*tab, s.page));
    const D2D_RECT_F sr = viewRectToScreen(map, vr.x0, vr.y0, vr.x1, vr.y1);
    // 30 pt buttons in a rounded bar, clamped into the page area, above the selection
    // (below it when there is no room above).
    const float bw = 30.0f, pad = 4.0f, h = 38.0f;
    const float w = pad * 2 + bw * 10.0f;
    float x = std::clamp(sr.left + Ui::width(sr) * 0.5f - w * 0.5f, m_pageArea.left + 4.0f, m_pageArea.right - w - 4.0f);
    float y = sr.top - h - 6.0f;
    if (y < m_pageArea.top + 4.0f)
        y = sr.bottom + 6.0f;
    m_selMenu = Ui::rect(x, y, w, h);
    m_selMenuVisible = true;
    ui.shadow(m_selMenu, 8.0f);
    ui.fill(m_selMenu, m_theme.panelBg, 8.0f);
    ui.stroke(m_selMenu, m_theme.border, 1.0f, 8.0f);
    struct Btn { const char* id; const char* icon; uint32_t color; };
    const Btn btns[] = {
        { "selmenu:highlight", "highlighter",       0xE6A700 },
        { "selmenu:underline", "text-underline",    0x2563EB },
        { "selmenu:strike",    "text-strikethrough",0xC42B1C },
        { "selmenu:squiggly",  "spline",             0x0D9488 },
        { "selmenu:redact",    "eraser",            0xC42B1C },
        { "selmenu:copy",      "copy",              0x6B7280 },
        { "selmenu:webai",     "sparkles",          0x7C3AED },
        { "selmenu:dict",      "book-open",         0x16A34A },
        { "selmenu:edit",      "pencil",            0xDB2777 },
        { "selmenu:color",     "palette",           0x8B5CF6 },
    };
    for (size_t i = 0; i < std::size(btns); ++i) {
        const D2D_RECT_F r = Ui::rect(m_selMenu.left + pad + static_cast<float>(i) * bw, m_selMenu.top + (h - bw) * 0.5f, bw, bw);
        if (ui.iconButton(btns[i].id, btns[i].icon, r, ui::rgb(btns[i].color), false, 16.0f, 6.0f)) {
            const std::string id = btns[i].id;
            if (id == "selmenu:highlight")
                markupSelection(Document::AnnotKind::Highlight);
            else if (id == "selmenu:underline")
                markupSelection(Document::AnnotKind::Underline);
            else if (id == "selmenu:strike")
                markupSelection(Document::AnnotKind::StrikeOut);
            else if (id == "selmenu:squiggly")
                markupSelection(Document::AnnotKind::Squiggly);
            else if (id == "selmenu:redact")
                markupSelection(Document::AnnotKind::RedactMark);
            else if (id == "selmenu:copy")
                copySelection();
            else if (id == "selmenu:webai")
                webSearchSelection();
            else if (id == "selmenu:dict")
                toast(L"Dictionary lookup will be connected once the dictionary database is provided.");
            else if (id == "selmenu:edit")
                openEditTextLineDialog();
            else if (id == "selmenu:color")
                m_colorPalette = !m_colorPalette;
        }
    }
    // The colour palette: a row of swatches above the bar; picking one recolours the current
    // selection with the last markup kind (highlight by default).
    if (m_colorPalette) {
        const uint32_t cols[] = { 0xFFD700, 0xF23325, 0x33BF66, 0x4073F5, 0xA659D9, 0xFF8C1A, 0x0DB3A6, 0x1A1A1A };
        const float sw = 26.0f, gap = 6.0f;
        const float pw = pad * 2 + sw * 8.0f + gap * 7.0f;
        float px = std::clamp(m_selMenu.left + Ui::width(m_selMenu) * 0.5f - pw * 0.5f,
                              m_pageArea.left + 4.0f, m_pageArea.right - pw - 4.0f);
        float py = m_selMenu.top - 40.0f;
        if (py < m_pageArea.top + 4.0f)
            py = m_selMenu.bottom + 6.0f;
        const D2D_RECT_F pr = Ui::rect(px, py, pw, 34.0f);
        ui.shadow(pr, 8.0f);
        ui.fill(pr, m_theme.panelBg, 8.0f);
        ui.stroke(pr, m_theme.border, 1.0f, 8.0f);
        for (size_t i = 0; i < std::size(cols); ++i) {
            const D2D_RECT_F swr = Ui::rect(px + pad + static_cast<float>(i) * (sw + gap), py + 4.0f, sw, 26.0f);
            ui.fill(swr, ui::rgb(cols[i]), 4.0f);
            const std::string cid = "selcolor:" + std::to_string(i);
            if (ui.clicked(cid.c_str(), swr)) {
                m_markupColor[0] = ((cols[i] >> 16) & 0xFF) / 255.0f;
                m_markupColor[1] = ((cols[i] >> 8) & 0xFF) / 255.0f;
                m_markupColor[2] = (cols[i] & 0xFF) / 255.0f;
                m_colorPalette = false;
                markupSelection(m_lastMarkupKind);
            }
        }
    }
}

// Highlight / underline / strikethrough over the selection: one markup annotation per page, with
// one quad rect per line piece of the selected glyphs (pdfcraft annot crate's markup kinds).
void Shell::markupSelection(Document::AnnotKind kind)
{
    DocumentTab* tab = activeTab();
    if (!tab || !tab->document || !tab->selection)
        return;
    const TextSelection& s = *tab->selection;
    const char* label = kind == Document::AnnotKind::Highlight ? "Highlight"
                        : kind == Document::AnnotKind::Underline ? "Underline"
                        : kind == Document::AnnotKind::Squiggly ? "Squiggly"
                        : kind == Document::AnnotKind::RedactMark ? "Mark for redaction" : "Strikethrough";
    struct PageQuads { int page; std::vector<std::array<float, 4>> rects; };
    std::vector<PageQuads> perPage;
    const auto [first, last] = readingOrder(s);
    if (s.column) {
        if (const auto layer = tab->document->textLayer(s.page)) {
            PageQuads pq; pq.page = s.page;
            for (const geom::PageRect& r : layer->glyphRects(layer->glyphsIn(s.fromX, s.fromY, s.toX, s.toY)))
                pq.rects.push_back({ r.x0, r.y0, r.x1, r.y1 });
            if (!pq.rects.empty())
                perPage.push_back(std::move(pq));
        }
    } else {
        const int pageCount = tab->document->pageCount();
        for (int p = std::max(0, first.first); p <= std::min(last.first, pageCount - 1); ++p) {
            const auto layer = tab->document->textLayer(p);
            if (!layer)
                continue;
            const int count = static_cast<int>(layer->size());
            const int from = p == first.first ? std::min(first.second, count) : 0;
            const int to = p == last.first ? std::min(last.second + 1, count) : count;
            if (from >= to)
                continue;
            PageQuads pq; pq.page = p;
            for (const geom::PageRect& r : layer->lineRects(static_cast<size_t>(from), static_cast<size_t>(to)))
                pq.rects.push_back({ r.x0, r.y0, r.x1, r.y1 });
            if (!pq.rects.empty())
                perPage.push_back(std::move(pq));
        }
    }
    if (perPage.empty())
        return;
    m_lastMarkupKind = kind;
    const std::array<float, 3> col{ m_markupColor[0], m_markupColor[1], m_markupColor[2] };
    applyPageEdit(*tab, label, Document::Right::Annotate, [&perPage, kind, col](Document& doc) {
        for (const PageQuads& pq : perPage) {
            Document::AnnotSpec spec;
            spec.kind = kind;
            spec.rects = pq.rects;
            spec.color[0] = col[0]; spec.color[1] = col[1]; spec.color[2] = col[2];
            spec.hasColor = true;
            doc.addAnnotation(pq.page, spec);
        }
    });
}

// Web / AI search over the selection: the query is "<selected text>" means, sent to Google's AI
// mode (search?udm=50); a popup shows the query and opens the prepared URL in the browser.
namespace {

// The web/AI search URLs (title-bar toggle picks the side): Google AI mode or classic
// web search, with the selected text URL-encoded as the query.
std::wstring aiSearchUrl(const std::string& text, bool aiMode)
{
    std::string enc;
    static const char kHex[] = "0123456789ABCDEF";
    for (const unsigned char c : text) {
        // Explicit ASCII ranges (build 55): std::isalnum is locale-dependent
        // and must not let UTF-8 bytes through unencoded.
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
            || c == '-' || c == '_' || c == '.' || c == '~')
            enc += static_cast<char>(c);
        else {
            enc += '%';
            enc += kHex[c >> 4];
            enc += kHex[c & 15];
        }
    }
    // Build 65 diagnostic swap: both modes now query DuckDuckGo (the Google
    // search URLs - search?udm=50&q= for AI mode, search?q= for web - never
    // completed a load in the field; see CHANGELOG build 65). The AI/Search
    // toggle is inert until the URLs are separated again after the diagnosis.
    (void)aiMode;
    return util::fromUtf8(std::string("https://start.duckduckgo.com/?q=") + enc);
}

} // namespace

void Shell::webSearchSelection()
{
    DocumentTab* tab = activeTab();
    if (!tab || !tab->document || !tab->selection)
        return;
    std::string t = selectionText(*tab, *tab->selection);
    const auto notSpace = [](unsigned char c) { return !std::isspace(c); };
    t.erase(t.begin(), std::find_if(t.begin(), t.end(), notSpace));
    t.erase(std::find_if(t.rbegin(), t.rend(), notSpace).base(), t.end());
    if (t.empty())
        return;
    m_aiText = t;
    m_aiQuery = util::fromUtf8(t);
    m_aiUrl = aiSearchUrl(t, m_aiMode);
    // Prefer the answer inside PDFbin: an embedded Chromium (WebView2) as a CHILD overlay window
    // floating near the selection (like the mini-menu, but bigger), clamped into the page area,
    // so the rest of the view stays visible and usable.
    // Without a WebView2 runtime, fall back to the query popup that opens the external browser.
    // The AI panel is a 3:4 (portrait) window docked at the RIGHT side of the page area.
    float h = std::min(640.0f, m_height - 120.0f);
    float w = std::min(h * 3.0f / 4.0f, m_width - 80.0f);
    h = w * 4.0f / 3.0f;
    float px = m_pageArea.right - w - 24.0f;
    if (px < m_pageArea.left + 8.0f)
        px = m_pageArea.left + 8.0f;
    const float py = m_pageArea.top + 32.0f;
    // A live overlay is reused: navigate it to the new query instead of tearing it down and
    // creating a second WebView2 environment (same user-data folder) while the first is still
    // starting up - that race left blank views and could crash the app.
    if (m_webViewPopup && IsWindow(m_webViewPopup)) {
        m_webEmbedRect = Ui::rect(px, py, w, h);
        m_aiPopup = false;
        wv::navigate(m_webViewPopup, m_aiUrl);
        m_webOpenedAt = GetTickCount64();   // watchdog restarts per navigation (build 56)
        layoutWebEmbed();
        invalidate();
        return;
    }
    m_webViewPopup = nullptr;   // stale handle (the view died): drop it before recreating
    if (wv::available()) {
        m_webEmbedRect = Ui::rect(px, py, w, h);
        // Child-window coordinates are physical pixels; the shell's rects are logical (scale-divided).
        // The top strip stays with the parent (a real child window would cover a D2D-drawn button),
        // so the overlay's own title bar + close button remain clickable.
        constexpr float kEmbedBar = 30.0f;
        // Build 65 diagnostic ladder (remove after the diagnosis): successive
        // panel opens first load example.com, then google.com/, then the real
        // search URL - so one field run shows whether the stall is WebView2-wide
        // on this machine, Google-specific, or search-endpoint-specific. The
        // webview2 log lines name each target. Only new views consume a step.
        static int s_ladderStep = 0;
        static const wchar_t* kLadder[] = { L"https://example.com/", L"https://www.google.com/" };
        std::wstring navUrl = m_aiUrl;
        if (s_ladderStep < 2)
            navUrl = kLadder[s_ladderStep++];
        if (HWND view = wv::showEmbedded(m_instance, m_hwnd,
                                        static_cast<int>(px * m_scale), static_cast<int>((py + kEmbedBar) * m_scale),
                                        static_cast<int>(w * m_scale), static_cast<int>((h - kEmbedBar) * m_scale), navUrl)) {
            m_webViewPopup = view;
            m_webOpenedAt = GetTickCount64();
            m_aiPopup = false;
            invalidate();
            return;
        }
    }
    m_aiPopup = true;
    invalidate();
}

// Keep the in-app web/AI overlay inside the page area (window resized / moved): its anchor near
// the selection is kept, just clamped so the whole overlay stays visible.
void Shell::layoutWebEmbed()
{
    if (!m_webViewPopup)
        return;
    if (!IsWindow(m_webViewPopup)) {   // the view died (runtime failed to start): drawAiPopup shows the fallback
        m_webViewPopup = nullptr;
        m_aiPopup = true;
        return;
    }
    float w = std::min(Ui::width(m_webEmbedRect), Ui::width(m_pageArea) - 16.0f);
    float h = std::min(Ui::height(m_webEmbedRect), Ui::height(m_pageArea) - 16.0f);
    float px = std::clamp(m_webEmbedRect.left, m_pageArea.left + 8.0f, m_pageArea.right - w - 8.0f);
    float py = std::clamp(m_webEmbedRect.top, m_pageArea.top + 8.0f, m_pageArea.bottom - h - 8.0f);
    m_webEmbedRect = Ui::rect(px, py, w, h);
    constexpr float kEmbedBar = 30.0f;   // the overlay's title strip stays with the parent window
    wv::move(m_webViewPopup, static_cast<int>(px * m_scale), static_cast<int>((py + kEmbedBar) * m_scale),
             static_cast<int>(w * m_scale), static_cast<int>((h - kEmbedBar) * m_scale));   // child: physical pixels
}

void Shell::drawAiPopup()
{
    Ui& ui = *m_ui;
    // If the WebView2 view destroyed itself (environment/controller creation failed), drop the
    // stale handle and fall through to the "open in browser" panel below instead of drawing
    // the overlay title bar over a dead window.
    if (m_webViewPopup && !IsWindow(m_webViewPopup)) {
        m_webViewPopup = nullptr;
        m_aiPopup = true;
    }
    // The AI/Search toggle on the overlay's title bar: left = search?udm=50&q=...,
    // right = google.com/search?q=... Flipping rebuilds the URL from the same selected
    // text and navigates the embedded view (or retargets the fallback's Open button).
    auto drawModeToggle = [&](const D2D_RECT_F& pill) {
        const float half = Ui::width(pill) * 0.5f;
        const D2D_RECT_F aiHalf = Ui::rect(pill.left, pill.top, half, Ui::height(pill));
        const D2D_RECT_F webHalf = Ui::rect(pill.left + half, pill.top, half, Ui::height(pill));
        ui.fill(pill, m_theme.panelBg, 11.0f);
        ui.stroke(pill, m_theme.border, 1.0f, 11.0f);
        ui.fill(m_aiMode ? aiHalf : webHalf, m_theme.accent, 11.0f);
        ui.text(L"AI", aiHalf, 12.0f, m_aiMode ? ui::rgb(0xFFFFFF) : m_theme.textSecondary, true, DWRITE_TEXT_ALIGNMENT_CENTER);
        ui.text(L"Search", webHalf, 12.0f, !m_aiMode ? ui::rgb(0xFFFFFF) : m_theme.textSecondary, true, DWRITE_TEXT_ALIGNMENT_CENTER);
        bool flip = false;
        if (ui.clicked("aimode:ai", aiHalf) && !m_aiMode) {
            m_aiMode = true;
            flip = true;
        }
        if (ui.clicked("aimode:web", webHalf) && m_aiMode) {
            m_aiMode = false;
            flip = true;
        }
        if (flip) {
            m_aiUrl = aiSearchUrl(m_aiText, m_aiMode);
            if (m_webViewPopup && IsWindow(m_webViewPopup)) {
                wv::navigate(m_webViewPopup, m_aiUrl);
                layoutWebEmbed();
            }
            invalidate();
        }
    };
    // The in-app web/AI overlay (a child WebView2 window docked at the page area's right edge):
    // its top strip belongs to the parent, so draw the title and a close button there.
    // Startup watchdog (build 52, 45 s from build 55 for slow first starts):
    // a view that never becomes ready drops to the browser panel instead
    // of sitting blank white forever. closeDeferred is paint-safe by design.
    // BUILD 65 DIAGNOSTIC: 45 s -> 75 s so it stays behind the 60 s navigation
    // timeout (kNavTimeoutMs in webview2.cpp); restore both after the diagnosis.
    if (m_webViewPopup && !wv::ready(m_webViewPopup) && m_webOpenedAt != 0
        && GetTickCount64() - m_webOpenedAt > 75000) {
        wv::closeDeferred(m_webViewPopup);
        m_webViewPopup = nullptr;
        m_aiPopup = true;
    }
    if (m_webViewPopup) {
        const D2D_RECT_F bar = Ui::rect(m_webEmbedRect.left, m_webEmbedRect.top,
                                        Ui::width(m_webEmbedRect), 30.0f);
        ui.fill(bar, m_theme.panelBg, 4.0f);
        ui.stroke(bar, m_theme.border, 1.0f, 4.0f);
        const D2D_RECT_F toggle = Ui::rect(bar.right - 28 - 158, bar.top + 4, 150, 22);
        ui.text(wv::ready(m_webViewPopup) ? L"Web / AI search" : L"Web / AI search \u2014 loading\u2026",
                Ui::rect(bar.left + 10, bar.top + 5, toggle.left - bar.left - 18, 20),
                12.0f, m_theme.textSecondary);
        drawModeToggle(toggle);
        const D2D_RECT_F cb = Ui::rect(bar.right - 28, bar.top + 3, 24, 24);
        if (ui.iconButton("webembed:close", "x", cb, m_theme.textSecondary, false, 14.0f, 4.0f)) {
            // Deferred: this runs inside WM_PAINT rendering, where destroying the child
            // window (and closing its Chromium controller) synchronously is unsafe.
            wv::closeDeferred(m_webViewPopup);
            m_webViewPopup = nullptr;
            m_aiPopup = false;
        }
        return;
    }
    if (!m_aiPopup)
        return;
    // Same right-side 3:4 panel as the embedded overlay, drawn by the shell when no WebView2
    // runtime is installed. No full-screen dim: the rest of the view stays visible and usable.
    float h = std::min(640.0f, m_height - 120.0f);
    float w = std::min(h * 3.0f / 4.0f, m_width - 80.0f);
    h = w * 4.0f / 3.0f;
    float px = m_pageArea.right - w - 24.0f;
    if (px < m_pageArea.left + 8.0f)
        px = m_pageArea.left + 8.0f;
    m_aiPopupRect = Ui::rect(px, m_pageArea.top + 32.0f, w, h);
    const D2D_RECT_F& r = m_aiPopupRect;
    ui.shadow(r, 12.0f);
    ui.fill(r, m_theme.panelBg, 12.0f);
    ui.stroke(r, m_theme.border, 1.0f, 12.0f);
    ui.text(L"Search the web / AI", Ui::rect(r.left + 24, r.top + 18, Ui::width(r) - 48, 26), 16.0f, m_theme.text, true);
    drawModeToggle(Ui::rect(r.left + 24, r.top + 50, 170, 26));
    ui.text(m_aiQuery.c_str(), Ui::rect(r.left + 24, r.top + 86, Ui::width(r) - 48, 54), 13.0f, m_theme.textSecondary, false,
            DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);
    // The %%APPDATA%% below is escaped on purpose (build 64): this text goes through
    // util::format, so a bare %A / %\ would be parsed as printf specifiers and abort
    // in the CRT's _s validation - the build-63 field crash.
    ui.text(util::format(L"The answer opens in %s. PDFbin normally shows it right here through the Microsoft Edge WebView2 runtime; if the in-app view stayed blank, that page could not load in the app (missing runtime, or your network blocked it) \u2014 the button below opens it in your browser instead. Diagnostics are written to %%APPDATA%%\\PDFbin\\logs\\pdfbin.log (crash reports go to the crashinfo folder) - please send those files if this keeps happening.",
                         L"DuckDuckGo (build 65 diagnostic URL)").c_str(),
            Ui::rect(r.left + 24, r.top + 146, Ui::width(r) - 48, 90), 12.0f, m_theme.textTertiary, false,
            DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);
    const D2D_RECT_F open = Ui::rect(r.left + 24, r.bottom - 60, Ui::width(r) - 48 - 88, 36);
    ui.fill(open, m_theme.accent, 6.0f);
    ui.text(L"Open in DuckDuckGo", open, 13.0f, ui::rgb(0xFFFFFF), true, DWRITE_TEXT_ALIGNMENT_CENTER);
    if (ui.clicked("aipopup:open", open)) {
        ShellExecuteW(m_hwnd, L"open", m_aiUrl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        m_aiPopup = false;
    }
    const D2D_RECT_F close = Ui::rect(r.right - 24 - 80, r.bottom - 60, 80, 36);
    if (ui.textButton("aipopup:close", L"Close", close, 13.0f, false))
        m_aiPopup = false;
}

// Edit text on the line(s) the selection covers: one line re-typesets in its own font and size
// (Document::replaceTextLine); several (a paragraph) are redacted and re-set wrapped into their
// union box (pdfcraft `rewrite_block` over `replace_block`). The dialog is pre-filled with the
// selected text.
void Shell::openEditTextLineDialog()
{
    DocumentTab* tab = activeTab();
    if (!tab || !tab->document || !tab->selection)
        return;
    const TextSelection& s = *tab->selection;
    if (s.column)
        return;   // column selections are not edited as text
    const auto layer = tab->document->textLayer(s.page);
    if (!layer || layer->empty())
        return;
    const int count = static_cast<int>(layer->size());
    const auto [first, last] = readingOrder(s);
    const int from = std::min(first.second, count);
    const int to = last.first == s.page ? std::min(last.second + 1, count) : count;
    if (from >= to)
        return;
    // The selected glyphs' line rectangles on this page = the covered lines' union box.
    const std::vector<geom::PageRect> rects = layer->lineRects(static_cast<size_t>(from), static_cast<size_t>(to));
    if (rects.empty())
        return;
    geom::PageRect u = rects.front();
    for (const geom::PageRect& r : rects) {
        u.x0 = std::min(u.x0, r.x0); u.y0 = std::min(u.y0, r.y0);
        u.x1 = std::max(u.x1, r.x1); u.y1 = std::max(u.y1, r.y1);
    }
    const std::vector<TextLine> lines = tab->document->textLines(s.page);
    std::vector<int> hit;
    std::string prefill;
    for (size_t i = 0; i < lines.size(); ++i) {
        const TextLine& ln = lines[i];
        if (u.y0 < ln.y1 && u.y1 > ln.y0 && u.x0 < ln.x1 && u.x1 > ln.x0) {
            hit.push_back(static_cast<int>(i));
            if (!prefill.empty())
                prefill += ' ';
            prefill += ln.text;
        }
    }
    if (hit.empty())
        return;
    m_editLinePage = s.page;
    m_editLines = std::move(hit);
    m_editRect = { u.x0, u.y0, u.x1, u.y1 };
    openDialog(DialogKind::EditTextLine);              // clears field1 …
    m_dialog.field1 = util::fromUtf8(prefill);         // … so pre-fill after opening
}

// Add text at a clicked point (the Edit-text tool): the dialog takes the string and size.
void Shell::openAddTextDialog(int page, float vx, float vy)
{
    m_addTextPage = page;
    m_addTextX = vx;
    m_addTextY = vy;
    openDialog(DialogKind::AddText);                   // clears the fields …
    m_dialog.field2 = L"12";                           // … so pre-fill the size after opening
}

// The Edit-text tool's image picking: the topmost image whose displayed rect contains the point.
// Returns true when one was selected (a drag may follow); clears the selection otherwise.

// ---- annotation move/resize (Select/Hand tools) -------------------------------------------
// A press on an annotation selects it; dragging its body moves it, dragging a handle
// resizes it. The engine maps the stored geometry (pdfcraft move_annotation / set_rect);
// here we only track the rectangle and commit on release as one undo step.

void Shell::clearAnnotSelection()
{
    m_selAnnot = Document::AnnotRef{};
    m_selAnnotTab = -1;
    m_annotDrag = false;
    m_overAnnotHandle = -1;
}

bool Shell::annotSelectionValid(const DocumentTab& tab) const
{
    return m_selAnnotTab >= 0 && m_selAnnotTab < static_cast<int>(m_tabs.size()) &&
           &m_tabs[m_selAnnotTab] == &tab && m_selAnnot.page >= 0 && tab.document != nullptr;
}

void Shell::ensureAnnotCache(DocumentTab& tab, int page)
{
    if (!tab.document || tab.annotsPage == page)
        return;
    tab.annotsPage = page;
    tab.annots.clear();
    try {
        for (const auto& d : tab.document->annotationDetails())
            if (d.ref.page == page)
                tab.annots.push_back(d);
    } catch (const std::exception&) {
        tab.annots.clear();
    }
}

// What is under the pointer: the selected annotation's handles first, then its body, then
// (Select tool only) any other annotation, topmost first. Locked and hidden annotations
// cannot be grabbed.
bool Shell::annotHitTest(const DocumentTab& tab, int page, const PageMap& map, float sx, float sy,
                         Document::AnnotRef& ref, int& handle) const
{
    handle = 0;
    if (annotSelectionValid(tab) && m_selAnnot.page == page) {
        const D2D_RECT_F r = viewRectToScreen(map, m_selAnnotX0, m_selAnnotY0, m_selAnnotX1, m_selAnnotY1);
        const float hs = 6.0f;
        const float cx[9] = { 0, r.left, (r.left + r.right) * 0.5f, r.right, r.right, r.right,
                              (r.left + r.right) * 0.5f, r.left, r.left };
        const float cy[9] = { 0, r.top, r.top, r.top, (r.top + r.bottom) * 0.5f, r.bottom, r.bottom,
                              r.bottom, (r.top + r.bottom) * 0.5f };
        for (int h = 1; h <= 8; ++h) {
            if (std::fabs(sx - cx[h]) <= hs && std::fabs(sy - cy[h]) <= hs) {
                ref = m_selAnnot;
                handle = h;
                return true;
            }
        }
        if (sx >= r.left && sx <= r.right && sy >= r.top && sy <= r.bottom) {
            ref = m_selAnnot;
            return true;
        }
        if (m_tool != Tool::Select)
            return false;   // Hand tool: only the selected annotation is grabbable
    }
    if (m_tool != Tool::Select)
        return false;
    for (size_t i = tab.annots.size(); i-- > 0;) {
        const Document::AnnotDetail& d = tab.annots[i];
        if (d.hidden || d.locked)
            continue;
        const D2D_RECT_F r = viewRectToScreen(map, d.x0, d.y0, d.x1, d.y1);
        if (sx >= r.left && sx <= r.right && sy >= r.top && sy <= r.bottom) {
            ref = d.ref;
            return true;
        }
    }
    return false;
}

void Shell::annotPress(DocumentTab& tab, int page, const D2D_RECT_F& pageRect, float sx, float sy)
{
    ensureAnnotCache(tab, page);
    const PageMap map = pageMapFor(tab, page, pageRect);
    Document::AnnotRef ref;
    int handle = 0;
    if (!annotHitTest(tab, page, map, sx, sy, ref, handle))
        return;
    const Document::AnnotDetail* found = nullptr;
    for (const auto& d : tab.annots) {
        if (d.ref.page == ref.page && d.ref.index == ref.index) {
            found = &d;
            break;
        }
    }
    if (!found)
        return;
    clearSelection(tab);
    m_selAnnot = ref;
    m_selAnnotTab = m_active;
    m_selAnnotX0 = found->x0; m_selAnnotY0 = found->y0; m_selAnnotX1 = found->x1; m_selAnnotY1 = found->y1;
    m_annotLiveX0 = m_selAnnotX0; m_annotLiveY0 = m_selAnnotY0; m_annotLiveX1 = m_selAnnotX1; m_annotLiveY1 = m_selAnnotY1;
    float vx = 0, vy = 0;
    screenToView(map, sx, sy, vx, vy);
    m_annotPressX = vx; m_annotPressY = vy;
    m_annotHandle = handle;
    m_annotDrag = true;
}

void Shell::annotDragTo(float vx, float vy)
{
    const float dx = vx - m_annotPressX, dy = vy - m_annotPressY;
    float x0 = m_selAnnotX0, y0 = m_selAnnotY0, x1 = m_selAnnotX1, y1 = m_selAnnotY1;
    switch (m_annotHandle) {
    case 0: x0 += dx; x1 += dx; y0 += dy; y1 += dy; break;
    case 1: x0 += dx; y0 += dy; break;
    case 2: y0 += dy; break;
    case 3: x1 += dx; y0 += dy; break;
    case 4: x1 += dx; break;
    case 5: x1 += dx; y1 += dy; break;
    case 6: y1 += dy; break;
    case 7: x0 += dx; y1 += dy; break;
    default: x0 += dx; break;
    }
    if (x0 > x1) std::swap(x0, x1);
    if (y0 > y1) std::swap(y0, y1);
    if (x1 - x0 < 2.0f) x1 = x0 + 2.0f;
    if (y1 - y0 < 2.0f) y1 = y0 + 2.0f;
    m_annotLiveX0 = x0; m_annotLiveY0 = y0; m_annotLiveX1 = x1; m_annotLiveY1 = y1;
}

void Shell::commitAnnotDrag(DocumentTab& tab)
{
    if (!annotSelectionValid(tab))
        return;
    auto nearEq = [](float a, float b) { return std::fabs(a - b) < 0.25f; };
    if (nearEq(m_annotLiveX0, m_selAnnotX0) && nearEq(m_annotLiveY0, m_selAnnotY0) &&
        nearEq(m_annotLiveX1, m_selAnnotX1) && nearEq(m_annotLiveY1, m_selAnnotY1))
        return;   // a click: selection only, nothing moved
    const Document::AnnotRef ref = m_selAnnot;
    const float x0 = m_annotLiveX0, y0 = m_annotLiveY0, x1 = m_annotLiveX1, y1 = m_annotLiveY1;
    m_keepAnnotSel = true;
    const bool ok = applyPageEdit(tab, m_annotHandle == 0 ? "Move annotation" : "Resize annotation",
                                  Document::Right::Annotate,
                                  [ref, x0, y0, x1, y1](Document& doc) { doc.setAnnotationRect(ref, x0, y0, x1, y1); });
    m_keepAnnotSel = false;
    if (ok) {
        m_selAnnotX0 = x0; m_selAnnotY0 = y0; m_selAnnotX1 = x1; m_selAnnotY1 = y1;
        tab.annotsPage = -1;   // reload lazily on the next hover
    }
}

// The selected annotation's outline + resize handles (while dragging, at the live rect).
void Shell::drawSelectedAnnot(Ui& ui, const DocumentTab& tab, int page, const PageMap& map)
{
    if (!annotSelectionValid(tab) || m_selAnnot.page != page)
        return;
    const D2D_RECT_F r = viewRectToScreen(map,
                                          m_annotDrag ? m_annotLiveX0 : m_selAnnotX0,
                                          m_annotDrag ? m_annotLiveY0 : m_selAnnotY0,
                                          m_annotDrag ? m_annotLiveX1 : m_selAnnotX1,
                                          m_annotDrag ? m_annotLiveY1 : m_selAnnotY1);
    ui.stroke(r, m_theme.accent, 1.5f, 0.0f);
    const float hs = 4.0f;
    const float cx[8] = { r.left, (r.left + r.right) * 0.5f, r.right, r.right, r.right,
                          (r.left + r.right) * 0.5f, r.left, r.left };
    const float cy[8] = { r.top, r.top, r.top, (r.top + r.bottom) * 0.5f, r.bottom, r.bottom,
                          r.bottom, (r.top + r.bottom) * 0.5f };
    for (int i = 0; i < 8; ++i) {
        const D2D_RECT_F h = Ui::rect(cx[i] - hs, cy[i] - hs, hs * 2, hs * 2);
        ui.fill(h, m_theme.fieldBg, 1.0f);
        ui.stroke(h, m_theme.accent, 1.0f, 1.0f);
    }
}

// The in-progress shape while a draw tool drags (build 51): the rectangle /
// oval / line / arrow / cloud outline, the freehand polyline or the free-text
// box at the drag points, in the current markup colour - what lands on release.
void Shell::drawLiveDrawing(Ui& ui, const DocumentTab& tab, int page, const PageMap& map)
{
    if (!m_drawing || page != m_drawPage)
        return;
    const ui::Colour col{ m_markupColor[0], m_markupColor[1], m_markupColor[2], 1.0f };
    const float x0 = std::min(m_drawSX, m_drawCX), y0 = std::min(m_drawSY, m_drawCY);
    const float x1 = std::max(m_drawSX, m_drawCX), y1 = std::max(m_drawSY, m_drawCY);
    switch (m_tool) {
    case Tool::DrawOval: {
        const D2D_RECT_F r = viewRectToScreen(map, x0, y0, x1, y1);
        const D2D1_ELLIPSE e{ { (r.left + r.right) * 0.5f, (r.top + r.bottom) * 0.5f },
                              std::max(0.5f, (r.right - r.left) * 0.5f), std::max(0.5f, (r.bottom - r.top) * 0.5f) };
        m_graphics.dc()->DrawEllipse(&e, m_graphics.brush(col), 1.5f);
        break;
    }
    case Tool::DrawLine:
    case Tool::DrawArrow: {
        float sx0 = 0, sy0 = 0, sx1 = 0, sy1 = 0;
        viewToScreen(map, m_drawSX, m_drawSY, sx0, sy0);
        viewToScreen(map, m_drawCX, m_drawCY, sx1, sy1);
        ID2D1SolidColorBrush* br = m_graphics.brush(col);
        m_graphics.dc()->DrawLine(D2D1::Point2F(sx0, sy0), D2D1::Point2F(sx1, sy1), br, 1.5f);
        if (m_tool == Tool::DrawArrow) {
            const float dx = sx1 - sx0, dy = sy1 - sy0;
            const float len = std::sqrt(dx * dx + dy * dy);
            if (len > 4.0f) {
                const float ux = dx / len, uy = dy / len, head = 9.0f, spread = 0.5f;
                const float px = -uy * head * spread, py = ux * head * spread;
                const float bx = sx1 - ux * head, by = sy1 - uy * head;
                m_graphics.dc()->DrawLine(D2D1::Point2F(sx1, sy1), D2D1::Point2F(bx + px, by + py), br, 1.5f);
                m_graphics.dc()->DrawLine(D2D1::Point2F(sx1, sy1), D2D1::Point2F(bx - px, by - py), br, 1.5f);
            }
        }
        break;
    }
    case Tool::DrawInk: {
        ID2D1SolidColorBrush* br = m_graphics.brush(col);
        float px = 0, py = 0;
        for (size_t i = 0; i < m_inkPts.size(); ++i) {
            float sx = 0, sy = 0;
            viewToScreen(map, m_inkPts[i][0], m_inkPts[i][1], sx, sy);
            if (i > 0)
                m_graphics.dc()->DrawLine(D2D1::Point2F(px, py), D2D1::Point2F(sx, sy), br, 1.5f);
            px = sx; py = sy;
        }
        break;
    }
    case Tool::Stamp: {
        // The real stamp rect: 120x40 centred on the drag, clamped to the page
        // (mirrors drawToolRelease).
        if (tab.document) {
            const geom::PageRect pb = tab.document->pageBounds(page);
            const float wdt = 120.0f, hgt = 40.0f;
            const float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
            const float maxX = std::max(static_cast<float>(pb.x0), static_cast<float>(pb.x1) - wdt);
            const float maxY = std::max(static_cast<float>(pb.y0), static_cast<float>(pb.y1) - hgt);
            const float sx0 = std::clamp(cx - wdt * 0.5f, static_cast<float>(pb.x0), maxX);
            const float sy0 = std::clamp(cy - hgt * 0.5f, static_cast<float>(pb.y0), maxY);
            ui.stroke(viewRectToScreen(map, sx0, sy0, sx0 + wdt, sy0 + hgt), col, 1.5f, 0.0f);
        }
        break;
    }
    default:   // Square, Cloud, FreeText, Marquee: the drag rectangle
        ui.stroke(viewRectToScreen(map, x0, y0, x1, y1), col, 1.5f, 0.0f);
        break;
    }
}

// Comment properties (build 51): prefill from the annotation itself, then open
// the dialog - the fields were never filled before, so applying after only
// changing the colour used to wipe author and subject. Used by the Comments
// panel and by double-clicking the selected annotation on the canvas.
void Shell::openAnnotProps(const Document::AnnotRef& ref)
{
    m_propAnnot = ref;
    m_apAuthor.clear();
    m_apSubject.clear();
    m_apOpacity = L"1";
    m_apColor.clear();
    m_apHidden = false;
    if (DocumentTab* tab = activeTab(); tab && tab->document) {
        for (const auto& d : tab->document->annotationDetails()) {
            if (d.ref.page != ref.page || d.ref.index != ref.index)
                continue;
            m_apAuthor = util::fromUtf8(d.author);
            m_apSubject = util::fromUtf8(d.subject);
            m_apOpacity = util::format(L"%.2f", static_cast<double>(d.opacity));
            if (d.hasColor) {
                m_apColor = util::format(L"%02X%02X%02X",
                                         static_cast<unsigned>(d.color[0] * 255.0f + 0.5f),
                                         static_cast<unsigned>(d.color[1] * 255.0f + 0.5f),
                                         static_cast<unsigned>(d.color[2] * 255.0f + 0.5f));
            }
            m_apHidden = d.hidden;
            break;
        }
    }
    openDialog(DialogKind::AnnotProps);
}

bool Shell::pickImageAt(DocumentTab& tab, int page, float vx, float vy)
{
    m_selImagePage = -1;
    m_selImageIndex = -1;
    if (!tab.document)
        return false;
    const std::vector<Document::ImagePlacement> imgs = tab.document->imagePlacements(page);
    for (int i = static_cast<int>(imgs.size()) - 1; i >= 0; --i) {   // last drawn = on top
        const Document::ImagePlacement& im = imgs[static_cast<size_t>(i)];
        if (vx >= im.x0 && vx <= im.x1 && vy >= im.y0 && vy <= im.y1) {
            m_selImagePage = page;
            m_selImageIndex = i;
            m_imgOrigRect = { im.x0, im.y0, im.x1, im.y1 };
            return true;
        }
    }
    return false;
}

// A dragged image is dropped: move it by the drag's delta in view points, one undo step.
void Shell::commitImageMove(DocumentTab& tab)
{
    if (m_selImagePage < 0 || !tab.document)
        return;
    const float dx = m_imgCurX - m_imgDragX, dy = m_imgCurY - m_imgDragY;
    if (dx == 0.0f && dy == 0.0f)
        return;
    const int page = m_selImagePage, index = m_selImageIndex;
    const std::array<float, 4> from = m_imgOrigRect;
    const std::array<float, 4> to = { from[0] + dx, from[1] + dy, from[2] + dx, from[3] + dy };
    applyPageEdit(tab, "Move image", Document::Right::Modify, [page, index, to](Document& doc) { doc.moveImage(page, index, to); });
}

void Shell::deleteSelectedImage()
{
    DocumentTab* tab = activeTab();
    if (!tab || m_selImagePage < 0 || !tab->document)
        return;
    const int page = m_selImagePage, index = m_selImageIndex;
    m_selImagePage = -1;
    m_selImageIndex = -1;
    applyPageEdit(*tab, "Delete image", Document::Right::Modify, [page, index](Document& doc) { doc.deleteImage(page, index); });
}

// The selected image's outline (while dragging, at the drag's current position).
void Shell::drawSelectedImage(Ui& ui, const DocumentTab& tab, int page, const PageMap& map)
{
    if (m_selImagePage != page || !tab.document)
        return;
    const std::array<float, 4>& r = m_imgDragging
        ? std::array<float, 4>{ m_imgOrigRect[0] + (m_imgCurX - m_imgDragX), m_imgOrigRect[1] + (m_imgCurY - m_imgDragY),
                                m_imgOrigRect[2] + (m_imgCurX - m_imgDragX), m_imgOrigRect[3] + (m_imgCurY - m_imgDragY) }
        : m_imgOrigRect;
    ui.stroke(viewRectToScreen(map, r[0], r[1], r[2], r[3]), m_theme.accent, 1.5f, 0.0f);
}

} // namespace pdfbin
