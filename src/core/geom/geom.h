// Port of pdfcraft-geom (storytold/pdfcraft, crates/geom): L0 geometry primitives shared by
// every layer. Ported from lib.rs, perspective.rs and quad_points.rs.
//
// PDF user space is y-up with the origin at the bottom-left of the page; view space is y-down.
// PageRect is always in PDF user space (points, 1/72 inch).
#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace pdfbin::geom {

// An axis-aligned rectangle in PDF user space (points).
struct PageRect {
    float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;

    // Normalises so that x0 <= x1 and y0 <= y1.
    static PageRect make(float x0, float y0, float x1, float y1) noexcept;

    float width() const noexcept { return x1 - x0; }
    float height() const noexcept { return y1 - y0; }
    bool operator==(const PageRect&) const = default;
};

// Page rotation in quarter turns, as in the PDF /Rotate key (normalised to 0/90/180/270).
enum class Rotation : uint8_t { R0, R90, R180, R270 };

Rotation rotationFromDegrees(int64_t degrees) noexcept;  // -90 -> R270, 450 -> R90, 45 -> R0
int rotationDegrees(Rotation rotation) noexcept;
bool swapsAxes(Rotation rotation) noexcept;               // R90 and R270

// ---- perspective.rs ---------------------------------------------------------

// A point [x, y].
using Point = std::array<double, 2>;

// A 3x3 projective transform, row-major, normalised so that the last entry is 1.
struct Homography {
    std::array<double, 9> h{};

    // The transform that takes each of `from` to the point at the same index of `to`. nullopt
    // when three of either set are collinear or a coordinate is not finite.
    static std::optional<Homography> fromPoints(const std::array<Point, 4>& from,
                                                const std::array<Point, 4>& to) noexcept;

    // The image of p, or nullopt where the transform sends it to infinity.
    std::optional<Point> apply(Point p) const noexcept;

    bool operator==(const Homography&) const = default;
};

// The four corners in reading order for a y-down space (view or raster pixels): top-left,
// top-right, bottom-right, bottom-left, whatever order they were given in. nullopt unless they
// form a convex quadrilateral with a non-negligible area.
std::optional<std::array<Point, 4>> orderQuad(std::array<Point, 4> points) noexcept;

// ---- quad_points.rs ---------------------------------------------------------

// The usable quadrilaterals of a /QuadPoints array (ISO 32000-2 12.5.6.10), given its entries in
// order (nullopt for an entry that is not a number).
//
// A quadrilateral is usable only when all eight of its entries are present, numbers, and within
// the range of a PDF real (finite as an f32, Annex C). Usable values come back on the f32 grid
// (each one put through f32 and back) so every reader folds the same numbers. An unusable quad
// is skipped whole; a trailing partial group is dropped.
std::vector<std::array<double, 8>> usableQuads(std::span<const std::optional<double>> entries);

} // namespace pdfbin::geom
