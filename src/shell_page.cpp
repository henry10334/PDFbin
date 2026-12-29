// Shell: page area, tool palette, find bar, right panel, view rail. Part 3 of shell.cpp.
#include "shell_internal.h"
#include "transition_fx.h"
#include "ui/catalog.h"
#include "util.h"
#include <algorithm>
#include <cmath>
#include <fstream>

namespace pdfbin {

using namespace ui;

namespace {

constexpr float kPaletteButton = 40.0f;

float textWidth(Graphics& g, const wchar_t* s, float size, bool semibold = false)
{
    return g.measureText(s, g.textFormat(size, semibold, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER));
}

// The drag-to-draw annotation tools (engine Document::addAnnotation).
inline bool isDrawTool(Tool t) noexcept
{
    return t == Tool::DrawRect || t == Tool::DrawOval || t == Tool::DrawLine ||
           t == Tool::DrawArrow || t == Tool::DrawInk || t == Tool::FreeText ||
           t == Tool::Cloud || t == Tool::Stamp || t == Tool::Measure || t == Tool::AddField;
}
// The find searches this many pages a frame (the search goes on over the frames, as pdfcraft's
// does as pages' text arrives), and takes at most this many matches off a page.
constexpr int kFindPagesPerFrame = 8;
constexpr int kFindHitLimit = 512;

// pdfcraft `remember_place` (canvas/navigation.rs): the page left goes on the view's history
// for Previous view / Next view, unless it is already the last one; the forward history ends.
void rememberPlace(DocumentTab& tab, int from)
{
    if (tab.back.empty() || tab.back.back() != from) {
        tab.back.push_back(from);
        if (tab.back.size() > 200)
            tab.back.erase(tab.back.begin());
    }
    tab.forward.clear();
}

// pdfcraft `nearest_page` (pages/ui/view.rs): the page whose shown band lies nearest `p`.
int nearestPage(const layout::PlacedLayout& placed, double x, double y) noexcept
{
    int best = -1;
    double bestDist = 0.0;
    const int count = placed.count();
    for (int p = 0; p < count; ++p) {
        const layout::Rect& r = placed.rects[static_cast<size_t>(p)];
        const auto& band = placed.bands[static_cast<size_t>(p)];
        const double dx = std::max({ r.x0 - x, x - r.x1, 0.0 });
        const double dy = std::max({ r.y0 + band.first - y, y - (r.y0 + band.second), 0.0 });
        const double d = std::hypot(dx, dy);
        if (best < 0 || d < bestDist) {
            best = p;
            bestDist = d;
        }
    }
    return best;
}

double clampBetween(double value, double a, double b) noexcept
{
    const double lo = std::min(a, b), hi = std::max(a, b);
    return std::clamp(value, lo, hi);
}

// The offset that keeps the document point at the centre of the old view at the centre of the new
// one when the layout changed from `old` to `now` (view.rs `centred_offset`): the page under the
// centre, or the one whose band holds the centre's line, or the next one below it, keeps its
// fraction of the centre.
std::optional<std::pair<double, double>> centredOffset(const layout::PlacedLayout& oldLayout, const layout::PlacedLayout& now,
                                                       float offsetX, float offsetY, double oldW, double oldH, double vw, double vh) noexcept
{
    if (oldLayout.empty() || now.empty())
        return std::nullopt;
    const double cx = offsetX + oldW / 2.0, cy = offsetY + oldH / 2.0;
    const auto fraction = [](double at, double from, double len) { return len > 0.0 ? std::clamp((at - from) / len, 0.0, 1.0) : 0.0; };
    const auto band = [&](int p) {
        const layout::Rect& r = oldLayout.rects[static_cast<size_t>(p)];
        const auto& b = oldLayout.bands[static_cast<size_t>(p)];
        return layout::Rect{ r.x0, r.y0 + b.first, r.x1, r.y0 + b.second };
    };
    // The page under the centre, or the one whose band holds the centre's line, or the next one below it.
    int page = layout::pageAt(oldLayout, cx, cy);
    double fy = 0.0, below = 0.0;
    if (page >= 0) {
        const layout::Rect& r = oldLayout.rects[static_cast<size_t>(page)];
        fy = fraction(cy, r.y0, r.height());
    } else {
        page = -1;
        for (int p = 0; p < oldLayout.count(); ++p) {
            const layout::Rect b = band(p);
            if (b.y0 <= cy && b.y1 > cy) {
                page = p;
                fy = fraction(cy, oldLayout.rects[static_cast<size_t>(p)].y0, oldLayout.rects[static_cast<size_t>(p)].height());
                break;
            }
        }
        if (page < 0) {
            for (int p = 0; p < oldLayout.count(); ++p) {
                if (band(p).y0 >= cy) {
                    page = p;
                    below = std::max(oldLayout.rects[static_cast<size_t>(p)].y0 - cy, 0.0);
                    break;
                }
            }
        }
        if (page < 0) {
            page = oldLayout.count() - 1;
            fy = 1.0;
            below = std::max(oldLayout.rects[static_cast<size_t>(page)].y1 - cy, 0.0);
        }
    }
    if (page >= now.count())
        return std::nullopt;
    const layout::Rect& before = oldLayout.rects[static_cast<size_t>(page)];
    const double fx = fraction(cx, before.x0, before.width());
    const layout::Rect& r = now.rects[static_cast<size_t>(page)];
    return std::pair{ r.x0 + fx * r.width() - vw / 2.0, r.y0 + fy * r.height() - below - vh / 2.0 };
}

} // namespace

// ---- page view (pdfcraft: craft-libs pages crate layout.rs + ui/view.rs, ui-egui canvas) ------

layout::PageSpacing Shell::pageSpacing() const noexcept
{
    // PDFbin's spacing, as the builds the user verified: 40 pt clear at each side (the fit
    // width's margins), 24 pt between pages, 40 pt below the last row; nothing above the first
    // (LayoutOptions::flushTop).
    return layout::PageSpacing{ 24.0, 40.0, 40.0 };
}

layout::LayoutOptions Shell::layoutOptions(const DocumentTab& tab) const noexcept
{
    layout::LayoutOptions o;
    o.display = tab.display;
    o.cover = tab.cover;
    o.continuous = tab.continuous;
    o.pageGaps = tab.pageGaps;
    o.flushTop = true;
    return o;
}

float Shell::wheelLine() const noexcept
{
    // pdfcraft canvas/scroll_speed.rs: 100 points a wheel line at Normal speed, Slow half, Fast double.
    static constexpr float factors[3] = { 0.5f, 1.0f, 2.0f };
    return 100.0f * factors[std::clamp(m_settings.scrollSpeed, 0, 2)];
}

float Shell::keyLine() const noexcept
{
    static constexpr float factors[3] = { 0.5f, 1.0f, 2.0f };   // 40 points an arrow key at Normal
    return 40.0f * factors[std::clamp(m_settings.scrollSpeed, 0, 2)];
}

void Shell::ensureSizes(DocumentTab& tab) const
{
    const int count = tab.document->pageCount();
    if (tab.sizesRotation == tab.rotation && static_cast<int>(tab.sizes.size()) == count)
        return;
    tab.sizes.clear();
    tab.sizes.reserve(static_cast<size_t>(std::max(count, 0)));
    const bool quarter = tab.rotation == 90 || tab.rotation == 270;
    for (int p = 0; p < count; ++p) {
        const geom::PageRect b = tab.document->pageBounds(p);
        tab.sizes.push_back(quarter ? layout::Size{ b.height(), b.width() } : layout::Size{ b.width(), b.height() });
    }
    tab.sizesRotation = tab.rotation;
}

void Shell::rebuildLayout(DocumentTab& tab)
{
    const int count = tab.document->pageCount();
    ensureSizes(tab);
    const float areaW = Ui::width(m_pageArea), areaH = Ui::height(m_pageArea);
    const layout::LayoutOptions options = layoutOptions(tab);
    const layout::PageSpacing spacing = pageSpacing();
    // The fit or the zoom gives the scale (view.rs `Geometry::build`): a fit's scale is taken again
    // as the view resizes and is the zoom the rail shows.
    double scale = static_cast<double>(tab.zoom) * layout::SCREEN_POINTS_PER_POINT;
    if (layout::fitScale(tab.sizes, layout::Size{ areaW, areaH }, tab.fit, options, spacing, tab.page, scale))
        tab.zoom = static_cast<float>(scale / layout::SCREEN_POINTS_PER_POINT);
    else
        scale = layout::saneScale(scale);
    // A scale the fit or the app changed keeps the document point at the centre of the view where
    // it was (view.rs `centred_offset`), unless the app moved the view or asked for a go-to in
    // the same breath; a new room (a resized window, a panel opened beside the view) keeps the
    // current page's top where it was instead (`top_kept`).
    const bool scaleSettled = std::fabs(tab.layoutScale - scale) <= std::max(tab.layoutScale, scale) * 1e-9;
    const bool roomChanged = tab.viewW > 0 && (tab.viewW != static_cast<int>(areaW) || tab.viewH != static_cast<int>(areaH));
    const bool appMoved = tab.anchorPage >= 0 || tab.goTo >= 0 || tab.rectPage >= 0;
    layout::PlacedLayout previous;
    if (!scaleSettled && !appMoved && !tab.placed.empty() && tab.viewW > 0) {
        previous = tab.placed;                       // the layout the last frame drew
    }
    tab.placed = layout::placePages(tab.sizes, scale, layout::Size{ areaW, areaH }, options, spacing);
    if (!previous.empty()) {
        if (const std::optional<std::pair<double, double>> c = centredOffset(previous, tab.placed, tab.scrollX, tab.scrollY, tab.viewW, tab.viewH, areaW, areaH)) {
            double x = c->first, y = c->second;
            bool keep = true;
            if (roomChanged) {
                // `top_kept`: the current page's top stays where it was, under the same centre.
                const int current = std::clamp(tab.page, 0, std::min(previous.count(), tab.placed.count()) - 1);
                if (current >= 0) {
                    const layout::Rect& before = previous.rects[static_cast<size_t>(current)];
                    const layout::Rect& after = tab.placed.rects[static_cast<size_t>(current)];
                    y = after.y0 - (before.y0 - tab.scrollY);
                } else {
                    keep = false;
                }
            }
            if (keep) {
                tab.scrollX = static_cast<float>(x);
                tab.scrollY = static_cast<float>(y);
            }
        }
    }
    tab.viewW = static_cast<int>(areaW);
    tab.viewH = static_cast<int>(areaH);
    tab.layoutScale = scale;
    tab.row = options.continuous ? layout::Row{ 0, count } : layout::shownRow(count, tab.page, options);
    tab.range = layout::scrollRange(tab.placed, tab.row, layout::Size{ areaW, areaH }, spacing.margin);
    m_zoomPercent = tab.zoom * 100.0f;
}

// What the frame does before it draws (view.rs: the turn, then `go_to`, then `across`, then the
// clamp): a pending go-to / turn / zoom anchor sets the offset. Returns whether the view was
// placed by a go-to (then the current page is not re-taken from what shows).
bool Shell::applyPending(DocumentTab& tab)
{
    const float areaW = Ui::width(m_pageArea), areaH = Ui::height(m_pageArea);
    const double side = pageSpacing().side;
    if (tab.anchorPage >= 0 && tab.anchorPage < tab.placed.count()) {
        // `zoom_about`: the anchored page point stays under the anchored view point.
        const layout::Rect& after = tab.placed.rects[static_cast<size_t>(tab.anchorPage)];
        const double x = after.x0 + tab.anchorRX * after.width();
        const double y = after.y0 + tab.anchorRY * after.height();
        tab.scrollX = static_cast<float>(x - tab.anchorIX);
        tab.scrollY = static_cast<float>(y - tab.anchorIY);
    }
    tab.anchorPage = -1;
    if (tab.rectPage >= 0 && !tab.placed.empty()) {
        // `GoTo::Rect` (Fit visible): the rectangle's centre comes to the centre of the view.
        const int page = std::min(tab.rectPage, tab.placed.count() - 1);
        const layout::Rect& r = tab.placed.rects[static_cast<size_t>(page)];
        const double s = tab.layoutScale;
        tab.rectPage = -1;
        tab.scrollX = static_cast<float>(r.x0 + (tab.rectX0 + tab.rectX1) * 0.5 * s - areaW * 0.5);
        tab.scrollY = static_cast<float>(r.y0 + (tab.rectY0 + tab.rectY1) * 0.5 * s - areaH * 0.5);
        return true;
    }
    if (tab.goTo < 0 || tab.placed.empty())
        return false;
    const int page = std::min(tab.goTo, tab.placed.count() - 1);
    const bool bottom = tab.goToBottom;
    const bool across = tab.across;
    tab.goTo = -1;
    tab.goToBottom = false;
    tab.across = false;
    const layout::Rect& r = tab.placed.rects[static_cast<size_t>(page)];
    const auto& band = tab.placed.bands[static_cast<size_t>(page)];
    double x = tab.scrollX, y = tab.scrollY;
    if (bottom) {
        // Turned back into a row taller than the view: its end (`want.1 = hi`), from the edge come from.
        y = tab.range.y1;
        if (across) {
            const layout::Rect row = tab.placed.rowRect(tab.row);
            if (row.width() + 2.0 * side > areaW)
                x = row.x1 + side - areaW;
        }
    } else {
        // A page's own top (`go_to_offset`, GoTo::Top): the view's top where what shows of the row
        // above ends (the document's start for the first row), so the gap above the page shows and
        // nothing of the page before it; out of a continuous view, the top of its row with the margin.
        const double start = r.y0 + band.first;
        if (tab.continuous) {
            y = 0.0;
            for (int q = 0; q < page; ++q) {
                const layout::Rect& pr = tab.placed.rects[static_cast<size_t>(q)];
                const double end = pr.y0 + tab.placed.bands[static_cast<size_t>(q)].second;
                if (end <= start)
                    y = std::max(y, end);
            }
        } else {
            y = std::max(0.0, tab.placed.rowBandRect(tab.row).y0 - pageSpacing().margin);
        }
        if (r.width() + 2.0 * side <= areaW)
            x = clampBetween(x, r.x1 - areaW + side, r.x0 - side);
        else if (r.x1 <= x)
            x = r.x1 - areaW + side;
        else if (r.x0 >= x + areaW)
            x = r.x0 - side;
        // Turned by a key at a side edge, a row wider than the view starts at the edge come from,
        // so the next key scrolls across it rather than turning again.
        if (across) {
            const layout::Rect row = tab.placed.rowRect(tab.row);
            if (row.width() + 2.0 * side > areaW)
                x = row.x0 - side;
        }
    }
    tab.scrollX = static_cast<float>(x);
    tab.scrollY = static_cast<float>(y);
    return true;
}

// The anchor of a zoom (pdfcraft `zoom_about`): the page point under the view point (`ix`, `iy`),
// on the page there or the nearest one, keeps its place.
static void setZoomAnchor(DocumentTab& tab, double ix, double iy)
{
    const double atX = tab.scrollX + ix, atY = tab.scrollY + iy;
    int page = tab.placed.empty() ? -1 : layout::pageAt(tab.placed, atX, atY);
    if (page < 0)
        page = nearestPage(tab.placed, atX, atY);
    if (page < 0 || page >= tab.placed.count())
        return;
    const layout::Rect& r = tab.placed.rects[static_cast<size_t>(page)];
    tab.anchorPage = page;
    tab.anchorRX = r.width() > 0.0 ? (atX - r.x0) / r.width() : 0.0;
    tab.anchorRY = r.height() > 0.0 ? (atY - r.y0) / r.height() : 0.0;
    tab.anchorIX = ix;
    tab.anchorIY = iy;
}

void Shell::setZoomPercent(float percent)
{
    DocumentTab* tab = activeTab();
    if (!tab || !tab->document)
        return;
    percent = std::clamp(percent, 8.0f, 6400.0f);
    tab->fit = layout::Fit::None;
    tab->zoom = percent / 100.0f;
    m_zoomPercent = percent;
    setZoomAnchor(*tab, Ui::width(m_pageArea) * 0.5, Ui::height(m_pageArea) * 0.5);
    m_pages.clear(); m_thumbs.clear();
    invalidate();
}

void Shell::zoomStep(bool larger, bool atPointer)
{
    // `PageViewState::zoom_step`: the ladder's next rung within the zoom range; a fit ends; a
    // zoom at a limit stays put. A view command's zoom keeps the centre (view.rs `run_pass`);
    // a wheel's (Shift + Alt + wheel) is anchored at the pointer (`WheelAction::SnapZoom`).
    DocumentTab* tab = activeTab();
    if (!tab || !tab->document)
        return;
    const double next = layout::zoomStep(tab->zoom, larger ? 1 : -1);
    if (std::fabs(next - tab->zoom) <= 1e-9)
        return;
    tab->fit = layout::Fit::None;
    tab->zoom = static_cast<float>(next);
    const bool atThePointer = atPointer && m_ui->inside(m_pageArea);
    const float ix = atThePointer ? (m_input.x - m_pageArea.left) : Ui::width(m_pageArea) * 0.5f;
    const float iy = atThePointer ? (m_input.y - m_pageArea.top) : Ui::height(m_pageArea) * 0.5f;
    setZoomAnchor(*tab, ix, iy);
    m_pages.clear(); m_thumbs.clear();
    invalidate();
}

void Shell::fitVisible()
{
    // pdfcraft `fit_visible` (canvas/zoom_snap.rs): the page is rendered small, its ink - anything
    // not near white - bounded, and the bounds (turned as the view shows the page) centred at a
    // zoom that shows them; a blank page fits its width.
    DocumentTab* tab = activeTab();
    if (!tab || !tab->document || !tab->document->isOpen())
        return;
    const int page = std::clamp(tab->page, 0, std::max(0, tab->document->pageCount() - 1));
    const geom::PageRect bounds = tab->document->pageBounds(page);
    const double size = std::max(bounds.width(), bounds.height());
    const double preview = std::clamp(800.0 / (size > 0.0 ? size : 792.0), 0.1, 4.0);
    std::optional<std::array<float, 4>> ink;
    try {
        ink = tab->document->inkBounds(page, preview);
    } catch (const std::exception&) {
        ink.reset();
    }
    if (!ink) {
        tab->fit = layout::Fit::Width;
        m_pages.clear(); m_thumbs.clear();
        invalidate();
        return;
    }
    // The rendered page is the page as displayed (its /Rotate applied); the view's own quarter
    // turn turns the fractions, and the shown size is swapped for it.
    const int rot = ((tab->rotation % 360) + 360) % 360;
    const float w = std::max(1.0f, bounds.width()), h = std::max(1.0f, bounds.height());
    const float shownW = (rot == 90 || rot == 270) ? h : w, shownH = (rot == 90 || rot == 270) ? w : h;
    const auto rotate = [&](float u, float v) -> std::pair<float, float> {
        switch (rot) {
        case 90:  return { 1.0f - v, u };
        case 180: return { 1.0f - u, 1.0f - v };
        case 270: return { v, 1.0f - u };
        default:  return { u, v };
        }
    };
    const auto [ax, ay] = rotate((*ink)[0], (*ink)[1]);
    const auto [bx, by] = rotate((*ink)[2], (*ink)[3]);
    tab->rectPage = page;
    tab->rectX0 = std::min(ax, bx) * shownW;
    tab->rectY0 = std::min(ay, by) * shownH;
    tab->rectX1 = std::max(ax, bx) * shownW;
    tab->rectY1 = std::max(ay, by) * shownH;
    tab->fit = layout::Fit::None;
    m_pages.clear(); m_thumbs.clear();
    invalidate();
}

void Shell::zoomAbout(float factor, bool atPointer)
{
    // A wheel zoom about the pointer (1.1 a notch), or a view command's about the view's centre.
    DocumentTab* tab = activeTab();
    if (!tab || !tab->document)
        return;
    tab->fit = layout::Fit::None;
    tab->zoom = std::clamp(tab->zoom * factor, static_cast<float>(layout::ZOOM_MIN), static_cast<float>(layout::ZOOM_MAX));
    const float ix = atPointer && m_ui->inside(m_pageArea) ? (m_input.x - m_pageArea.left) : Ui::width(m_pageArea) * 0.5f;
    const float iy = atPointer && m_ui->inside(m_pageArea) ? (m_input.y - m_pageArea.top) : Ui::height(m_pageArea) * 0.5f;
    setZoomAnchor(*tab, ix, iy);
    m_pages.clear();
    invalidate();
}

void Shell::scrollToPage(DocumentTab& tab, int page)
{
    // pdfcraft `PageView::go_to`: the next pass shows the page's row from its top.
    const int count = tab.document->pageCount();
    page = std::clamp(page, 0, std::max(0, count - 1));
    if (tab.page != page) {
        tab.page = page;
        m_find.stopFollowing();               // the view moved: the search no longer follows it
    }
    tab.goTo = page;
    tab.goToBottom = false;
}

void Shell::turnRow(DocumentTab& tab, bool forward, bool fromSide)
{
    // view.rs: one page in a single-page view and one spread in two-page view; past either end
    // nothing happens. Continuous, the row scrolls into view as a go-to of its first page; else
    // the view shows that row from its start (forward) or its end (back).
    const int count = tab.document->pageCount();
    const layout::LayoutOptions options = layoutOptions(tab);
    const layout::Row row = layout::shownRow(count, tab.page, options);
    const int next = layout::turnedRow(count, row, options, forward);
    if (next < 0)
        return;
    if (options.continuous) {
        scrollToPage(tab, next);
    } else {
        if (tab.page != next) {
            tab.page = next;
            m_find.stopFollowing();
        }
        tab.goTo = next;
        tab.goToBottom = !forward;
    }
    tab.across = fromSide;
}

void Shell::goToPage(int page)
{
    // pdfcraft `DocView::go_to_page`: the page left is remembered for Previous / Next view.
    DocumentTab* tab = activeTab();
    if (!tab || !tab->document || !tab->document->isOpen())
        return;
    const int count = tab->document->pageCount();
    page = std::clamp(page, 0, std::max(0, count - 1));
    if (tab->page != page)
        rememberPlace(*tab, tab->page);
    scrollToPage(*tab, page);
    m_pageInput = util::fromUtf8(tab->document->pageLabel(page));
    if (m_pageInput.empty())
        m_pageInput = std::to_wstring(page + 1);
    invalidate();
}

void Shell::stepPage(bool forward)
{
    // pdfcraft `DocView::step_page` (View > Next page / Previous page, the rail's chevrons): a
    // step turns a whole spread in two-page view; asking where there is no page to turn to is no step.
    DocumentTab* tab = activeTab();
    if (!tab || !tab->document || !tab->document->isOpen())
        return;
    const int before = tab->page;
    const int count = tab->document->pageCount();
    if (!(forward ? before + 1 < count : before > 0))
        return;
    rememberPlace(*tab, before);
    turnRow(*tab, forward, false);
    m_pageInput = util::fromUtf8(tab->document->pageLabel(tab->page));
    if (m_pageInput.empty())
        m_pageInput = std::to_wstring(tab->page + 1);
    invalidate();
}

bool Shell::viewHistory(bool forward)
{
    // pdfcraft `DocView::view_history`: Previous view takes the last page left, Next view the
    // last page returned from, each pushing the page it leaves on the other stack.
    DocumentTab* tab = activeTab();
    if (!tab || !tab->document || !tab->document->isOpen())
        return false;
    std::vector<int>& from = forward ? tab->forward : tab->back;
    std::vector<int>& to = forward ? tab->back : tab->forward;
    if (from.empty())
        return false;
    const int page = from.back();
    from.pop_back();
    to.push_back(tab->page);
    const int count = tab->document->pageCount();
    scrollToPage(*tab, std::min(page, std::max(0, count - 1)));
    m_pageInput = util::fromUtf8(tab->document->pageLabel(tab->page));
    if (m_pageInput.empty())
        m_pageInput = std::to_wstring(tab->page + 1);
    invalidate();
    return true;
}

void Shell::rebuildTabModel(DocumentTab& tab)
{
    if (!tab.document || !tab.document->isOpen())
        return;
    const int count = tab.document->pageCount();
    tab.labels.clear();
    for (int i = 0; i < count; ++i) {
        std::string label = tab.document->pageLabel(i);
        tab.labels.push_back(label.empty() ? std::to_string(i + 1) : label);
    }
    tab.annotations = tab.document->annotations();
    tab.outline = tab.document->outline();
    tab.fields = tab.document->fields();
    tab.layers = tab.document->layers();
    tab.tags = tab.document->structureTree();   // the Tags panel (build 48)
    tab.models3d = tab.document->annots3d();      // the 3D models panel (build 50)
    if (tab.tagSel >= static_cast<int>(tab.tags.size()))
        tab.tagSel = -1;
    tab.sizes.clear();
    tab.sizesRotation = -1;
    // pdfcraft's notice banner, per tab: "This document contains N interactive form fields." …
    // A tagged PDF carries a structure tree (MarkInfo/Marked): screen readers follow its reading
    // order and headings instead of guessing from the page geometry, which is purely good news -
    // the banner says so in those words rather than "is tagged", which reads like a problem.
    // A dismissal survives the rebuilds an edit causes (same text), resetting only when the
    // notice itself changes.
    std::wstring banner;
    if (!tab.fields.empty())
        banner = util::format(L"This document contains %d interactive form fields.", static_cast<int>(tab.fields.size()));
    else if (tab.document->isEncrypted())
        banner = L"This document is encrypted.";
    else if (tab.document->isTagged())
        banner = L"Tagged PDF \u2014 a reading order for screen readers is available.";
    if (banner != tab.bannerText) {
        tab.bannerText = banner;
        tab.bannerDismissed = false;
    }
}

bool Shell::bannerVisible() const noexcept
{
    const DocumentTab* tab = activeTab();
    return tab && !tab->bannerText.empty() && !tab->bannerDismissed;
}

D2D_RECT_F Shell::bannerRect() const noexcept
{
    if (!bannerVisible())
        return D2D_RECT_F{};
    const float areaW = Ui::width(m_pageArea);
    const float bw = std::min(640.0f, std::max(1.0f, areaW - 80.0f));
    return Ui::rect(m_pageArea.left + (areaW - bw) * 0.5f, m_pageArea.top + 12, bw, 36);
}

// ---- page area ----------------------------------------------------------------------------

bool Shell::drawTurnPage(DocumentTab& tab, int pageIndex, const D2D_RECT_F& pageRect,
                             const PageTransitionInfo& info, float progress, float ppp)
{
    using namespace transition;
    ID2D1DeviceContext* dc = m_graphics.dc();
    if (!dc || m_turnFrame.empty()) return false;
    // The outgoing snapshot as a D2D bitmap (same conversion as PageCache::insert),
    // rebuilt when the turn's origin page changes.
    if (!m_turnBitmap || m_turnBitmapPage != m_turnFromPage) {
        const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
        m_turnBitmap.Reset();
        if (FAILED(dc->CreateBitmap(D2D1::SizeU(static_cast<UINT32>(m_turnFrame.width), static_cast<UINT32>(m_turnFrame.height)),
                                    m_turnFrame.pixels.data(), static_cast<UINT32>(m_turnFrame.stride), &props, &m_turnBitmap)))
            return false;
        m_turnBitmapPage = m_turnFromPage;
    }
    ID2D1Bitmap1* incoming = m_pages.get(dc, *tab.document, pageIndex, ppp);
    if (!incoming) return false;
    const EffectParams params{ info.horizontal, info.inward, info.direction, info.scale };
    const Frame fr = frame(effectFromStyle(info.style.c_str(), params), params, progress);
    const float boxX = pageRect.left, boxY = pageRect.top;
    const float boxW = pageRect.right - pageRect.left, boxH = pageRect.bottom - pageRect.top;
    if (boxW <= 0.0f || boxH <= 0.0f) return false;
    auto drawPieces = [&](const std::vector<Piece>& pieces, ID2D1Bitmap1* bmp) {
        const auto px = bmp->GetPixelSize();
        for (const Piece& pc : pieces) {
            const D2D_RECT_F src{ pc.src[0] * static_cast<float>(px.width), pc.src[1] * static_cast<float>(px.height),
                                  pc.src[2] * static_cast<float>(px.width), pc.src[3] * static_cast<float>(px.height) };
            const D2D_RECT_F dst{ boxX + pc.dst[0] * boxW, boxY + pc.dst[1] * boxH,
                                  boxX + pc.dst[2] * boxW, boxY + pc.dst[3] * boxH };
            if (dst.right - dst.left <= 0.0f || dst.bottom - dst.top <= 0.0f) continue;
            dc->PushAxisAlignedClip(&dst, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            dc->DrawBitmap(bmp, &dst, pc.alpha, D2D1_INTERPOLATION_MODE_LINEAR, &src, nullptr);
            dc->PopAxisAlignedClip();
        }
    };
    drawPieces(fr.outgoing, m_turnBitmap.Get());
    drawPieces(fr.incoming, incoming);
    return true;
}

void Shell::drawPagesFor(DocumentTab& tab, const D2D_RECT_F& area, bool interactive)
{
    Ui& ui = *m_ui;
    if (!tab.document || !tab.document->isOpen()) return;
    const int count = tab.document->pageCount();
    if (count == 0) return;
    // Pages (pdfcraft draws the row's pages that show; the rest are off the view).
    // Preferences > Rendering: page bitmap resolution (100 / 150 / 200 %).
    const float ppp = tab.zoom * 96.0f / 72.0f * m_scale * (static_cast<float>(m_settings.renderScale) / 100.0f);   // bitmap pixels per point
    ui.fill(area, m_theme.canvasBg);
    const float ox = area.left - tab.scrollX, oy = area.top - tab.scrollY;
    const bool showShadow = tab.pageGaps;
    ui.pushClip(area);
    for (int p = 0; p < count; ++p) {
        const layout::Rect& r = tab.placed.rects[static_cast<size_t>(p)];
        const D2D_RECT_F pageRect = Ui::rect(ox + static_cast<float>(r.x0), oy + static_cast<float>(r.y0),
                                             static_cast<float>(r.width()), static_cast<float>(r.height()));
        if (pageRect.bottom < area.top || pageRect.top > area.bottom)
            continue;
        if (showShadow)
            ui.shadow(pageRect, 1.0f);
        ui.fill(pageRect, m_settings.nightMode ? rgb(0x1F1F1F) : m_theme.paper);
        // Tiles when the page raster would exceed pdfcraft's 4096px threshold (build 45):
        // only the tiles in view are rendered, so deep zoom never allocates a whole-page
        // pixmap. Rasters at or under the threshold keep the whole-page bitmap below.
        const geom::PageRect bounds = tab.document->pageBounds(p);
        const double rasterMax = std::max(bounds.width() * ppp, bounds.height() * ppp);
        // Presenter: while a /Trans turn plays on the current page, its pieces
        // replace the page bitmap (build 46, pdfcraft's presenter::frame).
        bool drewTurn = false;
        if (interactive && p == tab.page) {
            PageTransitionInfo tinfo;
            float tprog = -1.0f;
            if (presenterTurnInfo(tinfo, tprog))
                drewTurn = drawTurnPage(tab, p, pageRect, tinfo, tprog, ppp);
        }
        if (drewTurn) {
            // The turn's pieces are on the paper already.
        } else if (bounds.width() > 0 && rasterMax > 4096.0) {
            const float k = Ui::width(pageRect) / static_cast<float>(bounds.width());   // screen px per point
            // The visible part of the slot, in page points: with the view rotated the slot
            // stays unrotated (the content rotates in place), so inverse-rotate the visible
            // corners about the page centre and take their box, one tile of margin over it.
            D2D_RECT_F vis = pageRect;
            vis.left = std::max(vis.left, area.left);
            vis.top = std::max(vis.top, area.top);
            vis.right = std::min(vis.right, area.right);
            vis.bottom = std::min(vis.bottom, area.bottom);
            float vLeft = vis.left, vTop = vis.top, vRight = vis.right, vBottom = vis.bottom;
            if (tab.rotation != 0) {
                const float theta = static_cast<float>(tab.rotation) * 3.14159265f / 180.0f;
                const float cs = std::cos(theta), sn = std::sin(theta);
                const float ccx = (pageRect.left + pageRect.right) * 0.5f, ccy = (pageRect.top + pageRect.bottom) * 0.5f;
                vLeft = vTop = std::numeric_limits<float>::max();
                vRight = vBottom = -std::numeric_limits<float>::max();
                const float corners[4][2] = { { vis.left, vis.top }, { vis.right, vis.top },
                                              { vis.right, vis.bottom }, { vis.left, vis.bottom } };
                for (const auto& q : corners) {
                    const float dx = q[0] - ccx, dy = q[1] - ccy;
                    const float rx = ccx + dx * cs + dy * sn;    // inverse rotation (-theta)
                    const float ry = ccy - dx * sn + dy * cs;
                    vLeft = std::min(vLeft, rx);
                    vRight = std::max(vRight, rx);
                    vTop = std::min(vTop, ry);
                    vBottom = std::max(vBottom, ry);
                }
            }
            const double ts = PageCache::kTilePx / ppp;         // tile side in points
            const double visX0 = bounds.x0 + (vLeft - pageRect.left) / k;
            const double visY0 = bounds.y0 + (vTop - pageRect.top) / k;
            const double visX1 = bounds.x0 + (vRight - pageRect.left) / k;
            const double visY1 = bounds.y0 + (vBottom - pageRect.top) / k;
            const int tx0 = std::max(0, static_cast<int>(std::floor((visX0 - bounds.x0) / ts)) - 1);
            const int ty0 = std::max(0, static_cast<int>(std::floor((visY0 - bounds.y0) / ts)) - 1);
            const int txMax = static_cast<int>(std::ceil(bounds.width() / ts)) - 1;
            const int tyMax = static_cast<int>(std::ceil(bounds.height() / ts)) - 1;
            const int tx1 = std::min(txMax, static_cast<int>(std::floor((visX1 - bounds.x0) / ts)) + 1);
            const int ty1 = std::min(tyMax, static_cast<int>(std::floor((visY1 - bounds.y0) / ts)) + 1);
            const bool rot = tab.rotation != 0;
            D2D1_MATRIX_3X2_F prev = D2D1::IdentityMatrix();
            if (rot) {
                m_graphics.dc()->GetTransform(&prev);
                const float cx = (pageRect.left + pageRect.right) * 0.5f, cy = (pageRect.top + pageRect.bottom) * 0.5f;
                const D2D1_MATRIX_3X2_F t = D2D1::Matrix3x2F::Rotation(static_cast<FLOAT>(tab.rotation), D2D1::Point2F(cx, cy));
                m_graphics.dc()->SetTransform(t * prev);
            }
            for (int ty = ty0; ty <= ty1; ++ty) {
                for (int tx = tx0; tx <= tx1; ++tx) {
                    geom::PageRect tr;
                    if (ID2D1Bitmap1* tb = m_pages.tile(m_graphics.dc(), *tab.document, p, ppp, tx, ty, tr)) {
                        const D2D_RECT_F dest = Ui::rect(pageRect.left + (tr.x0 - bounds.x0) * k,
                                                         pageRect.top + (tr.y0 - bounds.y0) * k,
                                                         (tr.x1 - tr.x0) * k, (tr.y1 - tr.y0) * k);
                        m_graphics.dc()->DrawBitmap(tb, &dest, 1.0f, D2D1_INTERPOLATION_MODE_LINEAR, nullptr, nullptr);
                    }
                }
            }
            if (rot)
                m_graphics.dc()->SetTransform(prev);
        } else if (ID2D1Bitmap1* bmp = m_pages.get(m_graphics.dc(), *tab.document, p, ppp)) {
            D2D_RECT_F dest = pageRect;
            if (tab.rotation != 0) {
                // Draw rotated: D2D's DrawBitmap takes an axis-aligned rect, so rotate the
                // context about the page centre and swap w/h for 90/270.
                D2D1_MATRIX_3X2_F prev = D2D1::IdentityMatrix();
                m_graphics.dc()->GetTransform(&prev);
                const float cx = (pageRect.left + pageRect.right) * 0.5f, cy = (pageRect.top + pageRect.bottom) * 0.5f;
                const D2D1_MATRIX_3X2_F t = D2D1::Matrix3x2F::Rotation(static_cast<FLOAT>(tab.rotation), D2D1::Point2F(cx, cy));
                m_graphics.dc()->SetTransform(t * prev);
                const float bw = static_cast<float>(bmp->GetPixelSize().width) / m_scale * (96.0f / 96.0f);
                const float bh = static_cast<float>(bmp->GetPixelSize().height) / m_scale;
                const D2D_RECT_F unrot = Ui::rect(cx - bw * 0.5f, cy - bh * 0.5f, bw, bh);
                m_graphics.dc()->DrawBitmap(bmp, &unrot, 1.0f, D2D1_INTERPOLATION_MODE_LINEAR, nullptr, nullptr);
                m_graphics.dc()->SetTransform(prev);
            } else {
                m_graphics.dc()->DrawBitmap(bmp, &dest, 1.0f, D2D1_INTERPOLATION_MODE_LINEAR, nullptr, nullptr);
            }
        }
        // Search hits on this page (page points through the page's mapping, view rotation applied).
        if (interactive && m_findOpen && p < static_cast<int>(m_findMatches.size())) {
            const std::vector<SearchHit>& hits = m_findMatches[static_cast<size_t>(p)];
            if (!hits.empty()) {
                const PageMap map = pageMapFor(tab, p, pageRect);
                const std::optional<find::FindMatchRef> current = m_find.current();
                for (size_t idx = 0; idx < hits.size(); ++idx) {
                    const SearchHit& hit = hits[idx];
                    const bool isCurrent = current && current->page == p && current->index == static_cast<int>(idx);
                    ui.fill(viewRectToScreen(map, hit.x0, hit.y0, hit.x1, hit.y1), isCurrent ? m_theme.searchHitCurrent : m_theme.searchHit, 2.0f);
                }
            }
        }
        // The Select tool's text selection on this page (pdfcraft `paint_marks`).
        if (interactive && tab.selection)
            paintSelection(ui, tab, p, pageMapFor(tab, p, pageRect));
        if (interactive && m_selImagePage == p)                       // the Edit-text tool's selected image
            drawSelectedImage(ui, tab, p, pageMapFor(tab, p, pageRect));
        if (interactive && annotSelectionValid(tab) && m_selAnnot.page == p)
            drawSelectedAnnot(ui, tab, p, pageMapFor(tab, p, pageRect));
        if (interactive && m_drawing && p == m_drawPage)   // build 51: see the shape while dragging
            drawLiveDrawing(ui, tab, p, pageMapFor(tab, p, pageRect));
        if (interactive && p == tab.page)
            m_pageRect = pageRect;
    }
    ui.popClip();
}

void Shell::drawPageArea()
{
    Ui& ui = *m_ui;
    DocumentTab* tab = activeTab();
    if (!tab || !tab->document || !tab->document->isOpen() || tab->document->pageCount() == 0) {
        ui.fill(m_pageArea, m_theme.canvasBg);
        m_selMenuVisible = false;
        return;
    }
    const int count = tab->document->pageCount();
    const float areaH = Ui::height(m_pageArea);
    // The layout at the view's fit or zoom (view.rs `Geometry::build`).
    rebuildLayout(*tab);

    // Wheel over the page area (not over the find bar), as pdfcraft's canvas (craft-libs
    // navigate/wheel.rs, `WheelScheme::Scroll`, the reader's): a plain wheel scrolls (the wheel
    // line, 100 points a notch, by the scroll speed); Ctrl + wheel zooms 1.1 a notch about the
    // pointer, as in Acrobat and the browsers (Alt + wheel does the same, pdfcraft's scheme, and
    // the two may join); Shift + wheel - and Ctrl + Shift + wheel - scrolls sideways; Shift + Alt
    // + wheel steps the zoom ladder a rung a notch about the pointer, the part of a notch a
    // trackpad has not finished kept for the next (`snap`). Not continuous, a plain wheel at the
    // row's edge turns
    // the page instead (`wheel_turn` over `edge_ahead`, read at the offset the frame starts with:
    // a share that pans a long page to its edge does not also turn), a whole notch at a time.
    if (!m_findOpen || !ui.inside(findBarRect())) {
        const float wheel = ui.wheelNotchesOver(m_pageArea);   // notches: down (the next page) positive
        if (wheel != 0.0f) {
            const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
            const bool forward = wheel > 0.0f;                 // scrolling on, down the content
            const float notches = std::fabs(wheel);
            if (alt && !(ctrl && shift)) {
                if (shift) {
                    tab->wheelCarry += notches;
                    const int steps = static_cast<int>(tab->wheelCarry);
                    tab->wheelCarry -= static_cast<float>(steps);
                    for (int i = 0; i < steps; ++i)
                        zoomStep(forward, true);
                } else {
                    tab->wheelCarry = 0.0f;
                    const float factor = std::pow(1.1f, wheel);
                    zoomAbout(factor, true);
                }
            } else if (ctrl && !shift) {
                // Ctrl + wheel: zoom about the pointer (wheel up zooms in), 1.1 a notch.
                tab->wheelCarry = 0.0f;
                zoomAbout(std::pow(1.1f, wheel), true);
            } else if (shift || ctrl) {
                tab->wheelCarry = 0.0f;
                tab->scrollX -= wheel * wheelLine();
            } else if (!tab->continuous) {
                const bool atEdge = forward ? tab->scrollY >= static_cast<float>(tab->range.y1) - static_cast<float>(layout::EDGE)
                                            : tab->scrollY <= static_cast<float>(tab->range.y0) + static_cast<float>(layout::EDGE);
                if (atEdge) {
                    // The levels the share reaches, a notch each: one past the start turns; a swipe
                    // reaches no other level, so it turns once however far it runs.
                    tab->wheelCarry += notches;
                    if (tab->wheelCarry >= 1.0f) {
                        tab->wheelCarry = 0.0f;
                        turnRow(*tab, forward, false);
                    }
                } else {
                    tab->wheelCarry = 0.0f;
                    tab->scrollY -= wheel * wheelLine();
                }
            } else {
                tab->wheelCarry = 0.0f;
                tab->scrollY -= wheel * wheelLine();
            }
        }
    }
    // A pending go-to / turn / zoom anchor places the view; then the offset is clamped to the
    // scroll range (`offset = want.clamp(xs, ys)`).
    const bool went = applyPending(*tab);
    tab->scrollX = std::clamp(tab->scrollX, static_cast<float>(tab->range.x0), static_cast<float>(tab->range.x1));
    tab->scrollY = std::clamp(tab->scrollY, static_cast<float>(tab->range.y0), static_cast<float>(tab->range.y1));

    // Pointer input on the pages. Hand tool or Space held: dragging pans. Any tool: a click on a
    // link follows it. Select tool: press, drag and release select text, glyph by glyph in reading
    // order (shell_select.cpp, pdfcraft's TextSelectTool). The page area takes a press on it, so
    // nothing drawn later acts on the same click - except the cards floating over the canvas (the
    // tool palette, the find bar), which are drawn after the pages and take their own input.
    const bool paletteShown = m_mode != Mode::Read && !m_fullScreen;
    // The notice banner floats over the page too: the page area must not take the press meant
    // for its × (or its "Highlight fields"), or the press is consumed here and the banner's
    // button never becomes the active widget - the × looked dead. bannerRect() is {} when no
    // banner shows, and inside({}) is never true.
    const D2D_RECT_F banner = bannerRect();
    const bool overFloater = (paletteShown && ui.inside(m_palette)) || (m_findOpen && ui.inside(findBarRect()))
                             || ui.inside(banner) || (m_webViewPopup && ui.inside(m_webEmbedRect))
                             || (m_selMenuVisible && ui.inside(m_selMenu)) || (m_aiPopup && ui.inside(m_aiPopupRect));
    D2D_RECT_F pointerRect{};
    const int pointerPage = overFloater ? -1 : pageUnder(*tab, m_input.x, m_input.y, pointerRect);
    m_overLink = false;
    m_overLinkIndex = -1;
    if (pointerPage >= 0) {
        if (tab->linksPage != pointerPage) {
            tab->linksPage = pointerPage;
            tab->links.clear();
            try {
                tab->links = tab->document->links(pointerPage);
            } catch (const std::exception&) {
                tab->links.clear();
            }
        }
        const PageMap map = pageMapFor(*tab, pointerPage, pointerRect);
        for (size_t i = 0; i < tab->links.size(); ++i) {
            const LinkInfo& link = tab->links[i];
            const D2D_RECT_F lr = viewRectToScreen(map, link.x0, link.y0, link.x1, link.y1);
            if (m_input.x >= lr.left && m_input.x < lr.right && m_input.y >= lr.top && m_input.y < lr.bottom) {
                m_overLink = true;
                m_overLinkIndex = static_cast<int>(i);
                break;
            }
        }
    }
    // Annotation hover (move/resize): what is under the pointer feeds the cursor and the
    // press branch below. The Select tool grabs any annotation; the Hand tool only the
    // already-selected one (anything else stays a pan).
    m_overAnnotHandle = -1;
    if (pointerPage >= 0 && !m_tbActive && !m_annotDrag && (m_tool == Tool::Select || m_tool == Tool::Hand)) {
        ensureAnnotCache(*tab, pointerPage);
        Document::AnnotRef href;
        int hhandle = 0;
        if (annotHitTest(*tab, pointerPage, pageMapFor(*tab, pointerPage, pointerRect), m_input.x, m_input.y, href, hhandle))
            m_overAnnotHandle = hhandle;
    }
    const bool panTool = m_tool == Tool::Hand || m_spaceHeld;
    const bool onLink = m_overLink && m_overLinkIndex >= 0 && m_overLinkIndex < static_cast<int>(tab->links.size());
    if (m_tbActive && m_tool != Tool::EditText && !overFloater && ui.pressedOn("tbaway", m_pageArea))
        commitTextBox();                              // a press with any other tool commits the box
    else if (overFloater) {
        if (tab->gesture.active && !m_input.down)
            selectRelease(*tab);                   // a drag that ends over a floating card still settles
    } else if (onLink && ui.pressedOn("pagelink", m_pageArea)) {
        openLink(tab->links[static_cast<size_t>(m_overLinkIndex)]);
    } else if (!panTool && m_tool == Tool::Select && m_overAnnotHandle >= 0 && ui.pressedOn("pageannot", m_pageArea)) {
        // Build 51: a double-click on the already-selected annotation opens its
        // properties (colour included); a plain click selects and drags as before.
        Document::AnnotRef href;
        int hhandle = 0;
        if (m_clickCount >= 2 && annotSelectionValid(*tab) && m_selAnnot.page == pointerPage
            && annotHitTest(*tab, pointerPage, pageMapFor(*tab, pointerPage, pointerRect), m_input.x, m_input.y, href, hhandle)
            && href.page == m_selAnnot.page && href.index == m_selAnnot.index) {
            openAnnotProps(m_selAnnot);
        } else {
            annotPress(*tab, pointerPage, pointerRect, m_input.x, m_input.y);
        }
    } else if (panTool && m_tool == Tool::Hand && !m_spaceHeld && m_overAnnotHandle >= 0 && ui.pressedOn("pageannot", m_pageArea)) {
        annotPress(*tab, pointerPage, pointerRect, m_input.x, m_input.y);
    } else if (m_fullScreen && m_settings.pageTransitions && !m_splitView && !panTool && ui.pressedOn("pagepresent", m_pageArea)) {
        // Presenter click (build 46): a plain click turns forward, Shift back,
        // deferred 300 ms so a double-click's second click can still cancel it
        // (pdfcraft's click_turn). Links and annotation handles above keep theirs.
        noteClick();
        if (m_clickCount < 2) {
            m_presentPendingAtMs = GetTickCount64() + 300;
            m_presentPendingForward = (GetKeyState(VK_SHIFT) & 0x8000) == 0;
        } else {
            m_presentPendingAtMs = 0;
        }
    } else if (!panTool && (m_tool == Tool::Select || m_tool == Tool::Highlight || m_tool == Tool::RedactMark)
               && ui.pressedOn("pagesel", m_pageArea)) {
        noteClick();
        selectPress(*tab, pointerPage, pointerPage >= 0 ? pageMapFor(*tab, pointerPage, pointerRect) : PageMap{},
                    ((GetKeyState(VK_MENU) & 0x8000) != 0 || m_columnSelect), (GetKeyState(VK_SHIFT) & 0x8000) != 0, m_clickCount);
    } else if (!panTool && m_tool == Tool::Comment && ui.pressedOn("pagecomment", m_pageArea)) {
        // Sticky note: click places a comment (the dialog takes its text).
        if (pointerPage >= 0) {
            const PageMap map = pageMapFor(*tab, pointerPage, pointerRect);
            float vx = 0, vy = 0;
            screenToView(map, m_input.x, m_input.y, vx, vy);
            openAnnotNoteDialog(pointerPage, vx, vy);
        }
    } else if (!panTool && m_tool == Tool::Marquee && ui.pressedOn("pagemarquee", m_pageArea)) {
        // Marquee zoom: drag a rectangle; the release turns the view rect onto it
        // (the same rectPage mechanism Fit content uses).
        if (pointerPage >= 0) {
            const PageMap map = pageMapFor(*tab, pointerPage, pointerRect);
            float vx = 0, vy = 0;
            screenToView(map, m_input.x, m_input.y, vx, vy);
            drawToolPress(*tab, pointerPage, vx, vy);
        }
    } else if (!panTool && isDrawTool(m_tool) && ui.pressedOn("pagedraw", m_pageArea)) {
        if (pointerPage >= 0) {
            const PageMap map = pageMapFor(*tab, pointerPage, pointerRect);
            float vx = 0, vy = 0;
            screenToView(map, m_input.x, m_input.y, vx, vy);
            drawToolPress(*tab, pointerPage, vx, vy);
        }
    } else if (!panTool && m_tool == Tool::EditText && ui.pressedOn("pageedit", m_pageArea)) {
        // Edit-text mode (pdfcraft `edit`): a click on an image picks it for move/delete;
        // a click on empty page starts an inline text box right at the point (a thin-bordered
        // box while typing, committed into the page content on Enter / click-away; drag the box
        // to move it before committing).
        if (pointerPage >= 0) {
            const PageMap map = pageMapFor(*tab, pointerPage, pointerRect);
            float vx = 0, vy = 0;
            screenToView(map, m_input.x, m_input.y, vx, vy);
            const D2D_RECT_F b = m_tbRect;
            if (m_tbActive && m_input.x >= b.left && m_input.x <= b.right && m_input.y >= b.top && m_input.y <= b.bottom) {
                m_tbMoving = true;                    // drag the box itself to move it
                m_tbSX = m_tbAX; m_tbSY = m_tbAY;
                m_tbStartVX = vx; m_tbStartVY = vy;
            } else {
                if (m_tbActive)
                    commitTextBox();                  // click-away commits the box being typed
                if (pickImageAt(*tab, pointerPage, vx, vy)) {
                    m_imgDragging = true;
                    m_imgDragX = m_imgCurX = vx;
                    m_imgDragY = m_imgCurY = vy;
                } else {
                    beginTextBox(pointerPage, vx, vy);
                }
            }
        }
    } else if (m_tbMoving) {
        if (m_input.down) {
            D2D_RECT_F overRect{};
            const int over = pageUnder(*tab, m_input.x, m_input.y, overRect);
            if (over >= 0) {
                const PageMap map = pageMapFor(*tab, over, overRect);
                float vx = 0, vy = 0;
                screenToView(map, m_input.x, m_input.y, vx, vy);
                m_tbAX = m_tbSX + (vx - m_tbStartVX);
                m_tbAY = m_tbSY + (vy - m_tbStartVY);
            }
        } else
            m_tbMoving = false;
    } else if (m_tool == Tool::EditText && m_imgDragging) {
        if (m_input.down) {
            D2D_RECT_F overRect{};
            const int over = pageUnder(*tab, m_input.x, m_input.y, overRect);
            if (over >= 0) {
                const PageMap map = pageMapFor(*tab, over, overRect);
                screenToView(map, m_input.x, m_input.y, m_imgCurX, m_imgCurY);
            }
        } else {
            m_imgDragging = false;
            commitImageMove(*tab);                     // dropped: move the image, one undo step
        }
    } else if (m_annotDrag) {
        if (m_input.down) {
            D2D_RECT_F overRect{};
            const int over = pageUnder(*tab, m_input.x, m_input.y, overRect);
            if (over >= 0 && over == m_selAnnot.page) {
                const PageMap map = pageMapFor(*tab, over, overRect);
                float vx = 0, vy = 0;
                screenToView(map, m_input.x, m_input.y, vx, vy);
                annotDragTo(vx, vy);
            }
        } else {
            m_annotDrag = false;
            commitAnnotDrag(*tab);                     // dropped: move/resize the annotation, one undo step
        }
    } else if (m_drawing) {
        D2D_RECT_F overRect{};
        const int over = pageUnder(*tab, m_input.x, m_input.y, overRect);
        if (m_input.down) {
            if (over >= 0) {
                const PageMap map = pageMapFor(*tab, over, overRect);
                float vx = 0, vy = 0;
                screenToView(map, m_input.x, m_input.y, vx, vy);
                drawToolDrag(*tab, over, vx, vy);
            }
        } else if (over >= 0) {
            const PageMap map = pageMapFor(*tab, over, overRect);
            float vx = 0, vy = 0;
            screenToView(map, m_input.x, m_input.y, vx, vy);
            if (m_tool == Tool::Marquee) {
                m_drawing = false;
                const float rx0 = std::min(m_drawSX, vx), ry0 = std::min(m_drawSY, vy);
                const float rx1 = std::max(m_drawSX, vx), ry1 = std::max(m_drawSY, vy);
                if (rx1 - rx0 >= 6.0f && ry1 - ry0 >= 6.0f) {
                    if (((tab->rotation % 360) + 360) % 360 == 0) {
                        tab->rectPage = over;
                        tab->rectX0 = rx0; tab->rectY0 = ry0; tab->rectX1 = rx1; tab->rectY1 = ry1;
                        tab->fit = layout::Fit::None;
                        m_pages.clear(); m_thumbs.clear();
                        invalidate();
                    } else {
                        toast(L"Marquee zoom needs the view rotation at 0\u00B0.");
                    }
                }
                m_tool = Tool::Select;
            } else
                drawToolRelease(*tab, over, vx, vy);
        } else
            m_drawing = false;
    } else if (tab->gesture.active) {
        if (m_input.down) {
            if (tab->selection && tab->selection->column)
                selectDrag(*tab, tab->gesture.page, pageMapFor(*tab, tab->gesture.page, pageRectOf(*tab, tab->gesture.page)));
            else {
                D2D_RECT_F overRect{};
                const int over = pageUnder(*tab, m_input.x, m_input.y, overRect);
                if (over >= 0)
                    selectDrag(*tab, over, pageMapFor(*tab, over, overRect));
            }
        } else {
            selectRelease(*tab);                   // released: settle the selection
            // The Highlight / Redact tools turn the settled drag into a markup annotation.
            if (m_tool == Tool::Highlight)
                markupSelection(Document::AnnotKind::Highlight);
            else if (m_tool == Tool::RedactMark)
                markupSelection(Document::AnnotKind::RedactMark);
        }
    } else if (panTool) {
        if (ui.held("pagepan", m_pageArea)) {
            tab->scrollX -= m_input.dx;
            tab->scrollY -= m_input.dy;
        } else if (ui.clicked("pagepan", m_pageArea)) {
            if (m_ui->isFocused("page") || m_ui->isFocused("zoom") || m_ui->isFocused("find") || m_ui->isFocused("replace"))
                m_ui->blur();
        }
    } else if (ui.clicked("pagepan", m_pageArea)) {
        if (m_ui->isFocused("page") || m_ui->isFocused("zoom") || m_ui->isFocused("find") || m_ui->isFocused("replace"))
            m_ui->blur();
    }
    tab->scrollX = std::clamp(tab->scrollX, static_cast<float>(tab->range.x0), static_cast<float>(tab->range.x1));
    tab->scrollY = std::clamp(tab->scrollY, static_cast<float>(tab->range.y0), static_cast<float>(tab->range.y1));

    // Pages (pdfcraft draws the row's pages that show; the rest are off the view).
    drawPagesFor(*tab, m_pageArea, true);

    // Split view's second pane (build 47): another tab's pages, view-only.
    // The wheel scrolls/zooms it; a click there swaps it into the main pane.
    if (m_splitView) {
        if (DocumentTab* other = splitTab()) {
            const D2D_RECT_F savedArea = m_pageArea;
            m_pageArea = m_splitArea;                 // rebuildLayout sizes to the pane
            rebuildLayout(*other);
            const float wheel2 = ui.wheelNotchesOver(m_splitArea);
            if (wheel2 != 0.0f) {
                if ((GetKeyState(VK_CONTROL) & 0x8000) != 0) {
                    other->fit = layout::Fit::None;
                    other->zoom = std::clamp(other->zoom * std::pow(1.1f, wheel2), 0.01f, 64.0f);
                    rebuildLayout(*other);            // re-centres on the zoom (its own logic)
                } else {
                    other->scrollY -= wheel2 * wheelLine();
                    other->scrollX = std::clamp(other->scrollX, static_cast<float>(other->range.x0), static_cast<float>(other->range.x1));
                    other->scrollY = std::clamp(other->scrollY, static_cast<float>(other->range.y0), static_cast<float>(other->range.y1));
                }
            }
            m_pageArea = savedArea;
            if (ui.pressedOn("splitpane", m_splitArea)) {
                for (size_t k = 0; k < m_tabs.size(); ++k)
                    if (&m_tabs[k] == other) { m_active = static_cast<int>(k); break; }
                m_splitDoc = tab->document.get();     // the old main becomes the second pane
                invalidate();
                return;                               // redraw with the panes swapped
            }
            drawPagesFor(*other, m_splitArea, false);
            ui.fill(Ui::rect(m_splitArea.left - 1.0f, m_splitArea.top, 1.0f, Ui::height(m_splitArea)), m_theme.border);
        }
    }
    drawSelectionMenu();   // the selection's floating mini-menu (icon buttons), if any
    drawTextBoxEditor();  // the inline add-text box while typing, if any
    drawAiPopup();         // the web/AI search fallback popup, when shown
    // The current page: continuous, the page showing the most of its height (`shown_most`), ties
    // to the topmost and the current page keeping while it shows as much; not continuous, only a
    // turn or a go-to changes it.
    if (tab->continuous && !went) {
        const int most = layout::shownMost(tab->placed, tab->page, tab->scrollY, areaH);
        if (most >= 0 && most != tab->page) {
            tab->page = most;
            m_find.stopFollowing();           // scrolled away: a late page no longer moves the current match
        }
    }
    // Page input mirrors the current page label unless the user is typing.
    if (!m_pageInputDirty) {
        const std::string label = tab->document->pageLabel(tab->page);
        m_pageInput = util::fromUtf8(label.empty() ? std::to_string(tab->page + 1) : label);
    }

    // Scrollbar (visible while hovering the page area): the content's height against the view's.
    const float maxScroll = std::max(0.0f, static_cast<float>(tab->range.y1 - tab->range.y0));
    if (maxScroll > 0 && ui.inside(m_pageArea)) {
        const float contentH = std::max(areaH, static_cast<float>(tab->range.y1 - tab->range.y0) + areaH);
        const float track = areaH - 16.0f;
        const float thumb = std::max(40.0f, track * areaH / contentH);
        const float y = m_pageArea.top + 8.0f + (track - thumb) * std::clamp((tab->scrollY - static_cast<float>(tab->range.y0)) / maxScroll, 0.0f, 1.0f);
        Colour c = m_theme.textTertiary;
        c.a = 0.5f;
        ui.fill(Ui::rect(m_pageArea.right - 10, y, 6, thumb), c, 3.0f);
    }

    // Notice banner (its tab's text; bannerRect() already accounted for the dismissal).
    if (bannerVisible()) {
        ui.fill(banner, m_theme.bannerBg, 8.0f);
        ui.stroke(banner, m_theme.bannerBorder, 1.0f, 8.0f);
        const float bw = Ui::width(banner);
        ui.text(tab->bannerText.c_str(), Ui::rect(banner.left + 14, banner.top, bw - (!tab->fields.empty() ? 160.0f : 60.0f), 36), 12.0f, m_theme.bannerText);
        if (!tab->fields.empty()) {
            const D2D_RECT_F hl = Ui::rect(banner.right - 150, banner.top + 6, 104, 24);
            ui.text(L"Highlight fields", hl, 12.0f, m_theme.link, true, DWRITE_TEXT_ALIGNMENT_CENTER);
            if (ui.clicked("bannerhl", hl))
                m_highlightFields = m_highlightFields == 0 ? 1 : 0;
        }
        const D2D_RECT_F dismiss = Ui::rect(banner.right - 36, banner.top + 6, 24, 24);
        if (ui.iconButton("bannerx", "x", dismiss, m_theme.bannerText, false, 14.0f, 4.0f))
            tab->bannerDismissed = true;
    }

    // Field highlight overlay (Highlight fields): outline every widget's rect.
    if (m_highlightFields && !tab->fields.empty()) {
        // Field rects are not in FieldInfo (name only); draw a soft tint over pages that have fields.
        // Build 2 keeps the toggle state; build 3 draws the rects from the annotation walk.
    }
}

D2D_RECT_F Shell::findBarRect() const noexcept
{
    const float w = std::min(420.0f, Ui::width(m_pageArea) - 16.0f);
    return Ui::rect(m_pageArea.right - w - 12, m_pageArea.top + 12, w, m_findReplaceExpanded ? 92.0f : 44.0f);
}

// pdfcraft `reveal_rect` (canvas/navigation.rs): the page is gone to, and the rectangle's centre
// (page points, as the page is displayed) comes to the centre of the view.
void Shell::revealPageRect(DocumentTab& tab, int page, float x0, float y0, float x1, float y1)
{
    // The view's quarter turn, as the page bitmap is drawn about its centre.
    const geom::PageRect b = tab.document->pageBounds(page);
    const float w = std::max(1.0f, b.width()), h = std::max(1.0f, b.height());
    const int rot = ((tab.rotation % 360) + 360) % 360;
    const auto turn = [&](float x, float y) -> std::pair<float, float> {
        switch (rot) {
        case 90:  return { h - y, x };
        case 180: return { w - x, h - y };
        case 270: return { y, w - x };
        default:  return { x, y };
        }
    };
    const auto [ax, ay] = turn(x0, y0);
    const auto [bx, by] = turn(x1, y1);
    tab.rectPage = page;
    tab.rectX0 = std::min(ax, bx);
    tab.rectY0 = std::min(ay, by);
    tab.rectX1 = std::max(ax, bx);
    tab.rectY1 = std::max(ay, by);
    tab.goTo = -1;
}

void Shell::findReset()
{
    m_findMatches.clear();
    m_findPagesDone = 0;
    m_findSearched.clear();
    m_find.clear();
}

// The current match comes to the view: its page is gone to and its centre to the centre of the
// view (pdfcraft `Find::follow_page` / `reveal_rect`).
void Shell::findReveal(const DocumentTab& tab)
{
    const std::optional<find::FindMatchRef> m = m_find.current();
    if (!m || m->page >= static_cast<int>(m_findMatches.size()))
        return;
    const std::vector<SearchHit>& hits = m_findMatches[static_cast<size_t>(m->page)];
    if (m->index < 0 || m->index >= static_cast<int>(hits.size()))
        return;
    const SearchHit& hit = hits[static_cast<size_t>(m->index)];
    DocumentTab& t = *const_cast<DocumentTab*>(&tab);
    if (t.page != m->page)
        t.page = m->page;
    revealPageRect(t, m->page, hit.x0, hit.y0, hit.x1, hit.y1);
    m_pageInput = util::fromUtf8(t.document->pageLabel(m->page));
    if (m_pageInput.empty())
        m_pageInput = std::to_wstring(m->page + 1);
    invalidate();
}

// The search over the document (pdfcraft canvas/find.rs `refresh_find_page` over `FindMatches`):
// a query or option changed, the search starts again from the page shown; the pages are searched
// over the frames, from that page on and round the document, and each reports its matches. While
// the search follows, the first match at or after the start page is revealed as it comes.
void Shell::findEnsure(DocumentTab& tab)
{
    const int count = tab.document->pageCount();
    const bool diacritics = m_settings.searchIgnoreDiacritics;
    if (m_findText != m_findSearched || m_findCaseSensitive != m_findSearchedCase || m_findWholeWords != m_findSearchedWords ||
        diacritics != m_findSearchedDiacritics || static_cast<int>(m_findMatches.size()) != count) {
        m_findSearched = m_findText;
        m_findSearchedCase = m_findCaseSensitive;
        m_findSearchedWords = m_findWholeWords;
        m_findSearchedDiacritics = diacritics;
        m_findMatches.assign(static_cast<size_t>(std::max(count, 0)), {});
        m_findPagesDone = 0;
        m_find.reset(count > 0 ? tab.page : -1);
    }
    if (m_findText.empty() || count == 0)
        return;
    if (m_findPagesDone >= count)
        return;
    const std::string needle = util::wideToUtf8(m_findText);
    const int from = m_find.from().value_or(tab.page);
    int budget = kFindPagesPerFrame;
    while (m_findPagesDone < count && budget-- > 0) {
        const int p = (from + m_findPagesDone) % count;
        ++m_findPagesDone;
        std::vector<SearchHit> hits;
        try {
            hits = tab.document->search(p, needle, m_findCaseSensitive, m_findWholeWords, kFindHitLimit, diacritics);
        } catch (const std::exception&) {
            hits.clear();
        }
        const bool limit = static_cast<int>(hits.size()) >= kFindHitLimit;
        m_findMatches[static_cast<size_t>(p)] = std::move(hits);
        if (m_find.setPage(p, static_cast<int>(m_findMatches[static_cast<size_t>(p)].size()), limit))
            findReveal(tab);
    }
    if (m_findPagesDone < count)
        invalidate();                                  // the search goes on over the next frames
}

void Shell::findStep(bool forward)
{
    // The find bar's Find Next / Find Previous (Ctrl+G / Ctrl+Shift+G, F3 / Shift+F3, Enter): the
    // next match in document order, wrapping round; the user's choice, so following ends.
    DocumentTab* tab = activeTab();
    if (!tab || !tab->document || !tab->document->isOpen())
        return;
    if (!m_findOpen) {
        runCommand(CommandId::EditFind);
        return;
    }
    if (m_findText.empty() || m_find.count() == 0)
        return;
    m_find.step(!forward);
    findReveal(*tab);
}

void Shell::drawFindBar()
{
    Ui& ui = *m_ui;
    DocumentTab* tab = activeTab();
    const D2D_RECT_F bar = findBarRect();
    ui.shadow(bar, 8.0f);
    ui.fill(bar, m_theme.panelBg, 8.0f);
    ui.stroke(bar, m_theme.border, 1.0f, 8.0f);
    const D2D_RECT_F field = Ui::rect(bar.left + 10, bar.top + 8, Ui::width(bar) - 10 - 36 - 36 - 36 - 36 - 36, 28);
    const bool firstFocus = m_findOpen && m_findText.empty() && !m_ui->isFocused("find");
    if (firstFocus && m_input.pressed == false && !m_ui->isFocused("find"))
        m_ui->focus("find");
    const bool enter = ui.textField("find", field, m_findText, L"Find text");
    // The search runs as the query changes (over the frames); Enter steps to the next match, Shift+Enter the previous.
    findEnsure(*tab);
    if (enter) {
        if (!m_findText.empty())
            findStep(!(GetKeyState(VK_SHIFT) & 0x8000));
    }
    // Case / whole words toggles.
    float bx = field.right + 6;
    const D2D_RECT_F caseBtn = Ui::rect(bx, bar.top + 8, 36, 28);
    if (m_findCaseSensitive)
        ui.fill(caseBtn, m_theme.selectedBg, 6.0f);
    ui.text(L"Aa", caseBtn, 12.0f, m_findCaseSensitive ? m_theme.text : m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_CENTER);
    if (ui.clicked("findcase", caseBtn))
        m_findCaseSensitive = !m_findCaseSensitive;        // the search runs again next frame
    bx += 36;
    const D2D_RECT_F prev = Ui::rect(bx, bar.top + 8, 28, 28);
    if (ui.iconButton("findprev", "chevron-up", prev, m_theme.text, false, 16.0f, 6.0f))
        findStep(false);
    bx += 32;
    const D2D_RECT_F next = Ui::rect(bx, bar.top + 8, 28, 28);
    if (ui.iconButton("findnext", "chevron-down", next, m_theme.text, false, 16.0f, 6.0f))
        findStep(true);
    bx += 32;
    // The count (pdfcraft find/bar.rs): "Searching… s/p" while pages are still being searched,
    // "No matches", or "c of n" (with "+" when a page hit its match limit).
    const int count = tab->document->pageCount();
    std::wstring status;
    if (!m_findText.empty()) {
        if (m_findPagesDone < count)
            status = util::format(L"Searching\u2026 %d/%d", m_findPagesDone, count);
        else if (const std::optional<int> c = m_find.currentIndex(); m_find.count() > 0 && c)
            status = util::format(L"%d of %d%s", *c + 1, m_find.count(), m_find.limitReached() ? L"+" : L"");
        else
            status = L"No matches";
    }
    if (!status.empty())
        ui.text(status.c_str(), Ui::rect(bx, bar.top + 8, 110, 28), 11.0f, m_find.count() > 0 && m_findPagesDone >= count ? m_theme.textSecondary : m_theme.textTertiary);
    const D2D_RECT_F close = Ui::rect(bar.right - 34, bar.top + 6, 28, 28);
    if (ui.iconButton("findx", "x", close, m_theme.textSecondary, false, 16.0f, 6.0f)) {
        m_findOpen = false;
        findReset();
        m_ui->blur();
    }
    if (m_findReplaceExpanded) {
        const D2D_RECT_F replace = Ui::rect(bar.left + 10, bar.top + 44, Ui::width(bar) - 10 - 180, 28);
        ui.textField("replace", replace, m_replaceText, L"Replace with");
        const D2D_RECT_F replaceBtn = Ui::rect(replace.right + 8, bar.top + 44, 80, 28);
        const bool replaceClicked = ui.textButton("replacebtn", L"Replace", replaceBtn, 12.0f, true);
        const bool replaceAllClicked = ui.textButton("replaceall", L"Replace all",
                                                     Ui::rect(replaceBtn.right + 6, bar.top + 44, 86, 28), 12.0f, true);
        if (replaceClicked || replaceAllClicked || (m_input.enter && m_ui->isFocused("replace"))) {
            // Find & replace (pdfcraft edit; engine Document::findAndReplace): one undo step.
            DocumentTab* tab = activeTab();
            if (tab && tab->document && !m_findText.empty()) {
                const std::string needle = util::wideToUtf8(m_findText);
                const std::string replacement = util::wideToUtf8(m_replaceText);
                const bool cs = m_findCaseSensitive;
                const bool whole = m_findWholeWords;
                Document::ReplaceOutcome outcome{};
                applyPageEdit(*tab, "Replace", Document::Right::Modify,
                              [&](Document& doc) { outcome = doc.findAndReplace(needle, replacement, cs, whole); });
                toast(util::format(L"Replaced %d match%s on %d page%s.", outcome.replacements,
                                   outcome.replacements == 1 ? L"" : L"es", outcome.pagesChanged,
                                   outcome.pagesChanged == 1 ? L"" : L"s"));
                findReset();
            }
        }
    }
}

void Shell::drawToolPalette()
{
    Ui& ui = *m_ui;
    // The palette is a floating card 48 wide; it can be dragged by its top grip.
    const D2D_RECT_F grip = Ui::rect(m_palette.left, m_palette.top, Ui::width(m_palette), 8);
    if (ui.inside(grip) || m_paletteDragging) {
        Colour c = m_theme.textTertiary;
        c.a = 0.6f;
        for (int i = 0; i < 3; ++i)
            ui.fill(Ui::rect(grip.left + 18 + i * 4, grip.top + 3, 2, 2), c, 1.0f);
    }
    if (m_input.pressed && ui.interactive(grip)) {         // interactive: not under a dialog's or the palette's gate
        m_paletteDragging = true;
        m_paletteDragStart = D2D_RECT_F{ m_input.x - m_paletteX, m_input.y - m_paletteY, 0, 0 };
        m_input.pressed = false;
    }
    if (m_input.released)
        m_paletteDragging = false;
    ui.shadow(m_palette, 10.0f);
    ui.fill(m_palette, m_theme.paletteBg, 10.0f);
    ui.stroke(m_palette, m_theme.border, 1.0f, 10.0f);
    float y = m_palette.top + 8.0f;
    for (size_t i = 0; i < std::size(kQuickTools); ++i) {
        const QuickToolDef& t = kQuickTools[i];
        const D2D_RECT_F r = Ui::rect(m_palette.left + 4, y, kPaletteButton, kPaletteButton);
        const bool active = m_tool == t.tool;
        const std::string id = std::string("tool:") + t.icon;
        if (ui.iconButton(id.c_str(), t.icon, r, m_theme.text, active, kIconList, 8.0f)) {
            m_tool = t.tool;
            if (t.tool != Tool::Hand)
                m_toolBeforeHand = t.tool;
        }
        // Tooltip label to the right.
        if (ui.inside(r)) {
            const float lw = m_graphics.measureText(t.label, m_graphics.textFormat(12.0f, false, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER)) + 16;
            const D2D_RECT_F tip = Ui::rect(r.right + 8, r.top + 8, lw, 24);
            ui.fill(tip, m_theme.toastBg, 6.0f);
            ui.text(t.label, tip, 12.0f, m_theme.toastText, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        }
        y += kPaletteButton;
    }
    // Colour swatches (build 51): the current markup colour for the draw tools.
    // Picking one also recolours the selected annotation, when there is one.
    y += 4.0f;
    ui.fill(Ui::rect(m_palette.left + 8, y, Ui::width(m_palette) - 16, 1.0f), m_theme.border, 0.0f);
    y += 6.0f;
    const uint32_t cols[] = { 0xFFD700, 0xF23325, 0x33BF66, 0x4073F5, 0xA659D9, 0xFF8C1A, 0x0DB3A6, 0x222222 };
    for (size_t i = 0; i < std::size(cols); ++i) {
        const D2D_RECT_F sw = Ui::rect(m_palette.left + 6 + static_cast<float>(i % 2) * 20.0f,
                                       y + static_cast<float>(i / 2) * 20.0f, 16, 16);
        ui.fill(sw, ui::rgb(cols[i]), 3.0f);
        const float cr = static_cast<float>((cols[i] >> 16) & 0xFF) / 255.0f;
        const float cg = static_cast<float>((cols[i] >> 8) & 0xFF) / 255.0f;
        const float cb = static_cast<float>(cols[i] & 0xFF) / 255.0f;
        if (std::fabs(cr - m_markupColor[0]) < 0.02f && std::fabs(cg - m_markupColor[1]) < 0.02f
            && std::fabs(cb - m_markupColor[2]) < 0.02f)
            ui.stroke(sw, m_theme.accent, 2.0f, 3.0f);
        if (ui.clicked(("palcolor:" + std::to_string(i)).c_str(), sw)) {
            m_markupColor[0] = cr; m_markupColor[1] = cg; m_markupColor[2] = cb;
            if (DocumentTab* tab = activeTab(); tab && tab->document && annotSelectionValid(*tab)) {
                const Document::AnnotRef ref = m_selAnnot;
                const float rgb[3] = { cr, cg, cb };
                m_keepAnnotSel = true;
                applyPageEdit(*tab, "Annotation colour", Document::Right::Annotate,
                              [ref, rgb](Document& doc) { doc.setAnnotationColor(ref, true, rgb); });
                m_keepAnnotSel = false;
            }
        }
    }
}

// ---- drawing tools (pdfcraft annot create.rs; engine addAnnotation) ----------------------------

namespace {

// Nearest snap target (glyph corners/midpoints, annotation points) within `radius`
// view units of (x, y); the point itself when nothing is close.
std::array<float, 2> snapToMeasureTarget(Document& doc, int page, float x, float y, float radius)
{
    float best = radius * radius;
    std::array<float, 2> found{ x, y };
    for (const auto& t : doc.measureSnapTargets(page)) {
        const float dx = t[0] - x, dy = t[1] - y;
        const float d2 = dx * dx + dy * dy;
        if (d2 < best) {
            best = d2;
            found = t;
        }
    }
    return found;
}

bool isMultiClickMeasure(Document::MeasureKind kind)
{
    return kind == Document::MeasureKind::Angle || kind == Document::MeasureKind::Radius ||
           kind == Document::MeasureKind::Diameter;
}

} // namespace

void Shell::drawToolPress(DocumentTab& tab, int page, float vx, float vy)
{
    // Angle / Radius / Diameter accumulate clicks (the drag tools place two points).
    if (m_tool == Tool::Measure && tab.document && isMultiClickMeasure(m_measureKind)) {
        float px = vx, py = vy;
        if (m_measureSnapOn) {
            const float radius = 10.0f / std::max(tab.zoom, 0.01f);
            const auto snapped = snapToMeasureTarget(*tab.document, page, px, py, radius);
            px = snapped[0];
            py = snapped[1];
        }
        if (m_measurePtsPage != page) {
            m_measurePts.clear();
            m_measurePtsPage = page;
        }
        m_measurePts.push_back({ px, py });
        const size_t n = m_measurePts.size();
        bool finish = false;
        if (m_measureKind == Document::MeasureKind::Angle) {
            if (n < 3) {
                toast(util::format(L"Angle point %d of 3.", static_cast<int>(n)));
                return;
            }
            finish = n == 3;
        } else {
            if (m_clickCount < 2) {
                toast(util::format(L"%d point(s) on the circle \u2014 double-click to finish.", static_cast<int>(n)));
                return;
            }
            if (n < 3) {
                toast(L"A radius needs at least three points on the circle.");
                return;
            }
            finish = true;
        }
        if (!finish)
            return;
        Document::MeasureSpec ms;
        ms.kind = m_measureKind;
        ms.points = m_measurePts;
        ms.scaleX = m_measureNum;
        ms.scaleY = m_measureY;
        ms.scaleDenominator = m_measureDen;
        ms.areaFactor = m_measureAreaFactor;
        ms.unit = util::wideToUtf8(m_measureUnit.empty() ? L"pt" : m_measureUnit);
        const int from = page;
        m_measurePts.clear();
        m_measurePtsPage = -1;
        if (applyPageEdit(tab, "Add measurement", Document::Right::Annotate,
                          [from, ms](Document& doc) { doc.addMeasurement(from, ms); }))
            toast(L"Measurement added. View > Measurements > Measurement info lists it.");
        rebuildTabModel(tab);
        return;
    }
    if (m_tool == Tool::Measure && tab.document && m_measureSnapOn) {
        const float radius = 10.0f / std::max(tab.zoom, 0.01f);
        const auto snapped = snapToMeasureTarget(*tab.document, page, vx, vy, radius);
        vx = snapped[0];
        vy = snapped[1];
    }
    m_drawing = true;
    m_drawPage = page;
    m_drawSX = m_drawCX = vx;
    m_drawSY = m_drawCY = vy;
    m_inkPts.clear();
    if (m_tool == Tool::DrawInk)
        m_inkPts.push_back({ vx, vy });
    (void)tab;
}

void Shell::drawToolDrag(DocumentTab& tab, int page, float vx, float vy)
{
    (void)tab;
    if (page != m_drawPage) {                    // dragged onto another page: restart there
        m_drawPage = page;
        m_drawSX = m_drawCX = vx;
        m_drawSY = m_drawCY = vy;
        m_inkPts.clear();
    }
    m_drawCX = vx;
    m_drawCY = vy;
    if (m_tool == Tool::DrawInk)
        m_inkPts.push_back({ vx, vy });
}

void Shell::drawToolRelease(DocumentTab& tab, int page, float vx, float vy)
{
    m_drawing = false;
    if (!tab.document || page < 0)
        return;
    const float x0 = std::min(m_drawSX, vx), y0 = std::min(m_drawSY, vy);
    const float x1 = std::max(m_drawSX, vx), y1 = std::max(m_drawSY, vy);
    const Tool tool = m_tool;
    const int from = m_drawPage;
    const std::vector<std::array<float, 2>> ink = m_inkPts;
    m_inkPts.clear();
    if (tool == Tool::FreeText && x1 - x0 < 8.0f && y1 - y0 < 8.0f)
        return;                                  // a click, not a box: nothing to place
    if (tool == Tool::Measure) {
        if (isMultiClickMeasure(m_measureKind))
            return;                                   // accumulated clicks finish in drawToolPress
        if (m_measureSnapOn && tab.document) {
            const float radius = 10.0f / std::max(tab.zoom, 0.01f);
            const auto snapped = snapToMeasureTarget(*tab.document, from, vx, vy, radius);
            vx = snapped[0];
            vy = snapped[1];
        }
        Document::MeasureSpec ms;
        ms.kind = m_measureKind;
        ms.scaleX = m_measureNum;
        ms.scaleY = m_measureY;
        ms.scaleDenominator = m_measureDen;
        ms.areaFactor = m_measureAreaFactor;
        ms.ratioNumerator = m_measureDen > 0.0 ? m_measureNum : 1.0;
        ms.ratioDenominator = m_measureDen > 0.0 ? m_measureDen : 1.0;
        ms.unit = util::wideToUtf8(m_measureUnit.empty() ? L"pt" : m_measureUnit);
        if (ms.kind == Document::MeasureKind::Distance)
            ms.points = { { m_drawSX, m_drawSY }, { vx, vy } };
        else
            ms.points = { { std::min(m_drawSX, vx), std::min(m_drawSY, vy) },
                          { std::max(m_drawSX, vx), std::min(m_drawSY, vy) },
                          { std::max(m_drawSX, vx), std::max(m_drawSY, vy) },
                          { std::min(m_drawSX, vx), std::max(m_drawSY, vy) } };
        if (applyPageEdit(tab, "Add measurement", Document::Right::Annotate,
                          [from, ms](Document& doc) { doc.addMeasurement(from, ms); }))
            toast(L"Measurement added. View > Measurements > Measurement info lists it.");
        rebuildTabModel(tab);
        return;
    }
    if (tool == Tool::AddField) {
        if (x1 - x0 < 4.0f || y1 - y0 < 4.0f) {
            toast(L"Drag a rectangle on the page to place the field.");
            return;
        }
        const Document::FieldKind fk = m_pendingFieldKind;
        std::string fname = util::wideToUtf8(m_pendingFieldName);
        std::vector<std::string> fopts;
        {
            const std::wstring& src = m_pendingFieldOptions;
            std::wstring cur;
            const auto flush = [&]() {
                size_t a = 0, b = cur.size();
                while (a < b && cur[a] == L' ') ++a;
                while (b > a && cur[b - 1] == L' ') --b;
                if (b > a)
                    fopts.push_back(util::wideToUtf8(cur.substr(a, b - a)));
                cur.clear();
            };
            for (const wchar_t c : src) {
                if (c == L',') flush();
                else cur += c;
            }
            flush();
        }
        if (applyPageEdit(tab, "Add form field", Document::Right::Modify,
                          [from, x0, y0, x1, y1, fk, fname, fopts](Document& doc) {
                              std::string name = fname;
                              if (name.empty()) {
                                  int n = 1;
                                  for (;;) {
                                      name = "field" + std::to_string(n);
                                      bool used = false;
                                      for (const auto& d : doc.fieldDetails())
                                          if (d.name == name) { used = true; break; }
                                      if (!used) break;
                                      ++n;
                                  }
                              }
                              doc.addField(from, std::array<float, 4>{ x0, y0, x1, y1 }, fk, name, fopts);
                          }))
            toast(L"Form field added.");
        rebuildTabModel(tab);
        return;
    }
    const std::array<float, 3> col{ m_markupColor[0], m_markupColor[1], m_markupColor[2] };
    const std::string stampText = util::wideToUtf8(m_stampName.empty() ? L"Approved" : m_stampName);
    applyPageEdit(tab, "Draw annotation", Document::Right::Annotate, [tool, from, x0, y0, x1, y1, ink, col, stampText](Document& doc) {
        Document::AnnotSpec spec;
        switch (tool) {
        case Tool::DrawRect:  spec.kind = Document::AnnotKind::Square; break;
        case Tool::DrawOval:  spec.kind = Document::AnnotKind::Circle; break;
        case Tool::DrawLine:  spec.kind = Document::AnnotKind::Line; break;
        case Tool::DrawArrow: spec.kind = Document::AnnotKind::Arrow; break;
        case Tool::DrawInk:   spec.kind = Document::AnnotKind::Ink; break;
        case Tool::FreeText:  spec.kind = Document::AnnotKind::FreeText; spec.fontSize = 12.0; break;
        case Tool::Cloud:     spec.kind = Document::AnnotKind::Cloud; break;
        case Tool::Stamp: {
            // A stamp lands centred on the drag, at a fixed readable size, clamped to the page.
            spec.kind = Document::AnnotKind::Stamp;
            spec.contents = stampText;
            spec.name = stampText;
            const auto pb = doc.pageBounds(from);
            const float wdt = 120.0f, hgt = 40.0f;
            const float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
            const float maxX = std::max(static_cast<float>(pb.x0), static_cast<float>(pb.x1) - wdt);
            const float maxY = std::max(static_cast<float>(pb.y0), static_cast<float>(pb.y1) - hgt);
            spec.x0 = std::clamp(cx - wdt * 0.5f, static_cast<float>(pb.x0), maxX);
            spec.y0 = std::clamp(cy - hgt * 0.5f, static_cast<float>(pb.y0), maxY);
            spec.x1 = spec.x0 + wdt;
            spec.y1 = spec.y0 + hgt;
            break;
        }
        default: return;
        }
        if (tool != Tool::Stamp) {
            spec.x0 = x0; spec.y0 = y0; spec.x1 = x1; spec.y1 = y1;
        }
        spec.color[0] = col[0]; spec.color[1] = col[1]; spec.color[2] = col[2];
        spec.hasColor = true;
        if (tool == Tool::DrawLine || tool == Tool::DrawArrow)
            spec.points = { { x0, y0 }, { x1, y1 } };
        else if (tool == Tool::DrawInk) {
            spec.points = ink;
            if (spec.points.size() < 2)
                spec.points = { { x0, y0 }, { x1, y1 } };
        }
        doc.addAnnotation(from, spec);
    });
    rebuildTabModel(tab);
}

// ---- right panel --------------------------------------------------------------------------

void Shell::drawRightPanel()
{
    Ui& ui = *m_ui;
    const float w = Ui::width(m_rightPanelRect);
    ui.fill(m_rightPanelRect, m_theme.panelBg);
    ui.fill(Ui::rect(m_rightPanelRect.left, m_rightPanelRect.top, 1, Ui::height(m_rightPanelRect)), m_theme.border);

    // Splitter.
    const D2D_RECT_F splitter = Ui::rect(m_rightPanelRect.left - 3, m_rightPanelRect.top, 7, Ui::height(m_rightPanelRect));
    if (m_input.pressed && ui.interactive(splitter)) {
        m_draggingPanelSplit = true;
        m_input.pressed = false;
    }
    if (m_input.released)
        m_draggingPanelSplit = false;
    if (m_draggingPanelSplit) {
        m_rightPanelWidth = std::clamp(m_width - m_input.x, 280.0f, 520.0f);
        if (m_rightPanelWidth <= 284.0f)
            m_rightPanelOpen = false;
    }

    // Header: title + count + close.
    DocumentTab* tab = activeTab();
    const int count = m_rightPanel == RightPanelKind::Comments ? static_cast<int>(tab->annotations.size())
                   : m_rightPanel == RightPanelKind::Bookmarks ? static_cast<int>(tab->outline.size())
                   : m_rightPanel == RightPanelKind::Fields ? static_cast<int>(tab->fields.size())
                   : m_rightPanel == RightPanelKind::Layers ? static_cast<int>(tab->layers.size())
                   : m_rightPanel == RightPanelKind::Tags ? static_cast<int>(tab->tags.size())
                   : m_rightPanel == RightPanelKind::Models3d ? static_cast<int>(tab->models3d.size()) : 0;
    const D2D_RECT_F title = Ui::rect(m_rightPanelRect.left + 16, m_rightPanelRect.top + 12, w - 64, 26);
    ui.text(panelTitle(m_rightPanel), title, 13.0f, m_theme.text, true);
    if (count > 0) {
        const float tw = m_graphics.measureText(panelTitle(m_rightPanel), m_graphics.textFormat(13.0f, true, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER));
        const D2D_RECT_F badge = Ui::rect(title.left + tw + 8, title.top + 4, 30, 18);
        ui.fill(badge, m_theme.badgeBg, 9.0f);
        ui.text(std::to_wstring(count).c_str(), badge, 11.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    const D2D_RECT_F close = Ui::rect(m_rightPanelRect.right - 36, m_rightPanelRect.top + 10, 26, 26);
    if (ui.iconButton("panelx", "x", close, m_theme.textSecondary, false, 16.0f, 4.0f))
        m_rightPanelOpen = false;
    // Annotation actions (pdfcraft annot): add a note on the current page, flatten, XFDF
    // export/import, the comment summary.
    if (m_rightPanel == RightPanelKind::Comments) {
        const float bw2 = 26.0f;
        float bx = m_rightPanelRect.right - 36 - 8 - bw2 * 5;
        const std::pair<const char*, const char*> acts[] = {
            { "annadd", "plus" }, { "annsummary", "list" }, { "annexport", "file-down" },
            { "annimport", "file-input" }, { "annflatten", "layers" },
        };
        for (const auto& [id, icon] : acts) {
            const D2D_RECT_F b = Ui::rect(bx, m_rightPanelRect.top + 10, bw2, bw2);
            if (ui.iconButton(id, icon, b, m_theme.textSecondary, false, 14.0f, 4.0f)) {
                DocumentTab* t2 = activeTab();
                if (t2 && t2->document) {
                    const std::string sid = id;
                    if (sid == "annadd") {
                        if (t2->page >= 0) {
                            const auto bnds = t2->document->pageBounds(t2->page);
                            openAnnotNoteDialog(t2->page, bnds.x0 + bnds.width() * 0.5f, bnds.y0 + bnds.height() * 0.5f);
                        }
                    } else if (sid == "annflatten") {
                        if (applyPageEdit(*t2, "Flatten annotations", Document::Right::Modify,
                                          [](Document& doc) { doc.flattenAnnotations(); }))
                            rebuildTabModel(*t2);
                    } else if (sid == "annsummary") {
                        toast(util::fromUtf8(t2->document->annotationsSummaryText()));
                    } else if (sid == "annexport") {
                        std::wstring dest;
                        if (pickSavePath(dest, L"Export annotations", L"*.xfdf", L"xfdf")) {
                            const std::string xfdf = t2->document->exportAnnotationsXfdf();
                            if (writeAllBytes(dest, std::vector<uint8_t>(xfdf.begin(), xfdf.end())))
                                toast(util::format(L"Exported annotations to %s", util::fileNamePart(dest).c_str()));
                            else
                                toast(L"Could not write that file.");
                        }
                    } else if (sid == "annimport") {
                        std::wstring path;
                        if (pickFileAny(path, L"Import annotations (XFDF)")) {
                            std::vector<uint8_t> bytes;
                            if (readAllBytes(path, bytes)) {
                                const std::string xfdf(bytes.begin(), bytes.end());
                                int added = 0;
                                applyPageEdit(*t2, "Import annotations", Document::Right::Annotate,
                                              [&](Document& doc) { added = doc.importAnnotationsXfdf(xfdf); });
                                toast(util::format(L"Imported %d annotation%s.", added, added == 1 ? L"" : L"s"));
                                rebuildTabModel(*t2);
                            } else
                                toast(L"Could not read that file.");
                        }
                    }
                }
            }
            bx += bw2 + 4;
        }
    }

    const float bodyTop = title.bottom + 10.0f;
    const D2D_RECT_F body = Ui::rect(m_rightPanelRect.left, bodyTop, w, m_rightPanelRect.bottom - bodyTop);
    switch (m_rightPanel) {
    case RightPanelKind::Comments: {
        // Grouped by page: "Page 1" header with the page label at the right.
        // Refs for the per-row actions come from annotationDetails(), same document order.
        const std::vector<Document::AnnotDetail> details = tab->document->annotationDetails();
        float contentH = 0.0f;
        int lastPage = -1;
        std::vector<float> rowHeights;
        for (const AnnotationInfo& a : tab->annotations) {
            if (a.page != lastPage) {
                contentH += 32.0f;
                lastPage = a.page;
            }
            const float h = 44.0f + (a.contents.empty() ? 0.0f : std::min(60.0f, std::ceil(static_cast<float>(a.contents.size()) / 42.0f) * 18.0f));
            rowHeights.push_back(h);
            contentH += h;
        }
        m_rightPanelScroll = std::clamp(m_rightPanelScroll, 0.0f, std::max(0.0f, contentH - Ui::height(body)));
        m_rightPanelScroll -= ui.wheelOver(body);
        m_rightPanelScroll = std::clamp(m_rightPanelScroll, 0.0f, std::max(0.0f, contentH - Ui::height(body)));
        ui.pushClip(body);
        float y = body.top - m_rightPanelScroll;
        lastPage = -1;
        size_t r = 0;
        for (const AnnotationInfo& a : tab->annotations) {
            if (a.page != lastPage) {
                const D2D_RECT_F head = Ui::rect(m_rightPanelRect.left + 16, y, w - 32, 32);
                ui.text(util::format(L"Page %d", a.page + 1).c_str(), head, 12.0f, m_theme.text, true);
                ui.text(std::to_wstring(a.page + 1).c_str(), Ui::rect(head.right - 40, y, 40, 32), 11.0f, m_theme.textTertiary, false, DWRITE_TEXT_ALIGNMENT_TRAILING);
                ui.fill(Ui::rect(head.left, head.bottom - 1, Ui::width(head), 1), m_theme.border);
                y += 32.0f;
                lastPage = a.page;
            }
            const float h = rowHeights[r++];
            const D2D_RECT_F row = Ui::rect(m_rightPanelRect.left + 8, y, w - 16, h);
            const std::string id = "annot:" + std::to_string(a.page) + ":" + std::to_string(r);
            if (ui.listRow(id.c_str(), row, false))
                goToPage(a.page);
            const D2D_RECT_F iconRect = Ui::rect(row.left + 8, row.top + 4, 24, 24);
            Colour tint = rgb(0xE88A1A);
            if (a.hasColor) {
                tint = Colour{ a.color[0], a.color[1], a.color[2], 1.0f };
                // Keep the glyph readable: tint the tile lightly, icon in the tint.
                tint = Colour{ a.color[0], a.color[1], a.color[2], 0.18f };
            }
            ui.fill(iconRect, tint, 12.0f);
            ui.icon(annotationIcon(a.type), iconRect, m_theme.textSecondary, 13.0f);
            const D2D_RECT_F nameRect = Ui::rect(iconRect.right + 8, row.top + 2, Ui::width(row) - 44, 18);
            ui.text(util::fromUtf8(a.author.empty() ? "Unknown" : a.author).c_str(), nameRect, 12.0f, m_theme.text, true);
            std::wstring meta = util::fromUtf8(annotationKind(a.type));
            if (a.modified > 0) {
                char buf[32] = {};
                const std::time_t t = a.modified;
                std::tm tm{};
                localtime_s(&tm, &t);
                std::strftime(buf, sizeof buf, " · %Y-%m-%d %H:%M", &tm);
                meta += util::fromUtf8(buf);
            }
            ui.text(meta.c_str(), Ui::rect(nameRect.left, row.top + 19, Ui::width(nameRect), 16), 10.5f, m_theme.textSecondary);
            if (!a.contents.empty())
                ui.text(util::fromUtf8(a.contents).c_str(), Ui::rect(nameRect.left, row.top + 36, Ui::width(nameRect) - 104, h - 36), 12.0f, m_theme.text,
                        false, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);
            if (r > 0 && r - 1 < details.size()) {   // r counts rows shown so far; details line up by index
                const Document::AnnotRef ref = details[r - 1].ref;
                const D2D_RECT_F rep = Ui::rect(row.right - 102, row.top + 3, 24, 24);
                if (ui.iconButton(("annrep" + std::to_string(r)).c_str(), "message-circle-reply", rep, m_theme.textSecondary, false, 13.0f, 3.0f))
                    openAnnotNoteDialog(ref, true);
                const D2D_RECT_F edt = Ui::rect(row.right - 76, row.top + 3, 24, 24);
                if (ui.iconButton(("annedit" + std::to_string(r)).c_str(), "pencil", edt, m_theme.textSecondary, false, 13.0f, 3.0f))
                    openAnnotNoteDialog(ref, false);
                const D2D_RECT_F prop = Ui::rect(row.right - 50, row.top + 3, 24, 24);
                if (ui.iconButton(("annprop" + std::to_string(r)).c_str(), "settings-2", prop, m_theme.textSecondary, false, 13.0f, 3.0f))
                    openAnnotProps(ref);   // prefilled comment properties (build 51)
                const D2D_RECT_F del = Ui::rect(row.right - 24, row.top + 3, 24, 24);
                if (ui.iconButton(("anndel" + std::to_string(r)).c_str(), "trash-2", del, m_theme.textSecondary, false, 13.0f, 3.0f)) {
                    applyPageEdit(*tab, "Delete comment", Document::Right::Annotate,
                                  [ref](Document& doc) { doc.deleteAnnotation(ref); });
                    rebuildTabModel(*tab);
                }
            }
            y += h;
        }
        ui.popClip();
        ui.endScroll(body, contentH, m_rightPanelScroll);
        break;
    }
    case RightPanelKind::Pages:
        drawThumbnailsPanel(*tab, body, w);
        break;
    case RightPanelKind::Bookmarks: {
        // Add / rename / delete go through the engine (addBookmark / renameBookmark / deleteBookmark);
        // paths come from bookmarks(), in the same listing order as tab->outline.
        const std::vector<Bookmark> bms = tab->document->bookmarks();
        const D2D_RECT_F addB = Ui::rect(m_rightPanelRect.right - 64, m_rightPanelRect.top + 10, 26, 26);
        if (ui.iconButton("bmadd", "plus", addB, m_theme.textSecondary, false, 15.0f, 4.0f)) {
            m_bmPath.clear();
            m_dialog.field1.clear();
            openDialog(DialogKind::BookmarkTitle);
        }
        float contentH = 0.0f;
        contentH = 32.0f * static_cast<float>(tab->outline.size());
        m_rightPanelScroll = std::clamp(m_rightPanelScroll, 0.0f, std::max(0.0f, contentH - Ui::height(body)));
        m_rightPanelScroll -= ui.wheelOver(body);
        m_rightPanelScroll = std::clamp(m_rightPanelScroll, 0.0f, std::max(0.0f, contentH - Ui::height(body)));
        ui.pushClip(body);
        float y = body.top - m_rightPanelScroll;
        int index = 0;
        for (const OutlineEntry& e : tab->outline) {
            const D2D_RECT_F row = Ui::rect(m_rightPanelRect.left + 8 + static_cast<float>(e.depth) * 16.0f, y, w - 16 - static_cast<float>(e.depth) * 16.0f, 32);
            const std::string id = "bm:" + std::to_string(index);
            if (ui.listRow(id.c_str(), row, false) && e.page >= 0)
                goToPage(e.page);
            ui.icon(e.open ? "chevron-down" : "chevron-right", Ui::rect(row.left + 2, row.top, 20, 32), m_theme.textTertiary, 14.0f);
            ui.text(util::fromUtf8(e.title).c_str(), Ui::rect(row.left + 26, row.top, Ui::width(row) - 88, 32), 13.0f, m_theme.text, e.bold);
            if (index < static_cast<int>(bms.size())) {
                const D2D_RECT_F ren = Ui::rect(row.right - 56, row.top + 3, 24, 26);
                if (ui.iconButton(("bmren" + std::to_string(index)).c_str(), "pencil", ren, m_theme.textSecondary, false, 13.0f, 3.0f)) {
                    m_bmPath = bms[static_cast<size_t>(index)].path;
                    m_dialog.field1 = util::fromUtf8(bms[static_cast<size_t>(index)].title);
                    // Bookmark properties (build 44), prefilled from the panel entry.
                    m_bmBold = e.bold;
                    m_bmItalic = e.italic;
                    m_bmOpen = e.open;
                    m_bmPage = e.page >= 0 ? std::to_wstring(e.page + 1) : L"";
                    m_bmColor.clear();
                    if (e.hasColor) {
                        auto hex2 = [](float v) {
                            const int n = static_cast<int>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
                            const wchar_t* digits = L"0123456789ABCDEF";
                            std::wstring s;
                            s += digits[(n >> 4) & 0xF];
                            s += digits[n & 0xF];
                            return s;
                        };
                        m_bmColor = hex2(e.color[0]) + hex2(e.color[1]) + hex2(e.color[2]);
                    }
                    openDialog(DialogKind::BookmarkTitle);
                }
                const D2D_RECT_F del = Ui::rect(row.right - 30, row.top + 3, 24, 26);
                if (ui.iconButton(("bmdel" + std::to_string(index)).c_str(), "trash-2", del, m_theme.textSecondary, false, 13.0f, 3.0f)) {
                    const std::vector<int> path = bms[static_cast<size_t>(index)].path;
                    applyPageEdit(*tab, "Delete bookmark", Document::Right::Assemble,
                                  [path](Document& doc) { doc.deleteBookmark(path); });
                    rebuildTabModel(*tab);
                }
            }
            ++index;
            y += 32.0f;
        }
        ui.popClip();
        ui.endScroll(body, contentH, m_rightPanelScroll);
        break;
    }
    case RightPanelKind::Fields: {
        const D2D_RECT_F detect = Ui::rect(m_rightPanelRect.left + 16, body.top + 4, w - 32, 28);
        if (ui.textButton("fielddetect", L"Detect form fields", detect, 12.0f, true)) {
            if (applyPageEdit(*tab, "Detect form fields", Document::Right::Modify,
                              [](Document& doc) { doc.detectFormFields(); }))
                rebuildTabModel(*tab);
        }
        float contentH = 0.0f;
        contentH = 36.0f * static_cast<float>(tab->fields.size()) + 36.0f;
        m_rightPanelScroll = std::clamp(m_rightPanelScroll, 0.0f, std::max(0.0f, contentH - Ui::height(body)));
        m_rightPanelScroll -= ui.wheelOver(body);
        m_rightPanelScroll = std::clamp(m_rightPanelScroll, 0.0f, std::max(0.0f, contentH - Ui::height(body)));
        ui.pushClip(body);
        float y = body.top + 36.0f - m_rightPanelScroll;
        int index = 0;
        for (const FieldInfo& f : tab->fields) {
            const D2D_RECT_F row = Ui::rect(m_rightPanelRect.left + 8, y, w - 16, 36);
            const std::string id = "field:" + std::to_string(index++);
            if (ui.listRow(id.c_str(), row, false) && f.page >= 0)
                goToPage(f.page);
            ui.icon(fieldIcon(f.type), Ui::rect(row.left + 6, row.top, 24, 36), hueColor(Hue::Purple), 16.0f);
            ui.text(util::fromUtf8(f.label.empty() ? f.name : f.label).c_str(), Ui::rect(row.left + 34, row.top, (Ui::width(row) - 40) * 0.55f, 36), 12.5f, m_theme.text);
            ui.text(util::fromUtf8(f.value).c_str(), Ui::rect(row.left + 34 + (Ui::width(row) - 40) * 0.55f, row.top, (Ui::width(row) - 40) * 0.45f, 36), 12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_TRAILING);
            y += 36.0f;
        }
        ui.popClip();
        ui.endScroll(body, contentH, m_rightPanelScroll);
        break;
    }
    case RightPanelKind::Layers: {
        // Layer authoring (build 43): the /Order tree with eye toggles (view state, as
        // before), lock toggles, and structural edits addressed by OCG object number.
        // A selected comment can be put on a layer from its row (annot /OC).
        if (tab->selLayerUi >= static_cast<int>(tab->layers.size()))
            tab->selLayerUi = -1;
        const bool hasAnnotSel = tab->document && m_selAnnot.page >= 0 && m_selAnnotTab >= 0 &&
                                 m_selAnnotTab < static_cast<int>(m_tabs.size()) &&
                                 &m_tabs[static_cast<size_t>(m_selAnnotTab)] == tab;
        const std::pair<int, int> annotLayer = hasAnnotSel ? tab->document->annotationLayer(m_selAnnot)
                                                           : std::pair<int, int>{ 0, 0 };
        auto selectedLayer = [&]() -> const LayerInfo* {
            if (tab->selLayerUi < 0 || tab->selLayerUi >= static_cast<int>(tab->layers.size()))
                return nullptr;
            const LayerInfo& l = tab->layers[static_cast<size_t>(tab->selLayerUi)];
            return l.header || l.ocgNum < 0 ? nullptr : &l;
        };

        float top = body.top;
        // Toolbar: new / rename / delete the selected layer, then save-as-default.
        const D2D_RECT_F newB = Ui::rect(m_rightPanelRect.left + 10, top, 26, 26);
        if (ui.iconButton("layernew", "plus", newB, m_theme.textSecondary, false, 15.0f, 4.0f)) {
            m_layerEditIsNew = true;
            m_layerEditVisible = true;
            m_layerEditNum = -1;
            m_layerEditGen = 0;
            m_dialog.field1.clear();
            openDialog(DialogKind::LayerEdit);
        }
        const D2D_RECT_F renB = Ui::rect(newB.right + 4, top, 26, 26);
        if (ui.iconButton("layerren", "pencil", renB, m_theme.textSecondary, false, 14.0f, 4.0f)) {
            if (const LayerInfo* l = selectedLayer()) {
                m_layerEditIsNew = false;
                m_layerEditNum = l->ocgNum;
                m_layerEditGen = l->ocgGen;
                m_dialog.field1 = util::fromUtf8(l->name);
                openDialog(DialogKind::LayerEdit);
            } else {
                toast(L"Select a layer first.");
            }
        }
        const D2D_RECT_F delB = Ui::rect(renB.right + 4, top, 26, 26);
        if (ui.iconButton("layerdel", "trash-2", delB, m_theme.textSecondary, false, 14.0f, 4.0f)) {
            if (const LayerInfo* l = selectedLayer()) {
                const std::string name = l->name;
                const int num = l->ocgNum, gen = l->ocgGen;
                tab->selLayerUi = -1;
                if (applyPageEdit(*tab, "Delete layer", Document::Right::Modify,
                                  [num, gen](Document& doc) { doc.deleteLayer(num, gen); }))
                    toast(util::format(L"Layer \u201C%s\u201D deleted (Ctrl+Z to undo).",
                                       util::fromUtf8(name).c_str()).c_str());
            } else {
                toast(L"Select a layer first.");
            }
        }
        if (ui.textButton("layerdefault", L"Save visibility as default",
                          Ui::rect(m_rightPanelRect.right - 196, top, 186, 26), 11.5f, true)) {
            if (applyPageEdit(*tab, "Change layer defaults", Document::Right::Modify,
                              [](Document& doc) { doc.setLayerDefaultState(); }))
                toast(L"Current visibility is now the document default.");
        }
        top += 32.0f;
        if (hasAnnotSel) {
            ui.text(annotLayer.first > 0 ? L"Selected comment: click another layer to move it there."
                                         : L"Selected comment: click a layer to put it there.",
                    Ui::rect(m_rightPanelRect.left + 10, top + 2, m_rightPanelRect.right - 20, 20),
                    11.0f, m_theme.textSecondary);
            top += 24.0f;
        }

        const D2D_RECT_F listArea = Ui::rect(body.left, top, w, body.bottom - top);
        float contentH = 0.0f;
        for (const LayerInfo& l : tab->layers)
            contentH += l.header ? 24.0f : 32.0f;
        m_rightPanelScroll = std::clamp(m_rightPanelScroll, 0.0f, std::max(0.0f, contentH - Ui::height(listArea)));
        m_rightPanelScroll -= ui.wheelOver(listArea);
        m_rightPanelScroll = std::clamp(m_rightPanelScroll, 0.0f, std::max(0.0f, contentH - Ui::height(listArea)));
        ui.pushClip(listArea);
        float ly = listArea.top - m_rightPanelScroll;
        for (size_t i = 0; i < tab->layers.size(); ++i) {
            const LayerInfo& l = tab->layers[i];
            const float indent = std::min(6, std::max(0, l.depth)) * 14.0f;
            if (l.header) {
                ui.text(util::fromUtf8(l.uiName.empty() ? l.name : l.uiName).c_str(),
                        Ui::rect(m_rightPanelRect.left + 12 + indent, ly, w - 24 - indent, 24),
                        11.5f, m_theme.textSecondary, true);
                ly += 24.0f;
                continue;
            }
            const D2D_RECT_F row = Ui::rect(m_rightPanelRect.left + 6, ly, w - 12, 32);
            const std::string id = "layer:" + std::to_string(i);
            const bool isSel = static_cast<int>(i) == tab->selLayerUi;
            const bool onThis = annotLayer.first > 0 && annotLayer.first == l.ocgNum;
            if (ui.listRow(id.c_str(), row, isSel)) {
                tab->selLayerUi = static_cast<int>(i);
                if (l.ocgNum >= 0 && !l.locked) {
                    tab->layers[i].visible = !tab->layers[i].visible;
                    // A view choice, not an edit (pdfcraft layers.rs): no unsaved mark.
                    if (tab->document)
                        tab->document->setLayerVisible(static_cast<int>(i), tab->layers[i].visible);
                    invalidate();
                } else if (l.locked) {
                    toast(L"This layer is locked (unlock it with the lock button).");
                }
            }
            const D2D_RECT_F box = Ui::rect(row.left + 8 + indent, row.top + 8, 16, 16);
            const bool checked = l.visible;
            ui.stroke(box, checked ? m_theme.accent : m_theme.textSecondary, 1.5f, 4.0f);
            if (checked)
                ui.icon("check", box, m_theme.accent, 12.0f);
            const float textX = row.left + 32 + indent;
            float textW = row.right - textX - 34.0f;
            if (hasAnnotSel && l.ocgNum >= 0)
                textW -= 28.0f;
            ui.text(util::fromUtf8(l.uiName.empty() ? l.name : l.uiName).c_str(),
                    Ui::rect(textX, row.top, textW, 32), 13.0f,
                    onThis ? m_theme.accent : m_theme.text, onThis);
            if (l.ocgNum >= 0) {
                const D2D_RECT_F lockB = Ui::rect(row.right - 30, row.top + 3, 24, 26);
                if (ui.iconButton(("layerlock" + std::to_string(i)).c_str(), l.locked ? "lock" : "lock-open",
                                  lockB, l.locked ? m_theme.accent : m_theme.textSecondary, false, 13.0f, 3.0f)) {
                    const int num = l.ocgNum, gen = l.ocgGen;
                    const bool nowLocked = !l.locked;
                    applyPageEdit(*tab, nowLocked ? "Lock layer" : "Unlock layer", Document::Right::Modify,
                                  [num, gen, nowLocked](Document& doc) { doc.setLayerLocked(num, gen, nowLocked); });
                }
            }
            if (hasAnnotSel && l.ocgNum >= 0) {
                const D2D_RECT_F putB = Ui::rect(row.right - 58, row.top + 3, 24, 26);
                if (ui.iconButton(("layerput" + std::to_string(i)).c_str(), onThis ? "check" : "move-right",
                                  putB, onThis ? m_theme.accent : m_theme.textSecondary, false, 13.0f, 3.0f)) {
                    const Document::AnnotRef ref = m_selAnnot;
                    const int num = l.ocgNum, gen = l.ocgGen;
                    const std::string layerName = l.name;   // applyPageEdit rebuilds tab->layers
                    if (onThis) {
                        applyPageEdit(*tab, "Remove comment from layer", Document::Right::Annotate,
                                      [ref](Document& doc) { doc.setAnnotationLayer(ref, -1, 0); });
                    } else if (applyPageEdit(*tab, "Put comment on layer", Document::Right::Annotate,
                                             [ref, num, gen](Document& doc) { doc.setAnnotationLayer(ref, num, gen); })) {
                        toast(util::format(L"Comment put on layer \u201C%s\u201D.",
                                           util::fromUtf8(layerName).c_str()).c_str());
                    }
                }
            }
            ly += 32.0f;
        }
        if (tab->layers.empty())
            ui.text(L"No layers in this document yet \u2014 use + to add one.",
                    Ui::rect(m_rightPanelRect.left + 12, listArea.top + 6, w - 24, 40),
                    12.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING,
                    DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);
        ui.popClip();
        ui.endScroll(listArea, contentH, m_rightPanelScroll);
        break;
    }
    case RightPanelKind::Attachments: {
        // The /Names /EmbeddedFiles tree (engine attachments / attachmentContents / deleteAttachment).
        const std::vector<AttachmentInfo> atts = tab->document->attachments();
        const D2D_RECT_F addB = Ui::rect(m_rightPanelRect.right - 64, m_rightPanelRect.top + 10, 26, 26);
        if (ui.iconButton("attadd", "plus", addB, m_theme.textSecondary, false, 15.0f, 4.0f))
            attachFileFromDisk();
        float contentH = 40.0f * static_cast<float>(atts.size());
        m_rightPanelScroll = std::clamp(m_rightPanelScroll, 0.0f, std::max(0.0f, contentH - Ui::height(body)));
        m_rightPanelScroll -= ui.wheelOver(body);
        m_rightPanelScroll = std::clamp(m_rightPanelScroll, 0.0f, std::max(0.0f, contentH - Ui::height(body)));
        ui.pushClip(body);
        float y = body.top - m_rightPanelScroll;
        int index = 0;
        for (const AttachmentInfo& a : atts) {
            const D2D_RECT_F row = Ui::rect(m_rightPanelRect.left + 8, y, w - 16, 40);
            const std::string id = "att:" + std::to_string(index);
            ui.icon("paperclip", Ui::rect(row.left + 8, row.top + 4, 22, 32), hueColor(Hue::Blue), 15.0f);
            ui.text(util::fromUtf8(a.name).c_str(), Ui::rect(row.left + 34, row.top, Ui::width(row) - 100, 20), 12.5f, m_theme.text, true);
            std::wstring meta = a.size >= 0 ? util::format(L"%d KB", static_cast<int>(a.size / 1024)) : std::wstring(L"");
            if (!a.mimeType.empty())
                meta = (meta.empty() ? L"" : meta + L" · ") + util::fromUtf8(a.mimeType);
            ui.text(meta.c_str(), Ui::rect(row.left + 34, row.top + 19, Ui::width(row) - 100, 16), 10.5f, m_theme.textSecondary);
            const D2D_RECT_F descB = Ui::rect(row.right - 86, row.top + 7, 24, 26);
            if (ui.iconButton(("attdesc" + std::to_string(index)).c_str(), "info", descB, m_theme.textSecondary, false, 13.0f, 3.0f)) {
                m_attKey = util::fromUtf8(a.key);
                openDialog(DialogKind::AttachmentDesc);   // clears field1 ...
                m_dialog.field1 = util::fromUtf8(a.description);   // ... so pre-fill after opening
            }
            const D2D_RECT_F save = Ui::rect(row.right - 58, row.top + 7, 24, 26);
            if (ui.iconButton(("attsave" + std::to_string(index)).c_str(), "file-down", save, m_theme.textSecondary, false, 13.0f, 3.0f)) {
                const std::string key = a.key;
                std::wstring dest;
                if (pickSavePath(dest, L"Save attachment", L"*.*", nullptr)) {
                    try {
                        const std::vector<uint8_t> bytes = tab->document->attachmentContents(key);
                        if (writeAllBytes(dest, bytes))
                            toast(util::format(L"Saved %s", util::fileNamePart(dest).c_str()));
                        else
                            toast(L"Could not write that file.");
                    } catch (...) {
                        toast(L"Could not read the attachment.");
                    }
                }
            }
            const D2D_RECT_F del = Ui::rect(row.right - 30, row.top + 7, 24, 26);
            if (ui.iconButton(("attdel" + std::to_string(index)).c_str(), "trash-2", del, m_theme.textSecondary, false, 13.0f, 3.0f)) {
                const std::string key = a.key;
                applyPageEdit(*tab, "Delete attachment", Document::Right::Assemble,
                              [key](Document& doc) { doc.deleteAttachment(key); });
            }
            ++index;
            y += 40.0f;
        }
        if (atts.empty())
            ui.text(L"No attachments. Use + to attach a file.", Ui::rect(m_rightPanelRect.left + 16, body.top, w - 32, 24), 12.0f, m_theme.textTertiary);
        ui.popClip();
        ui.endScroll(body, contentH, m_rightPanelScroll);
        break;
    }
    case RightPanelKind::Tags: {
        // The structure tree (build 48): the tab's tag cache as indented rows;
        // the filter keeps matches and their ancestors; a click selects the tag
        // and jumps to its page. The pencil on the selected row edits /S + /T.
        const D2D_RECT_F filterRect = Ui::rect(m_rightPanelRect.left + 12, body.top + 4, w - 24, 28);
        ui.textField("tagfilter", filterRect, tab->tagFilter, L"Find a tag");
        const std::vector<Document::TagEntry>& tags = tab->tags;
        const D2D_RECT_F listBody = Ui::rect(body.left, filterRect.bottom + 8, Ui::width(body), body.bottom - filterRect.bottom - 8);
        if (tags.empty()) {
            ui.text(L"This document has no tag structure.", Ui::rect(filterRect.left, filterRect.bottom + 16, w - 24, 44), 12.5f, m_theme.textSecondary);
            break;
        }
        // Visible rows: all, or the filter matches plus their ancestors.
        std::vector<int> visible;
        if (tab->tagFilter.empty()) {
            for (int i = 0; i < static_cast<int>(tags.size()); ++i)
                visible.push_back(i);
        } else {
            const std::wstring needle = util::lower(tab->tagFilter);
            std::vector<int> parent(tags.size(), -1);
            std::vector<int> stack;
            for (int i = 0; i < static_cast<int>(tags.size()); ++i) {
                while (!stack.empty() && tags[static_cast<size_t>(stack.back())].depth >= tags[static_cast<size_t>(i)].depth)
                    stack.pop_back();
                parent[static_cast<size_t>(i)] = stack.empty() ? -1 : stack.back();
                stack.push_back(i);
            }
            std::vector<char> keep(tags.size(), 0);
            for (int i = 0; i < static_cast<int>(tags.size()); ++i) {
                const std::wstring hay = util::lower(util::fromUtf8(tags[static_cast<size_t>(i)].type + " " + tags[static_cast<size_t>(i)].title));
                if (hay.find(needle) != std::wstring::npos)
                    for (int j = i; j >= 0 && !keep[static_cast<size_t>(j)]; j = parent[static_cast<size_t>(j)])
                        keep[static_cast<size_t>(j)] = 1;
            }
            for (int i = 0; i < static_cast<int>(tags.size()); ++i)
                if (keep[static_cast<size_t>(i)])
                    visible.push_back(i);
        }
        if (visible.empty()) {
            ui.text(L"No tags match.", Ui::rect(filterRect.left, filterRect.bottom + 16, w - 24, 24), 12.5f, m_theme.textSecondary);
            break;
        }
        const bool truncated = tags.size() >= 1000;   // walkStruct's cap
        const float contentH = 32.0f * static_cast<float>(visible.size()) + (truncated ? 24.0f : 0.0f);
        m_rightPanelScroll = std::clamp(m_rightPanelScroll, 0.0f, std::max(0.0f, contentH - Ui::height(listBody)));
        m_rightPanelScroll -= ui.wheelOver(body);
        m_rightPanelScroll = std::clamp(m_rightPanelScroll, 0.0f, std::max(0.0f, contentH - Ui::height(listBody)));
        ui.pushClip(listBody);
        float y = listBody.top - m_rightPanelScroll;
        for (int idx : visible) {
            const Document::TagEntry& e = tags[static_cast<size_t>(idx)];
            const bool selected = tab->tagSel == idx;
            const D2D_RECT_F row = Ui::rect(m_rightPanelRect.left + 8 + static_cast<float>(e.depth) * 16.0f, y, w - 16 - static_cast<float>(e.depth) * 16.0f, 32);
            const std::string id = "tag:" + std::to_string(idx);
            if (ui.listRow(id.c_str(), row, selected)) {
                tab->tagSel = idx;
                if (e.page >= 0)
                    goToPage(e.page);
            }
            std::string label = e.type;
            if (!e.title.empty())
                label += " - " + e.title;
            const float rightPad = selected ? 36.0f : 8.0f;
            ui.text(util::fromUtf8(label).c_str(), Ui::rect(row.left + 6, row.top, Ui::width(row) - rightPad - 58, 32), 13.0f, m_theme.text);
            if (e.page >= 0 && e.page < static_cast<int>(tab->labels.size()))
                ui.text(util::fromUtf8(tab->labels[static_cast<size_t>(e.page)]).c_str(),
                        Ui::rect(row.right - rightPad - 52, row.top, 52, 32), 11.5f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_TRAILING);
            if (selected) {
                const D2D_RECT_F ren = Ui::rect(row.right - 30, row.top + 3, 24, 26);
                if (ui.iconButton(("tagren" + std::to_string(idx)).c_str(), "pencil", ren, m_theme.textSecondary, false, 13.0f, 3.0f)) {
                    m_tagEditIndex = idx;
                    m_dialog.field1 = util::fromUtf8(e.type);
                    m_dialog.field2 = util::fromUtf8(e.title);
                    openDialog(DialogKind::TagEdit);
                }
            }
            y += 32.0f;
        }
        if (truncated)
            ui.text(L"\u2026and more (first 1000 shown)", Ui::rect(m_rightPanelRect.left + 12, y + 4, w - 24, 20), 11.5f, m_theme.textSecondary);
        ui.popClip();
        break;
    }
    case RightPanelKind::Models3d: {
        // The document's 3D models (build 50; pdfcraft's model3d list): page,
        // name and format per annotation; a click jumps to the page, the save
        // button extracts the U3D/PRC stream to a file. MuPDF does not render
        // 3D, so the page shows the annotation's appearance (if any) as usual.
        const std::vector<Document::Annot3dInfo>& models = tab->models3d;
        if (models.empty()) {
            ui.text(L"No 3D annotations in this document.", Ui::rect(m_rightPanelRect.left + 12, body.top + 2, w - 24, 44), 12.5f, m_theme.textSecondary);
            break;
        }
        const float contentH = 44.0f * static_cast<float>(models.size());
        m_rightPanelScroll = std::clamp(m_rightPanelScroll, 0.0f, std::max(0.0f, contentH - Ui::height(body)));
        m_rightPanelScroll -= ui.wheelOver(body);
        m_rightPanelScroll = std::clamp(m_rightPanelScroll, 0.0f, std::max(0.0f, contentH - Ui::height(body)));
        ui.pushClip(body);
        float y = body.top - m_rightPanelScroll;
        for (int i = 0; i < static_cast<int>(models.size()); ++i) {
            const Document::Annot3dInfo& m = models[static_cast<size_t>(i)];
            const D2D_RECT_F row = Ui::rect(m_rightPanelRect.left + 8, y, w - 16, 44);
            if (ui.listRow(("mdl:" + std::to_string(i)).c_str(), row, false))
                goToPage(m.page);
            const std::wstring title = m.name.empty() ? L"3D model" : util::fromUtf8(m.name);
            ui.text(title.c_str(), Ui::rect(row.left + 6, row.top + 3, Ui::width(row) - 44, 18), 13.0f, m_theme.text);
            std::wstring sub = util::format(L"Page %d", m.page + 1);
            if (!m.kind.empty())
                sub += std::wstring(L" \u00B7 ") + util::fromUtf8(m.kind);
            sub += util::format(L" \u00B7 %lld KB", static_cast<long long>(m.streamBytes / 1024));
            ui.text(sub.c_str(), Ui::rect(row.left + 6, row.top + 22, Ui::width(row) - 44, 16), 11.5f, m_theme.textSecondary);
            const D2D_RECT_F saveBtn = Ui::rect(row.right - 30, row.top + 9, 24, 26);
            if (ui.iconButton(("mdlsave" + std::to_string(i)).c_str(), "save", saveBtn, m_theme.textSecondary, false, 13.0f, 3.0f))
                extractModel3dRow(*tab, i);
            y += 44.0f;
        }
        ui.popClip();
        break;
    }
    case RightPanelKind::Signatures: {
        // Engine signatures() / validateSignatures().
        const std::vector<Document::SignatureInfo> sigs = tab->document->signatures();
        const D2D_RECT_F val = Ui::rect(m_rightPanelRect.left + 16, body.top + 4, w - 32, 28);
        if (ui.textButton("sigvalidate", L"Validate all signatures", val, 12.0f, true)) {
            if (tab->document) {
                const std::vector<std::string> lines = tab->document->validateSignatures();
                if (lines.empty())
                    toast(L"No signature fields in this document.");
                else {
                    std::wstring msg;
                    for (const std::string& l : lines) {
                        if (!msg.empty())
                            msg += L"\n";
                        msg += util::fromUtf8(l);
                    }
                    toast(msg);
                }
            }
        }
        float contentH = 40.0f * static_cast<float>(sigs.size()) + 36.0f;
        m_rightPanelScroll = std::clamp(m_rightPanelScroll, 0.0f, std::max(0.0f, contentH - Ui::height(body)));
        m_rightPanelScroll -= ui.wheelOver(body);
        m_rightPanelScroll = std::clamp(m_rightPanelScroll, 0.0f, std::max(0.0f, contentH - Ui::height(body)));
        ui.pushClip(body);
        float y = body.top + 36.0f - m_rightPanelScroll;
        if (sigs.empty())
            ui.text(L"No signature fields.", Ui::rect(m_rightPanelRect.left + 16, y, w - 32, 24), 12.0f, m_theme.textTertiary);
        for (const Document::SignatureInfo& s : sigs) {
            const D2D_RECT_F row = Ui::rect(m_rightPanelRect.left + 8, y, w - 16, 40);
            ui.icon(s.isSigned ? "badge-check" : "pen-line", Ui::rect(row.left + 8, row.top + 4, 22, 32),
                    s.isSigned ? hueColor(Hue::Teal) : m_theme.textSecondary, 15.0f);
            ui.text(util::fromUtf8(s.name).c_str(), Ui::rect(row.left + 34, row.top, Ui::width(row) - 44, 20), 12.5f, m_theme.text, true);
            std::wstring meta = util::format(L"Page %d · %s", s.page + 1, s.isSigned ? L"signed" : L"unsigned");
            if (s.isSigned && !s.signer.empty())
                meta += L" · " + util::fromUtf8(s.signer);
            ui.text(meta.c_str(), Ui::rect(row.left + 34, row.top + 19, Ui::width(row) - 44, 16), 10.5f, m_theme.textSecondary);
            y += 40.0f;
        }
        ui.popClip();
        ui.endScroll(body, contentH, m_rightPanelScroll);
        break;
    }
    default: {
        ui.text(L"Nothing to show for this document.", Ui::rect(m_rightPanelRect.left + 16, body.top, w - 32, 24), 12.0f, m_theme.textTertiary);
        break;
    }
    }
}

// ---- view rail ------------------------------------------------------------------------------

void Shell::drawViewRail()
{
    Ui& ui = *m_ui;
    ui.fill(m_rail, m_theme.panelBg);
    ui.fill(Ui::rect(m_railOnRight ? m_rail.left : m_rail.right - 1, m_rail.top, 1, Ui::height(m_rail)), m_theme.border);
    DocumentTab* tab = activeTab();
    if (!tab)
        return;
    const float cx = m_rail.left + kRailWidth * 0.5f;
    float y = m_rail.top + 12.0f;
    const float bw = 32.0f;

    // Page field: 40 x 28, then the "label/number" caption below when the label differs.
    const D2D_RECT_F pageField = Ui::rect(cx - 20, y, 40, 28);
    m_pageFieldRect = pageField;
    m_pageInputDirty = ui.isFocused("page");
    if (m_pageInputDirty)
        ui.fill(pageField, m_theme.fieldBg, 6.0f), ui.stroke(pageField, m_theme.textSecondary, 1.0f, 6.0f);
    else
        ui.fill(pageField, m_theme.fieldBg, 6.0f);
    const bool submitted = ui.textField("page", pageField, m_pageInput, L"1");
    if (submitted) {
        int value = 0;
        if (swscanf_s(m_pageInput.c_str(), L"%d", &value) == 1 && value >= 1)
            goToPage(value - 1);
        else {
            // Try a page label ("iv", "A-3").
            for (size_t i = 0; i < tab->labels.size(); ++i)
                if (tab->labels[i] == util::wideToUtf8(m_pageInput)) {
                    goToPage(static_cast<int>(i));
                    break;
                }
        }
        m_pageInputDirty = false;
        m_ui->blur();
    }
    y += 30.0f;
    // The caption under the field (pdfcraft chrome.rs `page_position`): the page's number and the
    // count only when the field shows a label of its own; otherwise the count alone.
    const int pageCount = std::max(0, tab->document->pageCount());
    const std::string label = tab->document->pageLabel(tab->page);
    const std::wstring position = (label.empty() || label == std::to_string(tab->page + 1) || tab->page >= pageCount)
                                      ? std::to_wstring(pageCount)
                                      : std::to_wstring(tab->page + 1) + L"/" + std::to_wstring(pageCount);
    ui.text(position.c_str(), Ui::rect(m_rail.left + 4, y, kRailWidth - 8, 16), 11.0f, m_theme.textSecondary, false, DWRITE_TEXT_ALIGNMENT_CENTER);
    y += 16.0f;
    y += 4.0f;
    auto railButton = [&](const char* id, const char* icon, CommandId cmd, bool selected = false) {
        const D2D_RECT_F r = Ui::rect(cx - bw * 0.5f, y, bw, bw);
        if (ui.iconButton(id, icon, r, m_theme.text, selected, kIconBar, 6.0f))
            runCommand(cmd);
        y += bw + 2.0f;
    };
    railButton("railprevview", "chevron-left", CommandId::ViewPreviousView);
    railButton("railnextview", "chevron-right", CommandId::ViewNextView);
    railButton("railprevpage", "chevron-up", CommandId::ViewPreviousPage);
    railButton("railnextpage", "chevron-down", CommandId::ViewNextPage);
    // Zoom field: "80 %".
    const D2D_RECT_F zoomField = Ui::rect(cx - 23, y, 46, 28);      // "140%" must fit without an ellipsis
    m_zoomFieldRect = zoomField;
    if (!ui.isFocused("zoom"))
        m_zoomInput = util::format(L"%.0f%%", std::round(m_zoomPercent));
    ui.fill(zoomField, m_theme.fieldBg, 6.0f);
    if (ui.textField("zoom", zoomField, m_zoomInput, L"100%")) {
        float value = 0;
        if (swscanf_s(m_zoomInput.c_str(), L"%f", &value) == 1 && value > 0)
            setZoomPercent(value);
        m_ui->blur();
    }
    y += 30.0f;
    railButton("railzoomin", "zoom-in", CommandId::ViewZoomIn);
    railButton("railzoomout", "zoom-out", CommandId::ViewZoomOut);
    // Toggle fit (pdfcraft `view.fit_toggle`): Fit to width / Zoom to page level.
    railButton("railfit", "maximize-2", CommandId::ViewFitToggle);
    railButton("railrotate", "rotate-cw", CommandId::ViewRotateCw);
    // Page display menu.
    {
        const D2D_RECT_F r = Ui::rect(cx - bw * 0.5f, y, bw, bw);
        m_displayButtonRect = r;
        const bool open = m_popup.has_value() && m_popup->menuIndex == 100;
        if (open)
            ui.fill(r, m_theme.pressed, 6.0f);
        const char* iconName = tab->display == layout::Display::Single ? "file-text" : "columns-2";
        if (ui.iconButton("raildisplay", iconName, r, m_theme.text, open, kIconBar, 6.0f))
            openDisplayMenu();
        y += bw + 2.0f;
    }
    // The rail's button names the side it moves the rail to (pdfcraft view_rail.rs); the side is
    // kept in the settings.
    if (ui.iconButton("railside", m_railOnRight ? "panel-left" : "panel-right", Ui::rect(cx - bw * 0.5f, y, bw, bw), m_theme.text, false, kIconBar, 6.0f)) {
        m_railOnRight = !m_railOnRight;
        m_settings.railOnRight = m_railOnRight;
        settingsChanged();
    }
}

// ---- page geometry helpers ------------------------------------------------------------------

D2D_RECT_F Shell::pageRectOf(const DocumentTab& tab, int page) const
{
    // The page's rect of the frame's layout (content points) moved by the scroll offset.
    const int count = tab.placed.count();
    if (count == 0)
        return Ui::rect(m_pageArea.left, m_pageArea.top, 0.0f, 0.0f);
    page = std::clamp(page, 0, count - 1);
    const layout::Rect& r = tab.placed.rects[static_cast<size_t>(page)];
    return Ui::rect(m_pageArea.left - tab.scrollX + static_cast<float>(r.x0), m_pageArea.top - tab.scrollY + static_cast<float>(r.y0),
                    static_cast<float>(r.width()), static_cast<float>(r.height()));
}

int Shell::pageUnder(const DocumentTab& tab, float x, float y, D2D_RECT_F& rect) const
{
    // The page whose shown part contains the point, content coordinates (layout.rs `page_at`,
    // through `TextSelectTool::page_at`); the canvas around and between pages is no page.
    if (x < m_pageArea.left || x >= m_pageArea.right || y < m_pageArea.top || y >= m_pageArea.bottom)
        return -1;
    const int page = tab.placed.empty() ? -1
        : layout::pageAt(tab.placed, static_cast<double>(x) - m_pageArea.left + tab.scrollX, static_cast<double>(y) - m_pageArea.top + tab.scrollY);
    if (page < 0)
        return -1;
    rect = pageRectOf(tab, page);
    return page;
}

PageMap Shell::pageMapFor(const DocumentTab& tab, int page, const D2D_RECT_F& screen) const
{
    PageMap m;
    m.screen = screen;
    const geom::PageRect b = tab.document->pageBounds(page);
    m.viewW = std::max(1.0f, b.width());
    m.viewH = std::max(1.0f, b.height());
    int rotation = tab.rotation % 360;
    if (rotation < 0)
        rotation += 360;
    m.rotation = rotation;
    const bool quarter = rotation == 90 || rotation == 270;
    m.scale = Ui::width(screen) / (quarter ? m.viewH : m.viewW);
    return m;
}

// ---- Pages panel: thumbnails ----------------------------------------------------------------

void Shell::drawThumbnailsPanel(DocumentTab& tab, const D2D_RECT_F& body, float w)
{
    Ui& ui = *m_ui;
    const int count = tab.document->pageCount();
    const float tw = std::clamp(w - 48.0f, 80.0f, 200.0f);
    const float x = m_rightPanelRect.left + (w - tw) * 0.5f;
    // A thumbnail is `tw` wide and as tall as the page's own proportions make it.
    const auto thumbHeight = [&](int p) {
        const geom::PageRect b = tab.document->pageBounds(p);
        return tw * std::max(1.0f, b.height()) / std::max(1.0f, b.width());
    };
    float contentH = 16.0f;
    for (int p = 0; p < count; ++p)
        contentH += thumbHeight(p) + 30.0f;
    const float maxScroll = std::max(0.0f, contentH - Ui::height(body));
    m_rightPanelScroll = std::clamp(m_rightPanelScroll - ui.wheelOver(body), 0.0f, maxScroll);
    ui.pushClip(body);
    float y = body.top + 8.0f - m_rightPanelScroll;
    for (int p = 0; p < count; ++p) {
        const float th = thumbHeight(p);
        const float rowH = th + 30.0f;
        if (y + rowH >= body.top && y <= body.bottom) {
            const bool current = p == tab.page;
            const std::string id = "thumb:" + std::to_string(p);
            const bool clickedRow = ui.listRow(id.c_str(), Ui::rect(m_rightPanelRect.left + 8, y, w - 16, rowH), current);
            const D2D_RECT_F r = Ui::rect(x, y + 4, tw, th);
            ui.shadow(r, 1.0f);
            ui.fill(r, m_theme.paper);
            try {
                const geom::PageRect b = tab.document->pageBounds(p);
                const double ppp = static_cast<double>(tw) * m_scale / std::max(1.0f, b.width());
                if (ID2D1Bitmap1* bmp = m_thumbs.get(m_graphics.dc(), *tab.document, p, ppp))
                    m_graphics.dc()->DrawBitmap(bmp, &r, 1.0f, D2D1_INTERPOLATION_MODE_LINEAR, nullptr, nullptr);
            } catch (const std::exception&) {
                // The page box alone stands in for a page that fails to render.
            }
            const std::string label = tab.document->pageLabel(p);
            const std::wstring text = util::fromUtf8(label.empty() ? std::to_string(p + 1) : label);
            ui.text(text.c_str(), Ui::rect(x, y + th + 6, tw, 18), 11.0f, current ? m_theme.text : m_theme.textSecondary, current);
            if (clickedRow && !current)
                goToPage(p);
        }
        y += rowH;
    }
    ui.popClip();
    ui.endScroll(body, contentH, m_rightPanelScroll);
}

// ---- inline add-text box (pdfcraft edit: text drawn into the page content) -----------------------
// Click with the Edit-text tool on empty page: a thin-bordered box appears at the point and
// takes the typed text; Enter or a click elsewhere commits it (Document::addTextBox wraps and
// draws it into the page's content stream). While it is being typed the box can be dragged
// anywhere on the page.

void Shell::beginTextBox(int page, float vx, float vy)
{
    m_tbActive = true;
    m_tbMoving = false;
    m_tbPage = page;
    m_tbAX = vx;
    m_tbAY = vy;
    m_tbW = 160.0f;
    m_tbH = 24.0f;
    m_tbText.clear();
    m_tbRect = D2D_RECT_F{};
    invalidate();
}

void Shell::commitTextBox(bool handToSelect)
{
    if (!m_tbActive)
        return;
    m_tbActive = false;
    m_tbMoving = false;
    DocumentTab* tab = activeTab();
    const int page = m_tbPage;
    const float ax = m_tbAX, ay = m_tbAY, w = m_tbW, h = m_tbH;
    const std::string text = util::wideToUtf8(m_tbText);
    m_tbText.clear();
    if (!tab || !tab->document || page < 0 || text.empty())
        return;
    // A FreeText annotation, not page content (build 51): like a Word text box,
    // it stays movable, resizable, editable and deletable after Enter - never
    // burned into the page. Enter also selects it and hands back the Select
    // tool, so it can be dragged at once (the user's issue 4).
    Document::AnnotRef created{ page, -1 };
    m_keepAnnotSel = true;
    const bool ok = applyPageEdit(*tab, "Add text box", Document::Right::Annotate,
                                  [&created, page, ax, ay, w, h, text](Document& doc) {
        Document::AnnotSpec spec;
        spec.kind = Document::AnnotKind::FreeText;
        spec.x0 = ax; spec.y0 = ay; spec.x1 = ax + w; spec.y1 = ay + h;
        spec.contents = text;
        spec.fontSize = 12.0;
        spec.color[0] = spec.color[1] = spec.color[2] = 0.0f;   // black, as the box showed
        spec.hasColor = true;
        created = doc.addAnnotation(page, spec);
    });
    m_keepAnnotSel = false;
    rebuildTabModel(*tab);
    if (ok && created.index >= 0) {
        m_selAnnot = created;
        m_selAnnotTab = m_active;
        m_selAnnotX0 = ax; m_selAnnotY0 = ay; m_selAnnotX1 = ax + w; m_selAnnotY1 = ay + h;
        m_annotLiveX0 = m_selAnnotX0; m_annotLiveY0 = m_selAnnotY0;
        m_annotLiveX1 = m_selAnnotX1; m_annotLiveY1 = m_selAnnotY1;
        if (handToSelect)
            m_tool = Tool::Select;
    }
    invalidate();
}

void Shell::drawTextBoxEditor()
{
    Ui& ui = *m_ui;
    if (!m_tbActive)
        return;
    DocumentTab* tab = activeTab();
    if (!tab || !tab->document || m_tbPage < 0 || m_tbPage >= tab->document->pageCount()) {
        m_tbActive = false;
        return;
    }
    const float size = 12.0f;
    m_tbW = std::max(160.0f, (m_tbText.empty() ? 0.0f : textWidth(ui.graphics(), m_tbText.c_str(), size)) + 16.0f);
    m_tbH = size * 1.25f + 10.0f;
    const PageMap map = pageMapFor(*tab, m_tbPage, pageRectOf(*tab, m_tbPage));
    const D2D_RECT_F r = viewRectToScreen(map, m_tbAX, m_tbAY, m_tbAX + m_tbW, m_tbAY + m_tbH);
    m_tbRect = r;
    ui.fill(r, ui::rgb(0xFFFFFF, 0.85f), 2.0f);
    ui.stroke(r, m_theme.accent, 1.0f, 2.0f);        // thin border while typing; gone once committed
    if (!m_ui->isFocused("textboxedit"))
        m_ui->focus("textboxedit");
    const bool enter = ui.textField("textboxedit", Ui::rect(r.left + 6, r.top + 3, Ui::width(r) - 12, Ui::height(r) - 6),
                                     m_tbText, L"Type text\u2026");
    if (enter)
        commitTextBox(true);   // Enter: select the box and hand back the Select tool
}

} // namespace pdfbin
