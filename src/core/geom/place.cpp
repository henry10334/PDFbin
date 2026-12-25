// PDFbin - where a popup goes around its anchor: craft-libs `behavior/src/overlay.rs` `place`,
// ported (LTR). See place.h.
#include "core/geom/place.h"
#include <algorithm>
#include <cmath>

namespace pdfbin::geom {

namespace {

float finiteOrZero(float v) noexcept
{
    return std::isfinite(v) ? v : 0.0f;
}

// A finite rect whose far corner is not before its near one.
PageRect clean(const PageRect& r) noexcept
{
    const float x0 = finiteOrZero(r.x0), y0 = finiteOrZero(r.y0);
    return PageRect::make(x0, y0, std::max(finiteOrZero(r.x1), x0), std::max(finiteOrZero(r.y1), y0));
}

Side flipped(Side side) noexcept
{
    switch (side) {
    case Side::Below: return Side::Above;
    case Side::Above: return Side::Below;
    case Side::Start: return Side::End;
    case Side::End:   return Side::Start;
    }
    return side;
}

bool vertical(Side side) noexcept
{
    return side == Side::Below || side == Side::Above;
}

// The room on `side` of `anchor` inside `bounds`, after the gap (LTR: Start is left, End right).
float room(const PageRect& anchor, const PageRect& bounds, Side side, float gap) noexcept
{
    switch (side) {
    case Side::Below: return bounds.y1 - anchor.y1 - gap;
    case Side::Above: return anchor.y0 - bounds.y0 - gap;
    case Side::Start: return anchor.x0 - bounds.x0 - gap;
    case Side::End:   return bounds.x1 - anchor.x1 - gap;
    }
    return 0.0f;
}

} // namespace

float MinWidth::forSide(float anchorWidth, Side side) const noexcept
{
    switch (kind) {
    case Kind::None:   return 0.0f;
    case Kind::Anchor: return vertical(side) ? anchorWidth : 0.0f;
    case Kind::Points: return std::max(finiteOrZero(points), 0.0f);
    }
    return 0.0f;
}

Placement place(const PlaceRequest& request) noexcept
{
    const PageRect anchor = clean(request.anchor);
    const PageRect bounds = clean(request.bounds);
    const float gap = std::max(finiteOrZero(request.gap), 0.0f);
    const float minWidth = request.minWidth.forSide(anchor.width(), request.side);
    const float wantedW = std::max({ finiteOrZero(request.width), minWidth, 0.0f });
    const float wantedH = std::max(finiteOrZero(request.height), 0.0f);
    const float need = vertical(request.side) ? wantedH : wantedW;
    const float preferred = room(anchor, bounds, request.side, gap);
    const float other = room(anchor, bounds, flipped(request.side), gap);
    const bool covers = request.coversAnchor && vertical(request.side);
    Side side = request.side;
    if (request.kept)
        side = *request.kept;
    else if (preferred >= need || preferred >= other)
        side = request.side;
    else if (covers && other < need)
        side = request.side;
    else
        side = flipped(request.side);
    // Covering the anchor, the overlay may take the bounds' height: the shift inside them moves it
    // over the anchor.
    const float available = covers ? bounds.height() : std::max(room(anchor, bounds, side, gap), 0.0f);
    float w = 0.0f, h = 0.0f;
    if (vertical(side)) {
        w = std::min(wantedW, bounds.width());
        h = std::min({ wantedH, available, bounds.height() });
    } else {
        w = std::min({ wantedW, available, bounds.width() });
        h = std::min(wantedH, bounds.height());
    }
    // Where it lines up along the anchor's edge (LTR: Start is the anchor's left / top).
    const float cx = (anchor.x0 + anchor.x1) * 0.5f, cy = (anchor.y0 + anchor.y1) * 0.5f;
    float acrossX = anchor.x0;
    switch (request.align) {
    case Align::Start:  acrossX = anchor.x0; break;
    case Align::Center: acrossX = cx - w * 0.5f; break;
    case Align::End:    acrossX = anchor.x1 - w; break;
    }
    // Beside the anchor, an overlay that flips across and runs past the bounds from the edge it
    // aligns to opens the other way when it fits there: a tall submenu of a low row opens upward,
    // its bottom level with the row's.
    const bool down = !request.flipsAcross || anchor.y0 + h <= bounds.y1;
    const bool up = !request.flipsAcross || anchor.y1 - h >= bounds.y0;
    float acrossY = anchor.y0;
    switch (request.align) {
    case Align::Start:  acrossY = (down || !up) ? anchor.y0 : anchor.y1 - h; break;
    case Align::Center: acrossY = cy - h * 0.5f; break;
    case Align::End:    acrossY = (up || !down) ? anchor.y1 - h : anchor.y0; break;
    }
    float x = 0.0f, y = 0.0f;
    switch (side) {
    case Side::Below:  x = acrossX; y = anchor.y1 + gap; break;
    case Side::Above:  x = acrossX; y = anchor.y0 - gap - h; break;
    case Side::Start:  x = anchor.x0 - gap - w; y = acrossY; break;
    case Side::End:    x = anchor.x1 + gap; y = acrossY; break;
    }
    const float maxX = std::max(bounds.x1 - w, bounds.x0), maxY = std::max(bounds.y1 - h, bounds.y0);
    x = std::clamp(x, bounds.x0, maxX);
    y = std::clamp(y, bounds.y0, maxY);
    Placement placed;
    placed.rect = PageRect::make(x, y, x + w, y + h);
    placed.side = side;
    return placed;
}

} // namespace pdfbin::geom
