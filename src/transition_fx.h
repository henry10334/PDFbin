#pragma once
// Page-transition effect decomposition, ported from pdfcraft
// (crates/render/src/transition.rs): given the effect a page's /Trans entry names
// and a progress t in [0, 1], produce the pieces of the outgoing and incoming
// page to paint, in paint order. A piece is a source rect of a page bitmap and a
// destination rect, both as fractions of the page box (y down), plus opacity.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace pdfbin::transition {

enum class Effect { Split, Blinds, Box, Wipe, Dissolve, Glitter, Replace, Fly, Push, Cover, Uncover, Fade };

struct Piece {
    float src[4]{};
    float dst[4]{};
    float alpha = 1.0f;
};

struct Frame {
    std::vector<Piece> outgoing;
    std::vector<Piece> incoming;
};

struct EffectParams {
    bool horizontal = true;  // /Dm /H (true) or /V
    bool inward = true;      // /M /I (true) or /O
    int direction = 0;       // /Di degrees; -1 = /None (Fly only)
    float scale = 1.0f;      // /SS, the Fly scale
};

// The effect for a /Trans dictionary read as its parts (style, /Dm, /M, /Di,
// /SS): an unknown style is Replace, the spec's default cut.
inline Effect effectFromStyle(const char* style, const EffectParams&)
{
    const std::string s = style ? style : "";
    if (s == "Split") return Effect::Split;
    if (s == "Blinds") return Effect::Blinds;
    if (s == "Box") return Effect::Box;
    if (s == "Wipe") return Effect::Wipe;
    if (s == "Dissolve") return Effect::Dissolve;
    if (s == "Glitter") return Effect::Glitter;
    if (s == "Fly") return Effect::Fly;
    if (s == "Push") return Effect::Push;
    if (s == "Cover") return Effect::Cover;
    if (s == "Uncover") return Effect::Uncover;
    if (s == "Fade") return Effect::Fade;
    return Effect::Replace;
}

// The Fly direction: only the four cardinal choices, or none (/None).
inline int flyDirection(const EffectParams& p)
{
    return (p.direction == 0 || p.direction == 90 || p.direction == 180 || p.direction == 270) ? p.direction : -1;
}

namespace detail {

constexpr int kBlinds = 8;
constexpr int kGrid = 8;
constexpr int kDiagonalStrips = 16;

inline Piece whole(float alpha)
{
    Piece p;
    p.src[0] = p.src[1] = p.dst[0] = p.dst[1] = 0.0f;
    p.src[2] = p.src[3] = p.dst[2] = p.dst[3] = 1.0f;
    p.alpha = alpha;
    return p;
}

inline Piece at(const float r[4])
{
    Piece p;
    for (int i = 0; i < 4; ++i) { p.src[i] = r[i]; p.dst[i] = r[i]; }
    p.alpha = 1.0f;
    return p;
}

// The whole page shifted by (dx, dy) fractions, clipped to the page box.
inline bool shifted(float dx, float dy, Piece& out)
{
    const float x0 = std::max(dx, 0.0f), y0 = std::max(dy, 0.0f);
    const float x1 = std::min(1.0f + dx, 1.0f), y1 = std::min(1.0f + dy, 1.0f);
    if (x1 - x0 <= 0.0f || y1 - y0 <= 0.0f) return false;
    out.dst[0] = x0; out.dst[1] = y0; out.dst[2] = x1; out.dst[3] = y1;
    out.src[0] = x0 - dx; out.src[1] = y0 - dy; out.src[2] = x1 - dx; out.src[3] = y1 - dy;
    out.alpha = 1.0f;
    return true;
}

// Where a page sits k of the way along `direction` (0 = start, 1 = across).
inline void offsetDir(int direction, float k, float& dx, float& dy)
{
    switch (direction) {
    case 90: dx = 0.0f; dy = -k; break;
    case 180: dx = -k; dy = 0.0f; break;
    case 270: dx = 0.0f; dy = k; break;
    default: dx = k; dy = 0.0f; break;
    }
}

// A small deterministic hash, so Dissolve/Glitter look random but repeat exactly.
inline uint32_t hash32(uint32_t i)
{
    i *= 0x9E3779B9u;
    i += 0x7F4A7C15u;
    i ^= i >> 15;
    i *= 0x2C1B3C6Du;
    i ^= i >> 12;
    return i;
}

// The cells of the dissolve grid in the order they appear: by key, ties by position.
inline std::vector<std::array<float, 4>> cellsInOrder(const std::vector<float>& keys)
{
    struct Cell { float key; int row, col; };
    std::vector<Cell> cells;
    cells.reserve(keys.size());
    for (size_t i = 0; i < keys.size(); ++i)
        cells.push_back({ keys[i], static_cast<int>(i) / kGrid, static_cast<int>(i) % kGrid });
    std::sort(cells.begin(), cells.end(), [](const Cell& a, const Cell& b) {
        if (a.key != b.key) return a.key < b.key;
        if (a.row != b.row) return a.row < b.row;
        return a.col < b.col;
    });
    const float side = 1.0f / kGrid;
    std::vector<std::array<float, 4>> out;
    out.reserve(cells.size());
    for (const Cell& c : cells)
        out.push_back({ c.col * side, c.row * side, (c.col + 1) * side, (c.row + 1) * side });
    return out;
}

// The incoming page revealed by a diagonal sweep: a point is revealed once its
// distance along the diagonal, (x + y) / 2, is within t (vertical strips).
inline std::vector<Piece> diagonalSweep(float t)
{
    std::vector<Piece> out;
    const float w = 1.0f / kDiagonalStrips;
    for (int k = 0; k < kDiagonalStrips; ++k) {
        const float x0 = k * w;
        const float h = std::clamp(2.0f * t - (x0 + w / 2.0f), 0.0f, 1.0f);
        if (h <= 0.0f) continue;
        const float r[4] = { x0, 0.0f, x0 + w, h };
        out.push_back(at(r));
    }
    return out;
}

// The incoming page revealed by a straight sweep in `direction` at t.
inline std::vector<Piece> swept(int direction, float t)
{
    switch (direction) {
    case 90: { const float r[4] = { 0.0f, 1.0f - t, 1.0f, 1.0f }; return { at(r) }; }
    case 180: { const float r[4] = { 1.0f - t, 0.0f, 1.0f, 1.0f }; return { at(r) }; }
    case 270: { const float r[4] = { 0.0f, 0.0f, 1.0f, t }; return { at(r) }; }
    case 315: return diagonalSweep(t);
    default: { const float r[4] = { 0.0f, 0.0f, t, 1.0f }; return { at(r) }; }
    }
}

} // namespace detail

// The picture of `effect` at progress t (0: outgoing alone; 1: incoming alone;
// anything else clamped). Pieces never leave the page box.
inline Frame frame(Effect effect, const EffectParams& p, float t)
{
    using namespace detail;
    if (!std::isfinite(t)) t = 1.0f;
    t = std::clamp(t, 0.0f, 1.0f);
    Frame f;
    if (t <= 0.0f) { f.outgoing = { whole(1.0f) }; return f; }
    if (t >= 1.0f) { f.incoming = { whole(1.0f) }; return f; }
    auto overOld = [](std::vector<Piece> incoming) {
        Frame fr;
        fr.outgoing = { whole(1.0f) };
        fr.incoming = std::move(incoming);
        return fr;
    };
    switch (effect) {
    case Effect::Replace:
        f.incoming = { whole(1.0f) };
        return f;
    case Effect::Fade:
        f.outgoing = { whole(1.0f) };
        f.incoming = { whole(t) };
        return f;
    case Effect::Wipe:
        return overOld(swept(p.direction, t));
    case Effect::Split: {
        const float h = t / 2.0f;
        std::vector<Piece> bands;
        auto band = [&](float x0, float y0, float x1, float y1) { const float r[4] = { x0, y0, x1, y1 }; bands.push_back(at(r)); };
        if (p.horizontal && p.inward) { band(0, 0, 1, h); band(0, 1 - h, 1, 1); }
        else if (p.horizontal) { band(0, 0.5f - h, 1, 0.5f + h); }
        else if (p.inward) { band(0, 0, h, 1); band(1 - h, 0, 1, 1); }
        else { band(0.5f - h, 0, 0.5f + h, 1); }
        return overOld(bands);
    }
    case Effect::Blinds: {
        const float w = 1.0f / kBlinds;
        std::vector<Piece> strips;
        for (int k = 0; k < kBlinds; ++k) {
            const float a = k * w;
            if (p.horizontal) { const float r[4] = { 0.0f, a, 1.0f, a + t * w }; strips.push_back(at(r)); }
            else { const float r[4] = { a, 0.0f, a + t * w, 1.0f }; strips.push_back(at(r)); }
        }
        return overOld(strips);
    }
    case Effect::Box: {
        const float h = t / 2.0f;
        std::vector<Piece> pieces;
        auto band = [&](float x0, float y0, float x1, float y1) { const float r[4] = { x0, y0, x1, y1 }; pieces.push_back(at(r)); };
        if (p.inward) {
            band(0, 0, 1, h); band(0, 1 - h, 1, 1);
            band(0, h, h, 1 - h); band(1 - h, h, 1, 1 - h);
        } else {
            band(0.5f - h, 0.5f - h, 0.5f + h, 0.5f + h);
        }
        return overOld(pieces);
    }
    case Effect::Dissolve: {
        std::vector<float> keys(kGrid * kGrid);
        for (int i = 0; i < kGrid * kGrid; ++i) keys[static_cast<size_t>(i)] = static_cast<float>(hash32(static_cast<uint32_t>(i)));
        const auto cells = cellsInOrder(keys);
        const size_t shown = std::min(cells.size(), static_cast<size_t>(std::round(t * static_cast<float>(cells.size()))));
        std::vector<Piece> pieces;
        for (size_t i = 0; i < shown; ++i) pieces.push_back(at(cells[i].data()));
        return overOld(pieces);
    }
    case Effect::Glitter: {
        std::vector<float> keys(kGrid * kGrid);
        for (int row = 0; row < kGrid; ++row)
            for (int col = 0; col < kGrid; ++col) {
                const float x = (col + 0.5f) / kGrid, y = (row + 0.5f) / kGrid;
                float along = 0.0f;
                switch (p.direction) {
                case 90: along = 1.0f - y; break;
                case 180: along = 1.0f - x; break;
                case 270: along = y; break;
                case 315: along = (x + y) / 2.0f; break;
                default: along = x; break;
                }
                const int i = row * kGrid + col;
                keys[static_cast<size_t>(i)] = along + static_cast<float>(hash32(static_cast<uint32_t>(i) + 977u) % 1000u) / 4000.0f;
            }
        const auto cells = cellsInOrder(keys);
        const size_t shown = std::min(cells.size(), static_cast<size_t>(std::round(t * static_cast<float>(cells.size()))));
        std::vector<Piece> pieces;
        for (size_t i = 0; i < shown; ++i) pieces.push_back(at(cells[i].data()));
        return overOld(pieces);
    }
    case Effect::Push: {
        float dx = 0, dy = 0, ux = 0, uy = 0;
        offsetDir(p.direction, t, dx, dy);
        offsetDir(p.direction, 1.0f, ux, uy);
        Piece a, b;
        if (shifted(dx, dy, a)) f.outgoing.push_back(a);
        if (shifted(dx - ux, dy - uy, b)) f.incoming.push_back(b);
        return f;
    }
    case Effect::Cover: {
        float dx = 0, dy = 0, ux = 0, uy = 0;
        offsetDir(p.direction, t, dx, dy);
        offsetDir(p.direction, 1.0f, ux, uy);
        Piece b;
        std::vector<Piece> in;
        if (shifted(dx - ux, dy - uy, b)) in.push_back(b);
        return overOld(in);
    }
    case Effect::Uncover: {
        float dx = 0, dy = 0;
        offsetDir(p.direction, t, dx, dy);
        Piece a;
        if (shifted(dx, dy, a)) f.outgoing.push_back(a);
        f.incoming = { whole(1.0f) };
        return f;
    }
    case Effect::Fly: {
        const int dir = flyDirection(p);
        const float scale = (std::isfinite(p.scale) && p.scale > 0.0f) ? std::min(p.scale, 1.0f) : 1.0f;
        auto flight = [&](float k, bool leaving, Piece& out) {
            const float s = scale + (1.0f - scale) * k;
            float dx = 0.0f, dy = 0.0f;
            if (dir >= 0) {
                float ox = 0, oy = 0;
                offsetDir(dir, 1.0f - k, ox, oy);
                if (leaving) { dx = ox; dy = oy; } else { dx = -ox; dy = -oy; }
            }
            const float half = s / 2.0f;
            const float d0 = 0.5f - half + dx, d1 = 0.5f - half + dy;
            const float d2 = 0.5f + half + dx, d3 = 0.5f + half + dy;
            const float cx0 = std::max(d0, 0.0f), cy0 = std::max(d1, 0.0f);
            const float cx1 = std::min(d2, 1.0f), cy1 = std::min(d3, 1.0f);
            if (cx1 - cx0 <= 0.0f || cy1 - cy0 <= 0.0f || s <= 0.0f) return false;
            out.dst[0] = cx0; out.dst[1] = cy0; out.dst[2] = cx1; out.dst[3] = cy1;
            out.src[0] = (cx0 - d0) / s; out.src[1] = (cy0 - d1) / s;
            out.src[2] = (cx1 - d0) / s; out.src[3] = (cy1 - d1) / s;
            out.alpha = 1.0f;
            return true;
        };
        Piece pc;
        if (p.inward) {
            f.outgoing = { whole(1.0f) };
            if (flight(t, false, pc)) f.incoming.push_back(pc);
        } else {
            if (flight(1.0f - t, true, pc)) f.outgoing.push_back(pc);
            f.incoming = { whole(1.0f) };
        }
        return f;
    }
    }
    f.incoming = { whole(1.0f) };
    return f;
}

} // namespace pdfbin::transition
