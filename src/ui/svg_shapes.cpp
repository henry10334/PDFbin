#include "ui/svg_shapes.h"
#include <algorithm>
#include <charconv>
#include <string>
#include <string_view>

namespace pdfbin::ui::svg {

namespace {

using std::string_view;

bool isSpace(char c) noexcept { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
bool isSeparator(char c) noexcept { return isSpace(c) || c == ','; }

// Reads the next number in a path data / points list, advancing `i`. Returns false at the end.
bool readNumber(string_view s, size_t& i, float& out) noexcept
{
    while (i < s.size() && isSeparator(s[i]))
        ++i;
    if (i >= s.size())
        return false;
    const char* first = s.data() + i;
    const char* last = s.data() + s.size();
    // from_chars takes the longest valid number, so "1-2" yields 1 and "1.5.5" yields 1.5.
    float v = 0.0f;
    const auto res = std::from_chars(first, last, v, std::chars_format::general);
    if (res.ec != std::errc() || res.ptr == first)
        return false;
    out = v;
    i = static_cast<size_t>(res.ptr - s.data());
    return true;
}

float attrFloat(const char* v, float fallback = 0.0f) noexcept
{
    if (!v)
        return fallback;
    float f = 0.0f;
    const string_view s(v);
    size_t i = 0;
    return readNumber(s, i, f) ? f : fallback;
}

// Adds a circle as two half arcs (sweep clockwise), starting at the right-most point.
void addCircle(std::vector<Shape>& shapes, float cx, float cy, float r) noexcept
{
    Shape& s = shapes.emplace_back();
    s.start = { cx + r, cy };
    Segment a;
    a.kind = Segment::Kind::Arc;
    a.p3 = { cx - r, cy };
    a.rx = a.ry = r;
    a.sweep = true;
    s.segments.push_back(a);
    a.p3 = { cx + r, cy };
    s.segments.push_back(a);
    s.closed = true;
}

void addEllipse(std::vector<Shape>& shapes, float cx, float cy, float rx, float ry) noexcept
{
    Shape& s = shapes.emplace_back();
    s.start = { cx + rx, cy };
    Segment a;
    a.kind = Segment::Kind::Arc;
    a.p3 = { cx - rx, cy };
    a.rx = rx;
    a.ry = ry;
    a.sweep = true;
    s.segments.push_back(a);
    a.p3 = { cx + rx, cy };
    s.segments.push_back(a);
    s.closed = true;
}

void addLineTo(Shape& s, float x, float y) noexcept
{
    Segment seg;
    seg.kind = Segment::Kind::Line;
    seg.p1 = { x, y };
    s.segments.push_back(seg);
}

void addArcTo(Shape& s, float x, float y, float r, bool sweep) noexcept
{
    Segment seg;
    seg.kind = Segment::Kind::Arc;
    seg.p3 = { x, y };
    seg.rx = seg.ry = r;
    seg.sweep = sweep;
    s.segments.push_back(seg);
}

void addRect(std::vector<Shape>& shapes, float x, float y, float w, float h, float rx, float ry) noexcept
{
    if (w <= 0 || h <= 0)
        return;
    float r = rx;
    if (ry > 0 && (rx <= 0 || ry < rx))
        r = ry;
    r = std::min(r, w / 2.0f);
    r = std::min(r, h / 2.0f);
    Shape& s = shapes.emplace_back();
    if (r <= 0.0f) {
        s.start = { x, y };
        addLineTo(s, x + w, y);
        addLineTo(s, x + w, y + h);
        addLineTo(s, x, y + h);
        s.closed = true;
        return;
    }
    s.start = { x + r, y };
    addLineTo(s, x + w - r, y);
    addArcTo(s, x + w, y + r, r, true);
    addLineTo(s, x + w, y + h - r);
    addArcTo(s, x + w - r, y + h, r, true);
    addLineTo(s, x + r, y + h);
    addArcTo(s, x, y + h - r, r, true);
    addLineTo(s, x, y + r);
    addArcTo(s, x + r, y, r, true);
    s.closed = true;
}

// Parses an SVG path `d` attribute into shapes (absolute and relative commands, implicit repeats).
void addPath(std::vector<Shape>& shapes, const char* d) noexcept
{
    const string_view s(d);
    const size_t n = s.size();
    size_t i = 0;
    Point cur{ 0, 0 };
    int shape = -1;                       // index of the shape being drawn, -1 = none yet
    Point cubicControl{ 0, 0 }, quadControl{ 0, 0 };
    char cmd = 0;
    auto number = [&]() -> float {
        float v = 0.0f;
        if (!readNumber(s, i, v)) {
            i = n;                        // malformed: stop
        }
        return v;
    };
    bool prevCubic = false, prevQuad = false;
    while (i < n) {
        if (isSeparator(s[i])) {
            ++i;
            continue;
        }
        const char c = s[i];
        if (c == 'z' || c == 'Z') {
            ++i;
            if (shape >= 0) {
                shapes[static_cast<size_t>(shape)].closed = true;
                cur = shapes[static_cast<size_t>(shape)].start;
            }
            shape = -1;                   // a following command without M starts a new figure at `cur`
            cmd = 0;
            continue;
        }
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) {
            cmd = c;
            ++i;
        }
        if (cmd == 0) {
            ++i;                          // stray character: skip
            continue;
        }
        const bool relative = cmd >= 'a' && cmd <= 'z';
        const char up = relative ? static_cast<char>(cmd - ('a' - 'A')) : cmd;
        const float ox = relative ? cur.x : 0.0f, oy = relative ? cur.y : 0.0f;
        auto shapeRef = [&]() -> Shape& {
            if (shape < 0) {
                const Point startAt = cur;
                shapes.emplace_back();
                shape = static_cast<int>(shapes.size()) - 1;
                shapes[static_cast<size_t>(shape)].start = startAt;
            }
            return shapes[static_cast<size_t>(shape)];
        };
        switch (up) {
        case 'M': {
            const float x = number() + ox, y = number() + oy;
            cur = { x, y };
            shapes.emplace_back();
            shape = static_cast<int>(shapes.size()) - 1;
            shapes[static_cast<size_t>(shape)].start = cur;
            cmd = relative ? 'l' : 'L';   // further pairs are implicit linetos
            prevCubic = prevQuad = false;
            break;
        }
        case 'L': {
            const float x = number() + ox, y = number() + oy;
            addLineTo(shapeRef(), x, y);
            cur = { x, y };
            prevCubic = prevQuad = false;
            break;
        }
        case 'H': {
            const float x = number() + ox;
            addLineTo(shapeRef(), x, cur.y);
            cur.x = x;
            prevCubic = prevQuad = false;
            break;
        }
        case 'V': {
            const float y = number() + oy;
            addLineTo(shapeRef(), cur.x, y);
            cur.y = y;
            prevCubic = prevQuad = false;
            break;
        }
        case 'C':
        case 'S': {
            float x1, y1;
            if (up == 'C') {
                x1 = number() + ox;
                y1 = number() + oy;
            } else {
                x1 = prevCubic ? 2 * cur.x - cubicControl.x : cur.x;
                y1 = prevCubic ? 2 * cur.y - cubicControl.y : cur.y;
            }
            const float x2 = number() + ox, y2 = number() + oy;
            const float x = number() + ox, y = number() + oy;
            Segment seg;
            seg.kind = Segment::Kind::Cubic;
            seg.p1 = { x1, y1 };
            seg.p2 = { x2, y2 };
            seg.p3 = { x, y };
            shapeRef().segments.push_back(seg);
            cubicControl = { x2, y2 };
            cur = { x, y };
            prevCubic = true;
            prevQuad = false;
            break;
        }
        case 'Q':
        case 'T': {
            float x1, y1;
            if (up == 'Q') {
                x1 = number() + ox;
                y1 = number() + oy;
            } else {
                x1 = prevQuad ? 2 * cur.x - quadControl.x : cur.x;
                y1 = prevQuad ? 2 * cur.y - quadControl.y : cur.y;
            }
            const float x = number() + ox, y = number() + oy;
            Segment seg;
            seg.kind = Segment::Kind::Quadratic;
            seg.p1 = { x1, y1 };
            seg.p2 = { x, y };
            shapeRef().segments.push_back(seg);
            quadControl = { x1, y1 };
            cur = { x, y };
            prevQuad = true;
            prevCubic = false;
            break;
        }
        case 'A': {
            const float rx = number(), ry = number(), rotation = number();
            const float large = number(), sweep = number();
            const float x = number() + ox, y = number() + oy;
            Segment seg;
            seg.kind = Segment::Kind::Arc;
            seg.rx = rx;
            seg.ry = ry;
            seg.rotation = rotation;
            seg.largeArc = large != 0.0f;
            seg.sweep = sweep != 0.0f;
            seg.p3 = { x, y };
            shapeRef().segments.push_back(seg);
            cur = { x, y };
            prevCubic = prevQuad = false;
            break;
        }
        default:
            ++i;                          // unknown command: skip the character
            cmd = 0;
            break;
        }
    }
    // Drop empty figures (a moveto with nothing after it).
    std::vector<Shape> kept;
    kept.reserve(shapes.size());
    for (Shape& figure : shapes) {
        if (!figure.segments.empty())
            kept.push_back(std::move(figure));
    }
    shapes.swap(kept);
}

void addPolyline(std::vector<Shape>& shapes, const char* points, bool closed) noexcept
{
    const string_view s(points);
    size_t i = 0;
    float x = 0, y = 0;
    if (!readNumber(s, i, x) || !readNumber(s, i, y))
        return;
    Shape& sh = shapes.emplace_back();
    sh.start = { x, y };
    while (readNumber(s, i, x) && readNumber(s, i, y))
        addLineTo(sh, x, y);
    sh.closed = closed;
}

constexpr size_t kMaxAttributes = 12;

struct Attributes {
    string_view names[kMaxAttributes];
    string_view values[kMaxAttributes];
    size_t count = 0;
    void add(string_view n, string_view v) noexcept
    {
        if (count < kMaxAttributes) {
            names[count] = n;
            values[count] = v;
            ++count;
        }
    }
    const char* get(const char* name, std::string& storage) const noexcept
    {
        for (size_t k = 0; k < count; ++k) {
            if (names[k] == string_view(name)) {
                storage.assign(values[k]);
                return storage.c_str();
            }
        }
        return nullptr;
    }
};

} // namespace

bool parse(const char* markup, Icon& out) noexcept
{
    out.shapes.clear();
    if (!markup)
        return false;
    const char* p = markup;
    std::string value;
    while (*p) {
        if (*p != '<') {
            ++p;
            continue;
        }
        ++p;
        if (*p == '/') {                  // closing tag: not expected in Lucide output, skip it
            while (*p && *p != '>')
                ++p;
            if (*p)
                ++p;
            continue;
        }
        const char* nameStart = p;
        while (*p && !isSpace(*p) && *p != '>' && *p != '/')
            ++p;
        const string_view tag(nameStart, static_cast<size_t>(p - nameStart));
        Attributes attrs;
        while (*p && *p != '>') {
            if (isSpace(*p) || *p == '/') {
                ++p;
                continue;
            }
            const char* attrStart = p;
            while (*p && !isSpace(*p) && *p != '=' && *p != '>' && *p != '/')
                ++p;
            const string_view attrName(attrStart, static_cast<size_t>(p - attrStart));
            string_view attrValue;
            if (*p == '=') {
                ++p;
                while (isSpace(*p))
                    ++p;
                const char quote = *p;
                if (quote == '"' || quote == '\'') {
                    ++p;
                    const char* vStart = p;
                    while (*p && *p != quote)
                        ++p;
                    attrValue = string_view(vStart, static_cast<size_t>(p - vStart));
                    if (*p)
                        ++p;
                }
            }
            if (!attrName.empty())
                attrs.add(attrName, attrValue);
        }
        if (*p == '>')
            ++p;

        auto num = [&](const char* name, float fallback = 0.0f) { return attrFloat(attrs.get(name, value), fallback); };

        if (tag == "path") {
            if (const char* d = attrs.get("d", value))
                addPath(out.shapes, d);
        } else if (tag == "circle") {
            addCircle(out.shapes, num("cx"), num("cy"), num("r"));
        } else if (tag == "ellipse") {
            addEllipse(out.shapes, num("cx"), num("cy"), num("rx"), num("ry"));
        } else if (tag == "rect") {
            addRect(out.shapes, num("x"), num("y"), num("width"), num("height"), num("rx"), num("ry"));
        } else if (tag == "line") {
            Shape& sh = out.shapes.emplace_back();
            sh.start = { num("x1"), num("y1") };
            addLineTo(sh, num("x2"), num("y2"));
        } else if (tag == "polyline") {
            addPolyline(out.shapes, attrs.get("points", value), false);
        } else if (tag == "polygon") {
            addPolyline(out.shapes, attrs.get("points", value), true);
        }
    }
    return !out.shapes.empty();
}

} // namespace pdfbin::ui::svg
