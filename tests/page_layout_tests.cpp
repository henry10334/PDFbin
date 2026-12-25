// PDFbin - tests of the page layout (port of craft-libs crates/pages/src/layout.rs and the row
// helpers of crates/pages/src/ui/view.rs). Run by geom_tests.cpp's main (the geom_tests
// project); returns the number of failed checks.
#include "core/layout/page_layout.h"
#include <cmath>
#include <cstdio>

namespace {

int g_failed = 0;

void check(bool ok, const char* what)
{
    std::printf("%s: %s\n", what, ok ? "ok" : "FAILED");
    if (!ok)
        ++g_failed;
}

bool near(double a, double b, double eps = 1e-6)
{
    return std::fabs(a - b) <= eps;
}

using pdfbin::layout::Display;
using pdfbin::layout::Fit;
using pdfbin::layout::LayoutOptions;
using pdfbin::layout::PageSpacing;
using pdfbin::layout::Rect;
using pdfbin::layout::Row;
using pdfbin::layout::Size;

// craft-libs layout_tests.rs: LETTER pages, these spacing values, a 1000 x 800 viewport.
const Size kLetter{ 612.0, 792.0 };
const Size kViewport{ 1000.0, 800.0 };
const PageSpacing kSpacing{ 14.0, 28.0, 10.0 };

} // namespace

int runPageLayoutTests()
{
    using namespace pdfbin::layout;
    std::printf("- page layout (craft-libs layout.rs / view.rs)\n");

    // ---- sane_* guards ------------------------------------------------------------------
    check(saneDim(0.0) == 72.0 && saneDim(-5.0) == 72.0 && saneDim(std::nan("")) == 72.0 && saneDim(50.0) == 50.0,
          "saneDim: non-finite or < 1 counts as 72");
    check(near(saneScale(1000.0), ZOOM_MAX * SCREEN_POINTS_PER_POINT) && near(saneScale(std::nan("")), SCREEN_POINTS_PER_POINT)
              && near(saneScale(1.0), 1.0), "saneScale: clamped to the zoom range, NaN to 100 %");
    check(saneExtent(-3.0) == 0.0 && saneExtent(std::nan("")) == 0.0 && saneExtent(5.0) == 5.0, "saneExtent");

    // ---- rows ---------------------------------------------------------------------------
    check(spreadFirst(0, true) == 0 && spreadFirst(1, true) == 1 && spreadFirst(2, true) == 1 && spreadFirst(3, true) == 3 && spreadFirst(4, true) == 3,
          "spreadFirst with a cover: 0, 1, 1, 3, 3 (the cover alone, then (1,2), (3,4))");
    check(spreadFirst(0, false) == 0 && spreadFirst(1, false) == 0 && spreadFirst(2, false) == 2 && spreadFirst(3, false) == 2,
          "spreadFirst without a cover: 0, 0, 2, 2");
    {
        LayoutOptions o;
        o.display = Display::TwoUp;
        o.cover = true;
        const Row rows[] = { shownRow(5, 0, o), shownRow(5, 1, o), shownRow(5, 2, o), shownRow(5, 3, o), shownRow(5, 4, o) };
        check(rows[0] == Row{ 0, 1 } && rows[1] == Row{ 1, 3 } && rows[2] == Row{ 1, 3 } && rows[3] == Row{ 3, 5 } && rows[4] == Row{ 3, 5 },
              "shownRow with a cover: [0,1) [1,3) [1,3) [3,5) [3,5)");
        o.cover = false;
        const Row plain[] = { shownRow(5, 0, o), shownRow(5, 1, o), shownRow(5, 2, o), shownRow(5, 3, o), shownRow(5, 4, o) };
        check(plain[0] == Row{ 0, 2 } && plain[1] == Row{ 0, 2 } && plain[2] == Row{ 2, 4 } && plain[3] == Row{ 2, 4 } && plain[4] == Row{ 4, 5 },
              "shownRow without a cover: [0,2) [0,2) [2,4) [2,4) [4,5)");
        check(shownRow(0, 0, o) == Row{ 0, 0 }, "shownRow of no pages is empty");
        LayoutOptions s;
        check(shownRow(5, 2, s) == Row{ 2, 3 } && shownRow(5, 9, s) == Row{ 4, 5 }, "shownRow single: the page itself, clamped");
    }
    {
        LayoutOptions o;
        o.display = Display::TwoUp;
        o.cover = true;
        check(turnedRow(5, Row{ 0, 1 }, o, true) == 1 && turnedRow(5, Row{ 1, 3 }, o, true) == 3 && turnedRow(5, Row{ 3, 5 }, o, true) == -1,
              "turnedRow forward with a cover: cover to page 1, then 3, past the end -1");
        check(turnedRow(5, Row{ 1, 3 }, o, false) == 0 && turnedRow(5, Row{ 3, 5 }, o, false) == 1 && turnedRow(5, Row{ 0, 1 }, o, false) == -1,
              "turnedRow back with a cover: to the cover, to the first spread, past the start -1");
        o.cover = false;
        check(turnedRow(5, Row{ 0, 2 }, o, false) == -1 && turnedRow(5, Row{ 2, 4 }, o, false) == 0 && turnedRow(5, Row{ 4, 5 }, o, false) == 2,
              "turnedRow back without a cover");
    }

    // ---- placing: single column ---------------------------------------------------------
    {
        LayoutOptions o;
        const std::vector<Size> sizes{ Size{ 100, 200 }, Size{ 100, 200 }, Size{ 100, 200 } };
        const PlacedLayout laid = placePages(sizes, 1.0, kViewport, o, kSpacing);
        check(laid.count() == 3 && laid.columns == 1, "single: three pages, one column");
        check(laid.rects[0].x0 == 450.0 && laid.rects[0].y0 == 28.0 && laid.rects[0].x1 == 550.0 && laid.rects[0].y1 == 228.0,
              "single: each page centred, from the margin");
        check(laid.rects[1].y0 == 242.0 && laid.rects[2].y0 == 456.0, "single: gap below the one before");
        check(near(laid.size.width, 1000.0) && near(laid.size.height, 800.0), "single: content at least the viewport");
        check(laid.bands.size() == 3 && laid.bands[1].first == 0.0 && laid.bands[1].second == 200.0, "bands: the whole page shows");
        o.pageGaps = false;
        const PlacedLayout tight = placePages(sizes, 1.0, kViewport, o, kSpacing);
        check(tight.rects[1].y0 == 228.0 && tight.rects[2].y0 == 428.0, "single without gaps: pages touch");
        o.pageGaps = true;
        o.flushTop = true;
        const PlacedLayout flush = placePages(sizes, 1.0, Size{ 1000, 400 }, o, kSpacing);
        check(flush.rects[0].y0 == 0.0 && near(flush.size.height, 656.0), "flushTop: the first page at the content's top, margin below the last");
        const std::vector<Size> odd{ Size{ 0, -1 }, Size{ 300, 50 } };
        const PlacedLayout sane = placePages(odd, 1.0, kViewport, LayoutOptions{}, kSpacing);
        check(sane.rects[0].width() == 72.0 && sane.rects[0].height() == 72.0 && sane.rects[1].x0 == 350.0, "nonsense sizes count as 72 pt");

        // page_at: the gaps between pages are no page.
        check(pageAt(laid, 451.0, 29.0) == 0 && pageAt(laid, 449.0, 29.0) == -1 && pageAt(laid, 450.0, 235.0) == -1
                  && pageAt(laid, 450.0, 243.0) == 1 && pageAt(laid, 450.0, 700.0) == -1,
              "pageAt: on a page, beside it, in its gap, on the next, past the last");
    }

    // ---- placing: two-up ----------------------------------------------------------------
    {
        LayoutOptions o;
        o.display = Display::TwoUp;
        o.cover = true;
        const std::vector<Size> sizes(5, kLetter);
        const PlacedLayout laid = placePages(sizes, 0.5, kViewport, o, kSpacing);   // 306 x 396 each
        check(laid.columns == 2, "two-up: two columns");
        check(laid.rects[0].x0 >= 500.0 && laid.rects[0].x0 == 507.0, "two-up with a cover: the cover right of the centre line");
        check(laid.rects[1].y0 == laid.rects[2].y0 && laid.rects[1].y0 == 438.0, "two-up with a cover: pages 1 and 2 share a row below the cover");
        check(laid.rects[3].y0 > laid.rects[1].y0 && laid.rects[3].y0 == 848.0, "two-up with a cover: pages 3 and 4 in the next row");
        check(laid.rects[1].x0 == 187.0 && laid.rects[2].x0 == 493.0 + 14.0, "two-up: the spread centred, gap between its pages");
        check(near(laid.size.height, 1272.0), "two-up: content height ends with the margin");
        o.cover = false;
        const PlacedLayout plain = placePages(sizes, 0.5, kViewport, o, kSpacing);
        check(plain.rects[0].x0 == 187.0 && plain.rects[4].x0 == 347.0 && plain.rects[4].y0 == 848.0,
              "two-up without a cover: (0,1) (2,3) then 4 alone, centred");
        const std::vector<Size> mixed{ Size{ 100, 200 }, Size{ 100, 100 } };
        const PlacedLayout shortPage = placePages(mixed, 1.0, kViewport, o, kSpacing);
        check(shortPage.rects[0].y0 == 28.0 && shortPage.rects[1].y0 == 78.0, "two-up: a shorter page centred on the taller one");
        check(plain.rowRect(Row{ 2, 4 }).x0 == 187.0 && plain.rowRect(Row{ 2, 4 }).x1 == 813.0 && plain.rowRect(Row{ 2, 4 }).y0 == 438.0,
              "rowRect: the union of a spread");
        check(plain.rowBandRect(Row{ 4, 5 }).y0 == 848.0 && plain.rowBandRect(Row{ 4, 5 }).height() == 396.0, "rowBandRect");
    }

    // ---- shown_most ---------------------------------------------------------------------
    {
        LayoutOptions o;
        o.flushTop = true;
        const std::vector<Size> sizes(3, Size{ 100, 200 });
        const PlacedLayout laid = placePages(sizes, 1.0, kViewport, o, kSpacing);   // y: 0, 214, 428
        check(shownMost(laid, 0, 100.0, 800.0) == 1 && shownMost(laid, 2, 100.0, 800.0) == 2 && shownMost(laid, 0, 0.0, 100.0) == 0,
              "shownMost: the page showing most; ties to the current while it shows as much");
        check(shownMost(PlacedLayout{}, 0, 0.0, 100.0) == -1, "shownMost of no pages");
    }

    // ---- scroll range -------------------------------------------------------------------
    {
        LayoutOptions o;
        o.flushTop = true;
        const std::vector<Size> sizes(3, Size{ 100, 200 });
        const PlacedLayout laid = placePages(sizes, 1.0, kViewport, o, kSpacing);   // pages 0..628
        const ScrollRange whole = scrollRange(laid, Row{ 0, 3 }, Size{ 1000, 800 }, kSpacing.margin);
        check(near(whole.y0, -86.0) && near(whole.y1, -86.0) && whole.x0 == 0.0 && whole.x1 == 0.0,
              "scrollRange: a document shorter than the view sits centred, no sideways scroll");
        const ScrollRange tall = scrollRange(laid, Row{ 0, 3 }, Size{ 1000, 400 }, kSpacing.margin);
        check(near(tall.y0, 0.0) && near(tall.y1, 256.0), "scrollRange: anywhere over the scroll area with the margin below");
        const ScrollRange row = scrollRange(laid, Row{ 1, 2 }, Size{ 1000, 400 }, kSpacing.margin);
        check(near(row.y0, 114.0) && near(row.y1, 114.0), "scrollRange: a row that fits the view sits in its middle");
        const auto wide = offsetRange(0.0, 1000.0, 300.0);
        const auto tight = offsetRange(0.0, 100.0, 300.0);
        check(wide.first == 0.0 && wide.second == 700.0 && tight.first == -100.0 && tight.second == -100.0, "offsetRange");
    }

    // ---- centre_row ---------------------------------------------------------------------
    {
        LayoutOptions o;
        o.display = Display::TwoUp;
        o.cover = true;
        const std::vector<Size> sizes(5, kLetter);
        PlacedLayout laid = placePages(sizes, 0.5, kViewport, o, kSpacing);
        centreRow(laid, Row{ 1, 3 }, 400.0);
        check(laid.rects[1].x0 == 187.0 && laid.size.width == 1000.0, "centreRow: a row wider than the view is left alone");
        centreRow(laid, Row{ 1, 3 }, 1200.0);
        check(laid.rects[1].x0 == 287.0 && laid.rects[2].x0 == 607.0 && laid.rects[3].x0 == 187.0 && laid.size.width == 1200.0,
              "centreRow: the spread centred across a wider view, other rows kept");
    }

    // ---- fit_scale ----------------------------------------------------------------------
    {
        LayoutOptions o;
        const std::vector<Size> one{ Size{ 100, 200 } };
        double scale = 0.0;
        check(fitScale(one, kViewport, Fit::Width, o, kSpacing, 0, scale) && near(scale, 9.8), "fit width: (1000 - 2 x 10) / 100");
        check(fitScale(one, kViewport, Fit::Page, o, kSpacing, 0, scale) && near(scale, 3.72), "fit page: the smaller of width and (800 - 2 x 28) / 200");
        check(fitScale(one, kViewport, Fit::Height, o, kSpacing, 0, scale) && near(scale, 3.72), "fit height");
        const std::vector<Size> two{ Size{ 100, 200 }, Size{ 100, 200 } };
        o.display = Display::TwoUp;
        check(fitScale(two, kViewport, Fit::Width, o, kSpacing, 0, scale) && near(scale, (980.0 - 14.0) / 200.0), "fit width two-up: the gap taken from the row");
        o.display = Display::Single;
        const std::vector<Size> mixed{ Size{ 100, 200 }, Size{ 300, 100 } };
        check(fitScale(mixed, kViewport, Fit::Width, o, kSpacing, 0, scale) && near(scale, 980.0 / 300.0), "fit: the largest page is fitted while pages scroll");
        o.continuous = false;
        check(fitScale(mixed, kViewport, Fit::Width, o, kSpacing, 0, scale) && near(scale, 9.8), "fit: a single page shown on its own fits that page");
        check(!fitScale(mixed, kViewport, Fit::None, o, kSpacing, 0, scale) && !fitScale({}, kViewport, Fit::Width, o, kSpacing, 0, scale),
              "fit: none for Fit::None or no pages");
        check(fitScale(one, Size{ 0, 0 }, Fit::Width, o, kSpacing, 0, scale) && near(scale, 1.0), "fit: the width fitted is at least 100");

        // craft-libs `a_page_fit_two_up_row_fits_the_spread_with_and_without_a_cover`.
        for (int cover = 0; cover < 2; ++cover) {
            LayoutOptions t;
            t.display = Display::TwoUp;
            t.cover = cover != 0;
            t.continuous = false;
            const std::vector<Size> five(5, kLetter);
            const Row row = shownRow(5, 1, t);
            const bool ok = row.end - row.first == 2 && fitScale(five, kViewport, Fit::Page, t, kSpacing, 1, scale);
            const PlacedLayout laid = placePages(five, scale, kViewport, t, kSpacing);
            const Rect spread = Rect::unite(laid.rects[static_cast<size_t>(row.first)], laid.rects[static_cast<size_t>(row.end - 1)]);
            const bool fits = spread.width() <= kViewport.width - 2.0 * kSpacing.side + 1e-6 && spread.height() <= kViewport.height - 2.0 * kSpacing.margin + 1e-6;
            const PlacedLayout bigger = placePages(five, scale * 1.01, kViewport, t, kSpacing);
            const Rect more = Rect::unite(bigger.rects[static_cast<size_t>(row.first)], bigger.rects[static_cast<size_t>(row.end - 1)]);
            const bool fitsMore = more.width() <= kViewport.width - 2.0 * kSpacing.side + 1e-6 && more.height() <= kViewport.height - 2.0 * kSpacing.margin + 1e-6;
            check(ok && fits && !fitsMore, cover ? "page fit, two-up with a cover: the whole spread shows, and no more" : "page fit, two-up: the whole spread shows, and no more");
        }
    }
    {
        // spread_fit_scale: two pages side by side by their own widths, a page alone keeping a spread's room.
        LayoutOptions o;
        o.display = Display::TwoUp;
        double scale = 0.0;
        const std::vector<Size> pair{ kLetter, kLetter }, alone{ kLetter };
        check(spreadFitScale(pair, kViewport, Fit::Page, o, kSpacing, scale) && near(scale, 966.0 / 1224.0), "spreadFitScale: a spread of two");
        double solo = 0.0;
        check(spreadFitScale(alone, kViewport, Fit::Page, o, kSpacing, solo) && near(solo, 966.0 / 1224.0), "spreadFitScale: a cover keeps a spread's room");
        check(!spreadFitScale(pair, kViewport, Fit::None, o, kSpacing, scale) && !spreadFitScale({}, kViewport, Fit::Page, o, kSpacing, scale),
              "spreadFitScale: none without a fit or pages");
    }

    // ---- zoom ladder --------------------------------------------------------------------
    check(near(zoomStep(1.0, 1), 2.0) && near(zoomStep(1.0, -1), 2.0 / 3.0) && near(zoomStep(1.5, 1), 2.0) && near(zoomStep(1.5, -1), 1.0),
          "zoomStep: the next rung past the zoom");
    check(near(zoomStep(ZOOM_MAX, 1), ZOOM_MAX) && near(zoomStep(ZOOM_MIN, -1), ZOOM_MIN), "zoomStep: stays at a limit");
    check(near(zoomStep(1.0005, 1), 2.0) && near(zoomStep(0.9995, -1), 2.0 / 3.0) && near(zoomStep(std::nan(""), 1), 2.0), "zoomStep: 0.1 % of a rung counts as on it; NaN is 100 %");
    check(zoomSteps().size() == 33 && zoomSteps()[20] == 1.0 && zoomSteps()[32] == 128.0, "zoomSteps: Photoshop's rungs");

    std::printf("page_layout_tests: %d failed\n", g_failed);
    return g_failed;
}
