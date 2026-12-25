// Portable parser for the inner markup of a Lucide icon (https://lucide.dev): the subset of SVG
// that Lucide emits - <path d>, <circle>, <rect>, <line>, <polyline>, <polygon>, <ellipse> -
// read into stroke-only shapes on a 24x24 grid. No Direct2D here, so this file builds anywhere.
#pragma once
#include <cstdint>
#include <vector>

namespace pdfbin::ui::svg {

struct Point {
    float x = 0.0f, y = 0.0f;
};

struct Segment {
    enum class Kind : uint8_t { Line, Quadratic, Cubic, Arc } kind = Kind::Line;
    // Line: end = p1. Quadratic: control = p1, end = p2. Cubic: controls = p1, p2, end = p3.
    // Arc: end = p3 with the ellipse radii rx/ry, x-axis-rotation, large-arc and sweep flags.
    Point p1, p2, p3;
    float rx = 0.0f, ry = 0.0f, rotation = 0.0f;
    bool largeArc = false, sweep = false;
};

// One open or closed figure: a start point followed by segments.
struct Shape {
    Point start;
    std::vector<Segment> segments;
    bool closed = false;
};

struct Icon {
    std::vector<Shape> shapes;
};

// Parses `markup` (the children of Lucide's <svg> element). Returns false on malformed input.
bool parse(const char* markup, Icon& out) noexcept;

} // namespace pdfbin::ui::svg
