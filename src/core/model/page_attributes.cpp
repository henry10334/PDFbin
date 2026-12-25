// Port of pdfcraft-model (engine-independent part): see page_attributes.h.
#include "core/model/page_attributes.h"
#include <algorithm>
#include <cmath>

namespace pdfbin::model {

namespace {

// Normalized [x0, y0, x1, y1] of a page box when its first four entries form a finite, positive
// rectangle; nullopt otherwise.
std::optional<std::array<double, 4>> boxCoords(const std::optional<std::array<double, 4>>& box) noexcept
{
    if (!box)
        return std::nullopt;
    for (double v : *box) {
        if (!std::isfinite(v))
            return std::nullopt;
    }
    const std::array<double, 4> r = { std::min((*box)[0], (*box)[2]), std::min((*box)[1], (*box)[3]),
                                      std::max((*box)[0], (*box)[2]), std::max((*box)[1], (*box)[3]) };
    const double w = r[2] - r[0], h = r[3] - r[1];
    if (!(w > 0.0 && h > 0.0))
        return std::nullopt;
    return r;
}

// Like boxCoords, also rejecting boxes whose span overflows when scaled by kMaxUserUnit.
std::optional<std::array<double, 4>> rect(const std::optional<std::array<double, 4>>& box) noexcept
{
    const std::optional<std::array<double, 4>> r = boxCoords(box);
    if (!r)
        return std::nullopt;
    const double w = (*r)[2] - (*r)[0], h = (*r)[3] - (*r)[1];
    if (!(std::isfinite(w * kMaxUserUnit) && std::isfinite(h * kMaxUserUnit)))
        return std::nullopt;
    return r;
}

} // namespace

int64_t normalizeRotation(int64_t rotate) noexcept
{
    int64_t r = rotate % 360;
    if (r < 0)
        r += 360;
    return r % 90 == 0 ? r : 0;
}

double normalizeUserUnit(std::optional<double> userUnit) noexcept
{
    // "!(u >= 1)" rather than "u < 1" so that NaN also falls back to 1.
    if (!userUnit || !(*userUnit >= 1.0))
        return 1.0;
    return std::min(*userUnit, kMaxUserUnit);
}

std::array<double, 4> visibleBox(const std::optional<std::array<double, 4>>& mediaBox,
                                 const std::optional<std::array<double, 4>>& cropBox) noexcept
{
    std::array<double, 4> media = { 0.0, 0.0, 612.0, 792.0 };   // US Letter
    if (const std::optional<std::array<double, 4>> m = rect(mediaBox);
        m && (*m)[2] - (*m)[0] > kMinBoxSide && (*m)[3] - (*m)[1] > kMinBoxSide) {
        media = *m;
    }
    if (const std::optional<std::array<double, 4>> c = boxCoords(cropBox)) {
        const std::array<double, 4> r = { std::max((*c)[0], media[0]), std::max((*c)[1], media[1]),
                                          std::min((*c)[2], media[2]), std::min((*c)[3], media[3]) };
        if (r[2] - r[0] > kMinBoxSide && r[3] - r[1] > kMinBoxSide)
            return r;
    }
    return media;
}

std::array<double, 6> viewMatrixFor(int64_t rotation, const std::array<double, 4>& crop) noexcept
{
    const double x0 = crop[0], y0 = crop[1], x1 = crop[2], y1 = crop[3];
    switch (rotation) {
    case 90:  return { 0.0, 1.0, -1.0, 0.0, x1, y0 };
    case 180: return { -1.0, 0.0, 0.0, -1.0, x1, y1 };
    case 270: return { 0.0, -1.0, 1.0, 0.0, x0, y1 };
    default:  return { 1.0, 0.0, 0.0, 1.0, x0, y0 };
    }
}

std::array<double, 6> viewMatrix(const PageAttributes& page) noexcept
{
    const std::array<double, 6> m = viewMatrixFor(page.rotation, page.crop);
    const double u = page.userUnit;
    if (u == 1.0)
        return m;
    return { m[0] / u, m[1] / u, m[2] / u, m[3] / u, m[4], m[5] };
}

std::pair<double, double> displaySize(const PageAttributes& page) noexcept
{
    const std::array<double, 4>& c = page.crop;
    const double u = page.userUnit;
    const double w = (c[2] - c[0]) * u, h = (c[3] - c[1]) * u;
    if (page.rotation % 180 == 0)
        return { w, h };
    return { h, w };
}

} // namespace pdfbin::model
