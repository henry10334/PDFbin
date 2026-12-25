// PDFbin - text layer algorithms. Port of pdfcraft crates/render/src/text.rs (`PageText`):
// glyph_at, nearest (with its gutter and barcode rules), word_at, line_at, line_rects /
// glyph_rects (merged_rects), glyphs_in, column_text, text_of, line_span, and the table-row
// heuristics behind rows_between: visual_between, gutter_strip, running_text_beside,
// barcode_lines (order.rs `barcode_rows`), cell_rows and side_by_side.
#include "core/text/text_page.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <tuple>

namespace pdfbin::text {

namespace {

// pdfcraft text/device.rs: a writing direction whose y part exceeds this is turned text.
constexpr float kWordGap = 0.15f;
// pdfcraft text/device.rs: a gap of this many line heights between two glyphs parts two cells
// (a word gap is about a third of a line height).
constexpr float kCellGap = 3.0f;
// text.rs: line heights above and below a point (or a one-row drag) looked over for a gutter.
constexpr float kGutterRows = 4.0f;
// The share of a row selection's visual rows that must have cells side by side for the rows to be
// a table's: a column of running text beside a sidebar has such cells on only some of its rows.
constexpr float kRowCells = 0.75f;
// A gap of this many line heights between two glyphs of a row parts two cells.
constexpr float kRowCellGap = 2.0f;
// Running text is at least this many line heights wide; terms, labels and narrow cells are not.
constexpr float kRunningTextEms = 8.0f;
// The share of a column's width its running text's lines may fall short of its edges by.
constexpr float kRunningTextRag = 0.2f;
// Lines a selection compares pairwise to tell a table from running text.
constexpr size_t kSideBySideLines = 256;
// order.rs: a barcode's rows of one glyph count, height, left and right, at least this many.
constexpr size_t kBarcodeRows = 4;
constexpr size_t kBarcodeRowGlyphs = 8;
constexpr float kInfinity = std::numeric_limits<float>::infinity();

geom::PageRect boxOf(const TextGlyph& g) noexcept
{
    return geom::PageRect::make(g.x0, g.y0, g.x1, g.y1);
}

void unite(geom::PageRect& r, const geom::PageRect& b) noexcept
{
    r.x0 = std::min(r.x0, b.x0);
    r.y0 = std::min(r.y0, b.y0);
    r.x1 = std::max(r.x1, b.x1);
    r.y1 = std::max(r.y1, b.y1);
}

bool isBlank(const TextGlyph& g) noexcept
{
    if (g.text.empty())
        return true;
    // One codepoint per glyph; ASCII whitespace (space, tab, CR, LF) is a blank.
    const unsigned char c = static_cast<unsigned char>(g.text[0]);
    return g.text.size() == 1 && (c == ' ' || c == '\t' || c == '\r' || c == '\n');
}

// (x, y) lies in or on the convex quadrilateral, whichever way it winds; no area holds nothing.
bool quadContains(const TextGlyph& g, float x, float y) noexcept
{
    bool positive = false, negative = false;
    for (int k = 0; k < 4; ++k) {
        const int n = (k + 1) & 3;
        const float cross = (g.qx[n] - g.qx[k]) * (y - g.qy[k]) - (g.qy[n] - g.qy[k]) * (x - g.qx[k]);
        if (std::isnan(cross))
            return false;
        positive = positive || cross > 0.0f;
        negative = negative || cross < 0.0f;
    }
    return positive != negative;
}

float centreDistance(const TextGlyph& g, float x, float y) noexcept
{
    const float cx = (g.qx[0] + g.qx[1] + g.qx[2] + g.qx[3]) * 0.25f;
    const float cy = (g.qy[0] + g.qy[1] + g.qy[2] + g.qy[3]) * 0.25f;
    const float dx = cx - x, dy = cy - y;
    return dx * dx + dy * dy;
}

// ---- table rows (text.rs) --------------------------------------------------------------------

bool isRtl(uint32_t c) noexcept
{
    return (c >= 0x0590 && c <= 0x08FF) || (c >= 0xFB1D && c <= 0xFDFF) || (c >= 0xFE70 && c <= 0xFEFF) ||
           (c >= 0x10800 && c <= 0x10FFF) || (c >= 0x1E800 && c <= 0x1EFFF);
}

// The first code point of a glyph's UTF-8 text.
uint32_t firstCodePoint(const std::string& text) noexcept
{
    const unsigned char* p = reinterpret_cast<const unsigned char*>(text.data());
    if (text.empty())
        return 0;
    if (p[0] < 0x80)
        return p[0];
    const size_t n = (p[0] & 0xE0) == 0xC0 ? 1 : (p[0] & 0xF0) == 0xE0 ? 2 : (p[0] & 0xF8) == 0xF0 ? 3 : 0;
    uint32_t c = n ? (p[0] & (0xFF >> (n + 1))) : p[0];
    for (size_t k = 1; k <= n && k < text.size(); ++k)
        c = (c << 6) | (p[k] & 0x3F);
    return c;
}

float centreY(const TextGlyph& g) noexcept
{
    return (g.y0 + g.y1) * 0.5f;
}

// The lines that are rows of a barcode drawn with a font (a QR or Aztec code), as the layout
// finds them: runs of at least kBarcodeRows rows of one glyph count, height, left and right
// (text.rs `barcode_lines` over order.rs `barcode_rows`).
std::set<uint32_t> barcodeLines(const PageText& t)
{
    struct Run {
        uint32_t line;
        size_t count;
        float x0, y0, x1, y1;
    };
    std::vector<Run> runs;
    const size_t n = std::min(t.glyphs.size(), t.lineOf.size());
    for (size_t i = 0; i < n; ++i) {
        const TextGlyph& g = t.glyphs[i];
        if (!runs.empty() && runs.back().line == t.lineOf[i]) {
            Run& r = runs.back();
            r.count += 1;
            r.x0 = std::min(r.x0, g.x0);
            r.y0 = std::min(r.y0, g.y0);
            r.x1 = std::max(r.x1, g.x1);
            r.y1 = std::max(r.y1, g.y1);
        } else {
            runs.push_back(Run{ t.lineOf[i], 1, g.x0, g.y0, g.x1, g.y1 });
        }
    }
    // Positions to an eighth of a point: a barcode's rows are placed exactly.
    const auto q = [](float v) { return static_cast<long long>(std::llround(v * 8.0f)); };
    std::map<std::tuple<size_t, long long, long long, long long>, std::vector<size_t>> stacks;
    for (size_t k = 0; k < runs.size(); ++k) {
        const Run& r = runs[k];
        if (r.count >= kBarcodeRowGlyphs && std::isfinite(r.x0) && std::isfinite(r.y0) && std::isfinite(r.x1) && std::isfinite(r.y1))
            stacks[{ r.count, q(r.x0), q(r.x1), q(r.y1 - r.y0) }].push_back(k);
    }
    std::vector<bool> barcode(runs.size(), false);
    for (auto& [key, stack] : stacks) {
        if (stack.size() < kBarcodeRows)
            continue;
        std::sort(stack.begin(), stack.end(), [&](size_t a, size_t b) { return runs[a].y0 < runs[b].y0; });
        size_t start = 0;
        for (size_t k = 1; k <= stack.size(); ++k) {
            const Run& above = runs[stack[k - 1]];
            const bool flush = k < stack.size() && std::fabs(runs[stack[k]].y0 - above.y1) <= (above.y1 - above.y0) * 0.05f;
            if (!flush) {
                if (k - start >= kBarcodeRows)
                    for (size_t m = start; m < k; ++m)
                        barcode[stack[m]] = true;
                start = k;
            }
        }
    }
    std::set<uint32_t> out;
    for (size_t k = 0; k < runs.size(); ++k)
        if (barcode[k])
            out.insert(runs[k].line);
    return out;
}

// Whether a column gutter lies between `x0` and `x1` (either order) in the rows whose centres lie
// between `top` and `bottom`: a vertical strip at least `width` wide that no glyph of those rows
// crosses, with at least two lines of text on each side of it between `x0` and `x1`, or beyond
// either when the strip reaches it (text.rs `gutter_strip`). The gap a justified line leaves
// between two words has only that line beyond it.
std::optional<std::pair<float, float>> gutterStrip(const PageText& t, float x0, float x1, float top, float bottom, float width)
{
    const float lo = std::min(x0, x1), hi = std::max(x0, x1);
    if (!(hi - lo >= width && width > 0.0f))
        return std::nullopt;
    // The rows' glyphs as (centre, left, right), top to bottom.
    std::vector<std::tuple<float, float, float>> rows;
    for (const TextGlyph& g : t.glyphs) {
        const float cy = centreY(g);
        if (cy >= top && cy <= bottom)
            rows.emplace_back(cy, g.x0, g.x1);
    }
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return std::get<0>(a) < std::get<0>(b); });
    // Two lines of text on each side of the strip: glyphs whose centres lie within half a width
    // of the previous one's are on its line.
    const auto linesBeside = [&](const auto& side) {
        size_t lines = 0;
        float last = -kInfinity;
        for (const auto& [cy, a, b] : rows) {
            if (!side(a, b))
                continue;
            if (cy - last > width * 0.5f)
                ++lines;
            last = cy;
        }
        return lines;
    };
    // Text within lo..hi counts, so a column beyond the span parts nothing inside it; but a strip
    // running on to either end, where the point is out in a gap, is a gutter if a column lies
    // beyond it.
    const auto parted = [&](float g0, float g1) {
        const float left = g0 <= lo ? -kInfinity : lo;
        const float right = g1 >= hi ? kInfinity : hi;
        return linesBeside([&](float, float b) { return b >= left && b <= g0; }) >= 2 &&
               linesBeside([&](float a, float) { return a >= g1 && a <= right; }) >= 2;
    };
    std::vector<std::pair<float, float>> spans;
    for (const auto& [cy, a, b] : rows) {
        (void)cy;
        if (b > lo && a < hi)
            spans.emplace_back(a, b);
    }
    std::sort(spans.begin(), spans.end());
    float covered = lo;
    for (const auto& [s0, s1] : spans) {
        if (s0 - covered >= width && parted(covered, s0))
            return std::pair{ covered, s0 };
        covered = std::max(covered, s1);
    }
    if (hi - covered >= width && parted(covered, hi))
        return std::pair{ covered, hi };
    return std::nullopt;
}

// Whether the lines between `top` and `bottom` on each side of the gutter `g0..g1` are running
// text: one column a side (no two lines side by side), most of its lines (at least half:
// paragraphs' first and last lines fall short) starting and ending at about the same place, at
// least half as wide as the gutter and kRunningTextEms line heights wide (text.rs
// `running_text_beside`). Table cells, terms and form labels are short or ragged beside a wide
// gap, or sit several to a row.
bool runningTextBeside(const PageText& t, float g0, float g1, float lo, float hi, float top, float bottom)
{
    std::map<uint32_t, geom::PageRect> lines;
    const size_t n = std::min(t.glyphs.size(), t.lineOf.size());
    for (size_t i = 0; i < n; ++i) {
        const TextGlyph& g = t.glyphs[i];
        const float cy = centreY(g);
        if (!(cy >= top && cy <= bottom) || isBlank(g))
            continue;
        auto it = lines.find(t.lineOf[i]);
        if (it == lines.end())
            lines.emplace(t.lineOf[i], boxOf(g));
        else
            unite(it->second, boxOf(g));
    }
    const float gutter = g1 - g0;
    const auto column = [&](const std::vector<geom::PageRect>& side) {
        const size_t count = side.size();
        if (count < 2)
            return false;
        float x0 = kInfinity, x1 = -kInfinity;
        for (const geom::PageRect& r : side) {
            x0 = std::min(x0, r.x0);
            x1 = std::max(x1, r.x1);
        }
        const float w = x1 - x0;
        bool oneARow = true;
        for (size_t k = 0; k < side.size() && oneARow; ++k) {
            const float ca = (side[k].y0 + side[k].y1) * 0.5f;
            for (size_t m = k + 1; m < side.size(); ++m) {
                const float cb = (side[m].y0 + side[m].y1) * 0.5f;
                if ((side[m].y0 <= ca && ca <= side[m].y1) || (side[k].y0 <= cb && cb <= side[k].y1)) {
                    oneARow = false;
                    break;
                }
            }
        }
        size_t starts = 0, ends = 0;
        float tallest = 0.0f;
        for (const geom::PageRect& r : side) {
            if (r.x0 <= x0 + w * kRunningTextRag)
                ++starts;
            if (r.x1 >= x1 - w * kRunningTextRag)
                ++ends;
            tallest = std::max(tallest, r.y1 - r.y0);
        }
        return oneARow && w >= gutter * 0.5f && w >= tallest * kRunningTextEms && starts * 2 >= count && ends * 2 >= count;
    };
    const float reach = std::max(hi, g1 + gutter);
    std::vector<geom::PageRect> left, right;
    for (const auto& [id, r] : lines) {
        (void)id;
        if (r.x1 <= g0 && r.x1 >= lo)
            left.push_back(r);
        if (r.x0 >= g1 && r.x0 <= reach)
            right.push_back(r);
    }
    return left.size() <= kSideBySideLines && right.size() <= kSideBySideLines && column(left) && column(right);
}

// The visual rows of the visible glyphs `glyphs` (by vertical position, whichever lines they
// belong to), as how many have two or more cells (a gap of kRowCellGap line heights between
// glyphs) and how many there are (text.rs `cell_rows`).
std::pair<size_t, size_t> cellRows(const PageText& t, const std::vector<size_t>& glyphs)
{
    struct Ink {
        float cy, x0, x1, h;
    };
    std::vector<Ink> ink;
    for (size_t i : glyphs) {
        if (i >= t.glyphs.size() || isBlank(t.glyphs[i]))
            continue;
        const TextGlyph& g = t.glyphs[i];
        ink.push_back(Ink{ centreY(g), g.x0, g.x1, g.y1 - g.y0 });
    }
    std::sort(ink.begin(), ink.end(), [](const Ink& a, const Ink& b) { return a.cy < b.cy; });
    size_t rows = 0, multi = 0, start = 0;
    while (start < ink.size()) {
        // A row runs while the centres stay within 0.6 line heights of the row's first glyph.
        const float cy0 = ink[start].cy, h0 = std::max(ink[start].h, 0.1f);
        size_t end = start + 1;
        while (end < ink.size() && std::fabs(ink[end].cy - cy0) <= h0 * 0.6f)
            ++end;
        std::vector<std::pair<float, float>> row;
        for (size_t k = start; k < end; ++k)
            row.emplace_back(ink[k].x0, ink[k].x1);
        std::sort(row.begin(), row.end());
        float reach = -kInfinity;
        bool gap = false;
        for (const auto& [x0, x1] : row) {
            const bool wide = std::isfinite(reach) && x0 - reach > h0 * kRowCellGap;
            reach = std::max(reach, x1);
            if (wide)
                gap = true;
        }
        ++rows;
        multi += gap ? 1 : 0;
        start = end;
    }
    return { multi, rows };
}

// Whether two of the lines `glyphs` fall on sit side by side on one row, as table cells do.
// Only the first kSideBySideLines lines are compared (text.rs `side_by_side`).
bool sideByExample(const PageText& t, const std::vector<size_t>& glyphs)
{
    std::vector<std::pair<uint32_t, geom::PageRect>> lines;
    const size_t n = std::min(t.glyphs.size(), t.lineOf.size());
    for (size_t i : glyphs) {
        if (i >= n)
            continue;
        const geom::PageRect box = boxOf(t.glyphs[i]);
        if (!lines.empty() && lines.back().first == t.lineOf[i]) {
            unite(lines.back().second, box);
        } else if (lines.size() >= kSideBySideLines) {
            break;
        } else {
            lines.emplace_back(t.lineOf[i], box);
        }
    }
    for (size_t k = 0; k < lines.size(); ++k) {
        const geom::PageRect& a = lines[k].second;
        const float ca = (a.y0 + a.y1) * 0.5f;
        for (size_t m = k + 1; m < lines.size(); ++m) {
            const geom::PageRect& b = lines[m].second;
            const float cb = (b.y0 + b.y1) * 0.5f;
            if (b.y0 <= ca && ca <= b.y1 && a.y0 <= cb && cb <= a.y1)
                return true;
        }
    }
    return false;
}

} // namespace

std::string PageText::textOf(size_t first, size_t end) const
{
    std::string s;
    uint32_t prevLine = 0;
    bool havePrev = false;
    const size_t stop = std::min(end, glyphs.size());
    for (size_t i = first; i < stop; ++i) {
        const uint32_t line = i < lineOf.size() ? lineOf[i] : 0;
        if (i != first) {
            if (!havePrev || prevLine != line)
                s += '\n';
            else if (i < spaceBefore.size() && spaceBefore[i])
                s += ' ';
        }
        s += glyphs[i].text;
        prevLine = line;
        havePrev = true;
    }
    return s;
}

std::optional<size_t> PageText::glyphAt(float x, float y) const
{
    for (size_t i = 0; i < glyphs.size(); ++i) {
        const TextGlyph& g = glyphs[i];
        if (x >= g.x0 && x <= g.x1 && y >= g.y0 && y <= g.y1)
            return i;
    }
    // Between words on a line: the line's band from its first to its last glyph counts as text
    // (the word gaps hold no glyph, so the I-beam would otherwise flicker while moving along a
    // sentence). The glyph reported is the nearest one, which is on that row.
    const size_t n = std::min(glyphs.size(), lineOf.size());
    size_t i = 0;
    while (i < n) {
        const uint32_t line = lineOf[i];
        size_t j = i;
        geom::PageRect band = boxOf(glyphs[i]);
        while (j + 1 < n && lineOf[j + 1] == line) {
            ++j;
            unite(band, boxOf(glyphs[j]));
        }
        if (x >= band.x0 && x <= band.x1 && y >= band.y0 && y <= band.y1)
            return nearest(x, y);
        i = j + 1;
    }
    return std::nullopt;
}

std::optional<size_t> PageText::nearest(float x, float y) const
{
    // A glyph whose drawn em box (quad) holds the point wins: skewed or turned text has bounding
    // boxes wider than the glyphs, so the box of the letter before overlaps this one and would
    // otherwise be found first (pdfcraft #3693). The one with the closest centre among those.
    std::optional<size_t> inside;
    float insideDistance = 0.0f;
    for (size_t i = 0; i < glyphs.size(); ++i) {
        if (!quadContains(glyphs[i], x, y))
            continue;
        const float c = centreDistance(glyphs[i], x, y);
        if (!inside || c < insideDistance) {
            inside = i;
            insideDistance = c;
        }
    }
    if (inside)
        return inside;

    // Otherwise the nearest bounding box wins, vertical distance weighing more (a point beside a
    // line takes that line, not the next one); a tie goes to the glyph whose centre is closer.
    std::optional<size_t> onRow, any;               // onRow: level with the glyph (dy == 0)
    float onRowD = 0.0f, onRowC = 0.0f, anyD = 0.0f, anyC = 0.0f;
    for (size_t i = 0; i < glyphs.size(); ++i) {
        const TextGlyph& g = glyphs[i];
        const float dx = x < g.x0 ? g.x0 - x : x > g.x1 ? x - g.x1 : 0.0f;
        const float dy = y < g.y0 ? g.y0 - y : y > g.y1 ? y - g.y1 : 0.0f;
        const float c = centreDistance(g, x, y);
        if (dy == 0.0f && (!onRow || dx < onRowD || (dx == onRowD && c < onRowC))) {
            onRow = i;
            onRowD = dx;
            onRowC = c;
        }
        const float d = dx + dy * 3.0f;
        if (!any || d < anyD || (d == anyD && c < anyC)) {
            any = i;
            anyD = d;
            anyC = c;
        }
    }
    // The point sits in the leading right beside another line (within half its height), and a
    // gutter parts it from the row level with it: that row is another column's, and the nearer
    // line is the one beside the point. Nor is a point beside a barcode drawn with a font taken by
    // the code's row level with it: such a code has a row at every height beside it.
    if (onRow && any && *onRow != *any) {
        const size_t r = *onRow, i = *any;
        const TextGlyph& g = glyphs[r];
        const TextGlyph& n = glyphs[i];
        const float beside = std::max(n.y0 - y, y - n.y1) <= (n.y1 - n.y0) * 0.5f;
        const float h = g.y1 - g.y0;
        const bool towardRight = x > g.x1;
        // From the far end of the row's line, so its column's shorter lines count too.
        const std::optional<std::pair<float, float>> span = lineSpan(r);
        const float from = span ? (towardRight ? span->first : span->second) : (towardRight ? g.x1 : g.x0);
        const float reach = h * kGutterRows;
        const bool offBarcode = span && !(x >= span->first && x <= span->second) && r < lineOf.size() &&
                                barcodeLines(*this).count(lineOf[r]) != 0;
        if (offBarcode || (beside && gutterStrip(*this, from, x, y - reach, y + reach, h).has_value()))
            return i;
        return r;
    }
    return onRow ? onRow : any;
}

std::optional<GlyphRange> PageText::wordAt(size_t i) const
{
    if (i >= glyphs.size())
        return std::nullopt;
    const auto blank = [&](size_t k) { return k >= glyphs.size() || isBlank(glyphs[k]); };
    // Glyph k (>= 1) follows glyph k - 1 with no word gap or line break between them.
    const auto joined = [&](size_t k) {
        return k >= 1 && k < glyphs.size() && !(k < spaceBefore.size() && spaceBefore[k]) &&
               lineOf[k - 1] == lineOf[k];
    };
    size_t first = i;
    while (first > 0 && joined(first) && !blank(first - 1))
        --first;
    size_t last = i;
    while (joined(last + 1) && !blank(last + 1))
        ++last;
    return GlyphRange{ first, last + 1 };
}

std::optional<GlyphRange> PageText::lineAt(size_t i) const
{
    if (i >= glyphs.size() || i >= lineOf.size())
        return std::nullopt;
    const uint32_t line = lineOf[i];
    size_t first = i;
    while (first > 0 && lineOf[first - 1] == line)
        --first;
    size_t last = i;
    while (last + 1 < lineOf.size() && lineOf[last + 1] == line)
        ++last;
    return GlyphRange{ first, last + 1 };
}

std::vector<geom::PageRect> PageText::lineRects(size_t first, size_t end) const
{
    // One rectangle per run of consecutive glyphs on one line; a run stops at a skipped glyph, so
    // the rectangle never covers text that is not selected (pdfcraft `merged_rects`).
    std::vector<geom::PageRect> out;
    std::vector<uint32_t> outLine;
    std::vector<size_t> outLast;
    const size_t stop = std::min(end, std::min(glyphs.size(), lineOf.size()));
    for (size_t i = first; i < stop; ++i) {
        const geom::PageRect b = boxOf(glyphs[i]);
        if (!out.empty() && outLine.back() == lineOf[i] && outLast.back() + 1 == i) {
            outLast.back() = i;
            unite(out.back(), b);
        } else {
            out.push_back(b);
            outLine.push_back(lineOf[i]);
            outLast.push_back(i);
        }
    }
    return out;
}

std::vector<geom::PageRect> PageText::glyphRects(const std::vector<size_t>& indices) const
{
    std::vector<geom::PageRect> out;
    std::vector<uint32_t> outLine;
    std::vector<size_t> outLast;
    for (const size_t i : indices) {
        if (i >= glyphs.size() || i >= lineOf.size())
            break;
        const geom::PageRect b = boxOf(glyphs[i]);
        if (!out.empty() && outLine.back() == lineOf[i] && outLast.back() + 1 == i) {
            outLast.back() = i;
            unite(out.back(), b);
        } else {
            out.push_back(b);
            outLine.push_back(lineOf[i]);
            outLast.push_back(i);
        }
    }
    return out;
}

std::vector<size_t> PageText::glyphsIn(float ax, float ay, float bx, float by) const
{
    // A glyph only partly inside counts when its centre is, so a rectangle drawn a little into
    // the next column does not pick up the edge of its text.
    const float x0 = std::min(ax, bx), x1 = std::max(ax, bx);
    const float y0 = std::min(ay, by), y1 = std::max(ay, by);
    std::vector<size_t> out;
    for (size_t i = 0; i < glyphs.size(); ++i) {
        const TextGlyph& g = glyphs[i];
        const float cx = (g.x0 + g.x1) * 0.5f, cy = (g.y0 + g.y1) * 0.5f;
        if (cx >= x0 && cx <= x1 && cy >= y0 && cy <= y1)
            out.push_back(i);
    }
    return out;
}

std::string PageText::columnText(const std::vector<size_t>& indices) const
{
    // The selected glyphs of each line with their box. A line is cut where a gap wider than one
    // run of text can hold separates two glyphs, so table cells keep their tab.
    struct Piece {
        std::vector<size_t> members;
        geom::PageRect bb;
    };
    std::vector<Piece> lines;
    std::vector<uint32_t> lineIds;
    const TextGlyph* previous = nullptr;
    bool vertical = false;
    for (const size_t i : indices) {
        if (i >= glyphs.size() || i >= lineOf.size())
            continue;
        const TextGlyph& g = glyphs[i];
        if (std::fabs(g.dirY) > kWordGap)
            vertical = true;
        const bool apart = previous && (g.x0 - previous->x1 >= kCellGap * std::max(previous->y1 - previous->y0, g.y1 - g.y0));
        const geom::PageRect b = boxOf(g);
        if (!lines.empty() && lineIds.back() == lineOf[i] && !apart) {
            lines.back().members.push_back(i);
            unite(lines.back().bb, b);
        } else {
            lines.push_back(Piece{ { i }, b });
            lineIds.push_back(lineOf[i]);
        }
        previous = &g;
    }
    const auto pieceText = [&](const std::vector<size_t>& members) {
        std::string s;
        size_t prev = 0;
        bool havePrev = false;
        for (const size_t i : members) {
            const bool gap = (i < spaceBefore.size() && spaceBefore[i]) || (havePrev && prev + 1 != i);
            if (havePrev && gap)
                s += ' ';
            s += glyphs[i].text;
            prev = i;
            havePrev = true;
        }
        return s;
    };
    // Turned text (CJK vertical writing, a page shown turned): rows mean nothing, the lines come
    // out one per row in reading order.
    if (vertical) {
        std::string out;
        for (const Piece& line : lines) {
            if (!out.empty())
                out += '\n';
            out += pieceText(line.members);
        }
        return out;
    }
    // Rows: a line joins the row whose first line its vertical centre falls within; left to right.
    std::vector<size_t> order(lines.size());
    for (size_t k = 0; k < order.size(); ++k)
        order[k] = k;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return (lines[a].bb.y0 + lines[a].bb.y1) < (lines[b].bb.y0 + lines[b].bb.y1);
    });
    struct Row {
        float top, bottom;
        std::vector<size_t> members;
    };
    std::vector<Row> rows;
    for (const size_t k : order) {
        const geom::PageRect& bb = lines[k].bb;
        const float cy = (bb.y0 + bb.y1) * 0.5f;
        if (!rows.empty() && cy >= rows.back().top && cy <= rows.back().bottom)
            rows.back().members.push_back(k);
        else
            rows.push_back(Row{ bb.y0, bb.y1, { k } });
    }
    std::string out;
    for (const Row& row : rows) {
        std::vector<size_t> members = row.members;
        std::sort(members.begin(), members.end(), [&](size_t a, size_t b) { return lines[a].bb.x0 < lines[b].bb.x0; });
        if (!out.empty())
            out += '\n';
        for (size_t n = 0; n < members.size(); ++n) {
            if (n)
                out += '\t';
            out += pieceText(lines[members[n]].members);
        }
    }
    return out;
}

// ---- table rows and key steps (text.rs `visual_between`, text_selection.rs `word_step` / `line_step`) ----

std::optional<std::pair<float, float>> PageText::lineSpan(size_t i) const
{
    const std::optional<GlyphRange> line = lineAt(i);
    if (!line)
        return std::nullopt;
    float ix0 = kInfinity, ix1 = -kInfinity, sx0 = kInfinity, sx1 = -kInfinity;
    for (size_t k = line->first; k < line->end && k < glyphs.size(); ++k) {
        const TextGlyph& g = glyphs[k];
        sx0 = std::min(sx0, g.x0);
        sx1 = std::max(sx1, g.x1);
        if (!isBlank(g)) {
            ix0 = std::min(ix0, g.x0);
            ix1 = std::max(ix1, g.x1);
        }
    }
    if (ix0 <= ix1)
        return std::pair{ ix0, ix1 };
    return std::pair{ sx0, sx1 };
}

std::optional<std::vector<size_t>> PageText::visualBetween(size_t anchor, size_t head, std::optional<float> headX) const
{
    // A table reads column by column, so a drag across its columns would take the first column
    // down to the drag's end and the next ones from the top, and a row whose cells came apart
    // reads its last cells after the table. Rows are used when reading order strays above or
    // below the rows the drag covers, or when the drag ends in another column than it started
    // in: the two glyphs' lines don't overlap side by side, or the pointer ended past the end of
    // both of them. None otherwise (running text, a drag down one article or table column).
    if (anchor >= glyphs.size() || head >= glyphs.size() || anchor >= lineOf.size() || head >= lineOf.size())
        return std::nullopt;
    const TextGlyph& a = glyphs[anchor];
    const TextGlyph& h = glyphs[head];
    if (lineOf[anchor] == lineOf[head])
        return std::nullopt;
    // Rows mean nothing in vertical writing or turned text: two vertical columns at one height
    // are not a row. Right-to-left rows are still rows.
    const auto horizontal = [](const TextGlyph& g) { return std::fabs(g.dirY) <= kWordGap; };
    if (!horizontal(a) || !horizontal(h))
        return std::nullopt;
    const TextGlyph& upper = centreY(a) <= centreY(h) ? a : h;
    const TextGlyph& lower = centreY(a) <= centreY(h) ? h : a;
    const float top = std::min(upper.y0, lower.y0), bottom = std::max(upper.y1, lower.y1);
    const size_t lo = std::min(anchor, head), hi = std::max(anchor, head);
    bool strays = false;
    for (size_t i = lo; i <= hi && i < glyphs.size(); ++i) {
        const float cy = centreY(glyphs[i]);
        if (!(cy >= top && cy <= bottom))
            strays = true;
    }
    // One row: each one's centre lies within the other's height.
    const auto within = [](float y, const TextGlyph& g) { return g.y0 <= y && y <= g.y1; };
    const bool oneRow = within(centreY(upper), lower) && within(centreY(lower), upper);
    const std::optional<std::pair<float, float>> spanA = lineSpan(anchor), spanH = lineSpan(head);
    // From the anchor to where the pointer ended (or the head glyph), across a gutter no text of
    // these rows crosses: another column. Word gaps in a column, however wide a justified line
    // spreads them, are crossed by the other rows' text. From the far end of the anchor's line, so
    // its column's other lines count wherever along the line the drag started.
    const float toX = headX ? *headX : (h.x0 + h.x1) * 0.5f;
    const float aX = (a.x0 + a.x1) * 0.5f;
    const float from = spanA ? (toX >= aX ? spanA->first : spanA->second) : aX;
    std::optional<std::pair<float, float>> strip = gutterStrip(*this, from, toX, top, bottom, a.y1 - a.y0);
    const bool otherColumn = strip.has_value();
    if (!strays && (oneRow || !otherColumn))
        return std::nullopt;
    // From one column of running text into the next, reading order carries the text on (the rest
    // of one column, then the start of the next); rows would interleave the columns. One row shows
    // too little of the columns, so a drag along one looks at the rows around it.
    const float lh = a.y1 - a.y0;
    const float nearTop = oneRow ? top - lh * kGutterRows : top, nearBottom = oneRow ? bottom + lh * kGutterRows : bottom;
    if (oneRow)
        strip = gutterStrip(*this, from, toX, nearTop, nearBottom, lh);
    if (strip && runningTextBeside(*this, strip->first, strip->second, std::min(from, toX), std::max(from, toX), nearTop, nearBottom))
        return std::nullopt;
    std::vector<size_t> picked;
    if (oneRow) {
        picked = glyphsIn(std::min(a.x0, h.x0), top, std::max(a.x1, h.x1), bottom);
    } else {
        // Rows run left to right from the upper end; other writing keeps reading order.
        const auto ltr = [](const TextGlyph& g) {
            return g.dirX > 0.0f && std::fabs(g.dirY) <= kWordGap && !isRtl(firstCodePoint(g.text));
        };
        if (!ltr(upper) || !ltr(lower) || !spanA || !spanH)
            return std::nullopt;
        // The rows take only lines reaching into the columns the drag went through: none left of
        // everywhere it has been (the column beside a right-hand one), and, when it stayed in one
        // column, none right of it either. Across columns, rows run on to their end.
        const bool hasPointer = headX && std::isfinite(*headX);
        const float left = std::min({ spanA->first, spanH->first, hasPointer ? *headX : kInfinity });
        const float right = otherColumn ? kInfinity : std::max({ spanA->second, spanH->second, hasPointer ? *headX : -kInfinity });
        std::map<uint32_t, std::pair<float, float>> lines;
        const size_t n = std::min(glyphs.size(), lineOf.size());
        for (size_t i = 0; i < n; ++i) {
            const float cy = centreY(glyphs[i]);
            if (!(cy >= top && cy <= bottom) || isBlank(glyphs[i]))
                continue;
            auto it = lines.find(lineOf[i]);
            if (it == lines.end())
                lines.emplace(lineOf[i], std::pair{ glyphs[i].x0, glyphs[i].x1 });
            else {
                it->second.first = std::min(it->second.first, glyphs[i].x0);
                it->second.second = std::max(it->second.second, glyphs[i].x1);
            }
        }
        const auto inColumn = [&](uint32_t l) {
            const auto it = lines.find(l);
            if (it == lines.end())
                return false;
            return std::max(it->second.first, left) < std::min(it->second.second, right);
        };
        // Across columns, nearly every row of a table has cells side by side; a column of running
        // text beside a sidebar or a figure caption has many rows with nothing beside them. Rows
        // would interleave the two, so reading order is kept. The whole rows of the band within
        // the columns, not just the glyphs picked.
        if (otherColumn) {
            std::vector<size_t> band;
            for (size_t i = 0; i < n; ++i) {
                const float cy = centreY(glyphs[i]);
                if (cy >= top && cy <= bottom && inColumn(lineOf[i]))
                    band.push_back(i);
            }
            const auto [multi, rows] = cellRows(*this, band);
            if (static_cast<float>(multi) < static_cast<float>(rows) * kRowCells)
                return std::nullopt;
        }
        for (size_t i = 0; i < n; ++i) {
            const TextGlyph& g = glyphs[i];
            const float cx = (g.x0 + g.x1) * 0.5f, cy = centreY(g);
            const bool onTopRow = cy <= upper.y1, onBottomRow = cy >= lower.y0;
            if ((top <= cy && cy <= bottom) && (!onTopRow || cx >= upper.x0) && (!onBottomRow || cx <= lower.x1) && inColumn(lineOf[i]))
                picked.push_back(i);
        }
    }
    // The same glyphs as reading order, in running text: its text is the better copy. In a table
    // (pieces side by side on a row) the rows give the copy its row-by-row order.
    const bool same = !picked.empty() && picked.front() == lo && picked.back() == hi && picked.size() == hi - lo + 1;
    if (same && !sideByExample(*this, picked))
        return std::nullopt;
    if (picked.empty())
        return std::nullopt;
    return picked;
}

size_t PageText::wordStep(size_t head, bool forward) const
{
    const size_t count = glyphs.size();
    if (forward) {
        for (size_t g = head + 1; g < count; ++g) {
            if (const std::optional<GlyphRange> word = wordAt(g)) {
                const size_t end = word->end >= 1 ? word->end - 1 : 0;
                if (end > head)
                    return end;
            }
        }
        return head;
    }
    for (size_t k = head; k-- > 0;) {
        if (const std::optional<GlyphRange> word = wordAt(k)) {
            if (word->first < head)
                return word->first;
        }
    }
    return head;
}

size_t PageText::lineStep(size_t head, bool forward) const
{
    const std::optional<GlyphRange> line = lineAt(head);
    if (!line)
        return head;
    std::optional<GlyphRange> other;
    if (forward) {
        if (line->end < glyphs.size())
            other = lineAt(line->end);
    } else if (line->first >= 1) {
        other = lineAt(line->first - 1);
    }
    if (!other || other->empty())
        return head;
    const size_t at = other->first + (head - line->first);
    return std::min(at, other->end - 1);
}

} // namespace pdfbin::text
