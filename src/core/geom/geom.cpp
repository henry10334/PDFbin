// Port of pdfcraft-geom: see geom.h.
#include "core/geom/geom.h"
#include <algorithm>
#include <cmath>

namespace pdfbin::geom {

PageRect PageRect::make(float ax0, float ay0, float ax1, float ay1) noexcept
{
    return { std::min(ax0, ax1), std::min(ay0, ay1), std::max(ax0, ax1), std::max(ay0, ay1) };
}

Rotation rotationFromDegrees(int64_t degrees) noexcept
{
    int64_t r = degrees % 360;        // rem_euclid(360)
    if (r < 0)
        r += 360;
    switch (r) {
    case 90:  return Rotation::R90;
    case 180: return Rotation::R180;
    case 270: return Rotation::R270;
    default:  return Rotation::R0;
    }
}

int rotationDegrees(Rotation rotation) noexcept
{
    switch (rotation) {
    case Rotation::R90:  return 90;
    case Rotation::R180: return 180;
    case Rotation::R270: return 270;
    default:             return 0;
    }
}

bool swapsAxes(Rotation rotation) noexcept
{
    return rotation == Rotation::R90 || rotation == Rotation::R270;
}

// ---- perspective.rs ---------------------------------------------------------

namespace {

using Vec8 = std::array<double, 8>;
using Mat  = std::array<std::array<double, 9>, 8>;

// Gaussian elimination with partial pivoting on an 8x8 system (the 9th column is the right-hand
// side). nullopt when the system is singular.
std::optional<Vec8> solve8(Mat m) noexcept
{
    for (size_t col = 0; col < 8; ++col) {
        size_t pivot = col;
        for (size_t r = col; r < 8; ++r) {
            if (std::abs(m[r][col]) > std::abs(m[pivot][col]))
                pivot = r;
        }
        if (std::abs(m[pivot][col]) < 1e-12)
            return std::nullopt;
        if (pivot != col)
            std::swap(m[col], m[pivot]);
        const std::array<double, 9> p = m[col];
        for (size_t r = 0; r < 8; ++r) {
            if (r == col)
                continue;
            const double f = m[r][col] / p[col];
            if (f != 0.0) {
                for (size_t a = 0; a < 9; ++a)
                    m[r][a] -= f * p[a];
            }
        }
    }
    Vec8 out{};
    for (size_t i = 0; i < 8; ++i) {
        out[i] = m[i][8] / m[i][i];
        if (!std::isfinite(out[i]))
            return std::nullopt;
    }
    return out;
}

// Axis-aligned [min_x, min_y, max_x, max_y] bounding box of finite `points`.
std::optional<std::array<double, 4>> bounds(const std::array<Point, 4>& points) noexcept
{
    std::array<double, 4> b = { points[0][0], points[0][1], points[0][0], points[0][1] };
    for (const Point& p : points) {
        if (!std::isfinite(p[0]) || !std::isfinite(p[1]))
            return std::nullopt;
        b = { std::min(b[0], p[0]), std::min(b[1], p[1]), std::max(b[2], p[0]), std::max(b[3], p[1]) };
    }
    return b;
}

} // namespace

std::optional<Homography> Homography::fromPoints(const std::array<Point, 4>& from,
                                                 const std::array<Point, 4>& to) noexcept
{
    for (const Point& p : from) {
        if (!std::isfinite(p[0]) || !std::isfinite(p[1]))
            return std::nullopt;
    }
    for (const Point& p : to) {
        if (!std::isfinite(p[0]) || !std::isfinite(p[1]))
            return std::nullopt;
    }
    // x' = (h0 x + h1 y + h2) / (h6 x + h7 y + 1), y' likewise with h3..h5: eight unknowns,
    // two equations per point pair.
    Mat m{};
    for (size_t i = 0; i < 4; ++i) {
        const double x = from[i][0], y = from[i][1], u = to[i][0], v = to[i][1];
        m[2 * i]     = { x, y, 1.0, 0.0, 0.0, 0.0, -u * x, -u * y, u };
        m[2 * i + 1] = { 0.0, 0.0, 0.0, x, y, 1.0, -v * x, -v * y, v };
    }
    const std::optional<Vec8> h = solve8(m);
    if (!h)
        return std::nullopt;
    Homography out;
    std::copy(h->begin(), h->end(), out.h.begin());
    out.h[8] = 1.0;
    // Collinear points can leave a solvable but singular system: check that the transform
    // really maps the four points.
    for (size_t i = 0; i < 4; ++i) {
        const std::optional<Point> r = out.apply(from[i]);
        if (!r)
            return std::nullopt;
        const double scale = 1.0 + std::max(std::abs(to[i][0]), std::abs(to[i][1]));
        const bool ok = std::abs((*r)[0] - to[i][0]) <= 1e-6 * scale
                     && std::abs((*r)[1] - to[i][1]) <= 1e-6 * scale;
        if (!ok)
            return std::nullopt;
    }
    return out;
}

std::optional<Point> Homography::apply(Point p) const noexcept
{
    const double w = h[6] * p[0] + h[7] * p[1] + h[8];
    if (!std::isfinite(w) || std::abs(w) < 1e-12)
        return std::nullopt;
    const double u = (h[0] * p[0] + h[1] * p[1] + h[2]) / w;
    const double v = (h[3] * p[0] + h[4] * p[1] + h[5]) / w;
    if (!std::isfinite(u) || !std::isfinite(v))
        return std::nullopt;
    return Point{ u, v };
}

std::optional<std::array<Point, 4>> orderQuad(std::array<Point, 4> points) noexcept
{
    const std::optional<std::array<double, 4>> b = bounds(points);
    if (!b)
        return std::nullopt;
    const double minX = (*b)[0], minY = (*b)[1], maxX = (*b)[2], maxY = (*b)[3];
    const double span = maxX - minX;
    const double rise = maxY - minY;
    const double size = std::max(span, rise);
    if (span <= 0.0 || rise <= 0.0 || !std::isfinite(size))
        return std::nullopt;

    const auto norm = [&](const Point& p) -> Point {
        return Point{ (p[0] - minX) / size, (p[1] - minY) / size };
    };
    double cx = 0.0, cy = 0.0;
    for (const Point& p : points) {
        const Point n = norm(p);
        cx += n[0];
        cy += n[1];
    }
    cx /= 4.0;
    cy /= 4.0;

    std::array<Point, 4> q = points;
    // Ascending angle about the centre is clockwise on screen (y down): top, right, bottom, left.
    std::stable_sort(q.begin(), q.end(), [&](const Point& a, const Point& c) {
        const Point na = norm(a), nc = norm(c);
        return std::atan2(na[1] - cy, na[0] - cx) < std::atan2(nc[1] - cy, nc[0] - cx);
    });

    // Score each candidate rotation by its normalised left-edge x and top-edge y.
    const auto score = [&](size_t i) {
        const Point& tl = q[i];
        const Point& tr = q[(i + 1) % 4];
        const Point& bl = q[(i + 3) % 4];
        return ((tl[0] - minX) + (bl[0] - minX)) / span + ((tl[1] - minY) + (tr[1] - minY)) / rise;
    };
    size_t first = 0;
    for (size_t i = 1; i < 4; ++i) {
        if (score(i) < score(first))
            first = i;
    }
    std::rotate(q.begin(), q.begin() + first, q.end());

    // Convex, with every turn the same way, and not a sliver.
    std::array<Point, 4> nq{};
    for (size_t i = 0; i < 4; ++i)
        nq[i] = norm(q[i]);
    const auto cross = [](const Point& o, const Point& a, const Point& c) {
        return (a[0] - o[0]) * (c[1] - o[1]) - (a[1] - o[1]) * (c[0] - o[0]);
    };
    double area = 0.0;
    bool convex = true;
    for (size_t i = 0; i < 4; ++i) {
        const double t = cross(nq[i], nq[(i + 1) % 4], nq[(i + 2) % 4]);
        area += t;
        convex = convex && t > 1e-9;
    }
    area /= 2.0;
    if (!(convex && area > 1e-6))
        return std::nullopt;
    return q;
}

// ---- quad_points.rs ---------------------------------------------------------

std::vector<std::array<double, 8>> usableQuads(std::span<const std::optional<double>> entries)
{
    constexpr double kFloatMax = 3.4028234663852886e38;   // FLT_MAX
    std::vector<std::array<double, 8>> out;
    const size_t full = entries.size() / 8 * 8;
    for (size_t base = 0; base < full; base += 8) {
        std::array<double, 8> quad{};
        bool usable = true;
        for (size_t i = 0; i < 8; ++i) {
            const std::optional<double>& entry = entries[base + i];
            if (!entry) {
                usable = false;
                break;
            }
            const double v = *entry;
            // NaN and infinities stay non-finite as f32; so does a value past its range.
            if (!std::isfinite(v) || v > kFloatMax || v < -kFloatMax) {
                usable = false;
                break;
            }
            quad[i] = static_cast<double>(static_cast<float>(v));
        }
        if (usable)
            out.push_back(quad);
    }
    return out;
}

} // namespace pdfbin::geom
