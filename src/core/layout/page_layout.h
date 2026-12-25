// Page layout: how the pages of a document are placed on the canvas (pdfcraft port).
//
// Port of craft-libs `crates/pages/src/layout.rs` (`place_pages`, `page_at`, `fit_scale`,
// `shown_row`, `spread_first`, `turned_row`, the sane_* guards and the spacing / options types),
// of the row helpers of `crates/pages/src/ui/view.rs` (`row_rect`, `shown_most`, `centre_row`,
// `spread_fit_scale`, `offset_range`, `Placed::y_range`), and of the ZoomLadder rungs of
// `crates/behavior/src/canvas/zoom.rs`. Portable core: no Win32, no D2D.
//
// Coordinates: content points (screen points at the shown scale), origin at the top-left of the
// scrolled content, y down. A page's rect is `page points × scale`.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace pdfbin::layout {

// Screen points per page point at 100 % (96 dpi over the PDF's 72).
inline constexpr double SCREEN_POINTS_PER_POINT = 96.0 / 72.0;
// The zoom range the layout works in (8 % to 6400 %), as pdfcraft's.
inline constexpr double ZOOM_MIN = 0.08;
inline constexpr double ZOOM_MAX = 64.0;
// A page's size to use when the document reports none or nonsense.
inline constexpr double FALLBACK_PAGE = 72.0;
// A layout never fits a row into less than this many screen points.
inline constexpr double MIN_FIT_WIDTH = 100.0;
// How near the edge of a row (screen points) the view counts as at it.
inline constexpr double EDGE = 0.5;
// Two pages showing within this many screen points of each other tie (the topmost / current wins).
inline constexpr double PAGE_TIE = 0.5;
// A zoom within 0.1 % of a ladder rung counts as on it.
inline constexpr double RUNG_TOLERANCE_UP = 1.001;
inline constexpr double RUNG_TOLERANCE_DOWN = 0.999;

// ---- types --------------------------------------------------------------------------------

struct Size {
    double width = 0.0;
    double height = 0.0;
};

struct Rect {
    double x0 = 0.0, y0 = 0.0, x1 = 0.0, y1 = 0.0;

    double width() const noexcept { return x1 - x0; }
    double height() const noexcept { return y1 - y0; }
    bool contains(double x, double y) const noexcept { return x >= x0 && x < x1 && y >= y0 && y < y1; }
    static Rect unite(Rect a, Rect b) noexcept
    {
        return Rect{ std::min(a.x0, b.x0), std::min(a.y0, b.y0), std::max(a.x1, b.x1), std::max(a.y1, b.y1) };
    }
    Rect translated(double dx, double dy) const noexcept { return Rect{ x0 + dx, y0 + dy, x1 + dx, y1 + dy }; }
};

/// `[first, end)` of a row's pages.
struct Row {
    int first = 0;
    int end = 0;   // exclusive
    bool operator==(const Row& o) const noexcept { return first == o.first && end == o.end; }
    bool contains(int page) const noexcept { return page >= first && page < end; }
};

/// Single pages one under another, two-page spreads (rows of two), or columns (WordCraft's).
enum class Display : uint8_t { Single, TwoUp, Columns };

/// What a fit shows: the page's width across the view, the whole page, its height, or a fixed zoom.
enum class Fit : uint8_t { None, Width, Page, Height };

/// The layout choices of a view.
struct LayoutOptions {
    Display display = Display::Single;
    bool cover = false;          // TwoUp: the first page stands alone, as a cover
    bool continuous = true;      // every page scrolls past; off shows one row at a time
    bool pageGaps = true;        // separate pages with a gap (and a shadow)
    double markup = 0.0;         // room for margin marks, page points (Columns)
    int minColumns = 1;          // Columns display only
    // PDFbin's standing requirement (build 10): the first row starts flush with the top of the
    // content, where pdfcraft keeps `margin` above it. The margin still ends the content.
    bool flushTop = false;
};

/// The spacing of a page layout, screen points.
struct PageSpacing {
    double gap = 14.0;           // between pages, and between rows (unused with page gaps off)
    double margin = 28.0;        // above the first and below the last row
    double side = 70.0;          // kept clear at each side
};

/// The pages placed on the canvas: `rects[page]`, the content size (at least the viewport), the
/// pages per row, and the visible band of each page (from its top, screen points).
struct PlacedLayout {
    std::vector<Rect> rects;
    Size size;
    int columns = 1;
    std::vector<std::pair<double, double>> bands;

    int count() const noexcept { return static_cast<int>(rects.size()); }
    bool empty() const noexcept { return rects.empty(); }
    // The union of the row's page rects (an empty rect at the origin for no page).
    Rect rowRect(Row row) const noexcept;
    // The union of the row's visible bands.
    Rect rowBandRect(Row row) const noexcept;
};

/// What a view `viewport` can scroll to over a layout: the offsets it may take on each axis
/// (view.rs `Placed::y_range` and `offset_range` over `Placed::doc`): a row that fits the view
/// sits centred, otherwise the offsets run over the scroll area.
struct ScrollRange {
    double x0 = 0.0, x1 = 0.0;
    double y0 = 0.0, y1 = 0.0;
};

// ---- guards (layout.rs sane_*) ------------------------------------------------------------

inline double saneDim(double v) noexcept
{
    return (std::isfinite(v) && v >= 1.0) ? v : FALLBACK_PAGE;
}

inline double saneScale(double v) noexcept
{
    if (!std::isfinite(v))
        return SCREEN_POINTS_PER_POINT;
    return std::clamp(v, ZOOM_MIN * SCREEN_POINTS_PER_POINT, ZOOM_MAX * SCREEN_POINTS_PER_POINT);
}

inline double saneExtent(double v) noexcept
{
    return std::isfinite(v) ? std::max(v, 0.0) : 0.0;
}

// ---- rows ---------------------------------------------------------------------------------

/// With a cover, page 0 is its own row and pages 1,2 / 3,4 … pair; without, 0,1 / 2,3 …
/// (layout.rs `spread_first`).
int spreadFirst(int page, bool cover) noexcept;

/// The pages a row shows around `current` (layout.rs `shown_row`), as `[first, end)`.
Row shownRow(int count, int current, const LayoutOptions& options) noexcept;

/// The first page of the row after (`forward`) or before `row`, or -1 past either end
/// (view.rs `turned_row`).
int turnedRow(int count, Row row, const LayoutOptions& options, bool forward) noexcept;

/// The page showing the most of its height in a view `[top, top + height)` (view.rs `shown_most`):
/// ties go to the topmost, and `current` keeps while it shows at least as much as the best or the
/// whole of it. -1 for no pages.
int shownMost(const PlacedLayout& layout, int current, double top, double height) noexcept;

// ---- placing -------------------------------------------------------------------------------

/// Place pages of `sizes` (page points) at `scale` screen points per page point in a viewport
/// `viewport` (layout.rs `place_pages`).
PlacedLayout placePages(const std::vector<Size>& sizes, double scale, Size viewport, const LayoutOptions& options,
                        const PageSpacing& spacing) noexcept;

/// The page whose shown part contains `(x, y)` (content points), or -1 (layout.rs `page_at`).
int pageAt(const PlacedLayout& layout, double x, double y) noexcept;

/// Centres the pages of `row` across a view `width` wide and makes the layout that wide when the
/// row fits it (view.rs `centre_row`).
void centreRow(PlacedLayout& layout, Row row, double width) noexcept;

/// The offsets a view `len` tall or wide may take over `[lo, hi]` (view.rs `offset_range`).
std::pair<double, double> offsetRange(double lo, double hi, double len) noexcept;

/// Where a view `viewport` over `layout` can scroll: the pages of `row` (all of them in a
/// continuous view, the current row otherwise) with `margin` above and below are the scroll area;
/// a row that fits the view's height sits centred (view.rs `Placed::doc` and `Placed::y_range`).
ScrollRange scrollRange(const PlacedLayout& layout, Row row, Size viewport, double margin) noexcept;

// ---- fitting ------------------------------------------------------------------------------

/// The scale that fits the pages into `viewport` by `fit` (layout.rs `fit_scale`): the largest
/// page is fitted, except in a non-continuous single-page view, where the current page is.
/// Width: `(width - 2 x side - gap x (n - 1)) / (page width x n)` with n the pages per row;
/// Page: the smaller of that and `(height - 2 x margin) / page height`; Height: the second alone.
/// `false` for `Fit::None` or no pages.
bool fitScale(const std::vector<Size>& sizes, Size viewport, Fit fit, const LayoutOptions& options,
              const PageSpacing& spacing, int current, double& out) noexcept;

/// The scale that fits the spread `spread` (its one or two pages' sizes) into `viewport` by `fit`,
/// as full screen fits the spread it shows: two pages side by side by their own widths, a page
/// alone keeping a spread's room (a cover keeps its blank slot) (view.rs `spread_fit_scale`).
/// `false` for no fit or no pages.
bool spreadFitScale(const std::vector<Size>& spread, Size viewport, Fit fit, const LayoutOptions& options,
                    const PageSpacing& spacing, double& out) noexcept;

// ---- zoom ladder (behavior/src/canvas/zoom.rs ZoomLadder) ----------------------------------

/// Zoom In / Zoom Out rungs (1 = 100 %), Photoshop's.
const std::array<double, 33>& zoomSteps() noexcept;

/// The next rung above (`dir` > 0) or below (`dir` < 0) `zoom` within [ZOOM_MIN, ZOOM_MAX]
/// (a zoom within 0.1 % of a rung counts as on it).
double zoomStep(double zoom, int dir) noexcept;

} // namespace pdfbin::layout
