// PDFbin - the Select tool's text selection.
//
// Port of pdfcraft's selection tool: craft-libs crates/pages/src/ui/text_selection.rs
// (`TextSelectTool`, `TextSelection`, `TextSpan`, `click_unit`) over pdfcraft's text layer glue
// (crates/ui-egui/src/canvas/selection.rs `AppText`: the mapping between the text layer's view
// space and the page as shown, turned by the view rotation).
//
//   - Press and drag selects in reading order, anchored at the pressed glyph, the head on whichever
//     page the pointer is over; Alt-drag selects a column (the glyphs inside a rectangle). Double-
//     click selects the word, triple-click the line, four clicks the page; dragging after two or
//     three clicks extends by whole units. Shift-click extends the run from its anchor. Escape
//     clears. A press off every page clears.
//   - The cursor is the I-beam over a glyph's box, the arrow elsewhere (Shell's WM_SETCURSOR).
//   - Copy puts the selected text on the clipboard, lines joined with newlines; Select All takes
//     the whole document (continuous view of several pages) or the page.
#pragma once
#include <windows.h>
#include <d2d1_1.h>
#include <optional>

namespace pdfbin {

// craft-libs `TextSpan` / `TextSelection`: what is selected - a run in reading order between two
// glyphs (inclusive), from its page on to any other, or the glyphs inside a rectangle on its page.
struct TextSelection {
    int page = 0;                 // page index where the selection started
    bool column = false;          // true: the glyphs inside a rectangle; false: a run in reading order
    int anchor = 0;               // run: the glyph where the drag started (on `page`)
    int head = 0;                 // run: the glyph the drag has reached (on `headPage`)
    int headPage = 0;
    float fromX = 0, fromY = 0;   // column: the corner where the drag started, page view points
    float toX = 0, toY = 0;       // column: the corner the drag has reached, page view points
    bool hasEndX = false;         // run: the drag ended past the end of the head's row (pdfcraft
    float endX = 0;               //   `end_x`): where on its line, view points, when known
    bool operator==(const TextSelection&) const = default;
};

// craft-libs `TextSelectState`: the gesture in progress.
struct TextSelectGesture {
    bool active = false;          // a press started a selection drag that has not been released
    int page = 0;                 // the page the gesture started on
    int origin = 0;               // run: the glyph first pressed (unit drags measure from it)
    int clicks = 1;               // 1 = by glyphs, 2 = words, 3 = lines, 4+ = the page
    std::optional<TextSelection> before;   // the selection before the gesture (kept for Escape)
    bool dragged = false;
};

// How a laid-out page sits on screen, for mapping the text layer's view space (points, y down, the
// page unturned) to window DIPs as shown (pdfcraft `PlacedPage::to_screen`, `AppText::to_view` /
// `to_shown`). The view rotation turns the page clockwise by 0 / 90 / 180 / 270 degrees about its
// centre, as the page bitmap is drawn.
struct PageMap {
    D2D_RECT_F screen{};          // the page's rectangle on screen (window DIPs)
    float viewW = 0, viewH = 0;   // the page's size in view space (points), before the rotation
    int rotation = 0;             // 0 / 90 / 180 / 270
    float scale = 1;              // DIPs per point (shown space)
};

void screenToView(const PageMap& m, float sx, float sy, float& vx, float& vy) noexcept;
void viewToScreen(const PageMap& m, float vx, float vy, float& sx, float& sy) noexcept;
// A view-space rectangle as a screen rectangle (its corners mapped, then normalised).
D2D_RECT_F viewRectToScreen(const PageMap& m, float x0, float y0, float x1, float y1) noexcept;

} // namespace pdfbin
