// PDFbin - where a popup goes around its anchor: a port of craft-libs `behavior/src/overlay.rs`
// (`Side`, `Align`, `MinWidth`, `PlaceRequest`, `Placement`, `place`), LTR only (PDFbin has no RTL
// interface). The function is pure: the caller resolves the anchor to window coordinates and
// knows the content size before it calls. Tests: tests/place_tests.cpp (the Rust tests, ported).
#pragma once

#include "core/geom/geom.h"
#include <cstdint>
#include <optional>

namespace pdfbin::geom {

/// The side of the anchor an overlay prefers. `Start` and `End` follow the reading direction
/// (left and right under LTR).
enum class Side : uint8_t { Below, Above, Start, End };

/// How the overlay lines up with the anchor along the edge it hangs from.
enum class Align : uint8_t { Start, Center, End };

/// The narrowest an overlay may be: the content decides, at least the anchor's width (when it
/// hangs below or above it), or at least so many points.
struct MinWidth {
    enum class Kind : uint8_t { None, Anchor, Points };
    Kind kind = Kind::None;
    float points = 0.0f;

    static constexpr MinWidth none() noexcept { return MinWidth{}; }
    static constexpr MinWidth anchor() noexcept { return MinWidth{ Kind::Anchor, 0.0f }; }
    static constexpr MinWidth atLeast(float p) noexcept { return MinWidth{ Kind::Points, p }; }

    /// The least width for an anchor `anchorWidth` wide, on `side`.
    float forSide(float anchorWidth, Side side) const noexcept;
};

/// What `place` reads.
struct PlaceRequest {
    PageRect anchor;                       // what it hangs from
    float width = 0.0f, height = 0.0f;     // the content size wanted
    PageRect bounds;                       // it stays inside
    Side side = Side::Below;               // the preferred side
    Align align = Align::Start;
    float gap = 0.0f;                      // kept between the overlay and its anchor
    MinWidth minWidth = MinWidth::none();
    std::optional<Side> kept;              // the side it took when it opened: kept instead of flipping
    bool flipsAcross = false;              // beside the anchor, it lines up with the anchor's other end when
                                           // that fits and the aligned end does not (a submenu of a low row opens
                                           // upward) instead of sliding inside the bounds
    bool coversAnchor = false;             // below or above the anchor, an overlay that fits on neither side
                                           // but fits the bounds keeps its height and slides over the anchor
                                           // (a context menu hung at a point)

    PlaceRequest below() const noexcept { return *this; }
    PlaceRequest on(Side s) const noexcept { PlaceRequest r = *this; r.side = s; return r; }
    PlaceRequest at(Align a) const noexcept { PlaceRequest r = *this; r.align = a; return r; }
    PlaceRequest withGap(float g) const noexcept { PlaceRequest r = *this; r.gap = g; return r; }
    PlaceRequest ofSize(float w, float h) const noexcept { PlaceRequest r = *this; r.width = w; r.height = h; return r; }
    PlaceRequest atLeast(MinWidth m) const noexcept { PlaceRequest r = *this; r.minWidth = m; return r; }
    PlaceRequest keeping(Side s) const noexcept { PlaceRequest r = *this; r.kept = s; return r; }
    PlaceRequest flippingAcross(bool on) const noexcept { PlaceRequest r = *this; r.flipsAcross = on; return r; }
    PlaceRequest covering(bool on) const noexcept { PlaceRequest r = *this; r.coversAnchor = on; return r; }

    /// A request for `w` x `h` around `anchor` inside `bounds`: below, aligned to the start, no
    /// gap, free width.
    static PlaceRequest make(PageRect anchor, float w, float h, PageRect bounds) noexcept
    {
        PlaceRequest r;
        r.anchor = anchor;
        r.width = w;
        r.height = h;
        r.bounds = bounds;
        return r;
    }
};

/// Where the overlay went.
struct Placement {
    PageRect rect;                         // finite and inside the bounds
    Side side = Side::Below;               // the side it took: the preferred one, or the other after a flip
};

/// Places an overlay: the preferred side unless the other has more room and the content does not
/// fit, shifted to stay inside the bounds, its height (or width, beside the anchor) capped to the
/// room. Below or above the anchor, a request that covers its anchor and fits neither side keeps
/// the preferred side and its height up to the bounds' and slides over the anchor. Beside the
/// anchor, a request that flips across lines up with the anchor's other end when it runs past the
/// bounds from the aligned end and fits from the other. The rect is always finite and inside the
/// bounds.
Placement place(const PlaceRequest& request) noexcept;

} // namespace pdfbin::geom
