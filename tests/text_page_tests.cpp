// PDFbin - tests of the text layer (port of pdfcraft crates/render/src/text.rs `PageText`).
// Run by geom_tests.cpp's main (the geom_tests project); returns the number of failed checks.
#include "core/text/text_page.h"
#include <cmath>
#include <cstdio>
#include <string>

using pdfbin::text::GlyphRange;
using pdfbin::text::PageText;
using pdfbin::text::TextGlyph;

namespace {

int g_failed = 0;

void check(bool ok, const char* what)
{
    std::printf("%s: %s\n", what, ok ? "ok" : "FAILED");
    if (!ok)
        ++g_failed;
}

// A glyph `text` with the box (x0, y0, x1, y1) on `line`; its quad is the box.
void addGlyph(PageText& page, const char* text, float x0, float y0, float x1, float y1, uint32_t line, bool spaceBefore)
{
    TextGlyph g;
    g.text = text;
    g.x0 = x0;
    g.y0 = y0;
    g.x1 = x1;
    g.y1 = y1;
    g.qx[0] = x0; g.qy[0] = y0;    // ul
    g.qx[1] = x1; g.qy[1] = y0;    // ur
    g.qx[2] = x1; g.qy[2] = y1;    // lr
    g.qx[3] = x0; g.qy[3] = y1;    // ll
    page.glyphs.push_back(g);
    page.lineOf.push_back(line);
    page.spaceBefore.push_back(spaceBefore);
}

// "Hello world" on line 1 (y 100-112) and "Second line" on line 2 (y 120-132), 10 pt glyphs, a
// 10 pt word gap; `spaceBefore` marks the glyph after each gap and the first of line 2.
PageText twoLines()
{
    PageText page;
    const char* line1 = "Helloworld";
    float x = 10.0f;
    for (int i = 0; i < 10; ++i) {
        const std::string t(1, line1[i]);
        addGlyph(page, t.c_str(), x, 100.0f, x + 10.0f, 112.0f, 1, i == 5);
        x += 10.0f;
        if (i == 4)
            x += 10.0f;                       // the gap between the words (no glyph: a spaceBefore flag)
    }
    const char* line2 = "Secondline";
    x = 10.0f;
    for (int i = 0; i < 10; ++i) {
        const std::string t(1, line2[i]);
        addGlyph(page, t.c_str(), x, 120.0f, x + 10.0f, 132.0f, 2, i == 6);
        x += 10.0f;
        if (i == 5)
            x += 10.0f;
    }
    return page;
}

} // namespace

// ---- table rows and key steps (text.rs `visual_between` & c., text_selection.rs `word_step`) ----

namespace {

// A table of `rows` rows and two columns read column by column (the text layer's reading order
// runs down the first column, then the second): cells `cellW` wide, 12 pt glyphs, rows 40 pt
// apart, a gutter from 130 to 200. Returns the page; `first`/`last` get the first glyph of row 0
// column 0 and the last glyph of the last row, column 1.
PageText twoColumns(int rows, float cellW, size_t& first, size_t& last)
{
    PageText page;
    uint32_t line = 0;
    first = 0;
    for (int col = 0; col < 2; ++col) {
        for (int r = 0; r < rows; ++r) {
            const float x0 = col == 0 ? 10.0f : 200.0f;
            const float y0 = 100.0f + 40.0f * r;
            const int n = static_cast<int>(cellW / 10.0f);
            for (int k = 0; k < n; ++k) {
                TextGlyph g;
                g.text = "a";
                g.x0 = x0 + 10.0f * k;
                g.x1 = g.x0 + 10.0f;
                g.y0 = y0;
                g.y1 = y0 + 12.0f;
                for (int q = 0; q < 4; ++q) {
                    g.qx[q] = (q == 1 || q == 2) ? g.x1 : g.x0;
                    g.qy[q] = q < 2 ? g.y0 : g.y1;
                }
                g.dirX = 1.0f;
                g.dirY = 0.0f;
                page.glyphs.push_back(g);
                page.lineOf.push_back(line);
                page.spaceBefore.push_back(k == 0);
                last = page.glyphs.size() - 1;
            }
            ++line;
        }
    }
    return page;
}

} // namespace

static int tableRowChecks()
{
    int failed = 0;
    const auto was = g_failed;
    // Short cells (5 ems): a table. A drag from the first cell to the last, ending on the last
    // row of the second column, takes the rows: every glyph, in row order the same set.
    {
        size_t first = 0, last = 0;
        PageText page = twoColumns(3, 60.0f, first, last);
        const std::optional<std::vector<size_t>> rows = page.visualBetween(first, last, 250.0f);
        check(rows.has_value() && rows->size() == page.glyphs.size(), "table: a drag across the columns takes the rows");
        // The same drag without the pointer's place: the head glyph's centre stands in.
        const std::optional<std::vector<size_t>> rows2 = page.visualBetween(first, last, std::nullopt);
        check(rows2.has_value() && rows2->size() == page.glyphs.size(), "table: rows without an end x too");
        // Along one row (the two cells of row 0): reading order, as the rows show too little.
        size_t head = 0;
        for (size_t i = 0; i < page.glyphs.size(); ++i)
            if (page.glyphs[i].y0 == 100.0f && page.glyphs[i].x0 == 200.0f)
                head = i;
        // Along the first row, from its first cell to the first glyph of its second: reading
        // order would run down the first column first; the row's glyphs are the selection, from
        // the anchor's left edge to the head's right edge (the first cell, the glyph reached).
        const std::optional<std::vector<size_t>> along = page.visualBetween(first, head, 250.0f);
        check(along.has_value() && along->size() == 7 && along->front() == 0 && along->back() == head, "table: a drag along one row takes that row's cells");
        // Running text (columns 12 ems wide): reading order carries the text on down the first
        // column and into the next; rows would interleave the two.
        PageText text = twoColumns(4, 120.0f, first, last);
        check(!text.visualBetween(first, last, 250.0f).has_value(), "running text: two columns keep reading order");
        // A point in the gutter level with a row of the second column only takes that row, though
        // the first column's nearest line is closer by the weighted distance (text.rs `nearest`).
        {
            PageText p;
            // Column 1 (x 10-70): rows at y 100 and 140; column 2 (x 200-260): rows at 116 and 140.
            const float ys[2][2] = { { 100.0f, 140.0f }, { 116.0f, 140.0f } };
            for (int col = 0; col < 2; ++col) {
                for (int r = 0; r < 2; ++r) {
                    if (ys[col][r] < 0)
                        continue;
                    for (int k = 0; k < 6; ++k) {
                        TextGlyph g;
                        g.text = "a";
                        g.x0 = (col == 0 ? 10.0f : 200.0f) + 10.0f * k;
                        g.x1 = g.x0 + 10.0f;
                        g.y0 = ys[col][r];
                        g.y1 = g.y0 + 12.0f;
                        for (int q = 0; q < 4; ++q) {
                            g.qx[q] = (q == 1 || q == 2) ? g.x1 : g.x0;
                            g.qy[q] = q < 2 ? g.y0 : g.y1;
                        }
                        g.dirX = 1.0f;
                        p.glyphs.push_back(g);
                        p.lineOf.push_back(static_cast<uint32_t>(p.glyphs.size()));
                        p.spaceBefore.push_back(k == 0);
                    }
                }
            }
            // Just below column 1's first line, exactly level with column 2's row: the gutter
            // parts the point from that row, so it takes the line beside it.
            const std::optional<size_t> n = p.nearest(80.0f, 117.0f);
            check(n && p.glyphs[*n].x0 < 100.0f && p.glyphs[*n].y0 == 100.0f, "nearest: beside a line across a gutter from another row, the line beside it");
            // In the middle of the gutter, level with column 2's row and nearer to it: that row.
            const std::optional<size_t> m = p.nearest(150.0f, 117.0f);
            check(m && p.glyphs[*m].x0 == 200.0f && p.glyphs[*m].y0 == 116.0f, "nearest: level with a row, nearer to it, that row");
            // Level with column 1's line, just beside its end: that line's last glyph.
            const std::optional<size_t> k = p.nearest(75.0f, 106.0f);
            check(k && p.glyphs[*k].x0 == 60.0f && p.glyphs[*k].y0 == 100.0f, "nearest: just beside a line takes it");
        }
    }
    // Key steps on the two lines of "Hello world / Second line".
    {
        PageText page = twoLines();
        check(page.wordStep(0, true) == 4, "word step forward: to the end of the word");
        // "Hello" is glyphs 0-4, "world" 5-9, "Second" 10-15, "line" 16-19.
        check(page.wordStep(4, true) == 9, "word step forward: the next word's end");
        check(page.wordStep(9, true) == 15, "word step forward: on over the line end");
        check(page.wordStep(15, true) == 19, "word step forward: the last word of the last line");
        check(page.wordStep(19, true) == 19, "word step forward: stops at the last glyph");
        check(page.wordStep(16, false) == 10, "word step back: the previous word's start");
        check(page.wordStep(0, false) == 0, "word step back: stops at the first glyph");
        check(page.lineStep(2, true) == 12, "line step down: the same offset on the next line");
        check(page.lineStep(12, false) == 2, "line step up: back");
        check(page.lineStep(12, true) == 12, "line step down: no line below, stays");
        check(page.lineStep(2, false) == 2, "line step up: no line above, stays");
        const auto span = page.lineSpan(0);
        check(span && span->first == 10.0f && span->second == 120.0f, "line span: the ink's edges");
    }
    failed = g_failed - was;
    return failed;
}

// Returns the number of failed checks.
int runTextPageTests()
{
    const PageText page = twoLines();
    check(page.size() == 20, "20 glyphs");
    check(page.plainText() == "Hello world\nSecond line", "plain text has the spaces and the line break");
    check(page.textOf(4, 8) == "o wor", "text of a run keeps the inner word gap");
    check(page.textOf(7, 13) == "rld\nSec", "text of a run across lines has a line break");
    check(page.textOf(9, 11) == "d\nS", "no space at a line start");

    check(page.glyphAt(15.0f, 106.0f) == std::optional<size_t>(0), "glyph under the first letter");
    check(page.glyphAt(15.0f, 126.0f) == std::optional<size_t>(10), "glyph under the second line");
    check(page.glyphAt(65.0f, 106.0f) == std::optional<size_t>(4), "a word gap on a line counts as text (I-beam)");
    check(!page.glyphAt(15.0f, 116.0f).has_value(), "between the lines holds no glyph");

    check(page.nearest(65.0f, 106.0f) == std::optional<size_t>(4), "a point in the gap takes the nearest glyph of its row");
    check(page.nearest(15.0f, 140.0f) == std::optional<size_t>(10), "below the last line takes the glyph above");
    check(page.nearest(500.0f, 106.0f) == std::optional<size_t>(9), "far right, level with line 1: its last glyph");
    check(page.nearest(5.0f, 126.0f) == std::optional<size_t>(10), "left of line 2: its first glyph");

    check(page.wordAt(1) == std::optional<GlyphRange>(GlyphRange{ 0, 5 }), "double-click: the first word");
    check(page.wordAt(7) == std::optional<GlyphRange>(GlyphRange{ 5, 10 }), "double-click: the second word");
    check(page.wordAt(13) == std::optional<GlyphRange>(GlyphRange{ 10, 16 }), "double-click: the word at a line start");
    check(page.lineAt(3) == std::optional<GlyphRange>(GlyphRange{ 0, 10 }), "triple-click: line 1");
    check(page.lineAt(19) == std::optional<GlyphRange>(GlyphRange{ 10, 20 }), "triple-click: line 2");
    check(!page.wordAt(20).has_value() && !page.lineAt(20).has_value(), "off the page: nothing");

    const auto rects = page.lineRects(0, 20);
    check(rects.size() == 2, "the whole page: one rectangle per line");
    if (rects.size() == 2) {
        check(rects[0].x0 == 10.0f && rects[0].x1 == 120.0f && rects[0].y0 == 100.0f && rects[0].y1 == 112.0f,
              "line 1's rectangle spans its glyphs");
        check(rects[1].x0 == 10.0f && rects[1].x1 == 120.0f && rects[1].y0 == 120.0f, "line 2's rectangle");
    }
    const auto part = page.lineRects(4, 8);
    check(part.size() == 1 && part[0].x0 == 50.0f && part[0].x1 == 100.0f, "a run on one line merges into one rectangle");
    const auto skipped = page.glyphRects({ 0, 1, 3, 4 });
    check(skipped.size() == 2, "a skipped glyph starts a new rectangle");

    const auto inside = page.glyphsIn(84.0f, 115.0f, 46.0f, 95.0f);
    check(inside == std::vector<size_t>({ 4, 5 }), "column: the glyphs whose centre is inside, corners either way");
    check(page.glyphsIn(0.0f, 0.0f, 9.0f, 200.0f).empty(), "column: a glyph only partly inside does not count");

    check(page.columnText({ 0, 1, 2, 10, 11, 12 }) == "Hel\nSec", "column text: one row per visual line");
    check(page.columnText({ 0, 1, 5, 6 }) == "He\two", "column text: pieces side by side are separated by a tab");
    check(page.columnText({ 2, 3, 4 }) == "llo", "column text: a piece keeps its glyphs together");
    check(page.columnText({}) == "", "column text: nothing selected, nothing");

    tableRowChecks();

    std::printf("text_page_tests: %d check(s) failed\n", g_failed);
    return g_failed;
}
