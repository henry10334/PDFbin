// PDFbin - the text layer of a page, for the Select tool, copy and (later) search.
//
// Port of pdfcraft's `PageText` (crates/render/src/text.rs): every glyph of a page in reading
// order with its box in page view space (points, origin at the top-left of the displayed page, y
// down), the line it is on and whether a word break precedes it; on top of the glyph list the
// selection tool's queries - the glyph under a point (the I-beam), the glyph nearest to a point
// (where a press or drag lands), the word / line around a glyph (double / triple click), one
// highlight rectangle per line piece, the glyphs inside a rectangle (column selection) and
// plain-text output with spaces and line breaks reconstructed.
//
// Portable core: no Win32, no MuPDF. The engine fills it from MuPDF's structured text.
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>
#include "core/geom/geom.h"

namespace pdfbin::text {

struct TextGlyph {
    std::string text;                              // UTF-8, one character (MuPDF decomposes ligatures)
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;          // bounding box in page view space
    float qx[4] = { 0, 0, 0, 0 };                  // the em box as drawn (skewed, turned, mirrored):
    float qy[4] = { 0, 0, 0, 0 };                  // its corners ul, ur, lr, ll, in cyclic order
    float dirX = 1.0f, dirY = 0.0f;                // unit writing direction ([1, 0]: left to right)
};

// A run of glyphs: `first` to `end`, `end` exclusive.
struct GlyphRange {
    size_t first = 0;
    size_t end = 0;
    bool empty() const noexcept { return first >= end; }
    bool operator==(const GlyphRange&) const = default;
};

class PageText {
public:
    std::vector<TextGlyph> glyphs;                 // in reading order
    std::vector<uint32_t> lineOf;                  // per glyph: its line index (lines top to bottom)
    std::vector<bool> spaceBefore;                 // per glyph: a word break precedes it on its line
    bool truncated = false;                        // the content was cut at a limit: incomplete text

    bool empty() const noexcept { return glyphs.empty(); }
    size_t size() const noexcept { return glyphs.size(); }

    // Text of glyphs [first, end) with spaces and line breaks reconstructed.
    std::string textOf(size_t first, size_t end) const;
    // The whole page as text (pdfcraft `plain_text`).
    std::string plainText() const { return textOf(0, glyphs.size()); }

    // The glyph whose box holds the point, if any - or the nearest one when the point is in a
    // line's band between its first and last glyph (a word gap): the pointer is over text.
    std::optional<size_t> glyphAt(float x, float y) const;
    // The glyph nearest to the point, vertical distance weighing more; a point level with some text
    // prefers the nearest glyph of that row. Never none while the page has glyphs.
    std::optional<size_t> nearest(float x, float y) const;
    // The word around a glyph (double-click): it stops at word gaps, blank glyphs and line ends.
    std::optional<GlyphRange> wordAt(size_t glyph) const;
    // The line around a glyph (triple-click): a line's glyphs are consecutive.
    std::optional<GlyphRange> lineAt(size_t glyph) const;
    // The boxes of glyphs [first, end) merged into one rectangle per line piece (for highlighting).
    std::vector<geom::PageRect> lineRects(size_t first, size_t end) const;
    // One rectangle per run of consecutive glyphs on one line, for glyph indices in ascending order.
    std::vector<geom::PageRect> glyphRects(const std::vector<size_t>& glyphs) const;
    // The glyphs whose centre lies inside the rectangle (corners in either order), in reading order:
    // what a column selection covers.
    std::vector<size_t> glyphsIn(float x0, float y0, float x1, float y1) const;
    // The text of a column selection as it looks on the page: one row per visual line, pieces of
    // different lines that sit side by side separated by a tab (a pasted table lands in cells).
    std::string columnText(const std::vector<size_t>& glyphs) const;

    // The left and right edges of the ink of the line glyph `i` is on (text.rs `line_span`):
    // spaces padding it out are not where its text is. None when there is no such line.
    std::optional<std::pair<float, float>> lineSpan(size_t glyph) const;
    // The glyphs a drag from `anchor` to `head` covers when the rows, not reading order, give it
    // (a table read row by row, a drag across columns): text.rs `visual_between`. `headX` is where
    // on its line (view space) the drag ended, when known. None for running text and a drag down
    // one column: the reading-order range is the answer then.
    std::optional<std::vector<size_t>> visualBetween(size_t anchor, size_t head, std::optional<float> headX) const;
    // The selection's head one word on from `head`, or back (text_selection.rs `word_step`).
    size_t wordStep(size_t head, bool forward) const;
    // The head on the next line (or the one before) at the same distance from the line's start
    // (text_selection.rs `line_step`); `head` when there is no such line.
    size_t lineStep(size_t head, bool forward) const;
};

} // namespace pdfbin::text
