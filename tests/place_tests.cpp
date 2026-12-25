// PDFbin - tests of the overlay placement (port of the tests of craft-libs behavior/src/overlay.rs
// `place`). Run by geom_tests.cpp's main (the geom_tests project); returns the number of failed
// checks.
#include "core/geom/place.h"
#include <cmath>
#include <cstdio>
#include <limits>

namespace {

int g_failed = 0;

void check(bool ok, const char* what)
{
    std::printf("%s: %s\n", what, ok ? "ok" : "FAILED");
    if (!ok)
        ++g_failed;
}

using pdfbin::geom::Align;
using pdfbin::geom::MinWidth;
using pdfbin::geom::PageRect;
using pdfbin::geom::PlaceRequest;
using pdfbin::geom::place;
using pdfbin::geom::Side;

// `Rect::from_min_size(Pos2::new(x, y), Vec2::new(w, h))` of the Rust tests.
PageRect rect(float x, float y, float w, float h)
{
    return PageRect::make(x, y, x + w, y + h);
}

const PageRect kBounds = PageRect::make(0.0f, 0.0f, 800.0f, 600.0f);

bool eq(float a, float b)
{
    return a == b;
}

bool inside(const PageRect& b, const PageRect& r)
{
    return b.x0 <= r.x0 && b.y0 <= r.y0 && r.x1 <= b.x1 && r.y1 <= b.y1;
}

} // namespace

// Returns the number of failed checks.
int runPlaceTests()
{
    // beside_a_low_anchor_a_tall_overlay_that_flips_across_opens_upward_and_one_taller_than_both_ways_slides
    {
        const PageRect row = rect(100.0f, 500.0f, 200.0f, 24.0f);
        const PlaceRequest request = PlaceRequest::make(row, 150.0f, 300.0f, kBounds).on(Side::End).flippingAcross(true);
        const PageRect placed = place(request).rect;
        check(eq(placed.y1, row.y1), "place: a tall submenu of a low row opens upward from the row's bottom");
        check(eq(place(request.flippingAcross(false)).rect.y1, kBounds.y1), "place: one that does not flip across slides up");
        const PageRect fitsDown = place(PlaceRequest::make(rect(100.0f, 100.0f, 200.0f, 24.0f), 150.0f, 300.0f, kBounds).on(Side::End).flippingAcross(true)).rect;
        check(eq(fitsDown.y0, 100.0f), "place: hangs down from the row while it fits");
        const PageRect neither = place(PlaceRequest::make(rect(100.0f, 250.0f, 200.0f, 24.0f), 150.0f, 400.0f, kBounds).on(Side::End).flippingAcross(true)).rect;
        check(eq(neither.y1, kBounds.y1), "place: fits neither way: slides up to stay inside");
    }
    // an_overlay_with_no_room_on_its_side_opens_on_the_other
    {
        const PageRect low = rect(300.0f, 540.0f, 100.0f, 30.0f);
        const auto placed = place(PlaceRequest::make(low, 200.0f, 80.0f, kBounds).on(Side::Below).withGap(4.0f));
        check(placed.side == Side::Above, "place: no room below the anchor: above");
        check(placed.rect.y1 <= low.y0, "place: above the anchor");
        check(inside(kBounds, placed.rect), "place: inside the bounds");
        const PageRect high = rect(300.0f, 100.0f, 100.0f, 30.0f);
        const auto below = place(PlaceRequest::make(high, 200.0f, 80.0f, kBounds).on(Side::Below).withGap(4.0f));
        check(below.side == Side::Below, "place: room below: below");
        check(below.rect.y0 >= high.y1, "place: below the anchor");
    }
    // a_menu_that_covers_its_anchor_and_fits_neither_side_keeps_its_height_and_slides_over_the_anchor
    {
        const PageRect point = rect(300.0f, 400.0f, 0.0f, 0.0f);
        const PlaceRequest request = PlaceRequest::make(point, 200.0f, 450.0f, kBounds).covering(true);
        const PageRect placed = place(request).rect;
        check(eq(placed.height(), 450.0f), "place: a covering menu that fits the bounds keeps its whole height");
        check(inside(kBounds, placed) && placed.y0 < point.y0, "place: and slides up over the point");
        check(eq(place(request.ofSize(200.0f, 700.0f)).rect.height(), kBounds.height()), "place: taller than the bounds: capped");
        const auto above = place(request.ofSize(200.0f, 350.0f));
        check(above.side == Side::Above && eq(above.rect.y1, point.y0), "place: fits above: opens above the point");
        const auto without = place(request.covering(false));
        check(without.side == Side::Above && without.rect.height() < 450.0f, "place: without covering: capped to the larger side");
    }
    // an_overlay_at_least_as_wide_as_its_anchor_takes_that_width_below_it_but_not_beside_it
    {
        const PageRect field = rect(100.0f, 100.0f, 300.0f, 24.0f);
        const PlaceRequest request = PlaceRequest::make(field, 120.0f, 200.0f, kBounds).atLeast(MinWidth::anchor());
        check(eq(place(request).rect.width(), 300.0f), "place: below the field, the field's width");
        check(eq(place(request.on(Side::End)).rect.width(), 120.0f), "place: beside it, its own width");
    }
    // rect_is_finite_and_inside_the_bounds_for_any_request (the Rust test's LTR half)
    {
        const float values[] = { -50.0f, 0.0f, 10.0f, 399.0f, 790.0f, 900.0f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity() };
        const Side sides[] = { Side::Below, Side::Above, Side::Start, Side::End };
        const Align aligns[] = { Align::Start, Align::Center, Align::End };
        bool allFinite = true, allInside = true;
        for (float x : values)
            for (float y : values)
                for (float w : values)
                    for (float h : values)
                        for (size_t i = 0; i < 4; ++i)
                            for (Align align : aligns) {
                                PlaceRequest request = PlaceRequest::make(rect(x, y, std::fabs(w), std::fabs(h)), w, h, kBounds)
                                                           .on(sides[i])
                                                           .at(align)
                                                           .withGap(i == 1 ? 4.0f : 0.0f)
                                                           .covering(align != Align::Start);
                                const PageRect placed = place(request).rect;
                                allFinite = allFinite && std::isfinite(placed.x0) && std::isfinite(placed.y0) && std::isfinite(placed.x1) && std::isfinite(placed.y1);
                                allInside = allInside && inside(kBounds, placed);
                            }
        check(allFinite, "place: the rect is finite for any request");
        check(allInside, "place: the rect is inside the bounds for any request");
    }
    // A kept side is kept (a menu stays on the side it opened on while it fits there).
    {
        const PageRect low = rect(300.0f, 540.0f, 100.0f, 30.0f);
        const PlaceRequest request = PlaceRequest::make(low, 200.0f, 80.0f, kBounds).on(Side::Below).withGap(4.0f);
        check(place(request.keeping(Side::Above)).side == Side::Above && place(request.keeping(Side::Below)).side == Side::Below, "place: a kept side is kept");
        // The display menu of the view rail at the bottom of a short window opens upward.
        const PageRect button = rect(1500.0f, 540.0f, 32.0f, 32.0f);
        const PageRect window = PageRect::make(0.0f, 0.0f, 1560.0f, 600.0f);
        const auto menu = place(PlaceRequest::make(button, 300.0f, 390.0f, window));
        check(menu.side == Side::Above && eq(menu.rect.y1, button.y0) && eq(menu.rect.x0, window.x1 - 300.0f), "place: the rail's display menu opens upward and stays inside the window");
    }

    // The view rail's display menu opens beside the rail, away from it, and never over the rail's
    // other controls: left of the button with the rail docked right (the screenshot's geometry).
    {
        const PageRect window = PageRect::make(0.0f, 0.0f, 1568.0f, 980.0f);
        const PageRect button = rect(1500.0f, 545.0f, 32.0f, 32.0f);
        const auto menu = place(PlaceRequest::make(button, 300.0f, 390.0f, window).on(Side::Start).at(Align::Start).withGap(4.0f).flippingAcross(true));
        check(menu.side == Side::Start && eq(menu.rect.x1, button.x0 - 4.0f) && eq(menu.rect.x0, 1196.0f), "place: the rail's menu opens left of its button");
        check(eq(menu.rect.y0, button.y0) && eq(menu.rect.y1, 935.0f), "place: its top lines up with the button's while it fits below");
        const PageRect shortWindow = PageRect::make(0.0f, 0.0f, 1568.0f, 600.0f);
        const auto up = place(PlaceRequest::make(button, 300.0f, 390.0f, shortWindow).on(Side::Start).at(Align::Start).withGap(4.0f).flippingAcross(true));
        check(eq(up.rect.y1, button.y1) && eq(up.rect.y0, 187.0f) && inside(shortWindow, up.rect), "place: a menu that runs past the window bottom opens upward from the button's bottom");
        const PageRect leftButton = rect(28.0f, 545.0f, 32.0f, 32.0f);
        const auto right = place(PlaceRequest::make(leftButton, 300.0f, 390.0f, window).on(Side::End).at(Align::Start).withGap(4.0f).flippingAcross(true));
        check(right.side == Side::End && eq(right.rect.x0, leftButton.x1 + 4.0f) && eq(right.rect.y0, leftButton.y0), "place: with the rail docked left the menu opens right of its button");
        // A window too narrow for the menu beside the rail: it flips over the rail rather than off the window.
        const PageRect narrow = PageRect::make(0.0f, 0.0f, 320.0f, 980.0f);
        const PageRect edgeButton = rect(280.0f, 545.0f, 32.0f, 32.0f);
        const auto flipped = place(PlaceRequest::make(edgeButton, 300.0f, 390.0f, narrow).on(Side::Start).withGap(4.0f));
        check(inside(narrow, flipped.rect), "place: no room beside the rail: the menu stays inside the window");
    }

    std::printf("place_tests: %d failed\n", g_failed);
    return g_failed;
}
