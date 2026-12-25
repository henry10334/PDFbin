// Port of the engine-independent parts of pdfcraft-model (storytold/pdfcraft, crates/model):
// what a viewer or editor needs to know about a page regardless of the engine behind it.
//
// The COS-walking half of that crate (page tree traversal, inheritance of Resources/MediaBox/
// CropBox/Rotate) is replaced by MuPDF's own page tree; the semantic constants, the fallback
// rules and the display transform below are ported verbatim so PDFbin sizes and places pages
// exactly as pdfcraft does.
#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <utility>

namespace pdfbin::model {

// The largest /UserUnit honoured, as in Acrobat (a larger value counts as this one).
constexpr double kMaxUserUnit = 75000.0;
// The side, in points, at or below which a /MediaBox or clipped /CropBox has no area and falls
// back (the renderer's is_nearly_zero, 1/4096).
constexpr double kMinBoxSide = 1.0 / 4096.0;

// A page's effective attributes, inherited values already resolved.
struct PageAttributes {
    std::array<double, 4> crop{ 0.0, 0.0, 612.0, 792.0 };  // visible region, user space [x0 y0 x1 y1]
    int64_t rotation = 0;                                   // clockwise quarter turns: 0/90/180/270
    double userUnit = 1.0;                                  // size of a user-space unit in points
};

// Clockwise rotation when displayed: 0, 90, 180 or 270. A /Rotate that isn't a multiple of 90
// (ISO 32000-2 7.7.3.3 requires one) counts as 0.
int64_t normalizeRotation(int64_t rotate) noexcept;

// /UserUnit read as Acrobat reads it: a number from 1 up, at most kMaxUserUnit; anything else is 1.
double normalizeUserUnit(std::optional<double> userUnit) noexcept;

// The visible region (crop box clipped to the media box), in user space. A page with no
// /MediaBox, or one without area, is US Letter. Inputs are raw [x0 y0 x1 y1] arrays; a
// non-finite or empty box counts as absent.
std::array<double, 4> visibleBox(const std::optional<std::array<double, 4>>& mediaBox,
                                 const std::optional<std::array<double, 4>>& cropBox) noexcept;

// The displayed size (width, height) in points, after /UserUnit and /Rotate.
std::pair<double, double> displaySize(const PageAttributes& page) noexcept;

// The matrix [a b c d e f] from display space (points, origin at the bottom-left of the page as
// shown, y up, after /UserUnit and /Rotate) to user space.
std::array<double, 6> viewMatrix(const PageAttributes& page) noexcept;

// viewMatrix for a region `crop` shown turned clockwise by `rotation` (0, 90, 180 or 270): the
// matrix from the turned region's own display space (origin at its bottom-left, y up) to the
// region's space. For a rectangle in user space it puts an upright picture into that rectangle as
// the page displays it.
std::array<double, 6> viewMatrixFor(int64_t rotation, const std::array<double, 4>& crop) noexcept;

} // namespace pdfbin::model
