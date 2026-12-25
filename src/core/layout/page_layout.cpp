// Page layout (pdfcraft port): see page_layout.h.
#include "core/layout/page_layout.h"

#include <algorithm>
#include <limits>

namespace pdfbin::layout {

namespace {

Rect rectAt(double x, double y, Size size) noexcept
{
    return Rect{ x, y, x + size.width, y + size.height };
}

// Pages as they show: sane sizes at the scale, rounded to whole points without gaps so that
// neighbouring edges share a pixel (layout.rs `place_pages`).
std::vector<Size> shownSizes(const std::vector<Size>& sizes, double scale, bool pageGaps) noexcept
{
    std::vector<Size> out;
    out.reserve(sizes.size());
    for (const Size& s : sizes) {
        Size screen{ saneDim(s.width) * scale, saneDim(s.height) * scale };
        if (!pageGaps) {
            screen.width = std::round(screen.width);
            screen.height = std::round(screen.height);
        }
        out.push_back(screen);
    }
    return out;
}

} // namespace

// ---- rows ---------------------------------------------------------------------------------

int spreadFirst(int page, bool cover) noexcept
{
    page = std::max(page, 0);
    // Rust: `page.saturating_sub((page + 1) % 2)`.
    return cover ? std::max(page - (page + 1) % 2, 0) : page - page % 2;
}

Row shownRow(int count, int current, const LayoutOptions& options) noexcept
{
    if (count <= 0)
        return Row{ 0, 0 };
    current = std::clamp(current, 0, count - 1);
    if (options.display == Display::TwoUp) {
        if (options.cover && current == 0)
            return Row{ 0, 1 };
        const int first = spreadFirst(current, options.cover);
        return Row{ first, std::min(first + 2, count) };
    }
    return Row{ current, current + 1 };
}

int turnedRow(int count, Row row, const LayoutOptions& options, bool forward) noexcept
{
    if (forward)
        return row.end < count ? row.end : -1;
    const int before = row.first - 1;
    return before >= 0 ? shownRow(count, before, options).first : -1;
}

int shownMost(const PlacedLayout& layout, int current, double top, double height) noexcept
{
    const int count = layout.count();
    if (count == 0)
        return -1;
    current = std::clamp(current, 0, count - 1);
    // (seen, whole) of a page's band in the view.
    const auto shown = [&](int page, double& whole) {
        const Rect& r = layout.rects[static_cast<size_t>(page)];
        const auto& band = layout.bands[static_cast<size_t>(page)];
        const double y0 = r.y0 + band.first, y1 = r.y0 + band.second;
        whole = y1 - y0;
        return std::max(0.0, std::min(y1, top + height) - std::max(y0, top));
    };
    int best = current;
    double bestSeen = -1.0;
    for (int page = 0; page < count; ++page) {
        double whole = 0.0;
        const double seen = shown(page, whole);
        if (seen > bestSeen + PAGE_TIE) {
            best = page;
            bestSeen = seen;
        }
    }
    double whole = 0.0;
    const double seen = shown(current, whole);
    if (seen >= bestSeen - PAGE_TIE || seen >= whole - PAGE_TIE)
        return current;
    return best;
}

// ---- placing -------------------------------------------------------------------------------

Rect PlacedLayout::rowRect(Row row) const noexcept
{
    Rect out{};
    bool any = false;
    for (int p = std::max(row.first, 0); p < row.end && p < count(); ++p) {
        const Rect& r = rects[static_cast<size_t>(p)];
        out = any ? Rect::unite(out, r) : r;
        any = true;
    }
    return out;
}

Rect PlacedLayout::rowBandRect(Row row) const noexcept
{
    Rect out{};
    bool any = false;
    for (int p = std::max(row.first, 0); p < row.end && p < count(); ++p) {
        const Rect& r = rects[static_cast<size_t>(p)];
        const auto& band = bands[static_cast<size_t>(p)];
        const Rect b{ r.x0, r.y0 + band.first, r.x1, r.y0 + band.second };
        out = any ? Rect::unite(out, b) : b;
        any = true;
    }
    return out;
}

PlacedLayout placePages(const std::vector<Size>& sizes, double scale, Size viewport, const LayoutOptions& options,
                        const PageSpacing& spacing) noexcept
{
    PlacedLayout out;
    scale = saneScale(scale);
    const double vw = saneExtent(viewport.width);
    const double vh = saneExtent(viewport.height);
    const double gap = options.pageGaps ? spacing.gap : 0.0;
    const std::vector<Size> shown = shownSizes(sizes, scale, options.pageGaps);
    const size_t n = shown.size();
    out.rects.reserve(n);
    double y = options.flushTop ? 0.0 : spacing.margin;
    int columns = 1;
    double contentW = 0.0;
    switch (options.display) {
    case Display::Single: {
        double widest = 0.0;
        for (const Size& s : shown)
            widest = std::max(widest, s.width);
        contentW = std::max(widest + 2.0 * spacing.side, vw);
        for (const Size& s : shown) {
            out.rects.push_back(rectAt(std::max((contentW - s.width) / 2.0, spacing.side), y, s));
            y += s.height + gap;
        }
        break;
    }
    case Display::TwoUp: {
        columns = n > 1 ? 2 : 1;
        // With a cover the first page is a row of its own; then the rest in pairs.
        const size_t first = options.cover && n > 0 ? 1 : 0;
        const auto rowWidth = [&](size_t begin, size_t end) {
            double w = 0.0;
            for (size_t i = begin; i < end; ++i)
                w += shown[i].width;
            return w + gap * static_cast<double>(end - begin - 1);
        };
        double widestRow = 0.0;
        if (options.cover && n > 0)
            widestRow = std::max(widestRow, rowWidth(0, 1));
        for (size_t begin = first; begin < n; begin += 2)
            widestRow = std::max(widestRow, rowWidth(begin, std::min(begin + 2, n)));
        contentW = std::max(widestRow + 2.0 * spacing.side, vw);
        int index = 0;
        const auto placeRow = [&](size_t begin, size_t end) {
            const double rw = rowWidth(begin, end);
            double rowH = 0.0;
            for (size_t i = begin; i < end; ++i)
                rowH = std::max(rowH, shown[i].height);
            double x = (options.cover && index == 0) ? std::max(contentW / 2.0 + gap / 2.0, spacing.side)
                                                     : std::max((contentW - rw) / 2.0, spacing.side);
            for (size_t i = begin; i < end; ++i) {
                out.rects.push_back(rectAt(x, y + (rowH - shown[i].height) / 2.0, shown[i]));
                x += shown[i].width + gap;
            }
            y += rowH + gap;
            ++index;
        };
        if (options.cover && n > 0)
            placeRow(0, 1);
        for (size_t begin = first; begin < n; begin += 2)
            placeRow(begin, std::min(begin + 2, n));
        break;
    }
    case Display::Columns: {
        // Rows of as many slots as fit, each slot as wide as the widest page plus the markup
        // area; a narrower page is centred in its slot.
        const double markup = std::isfinite(options.markup) ? std::max(options.markup, 0.0) : 0.0;
        double widest = 0.0;
        for (const Size& s : sizes)
            widest = std::max(widest, saneDim(s.width));
        const double slot = (widest + markup) * scale;
        const size_t fit = static_cast<size_t>(std::max(std::floor((vw - gap) / (slot + gap)), 1.0));
        columns = static_cast<int>(std::clamp<std::size_t>(std::max(fit, static_cast<size_t>(std::max(options.minColumns, 1))), 1, std::max(n, std::size_t{ 1 })));
        const size_t per = static_cast<size_t>(columns);
        const double rowW = static_cast<double>(columns) * slot + static_cast<double>(columns - 1) * gap;
        contentW = std::max(rowW + 2.0 * gap, vw);
        for (size_t begin = 0; begin < n; begin += per) {
            const size_t end = std::min(begin + per, n);
            double rowH = 0.0;
            for (size_t i = begin; i < end; ++i)
                rowH = std::max(rowH, shown[i].height);
            double x = (contentW - rowW) / 2.0;
            for (size_t i = begin; i < end; ++i) {
                const double centred = std::max((widest - saneDim(sizes[i].width)) * scale / 2.0, 0.0);
                out.rects.push_back(rectAt(x + centred, y, shown[i]));
                x += slot + gap;
            }
            y += rowH + gap;
        }
        break;
    }
    }
    const double bottom = out.rects.empty() ? 0.0 : y - gap + spacing.margin;
    out.bands.reserve(n);
    for (const Rect& r : out.rects)
        out.bands.emplace_back(0.0, r.height());
    out.columns = columns;
    out.size = Size{ contentW, std::max(bottom, vh) };
    return out;
}

int pageAt(const PlacedLayout& layout, double x, double y) noexcept
{
    const int count = layout.count();
    for (int p = 0; p < count; ++p) {
        const Rect& r = layout.rects[static_cast<size_t>(p)];
        const auto& band = layout.bands[static_cast<size_t>(p)];
        if (Rect{ r.x0, r.y0 + band.first, r.x1, r.y0 + band.second }.contains(x, y))
            return p;
    }
    return -1;
}

void centreRow(PlacedLayout& layout, Row row, double width) noexcept
{
    const Rect shown = layout.rowRect(row);
    if (!std::isfinite(width) || shown.width() <= 0.0 || shown.width() > width)
        return;
    const double dx = (width - shown.width()) / 2.0 - shown.x0;
    for (int p = std::max(row.first, 0); p < row.end && p < layout.count(); ++p)
        layout.rects[static_cast<size_t>(p)] = layout.rects[static_cast<size_t>(p)].translated(dx, 0.0);
    layout.size.width = std::max(layout.size.width, width);
}

std::pair<double, double> offsetRange(double lo, double hi, double len) noexcept
{
    const double spare = hi - lo - len;
    if (spare <= 0.0) {
        const double middle = lo + spare / 2.0;
        return { middle, middle };
    }
    return { lo, lo + spare };
}

ScrollRange scrollRange(const PlacedLayout& layout, Row row, Size viewport, double margin) noexcept
{
    ScrollRange out;
    const double vw = saneExtent(viewport.width);
    const double vh = saneExtent(viewport.height);
    // The pages that show (the whole document when continuous, else the current row) with the
    // margin above and below are the scroll area (view.rs `Placed::doc`); a row that fits the
    // view's height sits in its middle (`Placed::y_range`).
    const Rect pages = layout.rowBandRect(row);
    if (pages.height() <= vh) {
        const double middle = pages.y0 - (vh - pages.height()) / 2.0;
        out.y0 = out.y1 = middle;
    } else {
        const double docY0 = std::max(0.0, pages.y0 - margin);
        const double docY1 = pages.y1 + margin;
        const auto ys = offsetRange(docY0, docY1, vh);
        out.y0 = ys.first;
        out.y1 = ys.second;
    }
    const auto xs = offsetRange(0.0, layout.size.width, vw);
    out.x0 = xs.first;
    out.x1 = xs.second;
    return out;
}

// ---- fitting ------------------------------------------------------------------------------

bool fitScale(const std::vector<Size>& sizes, Size viewport, Fit fit, const LayoutOptions& options,
              const PageSpacing& spacing, int current, double& out) noexcept
{
    if (fit == Fit::None || sizes.empty())
        return false;
    const auto dims = [](const Size& s) { return Size{ saneDim(s.width), saneDim(s.height) }; };
    Size fitted{ 1.0, 1.0 };
    if (current >= 0 && current < static_cast<int>(sizes.size()) && options.display == Display::Single && !options.continuous) {
        fitted = dims(sizes[static_cast<size_t>(current)]);
    } else {
        for (const Size& s : sizes) {
            const Size d = dims(s);
            fitted.width = std::max(fitted.width, d.width);
            fitted.height = std::max(fitted.height, d.height);
        }
    }
    const double perRow = options.display == Display::TwoUp ? 2.0 : options.display == Display::Columns ? static_cast<double>(std::max(options.minColumns, 1)) : 1.0;
    const double gap = options.pageGaps ? spacing.gap : 0.0;
    const double available = std::max(saneExtent(viewport.width) - 2.0 * spacing.side, MIN_FIT_WIDTH);
    const double byWidth = (available - gap * (perRow - 1.0)) / ((fitted.width + std::max(options.markup, 0.0)) * perRow);
    const double byHeight = (saneExtent(viewport.height) - 2.0 * spacing.margin) / fitted.height;
    double scale = 0.0;
    switch (fit) {
    case Fit::Width: scale = byWidth; break;
    case Fit::Page: scale = std::min(byWidth, byHeight); break;
    case Fit::Height: scale = byHeight; break;
    case Fit::None: return false;
    }
    if (!std::isfinite(scale))
        return false;
    out = std::clamp(scale, ZOOM_MIN * SCREEN_POINTS_PER_POINT, ZOOM_MAX * SCREEN_POINTS_PER_POINT);
    return true;
}

bool spreadFitScale(const std::vector<Size>& spread, Size viewport, Fit fit, const LayoutOptions& options,
                    const PageSpacing& spacing, double& out) noexcept
{
    if (fit == Fit::None || spread.empty())
        return false;
    const auto dims = [](const Size& s) {
        return Size{ std::isfinite(s.width) && s.width > 0.0 ? s.width : 1.0, std::isfinite(s.height) && s.height > 0.0 ? s.height : 1.0 };
    };
    double width = 0.0, height = 0.0;
    if (spread.size() == 2) {
        width = dims(spread[0]).width + dims(spread[1]).width;
    } else {
        for (const Size& s : spread)
            width = std::max(width, dims(s).width);
        width *= 2.0;                         // a page alone keeps a spread's room
    }
    for (const Size& s : spread)
        height = std::max(height, dims(s).height);
    if (width <= 0.0 || height <= 0.0)
        return false;
    const double gap = options.pageGaps ? spacing.gap : 0.0;
    const double byWidth = std::max(saneExtent(viewport.width) - 2.0 * spacing.side - gap, 1.0) / (width + 2.0 * std::max(options.markup, 0.0));
    const double byHeight = std::max(saneExtent(viewport.height) - 2.0 * spacing.margin, 1.0) / height;
    double scale = 0.0;
    switch (fit) {
    case Fit::Width: scale = byWidth; break;
    case Fit::Height: scale = byHeight; break;
    default: scale = std::min(byWidth, byHeight); break;
    }
    if (!std::isfinite(scale))
        return false;
    out = std::clamp(scale, ZOOM_MIN * SCREEN_POINTS_PER_POINT, ZOOM_MAX * SCREEN_POINTS_PER_POINT);
    return true;
}

// ---- zoom ladder --------------------------------------------------------------------------

const std::array<double, 33>& zoomSteps() noexcept
{
    static const std::array<double, 33> steps{
        0.001, 0.002, 0.003, 0.004, 0.005, 0.007, 0.01, 0.015, 0.02, 0.03, 0.04, 0.05, 0.0625, 1.0 / 12.0, 0.125,
        1.0 / 6.0, 0.25, 1.0 / 3.0, 0.5, 2.0 / 3.0, 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 12.0, 16.0, 32.0, 64.0, 128.0,
    };
    return steps;
}

double zoomStep(double zoom, int dir) noexcept
{
    const double lo = ZOOM_MIN, hi = ZOOM_MAX;
    const double z = std::isfinite(zoom) ? std::clamp(zoom, lo, hi) : 1.0;
    double next = z;
    if (dir > 0) {
        next = hi;
        for (double s : zoomSteps()) {
            if (s > z * RUNG_TOLERANCE_UP) {
                next = s;
                break;
            }
        }
    } else {
        for (size_t i = zoomSteps().size(); i-- > 0;) {
            const double s = zoomSteps()[i];
            if (s < z * RUNG_TOLERANCE_DOWN) {
                next = s;
                break;
            }
        }
    }
    return std::isfinite(next) ? std::clamp(next, lo, hi) : z;
}

} // namespace pdfbin::layout
